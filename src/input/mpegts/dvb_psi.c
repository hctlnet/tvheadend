/*
 *  MPEG TS Program Specific Information code
 *  Copyright (C) 2007 - 2010 Andreas Öman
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
#include "dvb.h"
#include "dvb_psi_pmt.h"
#include "tsdemux.h"
#include "lang_codes.h"
#include "service.h"
#include "dvb_charset.h"
#include "bouquet.h"
#include "fastscan.h"
#include "descrambler/caid.h"
#include "descrambler/dvbcam.h"
#include "config.h"
#include "tvhtime.h"

#include <assert.h>
#include <stdio.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>

#define PRIV_FSAT (('F' << 24) | ('S' << 16) | ('A' << 8) | 'T')

#define DVB_FASTSCAN_MUXES (8192/UUID_HEX_SIZE)

typedef struct dvb_freesat_svc {
  TAILQ_ENTRY(dvb_freesat_svc) link;
  TAILQ_ENTRY(dvb_freesat_svc) region_link;
  uint16_t sid;
  uint16_t regionid;
  uint16_t lcn;
  mpegts_service_t *svc;
} dvb_freesat_svc_t;

typedef struct dvb_freesat_region {
  LIST_ENTRY(dvb_freesat_region) link;
  TAILQ_HEAD(,dvb_freesat_svc) services;
  uint16_t regionid;
  char name[52];
  bouquet_t *bouquet;
} dvb_freesat_region_t;

typedef struct dvb_bat_svc {
  TAILQ_ENTRY(dvb_bat_svc) link;
  mpegts_service_t *svc;
  uint8_t lcn_dtag;
  uint32_t lcn;
  dvb_freesat_svc_t *fallback;
  int used;
} dvb_bat_svc_t;

typedef struct dvb_bat_id {
  LIST_ENTRY(dvb_bat_id) link;
  uint32_t complete:1;
  uint32_t freesat:1;
  uint32_t bskyb:1;
  uint16_t nbid;
  char name[32];
  mpegts_mux_t *mm;
  TAILQ_HEAD(,dvb_bat_svc)       services;
  TAILQ_HEAD(,dvb_freesat_svc)   fservices;
  LIST_HEAD(,dvb_freesat_region) fregions;
} dvb_bat_id_t;

typedef struct dvb_bat {
  int complete;
  LIST_HEAD(,dvb_bat_id)          bats;
} dvb_bat_t;

int dvb_bouquets_parse = 1;


/* the SI of the mux is that of its network: a mux at the top, or an input
 * stream of a multistream transponder. What a sub-mux unpacks (a PLP of
 * T2-MI, a TS out of IP or GSE, a DAB ensemble) is a feed of another
 * network, with its SI, or SI its stage made up */
static int
psi_own_si ( const mpegts_mux_t *mm )
{
  return !mpegts_mux_is_submux(mm) || mpegts_submux_isi(mm) >= 0;
}


/* the services a table of the transport stream itself lists (which: the PAT
 * or the SDT actual), for what a scan does with those it lists no more
 * (mpegts_mux_scan_unlisted): a new version of the table lists them anew */
static void
psi_own_listing ( mpegts_mux_t *mm, int which, int *seen, int ver )
{
  mpegts_service_t *s;

  if (*seen == ver)
    return;
  *seen = ver;
  mm->mm_own_tables &= ~which;
  LIST_FOREACH(s, &mm->mm_services, s_dvb_mux_link)
    s->s_dvb_own_listed &= ~which;
}

static inline uint16_t
extract_2byte(const uint8_t *ptr)
{
  return (((uint16_t)ptr[0]) << 8) | ptr[1];
}


static inline uint32_t
extract_4byte(const uint8_t *ptr)
{
  return (((uint32_t)ptr[0]) << 24) | (((uint32_t)ptr[1]) << 16) |
         (((uint32_t)ptr[2]) << 8) | ptr[3];
}


static inline uint16_t
extract_tsid(const uint8_t *ptr)
{
  return (ptr[0] << 8) | ptr[1];
}


static inline uint16_t
extract_onid(const uint8_t *ptr)
{
  return (ptr[0] << 8) | ptr[1];
}


static inline uint16_t
extract_pid(const uint8_t *ptr)
{
  return ((ptr[0] & 0x1f) << 8) | ptr[1];
}


static inline uint16_t
extract_svcid(const uint8_t *ptr)
{
  return (ptr[0] << 8) | ptr[1];
}


static inline int
mpegts_mux_alive(mpegts_mux_t *mm)
{
  /*
   * Return, if mux seems to be alive for updating.
   */
  if (mm->mm_enabled != MM_ENABLE) return 0;
  return !LIST_EMPTY(&mm->mm_services) && mm->mm_scan_result != MM_SCAN_FAIL;
}

static uint32_t
dvb_priv_lookup(mpegts_table_t *mt, const uint8_t *lptr, int llen)
{
  uint32_t priv = 0;
  uint8_t dtag;
  int dllen, dlen;
  const uint8_t *dlptr, *dptr;

  DVB_DESC_FOREACH(mt, lptr, llen, 4, dlptr, dllen, dtag, dlen, dptr) {
    if (dtag == DVB_DESC_PRIVATE_DATA) {
      if (dlen == 4) {
        priv = extract_4byte(dptr);
        if (priv)
          break;
      }
    }
  }}
dvberr:
  return priv;
}

/* TSID 0 is a real one for the mux: the option of the mux, or of its DVB
 * network (all its muxes) */
static int
mpegts_mux_tsid_zero_ok(mpegts_mux_t *mm)
{
  if (mm->mm_tsid_accept_zero_value)
    return 1;
#if ENABLE_MPEGTS_DVB
  return mm->mm_network && idnode_is_instance(&mm->mm_network->mn_id, &dvb_network_class) &&
         ((dvb_network_t *)mm->mm_network)->ln_tsid_accept_zero;
#else
  return 0;
#endif
}

static int
mpegts_mux_tsid_check(mpegts_mux_t *mm, mpegts_table_t *mt, uint16_t tsid)
{
  if (tsid == 0 && !mpegts_mux_tsid_zero_ok(mm)) {
    if (tvhlog_limit(&mm->mm_tsid_loglimit, 2)) {
      tvhwarn(mt->mt_subsys, "%s: %s: TSID zero value detected, ignoring", mt->mt_name, mm->mm_nicename);
    }
    return 1;
  }
  tvhdebug(mt->mt_subsys, "%s: %p: tsid %04X (%d)", mt->mt_name, mm, tsid, tsid);
  if (mm->mm_tsid != MPEGTS_TSID_NONE) {
    /* (a TSID of zero that the mux may have is one like any other: a
     * stream that tells another one now is a change too) */
    if ((mm->mm_tsid || mpegts_mux_tsid_zero_ok(mm)) && mm->mm_tsid != tsid) {
      if (++mm->mm_tsid_checks > 12) {
        tvhwarn(mt->mt_subsys, "%s: %s: TSID change detected - old %04x (%d), new %04x (%d)",
                mt->mt_name, mm->mm_nicename, mm->mm_tsid, mm->mm_tsid, tsid, tsid);
        mm->mm_own_tables |= MM_OWN_CHANGED;
      } else {
        if (tvhtrace_enabled()) {
          tvhtrace(mt->mt_subsys, "%s: %s: ignore TSID - old %04x (%d), new %04x (%d) (checks %d)",
                   mt->mt_name, mm->mm_nicename, mm->mm_tsid, mm->mm_tsid, tsid, tsid, mm->mm_tsid_checks);
        }
        return -1; /* keep rolling */
      }
    }
    mm->mm_tsid_checks = -100;
  }
  mpegts_mux_set_tsid(mm, tsid, 1);
  return 0;
}

static void
dvb_bouquet_comment ( bouquet_t *bq, mpegts_mux_t *mm )
{
  if (bq->bq_comment && bq->bq_comment[0])
    return;
  bouquet_change_comment(bq, mm->mm_nicename, 0);
}

#if ENABLE_MPEGTS_DVB
static mpegts_mux_t *
dvb_fs_mux_find ( mpegts_mux_t *mm, uint16_t onid, uint16_t tsid )
{
  mpegts_mux_t *mux;
  char *s;
  int i;

  if (mm->mm_fastscan_muxes == NULL)
    return NULL;
  for (i = 0; i < DVB_FASTSCAN_MUXES * UUID_HEX_SIZE; i += UUID_HEX_SIZE) {
    s = mm->mm_fastscan_muxes + i;
    if (s[0] == '\0')
      return NULL;
    mux = mpegts_mux_find(s);
    if (mux && mux->mm_onid == onid && mux->mm_tsid == tsid)
      return mux;
  }
  return NULL;
}

static void
dvb_fs_mux_add ( mpegts_table_t *mt, mpegts_mux_t *mm, mpegts_mux_t *mux )
{
  const char *uuid;
  char ubuf[UUID_HEX_SIZE];
  char *s;
  int i;

  uuid = idnode_uuid_as_str(&mux->mm_id, ubuf);
  if (mm->mm_fastscan_muxes == NULL)
    mm->mm_fastscan_muxes = tvh_calloc(DVB_FASTSCAN_MUXES, UUID_HEX_SIZE);
  for (i = 0; i < DVB_FASTSCAN_MUXES * UUID_HEX_SIZE; i += UUID_HEX_SIZE) {
    s = mm->mm_fastscan_muxes + i;
    if (s[0] == '\0')
      break;
    if (strcmp(s, uuid) == 0)
      return;
  }
  for (i = 0; i < DVB_FASTSCAN_MUXES * UUID_HEX_SIZE; i += UUID_HEX_SIZE) {
    s = mm->mm_fastscan_muxes + i;
    if (s[0] == '\0') {
      strcpy(s, uuid);
      return;
    }
  }
  tvherror(mt->mt_subsys, "%s: fastscan mux count overflow", mt->mt_name);
}
#endif

/* **************************************************************************
 * Descriptors
 * *************************************************************************/

#if ENABLE_MPEGTS_DVB

/**
 * Tables for delivery descriptor parsing
 */
static const dvb_fe_code_rate_t fec_tab [16] = {
  DVB_FEC_AUTO,   DVB_FEC_1_2,   DVB_FEC_2_3,   DVB_FEC_3_4,
  DVB_FEC_5_6,    DVB_FEC_7_8,   DVB_FEC_8_9,   DVB_FEC_3_5,
  DVB_FEC_4_5,    DVB_FEC_9_10,  DVB_FEC_NONE,  DVB_FEC_NONE,
  DVB_FEC_NONE,   DVB_FEC_NONE,  DVB_FEC_NONE,  DVB_FEC_NONE
};

/*
 * S2 satellite delivery descriptor: what follows the satellite delivery
 * descriptor of a DVB-S2 TS - the gold code of the scrambling of its
 * transponder and, of a multistream transponder, the input stream it is
 */
typedef struct dvb_s2_del {
  int isi;    /* -1 none: a single stream */
  int gold;   /* -1 none: the default scrambling */
  int ts;     /* a transport stream, not a generic stream */
} dvb_s2_del_t;

static void
dvb_desc_s2_sat_del ( const uint8_t *ptr, int len, dvb_s2_del_t *s2 )
{
  int i = 1;

  s2->isi = s2->gold = -1;
  s2->ts = 1;
  if (len < 1)
    return;
  /* scrambling_sequence_selector, multiple_input_stream_flag,
   * backwards_compatibility_indicator, not_timeslice_flag, 2 reserved,
   * TS_GS_mode: 00 generic packetized, 01 GSE, 10 transport stream, 11
   * reserved - the reserved bits of a descriptor older than the mode, a TS
   * then too */
  s2->ts = (ptr[0] & 0x03) >= 2;
  if (ptr[0] & 0x80) {
    /* 6 reserved, scrambling_sequence_index */
    if (len < i + 3)
      return;
    s2->gold = ((ptr[i] & 0x03) << 16) | (ptr[i + 1] << 8) | ptr[i + 2];
    i += 3;
  }
  if ((ptr[0] & 0x40) && len >= i + 1)
    s2->isi = ptr[i];   /* input_stream_identifier */
}

/* a TS with no S2 satellite delivery descriptor */
static const dvb_s2_del_t dvb_s2_del_none = { .isi = -1, .gold = -1, .ts = 1 };

/* the S2 satellite delivery descriptor in the descriptors of a TS of the
 * NIT (lptr: its entry), if there is one */
static void
dvb_nit_s2_sat_del ( const uint8_t *lptr, int llen, dvb_s2_del_t *s2 )
{
  const uint8_t *p = lptr + 6;
  int dl;

  s2->isi = s2->gold = -1;
  s2->ts = 1;
  if (llen < 6)
    return;
  dl = MIN(((lptr[4] & 0xF) << 8) | lptr[5], llen - 6);
  while (dl >= 2 && 2 + p[1] <= dl) {
    if (p[0] == DVB_DESC_S2_SAT_DEL)
      dvb_desc_s2_sat_del(p + 2, p[1], s2);
    dl -= 2 + p[1];
    p += 2 + p[1];
  }
}

