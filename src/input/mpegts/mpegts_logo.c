/*
 *  Tvheadend - station logos a stream sends, as channel icons
 *
 *  Copyright (C) 2026 L-S-D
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

/*
 * A stage of a sub-mux can have the logo of a service beside its stream (a
 * DAB ensemble with a programme guide, the service list of a DVB-NIP
 * stream). The largest one of a service is kept as a file in the
 * configuration directory (streamlogos/) and named in the service; the
 * setting "Station logos from the stream" says whether it becomes the icon
 * of the channels of the service.
 */

#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include "tvheadend.h"
#include "config.h"
#include "settings.h"
#include "channels.h"
#include "input.h"
#include "input/mpegts/mpegts_decap.h"

#define LOGO_DIR      "streamlogos"
#define LOGO_MAX_SIZE (1024 * 1024)
#define LOGO_MAX_SIDE 16384         /* pixels: a width or height above is not taken */

/*
 * A name this file made (<uuid of the service>-<width>x<height>-<crc>.<png|jpg>):
 * the one of a service comes from its configuration file, and must not lead
 * out of the directory of the logos
 */
static int
logo_name_ok ( const char *name )
{
  size_t i, n;

  if (name == NULL)
    return 0;
  n = strlen(name);
  if (n < UUID_HEX_SIZE + 4 || n > UUID_HEX_SIZE + 40)
    return 0;
  for (i = 0; i < n; i++) {
    char c = name[i];
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || c == '-' || c == '.'))
      return 0;
  }
  return strstr(name, "..") == NULL;
}

static const char *
logo_url ( const char *name, char *buf, size_t len )
{
  static const char scheme[] = "file://";
  const size_t n = sizeof(scheme) - 1;

  if (len <= n)
    return NULL;
  memcpy(buf, scheme, n);
  if (hts_settings_buildpath(buf + n, len - n, LOGO_DIR "/%s", name))
    return NULL;
  return buf;
}

/*
 * The logo of a service as the icon of its channels; NULL without one, or
 * when the logos are not to be used
 */
const char *
mpegts_logo_service_icon ( mpegts_service_t *ms )
{
  if (config.stream_logo == STREAM_LOGO_OFF || !logo_name_ok(ms->s_stream_logo))
    return NULL;
  return logo_url(ms->s_stream_logo, prop_sbuf, PROP_SBUF_LEN);
}

/* a service is deleted with its configuration: its logo file goes too */
void
mpegts_logo_service_delete ( mpegts_service_t *ms )
{
  if (logo_name_ok(ms->s_stream_logo))
    hts_settings_remove(LOGO_DIR "/%s", ms->s_stream_logo);
}

/* a logo file is named <uuid of the service>-<width>x<height>-<crc>.<png|jpg> */
static int
logo_parse_name ( const char *name, int *width, int *height, uint32_t *crc )
{
  unsigned int c;

  if (!logo_name_ok(name))
    return 0;
  if (sscanf(name + UUID_HEX_SIZE - 1, "-%dx%d-%8x.", width, height, &c) != 3)
    return 0;
  *crc = c;
  return 1;
}

/* a logo on its way from the thread that feeds the stage to the services */
typedef struct logo_job {
  tvh_uuid_t mux;
  uint16_t   sid;
  int        width;
  int        height;
  int        jpeg;
  size_t     len;
  uint8_t    data[0];
} logo_job_t;

/*
 * The size of a picture a stage did not tell the size of: of a PNG its
 * header says it, of a JPEG the first frame header. 0: not found (a PNG
 * also when a side is larger than a logo is taken: its 32 bits are read
 * unsigned, not shifted into the sign of an int)
 */
