/*
 *  MPEGTS (DVB) based service
 *
 *  Copyright (C) 2013 Andreas Öman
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

#include <assert.h>

#include "tvheadend.h"
#include "service.h"
#include "channels.h"
#include "input.h"
#include "settings.h"
#include "dvb_charset.h"
#include "config.h"
#include "epggrab.h"
#include "descrambler/dvbcam.h"
#include "descrambler/caclient.h"
#include "dvbbuffer/tvh_dvbbuffer.h"
#include "dvb_psi_hbbtv.h"

/* **************************************************************************
 * Class definition
 * *************************************************************************/

extern const idclass_t service_class;

static const void *
mpegts_service_class_get_mux ( void *ptr )
{
  static char buf[512], *s = buf;
  mpegts_service_t *ms = ptr;
  if (ms->s_dvb_mux && ms->s_dvb_mux->mm_display_name)
    ms->s_dvb_mux->mm_display_name(ms->s_dvb_mux, buf, sizeof(buf));
  else
    *buf = 0;
  return &s;
}

static const void *
mpegts_service_class_get_mux_uuid ( void *ptr )
{
  mpegts_service_t *ms = ptr;
  if (ms && ms->s_dvb_mux)
    idnode_uuid_as_str(&ms->s_dvb_mux->mm_id, prop_sbuf);
  else
    prop_sbuf[0] = '\0';
  return &prop_sbuf_ptr;
}

static const void *
mpegts_service_class_get_network ( void *ptr )
{
  static char buf[512], *s = buf;
  mpegts_service_t *ms = ptr;
  mpegts_network_t *mn = ms->s_dvb_mux ? ms->s_dvb_mux->mm_network : NULL;
  if (mn && mn->mn_display_name)
    mn->mn_display_name(mn, buf, sizeof(buf));
  else
    *buf = 0;
  return &s;
}

/* the programme types of RDS: the European table (IEC 62106-2 annex D) */
static htsmsg_t *
mpegts_service_rds_pty_list ( void *o, const char *lang )
{
  static const struct strtab tab[] = {
    { N_("None"),                   0 },
    { N_("News"),                   1 },
    { N_("Current affairs"),        2 },
    { N_("Information"),            3 },
    { N_("Sport"),                  4 },
    { N_("Education"),              5 },
    { N_("Drama"),                  6 },
    { N_("Culture"),                7 },
    { N_("Science"),                8 },
    { N_("Varied"),                 9 },
    { N_("Pop music"),             10 },
    { N_("Rock music"),            11 },
    { N_("Easy listening"),        12 },
    { N_("Light classical"),       13 },
    { N_("Serious classical"),     14 },
    { N_("Other music"),           15 },
    { N_("Weather"),               16 },
    { N_("Finance"),               17 },
    { N_("Children's programmes"), 18 },
    { N_("Social affairs"),        19 },
    { N_("Religion"),              20 },
    { N_("Phone-in"),              21 },
    { N_("Travel"),                22 },
    { N_("Leisure"),               23 },
    { N_("Jazz music"),            24 },
    { N_("Country music"),         25 },
    { N_("National music"),        26 },
    { N_("Oldies music"),          27 },
    { N_("Folk music"),            28 },
    { N_("Documentary"),           29 },
    { N_("Alarm test"),            30 },
    { N_("Alarm"),                 31 },
  };
  return strtab2htsmsg(tab, 1, lang);
}

static htsmsg_t *
mpegts_service_pref_capid_lock_list ( void *o, const char *lang )
{
  static const struct strtab tab[] = {
    { N_("Off"),                    0 },
    { N_("On"),                     1 },
    { N_("Only preferred CA PID"),  2 },
  };
   return strtab2htsmsg(tab, 1, lang);
}

static htsmsg_t *
mpegts_service_subtitle_procesing ( void *o, const char *lang )
{
  static const struct strtab tab[] = {
    { N_("None"),                         SVC_PROCESS_SUBTITLE_NONE    }, //No processing.
    { N_("Save in Description"),          SVC_PROCESS_SUBTITLE_DESC    }, //Save the sub-title in the desc if desc is empty.
    { N_("Append to Description"),        SVC_PROCESS_SUBTITLE_APPEND  }, //Append, but if the desc is empty, just replace.
    { N_("Prepend to Description"),       SVC_PROCESS_SUBTITLE_PREPEND }, //Prepend, but if the desc is empty, just replace.
  };
   return strtab2htsmsg(tab, 1, lang);
}

static htsmsg_t *
mpegts_service_eit_processing_list ( void *o, const char *lang )
{
  static const struct strtab tab[] = {
    { N_("Default (use global setting)"), EIT_PROCESSING_DEFAULT     },
    { N_("None"),                         EIT_PROCESSING_NONE        }, //Ignore EIT for this service.
    { N_("Actual transport stream only"), EIT_PROCESSING_ACTUAL_ONLY },
    { N_("Other transport stream only"),  EIT_PROCESSING_OTHER_ONLY  },
    { N_("Either"),                       EIT_PROCESSING_EITHER      },
    { N_("Adaptive"),                     EIT_PROCESSING_ADAPTIVE    }, //Drop other-TS once actual-TS schedule has been seen.
  };
  return strtab2htsmsg(tab, 1, lang);
}

/* Translate the legacy dvb_ignore_eit bool into dvb_eit_processing on
 * first load of an existing config. true → None (ignore EIT for this
 * service), false → Default (defer to the global setting). Only run
 * when the new key is absent, so already-migrated configs are
 * untouched; the old key naturally disappears on next save (no
 * matching prop on the class). */
static void
mpegts_service_class_load(struct idnode *self, htsmsg_t *c)
{
  mpegts_service_t *s = (mpegts_service_t *)self;
  int b;

  service_load((service_t *)self, c);

  if (!htsmsg_field_find(c, "dvb_eit_processing") &&
      !htsmsg_get_bool(c, "dvb_ignore_eit", &b))
    s->s_dvb_eit_processing = b ? EIT_PROCESSING_NONE
                                : EIT_PROCESSING_DEFAULT;
}

/* What the PMT of a service lists, one stream after the other: as tvheadend
 * takes it ("MPEG2AUDIO fre") - with the stream type where that is one of
 * the private range, which says nothing by itself ("MPEG2VIDEO (0x80)") -
 * and what it makes nothing of by its stream type ("PES private data
 * (0x06)", "private (0x89)"). A service loaded without that list (stored
 * before there was one): its streams as tvheadend has them. A stream with
 * a data broadcast id has what that says behind it ("DSM-CC (0x0B):
 * software update, Sagemcom Broadband SAS" - or "OUI 00:60:4C" where the
 * system has no list of the makers). */

/*
 * The maker an OUI stands for, from the list of the IEEE where the system
 * has it (the package ieee-data, hwdata): "Sagemcom Broadband SAS" - else
 * the OUI itself, "OUI 00:60:4C". The list is some megabytes and a grid
 * asks under global_lock for every service it shows: it is read once, by a
 * thread of its own that the first question starts, into a sorted table;
 * until that is done the OUI is told as itself.
 */
typedef struct { uint32_t oui; uint32_t at; } oui_entry_t;

static oui_entry_t *oui_table;      /* sorted by oui; set once, when done */
static char        *oui_names;      /* the makers, at oui_table[].at */
static int          oui_count;
static int          oui_state;      /* 0 not started, 1 reading, 2 done */
static tvh_mutex_t  oui_start = TVH_THREAD_MUTEX_INITIALIZER;

static int
oui_cmp ( const void *a, const void *b )
{
  uint32_t x = ((const oui_entry_t *)a)->oui, y = ((const oui_entry_t *)b)->oui;
  return x < y ? -1 : x > y;
}

static void *
oui_read_thread ( void *aux )
{
  static const char *lists[] = {
    "/usr/share/ieee-data/oui.txt", "/var/lib/ieee-data/oui.txt",
    "/usr/share/hwdata/oui.txt", "/usr/share/misc/oui.txt",
  };
  oui_entry_t *tab = NULL, *t2;
  char *names = NULL, *n2, line[256], *t, *e;
  size_t ntab = 0, atab = 0, nnames = 0, anames = 0, l;
  unsigned long oui;
  FILE *f = NULL;

  for (l = 0; l < ARRAY_SIZE(lists) && f == NULL; l++)
    f = tvh_fopen(lists[l], "r");
  /* "00604C     (base 16)<tabs>Sagemcom Broadband SAS" */
  while (f && fgets(line, sizeof(line), f)) {
    if ((t = strstr(line, "(base 16)")) == NULL)
      continue;
    oui = strtoul(line, &e, 16);
    if (e != line + 6)
      continue;
    t += 9;
    t += strspn(t, " \t");
    t[strcspn(t, "\r\n")] = '\0';
    if (*t == '\0')
      continue;
    l = strlen(t) + 1;
    if (ntab == atab) {
      atab = atab ? 2 * atab : 4096;
      if ((t2 = realloc(tab, atab * sizeof(*tab))) == NULL)
        break;
      tab = t2;
    }
    if (nnames + l > anames) {
      anames = anames ? 2 * anames + l : 131072;
      if ((n2 = realloc(names, anames)) == NULL)
        break;
      names = n2;
    }
    memcpy(names + nnames, t, l);
    tab[ntab].oui = oui;
    tab[ntab++].at = nnames;
    nnames += l;
  }
  if (f)
    fclose(f);
  if (ntab)
    qsort(tab, ntab, sizeof(*tab), oui_cmp);
  oui_table = tab;
  oui_names = names;
  oui_count = ntab;
  atomic_set(&oui_state, 2);   /* (a barrier: the table before the state) */
  return NULL;
}

static const char *
mpegts_service_oui_maker ( uint32_t oui )
{
  static __thread char ret[64];
  oui_entry_t k, *r = NULL;
  pthread_attr_t attr;
  pthread_t tid;

  oui &= 0xffffff;
  if (atomic_get(&oui_state) == 2) {
    k.oui = oui;
    if (oui_count)
      r = bsearch(&k, oui_table, oui_count, sizeof(k), oui_cmp);
    if (r) {
      strlcpy(ret, oui_names + r->at, sizeof(ret));
      return ret;
    }
  } else {
    tvh_mutex_lock(&oui_start);
    if (atomic_get(&oui_state) == 0) {
      atomic_set(&oui_state, 1);
      pthread_attr_init(&attr);
      pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
      if (tvh_thread_create(&tid, &attr, oui_read_thread, NULL, "oui"))
        atomic_set(&oui_state, 2);   /* (no list then) */
      pthread_attr_destroy(&attr);
    }
    tvh_mutex_unlock(&oui_start);
  }
  snprintf(ret, sizeof(ret), "OUI %02X:%02X:%02X",
           (oui >> 16) & 0xff, (oui >> 8) & 0xff, oui & 0xff);
  return ret;
}