/*
 * Satellite delivery descriptor
 */
static mpegts_mux_t *
dvb_desc_sat_del
  (mpegts_table_t *mt, mpegts_mux_t *mm,
   uint16_t onid, uint16_t tsid,
   const uint8_t *ptr, int len, int force, const dvb_s2_del_t *s2)
{
  int frequency, symrate, polarisation, orbitalpos;
  dvb_mux_conf_t dmc;
  mpegts_mux_t *mux;
  char buf[128];

  /* Not enough data */
  if(len < 11) return NULL;

  if(!idnode_is_instance(&mm->mm_id, &dvb_mux_dvbs_class)) return NULL;

  /* Extract data */
  frequency = bcdtoint4(ptr);
  symrate   = bcdtoint41(ptr + 7);
  if (!frequency) {
    tvhtrace(mt->mt_subsys, "%s: dvb-s frequency error", mt->mt_name);
    return NULL;
  }
  if (!symrate) {
    tvhtrace(mt->mt_subsys, "%s: dvb-s symbol rate error", mt->mt_name);
    return NULL;
  }

  if (symrate < 1000) /* broken symrate? */
    symrate *= 1000;

  orbitalpos = bcdtoint(ptr[4]) * 100 + bcdtoint(ptr[5]);
  if ((ptr[6] & 0x80) == 0) orbitalpos *= -1;
  if (orbitalpos == 0)
    orbitalpos = ((dvb_mux_t *)mm)->lm_tuning.u.dmc_fe_qpsk.orbital_pos;

  polarisation = (ptr[6] >> 5) & 0x03;

  dvb_mux_conf_init((mpegts_network_t *)mm->mm_network, &dmc,
                    (ptr[6] & 0x4) ? DVB_SYS_DVBS2 : DVB_SYS_DVBS);

  dmc.dmc_fe_freq                = frequency * 10;
  dmc.u.dmc_fe_qpsk.orbital_pos  = orbitalpos;
  dmc.u.dmc_fe_qpsk.polarisation = polarisation;

  dmc.u.dmc_fe_qpsk.symbol_rate  = symrate * 100;
  dmc.u.dmc_fe_qpsk.fec_inner    = fec_tab[ptr[10] & 0x0f];

  static int mtab[4] = {
    DVB_MOD_NONE, DVB_MOD_QPSK, DVB_MOD_PSK_8, DVB_MOD_QAM_16
  };
  static int rtab[4] = {
    DVB_ROLLOFF_35, DVB_ROLLOFF_25, DVB_ROLLOFF_20, DVB_ROLLOFF_AUTO
  };
  dmc.dmc_fe_modulation = mtab[ptr[6] & 0x3];
#if 0
  if (dmc.dmc_fe_modulation != DVB_MOD_NONE &&
      dmc.dmc_fe_modulation != DVB_MOD_QPSK)
    /* standard DVB-S allows only QPSK */
    /* on 13.0E, there are (ptr[6] & 4) == 0 muxes with 8PSK and DVB-S2 */
    dmc.dmc_fe_delsys = DVB_SYS_DVBS2;
#endif
  dmc.dmc_fe_rolloff    = rtab[(ptr[6] >> 3) & 0x3];
  if (dmc.dmc_fe_delsys == DVB_SYS_DVBS &&
      dmc.dmc_fe_rolloff != DVB_ROLLOFF_35) {
    tvhtrace(mt->mt_subsys, "%s: dvb-s rolloff error", mt->mt_name);
    return NULL;
  }

  /* the scrambling of a DVB-S2 transponder */
  if (dmc.dmc_fe_delsys == DVB_SYS_DVBS2 && s2->gold >= 0) {
    dmc.dmc_fe_pls_mode = DVB_PLS_GOLD;
    dmc.dmc_fe_pls_code = s2->gold;
  }

  /* Debug */
  dvb_mux_conf_str(&dmc, buf, sizeof(buf));
  tvhdebug(mt->mt_subsys, "%s:    %s%s", mt->mt_name, buf,
           s2->isi >= 0 && !s2->ts ? " (not a TS)" : "");

#if ENABLE_DECAP
  /* an input stream of a multistream transponder: the transponder, and the
   * stream as its sub-mux */
  if (dmc.dmc_fe_delsys == DVB_SYS_DVBS2 && s2->isi >= 0) {
    dmc.dmc_fe_stream_id = s2->isi;
    return dvb_network_create_isi_mux(mm->mm_network, mm, onid, tsid, &dmc, force, s2->ts,
                                      NULL);
  }
#endif

  /* Create */
  mux = mm->mm_network->mn_create_mux(mm->mm_network, mm, onid, tsid, &dmc, force);
#if ENABLE_DECAP
  /* an entry without an input stream (its S2 descriptor left out) on the
   * carrier of a transponder of input streams: the transponder has no TS of
   * its own, the ids of the entry and services for them are none of it -
   * nothing would correct them, it reads no PAT or SDT */
  if (mux && dvb_network_isi_is_transponder(mux)) {
    tvhdebug(mt->mt_subsys, "%s:    %s has input streams, no TS of its own: "
             "onid %04X tsid %04X not taken for it", mt->mt_name, mux->mm_nicename, onid, tsid);
    return NULL;
  }
#endif
  return mux;
}

/*
 * Cable delivery descriptor
 */
static mpegts_mux_t *
dvb_desc_cable_del
  (mpegts_table_t *mt, mpegts_mux_t *mm,
   uint16_t onid, uint16_t tsid,
   const uint8_t *ptr, int len)
{
  int frequency, symrate;
  dvb_mux_conf_t dmc;
  char buf[128];

  static const dvb_fe_modulation_t qtab [16] = {
    DVB_MOD_QAM_AUTO, DVB_MOD_QAM_16,   DVB_MOD_QAM_32,   DVB_MOD_QAM_64,
    DVB_MOD_QAM_128,  DVB_MOD_QAM_256,  DVB_MOD_QAM_AUTO, DVB_MOD_QAM_AUTO,
    DVB_MOD_QAM_AUTO, DVB_MOD_QAM_AUTO, DVB_MOD_QAM_AUTO, DVB_MOD_QAM_AUTO,
    DVB_MOD_QAM_AUTO, DVB_MOD_QAM_AUTO, DVB_MOD_QAM_AUTO, DVB_MOD_QAM_AUTO
  };

  /* Not enough data */
  if(len < 11) return NULL;

  if(!idnode_is_instance(&mm->mm_id, &dvb_mux_dvbc_class)) return NULL;

  /* Extract data */
  frequency  = bcdtoint4(ptr);
  symrate    = bcdtoint41(ptr + 7);
  if (!frequency) {
    tvhtrace(mt->mt_subsys, "%s: dvb-c frequency error", mt->mt_name);
    return NULL;
  }
  if (!symrate) {
    tvhtrace(mt->mt_subsys, "%s: dvb-c symbol rate error", mt->mt_name);
    return NULL;
  }

  dvb_mux_conf_init((mpegts_network_t *)mm->mm_network, &dmc,
                    ((dvb_mux_t *)mm)->lm_tuning.dmc_fe_delsys);

  dmc.dmc_fe_freq            = frequency * 100;
  dmc.u.dmc_fe_qam.symbol_rate  = symrate * 100;
  dmc.dmc_fe_modulation      = qtab[ptr[6] & 0x0f];
  dmc.u.dmc_fe_qam.fec_inner = fec_tab[ptr[10] & 0x07];

  /* Debug */
  dvb_mux_conf_str(&dmc, buf, sizeof(buf));
  tvhdebug(mt->mt_subsys, "%s:    %s", mt->mt_name, buf);

  /* Create */
  return mm->mm_network->mn_create_mux(mm->mm_network, mm, onid, tsid, &dmc, 0);
}

/*
 * Terrestrial delivery descriptor
 */
static mpegts_mux_t *
dvb_desc_terr_del
  (mpegts_table_t *mt, mpegts_mux_t *mm,
   uint16_t onid, uint16_t tsid,
   const uint8_t *ptr, int len)
{
  static const dvb_fe_bandwidth_t btab [8] = {
    DVB_BANDWIDTH_8_MHZ, DVB_BANDWIDTH_7_MHZ,
    DVB_BANDWIDTH_6_MHZ, DVB_BANDWIDTH_AUTO,
    DVB_BANDWIDTH_AUTO,  DVB_BANDWIDTH_AUTO,
    DVB_BANDWIDTH_AUTO,  DVB_BANDWIDTH_AUTO
  };
  static const dvb_fe_modulation_t ctab [4] = {
    DVB_MOD_QPSK, DVB_MOD_QAM_16, DVB_MOD_QAM_64, DVB_MOD_QAM_AUTO
  };
  static const dvb_fe_guard_interval_t gtab [4] = {
    DVB_GUARD_INTERVAL_1_32, DVB_GUARD_INTERVAL_1_16,
    DVB_GUARD_INTERVAL_1_8,  DVB_GUARD_INTERVAL_1_4
  };
  static const dvb_fe_transmit_mode_t ttab [4] = {
    DVB_TRANSMISSION_MODE_2K,
    DVB_TRANSMISSION_MODE_8K,
    DVB_TRANSMISSION_MODE_4K,
    DVB_TRANSMISSION_MODE_AUTO
  };
  static const dvb_fe_hierarchy_t htab [8] = {
    DVB_HIERARCHY_NONE, DVB_HIERARCHY_1, DVB_HIERARCHY_2, DVB_HIERARCHY_4,
    DVB_HIERARCHY_NONE, DVB_HIERARCHY_1, DVB_HIERARCHY_2, DVB_HIERARCHY_4
  };

  int frequency;
  dvb_mux_conf_t dmc;
  char buf[128];

  /* Not enough data */
  if (len < 11) return NULL;

  if(!idnode_is_instance(&mm->mm_id, &dvb_mux_dvbt_class)) return NULL;

  /* Extract data */
  frequency     = extract_4byte(ptr);
  if (frequency < 50000000 || frequency > 1000000000) {
    tvhtrace(mt->mt_subsys, "%s: dvb-t frequency error (%d)", mt->mt_name, frequency);
    return NULL;
  }

  dvb_mux_conf_init((mpegts_network_t *)mm->mm_network, &dmc, DVB_SYS_DVBT);

  dmc.dmc_fe_freq                         = frequency * 10;
  dmc.u.dmc_fe_ofdm.bandwidth             = btab[(ptr[4] >> 5) & 0x7];
  dmc.dmc_fe_modulation                   = ctab[(ptr[5] >> 6) & 0x3];
  dmc.u.dmc_fe_ofdm.hierarchy_information = htab[(ptr[5] >> 3) & 0x3];
  dmc.u.dmc_fe_ofdm.code_rate_HP          = fec_tab[(ptr[5] + 1) & 0x7];
  if (dmc.u.dmc_fe_ofdm.hierarchy_information != DVB_HIERARCHY_NONE)
    dmc.u.dmc_fe_ofdm.code_rate_LP        = fec_tab[((ptr[6] + 1) >> 5) & 0x7];
  dmc.u.dmc_fe_ofdm.guard_interval        = gtab[(ptr[6] >> 3) & 0x3];
  dmc.u.dmc_fe_ofdm.transmission_mode     = ttab[(ptr[6] >> 1) & 0x3];

  /* Debug */
  dvb_mux_conf_str(&dmc, buf, sizeof(buf));
  tvhdebug(mt->mt_subsys, "%s:    %s", mt->mt_name, buf);
  
  /* Create */
  return mm->mm_network->mn_create_mux(mm->mm_network, mm, onid, tsid, &dmc, 0);
}

/*
 * Frequency list delivery descriptor
 */
static void
dvb_desc_freq_list
  (mpegts_table_t *mt, mpegts_mux_t *mm, const uint8_t *ptr, int len)
{
  static const char *clat[4] = { "unknown", "sat", "cable", "terr" };
  int i, j, ctype;
  uint32_t frequency;
  if (len < 8)
    return;
  ctype = ptr[0] & 0x03;
  ptr++;
  len--;
  for (i = j = 0; len > 3; i++, ptr += 4, len -= 4) {
    switch (ctype) {
    case 1: /* satellite */
      frequency = 10 * bcdtoint4(ptr);
      break;
    case 2: /* cable */
      frequency = 100 * bcdtoint4(ptr);
      break;
    case 3: /* terresterial */
      frequency = 10 * extract_4byte(ptr);
      break;
    default:
      frequency = 0;
      break;
    }
    if (frequency == 0)
      continue;
    tvhtrace(mt->mt_subsys, "%s:      %s center freq %d: %u", mt->mt_name, clat[ctype], i, frequency);
  }
}
 
#endif /* ENABLE_MPEGTS_DVB */

