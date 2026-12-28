/*
 *  Tvheadend - Linux DVB frontend
 *
 *  Copyright (C) 2013 Adam Sutton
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
#include "linuxdvb_private.h"
#include "input/mpegts/dvb_modcod.h"
#include "config.h"
#include "notify.h"
#include "atomic.h"
#include "tvhpoll.h"
#include "streaming.h"

#include <sys/ioctl.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <unistd.h>
#include <fcntl.h>
#include <assert.h>
#include <linux/dvb/dmx.h>
#include <linux/dvb/frontend.h> 

#define NOSIGNAL(x) (((x) & FE_HAS_SIGNAL) == 0)

static void
linuxdvb_frontend_monitor ( void *aux );
static void *
linuxdvb_frontend_input_thread ( void *aux );
#if ENABLE_LINUXDVB_NEUMO
static void
linuxdvb_frontend_cn_tell ( linuxdvb_frontend_t *lfe, mpegts_mux_t *mm, int last );
#endif

#if ENABLE_LINUXDVB_NEUMO
/* a demux filter on the stream of the frontend itself (Neumo driver): tuned
 * for BBFrames, the frames of all streams of the transponder in the packets
 * of DVB_BBFRAMES_PID */
#ifndef DMX_SET_FE_STREAM
#define DMX_SET_FE_STREAM _IO('o', 55)
#endif
/* the dvr buffer then: the whole transponder comes */
#define LINUXDVB_BBFRAMES_DVR_BUFFER (16 * 1024 * 1024)
#endif

/*
 *
 */
static inline int sig_multiply ( int value, int multiplier )
{
  return ((value * MAX(1, multiplier)) + 99) / 100;
}

static inline int lfe_group ( linuxdvb_frontend_t *lfe1,
                                         linuxdvb_frontend_t *lfe2 )
{
  return strcmp(lfe1->lfe_dmx_path, lfe2->lfe_dmx_path) == 0 ||
         strcmp(lfe1->lfe_fe_path, lfe2->lfe_fe_path) == 0;
}

/* the tuner receives a mux or is being set up for one. (Not its count of
 * users: a master is counted by the slaves on its RF input too, and not its
 * list of muxes: a mux is still on it while its stop runs) */
static inline int
linuxdvb_frontend_works ( linuxdvb_frontend_t *lfe )
{
  return lfe->lfe_in_setup || lfe->lfe_ready;
}

/* a DiSEqC wait a stopped mux left was sent through a frontend of the demod
 * of lfe (a rotor on its way, fed by the LNB voltage): its device stays open
 * until the wait is over (linuxdvb_frontend_diseqc_done) - closed, the
 * driver switches the voltage off half way */
static int
linuxdvb_frontend_feeds_wait ( linuxdvb_frontend_t *lfe )
{
  tvh_hardware_t *th;
  linuxdvb_adapter_t *la;
  linuxdvb_frontend_t *lfe2, *holder;

  LINUXDVB_FOREACH_FRONTEND(th, la, lfe2) {
    if (lfe2->lfe_satconf == NULL)
      continue;
    holder = linuxdvb_satconf_wait_fe(lfe2->lfe_satconf);
    if (holder && lfe_group(lfe, holder))
      return 1;
  }
  return 0;
}

/* the device of lfe goes (disabled, deleted, its demod taken for another
 * RF input): a wait sent through it ends */
static void
linuxdvb_frontend_wait_feed_lost ( linuxdvb_frontend_t *lfe )
{
  tvh_hardware_t *th;
  linuxdvb_adapter_t *la;
  linuxdvb_frontend_t *lfe2;

  LINUXDVB_FOREACH_FRONTEND(th, la, lfe2)
    if (lfe2->lfe_satconf && linuxdvb_satconf_wait_fe(lfe2->lfe_satconf) == lfe)
      linuxdvb_satconf_wait_feed_lost(lfe2->lfe_satconf);
}

#if ENABLE_LINUXDVB_NEUMO
/* a blindscan has the demod of lfe (its frontends share the device), or
 * the RF input of lfe alone (it sets voltage, tone and switch) */
int
linuxdvb_frontend_blindscan_busy ( linuxdvb_frontend_t *lfe )
{
  tvh_hardware_t *th;
  linuxdvb_adapter_t *la;
  linuxdvb_frontend_t *lfe2;

  LINUXDVB_FOREACH_FRONTEND(th, la, lfe2) {
    if (lfe2->lfe_blindscan == NULL)
      continue;
    if (lfe_group(lfe, lfe2) ||
        (lfe2->lfe_blindscan_rf && linuxdvb_frontend_shares_input(lfe, lfe2)))
      return 1;
  }
  return 0;
}
#endif

/* lfe2 can be the master tuner of lfe: for a tuner on an RF input of a
 * Neumo card a tuner of another demod on the same input of the card (the
 * slave joins the input the master set up, on its own demod) */
static int
linuxdvb_frontend_master_ok ( linuxdvb_frontend_t *lfe, linuxdvb_frontend_t *lfe2 )
{
  return !linuxdvb_frontend_rf_port(lfe) ||
         (linuxdvb_frontend_same_rf_input(lfe, lfe2) && !lfe_group(lfe, lfe2));
}

/* lfe has lfe2 as its master tuner, by its setting (whether that one is
 * fit to be a master: linuxdvb_frontend_master). The one place the setting
 * is compared */
static int
linuxdvb_frontend_slave_of ( linuxdvb_frontend_t *lfe, linuxdvb_frontend_t *lfe2 )
{
  char ubuf[UUID_HEX_SIZE];

  return lfe->lfe_master && !strcmp(lfe->lfe_master, idnode_uuid_as_str(&lfe2->ti_id, ubuf));
}

/* the master tuner of a slave: NULL for a tuner without one, and for a
 * master that is not there (any more) or is of another type. A tuner has a
 * master when lfe_master is set: the setting "This tuner" is no string
 * there (linuxdvb_frontend_no_master) */
static linuxdvb_frontend_t *
linuxdvb_frontend_master ( linuxdvb_frontend_t *lfe )
{
  linuxdvb_frontend_t *master;

  if (lfe->lfe_master == NULL)
    return NULL;
  master = (linuxdvb_frontend_t *)idnode_find(lfe->lfe_master, &linuxdvb_frontend_class, NULL);
  return master && master->lfe_type == lfe->lfe_type ? master : NULL;
}

/* "This tuner" comes from the web interface and from a configuration saved
 * with it as an empty string: no master. Every test in this file is for the
 * pointer - the empty string made a slave without a master of the tuner,
 * which never tunes */
static void
linuxdvb_frontend_no_master ( linuxdvb_frontend_t *lfe )
{
  if (lfe->lfe_master && lfe->lfe_master[0] == '\0') {
    free(lfe->lfe_master);
    lfe->lfe_master = NULL;
  }
}

/* **************************************************************************
 * Class definition
 * *************************************************************************/

static void
linuxdvb_frontend_class_changed ( idnode_t *in )
{
  linuxdvb_frontend_t *lfe = (linuxdvb_frontend_t*)in, *master;
  linuxdvb_adapter_t *la = lfe->lfe_adapter;

  linuxdvb_frontend_no_master(lfe);
  if ((master = linuxdvb_frontend_master(lfe)) != NULL &&
      !linuxdvb_frontend_master_ok(lfe, master))
    tvhwarn(LS_LINUXDVB, "%s - the master tuner %s is not a tuner of another demod "
            "on the same RF input: the inputs it sets up cannot be joined",
            lfe->mi_name ?: "", master->mi_name ?: "");
  linuxdvb_adapter_changed(la);
}

const void *
linuxdvb_frontend_class_active_get ( void *obj )
{
  int *active;
  linuxdvb_frontend_t *lfe = (linuxdvb_frontend_t*)obj, *lfe2;
  active = (int *)mpegts_input_class_active_get(obj);
  if (!(*active)) {
    LIST_FOREACH(lfe2, &lfe->lfe_adapter->la_frontends, lfe_link) {
      if (!lfe_group(lfe, lfe2))
        continue;
      if (lfe2->mi_is_enabled((mpegts_input_t*)lfe2, NULL, 0, -1) != MI_IS_ENABLED_NEVER) {
        *active = 1;
        return active;
      }
    }
  }
  return active;
}

CLASS_DOC(linuxdvb_frontend)
CLASS_DOC(linuxdvb_frontend_dvbs)
CLASS_DOC(linuxdvb_frontend_dvbt) 
CLASS_DOC(linuxdvb_frontend_dvbc)

const idclass_t linuxdvb_frontend_class =
{
  .ic_super      = &mpegts_input_class,
  .ic_class      = "linuxdvb_frontend",
  .ic_caption    = N_("Linux DVB frontend"),
  .ic_doc        = tvh_doc_linuxdvb_frontend_class,
  .ic_changed    = linuxdvb_frontend_class_changed,
  .ic_properties = (const property_t[]) {
    {
      .type     = PT_STR,
      .id       = "fe_path",
      .name     = N_("Frontend path"),
      .desc     = N_("Path to the frontend used by the device."),
      .opts     = PO_RDONLY | PO_NOSAVE,
      .off      = offsetof(linuxdvb_frontend_t, lfe_fe_path),
    },
    {
      .type     = PT_STR,
      .id       = "dvr_path",
      .name     = N_("Input path"),
      .desc     = N_("The input path used by the device."),
      .opts     = PO_RDONLY | PO_NOSAVE,
      .off      = offsetof(linuxdvb_frontend_t, lfe_dvr_path),
    },
    {
      .type     = PT_STR,
      .id       = "dmx_path",
      .name     = N_("Demux path"),
      .desc     = N_("The demux path used by the device."),
      .opts     = PO_RDONLY | PO_NOSAVE,
      .off      = offsetof(linuxdvb_frontend_t, lfe_dmx_path),
    },
    {
      .type     = PT_INT,
      .id       = "fe_number",
      .name     = N_("Frontend number"),
      .desc     = N_("The frontend number given to the device."),
      .opts     = PO_RDONLY | PO_NOSAVE,
      .off      = offsetof(linuxdvb_frontend_t, lfe_number),
    },
    {
      .type     = PT_STR,
      .id       = "sysfs_device",
      .name     = N_("Device path in sysfs"),
      .desc     = N_("The device path in sysfs filesystem (/sys)."),
      .opts     = PO_RDONLY | PO_NOSAVE | PO_MULTILINE,
      .off      = offsetof(linuxdvb_frontend_t, lfe_sysfs),
    },
    {
      .type     = PT_INT,
      .id       = "pids_max",
      .name     = N_("Maximum PIDs"),
      .desc     = N_("The limit for the PID filter (driver or hardware)."),
      .off      = offsetof(linuxdvb_frontend_t, lfe_pids_max),
      .opts     = PO_ADVANCED,
      .def.i    = 32
    },
    {
      .type     = PT_BOOL,
      .id       = "pids_use_all",
      .name     = N_("Allow all PIDs"),
      .desc     = N_("Allow all PIDs (no filter) when the 'Maximum PIDs' limit is reached."),
      .off      = offsetof(linuxdvb_frontend_t, lfe_pids_use_all),
      .opts     = PO_ADVANCED,
      .def.i    = 1
    },
    {
      .type     = PT_BOOL,
      .id       = "powersave",
      .name     = N_("Power save"),
      .desc     = N_("Enable/disable power save mode (if supported by "
                     "the device)."),
      .off      = offsetof(linuxdvb_frontend_t, lfe_powersave),
    },
    {
      .type     = PT_U32,
      .id       = "tune_repeats",
      .name     = N_("# tune repeats"),
      .desc     = N_("Number of repeats for the tune requests (default is "
                     "zero - no repeats). Note: this represents the "
                     "number of repeats, not the number of requests - "
                     "so 0 means 'send once: don't repeat', 1 means "
                     "'send twice: send once, then send one repeat',"
                     " etc."),
      .opts     = PO_ADVANCED,
      .off      = offsetof(linuxdvb_frontend_t, lfe_tune_repeats),
    },
    {
      .type     = PT_U32,
      .id       = "skip_bytes",
      .name     = N_("Skip initial bytes"),
      .desc     = N_("If set, the first bytes from the MPEG-TS stream "
                     "are discarded. It may be required for some "
                     "drivers or hardware which do not flush the MPEG-TS "
                      "buffers completely after a frequency/parameter change."),
      .opts     = PO_ADVANCED,
      .off      = offsetof(linuxdvb_frontend_t, lfe_skip_bytes),
    },
    {
      .type     = PT_U32,
      .id       = "ibuf_size",
      .name     = N_("Input buffer (bytes)"),
      .desc     = N_("The number of bytes to buffer. By default, "
                     "linuxdvb's input buffer is 18800 bytes long. The "
                     "accepted range is 18800-1880000 bytes."),
      .opts     = PO_ADVANCED,
      .off      = offsetof(linuxdvb_frontend_t, lfe_ibuf_size),
    },
    {
      .type     = PT_U32,
      .id       = "status_period",
      .name     = N_("Status period (ms)"),
      .desc     = N_("By default, linuxdvb's status read period is "
                     "1000ms (one second). The accepted range is 250ms "
                     "to 8000ms. Note that for some hardware or drivers "
                     "(like USB), the status operations take too much "
                     "time and CPU. In this case, increase the default "
                     "value. For fast hardware, this value might be "
                     "decreased to make the decision of the re-tune "
                     "algorithm based on the signal status faster."),
      .opts     = PO_ADVANCED,
      .off      = offsetof(linuxdvb_frontend_t, lfe_status_period),
    },
    {
      .type     = PT_U32,
      .id       = "sig_multiplier",
      .name     = N_("Signal multiplier"),
      .desc     = N_("The signal level reported by the driver is multiplied "
                     "with this value and divided by 100."),
      .opts     = PO_ADVANCED,
      .off      = offsetof(linuxdvb_frontend_t, lfe_sig_multiplier),
      .def.u32  = 100,
    },
    {
      .type     = PT_U32,
      .id       = "snr_multiplier",
      .name     = N_("SNR multiplier"),
      .desc     = N_("The SNR level reported by the driver is multiplied "
                     "with this value and divided by 100."),
      .opts     = PO_ADVANCED,
      .off      = offsetof(linuxdvb_frontend_t, lfe_snr_multiplier),
      .def.u32  = 100,
    },
    {
      .type     = PT_BOOL,
      .id       = "old_status",
      .name     = N_("Force old status"),
      .desc     = N_("Always use the old ioctls to read the linuxdvb "
                     "status (signal strength, SNR, error counters). "
                     "Some drivers are not mature enough to provide the "
                     "correct values using the new v5 linuxdvb API."),
      .opts     = PO_ADVANCED,
      .off      = offsetof(linuxdvb_frontend_t, lfe_old_status),
    },
    {
      .type     = PT_U32,
      .id       = "grace_period",
      .name     = N_("Scan grace period (seconds)"),
      .desc     = N_("The maximum amount of time to allow this adapter "
                     "to complete a scan of a mux. If you're getting "
                     "failed or incomplete scans (for example, missing "
                     "services) despite a strong signal, try increasing "
                     "this value. Ignored for DVB-S."),
      .opts     = PO_ADVANCED,
      .off      = offsetof(linuxdvb_frontend_t, lfe_grace_period),
    },
    {}
  }
};

const idclass_t linuxdvb_frontend_dvbt_class =
{
  .ic_super      = &linuxdvb_frontend_class,
  .ic_class      = "linuxdvb_frontend_dvbt",
  .ic_doc        = tvh_doc_linuxdvb_frontend_dvbt_class,
  .ic_caption    = N_("TV Adapters - Linux DVB-T Frontend"),
  .ic_properties = (const property_t[]){
    {
      .type     = PT_BOOL,
      .id       = "lna",
      .name     = N_("LNA (low noise amplifier)"),
      .desc     = N_("Enable/disable LNA."),
      .off      = offsetof(linuxdvb_frontend_t, lfe_lna),
    },
    {}
  }
};

static idnode_set_t *
linuxdvb_frontend_dvbs_class_get_childs ( idnode_t *self )
{
  linuxdvb_frontend_t *lfe = (linuxdvb_frontend_t*)self;
  idnode_set_t        *is  = idnode_set_create(0);
  idnode_set_add(is, &lfe->lfe_satconf->ls_id, NULL, NULL);
  return is;
}

static int
linuxdvb_frontend_dvbs_class_satconf_set ( void *self, const void *str )
{
  linuxdvb_frontend_t *lfe = self;
  htsmsg_t *conf;
  str = str ?: "";
  if (lfe->lfe_satconf) {
    if (!strcmp(str, lfe->lfe_satconf->ls_type))
      return 0;
    linuxdvb_satconf_destroy(lfe->lfe_satconf, 1);
  }
  conf = htsmsg_create_map();
  htsmsg_add_str(conf, "type", str);
  lfe->lfe_satconf = linuxdvb_satconf_create(lfe, conf);
  htsmsg_destroy(conf);
  return 1;
}

static const void *
linuxdvb_frontend_dvbs_class_satconf_get ( void *self )
{
  linuxdvb_frontend_t *lfe = self;
  if (lfe->lfe_satconf)
    prop_ptr = lfe->lfe_satconf->ls_type;
  else
    prop_ptr = NULL;
  return &prop_ptr;
}

static htsmsg_t *
linuxdvb_frontend_dvbs_class_master_enum( void * self, const char *lang )
{
  linuxdvb_frontend_t *lfe = self, *lfe2;
  linuxdvb_adapter_t *la;
  tvh_hardware_t *th;
  char ubuf[UUID_HEX_SIZE];
  htsmsg_t *m = htsmsg_create_list();
  if (self == NULL) return m;
  htsmsg_t *e = htsmsg_create_key_val("", N_("This tuner"));
  htsmsg_add_msg(m, NULL, e);
  LINUXDVB_FOREACH_FRONTEND(th, la, lfe2) {
    if (lfe2 != lfe && lfe2->lfe_type == lfe->lfe_type) {
      idnode_uuid_as_str(&lfe2->ti_id, ubuf);
      /* the tuners that can be its master (and the one set, to show it) */
      if (!linuxdvb_frontend_master_ok(lfe, lfe2) &&
          (lfe->lfe_master == NULL || strcmp(lfe->lfe_master, ubuf)))
        continue;
      e = htsmsg_create_key_val(ubuf, lfe2->mi_name);
      htsmsg_add_msg(m, NULL, e);
    }
  }
  return m;
}

const idclass_t linuxdvb_frontend_dvbs_class =
{
  .ic_super      = &linuxdvb_frontend_class,
  .ic_class      = "linuxdvb_frontend_dvbs",
  .ic_doc        = tvh_doc_linuxdvb_frontend_dvbs_class,
  .ic_caption    = N_("TV Adapters - Linux DVB-S Frontend (Master)"),
  .ic_get_childs = linuxdvb_frontend_dvbs_class_get_childs,
  .ic_properties = (const property_t[]){
    {
      .type     = PT_STR,
      .id       = "satconf",
      .name     = N_("Satellite config"),
      .desc     = N_("The satellite configuration to use."),
      .opts     = PO_NOSAVE,
      .set      = linuxdvb_frontend_dvbs_class_satconf_set,
      .get      = linuxdvb_frontend_dvbs_class_satconf_get,
      .list     = linuxdvb_satconf_type_list,
      .def.s    = "simple"
    },
    {
      .type     = PT_STR,
      .id       = "fe_master",
      .name     = N_("Master tuner"),
      .desc     = N_("The signal from the standard universal LNB can be "
                     "split using a simple coaxial splitter "
                     "(no multiswitch) to several outputs. In this "
                     "case, the position, the polarization and low-high "
                     "band settings must be equal. If you set another "
                     "tuner as master, then this tuner will act as "
                     "a slave and Tvheadend will ensure that this tuner "
                     "will not use incompatible parameters (position, "
                     "polarization, lo-hi)."),
      .list     = linuxdvb_frontend_dvbs_class_master_enum,
      .off      = offsetof(linuxdvb_frontend_t, lfe_master),
    },
#if ENABLE_LINUXDVB_NEUMO
    {
      .type     = PT_U32,
      .id       = "narrow_grace",
      .name     = N_("Extra scan time for narrow carriers (seconds)"),
      .desc     = N_("A scan of a carrier below 2.5 MBd waits this many "
                     "seconds longer for the tuner and the tables: the "
                     "search of such a carrier may take the tuner 10 s "
                     "and more (a driver of the Neumo kind), and 25 s "
                     "leave room for a second one. The slave tuners of "
                     "this tuner use its value."),
      .opts     = PO_ADVANCED,
      .def.u32  = 25,
      .off      = offsetof(linuxdvb_frontend_t, lfe_narrow_grace),
    },
    {
      .type     = PT_U32,
      .id       = "blind_wait",
      .name     = N_("Time for a blind tune (seconds)"),
      .desc     = N_("A blind tune of the blindscan page gets this many "
                     "seconds to find its carrier: the second tuner of "
                     "the live view tunes again when it has not locked "
                     "by then, and the scan of a carrier a blindscan "
                     "found waits longer by what this exceeds 6 s. "
                     "Raise it for a tuner whose driver searches long "
                     "(a Si2183: up to 15 s). The slave tuners of this "
                     "tuner use its value."),
      .opts     = PO_ADVANCED,
      .def.u32  = LINUXDVB_BLIND_WAIT,
      .off      = offsetof(linuxdvb_frontend_t, lfe_blind_wait),
    },
    {
      .type     = PT_U32,
      .id       = "spectrum_wait",
      .name     = N_("Time for a spectrum (seconds)"),
      .desc     = N_("A blindscan waits this long for the spectrum of "
                     "one band and polarisation (of one slice through "
                     "Unicable) before it gives up. Raise it for a "
                     "tuner that sweeps slowly (a Si2183 takes about "
                     "60 s for a whole band)."),
      .opts     = PO_ADVANCED,
      .def.u32  = LINUXDVB_SPECTRUM_WAIT,
      .off      = offsetof(linuxdvb_frontend_t, lfe_spectrum_wait),
    },
#endif
    {
      .id       = "networks",
      .type     = PT_NONE,
    },
    {}
  }
};

const idclass_t linuxdvb_frontend_dvbs_slave_class =
{
  .ic_super      = &linuxdvb_frontend_class,
  .ic_class      = "linuxdvb_frontend_dvbs_slave",
  .ic_doc        = tvh_doc_linuxdvb_frontend_dvbs_class,
  .ic_caption    = N_("TV Adapters - Linux DVB-S Slave Frontend"),
  .ic_properties = (const property_t[]){
    {
      .type     = PT_STR,
      .id       = "fe_master",
      .name     = N_("Master tuner"),
      .desc     = N_("The signal from the standard universal LNB can be "
                     "split using a simple coaxial splitter "
                     "(no multiswitch) to several outputs. In this "
                     "case, the position, the polarization and low-high "
                     "band settings must be equal. If you set another "
                     "tuner as master, then this tuner will act as "
                     "a slave and Tvheadend will ensure that this tuner "
                     "will not use incompatible parameters (position, "
                     "polarization, lo-hi)."),
      .list     = linuxdvb_frontend_dvbs_class_master_enum,
      .off      = offsetof(linuxdvb_frontend_t, lfe_master),
    },
    {
      .id       = "networks",
      .type     = PT_NONE,
    },
    {}
  }
};

const idclass_t linuxdvb_frontend_dvbc_class =
{
  .ic_super      = &linuxdvb_frontend_class,
  .ic_class      = "linuxdvb_frontend_dvbc",
  .ic_doc        = tvh_doc_linuxdvb_frontend_dvbc_class,
  .ic_caption    = N_("TV Adapters - Linux DVB-C Frontend"),
  .ic_properties = (const property_t[]){
    {}
  }
};

const idclass_t linuxdvb_frontend_atsc_t_class =
{
  .ic_super      = &linuxdvb_frontend_class,
  .ic_class      = "linuxdvb_frontend_atsc_t",
  .ic_doc        = tvh_doc_linuxdvb_frontend_dvbt_class,
  .ic_caption    = N_("TV Adapters - Linux ATSC-T Frontend"),
  .ic_properties = (const property_t[]){
    {}
  }
};

const idclass_t linuxdvb_frontend_atsc_c_class =
{
  .ic_super      = &linuxdvb_frontend_class,
  .ic_class      = "linuxdvb_frontend_atsc_c",
  .ic_doc        = tvh_doc_linuxdvb_frontend_dvbc_class,
  .ic_caption    = N_("TV Adapters - Linux ATSC-C Frontend"),
  .ic_properties = (const property_t[]){
    {}
  }
};

const idclass_t linuxdvb_frontend_isdb_t_class =
{
  .ic_super      = &linuxdvb_frontend_class,
  .ic_class      = "linuxdvb_frontend_isdb_t",
  .ic_doc        = tvh_doc_linuxdvb_frontend_dvbt_class,
  .ic_caption    = N_("TV Adapters - Linux ISDB-T Frontend"),
  .ic_properties = (const property_t[]){
    {}
  }
};

const idclass_t linuxdvb_frontend_isdb_c_class =
{
  .ic_super      = &linuxdvb_frontend_class,
  .ic_class      = "linuxdvb_frontend_isdb_c",
  .ic_doc        = tvh_doc_linuxdvb_frontend_dvbc_class,
  .ic_caption    = N_("TV Adapters - Linux ISDB-C Frontend"),
  .ic_properties = (const property_t[]){
    {}
  }
};

const idclass_t linuxdvb_frontend_isdb_s_class =
{
  .ic_super      = &linuxdvb_frontend_class,
  .ic_class      = "linuxdvb_frontend_isdb_s",
  .ic_doc        = tvh_doc_linuxdvb_frontend_dvbs_class,
  .ic_caption    = N_("TV Adapters - Linux ISDB-S Frontend (Master)"),
  .ic_properties = (const property_t[]){
    {}
  }
};

const idclass_t linuxdvb_frontend_dtmb_class =
{
  .ic_super      = &linuxdvb_frontend_class,
  .ic_class      = "linuxdvb_frontend_dab",
  .ic_caption    = N_("TV Adapters - DTMB Frontend"),
  .ic_properties = (const property_t[]){
    {}
  }
};

const idclass_t linuxdvb_frontend_dab_class =
{
  .ic_super      = &linuxdvb_frontend_class,
  .ic_class      = "linuxdvb_frontend_dab",
  .ic_caption    = N_("TV Adapters - Linux DAB Frontend"),
  .ic_properties = (const property_t[]){
    {}
  }
};

/* **************************************************************************
 * Class methods
 * *************************************************************************/

static void
linuxdvb_frontend_close_fd ( linuxdvb_frontend_t *lfe, const char *name )
{
  char buf[256];

  if (lfe->lfe_fe_fd <= 0)
    return;

  if (name == NULL) {
    lfe->mi_display_name((mpegts_input_t *)lfe, buf, sizeof(buf));
    name = buf;
  }

  tvhtrace(LS_LINUXDVB, "%s - closing FE %s (%d)",
           name, lfe->lfe_fe_path, lfe->lfe_fe_fd);
  close(lfe->lfe_fe_fd);
  lfe->lfe_fe_fd = -1;
#if ENABLE_LINUXDVB_NEUMO
  /* the RF input this device reserved went with it: the next tune reserves
   * anew before it tells the driver the input is set up */
  lfe->lfe_sec_configured = 0;
  lfe->lfe_rf_slave = 0;
#endif
  if (lfe->lfe_satconf)
    linuxdvb_satconf_reset(lfe->lfe_satconf);
}

static int
linuxdvb_frontend_open_fd ( linuxdvb_frontend_t *lfe, const char *name )
{
  linuxdvb_frontend_t *lfe2;
  const char *extra = "";
  char buf[256];

  if (lfe->lfe_fe_fd > 0)
    return 0;

  if (name == NULL) {
    lfe->mi_display_name((mpegts_input_t *)lfe, buf, sizeof(buf));
    name = buf;
  }

  /* Share FD across frontends */
  LIST_FOREACH(lfe2, &lfe->lfe_adapter->la_frontends, lfe_link) {
    if (lfe2 == lfe || strcmp(lfe->lfe_fe_path, lfe2->lfe_fe_path))
      continue;
    if (lfe2->lfe_fe_fd > 0) {
      lfe->lfe_fe_fd = dup(lfe2->lfe_fe_fd);
      extra = " (shared)";
      break;
    }
  }

  if (lfe->lfe_fe_fd <= 0) {
    lfe->lfe_fe_fd = tvh_open(lfe->lfe_fe_path, O_RDWR | O_NONBLOCK, 0);
    extra = "";
  }

  tvhtrace(LS_LINUXDVB, "%s - opening FE %s (%d)%s",
           name, lfe->lfe_fe_path, lfe->lfe_fe_fd, extra);

  return lfe->lfe_fe_fd <= 0;
}