/* the data an audio stream carries in its frames, by the bits of the
 * ancillary_data_identifier of its ancillary data descriptor (EN 300 468
 * table 16), as a text: "DAB, RDS (UECP)" */
static size_t
mpegts_service_ancillary_text ( unsigned id, char *buf, size_t len )
{
  static const char *names[8] = {
    "DVD-Video", "extended", "announcement switching", "DAB",
    "ScF-CRC", "MPEG-4", "RDS (UECP)", "reserved bit 7"
  };
  size_t o = 0;
  int i;

  buf[0] = '\0';
  for (i = 0; i < 8; i++)
    if ((id & (1u << i)) && o + 32 < len)
      o += snprintf(buf + o, len - o, "%s%s", o ? ", " : "", names[i]);
  if (!o && len > 8)
    o = snprintf(buf, len, "none");
  return o;
}

/* the note of a stream of the list (s_pmt_streams: "pid:type" and then,
 * for a stream with a data broadcast id, ":b<id>" and a ".<OUI>" for each
 * maker a software update is for; ":h" for one that signals HbbTV
 * applications; ":a<id>" for one with an ancillary data descriptor;
 * ":r<ids>" for one with an RCS content descriptor - not told here) as a
 * text; 0 if it has none. *end: where the entry ends; *ssu, *hbbtv (may be
 * NULL): set when it is that */
size_t
mpegts_service_stream_note ( const char *p, const char **end, char *buf, size_t len,
                             int *ssu, int *hbbtv )
{
  char *e;
  unsigned long id, oui;
  size_t o = 0;

  buf[0] = '\0';
  *end = p + strcspn(p, ",");
  if (p[0] == ':' && p[1] == 'b') {
    id = strtoul(p + 2, &e, 16);
    if (e == p + 2)
      return 0;
    if (id != DVB_DATA_BROADCAST_ID_SSU) {
      o = snprintf(buf, len, "data broadcast 0x%04lX", id);
    } else {
      if (ssu)
        *ssu = 1;
      o = snprintf(buf, len, "software update");
    }
    /* (the maker of each OUI, or the OUI where no list names it) */
    for (p = e; *p == '.' && o + 16 < len; p = e) {
      oui = strtoul(p + 1, &e, 16);
      if (e == p + 1)
        break;
      o += snprintf(buf + o, len - o, ", %s", mpegts_service_oui_maker(oui));
      if (o >= len)
        o = len - 1;
    }
    while (*p == '.')
      p += 1 + strspn(p + 1, "0123456789abcdefABCDEF");
  }
  if (p[0] == ':' && p[1] == 'h' && o + 24 < len) {
    if (hbbtv)
      *hbbtv = 1;
    o += snprintf(buf + o, len - o, "%sHbbTV applications", o ? ", " : "");
    p += 2;
  }
  if (p[0] == ':' && p[1] == 'a' && o + 64 < len) {
    id = strtoul(p + 2, &e, 16);
    if (e != p + 2) {
      o += snprintf(buf + o, len - o, "%sancillary data ", o ? ", " : "");
      o += mpegts_service_ancillary_text(id, buf + o, len - o);
    }
  }
  return o;
}
static const char *
mpegts_service_stream_type_name ( unsigned type )
{
  if (type == 0x05) return "private sections";
  if (type == 0x06) return "PES private data";
  if (type >= 0x0a && type <= 0x0d) return "DSM-CC";
  if (type >= 0x80) return "private";
  return "stream type";
}

static const void *
mpegts_service_class_get_streams ( void *ptr )
{
  mpegts_service_t *ms = ptr;
  const elementary_stream_t *es;
  const char *p;
  char *end;
  const char *next;
  char note[256];
  unsigned long pid, type;
  size_t o = 0;
  int known;

  prop_sbuf[0] = '\0';
  tvh_mutex_lock(&ms->s_stream_mutex);
  if (ms->s_pmt_streams && ms->s_pmt_streams[0]) {
    for (p = ms->s_pmt_streams; *p && o + 48 + sizeof(note) < PROP_SBUF_LEN;
         p = *next == ',' ? next + 1 : next) {
      next = p + strlen(p);
      pid = strtoul(p, &end, 10);
      if (end == p || *end != ':')
        break;
      p = end + 1;
      type = strtoul(p, &end, 10);
      if (end == p)
        break;
      es = elementary_stream_find(&ms->s_components, (int)pid);
      known = es && es->es_type != SCT_UNKNOWN && es->es_type != SCT_PRIVATE &&
              es->es_type != SCT_PCR;
      if (o)
        o += snprintf(prop_sbuf + o, PROP_SBUF_LEN - o, ", ");
      if (known && type < 0x80)
        o += snprintf(prop_sbuf + o, PROP_SBUF_LEN - o, "%s",
                      streaming_component_type2txt(es->es_type));
      else
        o += snprintf(prop_sbuf + o, PROP_SBUF_LEN - o, "%s (0x%02lX)",
                      known ? streaming_component_type2txt(es->es_type)
                            : mpegts_service_stream_type_name(type), type);
      if (known && es->es_lang[0])
        o += snprintf(prop_sbuf + o, PROP_SBUF_LEN - o, " %.3s", es->es_lang);
      if (mpegts_service_stream_note(end, &next, note, sizeof(note), NULL, NULL))
        o += snprintf(prop_sbuf + o, PROP_SBUF_LEN - o, ": %s", note);
    }
  } else {
    TAILQ_FOREACH(es, &ms->s_components.set_all, es_link) {
      if (o + 48 >= PROP_SBUF_LEN)
        break;
      if (es->es_type == SCT_UNKNOWN || es->es_type == SCT_PCR || es->es_type == SCT_CA ||
          es->es_type == SCT_CAT)
        continue;
      o += snprintf(prop_sbuf + o, PROP_SBUF_LEN - o, "%s%s", o ? ", " : "",
                    streaming_component_type2txt(es->es_type));
      if (es->es_lang[0])
        o += snprintf(prop_sbuf + o, PROP_SBUF_LEN - o, " %.3s", es->es_lang);
    }
  }
  tvh_mutex_unlock(&ms->s_stream_mutex);
  return &prop_sbuf_ptr;
}

/* The HbbTV application a service shows, by its AIT (read with the option
 * "hbbtv" on): the one it starts by itself (control code 1, autostart),
 * else the first - "<name>, <address>", "" none known. With s_stream_mutex */
static void
mpegts_service_hbbtv_app ( const mpegts_service_t *ms, char *buf, size_t len )
{
  htsmsg_field_t *f, *g;
  htsmsg_t *apps, *app, *titles, *title;
  const char *name, *url;
  int pass;

  buf[0] = '\0';
  if (ms->s_hbbtv == NULL)
    return;
  for (pass = 0; pass < 2; pass++)
    HTSMSG_FOREACH(f, ms->s_hbbtv) {
      if ((apps = htsmsg_field_get_list(f)) == NULL)
        continue;
      HTSMSG_FOREACH(g, apps) {
        if ((app = htsmsg_field_get_map(g)) == NULL)
          continue;
        if (pass == 0 && htsmsg_get_u32_or_default(app, "control", 0) != 1)
          continue;
        if ((url = htsmsg_get_str(app, "url")) == NULL)
          continue;
        name = NULL;
        if ((titles = htsmsg_get_list(app, "title")) != NULL &&
            (title = htsmsg_get_map_in_list(titles, 1)) != NULL)
          name = htsmsg_get_str(title, "name");
        snprintf(buf, len, "%s%s%s", name && name[0] ? name : "", name && name[0] ? ", " : "", url);
        return;
      }
    }
}

/* whether its last PMT lists the PID, of that stream type (-1: any).
 * With s_stream_mutex */
int
mpegts_service_lists_pid ( const mpegts_service_t *ms, int pid, int type )
{
  const char *p;
  char *end, *e;
  unsigned long v, t;

  for (p = ms->s_pmt_streams; p && *p; p++) {
    v = strtoul(p, &end, 10);
    if (end == p || *end != ':')
      return 0;
    if ((int)v == pid) {
      t = strtoul(end + 1, &e, 10);
      if (e != end + 1 && (type < 0 || (int)t == type))
        return 1;
    }
    if ((p = strchr(end, ',')) == NULL)
      return 0;
  }
  return 0;
}

/* whether an AIT of HbbTV applications came on the PID, one its PMT does
 * not say so of (s_ait_pids). With s_stream_mutex */
int
mpegts_service_ait_pid ( const mpegts_service_t *ms, int pid )
{
  const char *p;
  char *end;
  unsigned long v;

  for (p = ms->s_ait_pids; p && *p; p = *end == ',' ? end + 1 : end) {
    v = strtoul(p, &end, 10);
    if (end == p)
      break;
    if ((int)v == pid)
      return 1;
  }
  return 0;
}

/* the PID one more of s_ait_pids: 1 when it was none yet. With
 * s_stream_mutex */
int
mpegts_service_ait_pid_add ( mpegts_service_t *ms, int pid )
{
  size_t l;
  char *n;

  if (mpegts_service_ait_pid(ms, pid))
    return 0;
  l = (ms->s_ait_pids ? strlen(ms->s_ait_pids) : 0) + 8;
  if ((n = malloc(l)) == NULL)
    return 0;
  if (ms->s_ait_pids && ms->s_ait_pids[0])
    snprintf(n, l, "%s,%d", ms->s_ait_pids, pid);
  else
    snprintf(n, l, "%d", pid);
  free(ms->s_ait_pids);
  ms->s_ait_pids = n;
  return 1;
}

/* s_ait_pids kept to the PIDs of private sections its PMT lists (after a
 * PMT): 1 when it lost one. With s_stream_mutex */
int
mpegts_service_ait_pids_keep ( mpegts_service_t *ms )
{
  const char *p;
  char *end, *n;
  size_t o = 0, l;
  unsigned long pid;
  int lost = 0;

  if (ms->s_ait_pids == NULL || ms->s_ait_pids[0] == '\0')
    return 0;
  l = strlen(ms->s_ait_pids) + 1;
  if ((n = malloc(l)) == NULL)
    return 0;
  n[0] = '\0';
  for (p = ms->s_ait_pids; *p; p = *end == ',' ? end + 1 : end) {
    pid = strtoul(p, &end, 10);
    if (end == p) {
      lost = 1;
      break;
    }
    if (mpegts_service_lists_pid(ms, pid, 0x05))
      o += snprintf(n + o, l - o, "%s%lu", o ? "," : "", pid);
    else
      lost = 1;
  }
  if (!lost) {
    free(n);
    return 0;
  }
  free(ms->s_ait_pids);
  ms->s_ait_pids = n;
  return 1;
}