static int
dvb_desc_service
  ( const uint8_t *ptr, int len, int *stype,
    char *sprov, size_t sprov_len,
    char *sname, size_t sname_len, const char *charset )
{
  int r;
  size_t l;
  char *str;

  if (len < 2)
    return -1;

  /* Type */
  *stype = *ptr++;

  /* Provider */
  if ((r = dvb_get_string_with_len(sprov, sprov_len, ptr, len, charset, NULL)) < 0)
    return -1;

  /* Name */
  if (dvb_get_string_with_len(sname, sname_len, ptr+r, len-r, charset, NULL) < 0)
    return -1;

  /* Cleanup name */
  str = sname;
  while (*str && *str <= ' ')
    str++;
  if (str != sname)
    memmove(sname, str, sname_len - (str - sname));
  l = strlen(str);
  while (l > 1 && str[l-1] <= ' ')
    str[--l] = '\0';

  return 0;
}

static dvb_bat_svc_t *
dvb_bat_find_service( dvb_bat_id_t *bi, mpegts_service_t *s,
                      uint8_t lcn_dtag, uint32_t lcn )
{
  dvb_bat_svc_t *bs;

  assert(bi);
  TAILQ_FOREACH(bs, &bi->services, link)
    if (bs->svc == s)
      break;
  if (!bs) {
    bs = tvh_calloc(1, sizeof(*bs));
    bs->svc = s;
    service_ref((service_t *)s);
    TAILQ_INSERT_TAIL(&bi->services, bs, link);
  }
  if (lcn != UINT_MAX && !bs->lcn_dtag) {
    bs->lcn_dtag = lcn_dtag;
    bs->lcn = lcn;
  }
  return bs;
}

static int
dvb_desc_service_list
  ( mpegts_table_t *mt, const uint8_t *ptr, int len, mpegts_mux_t *mm,
    dvb_bat_id_t *bi )
{
  uint16_t stype, sid;
  mpegts_service_t *s;
  int i;

  for (i = 0; i < len; i += 3) {
    sid   = extract_svcid(ptr + i);
    stype = ptr[i+2];
    tvhdebug(mt->mt_subsys, "%s:    service %04X (%d) type %02X (%d)", mt->mt_name, sid, sid, stype, stype);
    if (mm) {
      int save = 0;
      /* the service list of a NIT or of a bouquet is a table of contents
       * the operator keeps, not what the transport stream carries: it makes
       * no service (PAT and SDT do - a service the list alone knows is not
       * there; a bouquet that lists the services of all regional variants
       * of a transport stream left them all on the one that is received). A
       * bouquet takes up its services when it is read after they are
       * scanned */
      s = mpegts_service_find(mm, sid, 0, 0, &save);
      if (s == NULL)
        continue;
      if (bi)
        dvb_bat_find_service(bi, s, 0, UINT_MAX);
      if (save)
        idnode_changed(&s->s_id);
    }
  }
  return 0;
}

static int
dvb_desc_local_channel
  ( mpegts_table_t *mt, mpegts_network_t *mn, const uint8_t *ptr, int len,
    uint8_t dtag, mpegts_mux_t *mm, dvb_bat_id_t *bi, int prefer )
{
  int save = 0;
  uint16_t sid, lcn;
  mpegts_service_t *s;

  if ((len % 4) != 0)
    return 0;

  while(len >= 4) {
    sid = extract_svcid(ptr);
    lcn = extract_2byte(ptr + 2) & 0x3ff;
    tvhdebug(mt->mt_subsys, "%s:    sid %d lcn %d", mt->mt_name, sid, lcn);
    if (sid && lcn && mm) {
      s = mpegts_service_find(mm, sid, 0, 0, &save);
      if (s) {
        if (bi) {
          dvb_bat_find_service(bi, s, dtag, lcn);
        } else if ((!s->s_dvb_channel_dtag ||
                    s->s_dvb_channel_dtag == dtag || prefer) &&
                    s->s_dvb_channel_num != lcn) {
          s->s_dvb_channel_dtag = dtag;
          s->s_dvb_channel_num = lcn;
          mpegts_network_bouquet_trigger(mn, 0);
          idnode_changed(&s->s_id);
          service_refresh_channel((service_t*)s);
        }
      }
    }
    ptr += 4;
    len -= 4;
  }
  return 0;
}

#if ENABLE_MPEGTS_DVB

/*
 * UK FreeSat
 */

static void
dvb_freesat_local_channels
  ( dvb_bat_id_t *bi, mpegts_table_t *mt, const uint8_t *ptr, int len )
{
  uint16_t sid, lcn, regionid;
  uint16_t unk;
  dvb_freesat_svc_t *fs;
  int len2;

  while (len > 4) {
    sid = extract_svcid(ptr);
    unk = extract_2byte(ptr + 2);
    len2 = ptr[4];
    ptr += 5;
    len -= 5;
    if (len2 > len)
      break;
    tvhtrace(mt->mt_subsys, "%s:      sid %04X (%d) uknown %04X (%d)", mt->mt_name, sid, sid, unk, unk);
    while (len2 > 3) {
      lcn = extract_2byte(ptr) & 0xfff;
      regionid = extract_2byte(ptr + 2);
      tvhtrace(mt->mt_subsys, "%s:        lcn %d region %d", mt->mt_name, lcn, regionid);
      
      TAILQ_FOREACH(fs, &bi->fservices, link)
        if (fs->sid == sid && fs->regionid == regionid)
          break;
      if (!fs) {
        fs = tvh_calloc(1, sizeof(*fs));
        fs->sid = sid;
        fs->regionid = regionid;
        fs->lcn = lcn;
        TAILQ_INSERT_TAIL(&bi->fservices, fs, link);
      }

      ptr += 4;
      len -= 4;
      len2 -= 4;
    }
  }
}

static void
dvb_freesat_regions
  ( dvb_bat_id_t *bi, mpegts_table_t *mt, const uint8_t *ptr, int len )
{
  uint16_t id;
  char name[32];
  dvb_freesat_region_t *fr;
  int r;

  if (!bi)
    return;

  while (len > 5) {
    id = extract_2byte(ptr);
    /* language: ptr[2-4]: 'eng' */
    if ((r = dvb_get_string_with_len(name, sizeof(name), ptr + 5, len - 5, NULL, NULL)) < 0)
      break;
    tvhtrace(mt->mt_subsys, "%s:    region %u - '%s'", mt->mt_name, id, name);

    LIST_FOREACH(fr, &bi->fregions, link)
      if (fr->regionid == id)
        break;
    if (!fr) {
      fr = tvh_calloc(1, sizeof(*fr));
      fr->regionid = id;
      strlcpy(fr->name, name, sizeof(fr->name));
      TAILQ_INIT(&fr->services);
      LIST_INSERT_HEAD(&bi->fregions, fr, link);
    }

    ptr += 5 + r;
    len -= 5 + r;
  }
}

static void
dvb_freesat_add_service
  ( dvb_bat_id_t *bi, dvb_freesat_region_t *fr, mpegts_service_t *s, uint32_t lcn )
{
  char name[96], src[126];
  if (!fr->bouquet) {
    strcpy(name, "???");
    if (idnode_is_instance(&bi->mm->mm_id, &dvb_mux_dvbs_class))
      dvb_sat_position_to_str(((dvb_mux_t *)bi->mm)->lm_tuning.u.dmc_fe_qpsk.orbital_pos,
                              name, sizeof(name));
    snprintf(src, sizeof(src), "dvb-%s://dvbs,%s,%04X,%u",
             bi->freesat ? "freesat" : "bskyb", name, bi->nbid, fr->regionid);
    snprintf(name, sizeof(name), "%s: %s", bi->name, fr->name);
    fr->bouquet = bouquet_find_by_source(name, src, 1);
  }
  bouquet_add_service(fr->bouquet, (service_t *)s, (int64_t)lcn * CHANNEL_SPLIT, NULL);
}

static void
dvb_freesat_completed
  ( dvb_bat_t *b, dvb_bat_id_t *bi, mpegts_table_t *mt )
{
  dvb_bat_svc_t *bs;
  dvb_freesat_svc_t *fs;
  dvb_freesat_region_t *fr;
  uint16_t sid;
  uint32_t total = 0, regions = 0, uregions = 0;

  tvhtrace(mt->mt_subsys, "%s: completed %s [%04X] bouquets '%s'",
           mt->mt_name, bi->freesat ? "freesat" : "bskyb", bi->nbid, bi->name);

  /* Find all "fallback" services and region specific */
  TAILQ_FOREACH(bs, &bi->services, link) {
    total++;
    sid = service_id16(bs->svc);
    TAILQ_FOREACH(fs, &bi->fservices, link)
      if (fs->sid == sid) {
        fs->svc = bs->svc;
        if (fs->regionid == 0 || fs->regionid == 0xffff) {
          if (fs->regionid != 0 || !bs->fallback)
            bs->fallback = fs;
          continue;
        }
        /* already assigned? skip it */
        if (!TAILQ_SAFE_ENTRY(fs, region_link))
          continue;
        LIST_FOREACH(fr, &bi->fregions, link)
          if (fr->regionid == fs->regionid)
            break;
        if (!fr) {
          tvhtrace(mt->mt_subsys, "%s: cannot find freesat region id %u", mt->mt_name, fs->regionid);
          continue;
        }
        TAILQ_INSERT_TAIL(&fr->services, fs, region_link);
      }
  }

  /* create bouquets, one per region */
  LIST_FOREACH(fr, &bi->fregions, link) {
    regions++;
    if (TAILQ_EMPTY(&fr->services)) continue;
    uregions++;
    TAILQ_FOREACH(fs, &fr->services, region_link) {
      dvb_freesat_add_service(bi, fr, fs->svc, fs->lcn);
      TAILQ_FOREACH(bs, &bi->services, link)
        if (bs->fallback && fs->lcn == bs->fallback->lcn)
          bs->used = 1;
    }
    TAILQ_FOREACH(bs, &bi->services, link) {
      if (bs->used) {
        bs->used = 0;
        continue;
      }
      TAILQ_FOREACH(fs, &fr->services, region_link)
        if (fs->svc == bs->svc)
          break;
      if (fs) continue;
      if ((fs = bs->fallback) != NULL)
        dvb_freesat_add_service(bi, fr, bs->svc, fs->lcn);
      else
        dvb_freesat_add_service(bi, fr, bs->svc, 0);
    }
  }

  tvhtrace(mt->mt_subsys, "%s: completed %s [%04X] bouquets '%s' total %u regions %u (%u)",
           mt->mt_name, bi->freesat ? "freesat" : "bskyb", bi->nbid, bi->name,
           total, regions, uregions);

  /* Remove all services associated to region, notify the completed status */
  LIST_FOREACH(fr, &bi->fregions, link) {
    TAILQ_INIT(&fr->services);
    if (fr->bouquet) {
      dvb_bouquet_comment(fr->bouquet, bi->mm);
      bouquet_completed(fr->bouquet, total);
      fr->bouquet = NULL;
    }
  }

  /* Clear all "fallback/default" services */
  TAILQ_FOREACH(bs, &bi->services, link)
    bs->fallback = NULL;

  tvhtrace(mt->mt_subsys, "%s: completed %s [%04X] bouquets '%s' update finished",
           mt->mt_name, bi->freesat ? "freesat" : "bskyb", bi->nbid, bi->name);

}

/*
 * UK BSkyB
 */

static struct strtab bskyb_regions[] = {
  { "Atherstone",                  19 },
  { "Border England",              12 },
  { "Border Scotland",             36 },
  { "Brighton",                    65 },
  { "Central Midlands",             3 },
  { "Channel Isles",               34 },
  { "Dundee",                      39 },
  { "East Midlands",               20 },
  { "Essex",                        2 },
  { "Gloucester",                  24 },
  { "Grampian",                    35 },
  { "Granada",                      7 },
  { "Henley On Thames",            70 },
  { "HTV Wales",                   43 },
  { "HTV West",                     4 },
  { "HTV West / Thames Valley",    63 },
  { "Humber",                      29 },
  { "London",                       1 },
  { "London / Essex",              18 },
  { "London / Thames Valley",      66 },
  { "London Kent",                 64 },
  { "Meridian East",               11 },
  { "Meridian North",              68 },
  { "Meridian South",               5 },
  { "Meridian South East",         10 },
  { "Merseyside",                  45 },
  { "Norfolk",                     21 },
  { "North East Midlands",         62 },
  { "North West Yorkshire",         8 },
  { "North Yorkshire",             26 },
  { "Northern Ireland",            33 },
  { "Oxford",                      71 },
  { "Republic of Ireland",         50 },
  { "Ridge Hill",                  41 },
  { "Scarborough",                 61 },
  { "Scottish East",               37 },
  { "Scottish West",               38 },
  { "Sheffield",                   60 },
  { "South Lakeland",              28 },
  { "South Yorkshire",             72 },
  { "Tees",                        69 },
  { "Thames Valley",                9 },
  { "Tring",                       27 },
  { "Tyne",                        13 },
  { "West Anglia",                 25 },
  { "West Dorset",                 67 },
  { "Westcountry",                  6 },
};

