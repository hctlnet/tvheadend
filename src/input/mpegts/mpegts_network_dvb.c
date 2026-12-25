/*
 *  Tvheadend - Linux DVB Network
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
#include "input.h"
#include "queue.h"
#include "settings.h"
#include "filebundle.h"
#include "mpegts_dvb.h"
#include "linuxdvb/linuxdvb_private.h"
#include "dvb_charset.h"
#include "config.h"
#include "scanfile.h"

#include <sys/types.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <stdlib.h>
#include <dirent.h>
#include <fcntl.h>

/* ****************************************************************************
 * Class definition
 * ***************************************************************************/

extern const idclass_t mpegts_network_class;

static void
dvb_network_class_delete ( idnode_t *in )
{
  mpegts_network_t *mn = (mpegts_network_t*)in;
  char ubuf[UUID_HEX_SIZE];

#if ENABLE_LINUXDVB_NEUMO
  /* a blindscan of it ends (it would hold its tuner to the end, then save
   * its result under the directory removed here) */
  linuxdvb_blindscan_network_gone(mn);
#endif

  /* remove config */
  hts_settings_remove("input/dvb/networks/%s",
                      idnode_uuid_as_str(in, ubuf));

  /* Parent delete */
  mpegts_network_delete(mn, 1);
}

static const void *
dvb_network_class_scanfile_get ( void *o )
{
  prop_ptr = NULL;
  return &prop_ptr;
}

void
dvb_network_scanfile_set ( dvb_network_t *ln, const char *id )
{
  dvb_mux_conf_t *dmc;
  scanfile_network_t *sfn;
  dvb_mux_t *mm;

  /* Find */
  if (!id)
    return;
  if (!(sfn = scanfile_find(id)))
    return;

  /* Set satellite position */
  if (sfn->sfn_satpos != INT_MAX && ln->mn_satpos == INT_MAX)
    ln->mn_satpos = sfn->sfn_satpos;

  /* Create */
  LIST_FOREACH(dmc, &sfn->sfn_muxes, dmc_link) {
    if (!(mm = dvb_network_find_mux(ln, dmc, MPEGTS_ONID_NONE, MPEGTS_TSID_NONE, 0, 0))) {
      mm = dvb_mux_create0(ln, MPEGTS_ONID_NONE, MPEGTS_TSID_NONE,
                           dmc, NULL, NULL);
      if (mm) {
        mpegts_mux_post_create((mpegts_mux_t *)mm);
        idnode_changed(&mm->mm_id);
      }
      if (tvhtrace_enabled()) {
        char buf[128];
        dvb_mux_conf_str(dmc, buf, sizeof(buf));
        tvhtrace(LS_SCANFILE, "mux %p %s added to network %s", mm, buf, ln->mn_network_name);
      }
    } else {
      if (tvhtrace_enabled()) {
        char buf[128];
        dvb_mux_conf_str(dmc, buf, sizeof(buf));
        tvhtrace(LS_SCANFILE, "mux %p skipped %s in network %s", mm, buf, ln->mn_network_name);
        dvb_mux_conf_str(&((dvb_mux_t *)mm)->lm_tuning, buf, sizeof(buf));
        tvhtrace(LS_SCANFILE, "mux %p exists %s in network %s", mm, buf, ln->mn_network_name);
      }
    }
  }
  scanfile_clean(sfn);
  return;
}

static int
dvb_network_class_scanfile_set ( void *o, const void *s )
{
  dvb_network_scanfile_set(o, s);
  return 0;
}

static htsmsg_t *
dvb_network_class_scanfile_list0
( const idclass_t *clazz, dvb_network_t *ln, const char *lang )
{
  const char *type;

  if (clazz == NULL)
    return NULL;
  htsmsg_t *e, *m = htsmsg_create_map();
  htsmsg_add_str(m, "type", "api");
  htsmsg_add_str(m, "uri", "dvb/scanfile/list");
  htsmsg_add_str(m, "stype", "none");
  e = htsmsg_create_map();
  if (clazz == &dvb_network_dvbt_class)
    type = "dvbt";
  else if (clazz == &dvb_network_dvbc_class)
    type = "dvbc";
  else if (clazz == &dvb_network_dvbs_class)
    type = "dvbs";
  else if (clazz == &dvb_network_atsc_t_class)
    type = "atsc-t";
  else if (clazz == &dvb_network_atsc_c_class)
    type = "atsc-c";
  else if (clazz == &dvb_network_isdb_t_class)
    type = "isdb-t";
  else if (clazz == &dvb_network_isdb_c_class)
    type = "isdb-c";
  else if (clazz == &dvb_network_isdb_s_class)
    type = "isdb-s";
  else if (clazz == &dvb_network_dtmb_class)
    type = "dtmb";
  else if (clazz == &dvb_network_dab_class)
    type = "dab";
  else
    type = "unk";
  htsmsg_add_str(e, "type", type);
  if (ln && ln->mn_satpos != INT_MAX)
    htsmsg_add_s32(e, "satpos", ln->mn_satpos);
  htsmsg_add_msg(m, "params", e);
  return m;
}

htsmsg_t *
dvb_network_class_scanfile_list ( void *o, const char *lang )
{
  if (o == NULL)
    return NULL;
  return dvb_network_class_scanfile_list0(((mpegts_network_t *)o)->mn_id.in_class, o, lang);
}