/* whether a service signals HbbTV applications: a stream of its last PMT
 * does (an AIT that lists them). With s_stream_mutex */
int
mpegts_service_hbbtv ( const mpegts_service_t *ms )
{
  const char *p, *next;
  char *end;
  char note[64];
  int hbbtv = 0;

  for (p = ms->s_pmt_streams; p && *p && !hbbtv; p = *next == ',' ? next + 1 : next) {
    next = p + strlen(p);
    strtoul(p, &end, 10);
    if (end == p || *end != ':')
      break;
    p = end + 1;
    strtoul(p, &end, 10);
    if (end == p)
      break;
    mpegts_service_stream_note(end, &next, note, sizeof(note), NULL, &hbbtv);
  }
  /* (or an AIT of them came on a stream the PMT does not say so of) */
  return hbbtv || (ms->s_ait_pids && ms->s_ait_pids[0]);
}

/* the name the RDS of a radio service sends: for a service without one (a
 * feed of radio stations has no SDT), whatever part of the station name
 * comes first - a PS that runs through words names it by one of them */
typedef struct mpegts_service_rds_name {
  char uuid[UUID_HEX_SIZE];
  char name[64];
} mpegts_service_rds_name_t;

static void
mpegts_service_rds_name_cb ( void *opaque, int disarmed )
{
  mpegts_service_rds_name_t *n = opaque;
  const elementary_stream_t *es;
  mpegts_service_t *ms;
  service_t *s;
  int video = 0, named = 0;

  if (!disarmed) {
    tvh_mutex_lock(&global_lock);
    s = service_find_by_uuid(n->uuid);
    if (s && idnode_is_instance(&s->s_id, &mpegts_service_class)) {
      ms = (mpegts_service_t *)s;
      /* (the input thread copies the name with this lock held) */
      tvh_mutex_lock(&s->s_stream_mutex);
      TAILQ_FOREACH(es, &s->s_components.set_all, es_link)
        if (SCT_ISVIDEO(es->es_type))
          video = 1;
      if (!video && strempty(ms->s_dvb_svcname)) {
        tvh_str_update(&ms->s_dvb_svcname, n->name);
        service_make_nicename(s);
        named = 1;
      }
      tvh_mutex_unlock(&s->s_stream_mutex);
      if (named) {
        tvhinfo(LS_MPEGTS, "%s - named by its RDS: \"%s\"", s->s_nicename, n->name);
        idnode_changed(&s->s_id);
        service_refresh_channel(s);
      }
    }
    tvh_mutex_unlock(&global_lock);
  }
  free(n);
}

void
mpegts_service_rds_name ( const char *service_uuid, const char *name )
{
  mpegts_service_rds_name_t *n;

  if (service_uuid == NULL || name == NULL || name[0] == '\0' ||
      (n = calloc(1, sizeof(*n))) == NULL)
    return;
  strlcpy(n->uuid, service_uuid, sizeof(n->uuid));
  strlcpy(n->name, name, sizeof(n->name));
  tasklet_arm_alloc(mpegts_service_rds_name_cb, n);
}

typedef struct mpegts_service_rds_pty {
  char uuid[UUID_HEX_SIZE];
  int  pty;
} mpegts_service_rds_pty_t;

static void
mpegts_service_rds_pty_cb ( void *opaque, int disarmed )
{
  mpegts_service_rds_pty_t *p = opaque;
  mpegts_service_t *ms;
  service_t *s;

  if (!disarmed) {
    tvh_mutex_lock(&global_lock);
    s = service_find_by_uuid(p->uuid);
    if (s && idnode_is_instance(&s->s_id, &mpegts_service_class)) {
      ms = (mpegts_service_t *)s;
      if (ms->s_rds_pty != p->pty) {
        tvhdebug(LS_MPEGTS, "%s - programme type by its RDS: %d (was %d)",
                 s->s_nicename, p->pty, ms->s_rds_pty);
        ms->s_rds_pty = p->pty;
        idnode_changed(&s->s_id);
      }
    }
    tvh_mutex_unlock(&global_lock);
  }
  free(p);
}

/* the programme type the RDS of a service tells (PTY 0-31): kept as the
 * last one it told - from a parser thread, a tasklet sets it */
void
mpegts_service_rds_pty ( const char *service_uuid, int pty )
{
  mpegts_service_rds_pty_t *p;

  if (service_uuid == NULL || pty < 0 || pty > 31 ||
      (p = calloc(1, sizeof(*p))) == NULL)
    return;
  strlcpy(p->uuid, service_uuid, sizeof(p->uuid));
  p->pty = pty;
  tasklet_arm_alloc(mpegts_service_rds_pty_cb, p);
}

/* whether a service is an HbbTV application and nothing else: its PMT has
 * neither sound nor picture, and a stream that signals HbbTV applications.
 * With s_stream_mutex */
int
mpegts_service_hbbtv_only ( const mpegts_service_t *ms )
{
  const elementary_stream_t *es;

  TAILQ_FOREACH(es, &ms->s_components.set_all, es_link)
    if (SCT_ISAUDIO(es->es_type) || SCT_ISVIDEO(es->es_type))
      return 0;
  return mpegts_service_hbbtv(ms);
}

/* What a service without sound and picture carries for receivers, by the
 * data broadcast ids of its PMT: "Software update (Sagemcom Broadband
 * SAS)" - a system software update, with the makers it tells (by name, or
 * "OUI 00:60:4C") -, "HbbTV application (M.E.N., https://...)" - a stream
 * that signals HbbTV applications, with the one it starts by itself where
 * its AIT was read -, "Data carousel" - a DSM-CC carousel of another kind
 * -, "" nothing told. */
static const void *
mpegts_service_class_get_data ( void *ptr )
{
  mpegts_service_t *ms = ptr;
  const elementary_stream_t *es;
  const char *p, *next;
  char *end;
  char note[256], ssu_note[256] = "";
  unsigned long type;
  int ssu = 0, carousel = 0, is, hbbtv = 0;
  char app[512] = "";

  prop_sbuf[0] = '\0';
  tvh_mutex_lock(&ms->s_stream_mutex);
  TAILQ_FOREACH(es, &ms->s_components.set_all, es_link)
    if (SCT_ISAUDIO(es->es_type) || SCT_ISVIDEO(es->es_type))
      break;
  for (p = es ? NULL : ms->s_pmt_streams; p && *p; p = *next == ',' ? next + 1 : next) {
    next = p + strlen(p);
    strtoul(p, &end, 10);
    if (end == p || *end != ':')
      break;
    p = end + 1;
    type = strtoul(p, &end, 10);
    if (end == p)
      break;
    is = 0;
    if (mpegts_service_stream_note(end, &next, note, sizeof(note), &is, &hbbtv) && is && !ssu) {
      ssu = 1;
      strlcpy(ssu_note, note, sizeof(ssu_note));
    }
    if (type == 0x0b)
      carousel = 1;
  }
  if (!es && ms->s_ait_pids && ms->s_ait_pids[0])
    hbbtv = 1;
  if (hbbtv)
    mpegts_service_hbbtv_app(ms, app, sizeof(app));
  tvh_mutex_unlock(&ms->s_stream_mutex);
  if (hbbtv && !ssu) {
    if (app[0])
      snprintf(prop_sbuf, PROP_SBUF_LEN, "HbbTV application (%s)", app);
    else
      snprintf(prop_sbuf, PROP_SBUF_LEN, "HbbTV application");
  } else if (ssu) {
    p = strstr(ssu_note, ", ");
    if (p)
      snprintf(prop_sbuf, PROP_SBUF_LEN, "Software update (%s)", p + 2);
    else
      snprintf(prop_sbuf, PROP_SBUF_LEN, "Software update");
  } else if (carousel) {
    snprintf(prop_sbuf, PROP_SBUF_LEN, "Data carousel");
  }
  return &prop_sbuf_ptr;
}

CLASS_DOC(mpegts_service)
PROP_DOC(eit_processing)

static htsmsg_t *
mpegts_service_class_listed_enum ( void *o, const char *lang )
{
  static const struct strtab tab[] = {
    { N_("Not known"),   MS_LISTED_UNKNOWN },
    { N_("Neither"),     MS_LISTED_NONE },
    { N_("PAT only"),    MS_LISTED_PAT },
    { N_("SDT only"),    MS_LISTED_SDT },
    { N_("PAT and SDT"), MS_LISTED_BOTH },
  };
  return strtab2htsmsg(tab, 1, lang);
}

#if ENABLE_CONSTCW
static const void *
mpegts_service_class_get_const_key ( void *obj )
{
  static int v;

  v = constcw_service_has_key((service_t *)obj);
  return &v;
}
#endif