static void
dvb_bskyb_local_channels
  ( dvb_bat_id_t *bi, mpegts_table_t *mt,
    const uint8_t *ptr, int len, mpegts_mux_t *mm )
{
  uint16_t sid, lcn, regionid;
  uint16_t unk, stype;
  dvb_freesat_region_t *fr;
  dvb_freesat_svc_t *fs;
  dvb_bat_svc_t *bs;
  mpegts_service_t *s;
  const char *str;
  char buf[16];

  if (len < 2)
    return;

  regionid = (ptr[1] != 0xff) ? ptr[1] : 0xffff;

#if 0
  if (regionid != 0xffff && regionid != 0 && regionid != 1) {
    if ((str = getenv("TVHEADEND_BSKYB_REGIONID")) != NULL) {
      if (regionid != atoi(str))
        return;
    } else {
      return;
    }
  }
#endif

  len -= 2;
  ptr += 2;

  tvhtrace(mt->mt_subsys, "%s:      region id %04X (%d) unknown %02X (%d)",
           mt->mt_name, regionid, regionid, ptr[0], ptr[0]);

  while (len > 8) {
    sid = extract_svcid(ptr);
    lcn = extract_2byte(ptr + 5);
    stype = ptr[2];
    unk = extract_2byte(ptr + 3);
    ptr += 9;
    len -= 9;

    tvhtrace(mt->mt_subsys, "%s:      sid %04X (%d) type %02X (%d) lcn %d unknown %04X (%d)",
             mt->mt_name, sid, sid, stype, stype, lcn, unk, unk);

    TAILQ_FOREACH(fs, &bi->fservices, link)
      if (fs->sid == sid && fs->regionid == regionid)
        break;
    if (!fs) {
      fs = tvh_calloc(1, sizeof(*fs));
      fs->sid = sid;
      fs->regionid = regionid;
      fs->lcn = lcn != 0xffff ? lcn : 0;
      TAILQ_INSERT_TAIL(&bi->fservices, fs, link);
    }

    TAILQ_FOREACH(bs, &bi->services, link)
      if (service_id16(bs->svc) == sid)
        break;
    if (mm && !bs) {
      s = mpegts_service_find(mm, sid, 0, 0, NULL);
      if (s) {
        bs = tvh_calloc(1, sizeof(*bs));
        bs->svc = s;
        service_ref((service_t *)s);
        TAILQ_INSERT_TAIL(&bi->services, bs, link);
      }
    }

    if (regionid && regionid != 0xffff) {
      LIST_FOREACH(fr, &bi->fregions, link)
        if (fr->regionid == regionid)
          break;
      if (!fr) {
        fr = tvh_calloc(1, sizeof(*fr));
        fr->regionid = regionid;
        /* Note: Poland provider on 13E uses also this bouquet format */
        if (bi->nbid < 0x1000 || bi->nbid > 0x1010 ||
           (str = val2str(regionid, bskyb_regions)) == NULL) {
          snprintf(buf, sizeof(buf), "Region %d", regionid);
          str = buf;
        }
        strlcpy(fr->name, str, sizeof(fr->name));
        TAILQ_INIT(&fr->services);
        LIST_INSERT_HEAD(&bi->fregions, fr, link);
      }
    }
  }
}

#endif /* ENABLE_MPEGTS_DVB */

/*
 * PAT processing
 */
int
dvb_pat_callback
  (mpegts_table_t *mt, const uint8_t *ptr, int len, int tableid)
{
  int r, sect, last, ver;
  int listed = 0;
  uint16_t sid, pid, tsid;
  uint16_t nit_pid = 0;
  mpegts_mux_t             *mm  = mt->mt_mux;
  mpegts_psi_table_state_t *st  = NULL;
  mpegts_service_t *s;

  /* Begin */
  if (tableid != 0) return -1;
  tsid = extract_tsid(ptr);
  r    = dvb_table_begin((mpegts_psi_table_t *)mt, ptr, len,
                         tableid, tsid, 5, &st, &sect, &last, &ver,
                         3600);
  if (r != 1) return r;

  /* Multiplex */
  r = mpegts_mux_tsid_check(mm, mt, tsid);
  if (r < 0) return -1;
  if (r > 0) goto end;
  psi_own_listing(mm, MM_OWN_PAT, &mm->mm_own_pat_ver, ver);
  listed = 1;
  
  /* Process each programme */
  ptr += 5;
  len -= 5;
  while(len >= 4) {
    sid = extract_svcid(ptr);
    pid = extract_pid(ptr + 2);

    /* NIT PID */
    if (sid == 0) {
      if (pid) {
        nit_pid = pid;
        tvhdebug(mt->mt_subsys, "%s:  nit on pid %04X (%d)", mt->mt_name, pid, pid);
      }

    /* Service */
    } else if (pid) {
      tvhdebug(mt->mt_subsys, "%s:  sid %04X (%d) on pid %04X (%d)", mt->mt_name, sid, sid, pid, pid);
      int save = 0;
      if ((s = mpegts_service_find(mm, sid, pid, 1, &save))) {
        s->s_dvb_own_listed |= MM_OWN_PAT;
        mpegts_table_add(mm, DVB_PMT_BASE, DVB_PMT_MASK, dvb_pmt_callback,
                         NULL, "pmt", LS_TBL_BASE,
                         MT_CRC | MT_QUICKREQ | MT_ONESHOT | MT_SCANSUBS,
                         pid, MPS_WEIGHT_PMT_SCAN);
        if (save)
          service_request_save((service_t*)s);
      }
    }

    /* Next */
    ptr += 4;
    len -= 4;
  }
  
  /* Install NIT handler */
  if (nit_pid)
    mpegts_table_add(mm, DVB_NIT_BASE, DVB_NIT_MASK, dvb_nit_callback,
                     NULL, "nit", LS_TBL_BASE, MT_QUICKREQ | MT_CRC, nit_pid,
                     MPS_WEIGHT_NIT);

  /* End */
end:
  r = dvb_table_end((mpegts_psi_table_t *)mt, st, sect);
  if (listed && st->complete)
    mm->mm_own_tables |= MM_OWN_PAT;
  return r;
}

/*
 * CAT processing
 */
void
dvb_cat_decode( const uint8_t *data, int len,
                void (*add_emm)(void *aux, uint16_t caid, uint32_t prov, uint16_t pid),
                void *aux )
{
  uint8_t dtag, dlen, dlen2;
  uint16_t caid = 0, pid = 0;
  uint32_t prov;
  const uint8_t *data2;
  int len2;
  card_type_t ctype;

  while (len > 2) {
    dtag = *data++;
    dlen = *data++;
    len -= 2;
    if (dtag != DVB_DESC_CA || len < 4 || dlen < 4)
      goto next;
    caid =  (data[0] << 8) | data[1];
    pid  = ((data[2] << 8) | data[3]) & 0x1fff;
    if (pid > 0) {
      ctype = detect_card_type(caid);
      add_emm(aux, caid, 0, pid);
      if (ctype == CARD_SECA) {
        dlen2 = dlen - 5;
        data2 = data + 5;
        len2  = len - 5;
        while (dlen2 >= 4 && len2 >= 4) {
          pid = ((data2[0] << 8) | data2[1]) & 0xfff;
          prov = (data2[2] << 8) | data2[3];
          add_emm(aux, caid, prov, pid);
          data2 += 4;
          len2 -= 4;
          dlen2 -= 4;
        }
      }
    }
next:
    data += dlen;
    len  -= dlen;
  }
}

static void
dvb_cat_entry(void *_mt, uint16_t caid, uint32_t prov, uint16_t pid)
{
  mpegts_table_t *mt = _mt;
  tvhdebug(mt->mt_subsys, "%s:  caid %04X (%d) pid %04X (%d)",
           mt->mt_name, (uint16_t)caid, (uint16_t)caid, pid, pid);
}

int
dvb_cat_callback
  (mpegts_table_t *mt, const uint8_t *ptr, int len, int tableid)
{
  int r, sect, last, ver;
  mpegts_mux_t             *mm  = mt->mt_mux;
  mpegts_psi_table_state_t *st  = NULL;

  /* Start */
  r = dvb_table_begin((mpegts_psi_table_t *)mt, ptr, len,
                      tableid, 0, 5, &st, &sect, &last, &ver, 0);
  if (r != 1) return r;
  ptr += 5;
  len -= 5;

  /* Send CAT data for descramblers */
  descrambler_cat_data(mm, ptr, len);

  /* show CAT data */
  dvb_cat_decode(ptr, len, dvb_cat_entry, mt);

  /* Finish */
  return dvb_table_end((mpegts_psi_table_t *)mt, st, sect);
}

/*
 * NIT/BAT processing (because its near identical)
 */

static void
dvb_bat_destroy_lists( mpegts_table_t *mt )
{
  dvb_bat_t *b = mt->mt_bat;
  dvb_bat_id_t *bi;
  dvb_bat_svc_t *bs;
  dvb_freesat_region_t *fr;
  dvb_freesat_svc_t *fs;
  bouquet_t *bq;

  if (mt->mt_table == DVB_FASTSCAN_NIT_BASE) {
    bq = mt->mt_opaque;
    bq->bq_fastscan_bi = NULL;
  }
  while ((bi = LIST_FIRST(&b->bats)) != NULL) {
    while ((bs = TAILQ_FIRST(&bi->services)) != NULL) {
      TAILQ_REMOVE(&bi->services, bs, link);
      if (bs->svc)
        service_unref((service_t *)bs->svc);
      free(bs);
    }
    while ((fs = TAILQ_FIRST(&bi->fservices)) != NULL) {
      TAILQ_REMOVE(&bi->fservices, fs, link);
      free(fs);
    }
    while ((fr = LIST_FIRST(&bi->fregions)) != NULL) {
      LIST_REMOVE(fr, link);
      free(fr);
    }
    LIST_REMOVE(bi, link);
    free(bi);
  }
}

void
dvb_bat_destroy( mpegts_table_t *mt )
{
  dvb_bat_destroy_lists(mt);
  free(mt->mt_bat);
  mt->mt_bat = NULL;
}

static void
dvb_bat_completed
  ( dvb_bat_t *b, mpegts_table_t *mt, int tableid, int tsid, int nbid,
    mpegts_mux_t *mux, bouquet_t *bq_alt )
{
  dvb_bat_id_t *bi;
  dvb_bat_svc_t *bs;
  uint32_t services_count;
  bouquet_t *bq;

  b->complete = 1;

  LIST_FOREACH(bi, &b->bats, link) {

    if (bi->nbid != nbid) {
      if (!bi->complete)
        b->complete = 0;
      continue;
    }

    if (bi->freesat || bi->bskyb) {
#if ENABLE_MPEGTS_DVB
      dvb_freesat_completed(b, bi, mt);
#endif
      goto complete;
    }

    bq = NULL;

#if ENABLE_MPEGTS_DVB
    if (tableid == 0x4A /* BAT */) {
      char src[64] = "";
      if (idnode_is_instance(&mux->mm_id, &dvb_mux_dvbs_class)) {
        dvb_mux_conf_t *mc = &((dvb_mux_t *)mux)->lm_tuning;
        if (mc->u.dmc_fe_qpsk.orbital_pos != INT_MAX) {
          char buf[16];
          dvb_sat_position_to_str(mc->u.dmc_fe_qpsk.orbital_pos, buf, sizeof(buf));
          snprintf(src, sizeof(src), "dvb-bouquet://dvbs,%s,%04X,%04X", buf, tsid, bi->nbid);
        }
      } else if (idnode_is_instance(&mux->mm_id, &dvb_mux_dvbt_class)) {
        snprintf(src, sizeof(src), "dvb-bouquet://dvbt,%04X,%04X", tsid, bi->nbid);
      } else if (idnode_is_instance(&mux->mm_id, &dvb_mux_dvbc_class)) {
        snprintf(src, sizeof(src), "dvb-bouquet://dvbc,%04X,%04X", tsid, bi->nbid);
      }
      if (src[0])
        bq = bouquet_find_by_source(bi->name, src, !TAILQ_EMPTY(&bi->services));
    } else if (tableid == DVB_FASTSCAN_NIT_BASE) {
      bq = bq_alt;
    }
#endif

    if (!bq) continue;

    dvb_bouquet_comment(bq, bi->mm);

    services_count = 0;
    TAILQ_FOREACH(bs, &bi->services, link) {
      services_count++;
      bouquet_add_service(bq, (service_t *)bs->svc,
                          (int64_t)bs->lcn * CHANNEL_SPLIT, NULL);
    }

    bouquet_completed(bq, services_count);

complete:
    bi->complete = 1;
  }
}

