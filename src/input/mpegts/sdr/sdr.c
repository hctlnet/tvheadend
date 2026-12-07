/*
 *  Tvheadend - software defined radios (RTL-SDR) as an input of I/Q samples
 *
 *  The radios: the RTL-SDR sticks librtlsdr finds at this computer, and the
 *  rtl_tcp servers of the configuration ("RTL-TCP servers": sticks at other
 *  computers). Each is a device with one frontend, which tunes the muxes of
 *  SDR networks.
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
#include "config.h"
#include "settings.h"
#include "access.h"
#include "sdr_private.h"

/* **************************************************************************
 * Device class
 * *************************************************************************/

static htsmsg_t *
sdr_device_class_save ( idnode_t *in, char *filename, size_t fsize )
{
  sdr_device_t *sd = (sdr_device_t *)in;
  htsmsg_t *m, *l;
  char ubuf[UUID_HEX_SIZE];

  m = htsmsg_create_map();
  idnode_save(&sd->th_id, m);
  if (filename) {
    l = htsmsg_create_map();
    if (sd->sd_frontend)
      sdr_frontend_save(sd->sd_frontend, l);
    htsmsg_add_msg(m, "frontends", l);
    snprintf(filename, fsize, "input/sdr/adapters/%s",
             idnode_uuid_as_str(&sd->th_id, ubuf));
  }
  return m;
}

static idnode_set_t *
sdr_device_class_get_childs ( idnode_t *in )
{
  sdr_device_t *sd = (sdr_device_t *)in;
  idnode_set_t *is = idnode_set_create(0);

  if (sd->sd_frontend)
    idnode_set_add(is, &sd->sd_frontend->ti_id, NULL, NULL);
  return is;
}

static void
sdr_device_class_get_title
  ( idnode_t *in, const char *lang, char *dst, size_t dstsize )
{
  sdr_device_t *sd = (sdr_device_t *)in;

  snprintf(dst, dstsize, "%s", sd->sd_name);
}

static const void *
sdr_device_class_active_get ( void *obj )
{
  static int active;
  sdr_device_t *sd = obj;

  active = sd->sd_frontend &&
           *(int *)mpegts_input_class_active_get(sd->sd_frontend);
  return &active;
}

static const void *
sdr_device_class_address_get ( void *obj )
{
  sdr_device_t *sd = obj;

  if (sd->sd_tcp)
    /* (an IPv6 address in brackets, as in the name of the device) */
    snprintf(prop_sbuf, PROP_SBUF_LEN, "%s%s%s:%d", strchr(sd->sd_host, ':') ? "[" : "",
             sd->sd_host, strchr(sd->sd_host, ':') ? "]" : "", sd->sd_port);
  else
    snprintf(prop_sbuf, PROP_SBUF_LEN, "USB, serial number %s", sd->sd_serial);
  return &prop_sbuf_ptr;
}

const idclass_t sdr_device_class =
{
  .ic_class      = "sdr_device",
  .ic_caption    = N_("Software defined radio"),
  .ic_perm_def   = ACCESS_ADMIN,
  .ic_save       = sdr_device_class_save,
  .ic_get_childs = sdr_device_class_get_childs,
  .ic_get_title  = sdr_device_class_get_title,
  .ic_properties = (const property_t[]){
    {
      .type     = PT_BOOL,
      .id       = "active",
      .name     = N_("Active"),
      .opts     = PO_RDONLY | PO_NOSAVE | PO_NOUI,
      .get      = sdr_device_class_active_get,
    },
    {
      .type     = PT_STR,
      .id       = "name",
      .name     = N_("Name"),
      .opts     = PO_RDONLY | PO_NOSAVE,
      .off      = offsetof(sdr_device_t, sd_name),
    },
    {
      .type     = PT_STR,
      .id       = "address",
      .name     = N_("Address"),
      .opts     = PO_RDONLY | PO_NOSAVE,
      .get      = sdr_device_class_address_get,
    },
    {}
  }
};

/* **************************************************************************
 * Devices
 * *************************************************************************/

/* a device keeps its settings by what it is: the serial number of a stick
 * (and which of several with that number), the address of a server */
static void
sdr_device_calc_uuid ( char *uhex, const char *key )
{
  uint8_t bin[20];

  sha1_calc(bin, (const uint8_t *)key, strlen(key), NULL, 0);
  bin2hex(uhex, UUID_HEX_SIZE, bin, sizeof(bin));
}

static void
sdr_device_destroy ( sdr_device_t *sd )
{
  lock_assert(&global_lock);

  idnode_save_check(&sd->th_id, 0);
  if (sd->sd_frontend)
    sdr_frontend_delete(sd->sd_frontend);
  tvh_hardware_delete((tvh_hardware_t *)sd);
  free(sd->sd_serial);
  free(sd->sd_host);
  free(sd->sd_name);
  free(sd);
}