static void
linuxdvb_frontend_enabled_updated ( mpegts_input_t *mi )
{
  char buf[512];
  linuxdvb_frontend_t *lfe = (linuxdvb_frontend_t*)mi;

  mi->mi_display_name(mi, buf, sizeof(buf));

  /* Ensure disabled */
  if (!mi->mi_enabled) {
    tvhtrace(LS_LINUXDVB, "%s - disabling tuner", buf);
#if ENABLE_LINUXDVB_NEUMO
    /* a blindscan reads the spectrum through the device: it ends first */
    linuxdvb_blindscan_frontend_gone(lfe);
#endif
    linuxdvb_frontend_wait_feed_lost(lfe);
    linuxdvb_frontend_close_fd(lfe, buf);
    mtimer_disarm(&lfe->lfe_monitor_timer);

  /* Ensure FE opened (if not powersave) */
  } else if (!lfe->lfe_powersave && lfe->lfe_fe_fd <= 0 && lfe->lfe_fe_path) {

    linuxdvb_frontend_open_fd(lfe, buf);

  }
}

static int linuxdvb_frontend_rf_input_weight
  ( linuxdvb_frontend_t *master, mpegts_mux_t *mm, int flags, int weight );

static int
linuxdvb_frontend_get_weight ( mpegts_input_t *mi, mpegts_mux_t *mm, int flags, int weight )
{
  int w = 0;
  linuxdvb_frontend_t *lfe = (linuxdvb_frontend_t*)mi, *lfe2, *master = lfe;
  LIST_FOREACH(lfe2, &lfe->lfe_adapter->la_frontends, lfe_link) {
    if (!lfe_group(lfe, lfe2))
      continue;
    w = MAX(w, mpegts_input_get_weight((mpegts_input_t*)lfe2, mm, flags, weight));
  }
  /* a tuner whose RF input (that of its master, shared with the slaves)
   * is set up for another mux: what it takes is that use of the input
   * (linuxdvb_frontend_rf_input_make_room stops it) - an idle slave is no
   * free tuner then, one that is really free comes first */
  if (mm != NULL && lfe->lfe_type == DVB_TYPE_S) {
    if (lfe->lfe_master)
      master = linuxdvb_frontend_master(lfe);
    if (master != NULL && master->lfe_type == DVB_TYPE_S && master->lfe_satconf != NULL &&
        master->lfe_refcount > 0 &&
        !linuxdvb_satconf_match_mux(master->lfe_satconf, mm,
                                    linuxdvb_path_intended(mi, mm, flags, weight))) {
      int rw = linuxdvb_frontend_rf_input_weight(master, mm, flags, weight);
      w = MAX(w, rw);
    }
  }
  return w;
}

static int
linuxdvb_frontend_get_priority ( mpegts_input_t *mi, mpegts_mux_t *mm, int flags )
{
  linuxdvb_frontend_t *lfe = (linuxdvb_frontend_t*)mi;
  linuxdvb_satconf_t *ls = linuxdvb_frontend_rf_satconf(lfe);
  int r = mpegts_input_get_priority(mi, mm, flags);
  if (ls)
    r += linuxdvb_satconf_get_priority(ls, mm);
  return r;
}

#if ENABLE_LINUXDVB_NEUMO
/* a carrier a tuner searches long for, and whose data fill the buffers of
 * a driver slowly: below 2.5 MBd (the tune searches it blind,
 * linuxdvb_frontend_tune0()) */
#define LINUXDVB_NARROW_SR 2500000

static int
linuxdvb_frontend_narrow ( mpegts_mux_t *mm )
{
  uint32_t sr;

  if (mm == NULL || !idnode_is_instance(&mm->mm_id, &dvb_mux_dvbs_class))
    return 0;
  sr = ((dvb_mux_t *)mm)->lm_tuning.u.dmc_fe_qpsk.symbol_rate;
  return sr > 0 && sr < LINUXDVB_NARROW_SR;
}
#endif

/* the satconf a frontend tunes with: a slave has that of its master (the
 * RF input) */
linuxdvb_satconf_t *
linuxdvb_frontend_rf_satconf ( linuxdvb_frontend_t *lfe )
{
  linuxdvb_frontend_t *lfe2 = NULL;

  if (lfe->lfe_master)
    lfe2 = linuxdvb_frontend_master(lfe);
  return lfe2 && lfe2->lfe_satconf ? lfe2->lfe_satconf : lfe->lfe_satconf;
}

/* the way the frontend receives a mux: through the element of its satconf
 * (a slave: of its master's) */
int
linuxdvb_frontend_get_path ( mpegts_input_t *mi, mpegts_mux_t *mm )
{
  linuxdvb_frontend_t *lfe = (linuxdvb_frontend_t*)mi;
  linuxdvb_satconf_t *ls;

  if (lfe->lfe_type != DVB_TYPE_S || mm == NULL ||
      (ls = linuxdvb_frontend_rf_satconf(lfe)) == NULL)
    return MM_PATH_NONE;
  return linuxdvb_satconf_get_path(ls, mm);
}

/* what a scan gets with a lock: the grace without the time a narrow
 * carrier is given to be found (it was found) */
static int linuxdvb_frontend_get_grace ( mpegts_input_t *mi, mpegts_mux_t *mm );
#if ENABLE_LINUXDVB_NEUMO
static int linuxdvb_frontend_blind_extra ( linuxdvb_frontend_t *lfe, mpegts_mux_t *mm );
#endif
static int
linuxdvb_frontend_get_grace_locked ( mpegts_input_t *mi, mpegts_mux_t *mm )
{
  int r = linuxdvb_frontend_get_grace(mi, mm);
#if ENABLE_LINUXDVB_NEUMO
  linuxdvb_frontend_t *lfe = (linuxdvb_frontend_t*)mi;
  linuxdvb_frontend_t *lfe2 = NULL;

  if (mm && lfe->lfe_neumo_supported && lfe->lfe_type == DVB_TYPE_S &&
      linuxdvb_frontend_narrow(mm)) {
    if (lfe->lfe_master)
      lfe2 = linuxdvb_frontend_master(lfe);
    r -= (lfe2 ?: lfe)->lfe_narrow_grace;
  }
  /* (nor the time a blind tune of a blindscan is given longer) */
  r -= linuxdvb_frontend_blind_extra(lfe, mm);
#endif
  return r;
}

static int
linuxdvb_frontend_get_grace ( mpegts_input_t *mi, mpegts_mux_t *mm )
{
  linuxdvb_frontend_t *lfe = (linuxdvb_frontend_t*)mi;
  linuxdvb_satconf_t *ls = linuxdvb_frontend_rf_satconf(lfe);
  mpegts_mux_instance_t *mmi = NULL;
#if ENABLE_LINUXDVB_NEUMO
  linuxdvb_frontend_t *lfe2 = NULL;
#endif
  int r;
  /* the switch and rotor times of the master count for a slave as well;
   * the last start of the mux here did not move the dish (a mux kept
   * warm): no rotor time */
  if (ls && mm)
    LIST_FOREACH(mmi, &mm->mm_instances, mmi_mux_link)
      if (mmi->mmi_input == mi)
        break;
  r = ls ? linuxdvb_satconf_get_grace(ls, mm, mmi && (mmi->mmi_start_flags & SUBSCRIPTION_NOMOVE))
         : lfe->lfe_grace_period;
#if ENABLE_LINUXDVB_NEUMO
  /* a narrow carrier may need a long search, or more than one (see
   * linuxdvb_frontend_search_again): its scan gets the time set for that
   * at the tuner - a slave has the value of its master */
  if (mm && lfe->lfe_neumo_supported && lfe->lfe_type == DVB_TYPE_S &&
      linuxdvb_frontend_narrow(mm)) {
    if (lfe->lfe_master)
      lfe2 = linuxdvb_frontend_master(lfe);
    r += (lfe2 ?: lfe)->lfe_narrow_grace;
  }
  /* a tune a blindscan asked for searches its carrier blind: the time the
   * tuner is given for that above the usual one (a slow driver) on top */
  r += linuxdvb_frontend_blind_extra(lfe, mm);
#endif
  return r;
}

/* the tuner setting up the RF input of the master tuner (the master or one
 * of its slaves, ls_drive) has not tuned yet: the driver lets a tuner join
 * the input as a slave only after that (DTV_SET_SEC_CONFIGURED) */
static int
linuxdvb_frontend_rf_input_in_setup ( linuxdvb_frontend_t *master )
{
  linuxdvb_satconf_t *ls = master->lfe_satconf;

  return ((linuxdvb_frontend_t *)(ls->ls_drive ?: ls->ls_frontend))->lfe_in_setup;
}

#if ENABLE_LINUXDVB_NEUMO
/* lfe and lfe2 are master and slave, or slaves of one master: the loop of
 * linuxdvb_frontend_is_enabled() looks after them */
static int
linuxdvb_frontend_linked ( linuxdvb_frontend_t *lfe, linuxdvb_frontend_t *lfe2 )
{
  return linuxdvb_frontend_slave_of(lfe, lfe2) || linuxdvb_frontend_slave_of(lfe2, lfe) ||
         (lfe->lfe_master && lfe2->lfe_master && !strcmp(lfe->lfe_master, lfe2->lfe_master));
}

int
linuxdvb_frontend_same_demod ( linuxdvb_frontend_t *lfe, linuxdvb_frontend_t *lfe2 )
{
  return lfe_group(lfe, lfe2);
}

/* lfe2 listens to the cable of lfe. The RF input of a Neumo card tells it;
 * a tuner without one (a card with one input per tuner, a pair of tuners
 * behind one socket) shares its cable with the tuners it is linked to as
 * master and slave */
int
linuxdvb_frontend_shares_input ( linuxdvb_frontend_t *lfe, linuxdvb_frontend_t *lfe2 )
{
  if (lfe == lfe2)
    return 0;
  if (linuxdvb_frontend_rf_port(lfe) || linuxdvb_frontend_rf_port(lfe2))
    return linuxdvb_frontend_same_rf_input(lfe, lfe2);
  return lfe->lfe_type == DVB_TYPE_S && lfe2->lfe_type == DVB_TYPE_S &&
         linuxdvb_frontend_linked(lfe, lfe2);
}

int
linuxdvb_frontend_blind_wait ( linuxdvb_frontend_t *lfe )
{
  linuxdvb_frontend_t *master = lfe->lfe_master ? linuxdvb_frontend_master(lfe) : NULL;
  uint32_t w = (master ?: lfe)->lfe_blind_wait;

  return w < 1 ? 1 : w > 600 ? 600 : (int)w;
}

/* what the scan of a tune asked for by a blindscan waits longer: the time
 * the tuner gives a blind tune above the usual one */
static int
linuxdvb_frontend_blind_extra ( linuxdvb_frontend_t *lfe, mpegts_mux_t *mm )
{
  int w;

  if (mm == NULL || !lfe->lfe_neumo_supported || lfe->lfe_type != DVB_TYPE_S ||
      !idnode_is_instance(&mm->mm_id, &dvb_mux_dvbs_class) ||
      !dvb_mux_blind_tune((dvb_mux_t *)mm))
    return 0;
  w = linuxdvb_frontend_blind_wait(lfe);
  return w > LINUXDVB_BLIND_WAIT ? w - LINUXDVB_BLIND_WAIT : 0;
}

/*
 * Another tuner of the card on the same RF input that sets the input up by
 * itself (each with its own satconf, no master tuner between them): it can
 * be joined only for a mux its present setup fits - the same position, band
 * and polarisation. The second demod on an input is the driver's slave and
 * cannot change the voltage, the tone or the switch: it would listen to the
 * wrong band or satellite. 1 = nothing in the way.
 */
static int
linuxdvb_frontend_rf_input_fits1
  ( linuxdvb_frontend_t *lfe, linuxdvb_frontend_t *lfe2, mpegts_mux_t *mm, int path )
{
  if (lfe2 == lfe || lfe_group(lfe, lfe2) || lfe2->lfe_refcount <= 0 ||
      lfe2->lfe_satconf == NULL || !linuxdvb_frontend_same_rf_input(lfe, lfe2) ||
      linuxdvb_frontend_linked(lfe, lfe2))
    return 1;
  /* (with the satconf lfe tunes with: a slave's is its master's, its
   * own is none - Unicable on the master's side would be missed) */
  return !linuxdvb_frontend_rf_input_in_setup(lfe2) &&
         linuxdvb_satconf_rf_input_fits(lfe2->lfe_satconf, linuxdvb_frontend_rf_satconf(lfe), mm, path);
}

/* ... all of them */
static int
linuxdvb_frontend_rf_input_fits ( linuxdvb_frontend_t *lfe, mpegts_mux_t *mm, int path )
{
  tvh_hardware_t *th;
  linuxdvb_adapter_t *la;
  linuxdvb_frontend_t *lfe2;

  LINUXDVB_FOREACH_FRONTEND(th, la, lfe2)
    if (!linuxdvb_frontend_rf_input_fits1(lfe, lfe2, mm, path))
      return 0;
  return 1;
}

/* the tuners of other demods that use the RF input of lfe now */
int
linuxdvb_frontend_rf_input_others ( linuxdvb_frontend_t *lfe )
{
  tvh_hardware_t *th;
  linuxdvb_adapter_t *la;
  linuxdvb_frontend_t *lfe2;
  int n = 0;

  if (!linuxdvb_frontend_rf_port(lfe))
    return 0;
  /* a tuner that receives a mux of its own or tunes one: a master whose
   * count only comes from lfe (the slave that sets the input up itself)
   * does not use the input with its demod */
  LINUXDVB_FOREACH_FRONTEND(th, la, lfe2)
    if (lfe2 != lfe && !lfe_group(lfe, lfe2) && linuxdvb_frontend_works(lfe2) &&
        linuxdvb_frontend_same_rf_input(lfe, lfe2))
      n++;
  return n;
}

/* lfe gives its own reservation of the RF input back: the devices of its
 * demod close (the driver keeps a reservation until then) */
void
linuxdvb_frontend_rf_input_drop ( linuxdvb_frontend_t *lfe )
{
  linuxdvb_frontend_t *lfe2;

  LIST_FOREACH(lfe2, &lfe->lfe_adapter->la_frontends, lfe_link)
    if (lfe2 == lfe || lfe_group(lfe, lfe2))
      linuxdvb_frontend_close_fd(lfe2, NULL);
}

/* ... and opens its own for the next try */
int
linuxdvb_frontend_rf_input_reopen ( linuxdvb_frontend_t *lfe )
{
  return linuxdvb_frontend_open_fd(lfe, NULL);
}
#endif

/* a tuner on the RF input of the master tuner: the master or one of its
 * slaves */
static int
linuxdvb_frontend_on_rf_input ( linuxdvb_frontend_t *master, linuxdvb_frontend_t *lfe )
{
  return lfe == master || linuxdvb_frontend_slave_of(lfe, master);
}

/* the weight of what uses the RF input of the master tuner (the master and
 * its slaves), or of what the input is being set up for */
static int
linuxdvb_frontend_rf_input_weight
  ( linuxdvb_frontend_t *master, mpegts_mux_t *mm, int flags, int weight )
{
  tvh_hardware_t *th;
  linuxdvb_adapter_t *la;
  linuxdvb_frontend_t *lfe2;
  int w = 0;

  LINUXDVB_FOREACH_FRONTEND(th, la, lfe2)
    if (linuxdvb_frontend_on_rf_input(master, lfe2))
      w = MAX(w, mpegts_input_get_weight((mpegts_input_t *)lfe2, mm, flags, weight));
  return w;
}

/* the weight of what the RF path of a tuner is being set up for: whatever
 * uses the input, because a slave counts on the setup of its master */
static int
linuxdvb_frontend_setup_weight
  ( linuxdvb_frontend_t *lfe, mpegts_mux_t *mm, int flags, int weight )
{
  linuxdvb_frontend_t *master = lfe->lfe_master ? linuxdvb_frontend_master(lfe) : lfe;

  if (lfe->lfe_type != DVB_TYPE_S || master == NULL)
    return mpegts_input_get_weight((mpegts_input_t *)lfe, mm, flags, weight);
  return linuxdvb_frontend_rf_input_weight(master, mm, flags, weight);
}

int
linuxdvb_frontend_rf_input_path
  ( linuxdvb_frontend_t *lfe, mpegts_mux_t *mm, int flags, int weight )
{
  linuxdvb_frontend_t *master = lfe->lfe_master ? linuxdvb_frontend_master(lfe) : lfe;
  linuxdvb_satconf_t *ls;
  int path;

  if (lfe->lfe_type != DVB_TYPE_S || master == NULL || master->lfe_type != DVB_TYPE_S ||
      (ls = master->lfe_satconf) == NULL || master->lfe_refcount <= 0 ||
      ls->ls_mmi == NULL || ls->ls_mmi_lse == NULL)
    return MM_PATH_NONE;
  /* (while the input is being set up, it cannot be joined yet) */
  if (linuxdvb_frontend_rf_input_in_setup(master) ||
      weight > linuxdvb_frontend_rf_input_weight(master, mm, flags, weight))
    return MM_PATH_NONE;
  path = linuxdvb_path_of_ele(ls->ls_mmi_lse);
  return linuxdvb_satconf_match_mux(ls, mm, path) ? path : MM_PATH_NONE;
}

/* the muxes running on a tuner of the RF input (their use of it weighs w)
 * stop: the tuner named taker takes the input for mm */
static void
linuxdvb_frontend_rf_input_stop
  ( linuxdvb_frontend_t *lfe, int w, const char *taker, const mpegts_mux_t *mm, int weight )
{
  mpegts_mux_instance_t *mmi = LIST_FIRST(&lfe->mi_mux_active);
  char buf[256];

  lfe->mi_display_name((mpegts_input_t *)lfe, buf, sizeof(buf));
  while (mmi != NULL) {
    tvhinfo(LS_LINUXDVB, "%s - %s (weight %d) stops: %s takes the RF input for %s (weight %d)",
            buf, mmi->mmi_mux->mm_nicename, w, taker, mm->mm_nicename, weight);
    mmi->mmi_mux->mm_stop(mmi->mmi_mux, 1, SM_CODE_SUBSCRIPTION_OVERRIDDEN);
    if (LIST_FIRST(&lfe->mi_mux_active) == mmi)
      break;
    mmi = LIST_FIRST(&lfe->mi_mux_active);
  }
}

/*
 * The RF input of tuner lfe (its own with slaves, or its master's) is set up
 * for another mux than mmi's (another switch position, polarisation or band)
 * and tuners use it: a subscription heavier than all of them takes the
 * input, they stop and lfe sets it up anew. An equal or lighter one waits
 * (linuxdvb_frontend_is_enabled says so before; here non-zero). Without this
 * an EPG grab on two tuners of the input kept a scan of another position
 * off the input: the weight only counted while a single tuner used it.
 */
static int
linuxdvb_frontend_rf_input_make_room
  ( linuxdvb_frontend_t *lfe, mpegts_mux_instance_t *mmi, int weight )
{
  tvh_hardware_t *th;
  linuxdvb_adapter_t *la;
  linuxdvb_frontend_t *master = lfe;
  linuxdvb_frontend_t *lfe2;
  char buf1[256];
  int w;

  if (lfe->lfe_type != DVB_TYPE_S)
    return 0;
  if (lfe->lfe_master)
    master = linuxdvb_frontend_master(lfe);
  if (master == NULL || master->lfe_type != DVB_TYPE_S || master->lfe_satconf == NULL ||
      master->lfe_refcount <= 0 ||
      linuxdvb_satconf_match_mux(master->lfe_satconf, mmi->mmi_mux,
                                 linuxdvb_path_intended((mpegts_input_t *)lfe, mmi->mmi_mux,
                                                        mmi->mmi_start_flags, weight)))
    return 0;
  w = linuxdvb_frontend_rf_input_weight(master, mmi->mmi_mux, 0, weight);
  lfe->mi_display_name((mpegts_input_t *)lfe, buf1, sizeof(buf1));
  if (w >= weight) {
    tvhdebug(LS_LINUXDVB, "%s - the RF input is set up for another mux and its use weighs %d, "
             "not less than %d for %s", buf1, w, weight, mmi->mmi_mux->mm_nicename);
    return 1;
  }
  LINUXDVB_FOREACH_FRONTEND(th, la, lfe2) {
    if (lfe2 != lfe && linuxdvb_frontend_on_rf_input(master, lfe2))
      linuxdvb_frontend_rf_input_stop(lfe2, w, buf1, mmi->mmi_mux, weight);
  }
  if (master->lfe_refcount > 0) {
    tvhwarn(LS_LINUXDVB, "%s - the RF input did not become free for %s", buf1,
            mmi->mmi_mux->mm_nicename);
    return 1;
  }
  return 0;
}

/* the tuners of the group of lfe (they share a demodulator): what runs on
 * them weighs less than this subscription, else it waits */
static int
linuxdvb_frontend_group_enabled
  ( linuxdvb_frontend_t *lfe, mpegts_mux_t *mm, int flags, int weight )
{
  linuxdvb_frontend_t *lfe2;
  int w = -1;

  LIST_FOREACH(lfe2, &lfe->lfe_adapter->la_frontends, lfe_link) {
    if (lfe2 == lfe || !lfe_group(lfe, lfe2)) continue;
    w = MAX(w, mpegts_input_get_weight((mpegts_input_t *)lfe2, mm, flags, weight));
  }
  return w >= weight ? MI_IS_ENABLED_RETRY : MI_IS_ENABLED_OK;
}

/* the RF input of the master tuner is set up for another mux than mm: a
 * subscription heavier than all that use the input takes it
 * (linuxdvb_frontend_rf_input_make_room), an equal or lighter one waits.
 * fallback: the rotor standing in for the fixed dish - only while nothing
 * but background work uses the input */
static int
linuxdvb_frontend_rf_input_take
  ( linuxdvb_frontend_t *lfe, linuxdvb_frontend_t *master, mpegts_mux_t *mm,
    int flags, int weight, int fallback )
{
  int w = linuxdvb_frontend_rf_input_weight(master, mm, flags, weight);
  if (weight <= w || (fallback && w >= LINUXDVB_ROTOR_BUSY))
    return MI_IS_ENABLED_RETRY;
  return linuxdvb_frontend_group_enabled(lfe, mm, flags, weight);
}

int
linuxdvb_frontend_usable
  ( linuxdvb_frontend_t *lfe, mpegts_mux_t *mm, int flags, int weight )
{
  int w;

  if (lfe->lfe_fe_path == NULL)
    return MI_IS_ENABLED_NEVER;
  w = mpegts_input_is_enabled((mpegts_input_t *)lfe, mm, flags, weight);
  if (w != MI_IS_ENABLED_OK)
    return w;
  if (access(lfe->lfe_fe_path, R_OK | W_OK))
    return MI_IS_ENABLED_NEVER;
#if ENABLE_LINUXDVB_NEUMO
  if (linuxdvb_frontend_blindscan_busy(lfe))
    return MI_IS_ENABLED_RETRY;
#endif
  if (mm == NULL)
    return MI_IS_ENABLED_OK;
  /* a mux tuned for its BBFrames: only a frontend whose driver puts them out */
  if (idnode_is_instance(&mm->mm_id, &dvb_mux_dvbs_class) && ((dvb_mux_t *)mm)->lm_frames &&
      !lfe->lfe_supports_bbframes)
    return MI_IS_ENABLED_NEVER;
  /* The tuner is being set up for another mux, which takes up to a minute if
   * the dish has to move. An equal or lighter subscription waits for that. A
   * heavier one takes the tuner, just as it takes one that receives: a viewer
   * who zaps away from a moving dish does not wait for its arrival because
   * the mux is kept warm. What joins the tuner for the mux that it is set up
   * for waits with it, as its first client does. */
  if (lfe->lfe_in_setup &&
      !(mm->mm_active && mm->mm_active->mmi_input == (mpegts_input_t *)lfe) &&
      weight <= linuxdvb_frontend_setup_weight(lfe, mm, flags, weight))
    return MI_IS_ENABLED_RETRY;
  return MI_IS_ENABLED_OK;
}

static int
linuxdvb_frontend_is_enabled
  ( mpegts_input_t *mi, mpegts_mux_t *mm, int flags, int weight )
{
  linuxdvb_frontend_t *lfe = (linuxdvb_frontend_t*)mi, *lfe2;
  linuxdvb_adapter_t *la;
  tvh_hardware_t *th;
  int w, fallback, path;

  w = linuxdvb_frontend_usable(lfe, mm, flags, weight);
  if (w != MI_IS_ENABLED_OK || mm == NULL)
    return w;
  if (lfe->lfe_type != DVB_TYPE_S)
    goto ok;

  /* the way to the mux, where both a fixed dish and a rotor reach it (an
   * RF input set up through one way fits no tune through the other) */
  path = linuxdvb_path_intended(mi, mm, flags, weight);
  w = linuxdvb_path_check(mi, mm, flags, weight, path, &fallback);
  if (w != MI_IS_ENABLED_OK)
    return w;
  /* (a mux tuned here through that way has its RF input) */
  if (mm->mm_active && mm->mm_active->mmi_input == mi && path == mm->mm_path_tune)
    goto ok;
  /* the rotor stands in only while it is free: its tuner runs no other mux
   * for more than background work (its RF input: below) */
  if (fallback && LIST_FIRST(&lfe->mi_mux_active) != NULL &&
      mpegts_input_get_weight(mi, mm, flags, weight) >= LINUXDVB_ROTOR_BUSY)
    return MI_IS_ENABLED_RETRY;

  /* a subscription that never moves a dish (a mux kept warm): not while
   * the dish stands elsewhere (a mux running here is tuned, joining it
   * moves nothing) */
  if ((flags & SUBSCRIPTION_NOMOVE) &&
      !(mm->mm_active && mm->mm_active->mmi_input == mi)) {
    linuxdvb_satconf_t *ls = linuxdvb_frontend_rf_satconf(lfe);
    if (ls && linuxdvb_satconf_dish_elsewhere(ls, mm, path))
      return MI_IS_ENABLED_RETRY;
  }

  /* check if any "blocking" tuner is running */
  LINUXDVB_FOREACH_FRONTEND(th, la, lfe2) {
    if (lfe2 == lfe) continue;
    if (lfe2->lfe_type != DVB_TYPE_S) continue;
    if (linuxdvb_frontend_slave_of(lfe, lfe2)) {
      if (lfe2->lfe_satconf == NULL)
        return MI_IS_ENABLED_NEVER; /* invalid master */
      if (lfe2->lfe_refcount <= 0) {
        /* a free RF input of a Neumo card: this tuner sets it up itself
         * (the master's demod may be busy on another input) - when the
         * tuners with their own satconf on that input let it */
        if (linuxdvb_frontend_rf_port(lfe)) {
#if ENABLE_LINUXDVB_NEUMO
          if (!linuxdvb_frontend_rf_input_fits(lfe, mm, path))
            return MI_IS_ENABLED_RETRY;
#endif
          goto ok;
        }
        return MI_IS_ENABLED_RETRY; /* prefer master */
      }
      if (linuxdvb_satconf_match_mux(lfe2->lfe_satconf, mm, path)) {
#if ENABLE_LINUXDVB_NEUMO
        /* it can only join the input once that has been set up (rotor, RF input
         * busy), unless it is the tuner that is doing so, which then starts
         * again */
        if (linuxdvb_frontend_rf_port(lfe) && !lfe->lfe_in_setup &&
            linuxdvb_frontend_rf_input_in_setup(lfe2))
          return MI_IS_ENABLED_RETRY;
#endif
        goto ok;
      }
      /* the input is set up for another mux, or being set up for one */
      return linuxdvb_frontend_rf_input_take(lfe, lfe2, mm, flags, weight, fallback);
    }
    if (linuxdvb_frontend_slave_of(lfe2, lfe) && lfe2->lfe_refcount > 0) {
      if (lfe->lfe_satconf == NULL)
        return MI_IS_ENABLED_NEVER;
      if (linuxdvb_satconf_match_mux(lfe->lfe_satconf, mm, path)) {
        /* the master joins a slave's input: not while it is being set up */
        if (linuxdvb_frontend_rf_input_in_setup(lfe))
          return MI_IS_ENABLED_RETRY;
        goto ok;
      }
      return linuxdvb_frontend_rf_input_take(lfe, lfe, mm, flags, weight, fallback);
    }
  }
#if ENABLE_LINUXDVB_NEUMO
  if (linuxdvb_frontend_rf_port(lfe) && !linuxdvb_frontend_rf_input_fits(lfe, mm, path))
    return MI_IS_ENABLED_RETRY;
#endif


ok:
  return linuxdvb_frontend_group_enabled(lfe, mm, flags, weight);
}