static int
logo_size ( const uint8_t *d, size_t len, int jpeg, int *width, int *height )
{
  uint32_t w, h;
  size_t i, l;

  if (!jpeg) {
    if (len < 24 || memcmp(d, "\x89PNG\r\n\x1a\n", 8) || memcmp(d + 12, "IHDR", 4))
      return 0;
    w = ((uint32_t)d[16] << 24) | ((uint32_t)d[17] << 16) | ((uint32_t)d[18] << 8) | d[19];
    h = ((uint32_t)d[20] << 24) | ((uint32_t)d[21] << 16) | ((uint32_t)d[22] << 8) | d[23];
    if (w == 0 || h == 0 || w > LOGO_MAX_SIDE || h > LOGO_MAX_SIDE)
      return 0;
    *width  = (int)w;
    *height = (int)h;
    return 1;
  }
  if (len < 4 || d[0] != 0xff || d[1] != 0xd8)
    return 0;
  for (i = 2; i + 9 <= len; i += 2 + l) {
    if (d[i] != 0xff)
      return 0;
    l = (d[i + 2] << 8) | d[i + 3];
    /* SOF0 ... SOF15, but for the tables that share the range */
    if (d[i + 1] >= 0xc0 && d[i + 1] <= 0xcf && d[i + 1] != 0xc4 && d[i + 1] != 0xc8 &&
        d[i + 1] != 0xcc) {
      *height = (d[i + 5] << 8) | d[i + 6];
      *width  = (d[i + 7] << 8) | d[i + 8];
      return *width > 0 && *height > 0;
    }
    if (l < 2)
      return 0;
  }
  return 0;
}

/*
 * A channel has no icon: none is named, or the one that is named is a local
 * file that is not there (tvheadend fills in the name a picon or a channel
 * icon of the channel would have, whether there is such a file or not)
 */
static int
logo_icon_unset ( const char *icon )
{
  char path[PATH_MAX];
  const char *dir;
  struct stat st;

  if (tvh_str_default(icon, NULL) == NULL)
    return 1;
  if (strncmp(icon, "picon://", 8) == 0) {
    dir = tvh_str_default(config.picon_path, NULL);
    if (dir == NULL)
      return 1;
    if (strncmp(dir, "file://", 7) == 0)
      dir += 7;
    else if (strstr(dir, "://"))
      return 0;                 /* picons from a server */
    if (strlen(dir) + strlen(icon + 8) + 2 > sizeof(path))
      return 0;
    strcpy(path, dir);
    strcat(path, "/");
    strcat(path, icon + 8);
  } else if (strncmp(icon, "file://", 7) == 0) {
    strlcpy(path, icon + 7, sizeof(path));
    http_deescape(path);
  } else if (icon[0] == '/') {
    strlcpy(path, icon, sizeof(path));
  } else {
    return 0;                   /* from a server */
  }
  return stat(path, &st) != 0 || !S_ISREG(st.st_mode);
}

static int
logo_write ( const char *name, const uint8_t *data, size_t len )
{
  int fd = hts_settings_open_file(HTS_SETTINGS_OPEN_WRITE | HTS_SETTINGS_OPEN_DIRECT,
                                  LOGO_DIR "/%s", name);
  int r;

  if (fd < 0)
    return -1;
  r = tvh_write(fd, data, len);
  close(fd);
  if (r)
    hts_settings_remove(LOGO_DIR "/%s", name);
  return r ? -1 : 0;
}

/*
 * A logo of a service of the sub-mux: kept when the service has none or a
 * smaller one, or another image of that size; then the icon of the channels
 * of the service as the setting says
 */