const idclass_t mpegts_service_class =
{
  .ic_super      = &service_class,
  .ic_class      = "mpegts_service",
  .ic_caption    = N_("DVB Inputs - Services"),
  .ic_doc        = tvh_doc_mpegts_service_class,
  .ic_order      = "enabled,channel,svcname",
  .ic_load       = mpegts_service_class_load,
  .ic_properties = (const property_t[]){
    {
      .type     = PT_STR,
      .id       = "network",
      .name     = N_("Network"),
      .desc     = N_("The network the service is on."),
      .opts     = PO_RDONLY | PO_NOSAVE,
      .get      = mpegts_service_class_get_network,
    },
    {
      .type     = PT_STR,
      .id       = "multiplex",
      .name     = N_("Mux"),
      .desc     = N_("The mux the service is on."),
      .opts     = PO_RDONLY | PO_NOSAVE,
      .get      = mpegts_service_class_get_mux,
    },
    {
      .type     = PT_STR,
      .id       = "multiplex_uuid",
      .name     = N_("Mux UUID"),
      .desc     = N_("The mux's universally unique identifier."),
      .opts     = PO_RDONLY | PO_NOSAVE | PO_HIDDEN | PO_EXPERT,
      .get      = mpegts_service_class_get_mux_uuid,
    },
    {
      .type     = PT_U16,
      .id       = "sid",
      .name     = N_("Service ID"),
      .desc     = N_("The service ID as set by the provider."),
      .opts     = PO_RDONLY | PO_ADVANCED,
      .off      = offsetof(mpegts_service_t, s_components.set_service_id),
    },
    {
      .type     = PT_U16,
      .id       = "lcn",
      .name     = N_("Local channel number"),
      .desc     = N_("The service's channel number as set by the provider."),
      .opts     = PO_RDONLY | PO_ADVANCED,
      .off      = offsetof(mpegts_service_t, s_dvb_channel_num),
    },
    {
      .type     = PT_U16,
      .id       = "lcn_minor",
      .name     = N_("Local channel minor"),
      .desc     = N_("The service's channel minor as set by the provider."),
      .opts     = PO_RDONLY | PO_EXPERT,
      .off      = offsetof(mpegts_service_t, s_dvb_channel_minor),
    },
    {
      .type     = PT_U16,
      .id       = "lcn2",
      .name     = N_("OpenTV channel number"),
      .desc     = N_("The OpenTV channel number as set by the provider."),
      .opts     = PO_RDONLY | PO_EXPERT,
      .off      = offsetof(mpegts_service_t, s_dvb_opentv_chnum),
    },
    {
      .type     = PT_U16,
      .id       = "srcid",
      .name     = N_("ATSC source ID"),
      .desc     = N_("The ATSC source ID as set by the provider."),
      .opts     = PO_RDONLY | PO_EXPERT,
      .off      = offsetof(mpegts_service_t, s_atsc_source_id),
    },
    {
      .type     = PT_STR,
      .id       = "svcname",
      .name     = N_("Service name"),
      .desc     = N_("The service name as set by the provider."),
      .opts     = PO_RDONLY,
      .off      = offsetof(mpegts_service_t, s_dvb_svcname),
    },
    {
      .type     = PT_STR,
      .id       = "provider",
      .name     = N_("Provider"),
      .desc     = N_("The provider's name."),
      .opts     = PO_RDONLY | PO_HIDDEN,
      .off      = offsetof(mpegts_service_t, s_dvb_provider),
    },
    {
      .type     = PT_STR,
      .id       = "streams",
      .name     = N_("Streams"),
      .desc     = N_("What the PMT of the service lists, stream by stream: "
                     "as tvheadend takes it, or - what it makes nothing "
                     "of - by its stream type. It tells what a service "
                     "carries, whatever its service type says."),
      .opts     = PO_RDONLY | PO_NOSAVE | PO_HIDDEN,
      .get      = mpegts_service_class_get_streams,
    },
    {
      .type     = PT_STR,
      .id       = "data",
      .name     = N_("Data"),
      .desc     = N_("What a service without sound and picture carries "
                     "for receivers, as its PMT tells: \"Software update\" "
                     "(a system software update, with the makers whose "
                     "receivers it is for: by name where the system has "
                     "the OUI list of the IEEE, else by OUI), \"HbbTV "
                     "application\" (a stream that signals HbbTV "
                     "applications; where its AIT was read - the option "
                     "\"hbbtv\" - with the name and the address of the "
                     "one the service starts by itself) or \"Data "
                     "carousel\" (a DSM-CC carousel of another kind). "
                     "Empty for any other service."),
      .opts     = PO_RDONLY | PO_NOSAVE | PO_HIDDEN,
      .get      = mpegts_service_class_get_data,
    },
    {
      .type     = PT_STR,
      .id       = "pmt_streams",
      .name     = N_("Streams of the PMT"),
      .desc     = N_("The streams of the PMT as it lists them: PID and "
                     "stream type, a comma between; behind a stream with "
                     "a data broadcast id that id and, for a software "
                     "update, the OUIs it tells; \":h\" behind one that "
                     "signals HbbTV applications; \":a\" and the "
                     "ancillary_data_identifier (hex) behind an audio "
                     "stream with an ancillary data descriptor, 40 for "
                     "RDS; \":r\" and table ids (hex, two digits each) "
                     "behind one with an RCS content descriptor (the "
                     "tables of the signalling of a return channel). The "
                     "last PMT sets it."),
      .opts     = PO_RDONLY | PO_HIDDEN | PO_EXPERT,
      .off      = offsetof(mpegts_service_t, s_pmt_streams),
    },
    {
      .type     = PT_STR,
      .id       = "ait_pids",
      .name     = N_("PIDs of an AIT"),
      .desc     = N_("The PIDs of private sections whose PMT entry does "
                     "not say they signal HbbTV applications, where an AIT "
                     "of HbbTV applications came all the same: tvheadend "
                     "takes them for HbbTV streams as those it says it "
                     "of. Decimal, a comma between."),
      .opts     = PO_RDONLY | PO_HIDDEN | PO_EXPERT,
      .off      = offsetof(mpegts_service_t, s_ait_pids),
    },
    {
      .type     = PT_INT,
      .id       = "rds_pty",
      .name     = N_("RDS programme type"),
      .desc     = N_("The programme type the RDS of the service told "
                     "last (PTY: news, pop music, oldies ...). A station "
                     "may change it with what is on; DAB services have it "
                     "from their FIG 0/17 (libdvbdab 2.13 on). None "
                     "when its RDS told none."),
      .opts     = PO_RDONLY | PO_EXPERT,
      .off      = offsetof(mpegts_service_t, s_rds_pty),
      .list     = mpegts_service_rds_pty_list,
    },
    {
      .type     = PT_STR,
      .id       = "cridauth",
      .name     = N_("CRID authority"),
      .desc     = N_("Content reference identifier authority."),
      .opts     = PO_RDONLY | PO_HIDDEN | PO_EXPERT,
      .off      = offsetof(mpegts_service_t, s_dvb_cridauth),
    },
    {
      .type     = PT_U16,
      .id       = "dvb_servicetype",
      .name     = N_("Service type"),
      .desc     = N_("The service type flag as defined by the DVB "
                     "specifications (e.g. 0x02 = radio, 0x11 = MPEG2 "
                     "HD TV, 0x19 = H.264 HD TV)"),
      .opts     = PO_RDONLY | PO_HIDDEN | PO_EXPERT,
      .off      = offsetof(mpegts_service_t, s_dvb_servicetype),
    },
    {
      .type     = PT_INT,
      .id       = "dvb_eit_processing",
      .name     = N_("EIT processing"),
      .desc     = N_("Which EIT sub-tables are accepted for this "
                     "service. Default defers to the global setting. "
                     "See Help for the full policy descriptions."),
      .doc      = prop_doc_eit_processing,
      .off      = offsetof(mpegts_service_t, s_dvb_eit_processing),
      .opts     = PO_EXPERT | PO_DOC_NLIST,
      .list     = mpegts_service_eit_processing_list,
    },
    {
      .type     = PT_INT,
      .id       = "dvb_subtitle_processing",
      .name     = N_("DVB Sub-title Processing"),
      .desc     = N_("Select action to be taken with the Sub-title "
                     "provided by the broadcaster: None; Save in Description; "
                     "Append to Description; Prepend to Description. "
                     "If the Description is empty, save, "
                     "append and prepend will replace the Description."),
      .off      = offsetof(mpegts_service_t, s_dvb_subtitle_processing),
      .opts     = PO_EXPERT | PO_DOC_NLIST,
      .list     = mpegts_service_subtitle_procesing,
    },
    {
      .type     = PT_BOOL,
      .id       = "dvb_ignore_matching_subtitle",
      .name     = N_("Skip Sub-title matches Title"),
      .desc     = N_("If the Sub-title and the Title contain identical content, "
                     "ignore the Sub-title and only save the Title."),
      .off      = offsetof(mpegts_service_t, s_dvb_ignore_matching_subtitle),
      .opts     = PO_EXPERT,
    },
    {
      .type     = PT_STR,
      .id       = "charset",
      .name     = N_("Character set"),
      .desc     = N_("The character encoding for this service (e.g. UTF-8)."),
      .off      = offsetof(mpegts_service_t, s_dvb_charset),
      .list     = dvb_charset_enum,
      .opts     = PO_EXPERT | PO_DOC_NLIST,
    },
    {
      .type     = PT_U16,
      .id       = "prefcapid",
      .name     = N_("Preferred CA PID"),
      .desc     = N_("The Preferred Conditional Access Packet "
                     "Identifier. Used for decrypting scrambled streams."),
      .off      = offsetof(mpegts_service_t, s_dvb_prefcapid),
      .opts     = PO_EXPERT,
    },
    {
      .type     = PT_INT,
      .id       = "prefcapid_lock",
      .name     = N_("Lock preferred CA PID"),
      .desc     = N_("The locking mechanism selection for The Preferred "
                     "Conditional Access Packet Identifier. See Help "
                     "for more information."),
      .off      = offsetof(mpegts_service_t, s_dvb_prefcapid_lock),
      .opts     = PO_EXPERT | PO_DOC_NLIST,
      .list     = mpegts_service_pref_capid_lock_list,
    },
    {
      .type     = PT_U16,
      .id       = "force_caid",
      .name     = N_("Force CA ID (e.g. 0x2600)"),
      .desc     = N_("Force usage of the entered CA ID on this service."),
      .off      = offsetof(mpegts_service_t, s_dvb_forcecaid),
      .opts     = PO_EXPERT | PO_HEXA,
    },
#if ENABLE_CONSTCW
    {
      .type     = PT_BOOL,
      .id       = "const_key",
      .name     = N_("Constant key"),
      .desc     = N_("A constant key (BISS) is kept for this service: a "
                     "CA client of its own holds it."),
      .get      = mpegts_service_class_get_const_key,
      .opts     = PO_RDONLY | PO_NOSAVE | PO_EXPERT,
    },
#endif
#if ENABLE_DECAP
    {
      .type     = PT_STR,
      .id       = "stream_logo",
      .name     = N_("Station logo from the stream"),
      .desc     = N_("The file of the station logo the stream sent for "
                     "this service."),
      .off      = offsetof(mpegts_service_t, s_stream_logo),
      .opts     = PO_RDONLY | PO_HIDDEN | PO_EXPERT,
    },
#endif
    {
      .type     = PT_INT,
      .id       = "pts_shift",
      .name     = N_("Shift PTS (ms)"),
      .desc     = N_("Add this value to PTS for the teletext subtitles. The time value is in milliseconds and may be negative."),
      .off      = offsetof(mpegts_service_t, s_pts_shift),
      .opts     = PO_EXPERT,
    },
    {
      .type     = PT_TIME,
      .id       = "created",
      .name     = N_("Created"),
      .desc     = N_("When the service was first identified and recorded."),
      .off      = offsetof(mpegts_service_t, s_dvb_created),
      .opts     = PO_ADVANCED | PO_RDONLY,
    },
    {
      .type     = PT_TIME,
      .id       = "last_seen",
      .name     = N_("Last seen"),
      .desc     = N_("When the service was last seen during a mux scan."),
      .off      = offsetof(mpegts_service_t, s_dvb_last_seen),
      .opts     = PO_ADVANCED | PO_RDONLY,
    },
    {
      .type     = PT_INT,
      .id       = "listed",
      .name     = N_("Listed in"),
      .desc     = N_("Which tables of its own transponder listed the "
                     "service at the last scan that read both the PAT "
                     "and the SDT whole. In the SDT only: it has no PMT "
                     "- a channel that is not on air. In the PAT only: "
                     "the SDT does not describe it (no name, no type)."),
      .off      = offsetof(mpegts_service_t, s_dvb_listed),
      .list     = mpegts_service_class_listed_enum,
      .opts     = PO_ADVANCED | PO_RDONLY | PO_HIDDEN | PO_DOC_NLIST,
    },
    {},
  }
};