static int
dvb_nit_mux
  (mpegts_table_t *mt, mpegts_mux_t *mux, mpegts_mux_t *mm,
   uint16_t onid, uint16_t tsid,
   const uint8_t *lptr, int llen, uint8_t tableid,
   dvb_bat_id_t *bi, int discovery)
{
  uint32_t priv = 0;
  uint8_t dtag;
  int dllen, dlen;
  const uint8_t *dlptr, *dptr, *lptr_orig = lptr;
  const char *charset;
  mpegts_network_t *mn;
  char dauth[256];
#if ENABLE_MPEGTS_DVB
  dvb_s2_del_t s2 = { .isi = -1, .gold = -1, .ts = 1 };
#endif

  if (mux && mux->mm_enabled != MM_ENABLE)
    bi = NULL;

  mn = mux ? mux->mm_network : mm->mm_network;
  charset = discovery ? NULL : dvb_charset_find(mn, mux, NULL);

#if ENABLE_MPEGTS_DVB
  if (discovery > 0)
    dvb_nit_s2_sat_del(lptr, llen, &s2);
#endif

  if (!discovery || tvhtrace_enabled()) {
    tvhlog(discovery ? LOG_TRACE : LOG_DEBUG,
           mt->mt_subsys, "%s:  onid %04X (%d) tsid %04X (%d) mux %s%s",
           mt->mt_name, onid, onid, tsid, tsid,
           mm->mm_nicename ?: "<none>",
           discovery ? " (discovery)" : "");
  }

  DVB_DESC_FOREACH(mt, lptr, llen, 4, dlptr, dllen, dtag, dlen, dptr) {
    tvhtrace(mt->mt_subsys, "%s:    dtag %02X dlen %d", mt->mt_name, dtag, dlen);

#if ENABLE_MPEGTS_DVB
    /* Limit delivery descriptiors only in the discovery phase */
    if (discovery > 0 &&
        dtag != DVB_DESC_SAT_DEL &&
        dtag != DVB_DESC_CABLE_DEL &&
        dtag != DVB_DESC_TERR_DEL &&
        dtag != DVB_DESC_FREQ_LIST)
      continue;
#endif

    /* User-defined */
    if (!discovery && mt->mt_mux_cb && mux) {
      int i = 0;
      while (mt->mt_mux_cb[i].cb) {
        if (mt->mt_mux_cb[i].tag == dtag)
          break;
        i++;
        }
      if (mt->mt_mux_cb[i].cb) {
        if (mt->mt_mux_cb[i].cb(mt, mux, bi ? bi->nbid : 0, dtag, dptr, dlen))
          return -1;
        dtag = 0;
      }
    }

    /* Pre-defined */
    switch (dtag) {
    default:
    case 0:
      break;

    /* nit only */
#if ENABLE_MPEGTS_DVB
    case DVB_DESC_SAT_DEL:
    case DVB_DESC_CABLE_DEL:
    case DVB_DESC_TERR_DEL:
      /* (the NIT of a feed a sub-mux unpacks describes the muxes of another
       * network: none of them goes into this one) */
      /* (the entry of the mux itself, in the NIT actual, at the position
       * of a neighbouring satellite: none of it goes into the mux) */
      if (dtag == DVB_DESC_SAT_DEL && tableid == 0x40 /* actual */ && psi_own_si(mm) &&
          dvb_network_twin_nit(mm, onid, tsid, dptr, dlen))
        break;
      if (discovery > 0 && psi_own_si(mm)) {
        if (dtag == DVB_DESC_SAT_DEL)
          mux = dvb_desc_sat_del(mt, mm, onid, tsid, dptr, dlen,
                                 tableid == DVB_FASTSCAN_NIT_BASE, &s2);
        else if (dtag == DVB_DESC_CABLE_DEL)
          mux = dvb_desc_cable_del(mt, mm, onid, tsid, dptr, dlen);
        else
          mux = dvb_desc_terr_del(mt, mm, onid, tsid, dptr, dlen);
        if (mux) {
          mpegts_mux_set_onid(mux, onid);
          mpegts_mux_set_tsid(mux, tsid, 0);
          if (tableid == DVB_FASTSCAN_NIT_BASE)
            dvb_fs_mux_add(mt, mm, mux);
        }
      }
      break;
    case DVB_DESC_FREQ_LIST:
      if (discovery)
        dvb_desc_freq_list(mt, mm, dptr, dlen);
      break;
#endif

    /* Both */
    case DVB_DESC_DEF_AUTHORITY:
      if (!dvb_get_string(dauth, sizeof(dauth), dptr, dlen, charset, NULL)) {
        tvhdebug(mt->mt_subsys, "%s:    default auth [%s]", mt->mt_name, dauth);
        if (mux && *dauth)
          mpegts_mux_set_crid_authority(mux, dauth);
      } else {
        tvhtrace(mt->mt_subsys, "%s:    auth error", mt->mt_name);
      }
      break;
    case DVB_DESC_SERVICE_LIST:
      if (dvb_desc_service_list(mt, dptr, dlen, mux, bi))
        tvhtrace(mt->mt_subsys, "%s:    service list error", mt->mt_name);
      break;
    case DVB_DESC_PRIVATE_DATA:
      if (dlen == 4) {
        priv = extract_4byte(dptr);
        tvhtrace(mt->mt_subsys, "%s:      private %08X", mt->mt_name, priv);
      }
      break;
    case 0x81:
      if (priv == 0) goto lcn;
      break;
    case 0x82:
      if (priv == 0) goto lcn;
      break;
    case 0x83:
      /* in BATs: 0xa4 CANAL+ International (CANAL+ CZ/SK, 23.5E), 0xc0
       * NDS France (TNTSAT, 19.2E), 0x1b0, 0x1b1, 0x1b3 ORS (SimpliTV,
       * Österreichliste, ProSiebenSat.1 PULS 4, 19.2E) */
      if (priv == 0 || priv == 0x28 || priv == 0x29 || priv == 0xa5 ||
          priv == 0xa4 || priv == 0xc0 ||
          priv == 0x1b0 || priv == 0x1b1 || priv == 0x1b3 ||
          priv == 0x212c || priv == 0x233A ||
          priv == 0x3200 || priv == 0x3201) goto lcn;
      break;
    case 0x86:
      if (priv == 0 || priv == 0x1a0) goto lcn;
      break;
    case 0x88:
      if (priv == 0x28) {
        /* HD simulcast */
        if (dvb_desc_local_channel(mt, mn, dptr, dlen, dtag, mux, bi, 1))
          tvhtrace(mt->mt_subsys, "%s:    lcn 88 error", mt->mt_name);
      }
      break;
    case 0x93:
      if (priv == 0 || priv == 0x362275)
      /* fall thru */
lcn:
      if (dvb_desc_local_channel(mt, mn, dptr, dlen, dtag, mux, bi, 0))
        tvhtrace(mt->mt_subsys, "%s:    lcn %02X error", mt->mt_name, dtag);
      break;
    case DVB_DESC_FREESAT_LCN:
#if ENABLE_MPEGTS_DVB
      if (bi && tableid == 0x4A && priv == PRIV_FSAT) {
        dvb_freesat_local_channels(bi, mt, dptr, dlen);
        bi->freesat = 1;
      }
#endif
      break;
    case DVB_DESC_BSKYB_LCN:
#if ENABLE_MPEGTS_DVB
      if (bi && tableid == 0x4A && priv == 2) {
        dvb_bskyb_local_channels(bi, mt, dptr, dlen, mux);
        bi->bskyb = 1;
      }
#endif
      break;
    }
  }}

  return lptr - lptr_orig;

dvberr:
  tvhtrace(mt->mt_subsys, "%s:  error", mt->mt_name);
  return -1;
}

int
dvb_nit_callback
  (mpegts_table_t *mt, const uint8_t *ptr, int len, int tableid)
{
  int save = 0;
  int r, sect, last, ver;
  uint32_t priv = 0, priv2 = 0;
  uint8_t  dtag;
  int llen, dlen;
  const uint8_t *lptr, *dptr;
  uint16_t nbid = 0, onid, tsid;
  mpegts_mux_t     *mm = mt->mt_mux, *mux;
  mpegts_network_t *mn = mm->mm_network;
  const int own = psi_own_si(mm);
  char name[256];
  mpegts_psi_table_state_t *st  = NULL;
  const char *charset;
  bouquet_t *bq = NULL;
  dvb_bat_t *b = NULL;
  dvb_bat_id_t *bi = NULL;

  /* Net/Bat ID */
  if (len < 2) return -1;
  nbid = extract_2byte(ptr);

  /* Begin */
  if (tableid == DVB_FASTSCAN_NIT_BASE) {
    bq = mt->mt_opaque;
  } else if (tableid != 0x40 && tableid != 0x41 && tableid != 0x4A) {
    return -1;
  }

  r = dvb_table_begin((mpegts_psi_table_t *)mt, ptr, len,
                      tableid, nbid, 7, &st, &sect, &last, &ver, 0);
  if (r == 0) {
    if (tableid == 0x4A || tableid == DVB_FASTSCAN_NIT_BASE) {
      if (tableid == DVB_FASTSCAN_NIT_BASE && bq) {
        bq->bq_fastscan_nit = 0;
        if (bq->bq_fastscan_sdt)
          return 1;
        bq = NULL;
      }
      if ((b = mt->mt_bat) != NULL) {
        if (!b->complete) {
          dvb_bat_completed(b, mt, tableid, mm->mm_tsid, nbid,
                            mm, mt->mt_opaque);
          mt->mt_working -= st->working;
          st->working = 0;
        }
        if (b->complete)
          dvb_bat_destroy_lists(mt);
      }
    }
  }
  if (r != 1) return r;

  /* NIT */
  if (tableid != 0x4A && tableid != DVB_FASTSCAN_NIT_BASE) {

    /* Specific NID */
    if (mn->mn_nid) {
      if (mn->mn_nid != nbid) {
        return dvb_table_end((mpegts_psi_table_t *)mt, st, sect);
      }
  
    /* Only use "this" network */
    } else if (tableid != 0x40) {
      return dvb_table_end((mpegts_psi_table_t *)mt, st, sect);
    }
  }

  /* BAT ID lookup */
  if (dvb_bouquets_parse &&
      (tableid == 0x4A || tableid == DVB_FASTSCAN_NIT_BASE)) {
    if ((b = mt->mt_bat) == NULL) {
      b = tvh_calloc(1, sizeof(*b));
      mt->mt_bat = b;
    }
    LIST_FOREACH(bi, &b->bats, link)
      if (bi->nbid == nbid)
        break;
    if (!bi) {
      bi = tvh_calloc(1, sizeof(*bi));
      bi->nbid = nbid;
      TAILQ_INIT(&bi->services);
      TAILQ_INIT(&bi->fservices);
      LIST_INSERT_HEAD(&b->bats, bi, link);
      bi->mm = mm;
    }
    if (!st->working) {
      st->working = 1;
      mt->mt_working++;
      mt->mt_flags |= MT_FASTSWITCH;
    }
    if (tableid == DVB_FASTSCAN_NIT_BASE && bq)
      if (!bq->bq_fastscan_nit && !bq->bq_fastscan_sdt)
        bi = NULL;
  }

  /* Network Descriptors */
  *name   = 0;
  /* (the character set told for the mux counts for the names of its NIT
   * too: an operator that sends Latin-1 without saying so does it there
   * as in its SDT) */
  charset = dvb_charset_find(mn, mm, NULL);
  DVB_DESC_FOREACH(mt, ptr, len, 5, lptr, llen, dtag, dlen, dptr) {
    tvhtrace(mt->mt_subsys, "%s:  dtag %02X dlen %d", mt->mt_name, dtag, dlen);

    switch (dtag) {
      case DVB_DESC_BOUQUET_NAME:
      case DVB_DESC_NETWORK_NAME:
        if (dvb_get_string(name, sizeof(name), dptr, dlen, charset, NULL))
          tvhtrace(mt->mt_subsys, "%s:    %s name error", mt->mt_name, dtag == DVB_DESC_BOUQUET_NAME ? "bouquet" : "network");
        break;
      case DVB_DESC_MULTI_NETWORK_NAME:
        // TODO: implement this?
        break;
      case DVB_DESC_PRIVATE_DATA:
        if (dlen == 4) {
          priv = extract_4byte(dptr);
          tvhtrace(mt->mt_subsys, "%s:    private %08X", mt->mt_name, priv);
        }
        break;
    case DVB_DESC_FREESAT_REGIONS:
#if ENABLE_MPEGTS_DVB
        if (tableid == 0x4A && priv == PRIV_FSAT)
          dvb_freesat_regions(bi, mt, dptr, dlen);
#endif
        break;
    }
  }}

  /* Fastscan */
  if (tableid == DVB_FASTSCAN_NIT_BASE) {
    tvhdebug(mt->mt_subsys, "%s: fastscan %04X (%d) [%s]", mt->mt_name, nbid, nbid, name);
    if (bq && bi) {
      dvb_bouquet_comment(bq, mm);
      bq->bq_fastscan_bi = bi;
    }

  /* BAT */
  } else if (tableid == 0x4A) {
    tvhdebug(mt->mt_subsys, "%s: bouquet %04X (%d) [%s]", mt->mt_name, nbid, nbid, name);
    if (bi && *name)
      strlcpy(bi->name, name, sizeof(bi->name));

  /* NIT */
  } else {
    tvhdebug(mt->mt_subsys, "%s: network %04X (%d) [%s]", mt->mt_name, nbid, nbid, name);
    /* The name of the network of the mux: from the NIT actual alone - a NIT
     * other names another network - and only where a section names one (a
     * NIT of several sections names it in one of them: the others say
     * nothing of the name, they do not take it away). (The network of a
     * feed a sub-mux unpacks is another one: its name is the sub-mux's
     * alone) */
    if (tableid == 0x40 && *name) {
      if (own)
        save |= mpegts_network_set_network_name(mn, name);
      if (mpegts_mux_set_network_name(mm, name))
        idnode_changed(&mm->mm_id);
    }
    if (save)
      idnode_changed(&mn->mn_id);
  }

  /* Transport length */
  DVB_LOOP_FOREACH(mt, ptr, len, 0, lptr, llen, 6) {
    tsid  = extract_tsid(lptr);
    onid  = extract_onid(lptr + 2);

#if ENABLE_MPEGTS_DVB
    /* Create new muxes (auto-discovery) */
    r = dvb_nit_mux(mt, NULL, mm, onid, tsid, lptr, llen, tableid, bi, 1);
    if (r < 0)
      return r;
#endif

    /* Find existing mux */
#if ENABLE_MPEGTS_DVB
    if (tableid == DVB_FASTSCAN_NIT_BASE) {
      mux = dvb_fs_mux_find(mm, onid, tsid);
      if (mux && (mm == mux || mpegts_mux_alive(mux))) {
        r = dvb_nit_mux(mt, mux, mm, onid, tsid, lptr, llen, tableid, bi, 0);
        if (r < 0)
          return r;
      }
    } else
#endif
    LIST_FOREACH(mux, &mn->mn_muxes, mm_network_link) {
      /* (the ids of the transport streams of a feed's network are no ids of
       * this one: the entries of such a NIT are for the sub-mux alone) */
      if (mux->mm_onid == onid && mux->mm_tsid == tsid &&
          (mm == mux || (own && mpegts_mux_alive(mux)))) {
        r = dvb_nit_mux(mt, mux, mm, onid, tsid, lptr, llen, tableid, bi, 0);
        if (r < 0)
          return r;
        if (priv == 0 && priv2)
          priv = priv2;
      }
    }

    if ((tableid == 0x40 || (mn->mn_nid && mn->mn_nid == nbid)) && priv == 0) {
      priv2 = dvb_priv_lookup(mt, lptr, llen);
      if (priv2) {
        tvhtrace(mt->mt_subsys, "%s: using private2 data 0x%08x", mt->mt_name, priv2);
        priv = priv2;
      }
    }
      
    lptr += r;
    llen -= r;
  }

  /* End */
  if (tableid == 0x40 || (mn->mn_nid && mn->mn_nid == nbid))
    eit_nit_callback(mt, nbid, name, priv);

  return dvb_table_end((mpegts_psi_table_t *)mt, st, sect);