#define SCANFILE_LIST(name) \
static htsmsg_t * \
dvb_network_class_scanfile_list_##name ( void *o, const char *lang ) \
{ \
  return dvb_network_class_scanfile_list0(&dvb_network_##name##_class, o, lang); \
}

SCANFILE_LIST(dvbt);
SCANFILE_LIST(dvbc);
SCANFILE_LIST(dvbs);
SCANFILE_LIST(atsc_t);
SCANFILE_LIST(atsc_c);
SCANFILE_LIST(isdb_t);
SCANFILE_LIST(isdb_c);
SCANFILE_LIST(isdb_s);
SCANFILE_LIST(dtmb);
SCANFILE_LIST(dab);

static const void *
dvb_network_class_orbital_pos_get ( void *o )
{
  dvb_network_t *ln = o;
  prop_sbuf[0] = '\0';
  if (ln->mn_satpos != INT_MAX)
    dvb_sat_position_to_str(ln->mn_satpos, prop_sbuf, PROP_SBUF_LEN);
  return &prop_sbuf_ptr;
}

static int
dvb_network_class_orbital_pos_set ( void *o, const void *s )
{
  dvb_network_t *ln = o;
  int satpos;

  /* Find */
  if (!s)
    return 0;

  satpos = dvb_sat_position_from_str(s);
  if (satpos != ln->mn_satpos) {
    int old = ln->mn_satpos;
    mpegts_mux_t *mm;
    dvb_mux_t *lm;
    ln->mn_satpos = satpos;
    /* its muxes at the old position are at the new one (a network named
     * for the place between two satellites that becomes the network of
     * one of them); none yet while the network is loaded */
    LIST_FOREACH(mm, &ln->mn_muxes, mm_network_link) {
      if (!idnode_is_instance(&mm->mm_id, &dvb_mux_dvbs_class))
        continue;
      lm = (dvb_mux_t *)mm;
      if (old == INT_MAX || lm->lm_tuning.u.dmc_fe_qpsk.orbital_pos != old)
        continue;
      lm->lm_tuning.u.dmc_fe_qpsk.orbital_pos = satpos;
      idnode_changed(&mm->mm_id);
    }
    return 1;
  }

  return 0;
}

/* the ways the network is received through: "fixed", "rotor", "fixed rotor",
 * "" none */
static const void *
dvb_network_class_ways_get ( void *o )
{
  static const char *s;
  int paths = 0;
#if ENABLE_LINUXDVB
  paths = linuxdvb_path_of_network((mpegts_network_t *)o);
#endif
  s = paths == ((1 << MM_PATH_FIXED) | (1 << MM_PATH_ROTOR)) ? "fixed rotor" :
      paths == (1 << MM_PATH_FIXED) ? "fixed" : paths == (1 << MM_PATH_ROTOR) ? "rotor" : "";
  return &s;
}

static htsmsg_t *
dvb_network_class_orbital_pos_list ( void *o, const char *lang )
{
  htsmsg_t *e, *m = htsmsg_create_map();
  htsmsg_add_str(m, "type", "api");
  htsmsg_add_str(m, "uri", "dvb/orbitalpos/list");
  htsmsg_add_str(m, "stype", "none");
  e = htsmsg_create_map();
  htsmsg_add_msg(m, "params", e);
  return m;
}

PROP_DOC(predefinedmuxlist)

static htsmsg_t *
dvb_network_class_unlisted_enum ( void *o, const char *lang )
{
  static const struct strtab tab[] = {
    { N_("Delete"),                        MN_UNLISTED_DELETE },
    { N_("Disable (missing in PAT/SDT)"),  MN_UNLISTED_DISABLE },
  };
  return strtab2htsmsg(tab, 1, lang);
}

const idclass_t dvb_network_class =
{
  .ic_super      = &mpegts_network_class,
  .ic_class      = "dvb_network",
  .ic_caption    = N_("LinuxDVB network"),
  .ic_delete     = dvb_network_class_delete,
  .ic_properties = (const property_t[]){
    {
      .type     = PT_BOOL,
      .id       = "tsid_zero",
      .name     = N_("Accept zero value for TSID"),
      .desc     = N_("Some transponders send their tables (PAT, SDT) with "
                     "transport stream ID 0. Without this option tvheadend "
                     "ignores them, and the mux gets no services unless "
                     "the option of the mux itself is set. With it, TSID 0 "
                     "is accepted on every mux of this network, also on "
                     "the muxes found later."),
      .off      = offsetof(dvb_network_t, ln_tsid_accept_zero),
      .def.i    = 0,
      .opts     = PO_EXPERT,
    },
    {
      .type     = PT_INT,
      .id       = "unlisted_services",
      .name     = N_("Services no longer listed"),
      .desc     = N_("What becomes of a service that neither the PAT nor "
                     "the SDT of its own transponder lists any more, when "
                     "a scan read both tables whole: it is deleted (with "
                     "its channel link), or it is disabled and marked as "
                     "missing in PAT/SDT - then it is enabled again when "
                     "the transponder lists it again. A service that is "
                     "only in the SDT stays (a channel that is on air at "
                     "times). Services with automatic checking disabled "
                     "are left alone. Nothing is done while the "
                     "transponder reports another TSID or ONID than the "
                     "one its services were found under, because it may "
                     "be a different transponder (a switch that did not "
                     "turn, a neighbouring satellite). The new IDs are "
                     "accepted if it lists most of these services and all "
                     "that are mapped to a channel. After a week, "
                     "services without a channel are treated as usual, "
                     "while those with a channel stay and have to be "
                     "deleted by hand if they are really gone."),
      .off      = offsetof(mpegts_network_t, mn_unlisted),
      .list     = dvb_network_class_unlisted_enum,
      .def.i    = MN_UNLISTED_DELETE,
      .opts     = PO_ADVANCED | PO_DOC_NLIST,
    },
    {
      .type     = PT_BOOL,
      .id       = "pmt_find",
      .name     = N_("Find PMTs missing in PAT"),
      .desc     = N_("A scan that looks for sub-muxes also looks for the "
                     "program maps of the services that the SDT of a "
                     "transponder lists and its PAT does not (a "
                     "transponder that is not as the standard asks): a "
                     "service gets the PID on which the map of its "
                     "program was seen, if that is one PID only. Needs "
                     "\"Find sub-muxes\"; maps longer than one packet "
                     "are not found."),
      .off      = offsetof(mpegts_network_t, mn_pmt_find),
      .opts     = PO_EXPERT,
      .def.i    = 0,
    },
    {
      .type     = PT_BOOL,
      .id       = "scrambled_ts_find",
      .name     = N_("Find TS in scrambled streams"),
      .desc     = N_("A scan that looks for sub-muxes also looks through "
                     "a scrambled service at a stream of it that "
                     "tvheadend makes nothing of, for a transport stream "
                     "piped in its PID (the stage pid-ts): it is found "
                     "when the CA client gives the key, and the sub-mux "
                     "is carried in the service then. Each such service "
                     "costs a request to the CA client and some seconds "
                     "of the scan. Streams of sections and DSM-CC "
                     "(stream types 0x05, 0x0A-0x0D) are not looked at. "
                     "Needs \"Find sub-muxes\" and the plugin with "
                     "pid-ts."),
      .off      = offsetof(mpegts_network_t, mn_scrambled_ts_find),
      .opts     = PO_EXPERT,
      .def.i    = 0,
    },
    {}
  }
};

const idclass_t dvb_network_dvbt_class =
{
  .ic_super      = &dvb_network_class,
  .ic_class      = "dvb_network_dvbt",
  .ic_caption    = N_("DVB-T Network"),
  .ic_properties = (const property_t[]) {
    MPEGTS_NETWORK_PROP_SUBMUX_FIND(1),
    {
      .type     = PT_STR,
      .id       = "scanfile",
      .name     = N_("Pre-defined muxes"),
      .desc     = N_("Use a pre-defined list of DVB-T muxes. "
                     "Note: these lists can sometimes be outdated and "
                     "may cause scanning to take longer than usual."),
      .doc      = prop_doc_predefinedmuxlist,
      .set      = dvb_network_class_scanfile_set,
      .get      = dvb_network_class_scanfile_get,
      .list     = dvb_network_class_scanfile_list_dvbt,
      .opts     = PO_NOSAVE,
    },
    {}
  }
};

const idclass_t dvb_network_dvbc_class =
{
  .ic_super      = &dvb_network_class,
  .ic_class      = "dvb_network_dvbc",
  .ic_caption    = N_("DVB-C Network"),
  .ic_properties = (const property_t[]) {
    MPEGTS_NETWORK_PROP_SUBMUX_FIND(0),
    {
      .type     = PT_STR,
      .id       = "scanfile",
      .name     = N_("Pre-defined muxes"),
      .desc     = N_("Use a pre-defined list of DVB-C muxes. "
                     "Note: these lists can sometimes be outdated and "
                     "may cause scanning to take longer than usual."),
      .doc      = prop_doc_predefinedmuxlist,
      .set      = dvb_network_class_scanfile_set,
      .get      = dvb_network_class_scanfile_get,
      .list     = dvb_network_class_scanfile_list_dvbc,
      .opts     = PO_NOSAVE,
    },
    {}
  }
};

const idclass_t dvb_network_dvbs_class =
{
  .ic_super      = &dvb_network_class,
  .ic_class      = "dvb_network_dvbs",
  .ic_caption    = N_("DVB-S Network"),
  .ic_properties = (const property_t[]) {
    MPEGTS_NETWORK_PROP_SUBMUX_FIND(1),
    {
      .type     = PT_STR,
      .id       = "scanfile",
      .name     = N_("Pre-defined muxes"),
      .desc     = N_("Use a pre-defined list of DVB-S/S2 muxes. "
                     "Note: these lists can sometimes be outdated and "
                     "may cause scanning to take longer than usual."),
      .doc      = prop_doc_predefinedmuxlist,
      .set      = dvb_network_class_scanfile_set,
      .get      = dvb_network_class_scanfile_get,
      .list     = dvb_network_class_scanfile_list_dvbs,
      .opts     = PO_NOSAVE,
    },
    {
      .type     = PT_STR,
      .id       = "orbital_pos",
      .name     = N_("Orbital position"),
      .desc     = N_("The orbital position of the satellite "
                     "your dish is pointing at."),
      .set      = dvb_network_class_orbital_pos_set,
      .get      = dvb_network_class_orbital_pos_get,
      .list     = dvb_network_class_orbital_pos_list,
    },
    {
      .type     = PT_STR,
      .id       = "ways",
      .name     = N_("Ways"),
      .desc     = N_("How the network is received, by the satconf "
                     "elements that have it: \"fixed\" (a fixed dish), "
                     "\"rotor\" (a dish a rotor turns) or both - the "
                     "fixed dish first, the rotor stands in for it."),
      .get      = dvb_network_class_ways_get,
      .opts     = PO_RDONLY | PO_NOSAVE | PO_ADVANCED,
    },
    {}
  }
};

const idclass_t dvb_network_atsc_t_class =
{
  .ic_super      = &dvb_network_class,
  .ic_class      = "dvb_network_atsc_t",
  .ic_caption    = N_("ATSC-T Network"),
  .ic_properties = (const property_t[]) {
    MPEGTS_NETWORK_PROP_SUBMUX_FIND(0),
    {
      .type     = PT_STR,
      .id       = "scanfile",
      .name     = N_("Pre-defined muxes"),
      .desc     = N_("Use a pre-defined list of ATSC-T muxes. "
                     "Note: these lists can sometimes be outdated and "
                     "may cause scanning to take longer than usual."),
      .doc      = prop_doc_predefinedmuxlist,
      .set      = dvb_network_class_scanfile_set,
      .get      = dvb_network_class_scanfile_get,
      .list     = dvb_network_class_scanfile_list_atsc_t,
      .opts     = PO_NOSAVE,
    },
    {}
  }
};

const idclass_t dvb_network_atsc_c_class =
{
  .ic_super      = &dvb_network_class,
  .ic_class      = "dvb_network_atsc_c",
  .ic_caption    = N_("ATSC-C Network"),
  .ic_properties = (const property_t[]) {
    MPEGTS_NETWORK_PROP_SUBMUX_FIND(0),
    {
      .type     = PT_STR,
      .id       = "scanfile",
      .name     = N_("Pre-defined muxes"),
      .desc     = N_("Use a pre-defined list of ATSC-C muxes. "
                     "Note: these lists can sometimes be outdated and "
                     "may cause scanning to take longer than usual."),
      .doc      = prop_doc_predefinedmuxlist,
      .set      = dvb_network_class_scanfile_set,
      .get      = dvb_network_class_scanfile_get,
      .list     = dvb_network_class_scanfile_list_atsc_c,
      .opts     = PO_NOSAVE,
    },
    {}
  }
};

const idclass_t dvb_network_cablecard_class =
{
  .ic_super      = &dvb_network_class,
  .ic_class      = "dvb_network_cablecard",
  .ic_caption    = N_("CableCARD Network"),
  .ic_properties = (const property_t[]){
    MPEGTS_NETWORK_PROP_SUBMUX_FIND(0),
    {}
  }
};

const idclass_t dvb_network_isdb_t_class =
{
  .ic_super      = &dvb_network_class,
  .ic_class      = "dvb_network_isdb_t",
  .ic_caption    = N_("ISDB-T Network"),
  .ic_properties = (const property_t[]) {
    MPEGTS_NETWORK_PROP_SUBMUX_FIND(0),
    {
      .type     = PT_STR,
      .id       = "scanfile",
      .name     = N_("Pre-defined muxes"),
      .desc     = N_("Use a pre-defined list of ISDB-T muxes. "
                     "Note: these lists can sometimes be outdated and "
                     "may cause scanning to take longer than usual."),
      .doc      = prop_doc_predefinedmuxlist,
      .set      = dvb_network_class_scanfile_set,
      .get      = dvb_network_class_scanfile_get,
      .list     = dvb_network_class_scanfile_list_isdb_t,
      .opts     = PO_NOSAVE,
    },
    {}
  }
};

const idclass_t dvb_network_isdb_c_class =
{
  .ic_super      = &dvb_network_class,
  .ic_class      = "dvb_network_isdb_c",
  .ic_caption    = N_("ISDB-C Network"),
  .ic_properties = (const property_t[]) {
    MPEGTS_NETWORK_PROP_SUBMUX_FIND(0),
    {
      .type     = PT_STR,
      .id       = "scanfile",
      .name     = N_("Pre-defined muxes"),
      .desc     = N_("Use a pre-defined list of ISDB-C muxes. "
                     "Note: these lists can sometimes be outdated and "
                     "may cause scanning to take longer than usual."),
      .doc      = prop_doc_predefinedmuxlist,
      .set      = dvb_network_class_scanfile_set,
      .get      = dvb_network_class_scanfile_get,
      .list     = dvb_network_class_scanfile_list_isdb_c,
      .opts     = PO_NOSAVE,
    },
    {}
  }
};

const idclass_t dvb_network_isdb_s_class =
{
  .ic_super      = &dvb_network_class,
  .ic_class      = "dvb_network_isdb_s",
  .ic_caption    = N_("ISDB-S Network"),
  .ic_properties = (const property_t[]) {
    MPEGTS_NETWORK_PROP_SUBMUX_FIND(0),
    {
      .type     = PT_STR,
      .id       = "scanfile",
      .name     = N_("Pre-defined muxes"),
      .desc     = N_("Use a pre-defined list of ISDB-S muxes. "
                     "Note: these lists can sometimes be outdated and "
                     "may cause scanning to take longer than usual."),
      .doc      = prop_doc_predefinedmuxlist,
      .set      = dvb_network_class_scanfile_set,
      .get      = dvb_network_class_scanfile_get,
      .list     = dvb_network_class_scanfile_list_isdb_s,
      .opts     = PO_NOSAVE,
    },
    {}
  }
};

const idclass_t dvb_network_dtmb_class =
{
  .ic_super      = &dvb_network_class,
  .ic_class      = "dvb_network_dtmb",
  .ic_caption    = N_("DTMB Network"),
  .ic_properties = (const property_t[]) {
    MPEGTS_NETWORK_PROP_SUBMUX_FIND(0),
    {
      .type     = PT_STR,
      .id       = "scanfile",
      .name     = N_("Pre-defined muxes"),
      .desc     = N_("Use a pre-defined list of DTMB muxes. "
                     "Note: these lists can sometimes be outdated and "
                     "may cause scanning to take longer than usual."),
      .doc      = prop_doc_predefinedmuxlist,
      .set      = dvb_network_class_scanfile_set,
      .get      = dvb_network_class_scanfile_get,
      .list     = dvb_network_class_scanfile_list_dtmb,
      .opts     = PO_NOSAVE,
    },
    {}
  }
};

const idclass_t dvb_network_dab_class =
{
  .ic_super      = &dvb_network_class,
  .ic_class      = "dvb_network_dab",
  .ic_caption    = N_("DAB Network"),
  .ic_properties = (const property_t[]) {
    MPEGTS_NETWORK_PROP_SUBMUX_FIND(0),
    {
      .type     = PT_STR,
      .id       = "scanfile",
      .name     = N_("Pre-defined muxes"),
      .desc     = N_("Use a pre-defined list of DAB muxes. "
                     "Note: these lists can sometimes be outdated and "
                     "may cause scanning to take longer than usual."),
      .doc      = prop_doc_predefinedmuxlist,
      .set      = dvb_network_class_scanfile_set,
      .get      = dvb_network_class_scanfile_get,
      .list     = dvb_network_class_scanfile_list_dab,
      .opts     = PO_NOSAVE,
    },
    {}
  }
};

/* The networks of software defined radios: a mux is a carrier - an FM or AM
 * station, a DAB block. A scan of the network looks through the bands for
 * them, window by window of what a radio delivers at once */
const idclass_t dvb_network_sdr_class =
{
  .ic_super      = &dvb_network_class,
  .ic_class      = "dvb_network_sdr",
  .ic_caption    = N_("SDR Network"),
  .ic_properties = (const property_t[]) {
    MPEGTS_NETWORK_PROP_SUBMUX_FIND(1),
    {
      .type     = PT_BOOL,
      .id       = "sdr_fm",
      .name     = N_("Search FM"),
      .desc     = N_("A scan of the network looks for stations in the FM "
                     "band, 87.5 to 108 MHz."),
      .off      = offsetof(dvb_network_t, ln_sdr_fm),
      .def.i    = 1,
    },
    {
      .type     = PT_BOOL,
      .id       = "sdr_dab",
      .name     = N_("Search DAB"),
      .desc     = N_("A scan of the network looks for ensembles in the DAB "
                     "blocks of band III, 5A to 13F."),
      .off      = offsetof(dvb_network_t, ln_sdr_dab),
      .def.i    = 1,
    },
    {
      .type     = PT_BOOL,
      .id       = "sdr_am",
      .name     = N_("Search AM"),
      .desc     = N_("A scan of the network looks for AM stations on long, "
                     "medium and short wave, up to 26 MHz (a radio that "
                     "samples its antenna directly, and an antenna for "
                     "these waves)."),
      .off      = offsetof(dvb_network_t, ln_sdr_am),
      .def.i    = 0,
    },
    {}
  }
};

/* ****************************************************************************
 * Class methods
 * ***************************************************************************/

static int
dvb_network_check_bandwidth( int bw1, int bw2 )
{
  if (bw1 == DVB_BANDWIDTH_NONE || bw1 == DVB_BANDWIDTH_AUTO ||
      bw2 == DVB_BANDWIDTH_NONE || bw2 == DVB_BANDWIDTH_AUTO)
    return 0;
  return bw1 != bw2;
}

static int
dvb_network_check_symbol_rate( dvb_mux_t *lm, dvb_mux_conf_t *dmc, int deltar )
{
  switch (dmc->dmc_fe_type) {
  case DVB_TYPE_T:
  case DVB_TYPE_DTMB:
    return dvb_network_check_bandwidth(lm->lm_tuning.u.dmc_fe_ofdm.bandwidth,
                                       dmc->u.dmc_fe_ofdm.bandwidth);
  case DVB_TYPE_C:
  case DVB_TYPE_ATSC_C:
    return deltaU32(lm->lm_tuning.u.dmc_fe_qam.symbol_rate,
               dmc->u.dmc_fe_qam.symbol_rate) > deltar;
  case DVB_TYPE_S:
    return deltaU32(lm->lm_tuning.u.dmc_fe_qpsk.symbol_rate,
               dmc->u.dmc_fe_qpsk.symbol_rate) > deltar;
  case DVB_TYPE_ATSC_T:
    return 0;
  default:
    return 0;
  }
}

/* positions (0.1 degree) up to this far apart are one (1W and 0.8W) */
#define DVB_POS_SAME 2

static int
dvb_network_check_orbital_pos ( int satpos1, int satpos2 )
{
  if (satpos1 != INT_MAX && satpos2 != INT_MAX) {
    if (abs(satpos1 - satpos2) > DVB_POS_SAME)
      return 1;
  }
  return 0;
}

/* A frequency lies on the carrier of a DVB-S mux: closer to its frequency
 * than half its symbol rate (frequencies in kHz, symbol rates in
 * symbols/s). The symbol rate of the other side is not asked - that of an
 * outdated NIT entry may be wrong -, and two carriers do not overlap. */
static inline int
dvb_network_on_carrier ( const dvb_mux_conf_t *carrier, uint32_t freq )
{
  const uint32_t sr = carrier->u.dmc_fe_qpsk.symbol_rate;

  return sr != 0 && 2000 * (uint64_t)deltaU32(carrier->dmc_fe_freq, freq) < sr;
}

/* The mux of the carrier of a NIT entry when its present tuning a lock
 * confirmed (DVB-S): the frequency on its carrier, the same side of the
 * LNB and input stream; not a sub-mux, nor an ignored or disabled mux.
 * Whatever symbol rate, system or transport stream an outdated NIT gives.
 * The side, not the polarisation: a carrier that locked is one transponder
 * whether the mux calls it H and the NIT L - a blindscan knows the sides of
 * the LNB only and makes its muxes H or V, also in a circular network. */
static dvb_mux_t *
dvb_network_find_mux_trusted ( dvb_network_t *ln, const dvb_mux_conf_t *dmc )
{
  mpegts_mux_t *mm;
  dvb_mux_t *lm;

  if (dmc->dmc_fe_type != DVB_TYPE_S)
    return NULL;
  LIST_FOREACH(mm, &ln->mn_muxes, mm_network_link) {
    if (mpegts_mux_is_submux(mm) || mm->mm_enabled != MM_ENABLE)
      continue;
    lm = (dvb_mux_t *)mm;
    if (lm->lm_tuning.dmc_fe_type != DVB_TYPE_S ||
        !dvb_polarisation_same_side(lm->lm_tuning.u.dmc_fe_qpsk.polarisation,
                                    dmc->u.dmc_fe_qpsk.polarisation) ||
        lm->lm_tuning.dmc_fe_stream_id != dmc->dmc_fe_stream_id ||
        dvb_network_check_orbital_pos(lm->lm_tuning.u.dmc_fe_qpsk.orbital_pos,
                                      dmc->u.dmc_fe_qpsk.orbital_pos))
      continue;
    if (!dvb_network_on_carrier(&lm->lm_tuning, dmc->dmc_fe_freq))
      continue;
    if (dvb_mux_tuning_trusted(lm))
      return lm;
  }
  return NULL;
}

/* A mux a NIT entry found by the side of the LNB (DVB-S): it is H or V (a
 * blindscan tuned its carrier, it knows the sides of the LNB only) and the
 * NIT names the transponder L or R. The polarisation is the NIT's name of
 * it; nothing of the reception changes, so a confirmation of the tuning
 * stays (its key has the polarisation in it). Whatever the discovery mode:
 * it is not a change of the tuning. Only from linear to circular - what a
 * blindscan leaves to be named: two NITs that disagree do not turn it to
 * and fro. The sub-muxes in it that have its polarisation get the name
 * too; all are named anew */
static void
dvb_network_pol_named ( dvb_mux_t *lm, int pol, int depth )
{
  const int was = lm->lm_tuning.u.dmc_fe_qpsk.polarisation;
  mpegts_mux_t *sub;
  char old[128];
  int ok;

  if (was == pol || was > DVB_POLARISATION_VERTICAL || pol <= DVB_POLARISATION_VERTICAL ||
      !dvb_polarisation_same_side(was, pol))
    return;
  ok = lm->lm_tuning_ok_key == dvb_mux_tuning_key(&lm->lm_tuning);
  lm->lm_tuning.u.dmc_fe_qpsk.polarisation = pol;
  if (ok)
    lm->lm_tuning_ok_key = dvb_mux_tuning_key(&lm->lm_tuning);
  idnode_changed(&lm->mm_id);
  if (depth == 0) {
    strlcpy(old, lm->mm_nicename ?: "", sizeof(old));
    mpegts_mux_update_names((mpegts_mux_t *)lm);
    tvhinfo(LS_MPEGTS, "%s - the NIT names its transponder %s: its polarisation is that now",
            old, dvb_pol2str(pol));
  }
  if (depth < 8)
    MPEGTS_SUBMUX_FOREACH(sub, (mpegts_mux_t *)lm)
      if (idnode_is_instance(&sub->mm_id, &dvb_mux_dvbs_class) &&
          ((dvb_mux_t *)sub)->lm_tuning.u.dmc_fe_qpsk.polarisation == was)
        dvb_network_pol_named((dvb_mux_t *)sub, pol, depth + 1);
}

/* The main lobes of two DVB-S carriers overlap: their frequencies closer
 * than half the sum of both symbol rates (frequencies in kHz, symbol rates
 * in symbols/s). Two carriers cannot share their frequencies. (Where the
 * rate of one side may be wrong - an outdated NIT entry - the frequency is
 * asked to lie on the carrier of the mux alone: dvb_network_on_carrier; a
 * blindscan peak is the same carrier within a quarter of the smaller
 * rate.) */
static inline int
dvb_network_sat_overlap ( const dvb_mux_conf_t *a, const dvb_mux_conf_t *b )
{
  return 2 * (uint64_t)deltaU32(a->dmc_fe_freq, b->dmc_fe_freq) <
         ((uint64_t)a->u.dmc_fe_qpsk.symbol_rate + b->u.dmc_fe_qpsk.symbol_rate) / 1000;
}

/* A mux of the network on the carrier at dmc (DVB-S): not a sub-mux, the
 * same satellite and side of the LNB, the main lobes of the two
 * overlapping - whatever its state (an ignored one too: what the user set
 * aside is not made again) and stream id. For a carrier that was locked
 * while another was searched for: it is added only where none is */
dvb_mux_t *
dvb_network_carrier_at ( dvb_network_t *ln, const dvb_mux_conf_t *dmc )
{
  mpegts_mux_t *mm;
  dvb_mux_t *lm;

  if (dmc->dmc_fe_type != DVB_TYPE_S)
    return NULL;
  LIST_FOREACH(mm, &ln->mn_muxes, mm_network_link) {
    if (mpegts_mux_is_submux(mm) || !idnode_is_instance(&mm->mm_id, &dvb_mux_dvbs_class))
      continue;
    lm = (dvb_mux_t *)mm;
    if (lm->lm_tuning.dmc_fe_type != DVB_TYPE_S ||
        !dvb_polarisation_same_side(lm->lm_tuning.u.dmc_fe_qpsk.polarisation,
                                    dmc->u.dmc_fe_qpsk.polarisation) ||
        dvb_network_check_orbital_pos(lm->lm_tuning.u.dmc_fe_qpsk.orbital_pos,
                                      dmc->u.dmc_fe_qpsk.orbital_pos))
      continue;
    if (dvb_network_sat_overlap(&lm->lm_tuning, dmc))
      return lm;
  }
  return NULL;
}

#if ENABLE_LINUXDVB_NEUMO
/* Find mux by physical parameters only (freq + pol for DVB-S): a transponder
 * of the same stream - not a sub-mux, which shares its transponder's tuning,
 * and not another input stream (ISI) of it, nor one of another satellite.
 * Only DVB-S muxes get the parameters of a blind tune. The same carrier:
 * about the same symbol rate (+-25%), the two overlapping, and the same
 * transport stream when both are known - a narrow carrier next to it is
 * another mux. */
static dvb_mux_t *
dvb_network_find_mux_by_physical(dvb_network_t *ln, dvb_mux_conf_t *dmc,
                                 uint32_t onid, uint32_t tsid)
{
  mpegts_mux_t *mm;
  uint32_t deltaf = 4000; /* Same tolerance as find_mux */
  uint32_t sr = dmc->u.dmc_fe_qpsk.symbol_rate, sr2;

  if (dmc->dmc_fe_type != DVB_TYPE_S)
    return NULL;

  LIST_FOREACH(mm, &ln->mn_muxes, mm_network_link) {
    dvb_mux_t *lm = (dvb_mux_t*)mm;

    if (mpegts_mux_is_submux(mm)) continue;

    /* Must be same FE type */
    if (lm->lm_tuning.dmc_fe_type != dmc->dmc_fe_type) continue;

    if (lm->lm_tuning.dmc_fe_stream_id != dmc->dmc_fe_stream_id) continue;

    /* Check frequency with tolerance */
    if (deltaU32(lm->lm_tuning.dmc_fe_freq, dmc->dmc_fe_freq) > deltaf) continue;

    if (lm->lm_tuning.u.dmc_fe_qpsk.polarisation != dmc->u.dmc_fe_qpsk.polarisation) continue;

    if (dvb_network_check_orbital_pos(lm->lm_tuning.u.dmc_fe_qpsk.orbital_pos,
                                      dmc->u.dmc_fe_qpsk.orbital_pos)) continue;

    /* another transport stream */
    if ((onid != MPEGTS_ONID_NONE && mm->mm_onid != MPEGTS_ONID_NONE && mm->mm_onid != onid) ||
        (tsid != MPEGTS_TSID_NONE && mm->mm_tsid != MPEGTS_TSID_NONE && mm->mm_tsid != tsid))
      continue;

    /* another carrier */
    sr2 = lm->lm_tuning.u.dmc_fe_qpsk.symbol_rate;
    if (sr && sr2 &&
        (sr2 < sr - sr / 4 || sr2 > sr + sr / 4 ||
         !dvb_network_sat_overlap(&lm->lm_tuning, dmc)))
      continue;

    return lm;
  }
  return NULL;
}
#endif

dvb_mux_t *
dvb_network_find_mux
  ( dvb_network_t *ln, dvb_mux_conf_t *dmc, uint32_t onid, uint32_t tsid, int check, int approx_match )
{
  int deltaf, deltar;
  mpegts_mux_t *mm, *mm_alt = NULL;

  LIST_FOREACH(mm, &ln->mn_muxes, mm_network_link) {

    if (check && mm->mm_enabled != MM_ENABLE) continue;

    /* a sub-mux has the tuning of its parent: only an input stream of a
     * transponder is found by its tuning (its own stream id) */
    if (mpegts_mux_is_submux(mm) && mpegts_submux_isi(mm) < 0) continue;

    deltaf = 2000; // 2K/MHz
    deltar = 1000;
    dvb_mux_t *lm = (dvb_mux_t*)mm;

    /* Same FE type - this REALLY should match! */
    if (lm->lm_tuning.dmc_fe_type != dmc->dmc_fe_type) continue;

    /* Also, the system type should match (DVB-S/DVB-S2) */
    if (!approx_match && (lm->lm_tuning.dmc_fe_delsys != dmc->dmc_fe_delsys)) continue;

    /* if ONID/TSID are a perfect match (and this is DVB-S, allow greater deltaf) */
    if (lm->lm_tuning.dmc_fe_type == DVB_TYPE_S) {
      deltar = 7000;
      if (onid != MPEGTS_ONID_NONE && tsid != MPEGTS_TSID_NONE) {
        deltaf = 16000; // This is slightly crazy, but I have seen 10MHz changes in freq
                        // and remember the ONID and TSID must agree
      } else {
        /* the freq. changes for lower symbol rates might be smaller */
        deltaf = 4000;
        if (dmc->u.dmc_fe_qpsk.symbol_rate < 10000000)
          deltaf = 2900;
        if (dmc->u.dmc_fe_qpsk.symbol_rate < 5000000)
          deltaf = 1900;
      }
    }

    /* Reject if not same frequency (some tolerance due to changes and diff in NIT) */
    if (deltaU32(lm->lm_tuning.dmc_fe_freq, dmc->dmc_fe_freq) > deltaf) continue;

    /* Reject if not same symbol rate (some tolerance due to changes and diff in NIT) */
    if (dvb_network_check_symbol_rate(lm, dmc, deltar)) continue;

    /* Reject if not same polarisation */
    if (lm->lm_tuning.u.dmc_fe_qpsk.polarisation != dmc->u.dmc_fe_qpsk.polarisation) continue;

    /* DVB-S extra checks */
    if (!approx_match && (lm->lm_tuning.dmc_fe_type == DVB_TYPE_S)) {

      /* Same modulation */
      if (!dvb_modulation_is_none_or_auto(lm->lm_tuning.dmc_fe_modulation) &&
          !dvb_modulation_is_none_or_auto(dmc->dmc_fe_modulation) &&
          lm->lm_tuning.dmc_fe_modulation != dmc->dmc_fe_modulation) continue;

      /* Same FEC */
      if (lm->lm_tuning.u.dmc_fe_qpsk.fec_inner != dmc->u.dmc_fe_qpsk.fec_inner) continue;
    }

    /* Same orbital position, also when looking for a changed mux: a NIT may
     * describe the transport stream on another satellite */
    if (lm->lm_tuning.dmc_fe_type == DVB_TYPE_S &&
        dvb_network_check_orbital_pos(lm->lm_tuning.u.dmc_fe_qpsk.orbital_pos,
                                      dmc->u.dmc_fe_qpsk.orbital_pos)) continue;

    /* Same PLP/ISI */
    if (lm->lm_tuning.dmc_fe_stream_id != dmc->dmc_fe_stream_id) continue;

    mm_alt = mm;

    /* Reject if not same ID */
    if (onid != MPEGTS_ONID_NONE && mm->mm_onid != MPEGTS_ONID_NONE && mm->mm_onid != onid) continue;
    if (tsid != MPEGTS_TSID_NONE && mm->mm_tsid != MPEGTS_TSID_NONE && mm->mm_tsid != tsid) continue;

    break;
  }
  if (!mm && onid != MPEGTS_ONID_NONE && tsid != MPEGTS_TSID_NONE) {
    /* use the mux with closest parameters */
    /* unfortunately, the onid and tsid might DIFFER */
    /* in the NIT table information and real mux feed */
    mm = mm_alt;
  }
  return (dvb_mux_t *)mm;
}

#if ENABLE_DECAP
/*
 * The input streams of a multistream transponder: sub-muxes of it
 * ("bbf-ts stream=<n>"), out of its BBFrames or tuned directly
 */

/*
 * The mux at the top that the entry of an input stream means: its
 * transponder (stream_id: none), or a mux made for the stream before, at
 * the top with its stream id. What is found here is written to - the
 * transponder is tuned anew from the entry, the mux becomes its sub-mux -,
 * so not by the search for any mux (dvb_network_find_mux takes the first
 * within 2 to 16 MHz and 7 kS/s, a neighbour carrier too, and falls back to
 * one of another transport stream): the same satellite and side of the LNB
 * (a carrier a blindscan tuned is H or V, also when the NIT calls it L or R:
 * dvb_network_find_mux_trusted), that stream id, the same carrier - the
 * frequency of the entry on the
 * carrier of the mux, or the mux on the carrier of the transponder tp when
 * that is known -, and no other ids than the entry tells (one of them not
 * known fits). Of several the nearest.
 */
static dvb_mux_t *
dvb_network_isi_find
  ( dvb_network_t *ln, const dvb_mux_conf_t *dmc, int stream_id,
    uint32_t onid, uint32_t tsid, const dvb_mux_t *tp )
{
  mpegts_mux_t *mm;
  dvb_mux_t *lm, *best = NULL;
  uint32_t d, bestd = 0;

  LIST_FOREACH(mm, &ln->mn_muxes, mm_network_link) {
    if (mpegts_mux_is_submux(mm) || !idnode_is_instance(&mm->mm_id, &dvb_mux_dvbs_class))
      continue;
    lm = (dvb_mux_t *)mm;
    if (lm->lm_tuning.dmc_fe_type != DVB_TYPE_S ||
        lm->lm_tuning.dmc_fe_stream_id != stream_id ||
        !dvb_polarisation_same_side(lm->lm_tuning.u.dmc_fe_qpsk.polarisation,
                                    dmc->u.dmc_fe_qpsk.polarisation) ||
        dvb_network_check_orbital_pos(lm->lm_tuning.u.dmc_fe_qpsk.orbital_pos,
                                      dmc->u.dmc_fe_qpsk.orbital_pos))
      continue;
    if (tp ? !dvb_network_on_carrier(&tp->lm_tuning, lm->lm_tuning.dmc_fe_freq)
           : !dvb_network_on_carrier(&lm->lm_tuning, dmc->dmc_fe_freq))
      continue;
    if (onid != MPEGTS_ONID_NONE && mm->mm_onid != MPEGTS_ONID_NONE && mm->mm_onid != onid)
      continue;
    if (tsid != MPEGTS_TSID_NONE && mm->mm_tsid != MPEGTS_TSID_NONE && mm->mm_tsid != tsid)
      continue;
    d = deltaU32(lm->lm_tuning.dmc_fe_freq, dmc->dmc_fe_freq);
    if (best == NULL || d < bestd) {
      best = lm;
      bestd = d;
    }
  }
  return best;
}

/* the transponder of an input stream (its tuning, no stream id): found again
 * (the mux without a stream id on that carrier - the streams of a
 * transponder may tell other FEC), or made with no ids, it has no TS of its
 * own; tuned for its BBFrames where a tuner of the network gives them. At
 * the load the network has no tuners yet: that is decided when they are
 * there (dvb_network_isi_tuners_known) */
static mpegts_mux_t *
dvb_network_isi_transponder ( dvb_network_t *ln, const dvb_mux_conf_t *dmc, int create )
{
  dvb_mux_conf_t tdmc = *dmc;
  dvb_mux_t *lm;
  char buf[128];

  tdmc.dmc_fe_stream_id = DVB_NO_STREAM_ID_FILTER;
  lm = dvb_network_isi_find(ln, dmc, DVB_NO_STREAM_ID_FILTER, MPEGTS_ONID_NONE,
                            MPEGTS_TSID_NONE, NULL);
  if (lm || !create)
    return (mpegts_mux_t *)lm;
  lm = dvb_mux_create0(ln, MPEGTS_ONID_NONE, MPEGTS_TSID_NONE, &tdmc, NULL, NULL);
  if (lm == NULL)
    return NULL;
  lm->lm_frames = mpegts_submux_network_frames((mpegts_network_t *)ln);
  lm->lm_frames_undecided = LIST_EMPTY(&ln->mn_inputs);
  mpegts_mux_post_create((mpegts_mux_t *)lm);
  idnode_changed(&lm->mm_id);
  dvb_mux_conf_str(&lm->lm_tuning, buf, sizeof(buf));
  tvhinfo(LS_MPEGTS, "%s - multistream transponder %s added%s", ln->mn_network_name ?: "",
          buf, lm->lm_frames ? " (BBFrames)" : "");
  return (mpegts_mux_t *)lm;
}

/* mm is a transponder of input streams, with no TS of its own: a DVB-S mux
 * at the top without a stream id, tuned for its BBFrames or with an input
 * stream as its sub-mux */
int
dvb_network_isi_is_transponder ( mpegts_mux_t *mm )
{
  const dvb_mux_t *lm = (dvb_mux_t *)mm;
  mpegts_mux_t *sub;

  if (mpegts_mux_is_submux(mm) || !idnode_is_instance(&mm->mm_id, &dvb_mux_dvbs_class) ||
      lm->lm_tuning.dmc_fe_stream_id != DVB_NO_STREAM_ID_FILTER)
    return 0;
  if (lm->lm_frames)
    return 1;
  MPEGTS_SUBMUX_FOREACH(sub, mm)
    if (mpegts_submux_isi(sub) >= 0)
      return 1;
  return 0;
}

/* the tuners are there (the end of the start): a transponder made at the
 * load is tuned for its BBFrames now where a tuner of its network gives
 * them, as one made later is at once */
void
dvb_network_isi_tuners_known ( void )
{
  mpegts_network_t *mn;
  mpegts_mux_t *mm;
  dvb_mux_t *lm;

  lock_assert(&global_lock);
  LIST_FOREACH(mn, &mpegts_network_all, mn_global_link) {
    if (!idnode_is_instance(&mn->mn_id, &dvb_network_dvbs_class))
      continue;
    LIST_FOREACH(mm, &mn->mn_muxes, mm_network_link) {
      lm = (dvb_mux_t *)mm;
      if (!lm->lm_frames_undecided)
        continue;
      lm->lm_frames_undecided = 0;
      if (lm->lm_frames || !mpegts_submux_network_frames(mn))
        continue;
      lm->lm_frames = 1;
      idnode_changed(&mm->mm_id);
      tvhinfo(LS_MPEGTS, "%s - multistream transponder: tuned for its BBFrames", mm->mm_nicename);
    }
  }
}

/* a mux of an input stream made at the top, with its stream id: from now a
 * sub-mux of its transponder; its services stay */
static void
dvb_network_isi_adopt ( mpegts_mux_t *mm, mpegts_mux_t *tp )
{
  dvb_mux_t *lm = (dvb_mux_t *)mm;
  char ubuf[UUID_HEX_SIZE], chain[32], label[16];

  snprintf(chain, sizeof(chain), "bbf-ts stream=%d", lm->lm_tuning.dmc_fe_stream_id & 0xff);
  free(mm->mm_sub_parent);
  mm->mm_sub_parent = strdup(idnode_uuid_as_str(&tp->mm_id, ubuf));
  free(mm->mm_sub_chain);
  mm->mm_sub_chain = strdup(chain);
  free(mm->mm_sub_label);
  snprintf(label, sizeof(label), "ISI %d", lm->lm_tuning.dmc_fe_stream_id & 0xff);
  mm->mm_sub_label = strdup(label);
  lm->lm_tuning.dmc_fe_stream_id &= 0xff;
  lm->lm_frames = 0;
  mpegts_mux_update_names(mm);
  idnode_changed(&mm->mm_id);
  tvhinfo(LS_MPEGTS, "%s - a sub-mux of its transponder %s now (\"%s\")",
          mm->mm_nicename, tp->mm_nicename, chain);
}

/* what a NIT entry changed at a transponder of input streams (ISI_RETUNE_...)
 * goes on to the muxes in it, which have their own copy of its tuning:
 * an input stream is tuned with it by a tuner that selects the stream, the
 * name of every sub-mux starts with it. Only what changed, and not over
 * the tuning of an input stream a lock confirmed - that one keeps its own
 * (dvb_mux_isi_own_tuning), and so does what is in it */
static void
dvb_network_isi_retune_below
  ( mpegts_mux_t *parent, const dvb_mux_conf_t *t, int changed, int depth )
{
  mpegts_mux_t *sub;
  dvb_mux_t *sl;

  if (depth >= 8)
    return;
  MPEGTS_SUBMUX_FOREACH(sub, parent) {
    if (!idnode_is_instance(&sub->mm_id, &dvb_mux_dvbs_class))
      continue;
    sl = (dvb_mux_t *)sub;
    if (mpegts_submux_isi(sub) >= 0 && dvb_mux_isi_own_tuning(sl))
      continue;
    dvb_mux_isi_take(&sl->lm_tuning, t, changed);
    idnode_changed(&sub->mm_id);
    dvb_network_isi_retune_below(sub, t, changed, depth + 1);
  }
}

/*
 * The tuning of a transponder of input streams from a NIT entry of one of
 * its streams, as the change branch of dvb_network_create_mux() takes it -
 * with "New + changed muxes" (or forced), from one origin a day, not over
 * what a lock confirmed - but only what belongs to the whole transponder:
 * the frequency, the symbol rate, the PLS, pilot and rolloff (the rolloff
 * with another change only, the NIT tables may ping-pong it). FEC and
 * modulation are each stream's own (VCM, ACM) and stay. The muxes in the
 * transponder get what changed (dvb_network_isi_retune_below), and are
 * named anew
 */
static void
dvb_network_isi_retune ( dvb_network_t *ln, mpegts_mux_t *tp,
                         const dvb_mux_conf_t *dmc, void *origin, int force )
{
  dvb_mux_t *lm = (dvb_mux_t *)tp;
  dvb_mux_conf_t t = lm->lm_tuning;
  char buf[128];
  uint32_t pls;
  int changed = 0;

  if (ln->mn_autodiscovery != MN_DISCOVERY_CHANGE && !force)
    return;
  if (tp->mm_dmc_origin_expire > mclk() && tp->mm_dmc_origin && tp->mm_dmc_origin != origin)
    return;
  if (!dvb_mux_tuning_trusted(lm)) {
    if (dmc->dmc_fe_freq && dmc->dmc_fe_freq != t.dmc_fe_freq) {
      t.dmc_fe_freq = dmc->dmc_fe_freq;
      changed |= ISI_RETUNE_FREQ;
    }
    /* (the symbol rate a blind tune measures wins, as for any mux) */
#if ENABLE_LINUXDVB_NEUMO
    if (!(config.blindscan_update_mux && config.blindscan_mode >= 1))
#endif
    if (dmc->u.dmc_fe_qpsk.symbol_rate &&
        dmc->u.dmc_fe_qpsk.symbol_rate != t.u.dmc_fe_qpsk.symbol_rate) {
      t.u.dmc_fe_qpsk.symbol_rate = dmc->u.dmc_fe_qpsk.symbol_rate;
      changed |= ISI_RETUNE_RATE;
    }
    pls = dvb_sat_pls(dmc);
    if (pls != 0 && pls != dvb_sat_pls(&t)) {
      t.dmc_fe_pls_mode = DVB_PLS_GOLD;
      t.dmc_fe_pls_code = pls;
      changed |= ISI_RETUNE_PLS;
    }
  }
  if (dmc->dmc_fe_pilot != 0 && dmc->dmc_fe_pilot != 1 && dmc->dmc_fe_pilot != t.dmc_fe_pilot) {
    t.dmc_fe_pilot = dmc->dmc_fe_pilot;
    changed |= ISI_RETUNE_PILOT;
  }
  if (!changed)
    return;
  if (dmc->dmc_fe_rolloff != 0 && dmc->dmc_fe_rolloff != 1 &&
      dmc->dmc_fe_rolloff != t.dmc_fe_rolloff) {
    t.dmc_fe_rolloff = dmc->dmc_fe_rolloff;
    changed |= ISI_RETUNE_ROLLOFF;
  }
  dvb_mux_conf_str(&lm->lm_tuning, buf, sizeof(buf));
  tvhwarn(LS_MPEGTS, "multistream transponder %s changed from %s", tp->mm_nicename, buf);
  dvb_mux_conf_str(&t, buf, sizeof(buf));
  tvhwarn(LS_MPEGTS, "multistream transponder %s changed to   %s", tp->mm_nicename, buf);
  lm->lm_tuning = t;
  tp->mm_dmc_origin        = origin;
  tp->mm_dmc_origin_expire = mclk() + sec2mono(3600 * 24); /* one day */
  idnode_changed(&tp->mm_id);
  dvb_network_isi_retune_below(tp, &t, changed, 0);
  /* (the names start with the frequency) */
  if (changed & ISI_RETUNE_FREQ)
    mpegts_mux_update_names(tp);
}

mpegts_mux_t *
dvb_network_create_isi_mux
  ( mpegts_network_t *mn, void *origin, uint32_t onid, uint32_t tsid,
    dvb_mux_conf_t *dmc, int force, int ts, mpegts_mux_t **transponder )
{
  dvb_network_t *ln = (dvb_network_t *)mn;
  const int create = ln->mn_autodiscovery != MN_DISCOVERY_DISABLE || force;
  mpegts_mux_t *tp, *sub;
  dvb_mux_t *lm;
  char chain[32], label[16];

  if (transponder)
    *transponder = NULL;
  /* the transponders of this network only */
  if (dvb_fe_type_by_network_class(mn->mn_id.in_class) != dmc->dmc_fe_type ||
      dvb_network_check_orbital_pos(dvb_network_get_orbital_pos(mn),
                                    dmc->u.dmc_fe_qpsk.orbital_pos))
    return NULL;
  tp = dvb_network_isi_transponder(ln, dmc, create);
  if (tp) {
    dvb_network_pol_named((dvb_mux_t *)tp, dmc->u.dmc_fe_qpsk.polarisation, 0);
    dvb_network_isi_retune(ln, tp, dmc, origin, force);
  }
  if (transponder)
    *transponder = tp;
  if (tp == NULL || !ts)
    return NULL;
  snprintf(chain, sizeof(chain), "bbf-ts stream=%d", dmc->dmc_fe_stream_id);
  sub = mpegts_submux_find(tp, chain);
  /* (nothing new is added to a transponder that the user has disabled or
   * ignored) */
  if (sub || tp->mm_enabled != MM_ENABLE)
    return sub;
  /* one made before at the top, with its stream id */
  lm = dvb_network_isi_find(ln, dmc, dmc->dmc_fe_stream_id, onid, tsid, (dvb_mux_t *)tp);
  if (lm) {
    dvb_network_pol_named(lm, dmc->u.dmc_fe_qpsk.polarisation, 0);
    dvb_network_isi_adopt((mpegts_mux_t *)lm, tp);
    return (mpegts_mux_t *)lm;
  }
  if (create) {
    /* named as the probe names what it finds */
    snprintf(label, sizeof(label), "ISI %d", dmc->dmc_fe_stream_id);
    sub = mpegts_submux_create(tp, chain, label);
    if (sub)
      tvhinfo(LS_MPEGTS, "%s - input stream %d added (onid %04X tsid %04X)",
              tp->mm_nicename, dmc->dmc_fe_stream_id, onid, tsid);
  }
  return sub;
}

/* after the load: the input streams found by a probe get their stream id in
 * their tuning; muxes made at the top with a stream id become sub-muxes of
 * their transponder (made, when it is not there) */
static void
dvb_network_isi_load ( dvb_network_t *ln )
{
  mpegts_mux_t *mm, *tp;
  dvb_mux_t *lm;
  char chain[32];
  int isi;

  if (!idnode_is_instance(&ln->mn_id, &dvb_network_dvbs_class))
    return;
  LIST_FOREACH(mm, &ln->mn_muxes, mm_network_link) {
    lm = (dvb_mux_t *)mm;
    if ((isi = mpegts_submux_isi(mm)) >= 0 && lm->lm_tuning.dmc_fe_stream_id != isi) {
      lm->lm_tuning.dmc_fe_stream_id = isi;
      idnode_changed(&mm->mm_id);
    }
  }
  LIST_FOREACH(mm, &ln->mn_muxes, mm_network_link) {
    lm = (dvb_mux_t *)mm;
    if (mpegts_mux_is_submux(mm) || lm->lm_tuning.dmc_fe_type != DVB_TYPE_S ||
        lm->lm_tuning.dmc_fe_stream_id == DVB_NO_STREAM_ID_FILTER)
      continue;
    tp = dvb_network_isi_transponder(ln, &lm->lm_tuning, 1);
    if (tp == NULL || tp == mm)
      continue;
    snprintf(chain, sizeof(chain), "bbf-ts stream=%d", lm->lm_tuning.dmc_fe_stream_id & 0xff);
    if (mpegts_submux_find(tp, chain))
      tvhwarn(LS_MPEGTS, "%s - its transponder %s has the input stream already (\"%s\"), "
              "it stays at the top", mm->mm_nicename, tp->mm_nicename, chain);
    else
      dvb_network_isi_adopt(mm, tp);
  }
}
#endif

/*
 * The satellite mux of the transport stream onid/tsid whose carrier lies on
 * the one described by dmc: the same polarisation, input stream and PLS
 * (compared as gold code: root 1 and gold 0 are the same sequence), and
 * the frequencies closer than half the sum of both symbol rates, so that
 * the main lobes of the two carriers overlap. Two carriers cannot
 * share their frequencies: an entry like this is the same transponder with
 * other parameters (some satellites carry several NITs that do not agree),
 * not another transponder. Another transport stream there (a feed in a
 * slot that changes hands) is left to the scan.
 * Only a mux that works with its parameters: enabled, its last scan OK -
 * else the first description seen would win, also a wrong one that never
 * worked. With ignored a mux set to ignore (such another description).
 */
static dvb_mux_t *
dvb_network_find_overlap
  ( dvb_network_t *ln, const dvb_mux_conf_t *dmc, uint32_t onid, uint32_t tsid,
    int ignored )
{
  mpegts_mux_t *mm;
  const dvb_mux_conf_t *c;
  uint32_t pls;

  if (dmc->dmc_fe_type != DVB_TYPE_S ||
      onid == MPEGTS_ONID_NONE || tsid == MPEGTS_TSID_NONE)
    return NULL;
  pls = dvb_sat_pls(dmc);
  LIST_FOREACH(mm, &ln->mn_muxes, mm_network_link) {
    if (mm->mm_onid != onid || mm->mm_tsid != tsid) continue;
    if (ignored ? mm->mm_enabled != MM_IGNORE :
                  (mm->mm_enabled != MM_ENABLE || !MM_SCAN_CHECK_OK(mm))) continue;
    c = &((dvb_mux_t *)mm)->lm_tuning;
    if (c->dmc_fe_type != DVB_TYPE_S ||
        c->u.dmc_fe_qpsk.polarisation != dmc->u.dmc_fe_qpsk.polarisation ||
        c->dmc_fe_stream_id != dmc->dmc_fe_stream_id ||
        dvb_sat_pls(c) != pls)
      continue;
    if (dvb_network_sat_overlap(c, dmc))
      return (dvb_mux_t *)mm;
  }
  return NULL;
}

/*
 * A mux whose scan failed: the NIT may describe its transport stream with
 * other parameters too, added as ignored while this one worked
 * (dvb_network_create_mux) - that description may be the right one now.
 * It is not enabled by itself (a scan fails in a rain fade too, and the
 * user may have set a mux to ignore): a notice says so.
 */
void
dvb_network_scan_failed ( mpegts_mux_t *mm )
{
  dvb_mux_t *lm, *other;
  char buf1[128], buf2[128];

  if (!idnode_is_instance(&mm->mm_network->mn_id, &dvb_network_class))
    return;
  lm = (dvb_mux_t *)mm;
  other = dvb_network_find_overlap((dvb_network_t *)mm->mm_network, &lm->lm_tuning,
                                   mm->mm_onid, mm->mm_tsid, 1);
  if (other == NULL)
    return;
  dvb_mux_conf_str(&lm->lm_tuning, buf1, sizeof(buf1));
  dvb_mux_conf_str(&other->lm_tuning, buf2, sizeof(buf2));
  tvhnotice(LS_MPEGTS, "%s (%s) failed its scan; the NIT describes it also as %s, "
            "set to ignore (%s): enable that mux to try it",
            mm->mm_nicename, buf1, buf2, other->mm_nicename);
}

static htsmsg_t *
dvb_network_config_save ( mpegts_network_t *mn, char *filename, size_t fsize )
{
  htsmsg_t *c = htsmsg_create_map();
  char ubuf[UUID_HEX_SIZE];
  idnode_save(&mn->mn_id, c);
  htsmsg_add_str(c, "class", mn->mn_id.in_class->ic_class);
  if (filename)
    snprintf(filename, fsize, "input/dvb/networks/%s/config",
             idnode_uuid_as_str(&mn->mn_id, ubuf));
  return c;
}

const idclass_t *
dvb_network_mux_class
  ( mpegts_network_t *mn )
{
  if (idnode_is_instance(&mn->mn_id, &dvb_network_dvbt_class))
    return &dvb_mux_dvbt_class;
  if (idnode_is_instance(&mn->mn_id, &dvb_network_dvbc_class))
    return &dvb_mux_dvbc_class;
  if (idnode_is_instance(&mn->mn_id, &dvb_network_dvbs_class))
    return &dvb_mux_dvbs_class;
  if (idnode_is_instance(&mn->mn_id, &dvb_network_atsc_t_class))
    return &dvb_mux_atsc_t_class;
  if (idnode_is_instance(&mn->mn_id, &dvb_network_atsc_c_class))
    return &dvb_mux_atsc_c_class;
  if (idnode_is_instance(&mn->mn_id, &dvb_network_isdb_t_class))
    return &dvb_mux_isdb_t_class;
  if (idnode_is_instance(&mn->mn_id, &dvb_network_cablecard_class))
    return &dvb_mux_cablecard_class;
  if (idnode_is_instance(&mn->mn_id, &dvb_network_isdb_c_class))
    return &dvb_mux_isdb_c_class;
  if (idnode_is_instance(&mn->mn_id, &dvb_network_isdb_s_class))
    return &dvb_mux_isdb_s_class;
  if (idnode_is_instance(&mn->mn_id, &dvb_network_dtmb_class))
    return &dvb_mux_dtmb_class;
  if (idnode_is_instance(&mn->mn_id, &dvb_network_dab_class))
    return &dvb_mux_dab_class;
  if (idnode_is_instance(&mn->mn_id, &dvb_network_sdr_class))
    return &dvb_mux_sdr_class;
  return NULL;
}

#define CBIT_ORBITAL_POS        (1<<0)
#define CBIT_POLARISATION       (1<<1)
#define CBIT_FREQ               (1<<2)
#define CBIT_RATE               (1<<3)
#define CBIT_RATE_HP            (1<<4)
#define CBIT_RATE_LP            (1<<5)
#define CBIT_MODULATION         (1<<6)
#define CBIT_INVERSION          (1<<7)
#define CBIT_ROLLOFF            (1<<8)
#define CBIT_PILOT              (1<<9)
#define CBIT_STREAM_ID          (1<<10)
#define CBIT_BANDWIDTH          (1<<11)
#define CBIT_TRANS_MODE         (1<<12)
#define CBIT_GUARD              (1<<13)
#define CBIT_HIERARCHY          (1<<14)
#define CBIT_PLS_MODE           (1<<15)
#define CBIT_PLS_CODE           (1<<16)
#define CBIT_FEC_INNER          (1<<17)

/* the mux dvb_network_create_mux() takes for dmc as it is there, or NULL
 * when it would make one: for a caller that has to know whether the mux it
 * gets is a new one (the SAT>IP server deletes those at the end) */
dvb_mux_t *
dvb_network_find_mux_existing ( dvb_network_t *ln, dvb_mux_conf_t *dmc )
{
  dvb_mux_t *lm;

  lm = dvb_network_find_mux(ln, dmc, MPEGTS_ONID_NONE, MPEGTS_TSID_NONE, 0,
                            ln->mn_autodiscovery == MN_DISCOVERY_CHANGE);
  if (!lm)
    lm = dvb_network_find_mux_trusted(ln, dmc);
#if ENABLE_LINUXDVB_NEUMO
  if (!lm && config.blindscan_update_mux && config.blindscan_mode >= 1)
    lm = dvb_network_find_mux_by_physical(ln, dmc, MPEGTS_ONID_NONE, MPEGTS_TSID_NONE);
#endif
  return lm;
}

static mpegts_mux_t *
dvb_network_create_mux
  ( mpegts_network_t *mn, void *origin, uint32_t onid, uint32_t tsid,
    void *p, int force )
{
  int save = 0, satpos;
  dvb_mux_t *mm;
  dvb_network_t *ln;
  dvb_mux_conf_t *dmc = p;
  const idclass_t *cls = dvb_network_mux_class(mn);

  /* when forced - try to look also to another DVB-S networks */
  if (force && cls == &dvb_mux_dvbs_class && dmc->dmc_fe_type == DVB_TYPE_S &&
      dmc->u.dmc_fe_qpsk.orbital_pos != INT_MAX) {
    satpos = dvb_network_get_orbital_pos(mn);
    if (dvb_network_check_orbital_pos(satpos, dmc->u.dmc_fe_qpsk.orbital_pos)) {
      LIST_FOREACH(mn, &mpegts_network_all, mn_global_link) {
        if (!idnode_is_instance(&mn->mn_id, &dvb_network_dvbs_class)) continue;
        satpos = dvb_network_get_orbital_pos(mn);
        if (satpos == INT_MAX) continue;
        if (!dvb_network_check_orbital_pos(satpos, dmc->u.dmc_fe_qpsk.orbital_pos))
          break;
      }
      if (mn == NULL)
        return NULL;
    }
  }

  ln = (dvb_network_t*)mn;
  mm = dvb_network_find_mux(ln, dmc, onid, tsid, 0, (ln->mn_autodiscovery == MN_DISCOVERY_CHANGE));
  /* a carrier whose tuning a lock confirmed: the NIT entry is its mux, not
   * a new one with the NIT's (maybe outdated) parameters */
  if (!mm) {
    mm = dvb_network_find_mux_trusted(ln, dmc);
    /* the entry tells another transport stream than the mux has: it is
     * outdated - ignored, its ids and parameters do not go into the mux
     * (nor a new mux for it) */
    if (mm && ((onid != MPEGTS_ONID_NONE && mm->mm_onid != MPEGTS_ONID_NONE && onid != mm->mm_onid) ||
               (tsid != MPEGTS_TSID_NONE && mm->mm_tsid != MPEGTS_TSID_NONE && tsid != mm->mm_tsid))) {
      tvhdebug(LS_MPEGTS, "%s - its tuning is confirmed, a NIT entry for it with onid %04X tsid %04X "
               "(it has %04X %04X) is ignored", mm->mm_nicename, onid, tsid, mm->mm_onid, mm->mm_tsid);
      return NULL;
    }
    /* found by the side of the LNB, the polarisation named as the NIT
     * names it: the network gets no second mux of the carrier */
    if (mm)
      dvb_network_pol_named(mm, dmc->u.dmc_fe_qpsk.polarisation, 0);
  }
  if (!mm && (ln->mn_autodiscovery != MN_DISCOVERY_DISABLE || force)) {
#if ENABLE_LINUXDVB_NEUMO
    /* Check if mux with same physical parameters exists */
    /* Only skip if blindscan is updating mux params (which causes NIT mismatch) */
    if (config.blindscan_update_mux && config.blindscan_mode >= 1) {
      dvb_mux_t *physical_match = dvb_network_find_mux_by_physical(ln, dmc, onid, tsid);
      if (physical_match) {
        /* Mux exists with same freq/pol but different tuning params */
        /* Don't create duplicate - return the existing match */
        mm = physical_match;
        goto noop;
      }
    }
#endif
    save |= dvb_fe_type_by_network_class(ln->mn_id.in_class) == dmc->dmc_fe_type;
    if (save && dmc->dmc_fe_type == DVB_TYPE_S) {
      satpos = dvb_network_get_orbital_pos(mn);
      /* do not allow to mix satellite positions */
      if (dvb_network_check_orbital_pos(satpos, dmc->u.dmc_fe_qpsk.orbital_pos))
        save = 0;
    }
    if (save) {
      dvb_mux_t *same = force ? NULL : dvb_network_find_overlap(ln, dmc, onid, tsid, 0);
      mm = dvb_mux_create0(ln, onid, tsid, dmc, NULL, NULL);
      if (mm && same) {
        /* another description of a transponder we have: kept, so that this
         * NIT entry does not come back as a new mux, but not tuned */
        char buf1[128], buf2[128];
        mm->mm_enabled = MM_IGNORE;
        dvb_mux_conf_str(dmc, buf1, sizeof(buf1));
        dvb_mux_conf_str(&same->lm_tuning, buf2, sizeof(buf2));
        tvhinfo(LS_MPEGTS, "the NIT describes %s (%s) as %s, added as ignored",
                same->mm_nicename, buf2, buf1);
      }
      mpegts_mux_post_create((mpegts_mux_t *)mm);
      if (tvhtrace_enabled()) {
        char buf[128];
        dvb_mux_conf_str(&((dvb_mux_t *)mm)->lm_tuning, buf, sizeof(buf));
        tvhtrace(LS_MPEGTS, "mux %p %s onid %i tsid %i added to network %s (autodiscovery)",
                 mm, buf, onid, tsid, mm->mm_network->mn_network_name);
      }
    }
  } else if (mm) {
    char buf[128];
    dvb_mux_conf_t tuning_new, tuning_old;
    dvb_mux_t *lm = (dvb_mux_t*)mm;
    int change = (ln->mn_autodiscovery == MN_DISCOVERY_CHANGE) || force;
    int trusted, read;
    uint32_t pls;
    /* the nit tables may be inconsistent (like rolloff ping-pong) */
    /* accept information only from one origin mux */
    if (mm->mm_dmc_origin_expire > mclk() && mm->mm_dmc_origin && mm->mm_dmc_origin != origin)
      goto noop;
    #define COMPARE(x, cbit) ({ \
      int xr = dmc->x != lm->lm_tuning.x; \
      if (xr) { \
        tvhtrace(LS_MPEGTS, "create mux dmc->" #x " (%li) != lm->lm_tuning." #x \
                 " (%li)", (long)dmc->x, (long)tuning_new.x); \
        tuning_new.x = dmc->x; \
      } xr ? cbit : 0; })
    #define COMPAREN(x, cbit) ({ \
      int xr = dmc->x != 0 && dmc->x != 1 && dmc->x != tuning_new.x; \
      if (xr) { \
        tvhtrace(LS_MPEGTS, "create mux dmc->" #x " (%li) != lm->lm_tuning." #x \
                 " (%li)", (long)dmc->x, (long)tuning_new.x); \
        tuning_new.x = dmc->x; \
      } xr ? cbit : 0; })
    #define COMPAREN0(x, cbit) ({ \
      int xr = dmc->x != 1 && dmc->x != tuning_new.x; \
      if (xr) { \
        tvhtrace(LS_MPEGTS, "create mux dmc->" #x " (%li) != lm->lm_tuning." #x \
                 " (%li)", (long)dmc->x, (long)tuning_new.x); \
        tuning_new.x = dmc->x; \
      } xr ? cbit : 0; })
    tuning_new = tuning_old = lm->lm_tuning;
    /* Always save the orbital position */
    if (dmc->dmc_fe_type == DVB_TYPE_S) {
      if (dmc->u.dmc_fe_qpsk.orbital_pos == INT_MAX ||
          dvb_network_check_orbital_pos(tuning_new.u.dmc_fe_qpsk.orbital_pos,
                                        dmc->u.dmc_fe_qpsk.orbital_pos)) {
        save |= COMPARE(u.dmc_fe_qpsk.orbital_pos, CBIT_ORBITAL_POS);
        tuning_new.u.dmc_fe_qpsk.orbital_pos = dmc->u.dmc_fe_qpsk.orbital_pos;
      }
    }
    /* Do not change anything else without autodiscovery flag */
    if (!ln->mn_autodiscovery)
      goto save;
    /* parameters a lock confirmed: the NIT may be outdated, it does not
     * change them - nor FEC and modulation the demodulator reported */
    trusted = dvb_mux_tuning_trusted(lm);
    read = trusted && lm->lm_tuning_ok_src >= DVB_MUX_TUNING_READ;
    /* Handle big diffs that have been allowed through for DVB-S */
    if (!trusted && deltaU32(dmc->dmc_fe_freq, tuning_new.dmc_fe_freq) > 4000) {
      tuning_new.dmc_fe_freq = dmc->dmc_fe_freq;
      save |= CBIT_FREQ;
    }
    if (!read)
      save |= COMPAREN(dmc_fe_modulation, CBIT_MODULATION);
    save |= COMPAREN(dmc_fe_inversion, CBIT_INVERSION);
    save |= COMPAREN(dmc_fe_rolloff, CBIT_ROLLOFF);
    save |= COMPAREN(dmc_fe_pilot, CBIT_PILOT);
    switch (dmc->dmc_fe_type) {
    case DVB_TYPE_T:
    case DVB_TYPE_DTMB:
      save |= COMPARE(dmc_fe_stream_id, CBIT_STREAM_ID);
      save |= COMPAREN(u.dmc_fe_ofdm.bandwidth, CBIT_BANDWIDTH);
      save |= COMPAREN(u.dmc_fe_ofdm.hierarchy_information, CBIT_HIERARCHY);
      save |= COMPAREN(u.dmc_fe_ofdm.code_rate_HP, CBIT_RATE_HP);
      save |= COMPAREN0(u.dmc_fe_ofdm.code_rate_LP, CBIT_RATE_LP);
      save |= COMPAREN(u.dmc_fe_ofdm.transmission_mode, CBIT_TRANS_MODE);
      save |= COMPAREN(u.dmc_fe_ofdm.guard_interval, CBIT_GUARD);
      break;
    case DVB_TYPE_S:
      /* (H is the same side of the LNB as L, and V as R: a confirmed tuning
       * is not renamed by an entry that differs in that alone, only from
       * linear to circular, dvb_network_pol_named) */
      if (!trusted || !dvb_polarisation_same_side(dmc->u.dmc_fe_qpsk.polarisation,
                                                  tuning_new.u.dmc_fe_qpsk.polarisation))
        save |= COMPARE(u.dmc_fe_qpsk.polarisation, CBIT_POLARISATION);
      /* with "update mux from blindscan" the symbol rate measured by the
       * blind tune wins over the nominal one of the NIT (no flapping) -
       * where blind tunes measure it (Neumo driver, blind scan on) */
#if ENABLE_LINUXDVB_NEUMO
      if (!trusted && !(config.blindscan_update_mux && config.blindscan_mode >= 1))
#else
      if (!trusted)
#endif
        save |= COMPARE(u.dmc_fe_qpsk.symbol_rate, CBIT_RATE);
      if (!trusted) {
        save |= COMPARE(dmc_fe_stream_id, CBIT_STREAM_ID);
        /* the scrambling as one: a root code is a gold code told another
         * way. A gold code the entry tells (0 is the default, also of an
         * entry without one) replaces mode and code together */
        pls = dvb_sat_pls(dmc);
        if (pls != 0 && pls != dvb_sat_pls(&tuning_new)) {
          tvhtrace(LS_MPEGTS, "create mux gold code %u != lm->lm_tuning gold code %u",
                   pls, dvb_sat_pls(&tuning_new));
          if (tuning_new.dmc_fe_pls_mode != DVB_PLS_GOLD)
            save |= CBIT_PLS_MODE;
          tuning_new.dmc_fe_pls_mode = DVB_PLS_GOLD;
          tuning_new.dmc_fe_pls_code = pls;
          save |= CBIT_PLS_CODE;
        }
      }
      if (!read)
        save |= COMPAREN(u.dmc_fe_qpsk.fec_inner, CBIT_FEC_INNER);
      break;
    case DVB_TYPE_C:
    case DVB_TYPE_ATSC_C:
      save |= COMPARE(u.dmc_fe_qam.symbol_rate, CBIT_RATE);
      save |= COMPAREN(u.dmc_fe_qam.fec_inner, CBIT_FEC_INNER);
      break;
    case DVB_TYPE_ATSC_T:
      break;
    default:
      abort();
    }
    #undef COMPARE
    #undef COMPAREN
    /* ignore rolloff only changes (don't save) */
    save &= ~CBIT_ROLLOFF;
    if (save) {
      char muxname[128];
      mpegts_mux_nice_name((mpegts_mux_t *)mm, muxname, sizeof(muxname));
      dvb_mux_conf_str(&tuning_old, buf, sizeof(buf));
      tvhlog(change ? LOG_WARNING : LOG_NOTICE, LS_MPEGTS,
             "mux %s%s %s (%08x)", muxname,
             change ? " changed from" : " old params", buf, save);
      dvb_mux_conf_str(&tuning_new, buf, sizeof(buf));
      tvhlog(change ? LOG_WARNING : LOG_NOTICE, LS_MPEGTS,
             "mux %s%s %s (%08x)", muxname,
             change ? " changed to  " : " new params", buf, save);
      if (!change) save = 0;
    }
    if (save) lm->lm_tuning = tuning_new;
  }