/* **************************************************************************
 * Class methods
 * *************************************************************************/

/*
 * Check the service is enabled
 */
static int
mpegts_service_is_enabled(service_t *t, int flags)
{
  mpegts_service_t *s = (mpegts_service_t*)t;
  mpegts_mux_t *mm    = s->s_dvb_mux;
  if (!s->s_verified) return 0;
  return mm->mm_is_enabled(mm) ? s->s_enabled : 0;
}

static int
mpegts_service_is_enabled_raw(service_t *t, int flags)
{
  mpegts_service_t *s = (mpegts_service_t*)t;
  mpegts_mux_t *mm    = s->s_dvb_mux;
  return mm->mm_is_enabled(mm) ? s->s_enabled : 0;
}

/*
 * Save
 */
static htsmsg_t *
mpegts_service_config_save ( service_t *t, char *filename, size_t fsize )
{
  if (filename == NULL) {
    htsmsg_t *e = htsmsg_create_map();
    service_save(t, e);
    return e;
  }
  idnode_changed(&((mpegts_service_t *)t)->s_dvb_mux->mm_id);
  return NULL;
}

/*
 * Service instance list
 */
static int
mpegts_service_enlist_raw
  ( service_t *t, tvh_input_t *ti, struct service_instance_list *sil,
    int flags, int weight )
{
  int p, w, r, low, way, later, added = 0, errcnt = 0;
  mpegts_service_t      *s = (mpegts_service_t*)t;
  mpegts_input_t        *mi;
  mpegts_mux_t          *m = s->s_dvb_mux;
  mpegts_mux_instance_t *mmi;
  service_instance_t    *si;

  assert(s->s_source_type == S_MPEG_TS);

  /* Create instances */
  m->mm_create_instances(m);

  /* Enlist available */
  LIST_FOREACH(mmi, &m->mm_instances, mmi_mux_link) {
    if (mmi->mmi_tune_failed)
      continue;

    mi = mmi->mmi_input;

    if (ti && (tvh_input_t *)mi != ti)
      continue;

    r = mi->mi_is_enabled(mi, mmi->mmi_mux, flags, weight);
    if (r == MI_IS_ENABLED_NEVER) {
      tvhtrace(LS_MPEGTS, "enlist: input %p not enabled for mux %p service %s weight %d flags %x",
                          mi, mmi->mmi_mux, s->s_nicename, weight, flags);
      continue;
    }
    if (r == MI_IS_ENABLED_RETRY) {
      /* temporary error - retry later */
      tvhtrace(LS_MPEGTS, "enlist: input %p postponed for mux %p service %s weight %d flags %x",
                          mi, mmi->mmi_mux, s->s_nicename, weight, flags);
      errcnt++;
      continue;
    }

    /* Set weight to -1 (forced) for already active mux */
    low = 0;
    if (mmi->mmi_mux->mm_active == mmi) {
      w = -1;
      p = -1;
      tvh_mutex_lock(&mi->mi_output_lock);
      low = mpegts_mux_instance_weight(mmi) < SUBSCRIPTION_PRIO_MIN;
      tvh_mutex_unlock(&mi->mi_output_lock);
    } else {
      w = mi->mi_get_weight(mi, mmi->mmi_mux, flags, weight);
      p = mi->mi_get_priority(mi, mmi->mmi_mux, flags);
      if (w > 0 && mi->mi_free_weight &&
          weight >= mi->mi_free_weight && w < mi->mi_free_weight)
        w = 0;
    }

    si = service_instance_add(sil, t, mi->mi_instance, mi->mi_name, p, w);
    si->si_tuned_low = low;
    later = 0;
    way = mi->mi_tune_path ? mi->mi_tune_path(mi, mmi->mmi_mux, flags, weight, &later)
                           : MM_PATH_NONE;
    service_instance_set_way(si, way, later);
    added++;
  }

  return added ? 0 : (errcnt ? SM_CODE_NO_FREE_ADAPTER : 0);
}

/*
 * Service instance list
 */
static int
mpegts_service_enlist
  ( service_t *t, tvh_input_t *ti, struct service_instance_list *sil,
    int flags, int weight )
{
  const uint16_t pid = t->s_components.set_pmt_pid;

  /* invalid PMT */
  if (pid != SERVICE_PMT_AUTO && (pid <= 0 || pid >= 8191))
    return SM_CODE_INVALID_SERVICE;

  return mpegts_service_enlist_raw(t, ti, sil, flags, weight);
}

/*
 * Start service
 */
static int
mpegts_service_start(service_t *t, int instance, int weight, int flags)
{
  int r;
  mpegts_service_t      *s = (mpegts_service_t*)t;
  mpegts_mux_t          *m = s->s_dvb_mux;
  mpegts_mux_instance_t *mmi;

  /* Validate */
  assert(s->s_status      == SERVICE_IDLE);
  assert(s->s_source_type == S_MPEG_TS);
  lock_assert(&global_lock);

  /* Find */
  LIST_FOREACH(mmi, &m->mm_instances, mmi_mux_link)
    if (mmi->mmi_input->mi_instance == instance)
      break;
  assert(mmi != NULL);
  if (mmi == NULL)
    return SM_CODE_UNDEFINED_ERROR;

  /* Start Mux (the flags are those of the subscription the mux starts
   * for: one that joins it running does not change them) */
  mmi->mmi_start_weight = weight;
  if (m->mm_active == NULL)
    mmi->mmi_start_flags = flags;
  r = mpegts_mux_instance_start(&mmi, t, weight, flags);

  /* Start */
  if (!r) {

    /* Open service */
    s->s_dvb_subscription_flags = flags;
    s->s_dvb_subscription_weight = weight;
    mmi->mmi_input->mi_open_service(mmi->mmi_input, s, flags, 1, weight);
#if ENABLE_DVBBUFFER
    /* mux use by viewers: the recently used muxes stay warm */
    dvbbuffer_service_used(s, 1);
#endif
  }

  return r;
}

/*
 * Stop service
 */
static void
mpegts_service_stop(service_t *t)
{
  mpegts_service_t *s  = (mpegts_service_t*)t;
  mpegts_input_t   *i  = s->s_dvb_active_input;

  /* Validate */
  assert(s->s_source_type == S_MPEG_TS);
  lock_assert(&global_lock);

  /* Stop */
  if (i)
    i->mi_close_service(i, s);

#if ENABLE_DVBBUFFER
  dvbbuffer_service_used(s, -1);
#endif

  /* Save some memory */
  sbuf_free(&s->s_tsbuf);
}

/*
 * Refresh
 */
static void
mpegts_service_refresh(service_t *t)
{
  mpegts_service_t *s = (mpegts_service_t*)t;
  mpegts_input_t   *i = s->s_dvb_active_input;

  /* Validate */
  assert(s->s_source_type == S_MPEG_TS);
  assert(i != NULL);
  lock_assert(&global_lock);

  /* Re-open */
  i->mi_open_service(i, s, s->s_dvb_subscription_flags, 0, s->s_dvb_subscription_weight);
}

/*
 * Source info
 */
static void
mpegts_service_setsourceinfo(service_t *t, source_info_t *si)
{
  char buf[256];
  mpegts_service_t      *s = (mpegts_service_t*)t;
  mpegts_mux_t          *m = s->s_dvb_mux;

  /* Validate */
  assert(s->s_source_type == S_MPEG_TS);

  /* Update */
  memset(si, 0, sizeof(struct source_info));
  si->si_type = S_MPEG_TS;

  uuid_duplicate(&si->si_network_uuid, &m->mm_network->mn_id.in_uuid);
  uuid_duplicate(&si->si_mux_uuid, &m->mm_id.in_uuid);

  if(m->mm_network->mn_network_name != NULL)
    si->si_network = tvh_strdup(m->mm_network->mn_network_name);
  mpegts_network_get_type_str(m->mm_network, buf, sizeof(buf));
  si->si_network_type = tvh_strdup(buf);

  m->mm_display_name(m, buf, sizeof(buf));
  si->si_mux = tvh_strdup(buf);

  if(s->s_dvb_active_input) {
    mpegts_input_t *mi = s->s_dvb_active_input;
    uuid_duplicate(&si->si_adapter_uuid, &mi->ti_id.in_uuid);
    mi->mi_display_name(mi, buf, sizeof(buf));
    si->si_adapter = tvh_strdup(buf);
  }

  if(s->s_dvb_provider != NULL)
    si->si_provider = tvh_strdup(s->s_dvb_provider);

  if(s->s_dvb_svcname != NULL)
    si->si_service = tvh_strdup(s->s_dvb_svcname);

  if(!strempty(s->s_variant))
    si->si_variant = tvh_strdup(s->s_variant);

#if ENABLE_MPEGTS_DVB
 if(m->mm_network != NULL && m->mm_network->mn_satpos != INT_MAX) {
    dvb_sat_position_to_str(m->mm_network->mn_satpos, buf, sizeof(buf));
    si->si_satpos = tvh_strdup(buf);
  }
#endif

  si->si_tsid = m->mm_tsid;
  si->si_onid = m->mm_onid;
  si->si_sid  = service_id16(s);
  si->si_dvb_ids = m->mm_onid != MPEGTS_ONID_NONE && m->mm_tsid != MPEGTS_TSID_NONE &&
                   si->si_sid != 0;
}

/*
 * Grace period
 */
static int
mpegts_service_grace_period(service_t *t)
{
  int r = 0;
  mpegts_service_t *ms = (mpegts_service_t*)t;
  mpegts_mux_t     *mm = ms->s_dvb_mux;
  mpegts_input_t   *mi = ms->s_dvb_active_input;
  assert(mi != NULL);

  if (mi && mi->mi_get_grace)
    r = mi->mi_get_grace(mi, mm);
  
  return r ?: 10;  
}

/*
 * Channel number
 */
int64_t
mpegts_service_channel_number ( service_t *s )
{
  mpegts_service_t *ms = (mpegts_service_t*)s;
  int64_t r = 0;

  if (!ms->s_dvb_mux->mm_network->mn_ignore_chnum) {
    r = ms->s_dvb_channel_num * CHANNEL_SPLIT + ms->s_dvb_channel_minor;
    if (r <= 0)
      r = ms->s_dvb_opentv_chnum * CHANNEL_SPLIT;
  }
  if (r <= 0 && ms->s_dvb_mux->mm_network->mn_sid_chnum)
    r = service_id16(ms) * CHANNEL_SPLIT;
  return r;
}