dvberr:
  tvhtrace(mt->mt_subsys, "%s: error", mt->mt_name);
  return -1;
}

/**
 * DVB SDT (Service Description Table): the services of the transport
 * stream it comes in, as that stream describes them itself
 */
static int
dvb_sdt_mux
  (mpegts_table_t *mt, mpegts_mux_t *mm, const uint8_t *ptr, int len)
{
  uint32_t priv = 0;
  uint8_t dtag;
  const uint8_t *lptr, *dptr;
  int llen, dlen;
  mpegts_network_t *mn = mm->mm_network;

  tvhdebug(mt->mt_subsys, "%s: mux %s", mt->mt_name, mm->mm_nicename);

  /* Service loop */
  while(len >= 5) {
    mpegts_service_t *s;
    int save = 0, save2 = 0;
    uint16_t service_id                = extract_svcid(ptr);
    int      free_ca_mode              = (ptr[3] >> 4) & 0x1;
    int      stype = 0;
    char     sprov[256], sname[256], sauth[256];
    int      running_status            = (ptr[3] >> 5) & 0x7;
    const char *charset;
    *sprov = *sname = *sauth = 0;
    tvhdebug(mt->mt_subsys, "%s:  sid %04X (%d) running %d free_ca %d",
             mt->mt_name, service_id, service_id, running_status, free_ca_mode);

    /* Initialise the loop */
    DVB_LOOP_INIT(mt, ptr, len, 3, lptr, llen);
  
    /* Find service */
    s       = mpegts_service_find(mm, service_id, 0, 1, &save);
    charset = dvb_charset_find(mn, mm, s);

    if (s) {
      s->s_dvb_own_listed |= MM_OWN_SDT;
      mpegts_service_autoenable(s, "SDT");
    }

    /* Descriptor loop */
    DVB_DESC_EACH(mt, lptr, llen, dtag, dlen, dptr) {
      tvhtrace(mt->mt_subsys, "%s:    dtag %02X dlen %d", mt->mt_name, dtag, dlen);
      switch (dtag) {
        case DVB_DESC_SERVICE:
          if (dvb_desc_service(dptr, dlen, &stype, sprov,
                                sizeof(sprov), sname, sizeof(sname), charset))
            tvhtrace(mt->mt_subsys, "%s:      service name error", mt->mt_name);
          break;
        case DVB_DESC_DEF_AUTHORITY:
          if (dvb_get_string(sauth, sizeof(sauth), dptr, dlen, charset, NULL))
            tvhtrace(mt->mt_subsys, "%s:      auth error", mt->mt_name);
          break;
        case DVB_DESC_PRIVATE_DATA:
          if (dlen == 4) {
            priv = extract_4byte(dptr);
            if (priv && mt->mt_priv == 0) mt->mt_priv = priv;
            tvhtrace(mt->mt_subsys, "%s:  private %08X", mt->mt_name, priv);
          }
          break;
        case DVB_DESC_BSKYB_NVOD:
          if (priv == 2)
            if (dvb_get_string(sname, sizeof(sname), dptr, dlen, charset, NULL))
              tvhtrace(mt->mt_subsys, "%s:      bskyb nvod error", mt->mt_name);
          break;
      }
    }}

    tvhtrace(mt->mt_subsys, "%s:  type %02X (%d) name [%s] provider [%s] def_auth [%s]",
             mt->mt_name, stype, stype, sname, sprov, sauth);
    if (!s) continue;

    /* Update service type */
    if (stype && s->s_dvb_servicetype != stype) {
      int r;
      s->s_dvb_servicetype = stype;
      save = 1;
      tvhtrace(mt->mt_subsys, "%s:    type changed / old %02X (%i)",
               mt->mt_name, s->s_dvb_servicetype, s->s_dvb_servicetype);

      /* Set tvh service type */
      if ((r = dvb_servicetype_lookup(stype)) != -1)
        s->s_servicetype = r;
    }
    
    /* Update CRID authority */
    if (*sauth && strcmp(s->s_dvb_cridauth ?: "", sauth)) {
      tvh_str_update(&s->s_dvb_cridauth, sauth);
      save = 1;
      tvhtrace(mt->mt_subsys, "%s:    cridauth changed", mt->mt_name);
    }

    /* The input thread copies the names with this lock held */
    tvh_mutex_lock(&s->s_stream_mutex);

    /* Update name */
    if (*sname && strcmp(s->s_dvb_svcname ?: "", sname)) {
      tvh_str_update(&s->s_dvb_svcname, sname);
      save2 = 1;
      tvhtrace(mt->mt_subsys, "%s:    name changed", mt->mt_name);
    }
    
    /* Update provider */
    if (*sprov && strcmp(s->s_dvb_provider ?: "", sprov)) {
      tvh_str_update(&s->s_dvb_provider, sprov);
      save2 = 1;
      tvhtrace(mt->mt_subsys, "%s:    provider changed", mt->mt_name);
    }

    /* Update nice name */
    if (save2)
      service_make_nicename((service_t*)s);
    tvh_mutex_unlock(&s->s_stream_mutex);

    if (save2) {
      tvhdebug(mt->mt_subsys, "%s:  nicename %s", mt->mt_name, s->s_nicename);
      /* (a sub-mux may name it anew every few seconds while it runs - a
       * radio station whose RDS name changes: saved once, when it stops) */
      if (mpegts_mux_is_submux(s->s_dvb_mux))
        s->s_dvb_name_unsaved = 1;
      else
        save = 1;
    }

    /* Save details */
    if (save)
      idnode_changed(&s->s_id);
    if (save || save2)
      service_refresh_channel((service_t*)s);
  }

  return 0;

dvberr:
  tvhtrace(mt->mt_subsys, "%s: error", mt->mt_name);
  return -1;
}

/*
 * An SDT actual whose transport stream id is another than the one of the
 * PAT. By its table id it describes the stream it comes in, by its TSID
 * another one - a stream that was put together anew with the SDT left as it
 * was (seen: PAT TSID 5, SDT actual TSID 3238, the same 41 services in
 * both). Waiting for one with the TSID of the PAT, such a mux never had an
 * SDT: no names from its own tables, each scan partial.
 *
 * It is taken as the SDT of the stream when the PAT was read whole, no SDT
 * actual with the TSID of the PAT came, and its sections, all of them, name
 * every service of the PAT. It may name more: a service that is no program
 * of the stream (seen: PAT TSID 50 with the one program 1, SDT actual TSID
 * 1 with the service 1 and a data service 3550 of an IP gateway), which is
 * then a service the SDT lists and the PAT does not, as with any SDT. One
 * that leaves out a service of the PAT is the SDT of another stream. The
 * sections are looked at once for that; then the table starts anew and
 * they are read as the SDT. 0: keep rolling.
 */
static int
dvb_sdt_other_tsid
  (mpegts_table_t *mt, mpegts_mux_t *mm, mpegts_psi_table_state_t *st,
   int sect, uint16_t tsid, const uint8_t *ptr, int len)
{
  mpegts_service_t *s;
  int r, llen, pat = 0, named = 0, others;

  if (!(mm->mm_own_tables & MM_OWN_PAT) || (mm->mm_own_tables & MM_OWN_SDT_TSID))
    return 0;
  if (mm->mm_sdt_cand_tsid != tsid) {
    if (mm->mm_sdt_cand_tsid != MPEGTS_TSID_NONE)
      return 0;
    mm->mm_sdt_cand_tsid = tsid;
    mm->mm_sdt_cand_out = 0;
  }
  if (st->complete)
    return 0;
  while (len >= 5) {
    s = mpegts_service_find(mm, extract_svcid(ptr), 0, 0, NULL);
    if (s && (s->s_dvb_own_listed & MM_OWN_PAT))
      s->s_dvb_sdt_cand = 1;
    else
      mm->mm_sdt_cand_out++;
    llen = ((ptr[3] & 0x0f) << 8) | ptr[4];
    ptr += 5 + llen;
    len -= 5 + llen;
  }
  r = dvb_table_end((mpegts_psi_table_t *)mt, st, sect);
  if (!st->complete)
    return r;
  LIST_FOREACH(s, &mm->mm_services, s_dvb_mux_link) {
    if (s->s_dvb_own_listed & MM_OWN_PAT) {
      pat++;
      named += s->s_dvb_sdt_cand;
    }
    s->s_dvb_sdt_cand = 0;
  }
  others = mm->mm_sdt_cand_out;
  mm->mm_sdt_cand_out = 0;
  if (pat == 0 || named != pat) {
    tvhdebug(mt->mt_subsys, "%s: %s: an SDT actual with the TSID %d (PAT: %d) names %d of the %d services of the PAT and %d others: not its SDT",
             mt->mt_name, mm->mm_nicename, tsid, mm->mm_tsid, named, pat, others);
    return r;
  }
  tvhinfo(mt->mt_subsys, "%s: %s: the SDT actual has the TSID %d, the PAT %d; it names all %d services of the PAT and %d others, and is taken as the SDT of the stream",
          mt->mt_name, mm->mm_nicename, tsid, mm->mm_tsid, pat, others);
  mm->mm_sdt_alias_tsid = tsid;
  /* (its sections are read again, as the SDT now) */
  dvb_table_reset((mpegts_psi_table_t *)mt);
  return 0;
}