save:
  if (mm && save) {
    mm->mm_dmc_origin        = origin;
    mm->mm_dmc_origin_expire = mclk() + sec2mono(3600 * 24); /* one day */
    idnode_changed(&mm->mm_id);
  }
noop:
  return (mpegts_mux_t *)mm;
}

static mpegts_service_t *
dvb_network_create_service
  ( mpegts_mux_t *mm, uint16_t sid, uint16_t pmt_pid )
{
  dvb_mux_t *lm = (dvb_mux_t *)mm;
  mpegts_service_t *s;

  s = mpegts_service_create1(NULL, mm, sid, pmt_pid, NULL);

  /* Set service values from mux if CableCARD */
  if (lm->lm_tuning.dmc_fe_type == DVB_TYPE_CABLECARD) {
    mpegts_network_t *ln = mm->mm_network;
    if (!s->s_dvb_provider && lm->mm_provider_network_name)
      s->s_dvb_provider = strdup(lm->mm_provider_network_name);
    if (!s->s_dvb_provider && ln->mn_provider_network_name)
      s->s_dvb_provider = tvh_strdup(ln->mn_provider_network_name);
    if (!s->s_dvb_channel_num)
      s->s_dvb_channel_num = lm->lm_tuning.u.dmc_fe_cablecard.vchannel;
    if (!s->s_dvb_svcname && lm->lm_tuning.u.dmc_fe_cablecard.name)
      s->s_dvb_svcname = tvh_strdup(lm->lm_tuning.u.dmc_fe_cablecard.name);
  }

  return s;
}