/*
 * A service of a sub-mux whose stream does not name it (no SDT: a radio
 * station RDS names not) is called as its sub-mux is, with its service id
 * when other services of the sub-mux have no name either. Not saved as its
 * service name: the SDT name is taken when one comes.
 */
static const char *
mpegts_service_channel_name ( service_t *s )
{
  mpegts_service_t *ms = (mpegts_service_t*)s;
#if ENABLE_DECAP
  mpegts_mux_t *mm = ms->s_dvb_mux;
  mpegts_service_t *o;
  char buf[sizeof(ms->s_sub_name)];
  size_t l;

  if ((ms->s_dvb_svcname == NULL || ms->s_dvb_svcname[0] == '\0') &&
      mm != NULL && mpegts_mux_is_submux(mm)) {
    mpegts_submux_label(mm, buf, sizeof(buf));
    if (buf[0]) {
      LIST_FOREACH(o, &mm->mm_services, s_dvb_mux_link)
        if (o != ms && (o->s_dvb_svcname == NULL || o->s_dvb_svcname[0] == '\0'))
          break;
      if (o != NULL && (l = strlen(buf)) + 1 < sizeof(buf))
        snprintf(buf + l, sizeof(buf) - l, " %u", service_id16(ms));
      if (strcmp(buf, ms->s_sub_name))
        strlcpy(ms->s_sub_name, buf, sizeof(ms->s_sub_name));
      return ms->s_sub_name;
    }
  }
#endif
  return ms->s_dvb_svcname;
}

static const char *
mpegts_service_source ( service_t *s )
{
#if ENABLE_MPEGTS_DVB
  mpegts_service_t *ms = (mpegts_service_t*)s;
  const idclass_t *mux_idc = ms->s_dvb_mux->mm_id.in_class;
  if (mux_idc == &dvb_mux_dvbs_class)   return "DVB-S";
  if (mux_idc == &dvb_mux_dvbc_class)   return "DVB-C";
  if (mux_idc == &dvb_mux_dvbt_class)   return "DVB-T";
  if (mux_idc == &dvb_mux_atsc_t_class) return "ATSC-T";
  if (mux_idc == &dvb_mux_atsc_c_class) return "ATSC-C";
  if (mux_idc == &dvb_mux_isdb_t_class) return "ISDB-T";
  if (mux_idc == &dvb_mux_isdb_c_class) return "ISDB-C";
  if (mux_idc == &dvb_mux_isdb_s_class) return "ISDB-S";
  if (mux_idc == &dvb_mux_dtmb_class)   return "DTMB";
  if (mux_idc == &dvb_mux_dab_class)    return "DAB";
#endif
  return NULL;
}

static const char *
mpegts_service_provider_name ( service_t *s )
{
  return ((mpegts_service_t*)s)->s_dvb_provider;
}

#if ENABLE_MPEGTS_DVB
static int
mpegts_picon_mux_isvalid(dvb_mux_t *mux, int orbital_position)
{
  switch (mux->mm_onid) {
    case 0:
    case 0x1111:
      return 0;
    case 1:
      return orbital_position == 192;
    case 0x00B1:
      return mux->mm_tsid != 0x00B0;
    case 0x0002:
      return abs(orbital_position-282) < 6;
    default:
      return mux->mm_tsid < 0xFF00;
  }
}
#endif

static const char *
mpegts_service_channel_icon ( service_t *s )
{
#if ENABLE_DECAP
  /* the logo its stream sent */
  const char *logo = mpegts_logo_service_icon((mpegts_service_t *)s);
  if (logo)
    return logo;
#endif
  /* DVB? */
#if ENABLE_MPEGTS_DVB
  mpegts_service_t *ms = (mpegts_service_t*)s;
  extern const idclass_t dvb_mux_class;
  if (ms->s_dvb_mux &&
      idnode_is_instance(&ms->s_dvb_mux->mm_id, &dvb_mux_class)) {
    int32_t hash = 0;
    dvb_mux_t *mmd = (dvb_mux_t*)ms->s_dvb_mux;
    int pos;

    switch (mmd->lm_tuning.dmc_fe_type) {
      case DVB_TYPE_S:
        if ((pos = dvb_network_get_orbital_pos(mmd->mm_network)) == INT_MAX)
          return NULL;
        if (pos < -1800 || pos > 1800)
          return NULL;
        hash = (pos >= 0 ? pos : 3600 + pos) << 16;
        if (!mpegts_picon_mux_isvalid(mmd, pos))
          hash |= ((mmd->lm_tuning.dmc_fe_freq / 1000) & 0x7fff) |
                  (mmd->lm_tuning.u.dmc_fe_qpsk.orbital_pos == DVB_POLARISATION_HORIZONTAL ? 0x8000 : 0);
        break;
      case DVB_TYPE_C:
      case DVB_TYPE_ATSC_C:
        hash = 0xFFFF0000;
        break;
      case DVB_TYPE_T:
        hash = 0xEEEE0000;
        break;
      case DVB_TYPE_ATSC_T:
        hash = 0xDDDD0000;
        break;
      default:
        return NULL;
    }

    snprintf(prop_sbuf, PROP_SBUF_LEN,
             "picon://1_0_%X_%X_%X_%X_%X_0_0_0.png",
             config.picon_scheme == PICON_ISVCTYPE ? 1 : ms->s_dvb_servicetype,
             service_id16(ms),
             ms->s_dvb_mux->mm_tsid,
             ms->s_dvb_mux->mm_onid,
             hash);
    return prop_sbuf;
  }
#endif

  return NULL;
}

#if ENABLE_MPEGTS_DVB
static int
mpegts_service_match_network(mpegts_network_t *mn, uint32_t hash, const idclass_t *idc)
{
  int pos, pos2;

  if (idc != &dvb_mux_dvbs_class) return 1;
  pos = hash >> 16;
  if (pos > 3600 || pos < 0) return 0;
  pos = pos <= 1800 ? pos : pos - 3600;
  if ((pos2 = dvb_network_get_orbital_pos(mn)) == INT_MAX) return 0;
  return deltaI32(pos, pos2) <= 20;
}
#endif

#if ENABLE_MPEGTS_DVB
static int
mpegts_service_match_mux(dvb_mux_t *mm, uint32_t hash, const idclass_t *idc)
{
  extern const idclass_t dvb_mux_dvbs_class;
  dvb_mux_t *mmd;
  int freq, pol;

  if ((hash & 0xffff) == 0) return 1;
  if (idc != &dvb_mux_dvbs_class) return 0;
  freq = (hash & 0x7fff) * 1000;
  pol = (hash & 0x8000) ? DVB_POLARISATION_HORIZONTAL : DVB_POLARISATION_VERTICAL;
  mmd = mm;
  return mmd->lm_tuning.u.dmc_fe_qpsk.orbital_pos == pol &&
         deltaU32(mmd->lm_tuning.dmc_fe_freq, freq) < 2000;
}
#endif

service_t *
mpegts_service_find_e2(uint32_t stype, uint32_t sid, uint32_t tsid,
                       uint32_t onid, uint32_t hash)
{
#if ENABLE_MPEGTS_DVB
  mpegts_network_t *mn;
  mpegts_mux_t *mm;
  mpegts_service_t *s;
  const idclass_t *idc;

  lock_assert(&global_lock);

  switch (hash & 0xFFFF0000) {
  case 0xFFFF0000: idc = &dvb_mux_dvbc_class; break;
  case 0xEEEE0000: idc = &dvb_mux_dvbt_class; break;
  case 0xDDDD0000: idc = &dvb_mux_atsc_t_class; break;
  default:         idc = &dvb_mux_dvbs_class; break;
  }
  LIST_FOREACH(mn, &mpegts_network_all, mn_global_link) {
    if (!idnode_is_instance(&mn->mn_id, &dvb_network_class)) continue;
    if (dvb_network_mux_class(mn) != idc) continue;
    if (!mpegts_service_match_network(mn, hash, idc)) continue;
    LIST_FOREACH(mm, &mn->mn_muxes, mm_network_link) {
      if (!idnode_is_instance(&mm->mm_id, idc)) continue;
      if (mm->mm_tsid != tsid || mm->mm_onid != onid) continue;
      if (!mpegts_service_match_mux((dvb_mux_t *)mm, hash, idc)) continue;
      LIST_FOREACH(s, &mm->mm_services, s_dvb_mux_link)
        if (service_id16(s) == sid)
          return (service_t *)s;
    }
  }
#endif
  return NULL;
}

static void
mpegts_service_mapped ( service_t *t )
{
  epggrab_ota_queue_mux(((mpegts_service_t *)t)->s_dvb_mux);
}

void
mpegts_service_unref ( service_t *t )
{
  mpegts_service_t *ms = (mpegts_service_t*)t;

  free(ms->s_dvb_svcname);
  free(ms->s_dvb_provider);
  free(ms->s_ait_pids);
  free(ms->s_dvb_cridauth);
  free(ms->s_dvb_charset);
  free(ms->s_stream_logo);
  free(ms->s_pmt_streams);
}

void
mpegts_service_delete ( service_t *t, int delconf )
{
  mpegts_service_t *ms = (mpegts_service_t*)t, *mms;
  mpegts_mux_t     *mm = t->s_type == STYPE_STD ? ms->s_dvb_mux : NULL;

  if (mm)
    idnode_changed(&mm->mm_id);

#if ENABLE_DECAP
  if (delconf)
    mpegts_logo_service_delete(ms);
#endif
#if ENABLE_CONSTCW
  if (delconf)
    constcw_service_deleted(t);
#endif

  /* Close its tables, they would still write to the service */
  if (mm)
    dvb_hbbtv_tables_close(ms, 1);

  /* Free memory */
  if (t->s_type == STYPE_STD)
    LIST_REMOVE(ms, s_dvb_mux_link);
  sbuf_free(&ms->s_tsbuf);

  /* Remove master/slave linking */
  while (ms->s_masters.is_count > 0) {
    mms = (mpegts_service_t *)ms->s_masters.is_array[0];
    mms->s_unlink(mms, ms);
  }
  idnode_set_clear(&ms->s_masters);
  idnode_set_clear(&ms->s_slaves);

  /* Remove PID lists */
  mpegts_pid_destroy(&ms->s_pids);
  mpegts_pid_destroy(&ms->s_slaves_pids);

  // Note: the ultimate deletion and removal from the idnode list
  //       is done in service_destroy
}

