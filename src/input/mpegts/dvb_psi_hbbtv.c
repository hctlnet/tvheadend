/*
 *  tvheadend, MPEG transport stream demuxer
 *  Copyright (C) 2007 Andreas Öman
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation, either version 3 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include "tvheadend.h"
#include "service.h"
#include "input.h"
#include "dvb_psi_hbbtv.h"

/**
 * Read the HbbTV applications of one AIT section. The list is empty if the
 * section does not signal any; NULL means that there is nothing new, because
 * the section has been seen already or cannot be used.
 */
htsmsg_t *
dvb_psi_parse_hbbtv
  (mpegts_psi_table_t *mt, const uint8_t *buf, int len, int *_sect, int *_last)
{
  static const char *visibility_table[4] = {
    "none",
    "apps",
    "reserved",
    "all",
  };
  mpegts_psi_table_state_t *tst = NULL;
  int r, sect, last, ver, l, l2, l3, dllen, dlen, flags, control;
  uint8_t tableid = buf[0], dtag;
  const uint8_t *p, *dlptr, *dptr;
  uint16_t app_type, app_id, protocol_id;
  uint32_t org_id;
  char title[256], name[256], location[256], *str;
  htsmsg_t *map, *apps = NULL, *titles = NULL;

  if (tableid != 0x74 || len < 12) /* an AIT without applications has 12 bytes */
    return NULL;
  app_type = (buf[3] << 8) | buf[4];
  if (app_type & 1) /* testing */
    return NULL;

  r = dvb_table_begin(mt, buf + 3, len - 3,
                      tableid, app_type, 5, &tst, &sect, &last, &ver, 0);
  if (r != 1) return NULL;

  p = buf;
  l = len;

  DVB_DESC_FOREACH(mt, p, l, 8, dlptr, dllen, dtag, dlen, dptr) {
    tvhtrace(mt->mt_subsys, "%s: common dtag %02X dlen %d", mt->mt_name, dtag, dlen);
  }}

  if (l < 2) goto dvberr;
  l2 = ((p[0] << 8) | p[1]) & 0xfff;
  p += 2;
  l -= 2;
  if (l2 > l) goto dvberr;
  while (l2 >= 9) {
    org_id = ((uint32_t)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
    app_id = (p[4] << 8) | p[5];
    tvhtrace(mt->mt_subsys, "%s: app org %08X id %04X control %02X", mt->mt_name, org_id, app_id, p[6]);
    /* (1 autostart: the application is what the service shows) */
    control = p[6];
    l2 -= 9 + (((p[7] & 0x0f) << 8) | p[8]);
    if (l2 < 0) goto dvberr;
    title[0] = name[0] = location[0] = '\0';
    titles = NULL;
    flags = 0;
    DVB_DESC_FOREACH(mt, p, l, 7, dlptr, dllen, dtag, dlen, dptr) {
      tvhtrace(mt->mt_subsys, "%s:   dtag %02X dlen %d", mt->mt_name, dtag, dlen);
      switch (dtag) {
      case DVB_DESC_APP:
        l3 = *dptr++; dlen--;
        if (l3 > dlen || (l3 % 5)) goto dvberr;
        while (dlen >= 5 && l3 >= 5) {
          tvhtrace(mt->mt_subsys, "%s:     profile %04X %d.%d.%d", mt->mt_name, (dptr[0] << 8) | dptr[1], dptr[2], dptr[3], dptr[4]);
          dptr += 5;
          dlen -= 5;
          l3 -= 5;
        }
        if (dlen < 3) goto dvberr;
        flags = dptr[0];
        tvhtrace(mt->mt_subsys, "%s:     flags %02X prio %02X", mt->mt_name, dptr[0], dptr[1]);
        dptr += 2;
        dlen -= 2;
        while (dlen-- > 0) {
          tvhtrace(mt->mt_subsys, "%s:     transport protocol label %02X", mt->mt_name, dptr[0]);
          dptr++;
        }
        break;
      case DVB_DESC_APP_NAME:
        if(titles != NULL) htsmsg_destroy(titles);
        titles = htsmsg_create_list();
        while (dlen >= 4) {
          r = dvb_get_string_with_len(title, sizeof(title), dptr + 3, dlen - 3, "UTF-8", NULL);
          if (r < 0) goto dvberr;
          tvhtrace(mt->mt_subsys, "%s:      lang '%c%c%c' name '%s'", mt->mt_name, dptr[0], dptr[1], dptr[2], title);
          map = htsmsg_create_map();
          htsmsg_add_str(map, "name", title);
          memcpy(title, dptr, 3);
          title[3] = '\0';
          htsmsg_add_str(map, "lang", title);
          htsmsg_add_msg(titles, NULL, map);
          dptr += 3 + r; /* the language code precedes the name */
          dlen -= 3 + r;
        }
        break;
      case DVB_DESC_APP_TRANSPORT:
        if (dlen < 4) goto dvberr;
        protocol_id = (dptr[0] << 8) | dptr[1];
        tvhtrace(mt->mt_subsys, "%s:     protocol_id %04X transport protocol label %02X", mt->mt_name, protocol_id, dptr[2]);
        dptr += 3; dlen -= 3;
        if (protocol_id == 0x0003) {
          r = dvb_get_string_with_len(name, sizeof(name), dptr, dlen, "UTF-8", NULL);
          if (r < 0) goto dvberr;
          tvhtrace(mt->mt_subsys, "%s:     http '%s'", mt->mt_name, name);
        } else {
          while (dlen-- > 0) {
            tvhtrace(mt->mt_subsys, "%s:     selector %02X", mt->mt_name, dptr[0]);
            dptr++;
          }
        }
        break;
      case DVB_DESC_APP_SIMPLE_LOCATION:
        r = dvb_get_string(location, sizeof(location), dptr, dlen, "UTF-8", NULL);
        if (r < 0) goto dvberr;
        tvhtrace(mt->mt_subsys, "%s:     simple location '%s'", mt->mt_name, location);
        break;
      }
    }}
    if (titles && name[0] && location[0]) {
      map = htsmsg_create_map();
      htsmsg_add_msg(map, "title", titles);
      titles = NULL;
      str = tvh_malloc(strlen(name) + strlen(location) + 1);
      strcpy(str, name);
      strcat(str, location);
      htsmsg_add_str(map, "url", str);
      free(str);
      if (apps == NULL)
        apps = htsmsg_create_list();
      htsmsg_add_str(map, "visibility", visibility_table[(flags >> 5) & 3]);
      htsmsg_add_u32(map, "control", control);
      htsmsg_add_msg(apps, NULL, map);
    } else {
      htsmsg_destroy(titles);
      titles = NULL;
    }
  }
  if (l2 != 0)
    goto dvberr;

  dvb_table_end(mt, tst, sect);
  if (_sect)
    *_sect = sect;
  if (_last)
    *_last = last;
  if (apps == NULL && (app_type & 0x7fff) == DVB_APP_TYPE_HBBTV)
    apps = htsmsg_create_list();
  return apps;