/* **************************************************************************
 * SDR networks: the windows of the spectrum a radio is tuned to
 * *************************************************************************/

#if ENABLE_SDR
/* A radio delivers two megahertz at once. The bands are gone through in
 * windows 1.6 MHz apart (the edges of a window are left out), and a carrier
 * is received in the window of that grid it lies in - so the carriers a scan
 * found in one window are received together. A DAB block is received in the
 * middle of its window. */
#define SDR_WINDOW_STEP 1600000
#define SDR_FM_FIRST    88300000    /* 87.5 to 108 MHz: 13 windows */
#define SDR_FM_WINDOWS  13
#define SDR_AM_FIRST    1000000     /* 0.2 to 25.8 MHz: 16 windows */
#define SDR_AM_WINDOWS  16
#define SDR_DAB_FROM    170000000

/* the middles of the DAB blocks of band III, 5A to 13F, in kHz */
static const uint32_t sdr_dab_blocks[] = {
  174928, 176640, 178352, 180064, 181936, 183648, 185360, 187072, 188928, 190640,
  192352, 194064, 195936, 197648, 199360, 201072, 202928, 204640, 206352, 208064,
  209936, 211648, 213360, 215072, 216928, 218640, 220352, 222064, 223936, 225648,
  227360, 229072, 230784, 232496, 234208, 235776, 237488, 239200,
};