/* the weight of what a tuner receives, but mm */
static int
linuxdvb_frontend_weight_but ( linuxdvb_frontend_t *lfe, const mpegts_mux_t *mm )
{
  mpegts_input_t *mi = (mpegts_input_t *)lfe;
  const mpegts_mux_instance_t *mmi;
  const service_t *s;
  const th_subscription_t *ths;
  int w = 0;

  tvh_mutex_lock(&mi->mi_output_lock);
  LIST_FOREACH(mmi, &mi->mi_mux_active, mmi_active_link)
    if (mmi->mmi_mux != mm)
      LIST_FOREACH(s, &mmi->mmi_mux->mm_transports, s_active_link)
        LIST_FOREACH(ths, &s->s_subscriptions, ths_service_link)
          w = MAX(w, ths->ths_weight);
  tvh_mutex_unlock(&mi->mi_output_lock);
  return w;
}

int
linuxdvb_frontend_blocks
  ( linuxdvb_frontend_t *lfe2, linuxdvb_frontend_t *lfe, mpegts_mux_t *mm, int path, int limit )
{
  linuxdvb_frontend_t *master = lfe->lfe_master ? linuxdvb_frontend_master(lfe) : lfe;
  linuxdvb_satconf_t *ls;

  if (master == NULL)
    return 1;
  if (lfe2 == lfe || (lfe2->lfe_adapter == lfe->lfe_adapter && lfe_group(lfe, lfe2)))
    return linuxdvb_frontend_weight_but(lfe2, mm) >= limit;
  if (lfe2->lfe_type != DVB_TYPE_S)
    return 0;
  if (linuxdvb_frontend_on_rf_input(master, lfe2)) {
    /* (the input as another mux than mm left it may suit mm) */
    ls = master->lfe_satconf;
    if (!lfe2->lfe_in_setup && ls && ls->ls_mmi && ls->ls_mmi->mmi_mux != mm &&
        linuxdvb_satconf_match_mux(ls, mm, path))
      return 0;
    return linuxdvb_frontend_weight_but(lfe2, mm) >= limit;
  }
#if ENABLE_LINUXDVB_NEUMO
  /* a tuner that sets the input up by itself makes room for nothing */
  return !linuxdvb_frontend_rf_input_fits1(lfe, lfe2, mm, path) &&
         !(lfe2->lfe_satconf->ls_mmi && lfe2->lfe_satconf->ls_mmi->mmi_mux == mm);
#else
  return 0;
#endif
}

void
linuxdvb_frontend_ele_gone ( linuxdvb_satconf_t *ls, linuxdvb_satconf_ele_t *lse )
{
  tvh_hardware_t *th;
  linuxdvb_adapter_t *la;
  linuxdvb_frontend_t *lfe;
  mpegts_mux_instance_t *mmi, *next;
  mpegts_mux_t *mm;

  LINUXDVB_FOREACH_FRONTEND(th, la, lfe) {
    if (lfe->lfe_type != DVB_TYPE_S || linuxdvb_frontend_rf_satconf(lfe) != ls)
      continue;
    for (mmi = LIST_FIRST(&lfe->mi_mux_active); mmi; mmi = next) {
      next = LIST_NEXT(mmi, mmi_active_link);
      mm = mmi->mmi_mux;
      if (idnode_set_exists(lse->lse_networks, &mm->mm_network->mn_id) &&
          mm->mm_path_tune == linuxdvb_path_of_ele(lse)) {
        tvhinfo(LS_LINUXDVB, "%s - its satconf element is switched off: its tune ends",
                mm->mm_nicename);
        mpegts_mux_restart(mm);
      }
    }
  }
}

#if ENABLE_LINUXDVB_NEUMO
/* a master tuner: other tuners have it as their master */
static int
linuxdvb_frontend_has_slaves ( linuxdvb_frontend_t *lfe )
{
  tvh_hardware_t *th;
  linuxdvb_adapter_t *la;
  linuxdvb_frontend_t *lfe2;

  LINUXDVB_FOREACH_FRONTEND(th, la, lfe2)
    if (linuxdvb_frontend_slave_of(lfe2, lfe))
      return 1;
  return 0;
}

/* close the frontend device of an idle demod: none of its virtual frontends
 * is in use (they share the device). Returns 1 when a device was open */
static int
linuxdvb_frontend_demod_close ( linuxdvb_frontend_t *lfe )
{
  linuxdvb_frontend_t *lfe2;
  linuxdvb_satconf_t *ls;
  int open = 0;

  /* in use: a frontend of the demod receives or is being set up, a
   * blindscan has it, or it set an RF input up that others use on. A
   * master that is only counted by a slave setting the input up itself
   * (ls_drive) does not use its demod: closed, the slave can have the
   * input - kept, its reservation holds the input against the slave */
  LIST_FOREACH(lfe2, &lfe->lfe_adapter->la_frontends, lfe_link) {
    if (!lfe_group(lfe, lfe2))
      continue;
    if (lfe2->lfe_blindscan || linuxdvb_frontend_works(lfe2))
      return 0;
    ls = lfe2->lfe_satconf;
    if (lfe2->lfe_refcount > 0 &&
        !(ls && ls->ls_drive && ls->ls_drive != (mpegts_input_t *)lfe2))
      return 0;
  }
  if (linuxdvb_frontend_feeds_wait(lfe)) {
    tvhdebug(LS_LINUXDVB, "%s - kept open while a DiSEqC wait sent through its demod runs",
             lfe->mi_name ?: "");
    return 0;
  }
  LIST_FOREACH(lfe2, &lfe->lfe_adapter->la_frontends, lfe_link)
    if (lfe_group(lfe, lfe2)) {
      open |= lfe2->lfe_fe_fd > 0;
      mtimer_disarm(&lfe2->lfe_monitor_timer);
      linuxdvb_frontend_close_fd(lfe2, NULL);
    }
  return open;
}

/* An idle demod of a shared RF input (master and slaves) is closed - all its
 * virtual frontends, they share the device; when the input is free, every
 * idle demod that set it up or joined it (linuxdvb_frontend_rf_input_release:
 * the master's demod stays reserved after the master was stopped while a
 * slave still used the input). After the stop of a mux, and at the end of a
 * DiSEqC wait that kept the device open beyond it. master: the one a slave
 * that stops was counted on, NULL: by the setting of lfe */
static void
linuxdvb_frontend_idle_close ( linuxdvb_frontend_t *lfe, linuxdvb_frontend_t *master )
{
  if (!linuxdvb_frontend_rf_port(lfe) || lfe->lfe_refcount > 0 ||
      !(master || lfe->lfe_master || linuxdvb_frontend_has_slaves(lfe)))
    return;
  linuxdvb_frontend_demod_close(lfe);
  if (master == NULL)
    master = lfe->lfe_master ? linuxdvb_frontend_master(lfe) : lfe;
  if (master && master->lfe_refcount <= 0)
    linuxdvb_frontend_rf_input_release(lfe, 0);
}

#endif /* ENABLE_LINUXDVB_NEUMO */

void
linuxdvb_frontend_diseqc_done ( linuxdvb_frontend_t *lfe )
{
#if ENABLE_LINUXDVB_NEUMO
  linuxdvb_frontend_idle_close(lfe, NULL);
#endif
}

#if ENABLE_LINUXDVB_NEUMO

void
linuxdvb_frontend_wait_close ( linuxdvb_frontend_t *lfe )
{
  if (linuxdvb_frontend_rf_port(lfe))
    linuxdvb_frontend_demod_close(lfe);
}

/*
 * The driver releases the reservation of an RF input by a demod only when its
 * frontend device is closed (the frontend sleeps): an idle demod that set up
 * the input or joined it keeps it, and the next tuner setting up the input
 * only becomes its slave - its LNB and DiSEqC commands fail (EPERM). Closes
 * the idle demods of the tuners sharing the RF input of lfe (its master and
 * the master's slaves), lfe's own too unless except_own. For a tuner setting
 * up the input (except_own) also those of the other tuners of the card on
 * the input: without a master tuner set they know nothing of each other.
 * Returns the number of devices closed.
 */
int
linuxdvb_frontend_rf_input_release ( linuxdvb_frontend_t *lfe, int except_own )
{
  tvh_hardware_t *th;
  linuxdvb_adapter_t *la;
  linuxdvb_frontend_t *master = lfe, *lfe2;
  int n = 0;

  if (!linuxdvb_frontend_rf_port(lfe))
    return 0;
  if (lfe->lfe_master) {
    master = linuxdvb_frontend_master(lfe);
    if (master == NULL)
      return 0;
  }
  LINUXDVB_FOREACH_FRONTEND(th, la, lfe2) {
    if (!linuxdvb_frontend_on_rf_input(master, lfe2) &&
        !(except_own && linuxdvb_frontend_same_rf_input(lfe, lfe2)))
      continue;
    if (lfe2->lfe_fe_fd <= 0 || (except_own && lfe_group(lfe, lfe2)))
      continue;
    n += linuxdvb_frontend_demod_close(lfe2);
  }
  return n;
}

/* a blindscan takes the frontend (global_lock): its device open */
int
linuxdvb_frontend_blindscan_open ( linuxdvb_frontend_t *lfe )
{
  char buf[256];

  lfe->mi_display_name((mpegts_input_t *)lfe, buf, sizeof(buf));
  return linuxdvb_frontend_open_fd(lfe, buf);
}

/* ... and gives it back (global_lock): the next tune sets the RF path up
 * again. A blindscan that had the RF input alone frees it as a stopped
 * tuner does: the driver keeps the reservation while the device is open, the
 * next tuner on the input (a slave counting on this one as its master too)
 * would only become a slave. Otherwise an unused device is closed as after
 * a tune */
void
linuxdvb_frontend_blindscan_close ( linuxdvb_frontend_t *lfe, int rf_input )
{
  if (lfe->lfe_satconf)
    linuxdvb_satconf_blindscan_end(lfe->lfe_satconf);
  if (rf_input && linuxdvb_frontend_rf_port(lfe)) {
    linuxdvb_frontend_demod_close(lfe);
    linuxdvb_frontend_rf_input_release(lfe, 0);
  } else if (!lfe->lfe_refcount && lfe->lfe_powersave) {
    /* The monitor closes the device, as it does after a stopped mux. It knows
     * what may still depend on it: a dish that is on its way because the
     * blindscan was stopped, or a slave of the Unicable group that receives
     * with the LNB voltage of this tuner. */
    mtimer_arm_rel(&lfe->lfe_monitor_timer, linuxdvb_frontend_monitor, lfe, sec2mono(1));
  }
}

/* the second tuner of a live view gives its demod back (global_lock, no
 * longer reserved): its device closes - the driver frees its reservation of
 * the RF input as a slave - unless another frontend of the demod uses it */
void
linuxdvb_frontend_live_close ( linuxdvb_frontend_t *lfe )
{
  linuxdvb_frontend_demod_close(lfe);
}
#endif

/*
 * What has become of the tune of mm. It has failed if it did not find the
 * carrier in its time, or if it lost the carrier and has not got it back. A
 * tune that has not had its time yet says nothing (a viewer may zap away at
 * once), nor does a blind tune at another frequency than that of the mux.
 */
enum {
  LINUXDVB_TUNE_OPEN,       /* it has a lock, or still has time to find one */
  LINUXDVB_TUNE_NO_LOCK,    /* it never had one */
  LINUXDVB_TUNE_LOST_LOCK,  /* it had one */
};

/* The RF path of the tuner is still being set up, its dish may be on the way.
 * A slave has the path of its master. Without the Neumo driver it tunes at
 * once and does not wait for the master, but it cannot receive anything yet */
static int
linuxdvb_frontend_path_waits ( linuxdvb_frontend_t *lfe )
{
  linuxdvb_satconf_t *ls = linuxdvb_frontend_rf_satconf(lfe);

  return lfe->lfe_in_setup ||
         (ls != NULL && ls->ls_mmi != NULL && ls->ls_mmi->mmi_input == (mpegts_input_t *)lfe &&
          ((linuxdvb_frontend_t *)(ls->ls_drive ?: ls->ls_frontend))->lfe_in_setup);
}

static int
linuxdvb_frontend_tune_state ( linuxdvb_frontend_t *lfe, mpegts_mux_t *mm )
{
  int grace;

  if (!lfe->lfe_ready || linuxdvb_frontend_path_waits(lfe) ||
      !dvb_mux_own_tune(mm) || lfe->lfe_blind_moved)
    return LINUXDVB_TUNE_OPEN;
  if (lfe->lfe_locked)
    return lfe->lfe_lost && mclk() - lfe->lfe_lost >= sec2mono(LINUXDVB_LOST_LOCK) ?
           LINUXDVB_TUNE_LOST_LOCK : LINUXDVB_TUNE_OPEN;
  /* (BBFrames flow as soon as the demodulator has its lock) */
  if (lfe->lfe_tune_start <= 0 || (lfe->lfe_bbframes && (lfe->lfe_status & FE_HAS_LOCK)))
    return LINUXDVB_TUNE_OPEN;
  grace = lfe->mi_get_grace((mpegts_input_t *)lfe, mm);
  grace = MAX(grace - LINUXDVB_TUNE_LATE, (grace + 1) / 2);
  return mclk() - lfe->lfe_tune_start >= sec2mono(grace) ? LINUXDVB_TUNE_NO_LOCK :
                                                           LINUXDVB_TUNE_OPEN;
}

/* (mi_tune_state) */
static int
linuxdvb_frontend_get_tune_state ( mpegts_input_t *mi, mpegts_mux_t *mm )
{
  linuxdvb_frontend_t *lfe = (linuxdvb_frontend_t *)mi;

  if (linuxdvb_frontend_path_waits(lfe))
    return MI_TUNE_WAITS;
  return linuxdvb_frontend_tune_state(lfe, mm) == LINUXDVB_TUNE_OPEN ? MI_TUNE_RUNS : MI_TUNE_DEAD;
}

static void
linuxdvb_frontend_stop_mux
  ( mpegts_input_t *mi, mpegts_mux_instance_t *mmi )
{
  char buf1[256];
  linuxdvb_frontend_t *lfe = (linuxdvb_frontend_t*)mi, *lfe2, *counted;
#if ENABLE_MPEGTS_DVB
  int state, path;
#endif

  if (lfe->lfe_master)
    assert(lfe->lfe_type == DVB_TYPE_S);

  mi->mi_display_name(mi, buf1, sizeof(buf1));
  tvhdebug(LS_LINUXDVB, "%s - stopping %s", buf1, mmi->mmi_mux->mm_nicename);

#if ENABLE_LINUXDVB_NEUMO
  /* The C/N at the end of the tune. If there was none at all in a tune that
   * took long enough, there is no carrier through this way, or one the
   * demodulator did not lock on. That does not apply if it did lock: then the
   * tuner just does not report the C/N in dB. Nor does it apply to a blind tune
   * at another frequency than that of the mux. */
  if (lfe->lfe_cn_n > 0) {
    linuxdvb_frontend_cn_tell(lfe, mmi->mmi_mux, 1);
  } else if (lfe->lfe_cn_next && lfe->lfe_cn_start && !lfe->lfe_locked && !lfe->lfe_blind_moved &&
             mclk() - lfe->lfe_cn_start >= sec2mono(LINUXDVB_CN_NOCARRIER)) {
    dvb_mux_cn_seen(mmi->mmi_mux, mmi->mmi_mux->mm_path_tune, 0,
                    lfe->lfe_cn_carrier ? DVB_MUX_CN_NOLOCK : DVB_MUX_CN_NOCARRIER, 0);
  }
  lfe->lfe_cn_next = 0;
#endif

  /* Stop thread */
  if (lfe->lfe_dvr_pipe.wr > 0) {
    tvh_write(lfe->lfe_dvr_pipe.wr, "", 1);
    tvhtrace(LS_LINUXDVB, "%s - waiting for dvr thread", buf1);
    pthread_join(lfe->lfe_dvr_thread, NULL);
    tvh_pipe_close(&lfe->lfe_dvr_pipe);
    tvhdebug(LS_LINUXDVB, "%s - stopped dvr thread", buf1);
  }

#if ENABLE_MPEGTS_DVB
  /* A tune that found no carrier failed with these parameters, for a viewer,
   * a recording or the EPG as for a scan (after a day of such tunes the NIT
   * may change them, dvb_mux_tuning_trusted()), and it failed through its
   * way: the other one is taken in the next minutes. If the reception was
   * lost in the course of the tune (rain, say), that is no fault of the
   * parameters, but the other way is taken then, too. */
  if (idnode_is_instance(&mmi->mmi_mux->mm_id, &dvb_mux_dvbs_class) &&
      (state = linuxdvb_frontend_tune_state(lfe, mmi->mmi_mux)) != LINUXDVB_TUNE_OPEN) {
    path = linuxdvb_frontend_get_path(mi, mmi->mmi_mux);
    if (state == LINUXDVB_TUNE_NO_LOCK)
      dvb_mux_tuning_failed((dvb_mux_t *)mmi->mmi_mux);
    if (path != MM_PATH_NONE) {
      mmi->mmi_mux->mm_path_nolock[path] = getmonoclock();
      if (state == LINUXDVB_TUNE_NO_LOCK)
        mmi->mmi_mux->mm_path_locked[path] = 0;
    }
  }
#endif
  /* (no tune of it runs: no way of one either) */
  mmi->mmi_mux->mm_path_tune = MM_PATH_NONE;
  lfe->lfe_tune_start = 0;

  /* Not locked */
  lfe->lfe_ready   = 0;
  lfe->lfe_locked  = 0;
  lfe->lfe_lost    = 0;
  lfe->lfe_status  = 0;
  lfe->lfe_status2 = 0;

  /* Ensure it won't happen immediately */
  mtimer_arm_rel(&lfe->lfe_monitor_timer, linuxdvb_frontend_monitor, lfe, sec2mono(2));

  if (lfe->lfe_satconf && lfe->lfe_refcount == 1)
    linuxdvb_satconf_post_stop_mux(lfe->lfe_satconf);

  /* the master tuner it counted itself on when it started - not the one of
   * its setting now: that may have been changed or cleared while the mux
   * ran, and the old master would keep the count for good (its own next
   * start joined an input nothing had set up) */
  counted = lfe->lfe_master_used[0]
          ? (linuxdvb_frontend_t *)idnode_find(lfe->lfe_master_used, &linuxdvb_frontend_class, NULL)
          : NULL;
  lfe->lfe_master_used[0] = '\0';
  if (counted) {
    lfe2 = counted;
    { /* master tuner shutdown procedure */
      assert(lfe2->lfe_refcount >= 0);
      if (--lfe2->lfe_refcount == 0) {
        lfe2->lfe_ready   = 0;
        lfe2->lfe_locked  = 0;
        lfe2->lfe_status  = 0;
        lfe2->lfe_status2 = 0;
        /* Ensure it won't happen immediately */
        mtimer_arm_rel(&lfe2->lfe_monitor_timer, linuxdvb_frontend_monitor, lfe2, sec2mono(2));
        if (lfe2->lfe_satconf)
          linuxdvb_satconf_post_stop_mux(lfe2->lfe_satconf);
        lfe2->lfe_in_setup = 0;
        lfe2->lfe_freq = 0;
      } else if (lfe2->lfe_satconf && lfe2->lfe_satconf->ls_drive == (mpegts_input_t *)lfe) {
        /* lfe set the input up and stops, others use it on: it drives it no
         * more (the setup checks and the fd go back to the master) */
        lfe2->lfe_satconf->ls_drive = NULL;
      }
    }
  }

  lfe->lfe_refcount--;
  lfe->lfe_in_setup = 0;
  lfe->lfe_freq = 0;
  mpegts_pid_done(&lfe->lfe_pids);

#if ENABLE_LINUXDVB_NEUMO
  linuxdvb_frontend_idle_close(lfe, counted);
#endif
}

static int
linuxdvb_frontend_warm_mux ( mpegts_input_t *mi, mpegts_mux_instance_t *mmi )
{
  linuxdvb_frontend_t *lfe = (linuxdvb_frontend_t*)mi, *lfe2 = NULL;
  mpegts_mux_instance_t *lmmi = NULL;
  int r;

  r = mpegts_input_warm_mux(mi, mmi);
  if (r)
    return r;

  /* Stop other active frontend (should be only one) */
  LIST_FOREACH(lfe2, &lfe->lfe_adapter->la_frontends, lfe_link) {
    if (lfe2 == lfe || !lfe_group(lfe, lfe2)) continue;
    tvh_mutex_lock(&lfe2->mi_output_lock);
    lmmi = LIST_FIRST(&lfe2->mi_mux_active);
    tvh_mutex_unlock(&lfe2->mi_output_lock);
    if (lmmi) {
      /* Stop */
      lmmi->mmi_mux->mm_stop(lmmi->mmi_mux, 1, SM_CODE_ABORTED);
    }
    /* (the demod goes to the RF input of lfe: a wait a stopped mux left on
     * the other one has its feed no more) */
    linuxdvb_frontend_wait_feed_lost(lfe2);
    linuxdvb_frontend_close_fd(lfe2, NULL);
    mtimer_disarm(&lfe2->lfe_monitor_timer);
  }
  return 0;
}

#if ENABLE_LINUXDVB_NEUMO
/*
 * Reserve the RF input of the tuner at the driver (FE_SET_RF_INPUT) in a
 * mode (master or slave, slave only), with Unicable or not (DiSEqC from a
 * slave too). A clean frontend first: DTV_CLEAR, and its events read away -
 * again while some came, three times at most. The driver's answer: enum
 * fe_ioctl_result, or -1 and errno
 */
int
linuxdvb_frontend_rf_input_set ( linuxdvb_frontend_t *lfe, int mode, int unicable )
{
  struct dtv_property prop = { .cmd = DTV_CLEAR };
  struct dtv_properties props = { .num = 1, .props = &prop };
  struct dvb_frontend_event ev;
  struct fe_rf_input_control ic;
  int drained, rounds = 0;

  do {
    linuxdvb_fe_set_property(lfe->lfe_fe_fd, lfe->lfe_neumo_detected, &props);
    drained = 0;
    while (ioctl(lfe->lfe_fe_fd, FE_GET_EVENT, &ev) >= 0)
      drained++;
  } while (drained > 0 && ++rounds < 3);

  memset(&ic, 0, sizeof(ic));
  ic.owner = 0xffffffff;                /* legacy owner */
  /* the config_id must be the same for all adapters sharing an RF input
   * (master and slaves): 1, as the driver's legacy path takes it */
  ic.config_id = 1;
  ic.rf_in = lfe->lfe_rf_input;
  ic.mode = mode;
  ic.unicable_mode = unicable;
  return ioctl(lfe->lfe_fe_fd, FE_SET_RF_INPUT, &ic);
}

/*
 * Reserve the RF input of lfe to set it up - voltage, tone, switch - which
 * only the driver's master of the input may (with Unicable a slave sends
 * too). The driver's answer; *again when the tuner did not get the input
 * that way, no other tuner uses it and the caller may try again (retry):
 *
 * tvh found the input free, yet the driver makes the tuner a slave - an
 * idle demod still holds the input: its device stayed open, or it was
 * closed a moment ago (the driver frees the input only when the frontend
 * thread of a closed device has gone to sleep, some 10 ms later). Or the
 * driver tells "busy" (RETRY) - the master of the input has not configured
 * it (DTV_SET_SEC_CONFIGURED goes with its tune): with no tuner using or
 * setting up the input that is an idle demod that never tuned, and holds
 * the input for good; also with Unicable. The idle devices are closed
 * (*closed: how many), and the tuner gives its own reservation back - it is
 * a slave's now, a second request with the same values only tells
 * "unchanged" and a slave's stays a slave's; the next try opens its device
 * anew. One rule for a tune and for a blindscan
 */
int
linuxdvb_frontend_rf_input_reserve
  ( linuxdvb_frontend_t *lfe, int unicable, int retry, int *again, int *closed )
{
  int r = linuxdvb_frontend_rf_input_set(lfe, FE_RESERVATION_MODE_MASTER_OR_SLAVE, unicable);
  int e = errno;

  *again = *closed = 0;
  if (r == FE_RESERVATION_MASTER || r == FE_RESERVATION_SLAVE)
    lfe->lfe_rf_slave = r == FE_RESERVATION_SLAVE;
  if ((((r == FE_RESERVATION_SLAVE || (r == FE_RESERVATION_UNCHANGED && lfe->lfe_rf_slave)) &&
        !unicable) || r == FE_RESERVATION_RETRY) &&
      retry && linuxdvb_frontend_rf_input_others(lfe) == 0) {
    *closed = linuxdvb_frontend_rf_input_release(lfe, 1);
    linuxdvb_frontend_rf_input_drop(lfe);
    *again = 1;
  }
  errno = e;
  return r;
}

/*
 * A tuner joining an RF input of a Neumo card that another tuner set up
 * sends no LNB or DiSEqC commands of its own, but it still has to listen
 * on that input - otherwise the demod stays on the driver's default input
 * (another cable): it reserves the input as a slave. 0 = ok, -1 = failed
 *
 * One try: the driver answers RETRY until the tuner setting up the input
 * has tuned (DTV_SET_SEC_CONFIGURED), which needs global_lock - waiting
 * here cannot help, is_enabled() keeps the slaves out until then.
 */
int
linuxdvb_frontend_rf_input_slave ( linuxdvb_frontend_t *lfe )
{
  char name[256];
  int r;

  if (!linuxdvb_frontend_rf_port(lfe))
    return 0;
  lfe->mi_display_name((mpegts_input_t*)lfe, name, sizeof(name));
  if (linuxdvb_frontend_open_fd(lfe, name))
    return -1;
  r = linuxdvb_frontend_rf_input_set(lfe, FE_RESERVATION_MODE_SLAVE, 0);
  switch (r) {
  case FE_RESERVATION_MASTER:
  case FE_RESERVATION_SLAVE:
    lfe->lfe_rf_slave = r == FE_RESERVATION_SLAVE;
    /* fall through */
  case FE_RESERVATION_UNCHANGED:
  case FE_RESERVATION_NOT_SUPPORTED:
    tvhtrace(LS_LINUXDVB, "%s - slave tuner on RF input %d (result=%d)",
             name, lfe->lfe_rf_input, r);
    return 0;
  case FE_RESERVATION_RETRY:
    tvherror(LS_LINUXDVB, "%s - RF input %d is not set up by a tuner yet, the slave "
             "tuner cannot join (its master tuner has to be on the same RF input)",
             name, lfe->lfe_rf_input);
    return -1;
  default:
    tvherror(LS_LINUXDVB, "%s - RF input %d for the slave tuner failed: result=%d",
             name, lfe->lfe_rf_input, r);
    return -1;
  }
}
#endif