static void
logo_apply ( const logo_job_t *job )
{
  mpegts_mux_t *mm;
  mpegts_service_t *s;
  idnode_list_mapping_t *ilm;
  channel_t *ch;
  char name[UUID_HEX_SIZE + 48], ubuf[UUID_HEX_SIZE];
  char url[PATH_MAX + 8], old_url[PATH_MAX + 8];
  const char *cur, *old = NULL;
  int mode = config.stream_logo;
  int w = 0, h = 0, have;
  uint32_t crc, hcrc = 0;
  tvh_uuid_t uuid = job->mux;

  lock_assert(&global_lock);

  if (mode == STREAM_LOGO_OFF || (mm = mpegts_mux_find0(&uuid)) == NULL)
    return;
  LIST_FOREACH(s, &mm->mm_services, s_dvb_mux_link)
    if (service_id16(s) == job->sid)
      break;
  if (s == NULL)
    return;

  crc = tvh_crc32(job->data, job->len, 0xffffffff);
  have = logo_parse_name(s->s_stream_logo, &w, &h, &hcrc);
  if (have) {
    if ((int64_t)job->width * job->height < (int64_t)w * h)
      return;                   /* a smaller one than the service has */
    old = logo_url(s->s_stream_logo, old_url, sizeof(old_url));
  }

  snprintf(name, sizeof(name), "%s-%dx%d-%08x.%s", idnode_uuid_as_str(&s->s_id, ubuf),
           job->width, job->height, crc, job->jpeg ? "jpg" : "png");
  if (logo_url(name, url, sizeof(url)) == NULL)
    return;

  if (!have || strcmp(s->s_stream_logo, name) ||
      !hts_settings_exists(LOGO_DIR "/%s", name)) {
    if (logo_write(name, job->data, job->len)) {
      tvherror(LS_MPEGTS, "%s: the logo file %s could not be written", s->s_nicename, name);
      return;
    }
    if (s->s_stream_logo == NULL || strcmp(s->s_stream_logo, name)) {
      if (have)
        hts_settings_remove(LOGO_DIR "/%s", s->s_stream_logo);
      free(s->s_stream_logo);
      s->s_stream_logo = strdup(name);
      idnode_changed(&s->s_id);
      tvhinfo(LS_MPEGTS, "%s: logo %dx%d from the stream", s->s_nicename,
              job->width, job->height);
    }
  }

  /* always, or for a channel that has no icon or the logo this one replaces */
  LIST_FOREACH(ilm, &s->s_channels, ilm_in1_link) {
    ch = (channel_t *)ilm->ilm_in2;
    cur = ch->ch_icon;
    if (mode != STREAM_LOGO_ALWAYS && !logo_icon_unset(cur) &&
        (old == NULL || strcmp(cur, old)))
      continue;
    if (channel_set_icon(ch, url))
      idnode_changed(&ch->ch_id);
  }
}

static void
logo_task ( void *opaque, int disarmed )
{
  logo_job_t *job = opaque;

  if (!disarmed) {
    tvh_mutex_lock(&global_lock);
    if (tvheadend_is_running())
      logo_apply(job);
    tvh_mutex_unlock(&global_lock);
  }
  free(job);
}

/*
 * The last stage of a sub-mux has a logo of a service of its TS (in the
 * thread that feeds the stage): on to a tasklet, which takes the global lock
 */
void
mpegts_logo_side ( const tvh_uuid_t *mux, const decap_side_t *side )
{
  logo_job_t *job;
  int jpeg, width = side->width, height = side->height;

  if (side->kind != DECAP_SIDE_SERVICE_LOGO || config.stream_logo == STREAM_LOGO_OFF)
    return;
  if (side->data == NULL || side->len == 0 || side->len > LOGO_MAX_SIZE ||
      side->service > 0xffff || side->mime == NULL)
    return;
  jpeg = strcmp(side->mime, "image/jpeg") == 0;
  if (!jpeg && strcmp(side->mime, "image/png"))
    return;
  if ((width <= 0 || height <= 0) && !logo_size(side->data, side->len, jpeg, &width, &height))
    return;
  if (width > LOGO_MAX_SIDE || height > LOGO_MAX_SIDE)
    return;

  job = malloc(sizeof(*job) + side->len);
  if (job == NULL)
    return;
  job->mux = *mux;
  job->sid = side->service;
  job->width = width;
  job->height = height;
  job->jpeg = jpeg;
  job->len = side->len;
  memcpy(job->data, side->data, side->len);
  if (tasklet_arm_alloc(logo_task, job) == NULL)
    free(job);
}