/* within this of the middle of a DAB block a frequency is that block: a
 * carrier made by hand a little off it gets no window of its own, which
 * would cover the block again and find its ensemble twice (the blocks are
 * 1.568 MHz apart at least) */
#define SDR_DAB_SNAP    780000

uint32_t
dvb_network_sdr_centre ( uint32_t freq )
{
  int64_t first, k;
  size_t i;

  if (freq >= SDR_DAB_FROM) {
    for (i = 0; i < ARRAY_SIZE(sdr_dab_blocks); i++)
      if (llabs((int64_t)freq - (int64_t)sdr_dab_blocks[i] * 1000) < SDR_DAB_SNAP)
        return sdr_dab_blocks[i] * 1000;
    return freq;
  }
  first = freq >= 30000000 ? SDR_FM_FIRST : SDR_AM_FIRST;
  k = ((int64_t)freq - first + (freq >= first ? SDR_WINDOW_STEP / 2 : -SDR_WINDOW_STEP / 2)) /
      SDR_WINDOW_STEP;
  if (first + k * SDR_WINDOW_STEP < SDR_AM_FIRST)
    k = (SDR_AM_FIRST - first) / SDR_WINDOW_STEP;
  return (uint32_t)(first + k * SDR_WINDOW_STEP);
}

mpegts_mux_t *
dvb_network_sdr_window ( dvb_network_t *ln, uint32_t freq, int create )
{
  const uint32_t centre = dvb_network_sdr_centre(freq);
  mpegts_mux_t *mm;
  dvb_mux_t *lm;
  htsmsg_t *conf;

  LIST_FOREACH(mm, &ln->mn_muxes, mm_network_link) {
    lm = (dvb_mux_t *)mm;
    if (lm->lm_sdr_window && lm->lm_tuning.dmc_fe_freq == centre)
      return mm;
  }
  if (!create)
    return NULL;
  conf = htsmsg_create_map();
  htsmsg_add_u32(conf, "frequency", centre);
  htsmsg_add_bool(conf, "sdr_window", 1);
  htsmsg_add_s32(conf, "epg", MM_EPG_DISABLE);
  lm = dvb_mux_create0(ln, MPEGTS_ONID_NONE, MPEGTS_TSID_NONE, NULL, NULL, conf);
  htsmsg_destroy(conf);
  if (lm == NULL)
    return NULL;
  /* (new, it is scanned at once: its probe finds the carriers in it) */
  mm = mpegts_mux_post_create((mpegts_mux_t *)lm);
  idnode_changed(&mm->mm_id);
  return mm;
}