static int
linuxdvb_frontend_start_mux
  ( mpegts_input_t *mi, mpegts_mux_instance_t *mmi, int weight )
{
  linuxdvb_frontend_t *lfe = (linuxdvb_frontend_t*)mi, *lfe2, *master = NULL;
  int res, f;

  /* an input stream tuned directly: the tuning of its transponder */
  dvb_mux_isi_follow(mmi->mmi_mux);

  /* the RF input is set up for another mux: what uses it makes room for a
   * heavier subscription */
  if (linuxdvb_frontend_rf_input_make_room(lfe, mmi, weight))
    return SM_CODE_NO_FREE_ADAPTER;

  /* (a master counted as being set up while its slave set the input up) */
  assert(lfe->lfe_in_setup == 0);

  /* the way this tune takes: the satconf tunes through its element */
  {
    int path = linuxdvb_path_intended(mi, mmi->mmi_mux, mmi->mmi_start_flags, weight);
    mmi->mmi_mux->mm_path_tune = path > MM_PATH_NONE ? path : MM_PATH_NONE;
  }

  lfe->lfe_refcount++;
  lfe->lfe_in_setup = 1;
  lfe->lfe_ioctls   = 0;

#if ENABLE_LINUXDVB_NEUMO
  /* the C/N of this start of the mux (DVB-S): its tunes - a search anew
   * tunes again - count together */
  memset(lfe->lfe_cn_part, 0, sizeof(lfe->lfe_cn_part));
  lfe->lfe_cn_now = 0;
  lfe->lfe_cn_n = 0;
  lfe->lfe_cn_from = 0;
  lfe->lfe_cn_carrier = 0;
  lfe->lfe_cn_start = 0;
  lfe->lfe_cn_next = idnode_is_instance(&mmi->mmi_mux->mm_id, &dvb_mux_dvbs_class)
                     ? mclk() + sec2mono(LINUXDVB_MODCOD_EVERY) : 0;
#endif
  lfe->lfe_lost = 0;
  /* the data of this start of the mux: windows from the lock on */
  memset(&lfe->lfe_q, 0, sizeof(lfe->lfe_q));
  lfe->lfe_blind_moved = idnode_is_instance(&mmi->mmi_mux->mm_id, &dvb_mux_dvbs_class) &&
                         dvb_mux_blind_moved((dvb_mux_t *)mmi->mmi_mux);

  if (lfe->lfe_master) {
    assert(lfe->lfe_type == DVB_TYPE_S);
    lfe2 = linuxdvb_frontend_master(lfe);
    res = SM_CODE_TUNING_FAILED;
    if (lfe2) {
      f = linuxdvb_satconf_lnb_freq(lfe2->lfe_satconf, mmi);
      if (f <= 0)
        goto end;
      master = lfe2;
      idnode_uuid_as_str(&lfe2->ti_id, lfe->lfe_master_used);
      if (lfe2->lfe_refcount++ == 0) {
#if ENABLE_LINUXDVB_NEUMO
        if (linuxdvb_frontend_rf_port(lfe)) {
          /* a free RF input of a Neumo card: this tuner sets it up with the
           * configuration of the master (the input's) and tunes */
          lfe2->lfe_satconf->ls_drive = (mpegts_input_t *)lfe;
          res = linuxdvb_satconf_start_mux(lfe2->lfe_satconf, mmi, 0);
          goto end;
        }
#endif
        lfe2->lfe_in_setup = 1;
        lfe2->lfe_ioctls   = 0;
        res = linuxdvb_satconf_start_mux(lfe2->lfe_satconf, mmi, 0);
        if (res)
          goto end;
      }
#if ENABLE_LINUXDVB_NEUMO
      if (linuxdvb_frontend_rf_input_slave(lfe)) {
        res = SM_CODE_TUNING_FAILED;
        goto end;
      }
#endif
      res = linuxdvb_frontend_tune1((linuxdvb_frontend_t*)mi, mmi, f);
    }
    goto end;
  }

  if (lfe->lfe_satconf) {
    if (lfe->lfe_refcount <= 1)
      lfe->lfe_satconf->ls_drive = NULL;
    res = linuxdvb_satconf_start_mux(lfe->lfe_satconf, mmi, lfe->lfe_refcount > 1);
  }
  else
    res = linuxdvb_frontend_tune1((linuxdvb_frontend_t*)mi, mmi, -1);

end:
  if (res) {
    linuxdvb_path_tune_failed(mmi, mmi->mmi_mux->mm_path_tune);
    mmi->mmi_mux->mm_path_tune = MM_PATH_NONE;
    lfe->lfe_in_setup = 0;
    lfe->lfe_refcount--;
    /* a slave counted itself on its master (the input) */
    lfe->lfe_master_used[0] = '\0';
    if (master && --master->lfe_refcount <= 0) {
      master->lfe_refcount = 0;
      master->lfe_in_setup = 0;
      if (master->lfe_satconf)
        linuxdvb_satconf_post_stop_mux(master->lfe_satconf);
    }
#if ENABLE_LINUXDVB_NEUMO
    /* the failed tuner may have reserved the input: free it again when no
     * tuner uses it (or every following tuner only becomes its slave) */
    if (lfe->lfe_refcount <= 0 && (master ? master->lfe_refcount : lfe->lfe_refcount) <= 0)
      linuxdvb_frontend_rf_input_release(lfe, 0);
#endif
  }
  return res;
}

static void
linuxdvb_frontend_update_pids
  ( mpegts_input_t *mi, mpegts_mux_t *mm )
{
  linuxdvb_frontend_t *lfe = (linuxdvb_frontend_t*)mi;
  mpegts_pid_t *mp;
  mpegts_pid_sub_t *mps;

  tvh_mutex_lock(&lfe->lfe_dvr_lock);
  mpegts_pid_done(&lfe->lfe_pids);
  RB_FOREACH(mp, &mm->mm_pids, mp_link) {
    if (mp->mp_pid == MPEGTS_FULLMUX_PID)
      lfe->lfe_pids.all = 1;
    else if (mp->mp_pid < MPEGTS_FULLMUX_PID) {
      RB_FOREACH(mps, &mp->mp_subs, mps_link)
        mpegts_pid_add(&lfe->lfe_pids, mp->mp_pid, mps->mps_weight);
    }
  }
  /* the statistics of a blindscan tune count all PIDs */
  if (mm->mm_pidstats)
    lfe->lfe_pids.all = 1;
  tvh_mutex_unlock(&lfe->lfe_dvr_lock);

  if (lfe->lfe_dvr_pipe.wr > 0)
    tvh_write(lfe->lfe_dvr_pipe.wr, "c", 1);
}

/* a running mux instance of tuner lfe other than mmi, NULL: none */
static mpegts_mux_instance_t *
linuxdvb_frontend_active_other
  ( linuxdvb_frontend_t *lfe, mpegts_mux_instance_t *mmi )
{
  mpegts_mux_instance_t *mmi2;

  LIST_FOREACH(mmi2, &lfe->mi_mux_active, mmi_active_link)
    if (mmi2 != mmi)
      return mmi2;
  return NULL;
}

/*
 * A running mux instance of a tuner on the LNB of satconf ls (its tuner or
 * one of the slaves of it) other than mmi, NULL: none
 */
static mpegts_mux_instance_t *
linuxdvb_frontend_lnb_active
  ( linuxdvb_satconf_t *ls, mpegts_mux_instance_t *mmi )
{
  tvh_hardware_t *th;
  linuxdvb_adapter_t *la;
  linuxdvb_frontend_t *lfe = (linuxdvb_frontend_t *)ls->ls_frontend;
  linuxdvb_frontend_t *lfe2;
  mpegts_mux_instance_t *mmi2;

  LINUXDVB_FOREACH_FRONTEND(th, la, lfe2) {
    if (!linuxdvb_frontend_on_rf_input(lfe, lfe2))
      continue;
    mmi2 = linuxdvb_frontend_active_other(lfe2, mmi);
    if (mmi2)
      return mmi2;
  }
  return NULL;
}

/*
 * A mux instance of a tuner goes with its mux. A satconf may still hold it
 * as the setting of its LNB: ls_mmi stays when a tuner stops while another
 * one (the master or a slave) still uses the LNB, and the next tuner that
 * wants the LNB compares its mux with it (linuxdvb_satconf_match_mux). The
 * satconf takes the instance of a tuner still running on the LNB instead,
 * without one it is reset like after the last stop.
 */
static void
linuxdvb_frontend_mux_instance_delete ( tvh_input_instance_t *tii )
{
  mpegts_mux_instance_t *mmi = (mpegts_mux_instance_t *)tii;
  tvh_hardware_t *th;
  linuxdvb_adapter_t *la;
  linuxdvb_frontend_t *lfe;
  linuxdvb_satconf_t *ls;

  LINUXDVB_FOREACH_FRONTEND(th, la, lfe) {
    ls = lfe->lfe_satconf;
    if (ls == NULL || ls->ls_mmi != mmi) continue;
    ls->ls_mmi = linuxdvb_frontend_lnb_active(ls, mmi);
    if (ls->ls_mmi == NULL)
      linuxdvb_satconf_post_stop_mux(ls);
    else if (ls->ls_active_diseqc)
      /* a DiSEqC wait (rotor, polarizer) for the mux is pending: its end
       * sets the LNB up for the tuner sharing it, but must not tune the
       * satconf's own tuner to that tuner's mux */
      ls->ls_diseqc_orphan = 1;
  }
  mpegts_mux_instance_delete(tii);
}

static void
linuxdvb_frontend_create_mux_instance
  ( mpegts_input_t *mi, mpegts_mux_t *mm )
{
  tvh_hardware_t *th;
  linuxdvb_adapter_t *la;
  linuxdvb_frontend_t *lfe = (linuxdvb_frontend_t *)mi, *lfe2;
  mpegts_mux_instance_t *mmi;

  mpegts_input_create_mux_instance(mi, mm);
  /* create the instances for the slaves */
  LINUXDVB_FOREACH_FRONTEND(th, la, lfe2)
    if (linuxdvb_frontend_slave_of(lfe2, lfe))
      mpegts_input_create_mux_instance((mpegts_input_t *)lfe2, mm);
  /* the instances of the tuners leave no satconf behind */
  LIST_FOREACH(mmi, &mm->mm_instances, mmi_mux_link)
    if (mmi->tii_delete == mpegts_mux_instance_delete &&
        idnode_is_instance(&mmi->mmi_input->ti_id, &linuxdvb_frontend_class))
      mmi->tii_delete = linuxdvb_frontend_mux_instance_delete;
}

static idnode_set_t *
linuxdvb_frontend_network_list ( mpegts_input_t *mi )
{
  linuxdvb_frontend_t *lfe = (linuxdvb_frontend_t*)mi;

  tvhtrace(LS_LINUXDVB, "%s: network list for %s",
           mi->mi_name ?: "", dvb_type2str(lfe->lfe_type));

  return dvb_network_list_by_fe_type(lfe->lfe_type);
}

/* **************************************************************************
 * Data processing
 * *************************************************************************/

static inline int
ioctl_check( linuxdvb_frontend_t *lfe, int bit )
{
  return !(lfe->lfe_ioctls & (1 << bit));
}

static inline void
ioctl_bad( linuxdvb_frontend_t *lfe, int bit )
{
  lfe->lfe_ioctls |= 1 << bit;
}

#if ENABLE_LINUXDVB_NEUMO
#define LINUXDVB_PLS_CANDIDATES 64

/*
 * The PLS codes the DVB-S networks know - as gold codes, the most used first,
 * the default (gold 0) first of all where the mux has another one -, but that
 * of the mux: for the driver to try when its search finds a carrier and no
 * FEC lock, which a code that is missing in the mux, or wrong, gives (the
 * PL header is not scrambled, the frames are). In the form of the driver:
 * mode << 26 | code << 8 | the time a code is tried (0: its 100 ms). The
 * number of them.
 */
static int
linuxdvb_frontend_pls_candidates ( const dvb_mux_t *lm, uint32_t *out, int max )
{
  struct { int mode; uint32_t code; uint32_t gold; int n; } c[2 * LINUXDVB_PLS_CANDIDATES];
  const uint32_t own = dvb_sat_pls(&lm->lm_tuning);
  mpegts_network_t *mn;
  mpegts_mux_t *mm;
  const dvb_mux_t *m;
  dvb_mux_conf_t dmc;
  int nc = 0, i, j, k = 0, best;

  LIST_FOREACH(mn, &mpegts_network_all, mn_global_link) {
    if (!idnode_is_instance(&mn->mn_id, &dvb_network_dvbs_class))
      continue;
    LIST_FOREACH(mm, &mn->mn_muxes, mm_network_link) {
      if (mpegts_mux_is_submux(mm) || !idnode_is_instance(&mm->mm_id, &dvb_mux_dvbs_class))
        continue;
      m = (const dvb_mux_t *)mm;
      for (i = 0; i < nc; i++)
        if (c[i].mode == m->lm_tuning.dmc_fe_pls_mode && c[i].code == m->lm_tuning.dmc_fe_pls_code)
          break;
      if (i < nc) {
        c[i].n++;
      } else if (nc < ARRAY_SIZE(c)) {
        c[nc].mode = m->lm_tuning.dmc_fe_pls_mode;
        c[nc].code = m->lm_tuning.dmc_fe_pls_code;
        c[nc++].n = 1;
      }
    }
  }
  /* (one gold code may be written as a root code too: counted as one) */
  for (i = 0; i < nc; i++) {
    dmc = lm->lm_tuning;
    dmc.dmc_fe_pls_mode = c[i].mode;
    dmc.dmc_fe_pls_code = c[i].code;
    c[i].gold = dvb_sat_pls(&dmc);
    for (j = 0; j < i; j++)
      if (c[j].n && c[j].gold == c[i].gold) {
        c[j].n += c[i].n;
        c[i].n = 0;
        break;
      }
  }
  if (own != 0 && k < max)
    out[k++] = (DVB_PLS_GOLD << 26) | (0 << 8);
  while (k < max) {
    for (i = 0, best = -1; i < nc; i++)
      if (c[i].n && c[i].gold != own && c[i].gold != 0 && (best < 0 || c[i].n > c[best].n))
        best = i;
    if (best < 0)
      break;
    out[k++] = (DVB_PLS_GOLD << 26) | ((c[best].gold & 0x3ffff) << 8);
    c[best].n = 0;
  }
  return k;
}

/*
 * The PLS the carrier locked with, after a tune that gave the driver codes to
 * try: one other than that of the mux was found - the mux takes it. Only a
 * code of the list or the default (gold 0): a driver may tell what it never
 * tried (Neumo before 7e5abca told the default as gold 1).
 */
static void
linuxdvb_frontend_pls_found ( linuxdvb_frontend_t *lfe, dvb_mux_t *lm )
{
  struct dtv_property props[3] = {
    { .cmd = DTV_DELIVERY_SYSTEM }, { .cmd = DTV_PLS_MODE }, { .cmd = DTV_PLS_CODE } };
  struct dtv_properties cmdseq = { .num = 3, .props = props };
  dvb_mux_conf_t dmc = lm->lm_tuning;
  uint32_t was, now;
  int i, n = lfe->lfe_pls_list;

  lfe->lfe_pls_list = 0;
  if (linuxdvb_fe_get_property(lfe->lfe_fe_fd, lfe->lfe_neumo_detected, &cmdseq) ||
      props[0].u.data != SYS_DVBS2 || props[1].u.data > DVB_PLS_COMBO)
    return;
  dmc.dmc_fe_pls_mode = props[1].u.data;
  dmc.dmc_fe_pls_code = props[2].u.data & 0x3ffff;
  was = dvb_sat_pls(&lm->lm_tuning);
  now = dvb_sat_pls(&dmc);
  if (now == was)
    return;
  for (i = 0; now != 0 && i < n && lfe->lfe_pls_gold[i] != now; i++);
  if (now != 0 && i == n) {
    tvhwarn(LS_LINUXDVB, "%s - the driver tells the PLS gold code %u, which it was not given to try:"
            " the mux keeps %u", lm->mm_nicename, now, was);
    return;
  }
  tvhinfo(LS_LINUXDVB, "%s - the carrier locked with the PLS gold code %u, not %u: the mux takes it",
          lm->mm_nicename, now, was);
  lm->lm_tuning.dmc_fe_pls_mode = DVB_PLS_GOLD;
  lm->lm_tuning.dmc_fe_pls_code = now;
  idnode_changed(&lm->mm_id);
}

/*
 * The MATYPE of the stream the tuner locked (DVB-S2): read a few times
 * after the lock, until the driver knows it. DVB-S has none (the driver may
 * tell 0 for it).
 */
static void
linuxdvb_frontend_matype ( linuxdvb_frontend_t *lfe, mpegts_mux_t *mm )
{
  struct dtv_property props[2];
  struct dtv_properties cmdseq = { .num = 2, .props = props };
  dvb_mux_t *lm = (dvb_mux_t *)mm;
  int matype;

  if (mm == NULL || !idnode_is_instance(&mm->mm_id, &dvb_mux_dvbs_class)) {
    lfe->lfe_matype_tries = 0;
    return;
  }
  lfe->lfe_matype_tries--;
  memset(props, 0, sizeof(props));
  props[0].cmd = DTV_MATYPE;
  props[1].cmd = DTV_DELIVERY_SYSTEM;
  if (linuxdvb_fe_get_property(lfe->lfe_fe_fd, lfe->lfe_neumo_detected, &cmdseq))
    return;
  if (props[1].u.data != SYS_DVBS2) {
    lfe->lfe_matype_tries = 0;
    return;
  }
  matype = (int)props[0].u.data;
  if (matype < 0 || matype > 0xff)
    return;
  lfe->lfe_matype_tries = 0;
  lm->lm_matype = matype;
  tvhdebug(LS_LINUXDVB, "%s - MATYPE 0x%02X", mm->mm_nicename, matype);
#if ENABLE_DECAP
  /* (a scan of a stream that is no TS need not wait for tables) */
  mpegts_probe_matype(mm);
#endif
}
#endif

#if ENABLE_LINUXDVB_NEUMO
/*
 * The MODCODs of the carrier (Neumo driver, DVB-S/S2), to the transponder
 * (dvb_mux_modcods_seen): of an ACM/VCM or multistream carrier the list the
 * driver counts since the tune from the PL headers - frames it cannot
 * decode too - (DTV_MODCOD_LIST: driver numbers, shares per mille); of one
 * with constant coding - DVB-S, or DVB-S2 with CCM in its MATYPE - whose
 * list stays empty, the MODCOD it locked to (DTV_MAIN_MODCOD), else that of
 * its tuning. An empty list of another is no answer yet. Asked only while
 * the tuner receives: during a search the driver answers when it has ended
 */
static void
linuxdvb_frontend_modcods ( linuxdvb_frontend_t *lfe, mpegts_mux_t *mm )
{
  struct dtv_modcod_entry entries[128];
  struct dtv_property props[4];
  struct dtv_properties cmdseq = { .num = 4, .props = props };
  dvb_mux_t *lm = (dvb_mux_t *)mm;
  uint8_t codes[128];
  uint16_t fracs[128];
  int i, n = 0, code, sum = 0;

  if (mm == NULL || !idnode_is_instance(&mm->mm_id, &dvb_mux_dvbs_class))
    return;
  memset(props, 0, sizeof(props));
  props[0].cmd = DTV_DELIVERY_SYSTEM;
  props[1].cmd = DTV_MAIN_MODCOD;
  props[2].cmd = DTV_MODCOD_LIST;
  props[2].u.modcod_list.entries = entries;
  props[2].u.modcod_list.num_entries = ARRAY_SIZE(entries);
  props[3].cmd = DTV_MATYPE;
  if (linuxdvb_fe_get_property(lfe->lfe_fe_fd, lfe->lfe_neumo_detected, &cmdseq))
    return;
  if (props[0].u.data != SYS_DVBS && props[0].u.data != SYS_DVBS2)
    return;
  for (i = 0; i < (int)props[2].u.modcod_list.num_entries && i < (int)ARRAY_SIZE(entries); i++) {
    codes[n] = entries[i].modcod;
    fracs[n] = entries[i].frac;
    sum += fracs[n++];
  }
  /* (the driver's shares - dummy frames, code 0, among them - can add up
   * to more than the whole: 15.12. 1024 per mille for one code; taken as
   * shares of their sum) */
  if (sum > 1005) {
    tvhdebug(LS_LINUXDVB, "%s - the driver's MODCOD shares add up to %d per mille",
             mm->mm_nicename, sum);
    for (i = 0; i < n; i++)
      fracs[i] = fracs[i] * 1000 / sum;
  }
  if (n > 0) {
    dvb_mux_modcods_seen(mm, codes, fracs, n, 1);
    return;
  }
  /* (constant coding: DVB-S, or MATYPE-1 bit 4 CCM) */
  if (props[0].u.data == SYS_DVBS2 &&
      ((int)props[3].u.data < 0 || props[3].u.data > 0xff || !(props[3].u.data & 0x10)))
    return;
  {
    code = props[1].u.data;
    if (code <= 0 || code > 0xff || dvb_modcod_find(code) == NULL)
      code = dvb_modcod_of_tuning(lm->lm_tuning.dmc_fe_delsys, lm->lm_tuning.dmc_fe_modulation,
                                  lm->lm_tuning.u.dmc_fe_qpsk.fec_inner);
    if (code < 0)
      return;
    codes[n] = code;
    fracs[n++] = 1000;
  }
  dvb_mux_modcods_seen(mm, codes, fracs, n, 0);
}

/*
 * Reports the C/N of the tune through its way (mm_path_tune: the fixed dish or
 * the rotor) to the transponder (dvb_mux_cn_seen). This is the mean of what the
 * demodulator has estimated in the last seconds (lfe_cn_part), beginning a
 * moment after it has found the carrier. The time without a lock of the FEC is
 * included, as it shows that the way is too weak for the MODCOD. The state of
 * the FEC at the end is reported as well.
 *
 * Nothing is reported for another carrier than that of the mux.
 */
static void
linuxdvb_frontend_cn_tell ( linuxdvb_frontend_t *lfe, mpegts_mux_t *mm, int last )
{
  const char *way, *fec_text;
  int64_t sum = 0;
  int i, part, n = 0, fec = 0;
  double cn;

  if (mm == NULL)
    return;
  /* (a blind tune at another frequency than the mux had, without a lock
   * there, does not measure the C/N of the mux) */
  if (lfe->lfe_blind_moved && !lfe->lfe_locked)
    return;
  /* (from the newest part back to the oldest one) */
  for (i = 0; i < LINUXDVB_CN_PARTS; i++) {
    part = (lfe->lfe_cn_now + LINUXDVB_CN_PARTS - i) % LINUXDVB_CN_PARTS;
    if (lfe->lfe_cn_part[part].n == 0)
      continue;
    if (n == 0)
      fec = lfe->lfe_cn_part[part].fec;
    sum += lfe->lfe_cn_part[part].sum;
    n   += lfe->lfe_cn_part[part].n;
  }
  if (n == 0)
    return;
  way = mm->mm_path_tune == MM_PATH_ROTOR ? "rotor" : "fixed dish";
  fec_text = fec ? "" : ", no FEC lock";
  cn = sum / n / 1000.0;

  /* (logged at the end of the tune, not each time a running one tells) */
  if (last)
    tvhdebug(LS_LINUXDVB, "%s - C/N through the %s: %.2f dB, %d samples%s",
             mm->mm_nicename, way, cn, n, fec_text);
  else
    tvhtrace(LS_LINUXDVB, "%s - C/N through the %s: %.2f dB, %d samples%s",
             mm->mm_nicename, way, cn, n, fec_text);
  dvb_mux_cn_seen(mm, mm->mm_path_tune, (int)(sum / n / 10),
                  fec ? DVB_MUX_CN_FEC : DVB_MUX_CN_NOFEC, n);
}

static void
linuxdvb_frontend_cn_sample
  ( linuxdvb_frontend_t *lfe, mpegts_mux_t *mm, fe_status_t fe_status, int snr, int scale, int other )
{
  if (lfe->lfe_cn_next == 0 || mm == NULL || mm->mm_path_tune <= MM_PATH_NONE)
    return;
  /* A part is full. The mean is reported, and the next part replaces the oldest
   * one. This also happens while there is no carrier, because the old samples
   * would stay otherwise */
  if (mclk() >= lfe->lfe_cn_next) {
    linuxdvb_frontend_cn_tell(lfe, mm, 0);
    lfe->lfe_cn_next = mclk() + sec2mono(LINUXDVB_MODCOD_EVERY);
    lfe->lfe_cn_now = (lfe->lfe_cn_now + 1) % LINUXDVB_CN_PARTS;
    memset(&lfe->lfe_cn_part[lfe->lfe_cn_now], 0, sizeof(lfe->lfe_cn_part[0]));
  }
  if (other || !(fe_status & FE_HAS_CARRIER)) {
    lfe->lfe_cn_from = 0;
    return;
  }
  lfe->lfe_cn_carrier = 1;
  if (scale != SIGNAL_STATUS_SCALE_DECIBEL) {
    lfe->lfe_cn_from = 0;
    return;
  }
  /* (no estimate of the driver: no definite lock of the demodulator - its
   * placeholder through the multiplier of the setting, as snr came) */
  if (snr <= sig_multiply(LINUXDVB_CN_NONE, lfe->lfe_snr_multiplier))
    return;
  if (lfe->lfe_cn_from == 0)
    lfe->lfe_cn_from = mclk() + sec2mono(LINUXDVB_CN_SETTLE);
  if (mclk() < lfe->lfe_cn_from)
    return;
  lfe->lfe_cn_part[lfe->lfe_cn_now].sum += snr;
  lfe->lfe_cn_part[lfe->lfe_cn_now].n++;
  if (fe_status & FE_HAS_LOCK)
    lfe->lfe_cn_part[lfe->lfe_cn_now].fec = 1;
  lfe->lfe_cn_n++;
}

/*
 * Linux DVB to TVH conversion helpers for blindscan: the tables of the
 * tune (below, with linuxdvb2tvh_delsys())
 */
static dvb_fe_modulation_t linuxdvb2tvh_modulation ( int mod );
static dvb_fe_code_rate_t linuxdvb2tvh_fec ( int fec );

/*
 * Update mux parameters from blindscan results after lock: the delivery
 * system, the modulation, the FEC, and the symbol rate when it is more
 * than 100 kBd off. Not the frequency (linuxdvb_frontend_blindscan_update_freq).
 * Not pilot and rolloff: a tune does not need them (the demodulator finds
 * them), and they would change the mux at every scan. Nor the PLS: tvh asks
 * for no PLS search, the driver only gives back what it was sent - one
 * turned Gold 0 into Gold 1 there, which then was saved and confirmed, and
 * the mux never locked again
 */
static int
linuxdvb_frontend_blindscan_update_mux(linuxdvb_frontend_t *lfe, dvb_mux_t *lm)
{
  struct dtv_property props[4];
  struct dtv_properties dtv_prop;
  dvb_mux_conf_t *dmc = &lm->lm_tuning;
  int updated = 0;
  char buf[256];

  if (!lfe->lfe_neumo_supported)
    return 0;

  /* Only for DVB-S/S2 */
  if (lfe->lfe_type != DVB_TYPE_S)
    return 0;

  lfe->mi_display_name((mpegts_input_t*)lfe, buf, sizeof(buf));

  memset(props, 0, sizeof(props));
  props[0].cmd = DTV_DELIVERY_SYSTEM;
  props[1].cmd = DTV_MODULATION;
  props[2].cmd = DTV_INNER_FEC;
  props[3].cmd = DTV_SYMBOL_RATE;
  dtv_prop.num = 4;
  dtv_prop.props = props;

  if (linuxdvb_fe_get_property(lfe->lfe_fe_fd, lfe->lfe_neumo_detected, &dtv_prop)) {
    tvhwarn(LS_LINUXDVB, "%s - blindscan FE_GET_PROPERTY failed: %s",
            buf, strerror(errno));
    return 0;
  }

  /* Delivery System - use existing linuxdvb2tvh_delsys */
  dvb_fe_delivery_system_t delsys = linuxdvb2tvh_delsys(props[0].u.data);
  if (delsys != DVB_SYS_NONE && delsys != dmc->dmc_fe_delsys) {
    tvhdebug(LS_LINUXDVB, "%s - blindscan update delsys: %d -> %d",
             buf, dmc->dmc_fe_delsys, delsys);
    dmc->dmc_fe_delsys = delsys;
    updated = 1;
  }

  /* Modulation */
  dvb_fe_modulation_t mod = linuxdvb2tvh_modulation(props[1].u.data);
  if (!dvb_modulation_is_none_or_auto(mod) && mod != dmc->dmc_fe_modulation) {
    tvhdebug(LS_LINUXDVB, "%s - blindscan update modulation: %d -> %d",
             buf, dmc->dmc_fe_modulation, mod);
    dmc->dmc_fe_modulation = mod;
    updated = 1;
  }

  /* FEC */
  dvb_fe_code_rate_t fec = linuxdvb2tvh_fec(props[2].u.data);
  if (fec != DVB_FEC_NONE && fec != DVB_FEC_AUTO && fec != dmc->u.dmc_fe_qpsk.fec_inner) {
    tvhdebug(LS_LINUXDVB, "%s - blindscan update fec: %d -> %d",
             buf, dmc->u.dmc_fe_qpsk.fec_inner, fec);
    dmc->u.dmc_fe_qpsk.fec_inner = fec;
    updated = 1;
  }

  /* Symbol rate - only update if difference > 100kHz, otherwise keep tuned value */
  uint32_t sr = props[3].u.data;
  int32_t sr_diff = (int32_t)sr - (int32_t)dmc->u.dmc_fe_qpsk.symbol_rate;
  if (sr > 0 && (sr_diff > 100000 || sr_diff < -100000)) {
    tvhdebug(LS_LINUXDVB, "%s - blindscan update symbol_rate: %u -> %u",
             buf, dmc->u.dmc_fe_qpsk.symbol_rate, sr);
    dmc->u.dmc_fe_qpsk.symbol_rate = sr;
    updated = 1;
  }

  if (updated) {
    tvhinfo(LS_LINUXDVB, "%s - mux parameters updated from blindscan", buf);
    idnode_changed(&lm->mm_id);
  }
  return 1;
}