static int
mpegts_service_satip_source ( service_t *t )
{
  mpegts_service_t *ms = (mpegts_service_t*)t;
  mpegts_network_t *mn = ms->s_dvb_mux ? ms->s_dvb_mux->mm_network : NULL;
  return mn ? mn->mn_satip_source : -1;
}

static mpegts_apids_t *
mpegts_service_pid_list_ ( service_t *t, void *owner )
{
  mpegts_service_t *ms = (mpegts_service_t*)t;
  mpegts_apids_t *pids = NULL;
  mpegts_input_t *mi = ms->s_dvb_active_input;
  mpegts_mux_t *mm;
  mpegts_pid_sub_t *mps;
  mpegts_pid_t *mp;

  if (mi == NULL) return NULL;
  tvh_mutex_lock(&mi->mi_output_lock);
  mm = ms->s_dvb_mux;
  RB_FOREACH(mp, &mm->mm_pids, mp_link) {
    RB_FOREACH(mps, &mp->mp_subs, mps_link) {
      if (owner == NULL || mps->mps_owner == owner) {
        if (pids == NULL)
          pids = mpegts_pid_alloc();
        mpegts_pid_add(pids, mp->mp_pid, 0);
        break;
      }
    }
  }
  tvh_mutex_unlock(&mi->mi_output_lock);
  return pids;
}

static mpegts_apids_t *
mpegts_service_pid_list ( service_t *t )
{
  return mpegts_service_pid_list_(t, t);
}

static void
mpegts_service_memoryinfo ( service_t *t, int64_t *size )
{
  mpegts_service_t *ms = (mpegts_service_t*)t;
  *size += sizeof(*ms);
  *size += tvh_strlen(ms->s_nicename);
  *size += tvh_strlen(ms->s_dvb_svcname);
  *size += tvh_strlen(ms->s_dvb_provider);
  *size += tvh_strlen(ms->s_dvb_cridauth);
  *size += tvh_strlen(ms->s_dvb_charset);
}

static int
mpegts_service_unseen( service_t *t, const char *type, time_t before )
{
  mpegts_service_t *ms = (mpegts_service_t*)t;
  int pat = type && strcasecmp(type, "pat") == 0;
  if (pat && ms->s_auto != SERVICE_AUTO_PAT_MISSING) return 0;
  return ms->s_dvb_last_seen < before;
}

/* **************************************************************************
 * Creation/Location
 * *************************************************************************/

/*
 * Create service
 */
mpegts_service_t *
mpegts_service_create0
  ( mpegts_service_t *s, const idclass_t *class, const char *uuid,
    mpegts_mux_t *mm, uint16_t sid, uint16_t pmt_pid, htsmsg_t *conf )
{
  int r;
  mpegts_network_t *mn = mm->mm_network;
  time_t dispatch_clock = gclk();

  /* defaults for older version */
  s->s_dvb_created = dispatch_clock;
  if (!conf) {
    if (sid)     s->s_components.set_service_id = sid;
    if (pmt_pid) s->s_components.set_pmt_pid = pmt_pid;
  }

  if (service_create0((service_t*)s, STYPE_STD, class, uuid,
                      S_MPEG_TS, conf) == NULL)
    return NULL;

  /* Create */
  sbuf_init(&s->s_tsbuf);
  if (conf) {
    if (s->s_dvb_last_seen > gclk()) /* sanity check */
      s->s_dvb_last_seen = gclk();
  }
  s->s_dvb_mux        = mm;
  if ((r = dvb_servicetype_lookup(s->s_dvb_servicetype)) != -1)
    s->s_servicetype = r;
  LIST_INSERT_HEAD(&mm->mm_services, s, s_dvb_mux_link);
  
  s->s_delete         = mpegts_service_delete;
  s->s_unref          = mpegts_service_unref;
  s->s_is_enabled     = mpegts_service_is_enabled;
  s->s_config_save    = mpegts_service_config_save;
  s->s_enlist         = mpegts_service_enlist;
  s->s_start_feed     = mpegts_service_start;
  s->s_stop_feed      = mpegts_service_stop;
  s->s_refresh_feed   = mpegts_service_refresh;
  s->s_setsourceinfo  = mpegts_service_setsourceinfo;
  s->s_grace_period   = mpegts_service_grace_period;
  s->s_channel_number = mpegts_service_channel_number;
  s->s_channel_name   = mpegts_service_channel_name;
  s->s_source         = mpegts_service_source;
  s->s_provider_name  = mpegts_service_provider_name;
  s->s_channel_icon   = mpegts_service_channel_icon;
  s->s_mapped         = mpegts_service_mapped;
  s->s_satip_source   = mpegts_service_satip_source;
  s->s_pid_list       = mpegts_service_pid_list;
  s->s_memoryinfo     = mpegts_service_memoryinfo;
  s->s_unseen         = mpegts_service_unseen;

  tvh_mutex_lock(&s->s_stream_mutex);
  service_make_nicename((service_t*)s);
  tvh_mutex_unlock(&s->s_stream_mutex);

  tvhdebug(LS_MPEGTS, "%s - add service %04X %s",
           mm->mm_nicename, service_id16(s), s->s_dvb_svcname);

  /* Bouquet */
  mpegts_network_bouquet_trigger(mn, 1);

  /* Notification */
  idnode_notify_changed(&mm->mm_id);
  idnode_notify_changed(&mm->mm_network->mn_id);

  /* Save the create time */
  if (s->s_dvb_created == dispatch_clock)
    service_request_save((service_t *)s);

  return s;
}

/*
 * The PIDs of its PMT a service carries for sub-muxes
 */
/* whether the PMT of the service had the PID when it was read last
 * (s_pmt_streams: "pid:type,pid:type"; kept with the service, so known
 * before its PMT is read again). With s_stream_mutex */
int
mpegts_service_pmt_lists ( const mpegts_service_t *s, uint16_t pid )
{
  const char *p = s->s_pmt_streams;
  char *end;

  while (p && *p) {
    if (strtol(p, &end, 10) == pid && *end == ':')
      return 1;
    p = strchr(end, ',');
    if (p)
      p++;
  }
  return 0;
}

static int
mpegts_service_carried_index ( const mpegts_service_t *s, uint16_t pid )
{
  int i;

  for (i = 0; i < s->s_carried_count; i++)
    if (s->s_carried_pids[i] == pid)
      return i;
  return -1;
}

void
mpegts_service_carry ( mpegts_service_t *s, const uint16_t *pids, int n )
{
  elementary_stream_t *st;
  int i, k, restart = 0;

  lock_assert(&global_lock);
  tvh_mutex_lock(&s->s_stream_mutex);
  for (i = 0; i < n; i++) {
    if ((k = mpegts_service_carried_index(s, pids[i])) >= 0) {
      if (s->s_carried_refs[k] < 255)
        s->s_carried_refs[k]++;
    } else if (s->s_carried_count < MPEGTS_SERVICE_CARRIED) {
      s->s_carried_pids[s->s_carried_count] = pids[i];
      s->s_carried_refs[s->s_carried_count++] = 1;
    } else {
      tvhwarn(LS_MPEGTS, "%s - carries %d PIDs for sub-muxes already, not PID %d too",
              s->s_nicename, MPEGTS_SERVICE_CARRIED, pids[i]);
      continue;
    }
    /* a PID its PMT has is a stream of the service at once, as the PMT makes
     * it one when it is read the next time (dvb_psi_parse_pmt). A service
     * that starts without it tells its CA client the stream only when it
     * runs already: a second CA PMT right after the first, and OSCam gave
     * no key to it then (a constant one, BISS). A running service starts
     * anew for it, as for a PMT that changed (its PMT monitor reads an
     * unchanged PMT not again): the other sub-muxes of it miss a moment */
    if (mpegts_service_pmt_lists(s, pids[i])) {
      st = elementary_stream_find(&s->s_components, pids[i]);
      if (st == NULL || st->es_type != SCT_PRIVATE) {
        if (st == NULL) {
          elementary_stream_create(&s->s_components, pids[i], SCT_PRIVATE);
        } else {
          st->es_type = SCT_PRIVATE;
          elementary_stream_make_nicename(st, s->s_components.set_nicename);
        }
        restart |= s->s_status == SERVICE_RUNNING;
      }
    }
  }
  /* a data service has no audio or video its PMT would verify it by: what
   * it carries does, from now on (its PMT is read when it starts) */
  if (s->s_carried_count)
    s->s_verified = 1;
  tvh_mutex_unlock(&s->s_stream_mutex);
  if (restart) {
    tvhinfo(LS_MPEGTS, "%s - starts anew with a stream a sub-mux needs", s->s_nicename);
    service_restart((service_t *)s);
  }
}

/* (the stream stays until the PMT is read again: one more PID filtered
 * does no harm, a restart for it would) */
void
mpegts_service_uncarry ( mpegts_service_t *s, const uint16_t *pids, int n )
{
  int i, k;

  tvh_mutex_lock(&s->s_stream_mutex);
  for (i = 0; i < n; i++) {
    if ((k = mpegts_service_carried_index(s, pids[i])) < 0 || --s->s_carried_refs[k] > 0)
      continue;
    s->s_carried_count--;
    memmove(&s->s_carried_pids[k], &s->s_carried_pids[k + 1],
            (s->s_carried_count - k) * sizeof(s->s_carried_pids[0]));
    memmove(&s->s_carried_refs[k], &s->s_carried_refs[k + 1],
            (s->s_carried_count - k) * sizeof(s->s_carried_refs[0]));
  }
  tvh_mutex_unlock(&s->s_stream_mutex);
}

int
mpegts_service_carries ( const mpegts_service_t *s, uint16_t pid )
{
  return mpegts_service_carried_index(s, pid) >= 0;
}

/*
 * Find service
 */
mpegts_service_t *
mpegts_service_find
  ( mpegts_mux_t *mm, uint16_t sid, uint16_t pmt_pid, 
    int create, int *save )
{
  mpegts_service_t *s;

  /* Validate */
  lock_assert(&global_lock);

  if (mm->mm_sid_filter > 0 && sid != mm->mm_sid_filter)
    return NULL;

  /* Find existing service */
  LIST_FOREACH(s, &mm->mm_services, s_dvb_mux_link) {
    if (service_id16(s) == sid) {
      if (pmt_pid && pmt_pid != s->s_components.set_pmt_pid) {
        s->s_components.set_pmt_pid = pmt_pid;
        if (s->s_pmt_mon)
          mpegts_input_open_pmt_monitor(mm, s);
        if (save) *save = 1;
      }
      if (create) {
        if ((save && *save) || s->s_dvb_last_seen + 3600 < gclk()) {
          s->s_dvb_last_seen = gclk();
          if (save) *save = 1;
        }
      }
      return s;
    }
  }

  /* Create */
  if (create) {
    s = mm->mm_network->mn_create_service(mm, sid, pmt_pid);
    s->s_dvb_created = s->s_dvb_last_seen = gclk();
    if (save) *save = 1;
  }

  return s;
}