/* a scan of the network: the windows of its bands (made where they are not
 * there yet) and its carriers - a window finds what is in it, a carrier that
 * is not found any more is tried itself */
/* whether a window centre is one of a band that is not searched (a window
 * of no band - for a carrier made by hand - is not) */
static int
dvb_network_sdr_band_off ( dvb_network_t *ln, uint32_t centre )
{
  size_t i;

  for (i = 0; !ln->ln_sdr_fm && i < SDR_FM_WINDOWS; i++)
    if (dvb_network_sdr_centre(SDR_FM_FIRST + i * SDR_WINDOW_STEP) == centre)
      return 1;
  for (i = 0; !ln->ln_sdr_dab && i < ARRAY_SIZE(sdr_dab_blocks); i++)
    if (dvb_network_sdr_centre(sdr_dab_blocks[i] * 1000) == centre)
      return 1;
  for (i = 0; !ln->ln_sdr_am && i < SDR_AM_WINDOWS; i++)
    if (dvb_network_sdr_centre(SDR_AM_FIRST + i * SDR_WINDOW_STEP) == centre)
      return 1;
  return 0;
}

static void
dvb_network_sdr_scan ( mpegts_network_t *mn )
{
  dvb_network_t *ln = (dvb_network_t *)mn;
  mpegts_mux_t *mm, *root;
  dvb_mux_t *lm;
  size_t i;

  for (i = 0; ln->ln_sdr_fm && i < SDR_FM_WINDOWS; i++)
    dvb_network_sdr_window(ln, SDR_FM_FIRST + i * SDR_WINDOW_STEP, 1);
  for (i = 0; ln->ln_sdr_dab && i < ARRAY_SIZE(sdr_dab_blocks); i++)
    dvb_network_sdr_window(ln, sdr_dab_blocks[i] * 1000, 1);
  for (i = 0; ln->ln_sdr_am && i < SDR_AM_WINDOWS; i++)
    dvb_network_sdr_window(ln, SDR_AM_FIRST + i * SDR_WINDOW_STEP, 1);
  /* not the windows of a band switched off since they were made, nor what
   * is in them (they are hidden: the user cannot stop them otherwise) */
  LIST_FOREACH(mm, &mn->mn_muxes, mm_network_link) {
    root = mpegts_submux_root(mm);
    lm = (dvb_mux_t *)root;
    if (idnode_is_instance(&root->mm_id, &dvb_mux_sdr_class) && lm->lm_sdr_window &&
        dvb_network_sdr_band_off(ln, lm->lm_tuning.dmc_fe_freq))
      continue;
    mpegts_mux_scan_state_set(mm, MM_SCAN_STATE_PEND);
  }
}