static void
sdr_device_create
  ( const char *key, const char *name, const char *serial, int nth,
    const char *host, int port )
{
  sdr_device_t *sd;
  htsmsg_t *conf, *feconf = NULL;
  char uhex[UUID_HEX_SIZE];

  sdr_device_calc_uuid(uhex, key);
  /* the same device twice in the list ("pi pi:1234"): idnode_insert()
   * would abort on the second one */
  if (idnode_find(uhex, &sdr_device_class, NULL)) {
    tvhwarn(LS_SDR, "%s: given twice, the second one is ignored", name);
    return;
  }
  conf = hts_settings_load("input/sdr/adapters/%s", uhex);

  sd = calloc(1, sizeof(*sd));
  sd->sd_tcp    = host != NULL;
  sd->sd_serial_nth = nth;
  sd->sd_serial = serial ? strdup(serial) : NULL;
  sd->sd_host   = host ? strdup(host) : NULL;
  sd->sd_port   = port;
  sd->sd_name   = strdup(name);
  if (!tvh_hardware_create0((tvh_hardware_t *)sd, &sdr_device_class, uhex, conf)) {
    /* freed by the failed create */
    htsmsg_destroy(conf);
    return;
  }

  if (conf)
    feconf = htsmsg_get_map(conf, "frontends");
  if (sdr_frontend_create(sd, feconf))
    tvhinfo(LS_SDR, "%s: frontend created", name);
  else
    tvherror(LS_SDR, "%s: the frontend could not be created", name);
  if (!conf || !feconf)
    sdr_device_changed(sd);
  htsmsg_destroy(conf);
}

/* the sticks at this computer. Sticks often share a serial number
 * (00000001): a stick is the n-th of them, counted as sdr_usb_open() counts
 * to find it again - in the order of librtlsdr, over the sticks whose USB
 * strings can be read, the whole serial number compared */
#define SDR_USB_MAX 16
static void
sdr_discover_usb ( void )
{
  char serial[256], name[256], key[300], title[600];
  char seen[SDR_USB_MAX][256];
  int n = sdr_usb_count(), i, j, m = 0, nth;

  if (n > SDR_USB_MAX)
    tvhwarn(LS_SDR, "%d RTL-SDR sticks: the first %d of them are used", n, SDR_USB_MAX);
  for (i = 0; i < n && i < SDR_USB_MAX; i++) {
    if (sdr_usb_info(i, serial, sizeof(serial), name, sizeof(name))) {
      tvhwarn(LS_SDR, "RTL-SDR stick %d: its USB strings cannot be read (no access?)", i);
      continue;
    }
    for (j = 0, nth = 0; j < m; j++)
      if (strcmp(seen[j], serial) == 0)
        nth++;
    snprintf(seen[m++], sizeof(seen[0]), "%s", serial);
    snprintf(key, sizeof(key), "rtlsdr:%s:%d", serial, nth);
    if (nth)
      snprintf(title, sizeof(title), "%s (%s, #%d)", name, serial, nth + 1);
    else
      snprintf(title, sizeof(title), "%s (%s)", name, serial);
    sdr_device_create(key, title, serial, nth, NULL, 0);
  }
}

/* the rtl_tcp servers of the configuration: host, host:port, an IPv6
 * address or [address]:port, separated by spaces or commas */
static void
sdr_discover_tcp ( void )
{
  char *list, *save = NULL, *tok, *colon, *end;
  char key[320], title[320], entry[256];
  int port;

  if (config.rtltcp_servers == NULL || *config.rtltcp_servers == '\0')
    return;
  list = strdup(config.rtltcp_servers);
  for (tok = strtok_r(list, " ,;", &save); tok; tok = strtok_r(NULL, " ,;", &save)) {
    strlcpy(entry, tok, sizeof(entry));   /* (for the warning, as it was) */
    port = 1234;
    if (*tok == '[' && (end = strchr(tok, ']')) != NULL) {
      /* [IPv6 address], [IPv6 address]:port */
      *end = '\0';
      if (end[1] == ':')
        port = atoi(end + 2);
      else if (end[1] != '\0')
        port = 0;
      tok++;
    } else if ((colon = strrchr(tok, ':')) != NULL && strchr(tok, ':') == colon) {
      /* host:port (an IPv6 address alone has more colons) */
      *colon = '\0';
      port = atoi(colon + 1);
    }
    if (*tok == '\0' || port <= 0 || port > 65535) {
      tvhwarn(LS_SDR, "RTL-TCP servers: '%s' is no host:port", entry);
      continue;
    }
    snprintf(key, sizeof(key), "rtltcp:%s:%d", tok, port);
    snprintf(title, sizeof(title), "RTL-TCP %s%s%s:%d", strchr(tok, ':') ? "[" : "", tok,
             strchr(tok, ':') ? "]" : "", port);
    sdr_device_create(key, title, NULL, 0, tok, port);
  }
  free(list);
}

/* **************************************************************************
 * Init
 * *************************************************************************/

void
sdr_init ( void )
{
  lock_assert(&global_lock);

  idclass_register(&sdr_device_class);
  idclass_register(&sdr_frontend_class);

  sdr_discover_usb();
  sdr_discover_tcp();
}

void
sdr_done ( void )
{
  tvh_hardware_t *th, *n;

  tvh_mutex_lock(&global_lock);
  for (th = LIST_FIRST(&tvh_hardware); th != NULL; th = n) {
    n = LIST_NEXT(th, th_link);
    if (idnode_is_instance(&th->th_id, &sdr_device_class))
      sdr_device_destroy((sdr_device_t *)th);
  }
  tvh_mutex_unlock(&global_lock);
}