int
dvb_sdt_callback
  (mpegts_table_t *mt, const uint8_t *ptr, int len, int tableid)
{
  int r, sect, last, ver, extraid;
  uint16_t onid, tsid;
  mpegts_mux_t     *mm = mt->mt_mux;
  mpegts_psi_table_state_t *st  = NULL;

  /* Begin */
  if (len < 8) return -1;
  tsid    = extract_onid(ptr);
  onid    = extract_tsid(ptr + 5);
  extraid = ((int)onid) << 16 | tsid;
  if (tableid == 0x46) {
    /* The SDT "other" is what this transport stream says about the services
     * of another one. It neither adds nor changes any service there, because
     * only the tables of that stream itself tell which services it has. This
     * view of them is often outdated or that of a single provider, and since
     * every scan here would bring it back, what it creates would never be
     * recognised as gone. It is not tracked either: a scan would have to wait
     * for the tables of all the other transport streams. */
    eit_sdt_callback(mt, mt->mt_priv);
    return -1;
  }
  if (tableid != 0x42) return -1;
  r = dvb_table_begin((mpegts_psi_table_t *)mt, ptr, len,
                      tableid, extraid, 8, &st, &sect, &last, &ver, 0);
  if (r != 1)
    return r;

  /* ID */
  tvhdebug(mt->mt_subsys, "%s: onid %04X (%d) tsid %04X (%d)",
           mt->mt_name, onid, onid, tsid, tsid);

  /* Service descriptors */
  len -= 8;
  ptr += 8;

  /* keep rolling - perhaps PAT was not parsed yet (or it is the SDT of
   * the stream under another TSID) */
  if (mm->mm_tsid != tsid && mm->mm_sdt_alias_tsid != tsid)
    return dvb_sdt_other_tsid(mt, mm, st, sect, tsid, ptr, len);
  if (mm->mm_tsid == tsid) {
    mm->mm_own_tables |= MM_OWN_SDT_TSID;
    /* The services have been listed by the SDT with the other TSID so far.
     * This one lists them anew, even if it has the same version. */
    if (mm->mm_sdt_alias_tsid != MPEGTS_TSID_NONE) {
      mm->mm_sdt_alias_tsid = MPEGTS_TSID_NONE;
      mm->mm_own_sdt_ver = -1;
    }
  }
  /* (not by mm_onid: a NIT that tells another ONID for the transponder
   * than its own SDT does puts that there with every scan) */
  if (mm->mm_sdt_onid != onid) {
    if (mm->mm_sdt_onid != MPEGTS_ONID_NONE)
      mm->mm_own_tables |= MM_OWN_CHANGED;
    mm->mm_sdt_onid = onid;
    idnode_changed(&mm->mm_id);
  }
  mpegts_mux_set_onid(mm, onid);
  /* We are receiving the stream of its services again. */
  if (mm->mm_svc_sure && mm->mm_svc_other && !mpegts_mux_other_stream(mm)) {
    mm->mm_svc_other = 0;
    idnode_changed(&mm->mm_id);
  }
  psi_own_listing(mm, MM_OWN_SDT, &mm->mm_own_sdt_ver, ver);
  r = dvb_sdt_mux(mt, mm, ptr, len);
  if (r)
    return r;

  /* install EIT handlers */
  eit_sdt_callback(mt, mt->mt_priv);

  /* Done */
  r = dvb_table_end((mpegts_psi_table_t *)mt, st, sect);
  if (st->complete)
    mm->mm_own_tables |= MM_OWN_SDT;
  return r;
}

/*
 * ATSC VCT processing
 */
  /* Done */
int
atsc_vct_callback
  (mpegts_table_t *mt, const uint8_t *ptr, int len, int tableid)
{
  int i, j, r, sect, last, ver, extraid, save, dlen;
  int maj, min, count;
  uint16_t tsid, sid, type;
  uint16_t srcid;
  char chname[256];
  const char *x;
  mpegts_mux_t     *mm = mt->mt_mux, *mm_orig = mm;
  mpegts_network_t *mn = mm->mm_network;
  mpegts_service_t *s;
  mpegts_psi_table_state_t *st  = NULL;
  lang_str_t *ls;

  /* Validate */
  if (tableid != 0xc8 && tableid != 0xc9) return -1;

  /* Extra ID */
  if (len < 2) return -1;
  tsid    = extract_tsid(ptr);
  extraid = tsid;

  /* Begin */
  r = dvb_table_begin((mpegts_psi_table_t *)mt, ptr, len,
                      tableid, extraid, 7, &st, &sect, &last, &ver, 0);
  if (r != 1) return r;

  if (mm->mm_tsid == 0 && tsid) {
    if (!LIST_EMPTY(&mm->mm_services)) {
      mm->mm_tsid = tsid;
    } else {
      mpegts_table_t *mt2 = mpegts_table_find(mm, "pat", NULL);
      if (mt2) mpegts_table_reset(mt2);
      return -1;
    }
  }

  mm->mm_tsid_accept_zero_value = 1; /* ohh, we saw that */
  r = mpegts_mux_tsid_check(mm, mt, tsid);
  if (r < 0) return -1;
  if (r > 0) goto end;

  /* # channels */
  count = ptr[6];
  tvhdebug(mt->mt_subsys, "%s: channel count %d", mt->mt_name, count);
  ptr  += 7;
  len  -= 7;
  for (i = 0; i < count && len >= 32; i++) {
    dlen = ((ptr[30] & 0x3) << 8) | ptr[31];
    if (dlen + 32 > len) return -1;

    /* Extract fields */
    atsc_utf16_to_utf8(ptr, 7, chname, sizeof(chname));
    maj  = (ptr[14] & 0xF) << 6 | ptr[15] >> 2;
    min  = (ptr[15] & 0x3) << 2 | ptr[16];
    tsid = extract_tsid(ptr + 22);
    sid  = extract_svcid(ptr + 24);
    type = ptr[27] & 0x3f;
    srcid  = (ptr[28]) << 8 | ptr[29];
    tvhdebug(mt->mt_subsys, "%s: tsid   %04X (%d)", mt->mt_name, tsid, tsid);
    tvhdebug(mt->mt_subsys, "%s: sid    %04X (%d)", mt->mt_name, sid, sid);
    tvhdebug(mt->mt_subsys, "%s: chname %s", mt->mt_name, chname);
    tvhdebug(mt->mt_subsys, "%s: chnum  %d.%d", mt->mt_name, maj, min);
    tvhdebug(mt->mt_subsys, "%s: type   %02X (%d)", mt->mt_name, type, type);
    tvhdebug(mt->mt_subsys, "%s: srcid  %04X (%d)", mt->mt_name, srcid, srcid);
    tvhdebug(mt->mt_subsys, "%s: dlen   %d", mt->mt_name, dlen);

    /* Skip */
    if (type > 3)
      goto next;

    /* Find mux */
    LIST_FOREACH(mm, &mn->mn_muxes, mm_network_link)
      if (mm->mm_tsid == tsid && (mm == mm_orig || mpegts_mux_alive(mm))) {
        /* Find the service */
        save = 0;
        if (!(s = mpegts_service_find(mm, sid, 0, 1, &save)))
          continue;

        for (j = 0; j + 2 <= dlen; ) {
          unsigned int len, tag;
          tag = ptr[32+j];
          len = ptr[33+j];
          if (j + 2 + len > dlen)
            break;
          if (tag == ATSC_DESC_EXT_CHANNEL_NAME) {
            ls = atsc_get_string(ptr + 34 + j, len);
            if (ls) {
              x = lang_str_get(ls, NULL);
              if (x == NULL)
                x = lang_str_get(ls, "eng");
              if (x)
                snprintf(chname, sizeof(chname), "%s", x);
              tvhdebug(mt->mt_subsys, "%s:  extended channel name: '%s' (%d bytes)", mt->mt_name, x, len);
              lang_str_destroy(ls);
            }
          } else {
            tvhdebug(mt->mt_subsys, "%s:  tag 0x%02x, len %d", mt->mt_name, tag, len);
          }
          j += len + 2;
        }

        /* Update */
        if (strcmp(s->s_dvb_svcname ?: "", chname)) {
          tvh_mutex_lock(&s->s_stream_mutex);
          tvh_str_set(&s->s_dvb_svcname, chname);
          tvh_mutex_unlock(&s->s_stream_mutex);
          save = 1;
        }
        if (s->s_dvb_channel_num != maj || s->s_dvb_channel_minor != min) {
          mpegts_network_bouquet_trigger(mn, 0);
          s->s_dvb_channel_num = maj;
          s->s_dvb_channel_minor = min;
          save = 1;
        }
        if (s->s_atsc_source_id != srcid) {
          s->s_atsc_source_id = srcid;
          save = 1;
        }

        /* Save */
        if (save)
          idnode_changed(&s->s_id);
     }

    /* Move on */
next:
    ptr += dlen + 32;
    len -= dlen + 32;
  }

end:
  return dvb_table_end((mpegts_psi_table_t *)mt, st, sect);
}

/*
 * ATSC STT processing
 */
int
atsc_stt_callback
  (mpegts_table_t *mt, const uint8_t *ptr, int len, int tableid)
{
  int r, sect, last, ver, extraid;
  uint32_t systemtime, gps_utc_offset;
  int is_dst;
  mpegts_psi_table_state_t *st  = NULL;

  /* Validate */
  if (tableid != DVB_ATSC_STT_BASE) return -1;

  /* Extra ID */
  if (len < 2) return -1;
  extraid = extract_2byte(ptr);

  /* Begin */
  r = dvb_table_begin((mpegts_psi_table_t *)mt, ptr, len, tableid, extraid, 12,
                      &st, &sect, &last, &ver, 0);
  if (r != 1) return r;

  /* Parse fields */
  systemtime = extract_4byte(ptr + 6);
  gps_utc_offset = ptr[10];
  is_dst = ptr[11] >> 7;

  tvhdebug(mt->mt_subsys, "%s: system_time %d, gps_utc_offset %d, is DST %d",
           mt->mt_name, systemtime, gps_utc_offset, is_dst);

  return dvb_table_end((mpegts_psi_table_t *)mt, st, sect);
}

/*
 * DVB BAT processing
 */
int
dvb_bat_callback
  (mpegts_table_t *mt, const uint8_t *ptr, int len, int tableid)
{
  return dvb_nit_callback(mt, ptr, len, tableid);
}

#if ENABLE_MPEGTS_DVB
static int
dvb_fs_sdt_mux
  ( mpegts_table_t *mt, mpegts_mux_t *mm, mpegts_psi_table_state_t *st,
    const uint8_t *ptr, int len, int discovery, dvb_bat_id_t *bi )
{
  uint16_t onid, tsid, service_id;
  uint8_t dtag;
  int llen, dlen;
  const uint8_t *lptr, *dptr;
  mpegts_network_t *mn;
  mpegts_mux_t *mux;

  while (len > 0) {
    const char *charset;
    char sprov[256] = "", sname[256] = "";
    mpegts_service_t *s;
    int stype = 0, save = 0;

    onid = extract_onid(ptr);
    tsid = extract_tsid(ptr + 2);
    service_id = extract_svcid(ptr + 4);
    /* (ptr[6] << 8) | ptr[7]   - video pid */
    /* (ptr[7] << 8) | ptr[8]   - audio pid */
    /* (ptr[9] << 8) | ptr[10]  - video ecm pid */
    /* (ptr[10] << 8) | ptr[12] - audio ecm pid */
    /* (ptr[14] << 8) | ptr[15] - pcr pid */

    /* Initialise the loop */
    DVB_LOOP_INIT(mt, ptr, len, 16, lptr, llen);

    if (discovery) {
      /* Descriptor loop */
      DVB_DESC_EACH(mt, lptr, llen, dtag, dlen, dptr) {
        switch (dtag) {
          case DVB_DESC_SAT_DEL:
            tvhtrace(mt->mt_subsys, "%s:    dtag %02X dlen %d (discovery) onid %04X (%d) tsid %04X (%d)",
                     mt->mt_name, dtag, dlen, onid, onid, tsid, tsid);
            mux = dvb_desc_sat_del(mt, mm, onid, tsid, dptr, dlen, 1, &dvb_s2_del_none);
            if (mux) {
              mpegts_mux_set_onid(mux, onid);
              mpegts_mux_set_tsid(mux, tsid, 0);
              dvb_fs_mux_add(mt, mm, mux);
            }
            break;
        }
      }}
      continue;
    }

    tvhdebug(mt->mt_subsys, "%s:  service %04X (%d) onid %04X (%d) tsid %04X (%d)",
             mt->mt_name, service_id, service_id, onid, onid, tsid, tsid);

    /* Find existing mux */
    mux = dvb_fs_mux_find(mm, onid, tsid);
    if (mux == NULL) {
      tvhtrace(mt->mt_subsys, "%s:    mux not found", mt->mt_name);
      continue;
    }
    mn = mux->mm_network;

    /* Find service */
    s       = mpegts_service_find(mux, service_id, 0, 1, &save);
    charset = dvb_charset_find(mn, mux, s);

    /* Descriptor loop */
    DVB_DESC_EACH(mt, lptr, llen, dtag, dlen, dptr) {
      tvhtrace(mt->mt_subsys, "%s:    dtag %02X dlen %d", mt->mt_name, dtag, dlen);
      switch (dtag) {
        case DVB_DESC_SERVICE:
          if (dvb_desc_service(dptr, dlen, &stype, sprov,
                               sizeof(sprov), sname, sizeof(sname), charset))
            tvhtrace(mt->mt_subsys, "%s:      service name error", mt->mt_name);
          break;
      }
    }}

    tvhtrace(mt->mt_subsys, "%s:    type %d name [%s] provider [%s]",
             mt->mt_name, stype, sname, sprov);

    if (bi)
      dvb_bat_find_service(bi, s, 0, UINT_MAX);

    /* Update service type */
    if (stype && !s->s_dvb_servicetype) {
      int r;
      s->s_dvb_servicetype = stype;
      save = 1;
      tvhtrace(mt->mt_subsys, "%s:    type changed", mt->mt_name);

      /* Set tvh service type */
      if ((r = dvb_servicetype_lookup(stype)) != -1)
        s->s_servicetype = r;
    }

    /* The input thread copies the names with this lock held */
    tvh_mutex_lock(&s->s_stream_mutex);

    /* Update name */
    if (*sname && strcmp(s->s_dvb_svcname ?: "", sname)) {
      if (!s->s_dvb_svcname) {
        tvh_str_update(&s->s_dvb_svcname, sname);
        save = 1;
        tvhtrace(mt->mt_subsys, "%s:    name changed", mt->mt_name);
      }
    }

    /* Update provider */
    if (*sprov && strcmp(s->s_dvb_provider ?: "", sprov)) {
      if (!s->s_dvb_provider) {
        tvh_str_update(&s->s_dvb_provider, sprov);
        save = 1;
        tvhtrace(mt->mt_subsys, "%s:    provider changed", mt->mt_name);
      }
    }

    /* Update nice name */
    if (save)
      service_make_nicename((service_t*)s);
    tvh_mutex_unlock(&s->s_stream_mutex);

    if (save) {
      tvhdebug(mt->mt_subsys, "%s:  nicename %s", mt->mt_name, s->s_nicename);
      /* Save changes */
      idnode_changed(&s->s_id);
      service_refresh_channel((service_t*)s);
    }

    if (!st->working) {
      st->working = 1;
      mt->mt_working++;
      mt->mt_flags |= MT_FASTSWITCH;
    }
  }

  return 0;