/* a mux made in an SDR network by hand is a carrier: a frequency, and
 * nothing said of what is there. Its window is its parent already (the
 * carriers of a window are its sub-muxes), its chain comes when the probe of
 * the window finds something at its frequency */
static void
dvb_network_sdr_carrier ( dvb_network_t *ln, dvb_mux_t *lm )
{
  mpegts_mux_t *mm = (mpegts_mux_t *)lm;
  mpegts_mux_t *window;
  char ubuf[UUID_HEX_SIZE];

  if (lm->lm_sdr_window || mpegts_mux_is_submux(mm) ||
      (mm->mm_sub_parent && mm->mm_sub_parent[0]) || lm->lm_tuning.dmc_fe_freq == 0)
    return;
  /* a DAB carrier is its block: at its middle, as its window and the chain
   * the probe of the window finds there */
  if (lm->lm_tuning.dmc_fe_freq >= SDR_DAB_FROM &&
      dvb_network_sdr_centre(lm->lm_tuning.dmc_fe_freq) != lm->lm_tuning.dmc_fe_freq) {
    tvhinfo(LS_MPEGTS, "%s - a DAB carrier at %u kHz is taken as its block at %u kHz",
            mm->mm_nicename, lm->lm_tuning.dmc_fe_freq / 1000,
            dvb_network_sdr_centre(lm->lm_tuning.dmc_fe_freq) / 1000);
    lm->lm_tuning.dmc_fe_freq = dvb_network_sdr_centre(lm->lm_tuning.dmc_fe_freq);
    mpegts_mux_update_nice_name(mm);
  }
  window = dvb_network_sdr_window(ln, lm->lm_tuning.dmc_fe_freq, 1);
  if (window == NULL)
    return;
  free(mm->mm_sub_parent);
  mm->mm_sub_parent = strdup(idnode_uuid_as_str(&window->mm_id, ubuf));
}
#endif

static mpegts_mux_t *
dvb_network_mux_create2
  ( mpegts_network_t *mn, htsmsg_t *conf )
{
  dvb_network_t *ln = (dvb_network_t*)mn;
  dvb_mux_t *mm;
  mm = dvb_mux_create0(ln, MPEGTS_ONID_NONE, MPEGTS_TSID_NONE,
                       NULL, NULL, conf);
#if ENABLE_SDR
  if (mm && ln->ln_type == DVB_TYPE_SDR)
    dvb_network_sdr_carrier(ln, mm);
#endif
  return mpegts_mux_post_create((mpegts_mux_t *)mm);
}

/* ****************************************************************************
 * Creation/Config
 * ***************************************************************************/

dvb_network_t *
dvb_network_create0
  ( const char *uuid, const idclass_t *idc, htsmsg_t *conf )
{
  dvb_network_t *ln;
  dvb_mux_t *lm;
#if ENABLE_DECAP
  mpegts_mux_t *mm;
#endif
  htsmsg_t *c, *e;
  htsmsg_field_t *f;
  const char *s;

  ln = tvh_calloc(1, sizeof(dvb_network_t));
  ln->ln_type = dvb_fe_type_by_network_class(idc);
  assert(ln->ln_type != DVB_TYPE_NONE);
  /* (of an SDR network: the bands a scan looks through, unless it says) */
  ln->ln_sdr_fm = ln->ln_sdr_dab = 1;

  /* Create */
  if (!(ln = (dvb_network_t*)mpegts_network_create0((void*)ln,
                                     idc, uuid, NULL, conf)))
    return NULL;

  /* Callbacks */
  ln->mn_create_mux     = dvb_network_create_mux;
  ln->mn_create_service = dvb_network_create_service;
  ln->mn_config_save    = dvb_network_config_save;
  ln->mn_mux_class      = dvb_network_mux_class;
  ln->mn_mux_create2    = dvb_network_mux_create2;
#if ENABLE_SDR
  if (ln->ln_type == DVB_TYPE_SDR)
    ln->mn_scan         = dvb_network_sdr_scan;
#endif

  /* No config */
  if (!conf)
    return ln;

  /* Set predefined muxes */
  /* Because PO_NOSAVE in idnode_load() this value is not set on load */
  if ((s = htsmsg_get_str(conf, "scanfile")) != NULL)
    dvb_network_class_scanfile_set(ln, s);

  /* Load muxes */
  if ((c = hts_settings_load_r(1, "input/dvb/networks/%s/muxes", uuid))) {
    HTSMSG_FOREACH(f, c) {
      if (!(e = htsmsg_get_map_by_field(f)))  continue;
      if (!(e = htsmsg_get_map(e, "config"))) continue;
      lm = dvb_mux_create1(ln, htsmsg_field_name(f), e);
      mpegts_mux_post_create((mpegts_mux_t *)lm);
    }
    htsmsg_destroy(c);
  }
#if ENABLE_DECAP
  dvb_network_isi_load(ln);
  /* a sub-mux is named after the sub-muxes it is in: they are all there now */
  LIST_FOREACH(mm, &ln->mn_muxes, mm_network_link)
    if (mpegts_mux_is_submux(mm))
      mpegts_mux_update_nice_name(mm);
#endif

  return ln;
}

static mpegts_network_t *
dvb_network_builder
  ( const idclass_t *idc, htsmsg_t *conf )
{
  return (mpegts_network_t*)dvb_network_create0(NULL, idc, conf);
}

static const idclass_t * dvb_network_classes[] = {
  &dvb_network_dvbt_class,
  &dvb_network_dvbc_class,
  &dvb_network_dvbs_class,
  &dvb_network_atsc_t_class,
  &dvb_network_atsc_c_class,
  &dvb_network_cablecard_class,
  &dvb_network_isdb_t_class,
  &dvb_network_isdb_c_class,
  &dvb_network_isdb_s_class,
#if 0 /* TODO: write DAB stream parser */
  &dvb_network_dab_class,
#endif
#if ENABLE_SDR
  &dvb_network_sdr_class,
#endif
};

static const idclass_t * dvb_mux_classes[] = {
  &dvb_mux_dvbt_class,
  &dvb_mux_dvbc_class,
  &dvb_mux_dvbs_class,
  &dvb_mux_atsc_t_class,
  &dvb_mux_atsc_c_class,
  &dvb_mux_cablecard_class,
  &dvb_mux_isdb_t_class,
  &dvb_mux_isdb_c_class,
  &dvb_mux_isdb_s_class,
#if 0 /* TODO: write DAB stream parser */
  &dvb_mux_dab_class,
#endif
#if ENABLE_SDR
  &dvb_mux_sdr_class,
#endif
};

void dvb_network_init ( void )
{
  htsmsg_t *e;
  fb_dirent **namelist = NULL;
  const char *s, *name;
  char path[PATH_MAX];
  int i, j, n;

  /* Load list of mux charset global overrides */
  dvb_charset_init();

  /* Register mux classes */
  for (i = 0; i < ARRAY_SIZE(dvb_mux_classes); i++)
    idclass_register(dvb_mux_classes[i]);

  /* Register class builders */
  for (i = 0; i < ARRAY_SIZE(dvb_network_classes); i++)
    mpegts_network_register_builder(dvb_network_classes[i],
                                    dvb_network_builder);

  /* Load settings: the config of each network only - its directory has
   * more (the result of its last blindscan with all spectra), which
   * hts_settings_load_r() would read and keep until all networks are
   * made */
  if (hts_settings_buildpath(path, sizeof(path), "input/dvb/networks") ||
      (n = fb_scandir(path, &namelist)) < 0)
    return;

  for (j = 0; j < n; j++) {
    name = namelist[j]->name;
    if (name[0] == '.' || name[0] == '\0' || name[strlen(name) - 1] == '~' ||
        !(e = hts_settings_load("input/dvb/networks/%s/config", name))) {
      free(namelist[j]);
      continue;
    }
    if ((s = htsmsg_get_str(e, "class")) != NULL) {
      for (i = 0; i < ARRAY_SIZE(dvb_network_classes); i++) {
        if (strcmp(s, "dvb_network_atsc") == 0)
          s = "dvb_network_atsc_t";
        if(!strcmp(dvb_network_classes[i]->ic_class, s)) {
          dvb_network_create0(name, dvb_network_classes[i], e);
          break;
        }
      }
    }
    htsmsg_destroy(e);
    free(namelist[j]);
  }
  free(namelist);
}

void dvb_network_done ( void )
{
  int i;

  tvh_mutex_lock(&global_lock);
  /* Unregister class builders */
  for (i = 0; i < ARRAY_SIZE(dvb_network_classes); i++) {
    mpegts_network_unregister_builder(dvb_network_classes[i]);
    mpegts_network_class_delete(dvb_network_classes[i], 0);
  }
  tvh_mutex_unlock(&global_lock);

  dvb_charset_done();
  scanfile_done();
}

/* ****************************************************************************
 * Search
 * ***************************************************************************/

const idclass_t *dvb_network_class_by_fe_type(dvb_fe_type_t type)
{
  if (type == DVB_TYPE_T)
    return &dvb_network_dvbt_class;
  else if (type == DVB_TYPE_C)
    return &dvb_network_dvbc_class;
  else if (type == DVB_TYPE_S)
    return &dvb_network_dvbs_class;
  else if (type == DVB_TYPE_ATSC_T)
    return &dvb_network_atsc_t_class;
  else if (type == DVB_TYPE_ATSC_C)
    return &dvb_network_atsc_c_class;
  else if (type == DVB_TYPE_CABLECARD)
    return &dvb_network_cablecard_class;
  else if (type == DVB_TYPE_ISDB_T)
    return &dvb_network_isdb_t_class;
  else if (type == DVB_TYPE_ISDB_C)
    return &dvb_network_isdb_c_class;
  else if (type == DVB_TYPE_ISDB_S)
    return &dvb_network_isdb_s_class;
  else if (type == DVB_TYPE_DTMB)
    return &dvb_network_dtmb_class;
  else if (type == DVB_TYPE_DAB)
    return &dvb_network_dab_class;
  else if (type == DVB_TYPE_SDR)
    return &dvb_network_sdr_class;

  return NULL;
}

dvb_fe_type_t dvb_fe_type_by_network_class(const idclass_t *idc)
{
  if (idc == &dvb_network_dvbt_class)
    return DVB_TYPE_T;
  else if (idc == &dvb_network_dvbc_class)
    return DVB_TYPE_C;
  else if (idc == &dvb_network_dvbs_class)
    return DVB_TYPE_S;
  else if (idc == &dvb_network_atsc_t_class)
    return DVB_TYPE_ATSC_T;
  else if (idc == &dvb_network_atsc_c_class)
    return DVB_TYPE_ATSC_C;
  else if (idc == &dvb_network_cablecard_class)
    return DVB_TYPE_CABLECARD;
  else if (idc == &dvb_network_isdb_t_class)
    return DVB_TYPE_ISDB_T;
  else if (idc == &dvb_network_isdb_c_class)
    return DVB_TYPE_ISDB_C;
  else if (idc == &dvb_network_isdb_s_class)
    return DVB_TYPE_ISDB_S;
  else if (idc == &dvb_network_dtmb_class)
    return DVB_TYPE_DTMB;
  else if (idc == &dvb_network_dab_class)
    return DVB_TYPE_DAB;
  else if (idc == &dvb_network_sdr_class)
    return DVB_TYPE_SDR;

  return DVB_TYPE_NONE;
}

idnode_set_t *dvb_network_list_by_fe_type(dvb_fe_type_t type)
{
  const idclass_t *idc = dvb_network_class_by_fe_type(type);

  if (!idc)
    return NULL;

  return idnode_find_all(idc, NULL);
}

/******************************************************************************
 * Transponders of a neighbouring satellite
 *
 * A dish aimed between two satellites, or out of their coverage, may lock
 * transponders of the neighbour: a scan or a blindscan makes muxes of them
 * in the wrong network. Positions in 0.1 degree.
 *****************************************************************************/