/*
 * A tune asked for from a blindscan: the frequency where the demodulator
 * found the carrier (it searched around the one tuned), in the direction
 * of the LNB's conversion
 */
static void
linuxdvb_frontend_blindscan_update_freq(linuxdvb_frontend_t *lfe, dvb_mux_t *lm)
{
  struct dtv_property prop = { .cmd = DTV_FREQUENCY };
  struct dtv_properties props = { .num = 1, .props = &prop };
  linuxdvb_frontend_t *conf = lfe;
  int64_t delta, f;
  int dir;
  char buf[256];

  /* a slave tuner tunes with the satconf of its master */
  if (lfe->lfe_master)
    conf = linuxdvb_frontend_master(lfe);
  if (lfe->lfe_freq <= 0 || conf == NULL || conf->lfe_satconf == NULL ||
      linuxdvb_fe_get_property(lfe->lfe_fe_fd, lfe->lfe_neumo_detected, &props) || prop.u.data == 0)
    return;
  dir = linuxdvb_satconf_blindscan_dir(conf->lfe_satconf, (mpegts_mux_t *)lm);
  delta = (int64_t)prop.u.data - lfe->lfe_freq;
  if (dir == 0 || delta == 0 || delta > 20000 || delta < -20000)
    return;
  /* delta from the frequency the demodulator's is the one of (Unicable II:
   * not the mux's) */
  f = (int64_t)linuxdvb_satconf_blindscan_ref(conf->lfe_satconf, (mpegts_mux_t *)lm) +
      dir * delta;
  lfe->mi_display_name((mpegts_input_t*)lfe, buf, sizeof(buf));
  tvhinfo(LS_LINUXDVB, "%s - blindscan: carrier at %"PRId64" kHz (tuned %u)",
          buf, f, lm->lm_tuning.dmc_fe_freq);
  lm->lm_tuning.dmc_fe_freq = (uint32_t)f;
  idnode_changed(&lm->mm_id);
}
#endif /* ENABLE_LINUXDVB_NEUMO */

#if ENABLE_LINUXDVB_NEUMO
/*
 * A blind search of a narrow carrier can lock another carrier next to it, a
 * wider one mostly (16E 12687.1H, 406 kBd: a 7425 kBd carrier 0.3 MHz away).
 * Its symbol rate tells: the one found if it is not about that of the mux
 * (+-25%), else 0.
 * A blind tune of a wider carrier (blind scan "Scanning"/"Always") searches
 * the 10 MHz of the driver: without its carrier it can lock a neighbour. As
 * blind tuning is there for an outdated symbol rate too, that one counts as
 * another carrier only when it is also off the frequency of the mux, so that
 * the two do not overlap (a neighbour of about the same symbol rate is not
 * told apart). A frequency read outside the search range is not judged.
 */
static uint32_t
linuxdvb_frontend_other_carrier ( linuxdvb_frontend_t *lfe, mpegts_mux_t *mm, uint32_t *ifreq )
{
  struct dtv_property prop[2] = { { .cmd = DTV_SYMBOL_RATE }, { .cmd = DTV_FREQUENCY } };
  struct dtv_properties props = { .num = 2, .props = prop };
  uint32_t want, got, df;

  /* a blindscan tune takes what it finds within its range */
  if (!lfe->lfe_blind || dvb_mux_blind_tune((dvb_mux_t *)mm))
    return 0;
  want = ((dvb_mux_t *)mm)->lm_tuning.u.dmc_fe_qpsk.symbol_rate;
  if (want == 0 || linuxdvb_fe_get_property(lfe->lfe_fe_fd, lfe->lfe_neumo_detected, &props))
    return 0;
  got = prop[0].u.data;
  if (got == 0 || (got >= want - want / 4 && got <= want + want / 4))
    return 0;
  if (lfe->lfe_blind_narrow)
    return got;
  /* frequencies in kHz (as tuned: lfe_freq), symbol rates in symbols/s */
  df = deltaU32(prop[1].u.data, (uint32_t)lfe->lfe_freq);
  if (prop[1].u.data == 0 || lfe->lfe_freq <= 0 || df > 20000 ||
      2 * (uint64_t)df < ((uint64_t)want + got) / 1000)
    return 0;
  if (ifreq)
    *ifreq = prop[1].u.data;
  return got;
}

/*
 * The other carrier a search locked (linuxdvb_frontend_other_carrier): its
 * frequency on the satellite, from the one the demodulator tells in the
 * direction of the LNB's conversion; 0: not known. Where no mux of the
 * network is on that carrier (of any state: an ignored one stays so), it is
 * made and scanned - a transponder that moved or a carrier not known yet
 * (30W 11685.914V, 4968 kBd: a 1767 kBd carrier 4.2 MHz above it). Also
 * in a network that takes no muxes from its NIT: it was locked, as a
 * blindscan finds one.
 */
static int64_t
linuxdvb_frontend_other_add ( linuxdvb_frontend_t *lfe, mpegts_mux_t *mm, uint32_t ifreq, uint32_t sr )
{
  linuxdvb_frontend_t *conf = lfe->lfe_master ? linuxdvb_frontend_master(lfe) : lfe;
  dvb_mux_t *lm = (dvb_mux_t *)mm, *known;
  mpegts_network_t *mn = mm->mm_network;
  struct dtv_property prop = { .cmd = DTV_DELIVERY_SYSTEM };
  struct dtv_properties props = { .num = 1, .props = &prop };
  dvb_mux_conf_t dmc;
  mpegts_mux_t *nm;
  htsmsg_t *c;
  int64_t f;
  int dir;

  if (ifreq == 0 || lfe->lfe_freq <= 0 || conf == NULL || conf->lfe_satconf == NULL ||
      !idnode_is_instance(&mn->mn_id, &dvb_network_dvbs_class))
    return 0;
  dir = linuxdvb_satconf_blindscan_dir(conf->lfe_satconf, mm);
  if (dir == 0)
    return 0;
  f = (int64_t)linuxdvb_satconf_blindscan_ref(conf->lfe_satconf, mm) +
      dir * ((int64_t)ifreq - lfe->lfe_freq);
  if (f <= 0 || f > UINT32_MAX)
    return 0;
  dmc = lm->lm_tuning;
  dmc.dmc_fe_freq = (uint32_t)f;
  dmc.u.dmc_fe_qpsk.symbol_rate = sr;
  /* (whether the network discovers muxes from its NIT or not: this one was
   * locked, as a blindscan finds one) */
  if ((known = dvb_network_carrier_at((dvb_network_t *)mn, &dmc)) != NULL)
    return f;
  c = htsmsg_create_map();
  htsmsg_add_str(c, "delsys",
                 !linuxdvb_fe_get_property(lfe->lfe_fe_fd, lfe->lfe_neumo_detected, &props) &&
                 prop.u.data == SYS_DVBS ? "DVB-S" : "DVB-S2");
  htsmsg_add_u32(c, "frequency", (uint32_t)f);
  htsmsg_add_u32(c, "symbolrate", sr);
  htsmsg_add_str(c, "polarisation", dvb_pol2str(lm->lm_tuning.u.dmc_fe_qpsk.polarisation));
  htsmsg_add_str(c, "modulation", "AUTO");
  htsmsg_add_str(c, "fec", "AUTO");
  nm = mn->mn_mux_create2(mn, c);
  htsmsg_destroy(c);
  if (nm == NULL)
    return f;
  tvhinfo(LS_LINUXDVB, "%s - new mux %s: a carrier of %u Bd found beside it (not of %u Bd)",
          mm->mm_nicename, nm->mm_nicename, sr, lm->lm_tuning.u.dmc_fe_qpsk.symbol_rate);
  if (nm->mm_enabled == MM_ENABLE)
    mpegts_network_scan_queue_add(nm, mm->mm_scan_weight ?: SUBSCRIPTION_PRIO_SCAN_INIT,
                                  mm->mm_scan_flags ?: SUBSCRIPTION_INITSCAN, 0);
  return f;
}

/*
 * The search range of a blind tune of a narrow carrier (the full width, the
 * driver searches half of it either side): two symbol rates either side, at
 * least 2 MHz, as the frequency of a mux can be 1 MHz off (19.2E 11693V),
 * not the 10 MHz of the driver. A wider neighbour can still be locked (its
 * spectrum reaches into the range): linuxdvb_frontend_other_carrier()
 */
static uint32_t
linuxdvb_frontend_narrow_range ( uint32_t symbol_rate )
{
  uint64_t r = (uint64_t)symbol_rate * 4;

  return r < 4000000 ? 4000000 : r > 10000000 ? 10000000 : (uint32_t)r;
}

/*
 * On a narrow carrier a search of the Neumo driver often fails: it ends
 * without the carrier (TIMEDOUT), or the demodulator locks and the packet
 * delineator does not (LOCK without VITERBI; the driver waits up to 3 s for
 * it). A new search mostly succeeds, so search again while the subscription
 * waits.
 *
 * After a search without the carrier the driver searches again by itself,
 * 0.1-0.5 s later. A driver that reports no status while a search runs
 * (FE_READ_STATUS answered without waiting for it) shows each search ending:
 * tune again once two of them failed, the one of the tune and the driver's
 * own. With a driver that makes the reader wait for the running search, the
 * status stays TIMEDOUT: tune again after 3 s, about two searches as well.
 */
static int
linuxdvb_frontend_search_again ( linuxdvb_frontend_t *lfe, fe_status_t fe_status )
{
  int prev;

  if (!lfe->lfe_neumo_supported || lfe->lfe_type != DVB_TYPE_S ||
      lfe->lfe_freq <= 0)
    return 0;
  prev = lfe->lfe_search_status;
  lfe->lfe_search_status = fe_status;
  if (fe_status & FE_TIMEDOUT) {
    if (!(prev & FE_TIMEDOUT) && lfe->lfe_search_fails++ == 0)
      lfe->lfe_search_failed = mclk();
    if (lfe->lfe_search_fails < 2 && mclk() - lfe->lfe_search_failed < sec2mono(3))
      return 0;
  } else if ((fe_status & FE_HAS_LOCK) && !(fe_status & FE_HAS_VITERBI)) {
    /* the wait begins with the state: other bits (SIGNAL, CARRIER) may
     * change within it on a weak carrier */
    if (!((prev & FE_HAS_LOCK) && !(prev & FE_HAS_VITERBI))) {
      lfe->lfe_search_failed = mclk();
      return 0;
    }
    if (mclk() - lfe->lfe_search_failed < ms2mono(3500))
      return 0;
  } else {
    /* a search runs, or the carrier is locked */
    if (fe_status & FE_HAS_LOCK) {
      lfe->lfe_search_fails = 0;
      lfe->lfe_search_failed = 0;
    }
    return 0;
  }
  lfe->lfe_search_fails = 0;
  lfe->lfe_search_failed = 0;
  lfe->lfe_search_status = 0;
  return 1;
}
#endif

/*
 * The data of a tune through its way (DVB-S, a position a fixed dish and
 * a rotor both reach, or one of them): the errors of the reception, on the
 * transponder and on its running sub-muxes (mmi_rx_errors), and the packets
 * of its streams go to the meter (dvb_path_meter.h), and its windows to the
 * transponder (dvb_mux_quality_seen)
 */

/* by how much the errors of mm and of its running sub-muxes grew since the
 * last look, and the packets of mm. Each by itself: the counters live as
 * long as the instance, a sub-mux that starts brings those of earlier (the
 * first look at a start only takes them). dropped is set if this computer
 * has lost data of one of them since */
static void
linuxdvb_frontend_q_count
  ( mpegts_mux_t *mm, int depth, uint32_t *errors, uint32_t *packets, int *dropped )
{
  mpegts_mux_instance_t *mmi = mm->mm_active;
  mpegts_mux_t *sub;
  uint32_t e, p;

  if (mmi) {
    if (atomic_exchange(&mmi->mmi_rx_dropped, 0))
      *dropped = 1;
    e = (uint32_t)atomic_get(&mmi->mmi_rx_errors);
    p = (uint32_t)atomic_get(&mmi->mmi_es_packets);
    if (mmi->mmi_q_seen) {
      *errors += e - mmi->mmi_q_errors;
      if (depth == 0)
        *packets += p - mmi->mmi_q_packets;
    }
    mmi->mmi_q_errors = e;
    mmi->mmi_q_packets = p;
    mmi->mmi_q_seen = 1;
  }
  if (depth < 3)
    MPEGTS_SUBMUX_FOREACH(sub, mm)
      if (sub->mm_active)
        linuxdvb_frontend_q_count(sub, depth + 1, errors, packets, dropped);
}

/* the way whose data are bad just now, MM_PATH_NONE else */
static int
linuxdvb_frontend_q_sample ( linuxdvb_frontend_t *lfe, mpegts_mux_t *mm, int locked )
{
  uint32_t errors = 0, packets = 0;
  int path, dropped = 0;

  if (mm == NULL || (path = mm->mm_path_tune) <= MM_PATH_NONE || path >= MM_PATHS ||
      !idnode_is_instance(&mm->mm_id, &dvb_mux_dvbs_class))
    return MM_PATH_NONE;
  linuxdvb_frontend_q_count(mm, 0, &errors, &packets, &dropped);
  /* (what this computer has lost says nothing about the way) */
  if (dropped) {
    dvb_path_meter_drop(&lfe->lfe_q, mono2sec(mclk()));
    return MM_PATH_NONE;
  }
  if (dvb_path_meter_feed(&lfe->lfe_q, mono2sec(mclk()), locked, errors, packets) &&
      dvb_mux_quality_seen(mm, path, &lfe->lfe_q))
    return path;
  return MM_PATH_NONE;
}

static void
linuxdvb_frontend_monitor ( void *aux )
{
  uint16_t u16;
  uint32_t u32;
  char buf[256];
  linuxdvb_frontend_t *lfe = aux;
  mpegts_mux_instance_t *mmi = LIST_FIRST(&lfe->mi_mux_active);
  mpegts_mux_t *mm;
  fe_status_t fe_status;
  signal_state_t status;
  signal_status_t sigstat;
  streaming_message_t sm;
  service_t *s;
  int logit = 0, retune, e, bad_path;
  uint32_t other = 0;
#if ENABLE_LINUXDVB_NEUMO
  uint32_t other_freq = 0;
  int again, was_held, searching = 0;
#endif
  uint32_t period = MINMAX(lfe->lfe_status_period, 250, 8000);
#if DVB_VER_ATLEAST(5,10)
  struct dtv_property fe_properties[6];
  struct dtv_properties dtv_prop;
  int gotprop;
#endif

  lfe->mi_display_name((mpegts_input_t*)lfe, buf, sizeof(buf));
  tvhtrace(LS_LINUXDVB, "%s - checking FE status%s", buf, lfe->lfe_ready ? " (ready)" : "");
  
  /* Disabled */
  if (!lfe->mi_enabled && mmi)
    mmi->mmi_mux->mm_stop(mmi->mmi_mux, 1, SM_CODE_ABORTED);

  /* Close FE (not under a blindscan: of this frontend here, of another
   * frontend of the demod or one that has the RF input in
   * linuxdvb_satconf_power_save) */
  if (lfe->lfe_fe_fd > 0 && !lfe->lfe_refcount && lfe->lfe_powersave
#if ENABLE_LINUXDVB_NEUMO
      && !lfe->lfe_blindscan
#endif
      ) {
    /* a wait sent through the demod (a slave that set the input up has no
     * satconf to ask below), and the master of a Unicable group stays on
     * while a slave of the group receives: it may live on its LNB voltage
     * (looked at again) */
    if (linuxdvb_frontend_feeds_wait(lfe) || linuxdvb_unicable_master_needed(lfe)) {
      mtimer_arm_rel(&lfe->lfe_monitor_timer, linuxdvb_frontend_monitor, lfe, sec2mono(2));
      return;
    }
    if (lfe->lfe_satconf && linuxdvb_satconf_power_save(lfe->lfe_satconf) > 0) {
      /* re-arm */
      mtimer_arm_rel(&lfe->lfe_monitor_timer, linuxdvb_frontend_monitor, lfe, sec2mono(1));
      return;
    }
    linuxdvb_frontend_close_fd(lfe, buf);
    return;
  }

  /* Check accessibility */
  if (lfe->lfe_fe_fd <= 0) {
    if (lfe->lfe_fe_path && access(lfe->lfe_fe_path, R_OK | W_OK)) {
      tvherror(LS_LINUXDVB, "%s - device is not accessible", buf);
      // TODO: disable device
      return;
    }
  }

  /* Stop timer */
  if (!mmi || !lfe->lfe_ready) return;

  /* re-arm */
  mtimer_arm_rel(&lfe->lfe_monitor_timer, linuxdvb_frontend_monitor, lfe, ms2mono(period));

  /* Get current status */
  if (ioctl(lfe->lfe_fe_fd, FE_READ_STATUS, &fe_status) == -1) {
    tvhwarn(LS_LINUXDVB, "%s - FE_READ_STATUS error %s", buf, strerror(errno));
    /* TODO: check error value */
    return;

  } else if ((fe_status & FE_HAS_LOCK) &&
             /* the Neumo driver reports LOCK when the demodulator locks; the
              * packets follow once the packet delineator has locked as well
              * (VITERBI), on a narrow carrier seconds later. BBFrames flow
              * without it. */
             (!lfe->lfe_neumo_supported ||
              (fe_status & FE_HAS_VITERBI)))
    status = SIGNAL_GOOD;
  else if (fe_status & (FE_HAS_SYNC | FE_HAS_VITERBI | FE_HAS_CARRIER))
    status = SIGNAL_BAD;
  else if (fe_status & FE_HAS_SIGNAL)
    status = SIGNAL_FAINT;
  else
    status = SIGNAL_NONE;

  /* Set default period */
  if (fe_status != lfe->lfe_status) {
    tvhdebug(LS_LINUXDVB, "%s - status %7s (%s%s%s%s%s%s)", buf,
             signal2str(status),
             (fe_status & FE_HAS_SIGNAL) ?  "SIGNAL"  : "",
             (fe_status & FE_HAS_CARRIER) ? " | CARRIER" : "",
             (fe_status & FE_HAS_VITERBI) ? " | VITERBI" : "",
             (fe_status & FE_HAS_SYNC) ?    " | SYNC"    : "",
             (fe_status & FE_HAS_LOCK) ?    " | LOCK"  : "",
             (fe_status & FE_TIMEDOUT) ?    "TIMEOUT" : "");
  } else {
    tvhtrace(LS_LINUXDVB, "%s - status %d (%04X)", buf, status, fe_status);
  }
  retune = NOSIGNAL(fe_status) && NOSIGNAL(lfe->lfe_status) && !NOSIGNAL(lfe->lfe_status2);
  lfe->lfe_status2 = lfe->lfe_status;
  lfe->lfe_status = fe_status;

#if ENABLE_LINUXDVB_NEUMO
  /* A tuner that had its lock and has none now searches anew - tuned again
   * here, or by itself -, and such a search may take longer than the input
   * thread waits for data (up to 15 s for a narrow carrier): no data is no
   * reason to tune again then, it ended every search before it found the
   * carrier. The thread expects none (lfe_nodata_hold); a search that
   * ends without a lock is followed by a new one as before the first lock.
   * A blind search can lock another carrier next to that of the mux, as
   * before the first lock: when the tuner has a lock again, the carrier is
   * looked at; another one is searched again, its packets are dropped
   * (lfe_other_hold) until the carrier of the mux is found. Those of the
   * time before this look (a period at most) are not. */
  again = 0;
  was_held = lfe->lfe_nodata_hold;
  lfe->lfe_nodata_hold = 0;
  if (lfe->lfe_locked && lfe->lfe_neumo_supported && lfe->lfe_type == DVB_TYPE_S &&
      lfe->lfe_freq > 0) {
    again = linuxdvb_frontend_search_again(lfe, fe_status);
    if (status != SIGNAL_GOOD) {
      lfe->lfe_nodata_hold = 1;
      lfe->lfe_nodata = 0;
    } else {
      again = 0;
      if (was_held) {
        other = linuxdvb_frontend_other_carrier(lfe, mmi->mmi_mux, NULL);
        lfe->lfe_other_hold = other != 0;
        if (other) {
          lfe->lfe_nodata_hold = 1;
          lfe->lfe_nodata = 0;
        }
      }
    }
  }
#endif

  /* Retune check - we lost signal or no data were received */
  if (retune || lfe->lfe_nodata) {
    lfe->lfe_nodata = 0;
    if (lfe->lfe_locked && lfe->lfe_freq > 0) {
      tvhwarn(LS_LINUXDVB, "%s - %s", buf, retune ? "retune" : "retune nodata");
      linuxdvb_frontend_tune0(lfe, mmi, lfe->lfe_freq);
#if ENABLE_LINUXDVB_NEUMO
      searching = 1;
#endif
      mtimer_arm_rel(&lfe->lfe_monitor_timer, linuxdvb_frontend_monitor, lfe, ms2mono(50));
      lfe->lfe_locked = 1;
    }
  }
#if ENABLE_LINUXDVB_NEUMO
  else if (again) {
    tvhdebug(LS_LINUXDVB, "%s - no lock any more (%s), searching again", buf,
             (fe_status & FE_TIMEDOUT) ? "no carrier" : "no packets");
    linuxdvb_frontend_tune0(lfe, mmi, lfe->lfe_freq);
    searching = 1;
    mtimer_arm_rel(&lfe->lfe_monitor_timer, linuxdvb_frontend_monitor, lfe, ms2mono(50));
    lfe->lfe_locked = 1;
  }
  else if (other && mclk() >= lfe->lfe_other_retry) {
    tvhdebug(LS_LINUXDVB, "%s - locked again, on a carrier of %u Bd, not of %u Bd, "
             "searching again", buf, other,
             ((dvb_mux_t *)mmi->mmi_mux)->lm_tuning.u.dmc_fe_qpsk.symbol_rate);
    lfe->lfe_other_retry = mclk() + sec2mono(2);
    linuxdvb_frontend_tune0(lfe, mmi, lfe->lfe_freq);
    searching = 1;
    mtimer_arm_rel(&lfe->lfe_monitor_timer, linuxdvb_frontend_monitor, lfe, ms2mono(50));
    lfe->lfe_locked = 1;
  }
#endif

  /* Get current mux */
  mm = mmi->mmi_mux;

#if ENABLE_LINUXDVB_NEUMO
  /* the first lock: on the carrier of the mux, or on another one */
  if (!lfe->lfe_locked && status == SIGNAL_GOOD)
    other = linuxdvb_frontend_other_carrier(lfe, mm, &other_freq);
#endif

  /* since when a tune that had its lock is without one (BBFrames flow
   * without the packet delineator: for them the demodulator counts) */
  if (!lfe->lfe_locked ||
      (!other && (lfe->lfe_bbframes ? (fe_status & FE_HAS_LOCK) != 0 : status == SIGNAL_GOOD)))
    lfe->lfe_lost = 0;
  else if (lfe->lfe_lost == 0)
    lfe->lfe_lost = mclk();

  /* a scan of the mux runs: whether the tuner has a lock now (on its carrier)
   * is one thing the scan keeps (its level and its SNR follow below, once
   * they are read) */
  mpegts_mux_scan_signal(mm, status == SIGNAL_GOOD && !other, 0, SIGNAL_STATUS_SCALE_UNKNOWN,
                         0, SIGNAL_STATUS_SCALE_UNKNOWN);

  /* Waiting for lock */
  if (!lfe->lfe_locked) {

    /* Locked */
    if (status == SIGNAL_GOOD) {
#if ENABLE_LINUXDVB_NEUMO
      if (other) {
        /* not the carrier of the mux: no input from it; search again, once
         * the last search had time to end */
        mtimer_arm_rel(&lfe->lfe_monitor_timer, linuxdvb_frontend_monitor,
                       lfe, ms2mono(50));
        if (mclk() >= lfe->lfe_other_retry) {
          int64_t at = linuxdvb_frontend_other_add(lfe, mm, other_freq, other);
          tvhdebug(LS_LINUXDVB, "%s - found a carrier of %u Bd at %"PRId64" kHz, not of %u Bd, "
                   "searching again", buf, other, at,
                   ((dvb_mux_t *)mm)->lm_tuning.u.dmc_fe_qpsk.symbol_rate);
          lfe->lfe_other_retry = mclk() + sec2mono(2);
          linuxdvb_frontend_tune0(lfe, mmi, lfe->lfe_freq);
        }
        return;
      }
#endif
      tvhdebug(LS_LINUXDVB, "%s - locked", buf);
      lfe->lfe_locked = 1;
      /* its way works again: neither a tune that failed counts any longer,
       * nor a scan that found no carrier (it has no SNR) */
      {
        int path = linuxdvb_frontend_get_path((mpegts_input_t *)lfe, mm);
        if (path != MM_PATH_NONE) {
          mm->mm_path_nolock[path] = 0;
          mm->mm_path_locked[path] = 1;
          if (mm->mm_path[path].result == MM_SCAN_FAIL &&
              mm->mm_path[path].snr_scale == SIGNAL_STATUS_SCALE_UNKNOWN) {
            mm->mm_path[path].result = MM_SCAN_NONE;
            idnode_changed(&mm->mm_id);
          }
        }
      }
      int params_read = 0, blind = 0;
#if ENABLE_LINUXDVB_NEUMO
      lfe->lfe_other_hold = 0;
      /* Update mux parameters from blindscan results if enabled */
      if (lfe->lfe_type == DVB_TYPE_S && dvb_mux_blind_tune((dvb_mux_t *)mm)) {
        /* a tune asked for from a blindscan: the carrier found makes the mux */
        ((dvb_mux_t *)mm)->lm_blindscan_tune |= DVB_MUX_BLINDSCAN_LOCKED;
        params_read = linuxdvb_frontend_blindscan_update_mux(lfe, (dvb_mux_t *)mm);
        linuxdvb_frontend_blindscan_update_freq(lfe, (dvb_mux_t *)mm);
      } else if (config.blindscan_update_mux &&
          config.blindscan_mode >= 1 &&
          mm->mm_scan_state == MM_SCAN_STATE_ACTIVE) {
        params_read = linuxdvb_frontend_blindscan_update_mux(lfe, (dvb_mux_t *)mm);
      }
      /* a blind tune locks the carrier it finds, whatever the parameters
       * of the mux: linuxdvb_frontend_tune0() chose one for this tune (a
       * narrow carrier too) */
      blind = lfe->lfe_blind;
      /* (a PLS the driver found by the codes it was given) */
      if (lfe->lfe_pls_list && lfe->lfe_type == DVB_TYPE_S)
        linuxdvb_frontend_pls_found(lfe, (dvb_mux_t *)mm);
#endif
      /* the present tuning parameters locked: the NIT keeps them (after a
       * blind tune only those read from the demodulator) */
      if (params_read)
        dvb_mux_tuning_confirmed((dvb_mux_t *)mm, DVB_MUX_TUNING_READ);
      else if (!blind)
        dvb_mux_tuning_confirmed((dvb_mux_t *)mm, DVB_MUX_TUNING_LOCKED);

      /* Start input */
      tvh_pipe(O_NONBLOCK, &lfe->lfe_dvr_pipe);
      tvh_mutex_lock(&lfe->lfe_dvr_lock);
      tvh_thread_create(&lfe->lfe_dvr_thread, NULL,
                        linuxdvb_frontend_input_thread, lfe, "lnxdvb-front");
      do {
        e = tvh_cond_wait(&lfe->lfe_dvr_cond, &lfe->lfe_dvr_lock);
        if (e == ETIMEDOUT)
          break;
      } while (ERRNO_AGAIN(e));
      tvh_mutex_unlock(&lfe->lfe_dvr_lock);

      /* Table handlers */
      psi_tables_install((mpegts_input_t *)lfe, mm,
                         ((dvb_mux_t *)mm)->lm_tuning.dmc_fe_delsys);

    /* Re-arm (quick) */
    } else {
      mtimer_arm_rel(&lfe->lfe_monitor_timer, linuxdvb_frontend_monitor,
                     lfe, ms2mono(50));

#if ENABLE_LINUXDVB_NEUMO
      if (linuxdvb_frontend_search_again(lfe, fe_status)) {
        tvhdebug(LS_LINUXDVB, "%s - no lock (%s), searching again", buf,
                 (fe_status & FE_TIMEDOUT) ? "no carrier" : "no packets");
        linuxdvb_frontend_tune0(lfe, mmi, lfe->lfe_freq);
        return;
      }
#endif

      /* Monitor 1 per sec */
      if (mclk() < lfe->lfe_monitor)
        return;
      lfe->lfe_monitor = mclk() + sec2mono(1);
    }
  } else {
    if (mclk() < lfe->lfe_monitor)
      return;
    lfe->lfe_monitor = mclk() + ms2mono(period);
  }


#if ENABLE_LINUXDVB_NEUMO
  /* (not while the tuner searches anew - the status is the one from before
   * this tune, the driver answers these queries only when the search has
   * ended, and the timer thread would wait for it - and not of another
   * carrier it locked in place of that of the mux) */
  if (lfe->lfe_locked && status == SIGNAL_GOOD && !searching && !other &&
      !lfe->lfe_other_hold) {
    if (lfe->lfe_matype_tries > 0)
      linuxdvb_frontend_matype(lfe, mm);
    /* (the MODCODs, now and then while it receives) */
    if (lfe->lfe_modcod_next && mclk() >= lfe->lfe_modcod_next) {
      lfe->lfe_modcod_next = mclk() + sec2mono(LINUXDVB_MODCOD_EVERY);
      linuxdvb_frontend_modcods(lfe, mm);
    }
  }
#endif

  tvh_mutex_lock(&mmi->tii_stats_mutex);

  /* the lock of the demodulator: of a carrier without packets as well (a
   * GSE or generic stream), the C/N below is the one of the carrier then */
  mmi->tii_stats.lock = (fe_status & FE_HAS_LOCK) ? 2 : 1;

  /* Statistics - New API */
#if DVB_VER_ATLEAST(5,10)
  memset(&fe_properties, 0, sizeof(fe_properties));

  /* Signal strength */
  fe_properties[0].cmd = DTV_STAT_SIGNAL_STRENGTH;

  /* BER */
  fe_properties[1].cmd = DTV_STAT_PRE_ERROR_BIT_COUNT;
  fe_properties[2].cmd = DTV_STAT_PRE_TOTAL_BIT_COUNT;

  /* SNR */
  fe_properties[3].cmd = DTV_STAT_CNR;

  /* PER / UNC */
  fe_properties[4].cmd = DTV_STAT_ERROR_BLOCK_COUNT;
  fe_properties[5].cmd = DTV_STAT_TOTAL_BLOCK_COUNT;
  dtv_prop.num = 6;
  dtv_prop.props = fe_properties;

  logit = tvhlog_limit(&lfe->lfe_status_log, 3600);

  gotprop = 0;
  if(ioctl_check(lfe, 0) && !lfe->lfe_old_status &&
     !linuxdvb_fe_get_property(lfe->lfe_fe_fd, lfe->lfe_neumo_detected, &dtv_prop)) {
    for (e = 0; e < dtv_prop.num; e++)
      if (fe_properties[e].u.st.len > 0) {
        gotprop = 1;
        break;
      }
  }

  if(gotprop) {
    /* Signal strength */
    if(ioctl_check(lfe, 1) && fe_properties[0].u.st.len > 0) {
      if(fe_properties[0].u.st.stat[0].scale == FE_SCALE_RELATIVE) {
        mmi->tii_stats.signal_scale = SIGNAL_STATUS_SCALE_RELATIVE;
        mmi->tii_stats.signal = sig_multiply(fe_properties[0].u.st.stat[0].uvalue, lfe->lfe_sig_multiplier);
      }
      else if(fe_properties[0].u.st.stat[0].scale == FE_SCALE_DECIBEL) {
        mmi->tii_stats.signal_scale = SIGNAL_STATUS_SCALE_DECIBEL;
        mmi->tii_stats.signal = sig_multiply(fe_properties[0].u.st.stat[0].svalue, lfe->lfe_sig_multiplier);
      }
      else if(fe_properties[0].u.st.stat[0].scale == FE_SCALE_NOT_AVAILABLE) {
        mmi->tii_stats.signal_scale = SIGNAL_STATUS_SCALE_UNKNOWN;
      }
      else {
        ioctl_bad(lfe, 1);
        mmi->tii_stats.signal_scale = SIGNAL_STATUS_SCALE_UNKNOWN;
        if (logit)
          tvhwarn(LS_LINUXDVB, "Unhandled signal scale: %d",
                  fe_properties[0].u.st.stat[0].scale);
      }
    }
    /* ERROR_BIT_COUNT */
    if(ioctl_check(lfe, 3) && fe_properties[1].u.st.len > 0) {
      if(fe_properties[1].u.st.stat[0].scale == FE_SCALE_COUNTER) {
        mmi->tii_stats.ec_bit = fe_properties[1].u.st.stat[0].uvalue;
      } else {
        ioctl_bad(lfe, 3);
        mmi->tii_stats.ec_bit = 0;
        if (logit)
          tvhwarn(LS_LINUXDVB, "Unhandled ERROR_BIT_COUNT scale: %d",
                  fe_properties[1].u.st.stat[0].scale);
      }
    }
    /* TOTAL_BIT_COUNT */
    if(fe_properties[2].u.st.len > 0) {
      if(ioctl_check(lfe, 4) && fe_properties[2].u.st.stat[0].scale == FE_SCALE_COUNTER) {
        mmi->tii_stats.tc_bit = fe_properties[2].u.st.stat[0].uvalue;
      } else {
        ioctl_bad(lfe, 4);
        mmi->tii_stats.tc_bit = 0;
        if (logit && fe_properties[2].u.st.stat[0].scale == FE_SCALE_COUNTER)
          tvhwarn(LS_LINUXDVB, "Unhandled TOTAL_BIT_COUNT scale: %d",
                  fe_properties[2].u.st.stat[0].scale);
      }
    }
    /* SNR */
    if(ioctl_check(lfe, 6) && fe_properties[3].u.st.len > 0) {
      if(fe_properties[3].u.st.stat[0].scale == FE_SCALE_RELATIVE) {
        mmi->tii_stats.snr_scale = SIGNAL_STATUS_SCALE_RELATIVE;
        mmi->tii_stats.snr = sig_multiply(fe_properties[3].u.st.stat[0].uvalue, lfe->lfe_snr_multiplier);
      }
      else if(fe_properties[3].u.st.stat[0].scale == FE_SCALE_DECIBEL) {
        mmi->tii_stats.snr_scale = SIGNAL_STATUS_SCALE_DECIBEL;
        mmi->tii_stats.snr = sig_multiply(fe_properties[3].u.st.stat[0].svalue, lfe->lfe_snr_multiplier);
      }
      else if(fe_properties[3].u.st.stat[0].scale == FE_SCALE_NOT_AVAILABLE) {
        mmi->tii_stats.snr_scale = SIGNAL_STATUS_SCALE_UNKNOWN;
      } else {
        ioctl_bad(lfe, 6);
        mmi->tii_stats.snr_scale = SIGNAL_STATUS_SCALE_UNKNOWN;
        if (logit)
          tvhwarn(LS_LINUXDVB, "Unhandled SNR scale: %d",
                  fe_properties[3].u.st.stat[0].scale);
      }
    }
    /* ERROR_BLOCK_COUNT == Uncorrected blocks (UNC) */
    if(ioctl_check(lfe, 8) && fe_properties[4].u.st.len > 0) {
      if(fe_properties[4].u.st.stat[0].scale == FE_SCALE_COUNTER) {
        atomic_set(&mmi->tii_stats.unc, fe_properties[4].u.st.stat[0].uvalue);
        mmi->tii_stats.ec_block = fe_properties[4].u.st.stat[0].uvalue;
      } else {
        ioctl_bad(lfe, 8);
        atomic_set(&mmi->tii_stats.unc, 0);
        mmi->tii_stats.ec_block = 0;
        if (logit)
          tvhwarn(LS_LINUXDVB, "Unhandled ERROR_BLOCK_COUNT scale: %d",
                  fe_properties[4].u.st.stat[0].scale);
      }
    }
    /* TOTAL_BLOCK_COUNT */
    if(ioctl_check(lfe, 9) && fe_properties[5].u.st.len > 0) {
      if(fe_properties[5].u.st.stat[0].scale == FE_SCALE_COUNTER) {
        mmi->tii_stats.tc_block = fe_properties[5].u.st.stat[0].uvalue;
      } else {
        ioctl_bad(lfe, 9);
        mmi->tii_stats.tc_block = 0;
        if (logit)
          tvhwarn(LS_LINUXDVB, "Unhandled TOTAL_BLOCK_COUNT scale: %d",
                  fe_properties[5].u.st.stat[0].scale);
      }
    }
  /* Older API */
  } else
#endif
  {
    ioctl_bad(lfe, 0);
    if (ioctl_check(lfe, 1) && !ioctl(lfe->lfe_fe_fd, FE_READ_SIGNAL_STRENGTH, &u16)) {
      mmi->tii_stats.signal_scale = SIGNAL_STATUS_SCALE_RELATIVE;
      mmi->tii_stats.signal = sig_multiply(u16, lfe->lfe_sig_multiplier);
    }
    else {
      ioctl_bad(lfe, 1);
      mmi->tii_stats.signal_scale = SIGNAL_STATUS_SCALE_UNKNOWN;
      if (logit)
        tvhwarn(LS_LINUXDVB, "Unable to provide signal strength value.");
    }
    if (ioctl_check(lfe, 2) && !ioctl(lfe->lfe_fe_fd, FE_READ_BER, &u32))
      mmi->tii_stats.ber = u32;
    else {
      ioctl_bad(lfe, 2);
      if (logit)
        tvhwarn(LS_LINUXDVB, "Unable to provide BER value.");
    }
    if (ioctl_check(lfe, 3) && !ioctl(lfe->lfe_fe_fd, FE_READ_SNR, &u16)) {
      mmi->tii_stats.snr_scale = SIGNAL_STATUS_SCALE_RELATIVE;
      mmi->tii_stats.snr = sig_multiply(u16, lfe->lfe_snr_multiplier);
    }
    else {
      ioctl_bad(lfe, 3);
      mmi->tii_stats.snr_scale = SIGNAL_STATUS_SCALE_UNKNOWN;
      if (logit)
        tvhwarn(LS_LINUXDVB, "Unable to provide SNR value.");
    }
    if (ioctl_check(lfe, 4) && !ioctl(lfe->lfe_fe_fd, FE_READ_UNCORRECTED_BLOCKS, &u32))
      atomic_set(&mmi->tii_stats.unc, u32);
    else {
      ioctl_bad(lfe, 4);
      if (logit)
        tvhwarn(LS_LINUXDVB, "Unable to provide UNC value.");
    }
  }

  /* ... and how the mux is received, for the means of a scan of it */
  mpegts_mux_scan_signal(mm, status == SIGNAL_GOOD && !other,
                         mmi->tii_stats.signal, mmi->tii_stats.signal_scale,
                         mmi->tii_stats.snr, mmi->tii_stats.snr_scale);

#if ENABLE_LINUXDVB_NEUMO
  /* ... and the C/N through the way of the tune, of any tune */
  linuxdvb_frontend_cn_sample(lfe, mm, fe_status, mmi->tii_stats.snr, mmi->tii_stats.snr_scale, other);
#endif
  /* ... and its data, while the demodulator locks (BBFrames flow without
   * the packet delineator: no SIGNAL_GOOD then) */
  bad_path = linuxdvb_frontend_q_sample(lfe, mm, (fe_status & FE_HAS_LOCK) && !other);

  /* Send message */
  sigstat.status_text  = signal2str(status);
  sigstat.snr          = mmi->tii_stats.snr;
  sigstat.signal       = mmi->tii_stats.signal;
  sigstat.ber          = mmi->tii_stats.ber;
  sigstat.unc          = atomic_get(&mmi->tii_stats.unc);
  sigstat.signal_scale = mmi->tii_stats.signal_scale;
  sigstat.snr_scale    = mmi->tii_stats.snr_scale;
  sigstat.ec_bit       = mmi->tii_stats.ec_bit;
  sigstat.tc_bit       = mmi->tii_stats.tc_bit;
  sigstat.ec_block     = mmi->tii_stats.ec_block;
  sigstat.tc_block     = mmi->tii_stats.tc_block;
  memset(&sm, 0, sizeof(sm));
  sm.sm_type = SMT_SIGNAL_STATUS;
  sm.sm_data = &sigstat;

  tvh_mutex_unlock(&mmi->tii_stats_mutex);

  LIST_FOREACH(s, &mmi->mmi_mux->mm_transports, s_active_link) {
    tvh_mutex_lock(&s->s_stream_mutex);
    streaming_service_deliver(s, streaming_msg_clone(&sm));
    tvh_mutex_unlock(&s->s_stream_mutex);
  }

  /* (the last thing here: the tune may be over then) */
  if (bad_path != MM_PATH_NONE) {
#if ENABLE_LINUXDVB_NEUMO
    /* the C/N may decide between the ways, so it is brought up to date first */
    linuxdvb_frontend_cn_tell(lfe, mm, 0);
#endif
    linuxdvb_path_move(lfe, mm, bad_path);
  }
}