dvberr:
  tvhtrace(mt->mt_subsys, "%s:  error", mt->mt_name);
  return -1;
}


/*
 * DVB fastscan table processing
 */
int
dvb_fs_sdt_callback
  (mpegts_table_t *mt, const uint8_t *ptr, int len, int tableid)
{
  int r, sect, last, ver;
  uint16_t nbid;
  mpegts_mux_t *mm = mt->mt_mux;
  bouquet_t *bq = mt->mt_opaque;
  mpegts_psi_table_state_t *st = NULL;

  /* Fastscan ID */
  if (len < 2) return -1;
  nbid = extract_2byte(ptr);

  /* Begin */
  if (tableid != 0xBD)
    return -1;
  if (bq) {
    if (bq->bq_fastscan_nit)
      return 1;
    if (!bq->bq_fastscan_sdt)
      return 0;
  }
  r = dvb_table_begin((mpegts_psi_table_t *)mt, ptr, len,
                      tableid, nbid, 7, &st, &sect, &last, &ver, 0);
  if (r == 0) {
    mt->mt_working -= st->working;
    st->working = 0;
    if (bq)
      bq->bq_fastscan_sdt = 0;
    mpegts_table_destroy(mt);
  }
  if (r != 1) return r;
  if (len < 5) return -1;
  ptr += 5;
  len -= 5;

  dvb_fs_sdt_mux(mt, mm, st, ptr, len, 1, NULL);
  dvb_fs_sdt_mux(mt, mm, st, ptr, len, 0,
                 bq && bq->bq_fastscan_nit ? bq->bq_fastscan_bi : NULL);

  /* End */
  return dvb_table_end((mpegts_psi_table_t *)mt, st, sect);
}
#endif

/**
 * TDT parser, from ISO 13818-1 and ETSI EN 300 468
 */

static void dvb_time_update(const uint8_t *ptr, const char *srcname)
{
  static int64_t dvb_last_update = 0;
  time_t t;
  if (dvb_last_update == 0 || dvb_last_update + sec2mono(1800) < mclk()) {
    t = dvb_convert_date(ptr, 0);
    if (t > 0) {
      tvhtime_update(t, srcname);
      dvb_last_update = mclk();
    }
  }
}

int
dvb_tdt_callback
  (mpegts_table_t *mt, const uint8_t *ptr, int len, int tableid)
{
  if (len == 5) {
    dvb_time_update(ptr, "TDT");
    mt->mt_incomplete = 0;
    mt->mt_complete = 1;
    mt->mt_finished = 1;
  }
  return 0;
}

/**
 * TOT parser, from ISO 13818-1 and ETSI EN 300 468
 */
int
dvb_tot_callback
  (mpegts_table_t *mt, const uint8_t *ptr, int len, int tableid)
{
  if (len >= 5) {
    dvb_time_update(ptr, "TOT");
    mt->mt_incomplete = 0;
    mt->mt_complete = 1;
    mt->mt_finished = 1;
  }
  return 0;
}

/*
 * Install default table sets
 */

static void
psi_tables_default ( mpegts_mux_t *mm )
{
  mpegts_table_add(mm, DVB_PAT_BASE, DVB_PAT_MASK, dvb_pat_callback,
                   NULL, "pat", LS_TBL_BASE, MT_QUICKREQ | MT_CRC | MT_RECORD,
                   DVB_PAT_PID, MPS_WEIGHT_PAT);
  mpegts_table_add(mm, DVB_CAT_BASE, DVB_CAT_MASK, dvb_cat_callback,
                   NULL, "cat", LS_TBL_BASE, MT_QUICKREQ | MT_CRC, DVB_CAT_PID,
                   MPS_WEIGHT_CAT);
}

#if ENABLE_MPEGTS_DVB
static void
psi_tables_dvb_fastscan( void *aux, bouquet_t *bq, const char *name, int pid )
{
  tvhtrace(LS_FASTSCAN, "adding table %04X (%i) for '%s'", pid, pid, name);
  bq->bq_fastscan_nit = 1;
  bq->bq_fastscan_sdt = 1;
  mpegts_table_add(aux, DVB_FASTSCAN_NIT_BASE, DVB_FASTSCAN_MASK,
                   dvb_nit_callback, bq, "fs_nit", LS_FASTSCAN, MT_CRC, pid,
                   MPS_WEIGHT_NIT2);
  mpegts_table_add(aux, DVB_FASTSCAN_SDT_BASE, DVB_FASTSCAN_MASK,
                   dvb_fs_sdt_callback, bq, "fs_sdt", LS_FASTSCAN, MT_CRC, pid,
                   MPS_WEIGHT_SDT2);
}
#endif

static void
psi_tables_dvb ( mpegts_mux_t *mm )
{
  mpegts_table_add(mm, DVB_NIT_BASE, DVB_NIT_MASK, dvb_nit_callback,
                   NULL, "nit", LS_TBL_BASE, MT_QUICKREQ | MT_CRC | MT_RECORD,
                   DVB_NIT_PID, MPS_WEIGHT_NIT);
  mpegts_table_add(mm, DVB_SDT_BASE, DVB_SDT_MASK, dvb_sdt_callback,
                   NULL, "sdt", LS_TBL_BASE, MT_QUICKREQ | MT_CRC | MT_RECORD,
                   DVB_SDT_PID, MPS_WEIGHT_SDT);
  mpegts_table_add(mm, DVB_BAT_BASE, DVB_BAT_MASK, dvb_bat_callback,
                   NULL, "bat", LS_TBL_BASE, MT_CRC, DVB_BAT_PID, MPS_WEIGHT_BAT);
  /* the time of a broadcast: of a mux at the top, or of an input stream of
   * one; what a sub-mux unpacks (a DAB ensemble, an IP feed) has the clock
   * of its encoder, or a time made of the hour and minute alone */
  if (config.tvhtime_update_enabled && psi_own_si(mm)) {
    mpegts_table_add(mm, DVB_TDT_BASE, DVB_TDT_MASK, dvb_tdt_callback,
                     NULL, "tdt", LS_TBL_TIME, MT_ONESHOT | MT_QUICKREQ | MT_RECORD,
                     DVB_TDT_PID, MPS_WEIGHT_TDT);
    mpegts_table_add(mm, DVB_TOT_BASE, DVB_TOT_MASK, dvb_tot_callback,
                     NULL, "tot", LS_TBL_TIME, MT_ONESHOT | MT_QUICKREQ | MT_CRC | MT_RECORD,
                     DVB_TDT_PID, MPS_WEIGHT_TDT);
  }
#if ENABLE_MPEGTS_DVB
  /* (a sub-mux has the tuning of its transponder: it would read the tables
   * of the transponder's fastscan bouquets, and their marks are shared) */
  if (idnode_is_instance(&mm->mm_id, &dvb_mux_dvbs_class) && psi_own_si(mm)) {
    dvb_mux_conf_t *mc = &((dvb_mux_t *)mm)->lm_tuning;
    if (mc->dmc_fe_type == DVB_TYPE_S)
      dvb_fastscan_each(mm, mc->u.dmc_fe_qpsk.orbital_pos,
                        mc->dmc_fe_freq, mc->u.dmc_fe_qpsk.polarisation, psi_tables_dvb_fastscan);
  }
#endif
}

static void
psi_tables_atsc_c ( mpegts_mux_t *mm )
{
  mpegts_table_add(mm, DVB_VCT_C_BASE, DVB_VCT_MASK, atsc_vct_callback,
                   NULL, "vct", LS_TBL_ATSC, MT_QUICKREQ | MT_CRC | MT_RECORD,
                   DVB_VCT_PID, MPS_WEIGHT_VCT);
    mpegts_table_add(mm, DVB_VCT_T_BASE, DVB_VCT_MASK, atsc_vct_callback,
                   NULL, "vct", LS_TBL_ATSC, MT_QUICKREQ | MT_CRC | MT_RECORD,
                   DVB_VCT_PID, MPS_WEIGHT_VCT);
  mpegts_table_add(mm, DVB_ATSC_STT_BASE, DVB_ATSC_STT_MASK, atsc_stt_callback,
                   NULL, "stt", LS_TBL_ATSC, MT_QUICKREQ | MT_CRC | MT_RECORD,
                   DVB_ATSC_STT_PID, MPS_WEIGHT_STT);
}

static void
psi_tables_atsc_t ( mpegts_mux_t *mm )
{
  mpegts_table_add(mm, DVB_VCT_T_BASE, DVB_VCT_MASK, atsc_vct_callback,
                   NULL, "vct", LS_TBL_ATSC, MT_QUICKREQ | MT_CRC | MT_RECORD,
                   DVB_VCT_PID, MPS_WEIGHT_VCT);
  mpegts_table_add(mm, DVB_ATSC_STT_BASE, DVB_ATSC_STT_MASK, atsc_stt_callback,
                   NULL, "stt", LS_TBL_ATSC, MT_QUICKREQ | MT_CRC | MT_RECORD,
                   DVB_ATSC_STT_PID, MPS_WEIGHT_STT);
}

void
psi_tables_install ( mpegts_input_t *mi, mpegts_mux_t *mm,
                     dvb_fe_delivery_system_t delsys)
{
  if (mi == NULL || mm == NULL)
    return;

  psi_tables_default(mm);

  switch (delsys) {
  case DVB_SYS_DVBC_ANNEX_A:
  case DVB_SYS_DVBC_ANNEX_C:
  case DVB_SYS_DVBT:
  case DVB_SYS_DVBT2:
  case DVB_SYS_DVBS:
  case DVB_SYS_DVBS2:
  case DVB_SYS_ISDBT:
  case DVB_SYS_ISDBC:
  case DVB_SYS_ISDBS:
  case DVB_SYS_DAB:
    psi_tables_dvb(mm);
    break;
  case DVB_SYS_TURBO:
  case DVB_SYS_ATSC:
  case DVB_SYS_ATSCMH:
    psi_tables_atsc_t(mm);
    break;
  case DVB_SYS_DVBC_ANNEX_B:
#if ENABLE_MPEGTS_DVB
    if (idnode_is_instance(&mm->mm_id, &dvb_mux_dvbc_class))
      psi_tables_dvb(mm);
    else
#endif
      psi_tables_atsc_c(mm);
    break;
  case DVB_SYS_NONE:
  case DVB_SYS_SDR:
  case DVB_SYS_DVBH:
  case DVB_SYS_DTMB:
  case DVB_SYS_CMMB:
  case DVB_SYS_DSS:
    break;
  case DVB_SYS_ATSC_ALL:
    psi_tables_atsc_c(mm);
    psi_tables_atsc_t(mm);
    break;
  case DVB_SYS_UNKNOWN:
    psi_tables_dvb(mm);
    psi_tables_atsc_c(mm);
    psi_tables_atsc_t(mm);
    break;
    break;
  }

  mpegts_mux_update_pids(mm);
}