#define DVB_TWIN_SAME   DVB_POS_SAME /* one position, as everywhere (0.8W, 1W) */
#define DVB_TWIN_NEAR   15    /* up to 1.5 degree: a neighbour */
#define DVB_TWIN_SNR    3000  /* better reception: by 3 dB at least (dB * 1000) */
#define DVB_TWIN_FREQ   5000  /* kHz: one transponder seen from both */

static void
dvb_network_twin_pos_str ( int pos, char *buf, size_t len )
{
  if (pos == INT_MAX)
    snprintf(buf, len, "?");
  else
    dvb_sat_position_to_str(pos, buf, len);
}

/* the DVB-S network at a position (not that of the mux) */
static mpegts_network_t *
dvb_network_twin_net_at ( mpegts_network_t *own, int pos )
{
  mpegts_network_t *mn;
  int p;

  LIST_FOREACH(mn, &mpegts_network_all, mn_global_link) {
    if (mn == own || !idnode_is_instance(&mn->mn_id, &dvb_network_dvbs_class))
      continue;
    p = dvb_network_get_orbital_pos(mn);
    if (p != INT_MAX && abs(p - pos) <= DVB_TWIN_SAME)
      return mn;
  }
  return NULL;
}

/* the mux of a network with the ids of mm (a sub-mux is none) */
static mpegts_mux_t *
dvb_network_twin_mux_in ( mpegts_network_t *mn, mpegts_mux_t *mm )
{
  mpegts_mux_t *m;

  LIST_FOREACH(m, &mn->mn_muxes, mm_network_link)
    if (m != mm && !mpegts_mux_is_submux(m) &&
        m->mm_onid == mm->mm_onid && m->mm_tsid == mm->mm_tsid)
      return m;
  return NULL;
}

/* whether the rule is for the mux: one received only through a rotor (a
 * big dish that sees the satellite beside the one it is turned to). One a
 * fixed dish receives stays: its last scan through the fixed dish was good,
 * or its network has no rotor at all */
static int
dvb_network_twin_rotor_only ( mpegts_mux_t *mm )
{
#if ENABLE_LINUXDVB
  int paths = linuxdvb_path_of_network(mm->mm_network);
  if (!(paths & (1 << MM_PATH_ROTOR)))
    return 0;
  if ((paths & (1 << MM_PATH_FIXED)) &&
      (mm->mm_path[MM_PATH_FIXED].result == MM_SCAN_OK ||
       mm->mm_path[MM_PATH_FIXED].result == MM_SCAN_PARTIAL))
    return 0;
  return 1;
#else
  return 0;
#endif
}

static void
dvb_network_twin_ignore ( mpegts_mux_t *mm, const char *why )
{
  /* Its services come from another transponder, so the dish may just be
   * pointing elsewhere at the moment. */
  if (mpegts_mux_other_stream(mm)) {
    tvhinfo(LS_MPEGTS, "%s - maybe a transponder of a neighbouring satellite (%s): kept, "
            "because its services were found under another TSID or ONID", mm->mm_nicename, why);
    return;
  }
  if (!dvb_network_twin_rotor_only(mm)) {
    tvhinfo(LS_MPEGTS, "%s - maybe a transponder of a neighbouring satellite (%s): kept, "
            "a fixed dish receives it", mm->mm_nicename, why);
    return;
  }
  tvhwarn(LS_MPEGTS, "%s - a transponder of a neighbouring satellite (%s): ignored",
          mm->mm_nicename, why);
  mpegts_mux_ignore(mm);
}

int
dvb_network_twin_nit
  ( mpegts_mux_t *mm, uint16_t onid, uint16_t tsid, const uint8_t *ptr, int len )
{
  dvb_mux_t *lm = (dvb_mux_t *)mm;
  int pos, netpos;

  if (len < 11 || !idnode_is_instance(&mm->mm_id, &dvb_mux_dvbs_class) ||
      mpegts_mux_is_submux(mm))
    return 0;
  /* the entry of the mux itself (its ids from its PAT and SDT) */
  if (mm->mm_tsid == MPEGTS_TSID_NONE || tsid != mm->mm_tsid ||
      (mm->mm_onid != MPEGTS_ONID_NONE && onid != mm->mm_onid))
    return 0;
  pos = bcdtoint(ptr[4]) * 100 + bcdtoint(ptr[5]);
  if (pos == 0)
    return 0;
  if ((ptr[6] & 0x80) == 0)
    pos = -pos;
  lm->lm_nit_pos = pos;
  lm->lm_nit_pos_read = lm->lm_nit_pos_now = 1;
  netpos = dvb_network_get_orbital_pos(mm->mm_network);
  /* (a position farther away than a neighbour: the NIT is wrong, rather) */
  return netpos != INT_MAX && abs(pos - netpos) > DVB_TWIN_SAME &&
         abs(pos - netpos) <= DVB_TWIN_NEAR;
}

/* Where is the mux according to the NIT that its last tune has read? Returns 1
 * if the NIT confirms the position of the network, -1 if it gives the position
 * of a neighbour, and 0 if there was nothing useful: no entry for this mux, or
 * a position farther away than a neighbour, which is most likely wrong. */
static int
dvb_network_twin_nit_says ( mpegts_mux_t *mm, int netpos )
{
  const dvb_mux_t *lm = (const dvb_mux_t *)mm;
  int d;

  if (!lm->lm_nit_pos_now || netpos == INT_MAX)
    return 0;
  d = abs(lm->lm_nit_pos - netpos);
  return d <= DVB_TWIN_SAME ? 1 : d <= DVB_TWIN_NEAR ? -1 : 0;
}

static int
dvb_network_twin_snr ( mpegts_mux_t *mm )
{
  return mm->mm_scan_result == MM_SCAN_OK &&
         mm->mm_scan_snr_scale == SIGNAL_STATUS_SCALE_DECIBEL ? mm->mm_scan_snr : INT_MIN;
}

static void
dvb_network_twin_check ( void *aux )
{
  dvb_mux_t *lm = aux;
  mpegts_mux_t *mm = (mpegts_mux_t *)lm, *m2;
  mpegts_network_t *mn = mm->mm_network, *n2;
  const dvb_mux_t *l2;
  int netpos, pos2, says, says2, snr, snr2;
  char b1[16], b2[16], b3[16], why[256];

  if (mm->mm_enabled != MM_ENABLE)
    return;
  netpos = dvb_network_get_orbital_pos(mn);
  if (netpos == INT_MAX)
    return;
  says = dvb_network_twin_nit_says(mm, netpos);
  if (lm->lm_nit_pos_now && abs(lm->lm_nit_pos - netpos) > DVB_TWIN_NEAR) {
    dvb_network_twin_pos_str(lm->lm_nit_pos, b1, sizeof(b1));
    dvb_network_twin_pos_str(netpos, b2, sizeof(b2));
    tvhinfo(LS_MPEGTS, "%s - its NIT gives the position %s, farther from the network (%s) "
            "than a neighbour: not used", mm->mm_nicename, b1, b2);
  }

  /* 1. its own NIT places it at a neighbour */
  if (says < 0) {
    dvb_network_twin_pos_str(lm->lm_nit_pos, b1, sizeof(b1));
    dvb_network_twin_pos_str(netpos, b2, sizeof(b2));
    n2 = dvb_network_twin_net_at(mn, lm->lm_nit_pos);
    m2 = n2 ? dvb_network_twin_mux_in(n2, mm) : NULL;
    snprintf(why, sizeof(why), "its NIT places it at %s, the network is at %s; %s%s%s", b1, b2,
             m2 ? "there: " : n2 ? "not yet a mux in " : "no network there",
             m2 ? m2->mm_nicename : n2 ? n2->mn_network_name : "", "");
    dvb_network_twin_ignore(mm, why);
    return;
  }

  /* 2. one transponder in the network of a neighbour too (the same ids,
   * polarisation, frequency): the one that is not where its NIT places it,
   * else the one received worse - what is not clear is told only */
  if (mm->mm_onid == MPEGTS_ONID_NONE || mm->mm_tsid == MPEGTS_TSID_NONE)
    return;
  LIST_FOREACH(n2, &mpegts_network_all, mn_global_link) {
    if (n2 == mn || !idnode_is_instance(&n2->mn_id, &dvb_network_dvbs_class))
      continue;
    pos2 = dvb_network_get_orbital_pos(n2);
    if (pos2 == INT_MAX || abs(pos2 - netpos) <= DVB_TWIN_SAME || abs(pos2 - netpos) > DVB_TWIN_NEAR)
      continue;
    LIST_FOREACH(m2, &n2->mn_muxes, mm_network_link) {
      if (mpegts_mux_is_submux(m2) || m2->mm_enabled != MM_ENABLE ||
          m2->mm_onid != mm->mm_onid || m2->mm_tsid != mm->mm_tsid)
        continue;
      l2 = (const dvb_mux_t *)m2;
      /* (by the side of the LNB: a blindscan knows H and V only, also in a
       * network of circular ones - as dvb_network_carrier_at) */
      if (!dvb_polarisation_same_side(l2->lm_tuning.u.dmc_fe_qpsk.polarisation,
                                      lm->lm_tuning.u.dmc_fe_qpsk.polarisation) ||
          deltaU32(l2->lm_tuning.dmc_fe_freq, lm->lm_tuning.dmc_fe_freq) > DVB_TWIN_FREQ)
        continue;
      dvb_network_twin_pos_str(netpos, b1, sizeof(b1));
      dvb_network_twin_pos_str(pos2, b2, sizeof(b2));
      says2 = dvb_network_twin_nit_says(m2, pos2);
      /* Its last tune may have been too short to receive a NIT. A position
       * that an earlier one has confirmed is still valid then. */
      if (!l2->lm_nit_pos_now && l2->lm_nit_pos_read && !mpegts_mux_other_stream(m2) &&
          abs(l2->lm_nit_pos - pos2) <= DVB_TWIN_SAME)
        says2 = 1;
      /* (both where their NITs place them: not clear, told below) */
      if (says > 0 && says2 <= 0) {
        snprintf(why, sizeof(why), "%s (%s) is where its NIT places it", mm->mm_nicename, b1);
        dvb_network_twin_ignore(m2, why);
        continue;
      }
      if (says2 < 0) {
        dvb_network_twin_pos_str(l2->lm_nit_pos, b3, sizeof(b3));
        snprintf(why, sizeof(why), "its NIT places it at %s, the network is at %s; there: %s",
                 b3, b2, mm->mm_nicename);
        dvb_network_twin_ignore(m2, why);
        continue;
      }
      if (says2 > 0 && says <= 0) {
        dvb_network_twin_pos_str(l2->lm_nit_pos, b3, sizeof(b3));
        snprintf(why, sizeof(why), "%s (%s) is where its NIT places it (%s)",
                 m2->mm_nicename, b2, b3);
        dvb_network_twin_ignore(mm, why);
        return;
      }
      if (says > 0 && says2 > 0) {
        tvhinfo(LS_MPEGTS, "%s - also %s (%s), onid %04X tsid %04X: which satellite it is on "
                "is not clear (the NITs of both place them where they are)", mm->mm_nicename,
                m2->mm_nicename, b2, mm->mm_onid, mm->mm_tsid);
        continue;
      }
      snr = dvb_network_twin_snr(mm);
      snr2 = dvb_network_twin_snr(m2);
      if (snr != INT_MIN && snr2 != INT_MIN && snr + DVB_TWIN_SNR <= snr2) {
        snprintf(why, sizeof(why), "%s (%s) was received at %.1f dB, this at %.1f dB",
                 m2->mm_nicename, b2, snr2 / 1000.0, snr / 1000.0);
        dvb_network_twin_ignore(mm, why);
        return;
      }
      if (snr != INT_MIN && snr2 != INT_MIN && snr2 + DVB_TWIN_SNR <= snr) {
        snprintf(why, sizeof(why), "%s (%s) was received at %.1f dB, this at %.1f dB",
                 mm->mm_nicename, b1, snr / 1000.0, snr2 / 1000.0);
        dvb_network_twin_ignore(m2, why);
        continue;
      }
      tvhinfo(LS_MPEGTS, "%s - also %s (%s), onid %04X tsid %04X: which satellite it is on "
              "is not clear (no NIT position, %s)", mm->mm_nicename, m2->mm_nicename,
              b2, mm->mm_onid, mm->mm_tsid,
              snr == INT_MIN || snr2 == INT_MIN ? "no reception of both to compare"
                                                : "about the same reception");
    }
  }
}

void
dvb_network_twin_scan_done ( mpegts_mux_t *mm )
{
  if (!idnode_is_instance(&mm->mm_id, &dvb_mux_dvbs_class) || mpegts_mux_is_submux(mm))
    return;
  mtimer_arm_rel(&((dvb_mux_t *)mm)->lm_twin_timer, dvb_network_twin_check, mm, 0);
}

int dvb_network_get_orbital_pos(mpegts_network_t *mn)
{
  dvb_network_t *ln = (dvb_network_t *)mn;
  mpegts_mux_t  *mm;
  dvb_mux_t     *lm = NULL;

  if (!ln)
    return INT_MAX;
  if (tvhtrace_enabled()) {
    if (!idnode_is_instance(&mn->mn_id, &dvb_network_dvbs_class)) {
      tvhinfo(LS_MPEGTS, "wrong dvb_network_get_orbital_pos() call");
      return INT_MAX;
    }
  }
  if (ln->mn_satpos != INT_MAX)
    return ln->mn_satpos;
  LIST_FOREACH(mm, &ln->mn_muxes, mm_network_link) {
    lm = (dvb_mux_t *)mm;
    if (lm->lm_tuning.u.dmc_fe_qpsk.orbital_pos != INT_MAX)
      break;
  }
  if (mm)
    return lm->lm_tuning.u.dmc_fe_qpsk.orbital_pos;
  return INT_MAX;
}

/******************************************************************************
 * Editor Configuration
 *
 * vim:sts=2:ts=2:sw=2:et
 *****************************************************************************/