/*
 * Find PID
 */
mpegts_service_t *
mpegts_service_find_by_pid ( mpegts_mux_t *mm, int pid )
{
  mpegts_service_t *s;

  lock_assert(&global_lock);

  /* Find existing service */
  LIST_FOREACH(s, &mm->mm_services, s_dvb_mux_link) {
    tvh_mutex_lock(&s->s_stream_mutex);
    if (pid == s->s_components.set_pmt_pid ||
        pid == s->s_components.set_pcr_pid)
      goto ok;
    if (elementary_stream_find(&s->s_components, pid))
      goto ok;
    tvh_mutex_unlock(&s->s_stream_mutex);
  }
  return NULL;
ok:
  tvh_mutex_unlock(&s->s_stream_mutex);
  return s;
}

/*
 * Auto-enable service
 */
void
mpegts_service_autoenable( mpegts_service_t *s, const char *where )
{
  if (!s->s_enabled && s->s_auto == SERVICE_AUTO_PAT_MISSING) {
    tvhinfo(LS_MPEGTS, "enabling service %s [sid %04X/%d] (found in %s)",
            s->s_nicename,
            service_id16(s),
            service_id16(s),
            where);
    service_set_enabled((service_t *)s, 1, SERVICE_AUTO_NORMAL);
  }
  s->s_dvb_check_seen = gclk();
}

/*
 * Raw MPEGTS Service
 */

const idclass_t mpegts_service_raw_class =
{
  .ic_super      = &service_raw_class,
  .ic_class      = "mpegts_raw_service",
  .ic_caption    = N_("MPEG-TS raw service"),
  .ic_properties = NULL
};

static void
mpegts_service_raw_setsourceinfo(service_t *t, source_info_t *si)
{
  mpegts_service_setsourceinfo(t, si);

  free(si->si_service);
  si->si_service = tvh_strdup("Raw PID Subscription");
}

static int
mpegts_service_raw_update_pids(mpegts_service_t *t, mpegts_apids_t *pids)
{
  mpegts_input_t *mi = t->s_dvb_active_input;
  mpegts_mux_t *mm = t->s_dvb_mux;
  mpegts_apids_t *p, *x;
  mpegts_apids_t add, del;
  mpegts_apid_t *pi;
  int i;

  lock_assert(&global_lock);
  if (pids) {
    p = tvh_calloc(1, sizeof(*p));
    mpegts_pid_init(p);
    mpegts_pid_copy(p, pids);
  } else
    p = NULL;
  if (mi && mm) {
    tvh_mutex_lock(&mi->mi_output_lock);
    tvh_mutex_lock(&t->s_stream_mutex);
    x = t->s_pids;
    t->s_pids = p;
    if (pids && !pids->all && x && x->all) {
      mpegts_input_close_pid(mi, mm, MPEGTS_FULLMUX_PID, MPS_RAW | MPS_ALL, t);
      mpegts_input_close_pids(mi, mm, t, 1);
      /* (the PIDs of the new list: the old one was "all", it has none) */
      for (i = 0; i < p->count; i++) {
        pi = &p->pids[i];
        mpegts_input_open_pid(mi, mm, pi->pid, MPS_RAW, pi->weight, t, 0);
      }
    } else {
      if (pids && pids->all) {
        mpegts_input_close_pids(mi, mm, t, 1);
        /* (with MPS_ALL, as mpegts_input_open_service does: without it the
         * packets of a PID another subscriber has opened do not come) */
        mpegts_input_open_pid(mi, mm, MPEGTS_FULLMUX_PID, MPS_RAW | MPS_ALL, MPS_WEIGHT_RAW, t, 0);
      } else {
        mpegts_pid_compare(p, x, &add, &del);
        for (i = 0; i < del.count; i++) {
          pi = &del.pids[i];
          mpegts_input_close_pid(mi, mm, pi->pid, MPS_RAW, t);
        }
        for (i = 0; i < add.count; i++) {
          pi = &add.pids[i];
          mpegts_input_open_pid(mi, mm, pi->pid, MPS_RAW, pi->weight, t, 0);
        }
        if (p) {
          for (i = 0; i < p->count; i++) {
            pi = &p->pids[i];
            mpegts_input_update_pid_weight(mi, mm, pi->pid, MPS_RAW, pi->weight, t);
          }
        }
        mpegts_pid_done(&add);
        mpegts_pid_done(&del);
      }
    }
    tvh_mutex_unlock(&t->s_stream_mutex);
    tvh_mutex_unlock(&mi->mi_output_lock);
    mpegts_mux_update_pids(mm);
  } else {
    tvh_mutex_lock(&t->s_stream_mutex);
    x = t->s_pids;
    t->s_pids = p;
    tvh_mutex_unlock(&t->s_stream_mutex);
  }
  if (x) {
    mpegts_pid_done(x);
    free(x);
  }
  return 0;
}

void
mpegts_service_update_slave_pids
  ( mpegts_service_t *s, mpegts_service_t *master, int del )
{
  mpegts_service_t *s2;
  mpegts_apids_t *pids;
  elementary_stream_t *st;
  int i;
  const int is_ddci = dvbcam_is_ddci((service_t*)s);

  lock_assert(&s->s_stream_mutex);

  if (s->s_components.set_pmt_pid == SERVICE_PMT_AUTO)
    return;

  pids = mpegts_pid_alloc();

  mpegts_pid_add(pids, s->s_components.set_pmt_pid, MPS_WEIGHT_PMT);
  mpegts_pid_add(pids, s->s_components.set_pcr_pid, MPS_WEIGHT_PCR);

  /* Ensure that filtered PIDs are not send in ts_recv_raw */
  TAILQ_FOREACH(st, &s->s_components.set_filter, es_filter_link)
    if ((is_ddci || s->s_scrambled_pass || st->es_type != SCT_CA) &&
        st->es_pid >= 0 && st->es_pid < 8192)
      mpegts_pid_add(pids, st->es_pid, mpegts_mps_weight(st));

  for (i = 0; i < s->s_masters.is_count; i++) {
    s2 = (mpegts_service_t *)s->s_masters.is_array[i];
    if (master && master != s2) continue;
    tvh_mutex_lock(&s2->s_stream_mutex);
    if (!del)
      mpegts_pid_add_group(s2->s_slaves_pids, pids);
    else
      mpegts_pid_del_group(s2->s_slaves_pids, pids);
    tvh_mutex_unlock(&s2->s_stream_mutex);
  }

  mpegts_pid_destroy(&pids);
}

static int
mpegts_service_link ( mpegts_service_t *master, mpegts_service_t *slave )
{
  tvh_mutex_lock(&slave->s_stream_mutex);
  tvh_mutex_lock(&master->s_stream_mutex);
  assert(!idnode_set_exists(&slave->s_masters, &master->s_id));
  idnode_set_alloc(&slave->s_masters, 16);
  idnode_set_add(&slave->s_masters, &master->s_id, NULL, NULL);
  idnode_set_alloc(&master->s_slaves, 16);
  idnode_set_add(&master->s_slaves, &slave->s_id, NULL, NULL);
  tvh_mutex_unlock(&master->s_stream_mutex);
  mpegts_service_update_slave_pids(slave, master, 0);
  tvh_mutex_unlock(&slave->s_stream_mutex);
  return 0;
}

static int
mpegts_service_unlink ( mpegts_service_t *master, mpegts_service_t *slave )
{
  tvh_mutex_lock(&slave->s_stream_mutex);
  mpegts_service_update_slave_pids(slave, master, 1);
  tvh_mutex_lock(&master->s_stream_mutex);
  idnode_set_remove(&slave->s_masters, &master->s_id);
  if (idnode_set_empty(&slave->s_masters))
    idnode_set_clear(&slave->s_masters);
  idnode_set_remove(&master->s_slaves, &slave->s_id);
  if (idnode_set_empty(&master->s_slaves))
    idnode_set_clear(&master->s_slaves);
  tvh_mutex_unlock(&master->s_stream_mutex);
  tvh_mutex_unlock(&slave->s_stream_mutex);
  return 0;
}

static mpegts_apids_t *
mpegts_service_raw_pid_list ( service_t *t )
{
  return mpegts_service_pid_list_(t, NULL);
}

mpegts_service_t *
mpegts_service_create_raw ( mpegts_mux_t *mm )
{
  mpegts_service_t *s = tvh_calloc(1, sizeof(*s));

  if (service_create0((service_t*)s, STYPE_RAW,
                      &mpegts_service_raw_class, NULL,
                      S_MPEG_TS, NULL) == NULL) {
    free(s);
    return NULL;
  }

  sbuf_init(&s->s_tsbuf);

  s->s_dvb_mux        = mm;

  s->s_delete         = mpegts_service_delete;
  s->s_is_enabled     = mpegts_service_is_enabled_raw;
  s->s_config_save    = mpegts_service_config_save;
  s->s_enlist         = mpegts_service_enlist_raw;
  s->s_start_feed     = mpegts_service_start;
  s->s_stop_feed      = mpegts_service_stop;
  s->s_refresh_feed   = mpegts_service_refresh;
  s->s_setsourceinfo  = mpegts_service_raw_setsourceinfo;
  s->s_grace_period   = mpegts_service_grace_period;
  s->s_channel_number = mpegts_service_channel_number;
  s->s_channel_name   = mpegts_service_channel_name;
  s->s_source         = mpegts_service_source;
  s->s_provider_name  = mpegts_service_provider_name;
  s->s_channel_icon   = mpegts_service_channel_icon;
  s->s_mapped         = mpegts_service_mapped;
  s->s_update_pids    = mpegts_service_raw_update_pids;
  s->s_link           = mpegts_service_link;
  s->s_unlink         = mpegts_service_unlink;
  s->s_satip_source   = mpegts_service_satip_source;
  s->s_pid_list       = mpegts_service_raw_pid_list;
  s->s_memoryinfo     = mpegts_service_memoryinfo;

  tvh_mutex_lock(&s->s_stream_mutex);
  free(s->s_nicename);
  s->s_nicename = tvh_strdup(mm->mm_nicename);
  tvh_mutex_unlock(&s->s_stream_mutex);

  tvhdebug(LS_MPEGTS, "%s - add raw service", mm->mm_nicename);

  return s;
}

/******************************************************************************
 * Editor Configuration
 *
 * vim:sts=2:ts=2:sw=2:et
 *****************************************************************************/