dvberr:
  htsmsg_destroy(apps);
  htsmsg_destroy(titles);
  return NULL;
}

/*
 * Remember the applications of an AIT section with the service. The key is
 * "<PID>:<section>", because a service may have several AITs, each of which
 * numbers its sections from zero. Whatever the AIT no longer contains is
 * removed: the sections beyond the last one, a section that has become empty,
 * and the entries of older versions, whose keys do not name a PID.
 */
static void
dvb_hbbtv_store(service_t *t, int pid, int sect, int last, htsmsg_t *apps)
{
  htsmsg_field_t *f, *next;
  char key[24];
  int fpid, fsect, empty = htsmsg_is_empty(apps), changed = 0;

  lock_assert(&global_lock);

  tvh_mutex_lock(&t->s_stream_mutex);
  if (t->s_hbbtv) {
    for (f = HTSMSG_FIRST(t->s_hbbtv); f != NULL; f = next) {
      next = HTSMSG_NEXT(f);
      if (sscanf(htsmsg_field_name(f), "%d:%d", &fpid, &fsect) == 2 &&
          (fpid != pid || (fsect <= last && (fsect != sect || !empty))))
        continue;
      htsmsg_field_destroy(t->s_hbbtv, f);
      changed = 1;
    }
  }
  if (!empty) {
    if (t->s_hbbtv == NULL)
      t->s_hbbtv = htsmsg_create_map();
    snprintf(key, sizeof(key), "%d:%d", pid, sect);
    if (htsmsg_cmp(htsmsg_get_list(t->s_hbbtv, key), apps)) {
      htsmsg_set_msg(t->s_hbbtv, key, htsmsg_copy(apps));
      changed = 1;
    }
  } else if (t->s_hbbtv && htsmsg_is_empty(t->s_hbbtv)) {
    htsmsg_destroy(t->s_hbbtv);
    t->s_hbbtv = NULL;
  }
  tvh_mutex_unlock(&t->s_stream_mutex);

  if (changed)
    service_request_save(t);
}

/*
 * Tell whether the service has an AIT on this PID (-1: on any PID). This must
 * be called with s_stream_mutex held.
 */
static int
dvb_hbbtv_has_ait(const mpegts_service_t *s, int pid)
{
  const elementary_stream_t *es;

  TAILQ_FOREACH(es, &s->s_components.set_all, es_link)
    if (es->es_type == SCT_HBBTV && (pid < 0 || es->es_pid == pid))
      return 1;
  if (pid < 0)
    return s->s_ait_pids && s->s_ait_pids[0];
  return mpegts_service_ait_pid(s, pid);
}