typedef struct linuxdvb_pid {
  int fd;
  int pid;
} linuxdvb_pid_t;

static void
linuxdvb_frontend_open_pid0
  ( linuxdvb_frontend_t *lfe, const char *name,
    linuxdvb_pid_t *pids, int pids_size, int pid )
{
  struct dmx_pes_filter_params dmx_param;
  int fd;

  for ( ; pids_size > 0 && pids->fd >= 0; pids_size--, pids++);
  if (pids_size == 0) {
    tvherror(LS_LINUXDVB, "%s - maximum PID count reached, pid %d ignored",
             name, pid);
    return;
  }

  /* Open DMX */
  fd = tvh_open(lfe->lfe_dmx_path, O_RDWR, 0);
  if(fd == -1) {
    tvherror(LS_LINUXDVB, "%s - failed to open dmx for pid %d [e=%s]",
             name, pid, strerror(errno));
    return;
  }

#if ENABLE_LINUXDVB_NEUMO
  /* tuned for BBFrames: the filter reads the stream of the frontend, which
   * has them; set before the filter itself */
  if (lfe->lfe_bbframes && ioctl(fd, DMX_SET_FE_STREAM) < 0)
    tvherror(LS_LINUXDVB, "%s - DMX_SET_FE_STREAM failed for pid %d [e=%s]",
             name, pid, strerror(errno));
#endif

  /* Install filter */
  tvhtrace(LS_LINUXDVB, "%s - open PID %04X (%d) fd %d", name, pid, pid, fd);
  memset(&dmx_param, 0, sizeof(dmx_param));
  dmx_param.pid      = pid;
  dmx_param.input    = DMX_IN_FRONTEND;
  dmx_param.output   = DMX_OUT_TS_TAP;
  dmx_param.pes_type = DMX_PES_OTHER;
  dmx_param.flags    = DMX_IMMEDIATE_START;

  if(ioctl(fd, DMX_SET_PES_FILTER, &dmx_param)) {
    tvherror(LS_LINUXDVB, "%s - failed to config dmx for pid %d [e=%s]",
             name, pid, strerror(errno));
    close(fd);
    return;
  }

  /* Store */
  pids->fd = fd;
  pids->pid = pid;
}

static void
linuxdvb_frontend_close_pid0
  ( linuxdvb_frontend_t *lfe, const char *name,
    linuxdvb_pid_t *pids, int pids_size, int pid )
{
  for ( ; pids_size > 0 && pids->pid != pid;
          pids_size--, pids++);
  if (pids_size == 0)
    return;
  tvhtrace(LS_LINUXDVB, "%s - close PID %04X (%d) fd %d", name, pid, pid, pids->fd);
  close(pids->fd);
  pids->fd = -1;
  pids->pid = -1;
}

static int
linuxdvb_pid_exists ( linuxdvb_pid_t *pids, int pids_size, int pid )
{
  int i;
  for (i = 0; i < pids_size; i++)
    if (pids[i].fd >= 0 && pids[i].pid == pid)
      return 1;
  return 0;
}

static void
linuxdvb_update_pids ( linuxdvb_frontend_t *lfe, const char *name,
                       mpegts_apids_t *tuned, linuxdvb_pid_t *pids,
                       int pids_size )
{
  mpegts_apids_t wpid, padd, pdel;
  int i, max = MAX(14, lfe->lfe_pids_max), overlimit;
  int all = lfe->lfe_pids.all;
  char buf[512];

  tvh_mutex_lock(&lfe->lfe_dvr_lock);

  if (!all) {
    overlimit = mpegts_pid_weighted(&wpid, &lfe->lfe_pids, max, MPS_WEIGHT_ALLLIMIT);
    if (tvhtrace_enabled()) {
      mpegts_pid_dump(&wpid, buf, sizeof(buf), 1, 1);
      tvhtrace(LS_LINUXDVB, "%s - weighted PIDs %s", name, buf);
    }
    if (overlimit && lfe->lfe_pids_use_all) {
      all = 1;
      mpegts_pid_done(&wpid);
    } else {
      if (overlimit)
        tvhwarn(LS_LINUXDVB, "%s - unable to set filter for %d PIDs", name, overlimit);
      mpegts_pid_compare(&wpid, tuned, &padd, &pdel);
      for (i = 0; i < pdel.count; i++)
        linuxdvb_frontend_close_pid0(lfe, name, pids, pids_size, pdel.pids[i].pid);
      for (i = 0; i < padd.count; i++)
       linuxdvb_frontend_open_pid0(lfe, name, pids, pids_size, padd.pids[i].pid);
      mpegts_pid_done(&padd);
      mpegts_pid_done(&pdel);
      mpegts_pid_copy(tuned, &wpid);
      mpegts_pid_done(&wpid);
    }
  }

  if (all && !linuxdvb_pid_exists(pids, pids_size, MPEGTS_FULLMUX_PID))
    linuxdvb_frontend_open_pid0(lfe, name, pids, pids_size, MPEGTS_FULLMUX_PID);
  else if (!all && linuxdvb_pid_exists(pids, pids_size, MPEGTS_FULLMUX_PID))
    linuxdvb_frontend_close_pid0(lfe, name, pids, pids_size, MPEGTS_FULLMUX_PID);

  tuned->all = lfe->lfe_pids.all;

  tvh_mutex_unlock(&lfe->lfe_dvr_lock);
}

static void *
linuxdvb_frontend_input_thread ( void *aux )
{
  linuxdvb_frontend_t *lfe = aux;
  mpegts_mux_instance_t *mmi;
  char name[256], b;
  tvhpoll_event_t ev[2];
  tvhpoll_t *efd;
  ssize_t n;
  size_t skip = (MIN(lfe->lfe_skip_bytes, 1024*1024) / 188) * 188;
  size_t counter = 0;
  linuxdvb_pid_t pids[128];
  mpegts_apids_t tuned;
  sbuf_t sb;
  /* the polls (150 ms each) without data before a new tune is asked for:
   * 4 for the first data after the lock, 50 once data came */
  int i, dvr = -1, nfds, nodata = 4, first = 4;

  mpegts_pid_init(&tuned);
  for (i = 0; i < ARRAY_SIZE(pids); i++) {
    pids[i].fd = -1;
    pids[i].pid = -1;
  }

  /* Get MMI */
  tvh_mutex_lock(&lfe->lfe_dvr_lock);
  lfe->mi_display_name((mpegts_input_t*)lfe, name, sizeof(name));
  mmi = LIST_FIRST(&lfe->mi_mux_active);
#if ENABLE_LINUXDVB_NEUMO
  /* A narrow carrier fills the buffers of the driver slowly: the first data
   * of a carrier of 667 kBd came more than 750 ms after the lock in one tune
   * of five - and the new tune asked for began a search of up to 15 s. It
   * gets as long as data may stay away later */
  if (mmi && lfe->lfe_neumo_supported && lfe->lfe_type == DVB_TYPE_S &&
      linuxdvb_frontend_narrow(mmi->mmi_mux))
    nodata = first = 50;
#endif
  tvh_cond_signal(&lfe->lfe_dvr_cond, 0);
  tvh_mutex_unlock(&lfe->lfe_dvr_lock);
  if (mmi == NULL) return NULL;

  /* Open DVR */
  dvr = tvh_open(lfe->lfe_dvr_path, O_RDONLY | O_NONBLOCK, 0);
  if (dvr < 0) {
    tvherror(LS_LINUXDVB, "%s - failed to open %s", name, lfe->lfe_dvr_path);
    return NULL;
  }
#if ENABLE_LINUXDVB_NEUMO
  if (lfe->lfe_bbframes &&
      ioctl(dvr, DMX_SET_BUFFER_SIZE, LINUXDVB_BBFRAMES_DVR_BUFFER) < 0)
    tvhwarn(LS_LINUXDVB, "%s - dvr buffer for BBFrames not set [e=%s]", name, strerror(errno));
#endif

  /* Setup poll */
  efd = tvhpoll_create(2);
  memset(ev, 0, sizeof(ev));
  ev[0].events = TVHPOLL_IN;
  ev[0].fd     = dvr;
  ev[0].ptr    = lfe;
  ev[1].events = TVHPOLL_IN;
  ev[1].fd     = lfe->lfe_dvr_pipe.rd;
  ev[1].ptr    = &lfe->lfe_dvr_pipe;
  tvhpoll_add(efd, ev, 2);

  /* Allocate memory */
  sbuf_init_fixed(&sb, MINMAX(lfe->lfe_ibuf_size, 18800, 1880000));

  /* Subscribe PIDs */
  linuxdvb_update_pids(lfe, name, &tuned, pids, ARRAY_SIZE(pids));

  /* Read */
  while (tvheadend_is_running()) {
    nfds = tvhpoll_wait(efd, ev, 1, 150);
    if (nfds == 0) { /* timeout */
      if (lfe->lfe_nodata_hold) {
        /* the tuner has no lock: the wait for the first data begins
         * again with its next one */
        nodata = first;
      } else if (nodata == 0) {
        tvhwarn(LS_LINUXDVB, "%s - poll TIMEOUT", name);
        nodata = 50;
        lfe->lfe_nodata = 1;
      } else {
        nodata--;
      }
    }
    if (nfds < 1) continue;
    if (ev[0].ptr == &lfe->lfe_dvr_pipe) {
      if (read(lfe->lfe_dvr_pipe.rd, &b, 1) > 0) {
        if (b == 'c')
          linuxdvb_update_pids(lfe, name, &tuned, pids, ARRAY_SIZE(pids));
        else
          break;
      }
      continue;
    }
    if (ev[0].ptr != lfe) break;

    nodata = 50;
    lfe->lfe_nodata = 0;
    
    /* Read */
    if ((n = sbuf_read(&sb, dvr)) < 0) {
      if (ERRNO_AGAIN(errno))
        continue;
      if (errno == EOVERFLOW) {
        tvhwarn(LS_LINUXDVB, "%s - read() EOVERFLOW", name);
        mpegts_input_data_lost(mmi);
        continue;
      }
      tvherror(LS_LINUXDVB, "%s - read() error %d (%s)",
               name, errno, strerror(errno));
      break;
    }

    /* Skip the initial bytes */
    if (counter < skip) {
      counter += n;
      if (counter < skip) {
        sbuf_cut(&sb, n);
      } else {
        sbuf_cut(&sb, skip - (counter - n));
      }
    }
    
    /* Process */
#if ENABLE_LINUXDVB_NEUMO
    /* the tuner locked another carrier again (linuxdvb_frontend_monitor()):
     * its packets are not the mux's */
    if (lfe->lfe_other_hold) {
      sbuf_cut(&sb, sb.sb_ptr);
      continue;
    }
#endif
    mpegts_input_recv_packets(mmi, &sb, 0, NULL);
  }

  sbuf_free(&sb);
  tvhpoll_destroy(efd);
  for (i = 0; i < ARRAY_SIZE(pids); i++)
    if (pids[i].fd >= 0)
      close(pids[i].fd);
  mpegts_pid_done(&tuned);
  close(dvr);
  return NULL;
}

/* **************************************************************************
 * Tuning
 * *************************************************************************/

typedef struct linuxdvb_tbl {
  int t; ///< TVH internal value
  int l; ///< LinuxDVB API value
} linuxdvb_tbl_t;

#define TABLE_EOD -1

#if DVB_API_VERSION >= 5
static int
linuxdvb2tvh ( const char *prefix, linuxdvb_tbl_t *tbl, int key, int defval )
{
  while (tbl->t != TABLE_EOD) {
    if (tbl->l == key)
      return tbl->t;
    tbl++;
  }
  tvhtrace(LS_LINUXDVB, "%s - linuxdvb2tvh failed %d", prefix, key);
  return defval;
}
#endif

static int
tvh2linuxdvb ( const char *prefix, linuxdvb_tbl_t *tbl, int key, int defval )
{
  while (tbl->t != TABLE_EOD) {
    if (tbl->t == key)
      return tbl->l;
    tbl++;
  }
  tvhtrace(LS_LINUXDVB, "%s - tvh2linuxdvb failed %d", prefix, key);
  return defval;
}

#define TOSTR(s) #s
#define TR(s, t, d)  tvh2linuxdvb(TOSTR(s), t, dmc->dmc_fe_##s , d)
#define TRU(s, t, d) tvh2linuxdvb(TOSTR(s), t, dmc->u.dmc_fe_##s , d)

/* tuning parameters: the tune converts them with these tables, and the
 * parameters a blind tune reads back go the other way with the same ones */