/*
 * Forget the applications found on PIDs that no longer carry an AIT of the
 * service.
 */
void
dvb_hbbtv_forget(mpegts_service_t *s)
{
  service_t *t = (service_t *)s;
  htsmsg_field_t *f, *next;
  int pid, sect, changed = 0;

  lock_assert(&global_lock);

  tvh_mutex_lock(&t->s_stream_mutex);
  if (t->s_hbbtv) {
    for (f = HTSMSG_FIRST(t->s_hbbtv); f != NULL; f = next) {
      next = HTSMSG_NEXT(f);
      if (sscanf(htsmsg_field_name(f), "%d:%d", &pid, &sect) != 2)
        pid = -1; /* an entry of an older version */
      if (dvb_hbbtv_has_ait(s, pid))
        continue;
      htsmsg_field_destroy(t->s_hbbtv, f);
      changed = 1;
    }
    if (htsmsg_is_empty(t->s_hbbtv)) {
      htsmsg_destroy(t->s_hbbtv);
      t->s_hbbtv = NULL;
    }
  }
  tvh_mutex_unlock(&t->s_stream_mutex);

  if (changed)
    service_request_save(t);
}

/*
 * Handle the AIT of a service (mt_opaque). There is one table for each HbbTV
 * stream of the service; dvb_pmt_callback() opens these tables and
 * dvb_hbbtv_tables_close() closes them.
 */
int
dvb_hbbtv_callback(mpegts_table_t *mt, const uint8_t *buf, int len, int tableid)
{
  int sect, last;
  htsmsg_t *apps = dvb_psi_parse_hbbtv((mpegts_psi_table_t *)mt, buf, len, &sect, &last);

  if (apps) {
    dvb_hbbtv_store(mt->mt_opaque, mt->mt_pid, sect, last, apps);
    htsmsg_destroy(apps);
  }
  return 0;
}

/*
 * Close the AIT tables of a service. This must not be called with
 * s_stream_mutex held: closing a table takes the output lock of the input, and
 * the input thread takes these two locks in the opposite order.
 */
void
dvb_hbbtv_tables_close(mpegts_service_t *s)
{
  mpegts_mux_t *mm = s->s_dvb_mux;
  mpegts_table_t *mt;

  lock_assert(&global_lock);

  do {
    tvh_mutex_lock(&mm->mm_tables_lock);
    LIST_FOREACH(mt, &mm->mm_tables, mt_link)
      if (mt->mt_opaque == s && mt->mt_callback == dvb_hbbtv_callback)
        break;
    tvh_mutex_unlock(&mm->mm_tables_lock);
    if (mt)
      mpegts_table_destroy(mt);
  } while (mt);
}

/*
 * An AIT on private sections whose PMT entry does not say they signal
 * HbbTV applications (mt_opaque: the mux; dvb_pmt_callback() reads the
 * PID): one of HbbTV applications makes the PID an HbbTV stream of the
 * services that list it, from their next PMT on (s_ait_pids), and its
 * applications theirs as those of an HbbTV stream are (QVC Plus on 19.2E
 * 10773 H, BBC FIRST on 13E 10719 V send theirs so)
 */
int
dvb_ait_probe_callback(mpegts_table_t *mt, const uint8_t *buf, int len, int tableid)
{
  mpegts_mux_t *mm = mt->mt_mux;
  mpegts_service_t *s;
  htsmsg_t *apps;
  int sect, last, added;

  if (tableid != DVB_HBBTV_BASE || len < 5 ||
      (((buf[3] & 0x7f) << 8) | buf[4]) != DVB_APP_TYPE_HBBTV)
    return -1;
  apps = dvb_psi_parse_hbbtv((mpegts_psi_table_t *)mt, buf, len, &sect, &last);
  if (apps == NULL)
    return 0;
  LIST_FOREACH(s, &mm->mm_services, s_dvb_mux_link) {
    tvh_mutex_lock(&s->s_stream_mutex);
    if (!mpegts_service_lists_pid(s, mt->mt_pid, 0x05)) {
      tvh_mutex_unlock(&s->s_stream_mutex);
      continue;
    }
    added = !htsmsg_is_empty(apps) && mpegts_service_ait_pid_add(s, mt->mt_pid);
    tvh_mutex_unlock(&s->s_stream_mutex);
    if (added)
      tvhinfo(mt->mt_subsys, "%s: %s: an AIT of HbbTV applications on PID %d, "
              "which the PMT does not say so of", mt->mt_name,
              service_nicename((service_t *)s), mt->mt_pid);
    dvb_hbbtv_store((service_t *)s, mt->mt_pid, sect, last, apps);
  }
  htsmsg_destroy(apps);
  return 0;
}