static linuxdvb_tbl_t fec_tbl[] = {
  { .t = DVB_FEC_NONE,                .l = FEC_NONE  },
  { .t = DVB_FEC_AUTO,                .l = FEC_AUTO  },
  { .t = DVB_FEC_1_2,                 .l = FEC_1_2   },
  { .t = DVB_FEC_2_3,                 .l = FEC_2_3   },
#if DVB_VER_ATLEAST(5,7)
  { .t = DVB_FEC_2_5,                 .l = FEC_2_5   },
#endif
  { .t = DVB_FEC_3_4,                 .l = FEC_3_4   },
#if DVB_VER_ATLEAST(5,0)
  { .t = DVB_FEC_3_5,                 .l = FEC_3_5   },
#endif
  { .t = DVB_FEC_4_5,                 .l = FEC_4_5   },
  { .t = DVB_FEC_5_6,                 .l = FEC_5_6   },
  { .t = DVB_FEC_6_7,                 .l = FEC_6_7   },
  { .t = DVB_FEC_7_8,                 .l = FEC_7_8   },
  { .t = DVB_FEC_8_9,                 .l = FEC_8_9   },
#if DVB_VER_ATLEAST(5,0)
  { .t = DVB_FEC_9_10,                .l = FEC_9_10  },
#endif
#if DVB_VER_ATLEAST(5,12)
  { .t = DVB_FEC_1_3,                 .l = FEC_1_3   },
  { .t = DVB_FEC_1_4,                 .l = FEC_1_4   },
  { .t = DVB_FEC_4_15,                .l = FEC_4_15  },
  { .t = DVB_FEC_5_9,                 .l = FEC_5_9   },
  { .t = DVB_FEC_7_9,                 .l = FEC_7_9   },
  { .t = DVB_FEC_7_15,                .l = FEC_7_15  },
  { .t = DVB_FEC_8_15,                .l = FEC_8_15  },
  { .t = DVB_FEC_9_20,                .l = FEC_9_20  },
  { .t = DVB_FEC_11_15,               .l = FEC_11_15 },
  { .t = DVB_FEC_11_20,               .l = FEC_11_20 },
  { .t = DVB_FEC_11_45,               .l = FEC_11_45 },
  { .t = DVB_FEC_13_18,               .l = FEC_13_18 },
  { .t = DVB_FEC_13_45,               .l = FEC_13_45 },
  { .t = DVB_FEC_14_45,               .l = FEC_14_45 },
  { .t = DVB_FEC_23_36,               .l = FEC_23_36 },
  { .t = DVB_FEC_25_36,               .l = FEC_25_36 },
  { .t = DVB_FEC_26_45,               .l = FEC_26_45 },
  { .t = DVB_FEC_28_45,               .l = FEC_28_45 },
  { .t = DVB_FEC_32_45,               .l = FEC_32_45 },
  { .t = DVB_FEC_77_90,               .l = FEC_77_90 },
#if ENABLE_LINUXDVB_NEUMO
  /* not in the mainline headers */
  { .t = DVB_FEC_29_45,               .l = FEC_29_45 },
  { .t = DVB_FEC_31_45,               .l = FEC_31_45 },
#endif
#endif
  { .t = TABLE_EOD }
};
static linuxdvb_tbl_t mod_tbl[] = {
  { .t = DVB_MOD_AUTO,                .l = QAM_AUTO },
  { .t = DVB_MOD_QPSK,                .l = QPSK     },
  { .t = DVB_MOD_QAM_16,              .l = QAM_16   },
  { .t = DVB_MOD_QAM_32,              .l = QAM_32   },
  { .t = DVB_MOD_QAM_64,              .l = QAM_64   },
  { .t = DVB_MOD_QAM_128,             .l = QAM_128  },
  { .t = DVB_MOD_QAM_256,             .l = QAM_256  },
  { .t = DVB_MOD_QAM_AUTO,            .l = QAM_AUTO },
  { .t = DVB_MOD_VSB_8,               .l = VSB_8    },
  { .t = DVB_MOD_VSB_16,              .l = VSB_16   },
#if DVB_VER_ATLEAST(5,1)
  { .t = DVB_MOD_PSK_8,               .l = PSK_8,   },
  { .t = DVB_MOD_APSK_16,             .l = APSK_16  },
  { .t = DVB_MOD_APSK_32,             .l = APSK_32  },
#endif
#if DVB_VER_ATLEAST(5,0)
  { .t = DVB_MOD_DQPSK,               .l = DQPSK    },
#endif
#if DVB_VER_ATLEAST(5,7)
  { .t = DVB_MOD_QAM_4_NR,            .l = QAM_4_NR },
#endif
#if DVB_VER_ATLEAST(5,12)
  { .t = DVB_MOD_QAM_1024,            .l = QAM_1024 },
  { .t = DVB_MOD_QAM_4096,            .l = QAM_4096 },
  { .t = DVB_MOD_APSK_8_L,            .l = APSK_8_L },
  { .t = DVB_MOD_APSK_16_L,           .l = APSK_16_L},
  { .t = DVB_MOD_APSK_32_L,           .l = APSK_32_L},
  { .t = DVB_MOD_APSK_64,             .l = APSK_64  },
  { .t = DVB_MOD_APSK_64_L,           .l = APSK_64_L},
#if ENABLE_LINUXDVB_NEUMO
  /* not in the mainline headers */
  { .t = DVB_MOD_APSK_128,            .l = APSK_128 },
  { .t = DVB_MOD_APSK_256,            .l = APSK_256 },
  { .t = DVB_MOD_APSK_128_L,          .l = APSK_128_L },
  { .t = DVB_MOD_APSK_256_L,          .l = APSK_256_L },
#endif
#endif
  { .t = TABLE_EOD }
};
#if DVB_API_VERSION >= 5
static linuxdvb_tbl_t delsys_tbl[] = {
  { .t = DVB_SYS_DVBC_ANNEX_B,        .l = SYS_DVBC_ANNEX_B },
#if DVB_VER_ATLEAST(5,6)
  { .t = DVB_SYS_DVBC_ANNEX_A,        .l = SYS_DVBC_ANNEX_A },
  { .t = DVB_SYS_DVBC_ANNEX_C,        .l = SYS_DVBC_ANNEX_C },
#else
  { .t = DVB_SYS_DVBC_ANNEX_A,        .l = SYS_DVBC_ANNEX_AC },
  { .t = DVB_SYS_DVBC_ANNEX_C,        .l = SYS_DVBC_ANNEX_AC },
#endif
  { .t = DVB_SYS_DVBT,                .l = SYS_DVBT         },
#if DVB_VER_ATLEAST(5,3)
  { .t = DVB_SYS_DVBT2,               .l = SYS_DVBT2        },
#endif
  { .t = DVB_SYS_DVBS,                .l = SYS_DVBS         },
  { .t = DVB_SYS_DVBS2,               .l = SYS_DVBS2        },
  { .t = DVB_SYS_DVBH,                .l = SYS_DVBH         },
#if DVB_VER_ATLEAST(5,1)
  { .t = DVB_SYS_DSS,                 .l = SYS_DSS          },
#endif
  { .t = DVB_SYS_ISDBT,               .l = SYS_ISDBT        },
  { .t = DVB_SYS_ISDBS,               .l = SYS_ISDBS        },
  { .t = DVB_SYS_ISDBC,               .l = SYS_ISDBC        },
  { .t = DVB_SYS_ATSC,                .l = SYS_ATSC         },
  { .t = DVB_SYS_ATSCMH,              .l = SYS_ATSCMH       },
#if DVB_VER_ATLEAST(5,7)
  { .t = DVB_SYS_DTMB,                .l = SYS_DTMB         },
#endif
  { .t = DVB_SYS_CMMB,                .l = SYS_CMMB         },
  { .t = DVB_SYS_DAB,                 .l = SYS_DAB          },
#if DVB_VER_ATLEAST(5,4)
  { .t = DVB_SYS_TURBO,               .l = SYS_TURBO        },
#endif
  { .t = TABLE_EOD }
};
int linuxdvb2tvh_delsys ( int delsys )
{
  return linuxdvb2tvh("delsys", delsys_tbl, delsys, DVB_SYS_NONE);
}

#if ENABLE_LINUXDVB_NEUMO
static dvb_fe_modulation_t
linuxdvb2tvh_modulation ( int mod )
{
  return linuxdvb2tvh("modulation", mod_tbl, mod, DVB_MOD_NONE);
}

static dvb_fe_code_rate_t
linuxdvb2tvh_fec ( int fec )
{
  return linuxdvb2tvh("fec", fec_tbl, fec, DVB_FEC_NONE);
}

/* the second tuner of a live view has locked (linuxdvb_blindscan.c): what
 * the demodulator found - "DVB-S2 PSK/8 3/4" into buf -, its symbol rate
 * and its frequency at the tuner (kHz). Asked only of a demod that locked:
 * the driver answers when its search has ended. 0, or -1 */
int
linuxdvb_frontend_live_found
  ( linuxdvb_frontend_t *lfe, char *buf, size_t len, uint32_t *sr, uint32_t *ifreq )
{
  struct dtv_property p[5];
  struct dtv_properties ps = { .num = 5, .props = p };
  const char *d, *m, *f;

  memset(p, 0, sizeof(p));
  p[0].cmd = DTV_DELIVERY_SYSTEM;
  p[1].cmd = DTV_MODULATION;
  p[2].cmd = DTV_INNER_FEC;
  p[3].cmd = DTV_SYMBOL_RATE;
  p[4].cmd = DTV_FREQUENCY;
  if (linuxdvb_fe_get_property(lfe->lfe_fe_fd, lfe->lfe_neumo_detected, &ps))
    return -1;
  d = dvb_delsys2str(linuxdvb2tvh_delsys(p[0].u.data));
  m = dvb_qam2str(linuxdvb2tvh_modulation(p[1].u.data));
  f = dvb_fec2str(linuxdvb2tvh_fec(p[2].u.data));
  snprintf(buf, len, "%s %s %s", d ?: "?", m ?: "?", f ?: "?");
  *sr = p[3].u.data;
  *ifreq = p[4].u.data;
  return 0;
}
#endif
#endif

int
linuxdvb_frontend_clear
  ( linuxdvb_frontend_t *lfe, mpegts_mux_instance_t *mmi )
{
  char buf1[256];

  /* Open FE */
  lfe->mi_display_name((mpegts_input_t*)lfe, buf1, sizeof(buf1));
  tvhtrace(LS_LINUXDVB, "%s - frontend clear", buf1);

  if (linuxdvb_frontend_open_fd(lfe, buf1))
    return SM_CODE_TUNING_FAILED;

  lfe->lfe_locked  = 0;
  lfe->lfe_status  = 0;
  lfe->lfe_status2 = 0;
  lfe->lfe_search_failed = 0;
  lfe->lfe_search_status = 0;
  lfe->lfe_search_fails = 0;

#if DVB_API_VERSION >= 5
  static struct dtv_property clear_p[] = {
    { .cmd = DTV_CLEAR },
  };
  static struct dtv_properties clear_cmdseq = {
    .num = 1,
    .props = clear_p
  };
  if ((linuxdvb_fe_set_property(lfe->lfe_fe_fd, lfe->lfe_neumo_detected, &clear_cmdseq)) != 0) {
    tvherror(LS_LINUXDVB, "%s - DTV_CLEAR failed [e=%s]", buf1, strerror(errno));
    return -1;
  }

  if (mmi) {
    dvb_mux_t *lm = (dvb_mux_t*)mmi->mmi_mux;
    dvb_mux_conf_t *dmc = &lm->lm_tuning;

    struct dtv_property delsys_p;
    memset(&delsys_p, 0, sizeof(delsys_p));
    struct dtv_properties delsys_cmdseq;
    memset(&delsys_cmdseq, 0, sizeof(delsys_cmdseq));
    delsys_cmdseq.num = 1;
    delsys_cmdseq.props = &delsys_p;
    delsys_p.cmd = DTV_DELIVERY_SYSTEM;
    delsys_p.u.data = TR(delsys, delsys_tbl, SYS_UNDEFINED);
    if ((linuxdvb_fe_set_property(lfe->lfe_fe_fd, lfe->lfe_neumo_detected, &delsys_cmdseq)) != 0) {
      tvherror(LS_LINUXDVB, "%s - DTV_DELIVERY_SYSTEM failed [e=%s]", buf1, strerror(errno));
      return -1;
    }
  }
#endif

  return 0;
}

int
linuxdvb_frontend_tune0
  ( linuxdvb_frontend_t *lfe, mpegts_mux_instance_t *mmi, uint32_t freq )
{
  static linuxdvb_tbl_t inv_tbl[] = {
    { .t = DVB_INVERSION_AUTO,          .l = INVERSION_AUTO  },
    { .t = DVB_INVERSION_OFF,           .l = INVERSION_OFF   },
    { .t = DVB_INVERSION_ON,            .l = INVERSION_ON    },
    { .t = TABLE_EOD }
  };
  static linuxdvb_tbl_t bw_tbl[] = {
    { .t = DVB_BANDWIDTH_AUTO,          .l = BANDWIDTH_AUTO      },
#if DVB_VER_ATLEAST(5,3)
    { .t = DVB_BANDWIDTH_1_712_MHZ,     .l = BANDWIDTH_1_712_MHZ },
    { .t = DVB_BANDWIDTH_5_MHZ,         .l = BANDWIDTH_5_MHZ     },
#endif
    { .t = DVB_BANDWIDTH_6_MHZ,         .l = BANDWIDTH_6_MHZ     },
    { .t = DVB_BANDWIDTH_7_MHZ,         .l = BANDWIDTH_7_MHZ     },
    { .t = DVB_BANDWIDTH_8_MHZ,         .l = BANDWIDTH_8_MHZ     },
#if DVB_VER_ATLEAST(5,3)
    { .t = DVB_BANDWIDTH_10_MHZ,        .l = BANDWIDTH_10_MHZ    },
#endif
    { .t = TABLE_EOD }
  };
  static linuxdvb_tbl_t trans_tbl[] = {
    { .t = DVB_TRANSMISSION_MODE_AUTO,  .l = TRANSMISSION_MODE_AUTO  },
#if DVB_VER_ATLEAST(5,3)
    { .t = DVB_TRANSMISSION_MODE_1K,    .l = TRANSMISSION_MODE_1K    },
#endif
    { .t = DVB_TRANSMISSION_MODE_2K,    .l = TRANSMISSION_MODE_2K    },
#if DVB_VER_ATLEAST(5,1)
    { .t = DVB_TRANSMISSION_MODE_4K,    .l = TRANSMISSION_MODE_4K    },
#endif
    { .t = DVB_TRANSMISSION_MODE_8K,    .l = TRANSMISSION_MODE_8K    },
#if DVB_VER_ATLEAST(5,3)
    { .t = DVB_TRANSMISSION_MODE_16K,   .l = TRANSMISSION_MODE_16K   },
    { .t = DVB_TRANSMISSION_MODE_32K,   .l = TRANSMISSION_MODE_32K   },
#endif
#if DVB_VER_ATLEAST(5,7)
    { .t = DVB_TRANSMISSION_MODE_C3780, .l = TRANSMISSION_MODE_C3780 },
    { .t = DVB_TRANSMISSION_MODE_C1,    .l = TRANSMISSION_MODE_C1    },
#endif
    { .t = TABLE_EOD }
  };
  static linuxdvb_tbl_t guard_tbl[] = {
    { .t = DVB_GUARD_INTERVAL_AUTO,     .l = GUARD_INTERVAL_AUTO   },
    { .t = DVB_GUARD_INTERVAL_1_4,      .l = GUARD_INTERVAL_1_4    },
    { .t = DVB_GUARD_INTERVAL_1_8,      .l = GUARD_INTERVAL_1_8    },
    { .t = DVB_GUARD_INTERVAL_1_16,     .l = GUARD_INTERVAL_1_16   },
    { .t = DVB_GUARD_INTERVAL_1_32,     .l = GUARD_INTERVAL_1_32   },
#if DVB_VER_ATLEAST(5,3)
    { .t = DVB_GUARD_INTERVAL_1_128,    .l = GUARD_INTERVAL_1_128  },
    { .t = DVB_GUARD_INTERVAL_19_128,   .l = GUARD_INTERVAL_19_128 },
    { .t = DVB_GUARD_INTERVAL_19_256,   .l = GUARD_INTERVAL_19_256 },
#endif
    { .t = TABLE_EOD }
  };
  static linuxdvb_tbl_t h_tbl[] = {
    { .t = DVB_HIERARCHY_NONE,          .l = HIERARCHY_NONE },
    { .t = DVB_HIERARCHY_AUTO,          .l = HIERARCHY_AUTO },
    { .t = DVB_HIERARCHY_1,             .l = HIERARCHY_1    },
    { .t = DVB_HIERARCHY_2,             .l = HIERARCHY_2    },
    { .t = DVB_HIERARCHY_4,             .l = HIERARCHY_4    },
    { .t = TABLE_EOD }
  };
#if DVB_VER_ATLEAST(5,0)
  static linuxdvb_tbl_t pilot_tbl[] = {
    { .t = DVB_PILOT_AUTO,              .l = PILOT_AUTO },
    { .t = DVB_PILOT_ON,                .l = PILOT_ON   },
    { .t = DVB_PILOT_OFF,               .l = PILOT_OFF  },
    { .t = TABLE_EOD }
  };
  static linuxdvb_tbl_t rolloff_tbl[] = {
    { .t = DVB_HIERARCHY_AUTO,          .l = ROLLOFF_AUTO },
#if DVB_VER_ATLEAST(5,12)
    { .t = DVB_ROLLOFF_5,               .l = ROLLOFF_5    },
    { .t = DVB_ROLLOFF_10,              .l = ROLLOFF_10   },
    { .t = DVB_ROLLOFF_15,              .l = ROLLOFF_15   },    
#endif
    { .t = DVB_ROLLOFF_20,              .l = ROLLOFF_20   },
    { .t = DVB_ROLLOFF_25,              .l = ROLLOFF_25   },
    { .t = DVB_ROLLOFF_35,              .l = ROLLOFF_35   },
    { .t = TABLE_EOD },
  };
#endif
  int r;
  struct dvb_frontend_event ev;
  char buf1[256];
  dvb_mux_t *lm = (dvb_mux_t*)mmi->mmi_mux;
  dvb_mux_conf_t *dmc;
  struct dvb_frontend_parameters p;

  r = linuxdvb_frontend_clear(lfe, NULL);
  if (r) return r;

  lfe->mi_display_name((mpegts_input_t*)lfe, buf1, sizeof(buf1));

  /*
   * copy the universal parameters to the Linux kernel structure
   */

  dmc = &lm->lm_tuning;
  if (tvhtrace_enabled()) {
    char buf2[256];
    dvb_mux_conf_str(&lm->lm_tuning, buf2, sizeof(buf2));
    tvhtrace(LS_LINUXDVB, "tuner %s tuning to %s (freq %i)", buf1, buf2, freq);
  }
  memset(&p, 0, sizeof(p));
  p.frequency                = dmc->dmc_fe_freq;
  p.inversion                = TR(inversion, inv_tbl, INVERSION_AUTO);
  switch (dmc->dmc_fe_type) {
  case DVB_TYPE_T:
  case DVB_TYPE_DTMB:
#define _OFDM(xyz) p.u.ofdm.xyz
    _OFDM(bandwidth)         = TRU(ofdm.bandwidth, bw_tbl, BANDWIDTH_AUTO);
    _OFDM(code_rate_HP)      = TRU(ofdm.code_rate_HP, fec_tbl, FEC_AUTO);
    _OFDM(code_rate_LP)      = TRU(ofdm.code_rate_LP, fec_tbl, FEC_AUTO);
    _OFDM(constellation)     = TR(modulation, mod_tbl, QAM_AUTO);
    _OFDM(transmission_mode) = TRU(ofdm.transmission_mode, trans_tbl, TRANSMISSION_MODE_AUTO);
    _OFDM(guard_interval)    = TRU(ofdm.guard_interval, guard_tbl, GUARD_INTERVAL_AUTO);
    _OFDM(hierarchy_information)
                             = TRU(ofdm.hierarchy_information, h_tbl, HIERARCHY_AUTO);
#undef _OFDM
    break;
  case DVB_TYPE_C:
  case DVB_TYPE_ATSC_C:
  case DVB_TYPE_ISDB_C:
    p.u.qam.symbol_rate      = dmc->u.dmc_fe_qam.symbol_rate;
    p.u.qam.fec_inner        = TRU(qam.fec_inner, fec_tbl, FEC_AUTO);
    p.u.qam.modulation       = TR(modulation, mod_tbl, QAM_AUTO);
    break;
  case DVB_TYPE_S:
    p.u.qpsk.symbol_rate     = dmc->u.dmc_fe_qpsk.symbol_rate;
    p.u.qpsk.fec_inner       = TRU(qpsk.fec_inner, fec_tbl, FEC_AUTO);
    break;
  case DVB_TYPE_ATSC_T:
    p.u.vsb.modulation       = TR(modulation, mod_tbl, QAM_AUTO);
    break;
#if DVB_API_VERSION >= 5
  case DVB_TYPE_ISDB_T:
  case DVB_TYPE_DAB:
    break;
#endif
  default:
    tvherror(LS_LINUXDVB, "%s - unknown FE type %d", buf1, dmc->dmc_fe_type);
    return SM_CODE_TUNING_FAILED;
  }

  if (freq != (uint32_t)-1)
    p.frequency = lfe->lfe_freq = freq;

  if (dmc->dmc_fe_type != lfe->lfe_type) {
    tvherror(LS_LINUXDVB, "%s - failed to tune [type does not match %i != %i]", buf1, dmc->dmc_fe_type, lfe->lfe_type);
    return SM_CODE_TUNING_FAILED;
  }

  /* S2 tuning */
#if DVB_API_VERSION >= 5
  struct dtv_property cmds[32];
  struct dtv_properties cmdseq;
#if ENABLE_LINUXDVB_NEUMO
  uint32_t pls[LINUXDVB_PLS_CANDIDATES];
  int npls, k;
#endif
  

  if (freq == (uint32_t)-1)
    freq = p.frequency;

  /* a frequency at the tuner it cannot tune (the LNB puts a carrier at the
   * edge of its band beyond it): the driver would refuse it with EINVAL, and
   * no other tuner of the input does better */
  {
    uint32_t fmin, fmax;
    if (lfe->lfe_type == DVB_TYPE_S && linuxdvb_frontend_range(lfe, &fmin, &fmax) &&
        (freq < fmin || freq > fmax)) {
      tvhwarn(LS_LINUXDVB, "%s - %s: %u kHz at the tuner, it tunes %u to %u kHz", buf1,
              mmi->mmi_mux->mm_nicename, freq, fmin, fmax);
      mmi->mmi_tune_failed = 1;
      return SM_CODE_TUNING_FAILED;
    }
  }

  memset(&cmdseq, 0, sizeof(cmdseq));
  cmdseq.props = cmds;
  memset(&cmds, 0, sizeof(cmds));
  
  /* Tune */
#define S2CMD(c, d) do { \
  cmds[cmdseq.num].cmd      = c; \
  cmds[cmdseq.num++].u.data = d; \
} while (0)

  memset(&cmds, 0, sizeof(cmds));
  S2CMD(DTV_DELIVERY_SYSTEM, TR(delsys, delsys_tbl, SYS_UNDEFINED));
  S2CMD(DTV_FREQUENCY,       freq);
  S2CMD(DTV_INVERSION,       p.inversion);

  /* DVB-T */
  if (lfe->lfe_type == DVB_TYPE_T || lfe->lfe_type == DVB_TYPE_DTMB) {
    S2CMD(DTV_BANDWIDTH_HZ,      dvb_bandwidth(dmc->u.dmc_fe_ofdm.bandwidth));
#if DVB_VER_ATLEAST(5,1)
    S2CMD(DTV_CODE_RATE_HP,      p.u.ofdm.code_rate_HP);
    S2CMD(DTV_CODE_RATE_LP,      p.u.ofdm.code_rate_LP);
#endif
    S2CMD(DTV_MODULATION,        p.u.ofdm.constellation);
#if DVB_VER_ATLEAST(5,1)
    S2CMD(DTV_TRANSMISSION_MODE, p.u.ofdm.transmission_mode);
    S2CMD(DTV_GUARD_INTERVAL,    p.u.ofdm.guard_interval);
    S2CMD(DTV_HIERARCHY,         p.u.ofdm.hierarchy_information);
#endif
    if (lm->lm_tuning.dmc_fe_delsys == DVB_SYS_DVBT2) {
#if DVB_VER_ATLEAST(5,9)
      S2CMD(DTV_STREAM_ID, dmc->dmc_fe_stream_id);
#elif DVB_VER_ATLEAST(5,3)
      S2CMD(DTV_DVBT2_PLP_ID, dmc->dmc_fe_stream_id);
#endif
    }
#if DVB_VER_ATLEAST(5,9)
    if (lfe->lfe_lna)
      S2CMD(DTV_LNA, 1);
#endif

  /* DVB-C */
  } else if (lfe->lfe_type == DVB_TYPE_C ||
             lfe->lfe_type == DVB_TYPE_ATSC_C ||
             lfe->lfe_type == DVB_TYPE_ISDB_C) {
    S2CMD(DTV_SYMBOL_RATE,       p.u.qam.symbol_rate);
    S2CMD(DTV_MODULATION,        p.u.qam.modulation);
    S2CMD(DTV_INNER_FEC,         p.u.qam.fec_inner);
    r = dmc->dmc_fe_stream_id != DVB_NO_STREAM_ID_FILTER ? (dmc->dmc_fe_stream_id & 0xFF) |
          ((dmc->dmc_fe_data_slice & 0xFF)<<8) : DVB_NO_STREAM_ID_FILTER;
#if DVB_VER_ATLEAST(5,9)
    S2CMD(DTV_STREAM_ID,         r);
#endif

  /* DVB-S */
  } else if (lfe->lfe_type == DVB_TYPE_S) {
#if ENABLE_LINUXDVB_NEUMO
    /* the BBFrames of the transponder in place of a transport stream; the
     * driver keeps the setting across DTV_CLEAR, so every tune sets it */
    lfe->lfe_bbframes = lfe->lfe_supports_bbframes && lm->lm_frames;
    if (lfe->lfe_supports_bbframes)
      S2CMD(DTV_OUTPUT_BBFRAMES, lfe->lfe_bbframes);
    /* Neumo driver: use blind tuning for auto-detection
     * blindscan_mode: 0=never, 1=scanning only, 2=always */
    lfe->lfe_blind_narrow = 0;
    lfe->lfe_blind = 0;
    if (lfe->lfe_neumo_supported && dvb_mux_blind_tune(lm)) {
      /* a tune asked for from a blindscan: within the range it gives (the
       * full width, Hz) */
      S2CMD(DTV_ALGORITHM,       ALGORITHM_BLIND);
      S2CMD(DTV_DELIVERY_SYSTEM, SYS_AUTO);
      lfe->lfe_blind = 1;
      if (lm->lm_blindscan_range)
        S2CMD(DTV_SEARCH_RANGE,  lm->lm_blindscan_range * 1000);
    } else if (lfe->lfe_neumo_supported &&
        (config.blindscan_mode == 2 ||
         (config.blindscan_mode == 1 &&
          /* the tune that starts a scan: mpegts_mux_scan_active() sets
           * ACTIVE only after mi_start_mux() */
          (((mpegts_mux_t *)lm)->mm_scan_state == MM_SCAN_STATE_ACTIVE ||
           ((mpegts_mux_t *)lm)->mm_scan_state == MM_SCAN_STATE_PEND ||
           ((mpegts_mux_t *)lm)->mm_scan_state == MM_SCAN_STATE_IPEND)))) {
      S2CMD(DTV_ALGORITHM,       ALGORITHM_BLIND);
      lfe->lfe_blind = 1;
      //S2CMD(DTV_SEARCH_RANGE,    p.u.qpsk.symbol_rate / 4);
      if (p.u.qpsk.symbol_rate > 0 && p.u.qpsk.symbol_rate < LINUXDVB_NARROW_SR) {
        S2CMD(DTV_SEARCH_RANGE,  linuxdvb_frontend_narrow_range(p.u.qpsk.symbol_rate));
        lfe->lfe_blind_narrow = 1;
      }
    } else if (lfe->lfe_neumo_supported && p.u.qpsk.symbol_rate < LINUXDVB_NARROW_SR) {
      /* a narrow carrier: after a cold start the demodulator locks, but the
       * packet delineator mostly does not (999 kBd: not within 5 s); a blind
       * tune with the known symbol rate delivers after 2-3.5 s */
      S2CMD(DTV_ALGORITHM,       ALGORITHM_BLIND);
      S2CMD(DTV_DELIVERY_SYSTEM, SYS_AUTO);
      lfe->lfe_blind = 1;
      if (p.u.qpsk.symbol_rate > 0) {
        S2CMD(DTV_SEARCH_RANGE,  linuxdvb_frontend_narrow_range(p.u.qpsk.symbol_rate));
        lfe->lfe_blind_narrow = 1;
      }
    } else if (lfe->lfe_neumo_supported) {
      /* not set, the algorithm is 0 = ALGORITHM_WARM: a warm start finds
       * the carrier only when frequency and symbol rate are (nearly)
       * exact; a cold start searches the default range and is not slower */
      S2CMD(DTV_ALGORITHM,       ALGORITHM_COLD);
    }
#endif
    S2CMD(DTV_SYMBOL_RATE,       p.u.qpsk.symbol_rate);
    S2CMD(DTV_INNER_FEC,         p.u.qpsk.fec_inner);
    S2CMD(DTV_MODULATION,        TR(modulation, mod_tbl, QPSK));
    if (lm->lm_tuning.dmc_fe_delsys == DVB_SYS_DVBS) {
      S2CMD(DTV_ROLLOFF,         ROLLOFF_35);
    } else {
      S2CMD(DTV_PILOT,           TR(pilot, pilot_tbl, PILOT_AUTO));
      S2CMD(DTV_ROLLOFF,         TR(rolloff, rolloff_tbl, ROLLOFF_AUTO));
      r = dmc->dmc_fe_stream_id != DVB_NO_STREAM_ID_FILTER ? (dmc->dmc_fe_stream_id & 0xFF) |
          ((dmc->dmc_fe_pls_code & 0x3FFFF)<<8) | ((dmc->dmc_fe_pls_mode & 0x3)<<26) :
          DVB_NO_STREAM_ID_FILTER;
#if ENABLE_LINUXDVB_NEUMO
      if (lfe->lfe_bbframes) {
        /* the frames of all streams: no stream filter, the PLS on its own
         * (the stream id has no room for it without a stream) */
        r = DVB_NO_STREAM_ID_FILTER;
        S2CMD(DTV_PLS_MODE,      dmc->dmc_fe_pls_mode);
        S2CMD(DTV_PLS_CODE,      dmc->dmc_fe_pls_code);
      } else if (lfe->lfe_neumo_supported && r == DVB_NO_STREAM_ID_FILTER) {
        /* a single stream: the Neumo driver takes the PLS from here or from
         * the stream id only, not from DTV_SCRAMBLING_SEQUENCE_INDEX */
        S2CMD(DTV_PLS_MODE,      dmc->dmc_fe_pls_mode);
        S2CMD(DTV_PLS_CODE,      dmc->dmc_fe_pls_code);
      }
      /* a scan: the PLS codes the networks know, for the driver to try when
       * its search finds a carrier and no FEC lock - not for a viewer, for
       * whom a weak carrier would cost some seconds at every tune */
      lfe->lfe_pls_list = 0;
      if (lfe->lfe_neumo_supported && lm->mm_scan_state != MM_SCAN_STATE_IDLE &&
          cmdseq.num < ARRAY_SIZE(cmds) - 2 &&
          (npls = linuxdvb_frontend_pls_candidates(lm, pls, ARRAY_SIZE(pls))) > 0) {
        cmds[cmdseq.num].cmd = DTV_PLS_SEARCH_LIST;
        cmds[cmdseq.num].u.pls_search_codes.num_codes = npls;
        cmds[cmdseq.num].u.pls_search_codes.codes = pls;
        cmdseq.num++;
        for (k = 0; k < npls && k < ARRAY_SIZE(lfe->lfe_pls_gold); k++)
          lfe->lfe_pls_gold[k] = (pls[k] >> 8) & 0x3ffff;
        lfe->lfe_pls_list = k;
      }
#endif
#if DVB_VER_ATLEAST(5,9)
      S2CMD(DTV_STREAM_ID,       r);
#if DVB_VER_ATLEAST(5,11)
      r = dvb_sat_pls(dmc);
      if (r != 0) /* default PLS gold code */
        S2CMD(DTV_SCRAMBLING_SEQUENCE_INDEX, r);
#endif
#elif DVB_VER_ATLEAST(5,3)
      S2CMD(DTV_DVBT2_PLP_ID,    r);
#endif
    }

  /* ATSC-T */
  } else if (lfe->lfe_type == DVB_TYPE_ATSC_T) {
    S2CMD(DTV_MODULATION,        p.u.vsb.modulation);

#if DVB_VER_ATLEAST(5,0)
  /* ISDB-T */
  } else if (lfe->lfe_type == DVB_TYPE_ISDB_T) {
    int i, j;
    S2CMD(DTV_BANDWIDTH_HZ,      dvb_bandwidth(dmc->u.dmc_fe_isdbt.bandwidth));
#if DVB_VER_ATLEAST(5,1)
    S2CMD(DTV_GUARD_INTERVAL, TRU(isdbt.guard_interval, guard_tbl, GUARD_INTERVAL_AUTO));
    S2CMD(DTV_TRANSMISSION_MODE, TRANSMISSION_MODE_AUTO);
    S2CMD(DTV_ISDBT_LAYER_ENABLED,     7);
    S2CMD(DTV_ISDBT_PARTIAL_RECEPTION, 1);
    S2CMD(DTV_ISDBT_SOUND_BROADCASTING,0);
    S2CMD(DTV_ISDBT_SB_SUBCHANNEL_ID,  0);
    S2CMD(DTV_ISDBT_SB_SEGMENT_IDX,    0);
    S2CMD(DTV_ISDBT_SB_SEGMENT_COUNT,  0);
    for (i = j = 0; i < 3; i++, j += DTV_ISDBT_LAYERB_FEC - DTV_ISDBT_LAYERA_FEC) {
      S2CMD(DTV_ISDBT_LAYERA_FEC               + j, TRU(isdbt.layers[i].fec, fec_tbl, FEC_AUTO));
      S2CMD(DTV_ISDBT_LAYERA_MODULATION        + j, TRU(isdbt.layers[i].modulation, mod_tbl, QAM_AUTO));
      S2CMD(DTV_ISDBT_LAYERA_SEGMENT_COUNT     + j, dmc->u.dmc_fe_isdbt.layers[i].segment_count);
      S2CMD(DTV_ISDBT_LAYERA_TIME_INTERLEAVING + j, dmc->u.dmc_fe_isdbt.layers[i].time_interleaving);
    }
#endif

  /* ISDB-S */
  } else if (lfe->lfe_type == DVB_TYPE_ISDB_S) {
    r = dmc->dmc_fe_stream_id != DVB_NO_STREAM_ID_FILTER ? (dmc->dmc_fe_stream_id & 0xFF) |
        ((dmc->dmc_fe_pls_code & 0x3FFFF)<<8) | ((dmc->dmc_fe_pls_mode & 0x3)<<26) :
        DVB_NO_STREAM_ID_FILTER;
#if DVB_VER_ATLEAST(5,9)
    S2CMD(DTV_STREAM_ID,       r);
#if DVB_VER_ATLEAST(5,11)
    r = dvb_sat_pls(dmc);
    if (r != 0) /* default PLS gold code */
      S2CMD(DTV_SCRAMBLING_SEQUENCE_INDEX, r);
#endif
#elif DVB_VER_ATLEAST(5,3)
    S2CMD(DTV_DVBT2_PLP_ID,    r);
#endif

  /* DAB */
  } else if (lfe->lfe_type == DVB_TYPE_DAB) {
#endif /* 5.0+ */
  }

#if ENABLE_LINUXDVB_NEUMO
  /* Neumo DVB: Include DTV_SET_SEC_CONFIGURED in same ioctl as DTV_TUNE
   * Only sent when FE_SET_RF_INPUT was successfully called */
  if (lfe->lfe_sec_configured) {
    S2CMD(DTV_SET_SEC_CONFIGURED, 1);
    lfe->lfe_sec_configured = 0;  /* Clear after use */
  }
#endif

  /* Tune */
  S2CMD(DTV_TUNE, 0);
#undef S2CMD
#endif

  /* discard stale events */
  while (1) {
    if (ioctl(lfe->lfe_fe_fd, FE_GET_EVENT, &ev) < 0)
      break;
  }

  /* S2 tuning */
#if DVB_API_VERSION >= 5
  if (tvhtrace_enabled()) {
    int i;
    for (i = 0; i < cmdseq.num; i++)
      tvhtrace(LS_LINUXDVB, "S2CMD %02u => %u", cmds[i].cmd, cmds[i].u.data);
  }
  r = linuxdvb_fe_set_property(lfe->lfe_fe_fd, lfe->lfe_neumo_detected, &cmdseq);

  /* v3 tuning */
#else
  r = ioctl(lfe->lfe_fe_fd, FE_SET_FRONTEND, p);
#endif

  /* Failed */
  if (r != 0) {
    tvherror(LS_LINUXDVB, "%s - failed to tune [e=%s]", buf1, strerror(errno));
    if (errno == EINVAL)
      mmi->mmi_tune_failed = 1;
    return SM_CODE_TUNING_FAILED;
  }

  return r;
}

/* the frequencies the tuner tunes, as its driver tells them (FE_GET_INFO;
 * kHz for a satellite tuner): asked for once, at an open frontend */
int
linuxdvb_frontend_range ( linuxdvb_frontend_t *lfe, uint32_t *min, uint32_t *max )
{
  struct dvb_frontend_info dfi;
  char buf[256];
  int r = 0;

  if (!lfe->lfe_range_read && lfe->lfe_fe_fd > 0) {
    lfe->lfe_range_read = 1;
#if DVB_API_VERSION >= 5
    /* A tuner for several standards reports its limits in the unit of the
     * delivery system that was set last (Hz for cable and terrestrial), so
     * select DVB-S before asking. This only changes what the driver has
     * cached; the tune that follows sets its own delivery system. */
    if (lfe->lfe_type == DVB_TYPE_S) {
      struct dtv_property delsys_p = { .cmd = DTV_DELIVERY_SYSTEM, .u.data = SYS_DVBS };
      struct dtv_properties delsys_cmdseq = { .num = 1, .props = &delsys_p };
      r = linuxdvb_fe_set_property(lfe->lfe_fe_fd, lfe->lfe_neumo_detected, &delsys_cmdseq);
    }
#endif
    memset(&dfi, 0, sizeof(dfi));
    if (!r && !ioctl(lfe->lfe_fe_fd, FE_GET_INFO, &dfi) && dfi.frequency_max > dfi.frequency_min) {
      lfe->lfe_range_min = dfi.frequency_min;
      lfe->lfe_range_max = dfi.frequency_max;
      lfe->mi_display_name((mpegts_input_t*)lfe, buf, sizeof(buf));
      tvhdebug(LS_LINUXDVB, "%s - tunes %u to %u", buf, lfe->lfe_range_min, lfe->lfe_range_max);
    }
  }
  *min = lfe->lfe_range_min;
  *max = lfe->lfe_range_max;
  return lfe->lfe_range_max > lfe->lfe_range_min;
}

int
linuxdvb_frontend_tune1
  ( linuxdvb_frontend_t *lfe, mpegts_mux_instance_t *mmi, uint32_t freq )
{
  int r = 0, i, rep;
  char buf1[256];

  lfe->mi_display_name((mpegts_input_t*)lfe, buf1, sizeof(buf1));
  tvhdebug(LS_LINUXDVB, "%s - starting %s", buf1, mmi->mmi_mux->mm_nicename);

#if ENABLE_LINUXDVB_NEUMO
  /* the MATYPE of this start of the mux, read after the lock; a retune of
   * the same mux keeps it (a multistream transponder tuned for a TS gives
   * none: the frontend retunes, the scan still needs it). Tuned for BBFrames
   * the demodulator has the stream type forced to TS: not read then */
  if (idnode_is_instance(&mmi->mmi_mux->mm_id, &dvb_mux_dvbs_class)) {
    dvb_mux_t *lm = (dvb_mux_t *)mmi->mmi_mux;
    lm->lm_matype = -1;
    lfe->lfe_matype_tries = lfe->lfe_supports_bbframes && !lm->lm_frames ? 20 : 0;
    /* (the driver counts the MODCODs anew from this tune: a first look
     * a few seconds after it) */
    lfe->lfe_modcod_next = mclk() + sec2mono(LINUXDVB_MODCOD_FIRST);
  } else {
    lfe->lfe_matype_tries = 0;
    lfe->lfe_modcod_next = 0;
  }
#endif

  /* Tune */
  tvhtrace(LS_LINUXDVB, "%s - tuning", buf1);
  rep = lfe->lfe_tune_repeats > 0 ? lfe->lfe_tune_repeats : 0;
  for (i = 0; i <= rep; i++) {
    if (i > 0)
      tvh_safe_usleep(15000);
    r = linuxdvb_frontend_tune0(lfe, mmi, freq);
    if (r)
      break;
  }

  /* Start monitor */
  if (!r) {
    lfe->lfe_tune_start = mclk();
#if ENABLE_LINUXDVB_NEUMO
    if (lfe->lfe_cn_start == 0)
      lfe->lfe_cn_start = lfe->lfe_tune_start;
#endif
    lfe->lfe_monitor = mclk() + sec2mono(4);
    mtimer_arm_rel(&lfe->lfe_monitor_timer, linuxdvb_frontend_monitor, lfe, ms2mono(50));
    lfe->lfe_ready = 1;
  }

  lfe->lfe_in_setup = 0;
  
  return r;
}


/* **************************************************************************
 * Creation/Config
 * *************************************************************************/

static mpegts_network_t *
linuxdvb_frontend_wizard_network ( linuxdvb_frontend_t *lfe )
{
  linuxdvb_satconf_ele_t *ele = NULL;

  if (lfe->lfe_satconf) {
    ele = TAILQ_FIRST(&lfe->lfe_satconf->ls_elements);
    if (ele && ele->lse_networks && ele->lse_networks->is_count > 0)
      return (mpegts_network_t *)ele->lse_networks->is_array[0];
  }
  return (mpegts_network_t *)LIST_FIRST(&lfe->mi_networks);
}

static htsmsg_t *
linuxdvb_frontend_wizard_get( tvh_input_t *ti, const char *lang )
{
  linuxdvb_frontend_t *lfe = (linuxdvb_frontend_t*)ti;
  mpegts_network_t *mn;
  const idclass_t *idc = NULL;

  mn = linuxdvb_frontend_wizard_network(lfe);
  if ((lfe->lfe_master == 0 && mn == NULL) || (mn && mn->mn_wizard))
    idc = dvb_network_class_by_fe_type(lfe->lfe_type);
  return mpegts_network_wizard_get((mpegts_input_t *)lfe, idc, mn, lang);
}

static void
linuxdvb_frontend_wizard_set( tvh_input_t *ti, htsmsg_t *conf, const char *lang )
{
  linuxdvb_frontend_t *lfe = (linuxdvb_frontend_t*)ti;
  const char *ntype = htsmsg_get_str(conf, "mpegts_network_type");
  mpegts_network_t *mn;
  htsmsg_t *nlist;

  if (LIST_FIRST(&lfe->mi_mux_active))
    return;
  mpegts_network_wizard_create(ntype, &nlist, lang);
  mn = linuxdvb_frontend_wizard_network(lfe);
  if (nlist && ntype && (mn == NULL || mn->mn_wizard)) {
    if (lfe->lfe_satconf) {
      htsmsg_t *conf = htsmsg_create_map();
      htsmsg_t *elems = htsmsg_create_list();
      htsmsg_t *elem = htsmsg_create_map();
      htsmsg_add_str(conf, "type", "4port");
      htsmsg_add_bool(elem, "enable", 1);
      htsmsg_add_msg(elem, "networks", nlist);
      htsmsg_add_msg(elems, NULL, elem);
      htsmsg_add_msg(conf, "elements", elems);
      if (lfe->lfe_satconf) {
        linuxdvb_satconf_destroy(lfe->lfe_satconf, 0);
        lfe->lfe_satconf = NULL;
      }
      lfe->lfe_satconf = linuxdvb_satconf_create(lfe, conf);
      htsmsg_destroy(conf);
    } else {
      mpegts_input_set_networks((mpegts_input_t *)lfe, nlist);
      htsmsg_destroy(nlist);
    }
    if (linuxdvb_frontend_wizard_network(lfe))
      mpegts_input_set_enabled((mpegts_input_t *)lfe, 1);
    linuxdvb_adapter_changed(lfe->lfe_adapter);
  } else {
    htsmsg_destroy(nlist);
  }
}

linuxdvb_frontend_t *
linuxdvb_frontend_create
  ( htsmsg_t *conf, linuxdvb_adapter_t *la, int number,
    const char *fe_path, const char *dmx_path, const char *dvr_path,
    dvb_fe_type_t type, const char *name, int8_t rf_input,
    const struct dvb_frontend_extended_info *ext_info )
{
  const idclass_t *idc;
  const char *str, *uuid = NULL, *muuid = NULL;
  char id[32], alt[32], lname[256], buf[256];
  linuxdvb_frontend_t *lfe;
  htsmsg_t *oconf = conf, *scconf, *c;
  ssize_t r;
  int fd;

  /* Internal config ID: the RF inputs from the second on of a virtual
   * frontend have their own; the first one is the same tuner as a frontend
   * without RF inputs (across a driver change) and has its key, the one
   * upstream tvheadend knows - "RF0" of an older configuration is read too */
  if (rf_input > 0)
    snprintf(id, sizeof(id), "%s #%d RF%d", dvb_type2str(type), number, rf_input);
  else
    snprintf(id, sizeof(id), "%s #%d", dvb_type2str(type), number);
  alt[0] = '\0';
  if (rf_input <= 0)
    snprintf(alt, sizeof(alt), "%s #%d RF0", dvb_type2str(type), number);
  if (conf) {
    c = htsmsg_get_map(conf, id);
    if (c == NULL && alt[0])
      c = htsmsg_get_map(conf, alt);
    conf = c;
  }
  if (conf)
    uuid = htsmsg_get_str(conf, "uuid");

  /* Tuner slave: the key has the RF input of a virtual frontend (the
   * slaves of one adapter's RF inputs have masters of their own) */
  if (rf_input > 0)
    snprintf(buf, sizeof(buf), "master for #%d RF%d", number, rf_input);
  else
    snprintf(buf, sizeof(buf), "master for #%d", number);
  if (conf && type == DVB_TYPE_S) {
    /* use the original configuration here */
    muuid = htsmsg_get_str(oconf, buf);
    if (muuid == NULL && rf_input <= 0) {
      snprintf(buf, sizeof(buf), "master for #%d RF0", number);
      muuid = htsmsg_get_str(oconf, buf);
    }
    if (muuid && uuid && !strcmp(muuid, uuid))
      muuid = NULL;
  }

  /* Fudge configuration for old network entry */
  if (conf) {
    if (!htsmsg_get_list(conf, "networks") &&
        (str = htsmsg_get_str(conf, "network"))) {
      htsmsg_t *l = htsmsg_create_list();
      htsmsg_add_str(l, NULL, str);
      htsmsg_add_msg(conf, "networks", l);
    }
  }

  /* Class */
  if (type == DVB_TYPE_S)
    idc = muuid ? &linuxdvb_frontend_dvbs_slave_class :
                  &linuxdvb_frontend_dvbs_class;
  else if (type == DVB_TYPE_C)
    idc = &linuxdvb_frontend_dvbc_class;
  else if (type == DVB_TYPE_T)
    idc = &linuxdvb_frontend_dvbt_class;
  else if (type == DVB_TYPE_ATSC_T)
    idc = &linuxdvb_frontend_atsc_t_class;
  else if (type == DVB_TYPE_ATSC_C)
    idc = &linuxdvb_frontend_atsc_c_class;
  else if (type == DVB_TYPE_ISDB_T)
    idc = &linuxdvb_frontend_isdb_t_class;
  else if (type == DVB_TYPE_ISDB_C)
    idc = &linuxdvb_frontend_isdb_c_class;
  else if (type == DVB_TYPE_ISDB_S)
    idc = &linuxdvb_frontend_isdb_s_class;
  else if (type == DVB_TYPE_DTMB)
    idc = &linuxdvb_frontend_dtmb_class;
  else if (type == DVB_TYPE_DAB)
    idc = &linuxdvb_frontend_dab_class;
  else {
    tvherror(LS_LINUXDVB, "unknown FE type %d", type);
    return NULL;
  }

  /* Create */
  // Note: there is a bit of a chicken/egg issue below, without the
  //       correct "fe_type" we cannot set the network (which is done
  //       in mpegts_input_create()). So we must set early.
  lfe = tvh_calloc(1, sizeof(linuxdvb_frontend_t));
  lfe->lfe_number = number;
  lfe->lfe_type   = type;
  lfe->lfe_rf_input = rf_input;
  lfe->lfe_master = muuid && *muuid ? tvh_strdup(muuid) : NULL;
  lfe->lfe_name   = tvh_strdup(name);
  lfe->lfe_ibuf_size = 188000;
  lfe->lfe_status_period = 1000;
  lfe->lfe_pids_max = 32;
  lfe->lfe_pids_use_all = 1;
  lfe->lfe_sig_multiplier = 100;
  lfe->lfe_snr_multiplier = 100;
  lfe->lfe_grace_period = 5;
  lfe->lfe_narrow_grace = 25;
  lfe->lfe_blind_wait = LINUXDVB_BLIND_WAIT;
  lfe->lfe_spectrum_wait = LINUXDVB_SPECTRUM_WAIT;
  lfe = (linuxdvb_frontend_t*)mpegts_input_create0((mpegts_input_t*)lfe, idc, uuid, conf);
  if (!lfe) return NULL;

  /* Sysfs path */
  snprintf(lname, sizeof(lname), "/sys/class/dvb/dvb%d.frontend%d", la->la_dvb_number, number);
  r = readlink(lname, buf, sizeof(buf));
  if (r > 0) {
    if (r == sizeof(buf)) r--;
    buf[r] = '\0';
    if (strncmp(str = buf, "../../", 6) == 0) str += 6;
    lfe->lfe_sysfs = tvh_strdup(str);
  }

  /* Callbacks */
  lfe->mi_get_weight   = linuxdvb_frontend_get_weight;
  lfe->mi_get_priority = linuxdvb_frontend_get_priority;
  lfe->mi_get_path     = linuxdvb_frontend_get_path;
  lfe->mi_tune_path    = linuxdvb_path_next;
  lfe->mi_join_ok      = linuxdvb_path_join_ok;
  lfe->mi_tune_state   = linuxdvb_frontend_get_tune_state;
  lfe->mi_get_grace    = linuxdvb_frontend_get_grace;
  lfe->mi_get_grace_locked = linuxdvb_frontend_get_grace_locked;

  /* Default name - include RF input for virtual frontends */
  if (!lfe->mi_name) {
    if (rf_input >= 0)
      snprintf(lname, sizeof(lname), "%s : %s : RF-In #%d", name, dvb_type2str(type), rf_input);
    else
      snprintf(lname, sizeof(lname), "%s : %s", name, id);
    lfe->mi_name = tvh_strdup(lname);
  }

  /* Set paths */
  lfe->lfe_fe_path  = tvh_strdup(fe_path);
  lfe->lfe_dmx_path = tvh_strdup(dmx_path);
  lfe->lfe_dvr_path = tvh_strdup(dvr_path);

#if ENABLE_LINUXDVB_NEUMO
  /* Neumo capabilities: FE_GET_EXTENDED_INFO, read by linuxdvb_adapter_add()
   * (the device is not opened again for each frontend). Its DVB core is the
   * Neumo one when it answered; the driver's extensions (also with a single
   * RF input) when it says so */
  if (ext_info) {
    lfe->lfe_neumo_detected = 1;
    if (ext_info->supports_neumo) {
      lfe->lfe_neumo_supported = 1;
      lfe->lfe_supports_bbframes = ext_info->supports_bbframes;
      lfe->mi_frames = lfe->lfe_supports_bbframes;
      /* (a driver that says nothing about it is asked for an FFT) */
      lfe->lfe_spectrum_fft = (ext_info->extended_caps & FE_CAN_SPECTRUM_FFT) != 0 ||
                              (ext_info->extended_caps & FE_CAN_SPECTRUM_SWEEP) == 0;
      tvhinfo(LS_LINUXDVB, "%s Neumo driver detected: %d RF inputs, default=%d%s",
              fe_path, ext_info->num_rf_inputs, ext_info->default_rf_input,
              ext_info->supports_bbframes ? ", BBFrames" : "");
      lfe->lfe_card_id = ext_info->card_mac_address;
    } else {
      tvhtrace(LS_LINUXDVB, "%s - FE_GET_EXTENDED_INFO: supports_neumo=0", fe_path);
    }
  } else {
    tvhtrace(LS_LINUXDVB, "%s - FE_GET_EXTENDED_INFO not supported", fe_path);
  }
#endif

  /* it picks an input stream of a multistream transponder itself: the
   * stream id goes to the driver with DTV_STREAM_ID as it always did, many
   * drivers that take it do not report FE_CAN_MULTISTREAM */
  if (type == DVB_TYPE_S)
    lfe->mi_isi = 1;

  /* Input callbacks */
  lfe->ti_wizard_get          = linuxdvb_frontend_wizard_get;
  lfe->ti_wizard_set          = linuxdvb_frontend_wizard_set;
  lfe->mi_is_enabled          = linuxdvb_frontend_is_enabled;
  lfe->mi_warm_mux            = linuxdvb_frontend_warm_mux;
  lfe->mi_start_mux           = linuxdvb_frontend_start_mux;
  lfe->mi_stop_mux            = linuxdvb_frontend_stop_mux;
  lfe->mi_network_list        = linuxdvb_frontend_network_list;
  lfe->mi_update_pids         = linuxdvb_frontend_update_pids;
  lfe->mi_create_mux_instance = linuxdvb_frontend_create_mux_instance;
  lfe->mi_enabled_updated     = linuxdvb_frontend_enabled_updated;
  lfe->mi_empty_status        = mpegts_input_empty_status;

  /* Adapter link */
  lfe->lfe_adapter = la;
  LIST_INSERT_HEAD(&la->la_frontends, lfe, lfe_link);

  /* DVR lock/cond */
  tvh_mutex_init(&lfe->lfe_dvr_lock, NULL);
  tvh_cond_init(&lfe->lfe_dvr_cond, 1);
  mpegts_pid_init(&lfe->lfe_pids);
 
  /* Create satconf */
  if (lfe->lfe_type == DVB_TYPE_S && !lfe->lfe_satconf && !muuid) {
    scconf = conf ? htsmsg_get_map(conf, "satconf") : NULL;
    lfe->lfe_satconf = linuxdvb_satconf_create(lfe, scconf);
  }

  /* Special enigma2 settings - DMX_SET_SOURCE */
  fd = tvh_open(lfe->lfe_dmx_path, O_RDWR, 0);
  if (fd >= 0) {
    ioctl(fd, _IOW('o', 49, int), &lfe->lfe_number);
    close(fd);
  }

  /* Double check enabled */
  linuxdvb_frontend_enabled_updated((mpegts_input_t*)lfe);

  return lfe;
}

void
linuxdvb_frontend_save ( linuxdvb_frontend_t *lfe, htsmsg_t *fe )
{
  char id[32];
  htsmsg_t *m = htsmsg_create_map();

  /* Save frontend */
  mpegts_input_save((mpegts_input_t*)lfe, m);
  htsmsg_add_str(m, "type", dvb_type2str(lfe->lfe_type));
  htsmsg_add_uuid(m, "uuid", &lfe->ti_id.in_uuid);
  if (lfe->lfe_satconf && !lfe->lfe_master) {
    htsmsg_t *s = htsmsg_create_map();
    linuxdvb_satconf_save(lfe->lfe_satconf, s);
    htsmsg_add_uuid(s, "uuid", &lfe->lfe_satconf->ls_id.in_uuid);
    htsmsg_add_msg(m, "satconf", s);
  }
  htsmsg_delete_field(m, "fe_master");

  /* Add to list - the RF inputs from the second on of a virtual frontend
   * with their own key (linuxdvb_frontend_create()) */
  if (lfe->lfe_rf_input > 0)
    snprintf(id, sizeof(id), "%s #%d RF%d", dvb_type2str(lfe->lfe_type), lfe->lfe_number, lfe->lfe_rf_input);
  else
    snprintf(id, sizeof(id), "%s #%d", dvb_type2str(lfe->lfe_type), lfe->lfe_number);
  htsmsg_add_msg(fe, id, m);

  if (lfe->lfe_master) {
    if (lfe->lfe_rf_input > 0)
      snprintf(id, sizeof(id), "master for #%d RF%d", lfe->lfe_number, lfe->lfe_rf_input);
    else
      snprintf(id, sizeof(id), "master for #%d", lfe->lfe_number);
    htsmsg_add_str(fe, id, lfe->lfe_master);
  }
}

void
linuxdvb_frontend_destroy ( linuxdvb_frontend_t *lfe )
{
  char *name;

  lock_assert(&global_lock);

#if ENABLE_LINUXDVB_NEUMO
  /* a blindscan with it ends first */
  linuxdvb_blindscan_frontend_gone(lfe);
#endif

  /* Ensure we're stopped */
  mpegts_input_stop_all((mpegts_input_t*)lfe);
  linuxdvb_frontend_wait_feed_lost(lfe);

  /* Stop monitor */
  mtimer_disarm(&lfe->lfe_monitor_timer);

  /* Close FDs */
  if (lfe->lfe_fe_fd > 0)
    close(lfe->lfe_fe_fd);

  /* Remove from adapter */
  LIST_REMOVE(lfe, lfe_link);

  /* Free memory */
  free(lfe->lfe_sysfs);
  free(lfe->lfe_fe_path);
  free(lfe->lfe_dmx_path);
  free(lfe->lfe_dvr_path);
  free(lfe->lfe_master);
  name = lfe->lfe_name;

  /* Delete satconf */
  if (lfe->lfe_satconf)
    linuxdvb_satconf_destroy(lfe->lfe_satconf, 0);

  /* Finish */
  mpegts_input_delete((mpegts_input_t*)lfe, 0);

  free(name);
}

/******************************************************************************
 * Editor Configuration
 *
 * vim:sts=2:ts=2:sw=2:et
 *****************************************************************************/
