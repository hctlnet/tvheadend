/*
 *  Tvheadend - DVB Multiplex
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
#include "mpegts_dvb.h"
#include "dvb_modcod.h"
#if ENABLE_LINUXDVB
#include "linuxdvb.h"
#endif
#include "queue.h"
#include "settings.h"
#include "notify.h"
#include "config.h"

#include <sys/types.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <stdlib.h>
#include <dirent.h>
#include <fcntl.h>
#include <math.h>

/* **************************************************************************
 * Class definition
 * *************************************************************************/

static void
dvb_mux_delete ( mpegts_mux_t *mm, int delconf );

extern const idclass_t mpegts_mux_class;

/*
 * Generic
 */

/* Macro to define mux class str get/set */
#define dvb_mux_class_R(c, f, l, t, ...)\
static const void * \
dvb_mux_##c##_class_##l##_get (void *o)\
{\
  dvb_mux_t *lm = o;\
  prop_ptr = dvb_##t##2str(lm->lm_tuning.dmc_fe_##f);\
  return &prop_ptr;\
}\
static int \
dvb_mux_##c##_class_##l##_set (void *o, const void *v)\
{\
  dvb_mux_t *lm = o;\
  lm->lm_tuning.dmc_fe_##f = dvb_str2##t ((const char*)v);\
  return 1;\
}\
static htsmsg_t *\
dvb_mux_##c##_class_##l##_enum (void *o, const char *lang)\
{\
  static const int     t[] = { __VA_ARGS__ };\
  int i;\
  htsmsg_t *m = htsmsg_create_list(), *e;\
  for (i = 0; i < ARRAY_SIZE(t); i++) {\
    e = htsmsg_create_key_val(dvb_##t##2str(t[i]), tvh_gettext_lang(lang, dvb_##t##2str(t[i]))); \
    htsmsg_add_msg(m, NULL, e);\
  }\
  return m;\
}
#define dvb_mux_class_X(c, f, p, l, t, ...)\
static const void * \
dvb_mux_##c##_class_##l##_get (void *o)\
{\
  dvb_mux_t *lm = o;\
  prop_ptr = dvb_##t##2str(lm->lm_tuning.u.dmc_fe_##f.p);\
  return &prop_ptr;\
}\
static int \
dvb_mux_##c##_class_##l##_set (void *o, const void *v)\
{\
  dvb_mux_t *lm = o;\
  lm->lm_tuning.u.dmc_fe_##f.p = dvb_str2##t ((const char*)v);\
  return 1;\
}\
static htsmsg_t *\
dvb_mux_##c##_class_##l##_enum (void *o, const char *lang)\
{\
  static const int     t[] = { __VA_ARGS__ };\
  int i;\
  htsmsg_t *m = htsmsg_create_list(), *e;\
  for (i = 0; i < ARRAY_SIZE(t); i++) {\
    e = htsmsg_create_key_val(dvb_##t##2str(t[i]), tvh_gettext_lang(lang, dvb_##t##2str(t[i]))); \
    htsmsg_add_msg(m, NULL, e);\
  }\
  return m;\
}
#define MUX_PROP_STR(_id, _name, t, l, d)\
  .type  = PT_STR,\
  .id    = _id,\
  .name  = _name,\
  .get   = dvb_mux_##t##_class_##l##_get,\
  .set   = dvb_mux_##t##_class_##l##_set,\
  .list  = dvb_mux_##t##_class_##l##_enum,\
  .def.s = d

static const void *
dvb_mux_class_delsys_get (void *o)
{
  dvb_mux_t *lm = o;
  prop_ptr = dvb_delsys2str(lm->lm_tuning.dmc_fe_delsys);
  return &prop_ptr;
}

static int
dvb_mux_class_delsys_set (void *o, const void *v)
{
  const char *s = v;
  int delsys = dvb_str2delsys(s);
  dvb_mux_t *lm = o;
  if (delsys != lm->lm_tuning.dmc_fe_delsys) {
    lm->lm_tuning.dmc_fe_delsys = dvb_str2delsys(s);
    return 1;
  }
  return 0;
}

const idclass_t dvb_mux_class =
{
  .ic_super      = &mpegts_mux_class,
  .ic_class      = "dvb_mux",
  .ic_caption    = N_("DVB multiplex"),
  .ic_properties = (const property_t[]){
    {}
  }
};

/*
 * DVB-T
 */

dvb_mux_class_X(dvbt, ofdm, bandwidth, bw, bw,
                     DVB_BANDWIDTH_AUTO,  DVB_BANDWIDTH_10_MHZ,
                     DVB_BANDWIDTH_8_MHZ, DVB_BANDWIDTH_7_MHZ,
                     DVB_BANDWIDTH_6_MHZ, DVB_BANDWIDTH_5_MHZ,
                     DVB_BANDWIDTH_1_712_MHZ);
dvb_mux_class_R(dvbt, modulation, qam, qam,
                     DVB_MOD_QAM_AUTO, DVB_MOD_QPSK, DVB_MOD_QAM_16,
                     DVB_MOD_QAM_64, DVB_MOD_QAM_256);
dvb_mux_class_X(dvbt, ofdm, transmission_mode, mode, mode,
                     DVB_TRANSMISSION_MODE_AUTO, DVB_TRANSMISSION_MODE_32K,
                     DVB_TRANSMISSION_MODE_16K, DVB_TRANSMISSION_MODE_8K,
                     DVB_TRANSMISSION_MODE_2K, DVB_TRANSMISSION_MODE_1K);
dvb_mux_class_X(dvbt, ofdm, guard_interval, guard, guard,
                     DVB_GUARD_INTERVAL_AUTO, DVB_GUARD_INTERVAL_1_32,
                     DVB_GUARD_INTERVAL_1_16, DVB_GUARD_INTERVAL_1_8,
                     DVB_GUARD_INTERVAL_1_4, DVB_GUARD_INTERVAL_1_128,
                     DVB_GUARD_INTERVAL_19_128, DVB_GUARD_INTERVAL_19_256);
dvb_mux_class_X(dvbt, ofdm, hierarchy_information, hier, hier,
                     DVB_HIERARCHY_AUTO, DVB_HIERARCHY_NONE,
                     DVB_HIERARCHY_1, DVB_HIERARCHY_2, DVB_HIERARCHY_4);
dvb_mux_class_X(dvbt, ofdm, code_rate_HP, fechi, fechi,
                     DVB_FEC_AUTO, DVB_FEC_1_2, DVB_FEC_2_3, DVB_FEC_3_4,
                     DVB_FEC_3_5,  DVB_FEC_4_5, DVB_FEC_5_6, DVB_FEC_7_8);
dvb_mux_class_X(dvbt, ofdm, code_rate_LP, feclo, feclo,
                     DVB_FEC_AUTO, DVB_FEC_1_2, DVB_FEC_2_3, DVB_FEC_3_4,
                     DVB_FEC_3_5,  DVB_FEC_4_5, DVB_FEC_5_6, DVB_FEC_7_8);

#define dvb_mux_dvbt_class_delsys_get dvb_mux_class_delsys_get
#define dvb_mux_dvbt_class_delsys_set dvb_mux_class_delsys_set

static htsmsg_t *
dvb_mux_dvbt_class_delsys_enum (void *o, const char *lang)
{
  htsmsg_t *list = htsmsg_create_list();
  htsmsg_add_str(list, NULL, dvb_delsys2str(DVB_SYS_DVBT));
  htsmsg_add_str(list, NULL, dvb_delsys2str(DVB_SYS_DVBT2));
  htsmsg_add_str(list, NULL, dvb_delsys2str(DVB_SYS_TURBO));
  return list;
}

static int
dvb_mux_dvbt_class_frequency_set ( void *o, const void *v )
{
  dvb_mux_t *lm = o;
  uint32_t val = *(uint32_t *)v;

  if (val < 1000)
    val *= 1000000;
  else if (val < 1000000)
    val *= 1000;

  if (val != lm->lm_tuning.dmc_fe_freq) {
    lm->lm_tuning.dmc_fe_freq = val;
    return 1;
  }
  return 0;
}

const idclass_t dvb_mux_dvbt_class =
{
  .ic_super      = &dvb_mux_class,
  .ic_class      = "dvb_mux_dvbt",
  .ic_caption    = N_("DVB-T multiplex"),
  .ic_properties = (const property_t[]){
    {
      MUX_PROP_STR("delsys", N_("Delivery system"), dvbt, delsys, "DVB-T"),
      .desc     = N_("The delivery system the mux uses. "
                     "Make sure that your tuner supports the delivery "
                     "system selected here."),
    },
    {
      .type     = PT_U32,
      .id       = "frequency",
      .name     = N_("Frequency (Hz)"),
      .desc     = N_("The frequency of the mux (in Hertz)."),
      .off      = offsetof(dvb_mux_t, lm_tuning.dmc_fe_freq),
      .set      = dvb_mux_dvbt_class_frequency_set,
    },
    {
      MUX_PROP_STR("bandwidth", N_("Bandwidth"), dvbt, bw, N_("AUTO")),
      .desc     = N_("The bandwidth the mux uses. "
                     "If you're not sure of the value leave as AUTO "
                     "but be aware that tuning may fail as some drivers "
                     "do not like the AUTO setting."),
    },
    {
      MUX_PROP_STR("constellation", N_("Constellation"), dvbt, qam, N_("QAM/AUTO")),
      .desc     = N_("The COFDM modulation used by the mux. "
                     "If you're not sure of the value leave as AUTO."),
    },
    {
      MUX_PROP_STR("transmission_mode", N_("Transmission mode"), dvbt, mode, N_("AUTO")),
      .desc     = N_("The transmission/OFDM mode used by the mux. "
                     "If you're not sure of the value leave as AUTO "
                     "but be aware that tuning may fail as some drivers "
                     "do not like the AUTO setting."),
    },
    {
      MUX_PROP_STR("guard_interval", N_("Guard interval"), dvbt, guard, N_("AUTO")),
      .desc     = N_("The guard interval used by the mux. "
                     "If you're not sure of the value leave as AUTO."),
    },
    {
      MUX_PROP_STR("hierarchy", N_("Hierarchy"), dvbt, hier, N_("AUTO")),
      .desc     = N_("The hierarchical modulation used by the mux. "
                     "Most people will not need to change this setting."),
    },
    {
      MUX_PROP_STR("fec_hi", N_("FEC high"), dvbt, fechi, N_("AUTO")),
      .desc     = N_("The forward error correction high value. "
                     "Most people will not need to change this setting."),
    },
    {
      MUX_PROP_STR("fec_lo", N_("FEC low"), dvbt, feclo, N_("AUTO")),
      .desc     = N_("The forward error correction low value. "
                     "Most people will not need to change this setting."),
    },
    {
      .type     = PT_INT,
      .id       = "plp_id",
      .name     = N_("PLP ID"),
      .desc     = N_("The physical layer pipe ID. "
                     "Most people will not need to change this setting."),
      .off      = offsetof(dvb_mux_t, lm_tuning.dmc_fe_stream_id),
      .def.i	= DVB_NO_STREAM_ID_FILTER,
    },
    {}
  }
};

/*
 * DVB-C
 */

dvb_mux_class_R(dvbc, modulation, qam, qam,
                     DVB_MOD_QAM_AUTO, DVB_MOD_QAM_16, DVB_MOD_QAM_32,
                     DVB_MOD_QAM_64, DVB_MOD_QAM_128, DVB_MOD_QAM_256);
dvb_mux_class_X(dvbc, qam, fec_inner, fec, fec,
                     DVB_FEC_AUTO, DVB_FEC_NONE,
                     DVB_FEC_1_2, DVB_FEC_2_3, DVB_FEC_3_4, DVB_FEC_4_5,
                     DVB_FEC_5_6, DVB_FEC_8_9, DVB_FEC_9_10);

#define dvb_mux_dvbc_class_delsys_get dvb_mux_class_delsys_get
#define dvb_mux_dvbc_class_delsys_set dvb_mux_class_delsys_set

static htsmsg_t *
dvb_mux_dvbc_class_delsys_enum (void *o, const char *lang)
{
  htsmsg_t *list = htsmsg_create_list();
  htsmsg_add_str(list, NULL, dvb_delsys2str(DVB_SYS_DVBC_ANNEX_A));
  htsmsg_add_str(list, NULL, dvb_delsys2str(DVB_SYS_DVBC_ANNEX_B));
  htsmsg_add_str(list, NULL, dvb_delsys2str(DVB_SYS_DVBC_ANNEX_C));
  return list;
}

const idclass_t dvb_mux_dvbc_class =
{
  .ic_super      = &dvb_mux_class,
  .ic_class      = "dvb_mux_dvbc",
  .ic_caption    = N_("DVB-C multiplex"),
  .ic_properties = (const property_t[]){
    {
      MUX_PROP_STR("delsys", N_("Delivery system"), dvbc, delsys, "DVB-C"),
      .desc     = N_("The delivery system used by your cable provider."),
    },
    {
      .type     = PT_U32,
      .id       = "frequency",
      .name     = N_("Frequency (Hz)"),
      .desc     = N_("The frequency of the mux (in Hertz)."),
      .off      = offsetof(dvb_mux_t, lm_tuning.dmc_fe_freq),
      .set      = dvb_mux_dvbt_class_frequency_set,
    },
    {
      .type     = PT_U32,
      .id       = "symbolrate",
      .name     = N_("Symbol rate (Sym/s)"),
      .desc     = N_("The symbol rate used on the mux."),
      .off      = offsetof(dvb_mux_t, lm_tuning.u.dmc_fe_qam.symbol_rate),
    },
    {
      MUX_PROP_STR("constellation", N_("Constellation"), dvbc, qam, N_("QAM/AUTO")),
      .desc     = N_("The quadrature amplitude modulation (QAM) used by the mux. "
                     "If you're not sure of the value leave as AUTO."),
    },
    {
      MUX_PROP_STR("fec", N_("FEC"), dvbc, fec, N_("AUTO")),
      .desc     = N_("The forward error correction used on the mux."),
    },
    {
      .type     = PT_INT,
      .id       = "plp_id",
      .name     = N_("PLP ID"),
      .desc     = N_("The physical layer pipe ID. "
                     "Most people will not need to change this setting."),
      .off      = offsetof(dvb_mux_t, lm_tuning.dmc_fe_stream_id),
      .def.i	= DVB_NO_STREAM_ID_FILTER,
    },
    {
      .type     = PT_U32,
      .id       = "data_slice",
      .name     = N_("Data slice"),
      .desc     = N_("Data slice code."),
      .off      = offsetof(dvb_mux_t, lm_tuning.dmc_fe_data_slice),
      .def.u32	= 0,
      .opts     = PO_EXPERT
    },
    {}
  }
};

/*
 * DVB-S
 */

dvb_mux_class_X(dvbs, qpsk, fec_inner, fec, fec,
                     DVB_FEC_AUTO, DVB_FEC_NONE,
                     DVB_FEC_1_2, DVB_FEC_2_3, DVB_FEC_3_4, DVB_FEC_3_5,
                     DVB_FEC_4_5, DVB_FEC_5_6, DVB_FEC_7_8, DVB_FEC_8_9,
                     DVB_FEC_9_10, DVB_FEC_1_3, DVB_FEC_1_4, DVB_FEC_4_15,
                     DVB_FEC_5_9, DVB_FEC_7_9, DVB_FEC_7_15, DVB_FEC_8_15,
                     DVB_FEC_9_20, DVB_FEC_11_15, DVB_FEC_11_20, DVB_FEC_11_45,
                     DVB_FEC_13_18, DVB_FEC_13_45, DVB_FEC_14_45, DVB_FEC_23_36,
                     DVB_FEC_25_36, DVB_FEC_26_45, DVB_FEC_28_45, DVB_FEC_29_45,
                     DVB_FEC_31_45, DVB_FEC_32_45, DVB_FEC_77_90);
dvb_mux_class_R(dvbs, modulation, qam, qam,
                     DVB_MOD_AUTO, DVB_MOD_QPSK, DVB_MOD_QAM_16, DVB_MOD_QAM_1024,
                     DVB_MOD_QAM_4096, DVB_MOD_PSK_8, DVB_MOD_APSK_16, DVB_MOD_APSK_32,
                     DVB_MOD_APSK_64, DVB_MOD_APSK_128, DVB_MOD_APSK_256,
                     DVB_MOD_APSK_8_L, DVB_MOD_APSK_16_L, DVB_MOD_APSK_32_L,
                     DVB_MOD_APSK_64_L, DVB_MOD_APSK_128_L, DVB_MOD_APSK_256_L);
dvb_mux_class_R(dvbs, rolloff, rolloff, rolloff,
                     DVB_HIERARCHY_AUTO, DVB_ROLLOFF_5, DVB_ROLLOFF_10, DVB_ROLLOFF_15,
                     DVB_ROLLOFF_20, DVB_ROLLOFF_25, DVB_ROLLOFF_35);
dvb_mux_class_R(dvbs, pilot, pilot, pilot,
                     DVB_PILOT_AUTO, DVB_PILOT_ON, DVB_PILOT_OFF);
dvb_mux_class_X(dvbs, qpsk, polarisation, polarisation, pol,
                     DVB_POLARISATION_VERTICAL, DVB_POLARISATION_HORIZONTAL,
                     DVB_POLARISATION_CIRCULAR_LEFT, DVB_POLARISATION_CIRCULAR_RIGHT);
dvb_mux_class_R(dvbs, pls_mode, pls_mode, plsmode,
                     DVB_PLS_ROOT, DVB_PLS_GOLD, DVB_PLS_COMBO);

static int
dvb_mux_dvbs_class_frequency_set ( void *o, const void *v )
{
  dvb_mux_t *lm = o;
  uint32_t val = *(uint32_t *)v;

  if (val < 100000)
    val *= 1000;

  if (val != lm->lm_tuning.dmc_fe_freq) {
    lm->lm_tuning.dmc_fe_freq = val;
    return 1;
  }
  return 0;
}

static int
dvb_mux_dvbs_class_symbol_rate_set ( void *o, const void *v )
{
  dvb_mux_t *lm = o;
  uint32_t val = *(uint32_t *)v;

  if (val < 100000)
    val *= 1000;

  if (val != lm->lm_tuning.u.dmc_fe_qpsk.symbol_rate) {
    lm->lm_tuning.u.dmc_fe_qpsk.symbol_rate = val;
    return 1;
  }
  return 0;
}

#define dvb_mux_dvbs_class_delsys_get dvb_mux_class_delsys_get
#define dvb_mux_dvbs_class_delsys_set dvb_mux_class_delsys_set

static htsmsg_t *
dvb_mux_dvbs_class_delsys_enum (void *o, const char *lang)
{
  htsmsg_t *list = htsmsg_create_list();
  htsmsg_add_str(list, NULL, dvb_delsys2str(DVB_SYS_DVBS));
  htsmsg_add_str(list, NULL, dvb_delsys2str(DVB_SYS_DVBS2));
  return list;
}

/* An input stream keeps its own tuning when a lock confirmed it: neither
 * the tuning of its transponder as that locked (dvb_mux_isi_follow) nor
 * what a NIT entry changes at the transponder (dvb_network_isi_retune) goes
 * over it. One rule for both ways a stream follows its transponder. */
int
dvb_mux_isi_own_tuning ( const dvb_mux_t *lm )
{
  return dvb_mux_tuning_trusted(lm);
}

/* what an input stream takes from the tuning of its transponder (what:
 * ISI_RETUNE_...). One function for both ways it follows: its start
 * (dvb_mux_isi_follow) and a NIT entry that changed the transponder
 * (dvb_network_isi_retune) - FEC, modulation and delivery system stay the
 * stream's own on both */
void
dvb_mux_isi_take ( dvb_mux_conf_t *s, const dvb_mux_conf_t *t, int what )
{
  if (what & ISI_RETUNE_FREQ)
    s->dmc_fe_freq = t->dmc_fe_freq;
  if (what & ISI_RETUNE_RATE)
    s->u.dmc_fe_qpsk.symbol_rate = t->u.dmc_fe_qpsk.symbol_rate;
  if (what & ISI_RETUNE_PLS) {
    s->dmc_fe_pls_mode = t->dmc_fe_pls_mode;
    s->dmc_fe_pls_code = t->dmc_fe_pls_code;
  }
  if (what & ISI_RETUNE_PILOT)
    s->dmc_fe_pilot = t->dmc_fe_pilot;
  if (what & ISI_RETUNE_ROLLOFF)
    s->dmc_fe_rolloff = t->dmc_fe_rolloff;
}

void
dvb_mux_isi_follow ( mpegts_mux_t *mm )
{
#if ENABLE_DECAP
  dvb_mux_t *lm = (dvb_mux_t *)mm;
  mpegts_mux_t *parent;
  dvb_mux_conf_t dmc;
  char now[128], then[128];
  const int isi = mpegts_submux_isi(mm);

  if (isi < 0 || (parent = mpegts_submux_parent(mm)) == NULL ||
      !idnode_is_instance(&parent->mm_id, &dvb_mux_dvbs_class))
    return;
  /* the stream it is tuned to is that of its chain, whatever else of its
   * tuning stays its own */
  if (lm->lm_tuning.dmc_fe_stream_id != isi) {
    tvhdebug(LS_MPEGTS, "%s - the stream of its chain: %d (was %d)", mm->mm_nicename,
             isi, lm->lm_tuning.dmc_fe_stream_id);
    lm->lm_tuning.dmc_fe_stream_id = isi;
    idnode_changed(&mm->mm_id);
  }
  /* the transponder is found near the stream's own tuning only (other FEC,
   * delivery system, PLS: a mux of the transponder that never locked, an
   * upstream configuration made one for the NIT entry): the stream follows
   * a tuning that locked, and keeps its own when that locked */
  if (!dvb_mux_tuning_trusted((dvb_mux_t *)parent) || dvb_mux_isi_own_tuning(lm))
    return;
  dmc = lm->lm_tuning;
  dvb_mux_isi_take(&dmc, &((dvb_mux_t *)parent)->lm_tuning, ISI_RETUNE_ALL);
  dmc.dmc_fe_stream_id = isi;
  dvb_mux_conf_str(&dmc, now, sizeof(now));
  dvb_mux_conf_str(&lm->lm_tuning, then, sizeof(then));
  if (strcmp(now, then)) {
    tvhdebug(LS_MPEGTS, "%s - tuning of its transponder: %s (was %s)", mm->mm_nicename, now, then);
    lm->lm_tuning = dmc;
    idnode_changed(&mm->mm_id);
  }
#endif
}

/* the stream type of MATYPE-1 (bits 7-6) */
static const char *
dvb_matype_stream_type ( int matype )
{
  switch ((matype >> 6) & 3) {
  case 3: return "TS";
  case 2: return "GSE-HEM";
  default: return "generic";
  }
}

static const void *
dvb_mux_dvbs_class_matype_get ( void *o )
{
  const dvb_mux_t *lm = o;

  if (lm->lm_matype < 0)
    prop_sbuf[0] = '\0';
  else
    snprintf(prop_sbuf, PROP_SBUF_LEN, "0x%02X (%s, %s)", lm->lm_matype,
             lm->lm_matype & 0x20 ? "single stream" : "multistream",
             dvb_matype_stream_type(lm->lm_matype));
  return &prop_sbuf_ptr;
}

/* ---- the MODCODs a transponder was seen with (lm_modcods) ---- */

#define DVB_MUX_MODCOD_KEEP (DVB_MUX_MODCOD_DAYS * 86400)

/* the MODCODs seen last longer ago than DVB_MUX_MODCOD_DAYS go: 1 when one did */
static int
dvb_mux_modcods_expire ( dvb_mux_t *lm, time_t now )
{
  int i, k = 0, gone = 0;

  for (i = 0; i < lm->lm_nmodcods; i++) {
    if (now - lm->lm_modcods[i].seen > DVB_MUX_MODCOD_KEEP) {
      gone = 1;
      continue;
    }
    lm->lm_modcods[k++] = lm->lm_modcods[i];
  }
  lm->lm_nmodcods = k;
  return gone;
}

void
dvb_mux_modcods_seen
  ( mpegts_mux_t *mm, const uint8_t *codes, const uint16_t *fracs, int n, int list )
{
  struct dvb_mux_modcod *e;
  dvb_mux_t *lm;
  time_t now = gclk();
  int i, k, j, save;

  /* (a sub-mux: the carrier is that of its transponder) */
  while (mm && mpegts_mux_is_submux(mm))
    mm = mpegts_submux_parent(mm);
  if (mm == NULL || !idnode_is_instance(&mm->mm_id, &dvb_mux_dvbs_class))
    return;
  lm = (dvb_mux_t *)mm;
  save = dvb_mux_modcods_expire(lm, now);
  /* the tuner's list tells an ACM/VCM carrier: what was taken for one of
   * constant coding goes; such a carrier is not taken for one of constant
   * coding again (a list of a tune can still be empty) */
  for (i = 0; !list && i < lm->lm_nmodcods; i++)
    if (lm->lm_modcods[i].list) {
      n = 0;
      break;
    }
  for (i = k = 0; i < lm->lm_nmodcods; i++) {
    if (list && !lm->lm_modcods[i].list) {
      save = 1;
      continue;
    }
    lm->lm_modcods[k++] = lm->lm_modcods[i];
  }
  lm->lm_nmodcods = k;
  /* (shares are those of this tune: one it did not see has none now) */
  for (k = 0; n > 0 && k < lm->lm_nmodcods; k++) {
    for (i = 0; i < n && codes[i] != lm->lm_modcods[k].code; i++);
    if (i == n && lm->lm_modcods[k].frac) {
      if (lm->lm_modcods[k].frac >= 20)
        save = 1;
      lm->lm_modcods[k].frac = 0;
    }
  }
  for (i = 0; i < n; i++) {
    /* (one the table does not know - dummy frames, reserved, VL-SNR, DSS -
     * says nothing of what the carrier needs) */
    if (dvb_modcod_find(codes[i]) == NULL)
      continue;
    for (k = 0; k < lm->lm_nmodcods && lm->lm_modcods[k].code != codes[i]; k++);
    if (k == lm->lm_nmodcods) {
      /* a new one (all places taken: the one seen longest ago makes room) */
      if (k == DVB_MUX_MODCODS) {
        for (k = 0, j = 1; j < lm->lm_nmodcods; j++)
          if (lm->lm_modcods[j].seen < lm->lm_modcods[k].seen)
            k = j;
      } else {
        lm->lm_nmodcods++;
      }
      lm->lm_modcods[k].code = codes[i];
      lm->lm_modcods[k].frac = 0;
      tvhdebug(LS_MPEGTS, "%s - MODCOD %s seen (%d.%d %%%s)", mm->mm_nicename,
               dvb_modcod_find(codes[i])->name, fracs[i] / 10, fracs[i] % 10,
               list ? "" : ", constant coding");
      save = 1;
    } else if (abs((int)lm->lm_modcods[k].frac - (int)fracs[i]) >= 20) {
      save = 1;
    }
    e = &lm->lm_modcods[k];
    e->list = list;
    e->frac = fracs[i];
    e->seen = now;
  }
  /* written when that changed (a new one, a share 2 % off), else now and
   * then - not every few seconds - so that the time seen keeps up */
  if (save || now - lm->lm_modcods_saved >= 6 * 3600) {
    lm->lm_modcods_saved = now;
    idnode_changed(&mm->mm_id);
  }
}

int
dvb_mux_cn_need ( const dvb_mux_t *lm, int *from_tuning )
{
  const dvb_modcod_t *mc;
  time_t now = gclk();
  int i, need = INT_MIN;

  if (from_tuning)
    *from_tuning = 0;
  for (i = 0; i < lm->lm_nmodcods; i++)
    if (now - lm->lm_modcods[i].seen <= DVB_MUX_MODCOD_KEEP &&
        (mc = dvb_modcod_find(lm->lm_modcods[i].code)) != NULL && mc->need > need)
      need = mc->need;
  /* (none seen - the mux never locked: its tuning tells the MODCOD, of an
   * ACM/VCM carrier only a nominal one) */
  if (need == INT_MIN &&
      (mc = dvb_modcod_find(dvb_modcod_of_tuning(lm->lm_tuning.dmc_fe_delsys,
                                                 lm->lm_tuning.dmc_fe_modulation,
                                                 lm->lm_tuning.u.dmc_fe_qpsk.fec_inner))) != NULL) {
    need = mc->need;
    if (from_tuning)
      *from_tuning = 1;
  }
  return need;
}

/* the worst MODCOD kept (the one that needs the most C/N), NULL none */
static const dvb_modcod_t *
dvb_mux_modcod_worst ( const dvb_mux_t *lm )
{
  const dvb_modcod_t *mc, *worst = NULL;
  int i;

  for (i = 0; i < lm->lm_nmodcods; i++)
    if ((mc = dvb_modcod_find(lm->lm_modcods[i].code)) != NULL &&
        (worst == NULL || mc->need > worst->need))
      worst = mc;
  return worst;
}

/* saved as "<code hex>:<per mille>:<time seen>:<l list, c constant coding>"
 * separated by blanks */
static const void *
dvb_mux_dvbs_class_modcods_seen_get ( void *o )
{
  const dvb_mux_t *lm = o;
  size_t l = 0;
  int i;

  prop_sbuf[0] = '\0';
  for (i = 0; i < lm->lm_nmodcods && l < PROP_SBUF_LEN; i++)
    tvh_strlcatf(prop_sbuf, PROP_SBUF_LEN, l, "%s%02X:%u:%"PRId64":%c", i ? " " : "",
                 lm->lm_modcods[i].code, lm->lm_modcods[i].frac, (int64_t)lm->lm_modcods[i].seen,
                 lm->lm_modcods[i].list ? 'l' : 'c');
  return &prop_sbuf_ptr;
}

static int
dvb_mux_dvbs_class_modcods_seen_set ( void *o, const void *v )
{
  dvb_mux_t *lm = o;
  const char *s = v;
  unsigned code, frac;
  int64_t seen;
  char src;
  int n = 0, used;

  lm->lm_nmodcods = 0;
  while (s && n < DVB_MUX_MODCODS &&
         sscanf(s, " %x:%u:%"SCNd64":%c%n", &code, &frac, &seen, &src, &used) == 4) {
    if (code < 0x100 && frac <= 1000 && dvb_modcod_find(code)) {
      lm->lm_modcods[n].code = code;
      lm->lm_modcods[n].list = src == 'l';
      lm->lm_modcods[n].frac = frac;
      lm->lm_modcods[n].seen = seen;
      n++;
    }
    s += used;
  }
  lm->lm_nmodcods = n;
  dvb_mux_modcods_expire(lm, gclk());
  return 1;
}

/* the MODCODs kept, the largest share at the last tune first: "QPSK 1/2
 * 74.0 %, 8PSK 3/5 2.1 %", then those a later tune did not see, with the
 * date they were seen: "32APSK 3/4 (12.12.)" */
static const void *
dvb_mux_dvbs_class_modcods_get ( void *o )
{
  const dvb_mux_t *lm = o;
  int order[DVB_MUX_MODCODS], i, j, t;
  time_t now = gclk();
  size_t l = 0;
  char date[16];
  struct tm tm;

  for (i = 0; i < lm->lm_nmodcods; i++)
    order[i] = i;
  for (i = 1; i < lm->lm_nmodcods; i++)
    for (j = i; j > 0 && lm->lm_modcods[order[j]].frac > lm->lm_modcods[order[j - 1]].frac; j--) {
      t = order[j]; order[j] = order[j - 1]; order[j - 1] = t;
    }
  prop_sbuf[0] = '\0';
  for (i = 0; i < lm->lm_nmodcods && l < PROP_SBUF_LEN; i++) {
    const struct dvb_mux_modcod *e = &lm->lm_modcods[order[i]];
    const dvb_modcod_t *mc = dvb_modcod_find(e->code);
    date[0] = '\0';
    if (e->frac == 0 && localtime_r(&e->seen, &tm)) {
      if (now - e->seen > 86400)
        strftime(date, sizeof(date), " (%d.%m.)", &tm);
      else
        strftime(date, sizeof(date), " (%H:%M)", &tm);
    }
    if (e->frac)
      tvh_strlcatf(prop_sbuf, PROP_SBUF_LEN, l, "%s%s %u.%u %%", i ? ", " : "",
                   mc ? mc->name : "?", e->frac / 10, e->frac % 10);
    else
      tvh_strlcatf(prop_sbuf, PROP_SBUF_LEN, l, "%s%s%s", i ? ", " : "", mc ? mc->name : "?", date);
  }
  return &prop_sbuf_ptr;
}

static const void *
dvb_mux_dvbs_class_modcod_worst_get ( void *o )
{
  const dvb_modcod_t *mc = dvb_mux_modcod_worst(o);

  strlcpy(prop_sbuf, mc ? mc->name : "", PROP_SBUF_LEN);
  return &prop_sbuf_ptr;
}

/* dB; 0: none known (no MODCOD of the table needs exactly 0.00 dB). A
 * sub-mux that is not tuned itself (one taken out of the BBFrames or a
 * stream of its transponder): the MODCODs its frames come in are those of
 * its transponder, and its tuning is none to go by */
static const void *
dvb_mux_dvbs_class_cn_need_get ( void *o )
{
  static double need;
  int n = dvb_mux_own_tune((mpegts_mux_t *)o) ? dvb_mux_cn_need(o, NULL) : INT_MIN;

  need = n == INT_MIN ? 0 : n / 100.0;
  return &need;
}

/* ---- the carrier the values of the ways are of (lm_way_carrier) ---- */

static struct dvb_mux_carrier
dvb_mux_carrier ( const dvb_mux_t *lm )
{
  return (struct dvb_mux_carrier){
    .freq = lm->lm_tuning.dmc_fe_freq,
    .sr   = lm->lm_tuning.u.dmc_fe_qpsk.symbol_rate,
    .pol  = lm->lm_tuning.u.dmc_fe_qpsk.polarisation,
    .pos  = lm->lm_tuning.u.dmc_fe_qpsk.orbital_pos
  };
}

void
dvb_mux_ways_check ( mpegts_mux_t *mm )
{
  struct dvb_mux_carrier was, now;
  dvb_mux_t *lm;
  uint32_t sr;

  if (!idnode_is_instance(&mm->mm_id, &dvb_mux_dvbs_class))
    return;
  lm = (dvb_mux_t *)mm;
  /* (a blind tune moved the mux and has not locked: the values stay those
   * of the carrier the mux had, because it returns to that carrier when the
   * blind tune finds nothing) */
  if (dvb_mux_blind_moved(lm))
    return;
  was = lm->lm_way_carrier;
  now = dvb_mux_carrier(lm);
  lm->lm_way_carrier = now;
  sr = MIN(was.sr, now.sr);
  /* (circular: the NIT's L and the H of a blindscan are one side) */
  if (was.freq == 0 ||
      (was.pos == now.pos &&
       (was.pol == now.pol || dvb_polarisation_same_side(was.pol, now.pol)) &&
       deltaU32(was.freq, now.freq) <= dvb_carrier_tolerance(sr, 250) &&
       deltaU32(was.sr, now.sr) <= sr / 10))
    return;
  tvhdebug(LS_MPEGTS, "%s - tuned to another carrier, what was measured through its ways goes",
           mm->mm_nicename);
  memset(mm->mm_path, 0, sizeof(mm->mm_path));
  memset(mm->mm_path_nolock, 0, sizeof(mm->mm_path_nolock));
  memset(mm->mm_path_locked, 0, sizeof(mm->mm_path_locked));
  memset(lm->lm_cn, 0, sizeof(lm->lm_cn));
  memset(lm->lm_q, 0, sizeof(lm->lm_q));
  lm->lm_nmodcods = 0;
}

static void
dvb_mux_dvbs_class_changed ( idnode_t *in )
{
  dvb_mux_ways_check((mpegts_mux_t *)in);
}

/* ---- the C/N measured through each way (lm_cn) ---- */

/* a mean of so many samples at least: the tuner looks every 1-2 s (the
 * status period, a look skipped now and then), from 1 s after the carrier
 * was found - a scan through a good way stays some 6 s after the lock
 * (seen: 2-3 samples) */
#define DVB_MUX_CN_MIN_SAMPLES 2

void
dvb_mux_cn_seen ( mpegts_mux_t *mm, int path, int cn, int fec, int n )
{
  struct dvb_mux_cn *c;
  dvb_mux_t *lm;
  time_t now = gclk();
  int save = 0;

  if (path <= MM_PATH_NONE || path >= MM_PATHS ||
      (fec != DVB_MUX_CN_NOCARRIER && fec != DVB_MUX_CN_NOLOCK && n < DVB_MUX_CN_MIN_SAMPLES))
    return;
  /* (a sub-mux: the carrier is that of its transponder) */
  while (mm && mpegts_mux_is_submux(mm))
    mm = mpegts_submux_parent(mm);
  if (mm == NULL || !idnode_is_instance(&mm->mm_id, &dvb_mux_dvbs_class))
    return;
  lm = (dvb_mux_t *)mm;
  dvb_mux_ways_check(mm);
  c = &lm->lm_cn[path];
  if (fec == DVB_MUX_CN_NOCARRIER || fec == DVB_MUX_CN_NOLOCK) {
    if (c->last_fec != fec)
      save = 1;
    c->last = 0;
    c->last_fec = fec;
    c->last_t = now;
    goto end;
  }
  /* The value is written when it has changed by 0.2 dB or when the FEC has
   * gained or lost its lock, but at most once a minute, as both follow the
   * weather during a tune. Otherwise it is written now and then, so that its
   * time keeps up. */
  if (c->last_t == 0 ||
      ((c->saved_fec != fec || abs(c->saved - cn) >= 20) && now - lm->lm_cn_saved >= 60))
    save = 1;
  c->last = cn;
  c->last_fec = fec;
  c->last_t = now;
  /* the best of the last days (an older one goes: a dish moved since, the
   * weather of then) */
  if (c->best_t == 0 || now - c->best_t > DVB_MUX_MODCOD_KEEP || cn > c->best) {
    if (c->best_t == 0 || abs(c->best - cn) >= 20)
      save = 1;
    c->best = cn;
    c->best_t = now;
  }
end:
  if (save || now - lm->lm_cn_saved >= 6 * 3600) {
    lm->lm_cn_saved = now;
    c->saved = c->last;
    c->saved_fec = c->last_fec;
    idnode_changed(&mm->mm_id);
  }
}

/* saved: "<last>:<fec 0|1>:<time>:<best>:<time>", 0.01 dB; "" none */
static const void *
dvb_mux_cn_saved_get ( const dvb_mux_t *lm, int path )
{
  const struct dvb_mux_cn *c = &lm->lm_cn[path];

  if (c->last_t == 0)
    prop_sbuf[0] = '\0';
  else
    snprintf(prop_sbuf, PROP_SBUF_LEN, "%d:%d:%"PRId64":%d:%"PRId64, c->last, c->last_fec,
             (int64_t)c->last_t, c->best, (int64_t)c->best_t);
  return &prop_sbuf_ptr;
}

static int
dvb_mux_cn_saved_set ( dvb_mux_t *lm, int path, const char *s )
{
  struct dvb_mux_cn *c = &lm->lm_cn[path];
  int last, fec, best;
  int64_t lt, bt;

  memset(c, 0, sizeof(*c));
  if (s && sscanf(s, "%d:%d:%"SCNd64":%d:%"SCNd64, &last, &fec, &lt, &best, &bt) == 5) {
    c->last = c->saved = last;
    c->last_fec = c->saved_fec =
      fec >= 0 && fec <= DVB_MUX_CN_NOLOCK ? fec : DVB_MUX_CN_NOFEC;
    c->last_t = lt;
    c->best = best;
    c->best_t = bt;
  }
  return 1;
}

static int
dvb_mux_q_bad_within ( const struct dvb_mux_q *q, int64_t seconds )
{
  return q->verdict == DVB_MUX_Q_BAD && gclk() - q->t < seconds;
}

/* Whether a verdict "bad" on the way holds. It does not if it is so old that
 * the reception may be different by now (no client has taken the way since, so
 * nothing has measured it), unless the data through the other way are bad at
 * present: the transponder itself may send them with errors then, and its
 * clients would be sent from one way to the other every day for nothing. In
 * that case, the C/N decides (dvb_mux_path_cn_better) */
static int
dvb_mux_q_is_bad ( const dvb_mux_t *lm, int path )
{
  const struct dvb_mux_q *q = &lm->lm_q[path];
  int other = path == MM_PATH_FIXED ? MM_PATH_ROTOR : MM_PATH_FIXED;

  return dvb_mux_q_bad_within(q, DVB_MUX_Q_BAD_AGE) ||
         (dvb_mux_q_bad_within(q, DVB_MUX_Q_BOTH_AGE) &&
          dvb_mux_q_bad_within(&lm->lm_q[other], DVB_MUX_Q_BAD_AGE));
}

static const void *
dvb_mux_dvbs_class_cn_fixed_saved_get ( void *o )
  { return dvb_mux_cn_saved_get(o, MM_PATH_FIXED); }
static int
dvb_mux_dvbs_class_cn_fixed_saved_set ( void *o, const void *v )
  { return dvb_mux_cn_saved_set(o, MM_PATH_FIXED, v); }
static const void *
dvb_mux_dvbs_class_cn_rotor_saved_get ( void *o )
  { return dvb_mux_cn_saved_get(o, MM_PATH_ROTOR); }
static int
dvb_mux_dvbs_class_cn_rotor_saved_set ( void *o, const void *v )
  { return dvb_mux_cn_saved_set(o, MM_PATH_ROTOR, v); }

/* for the scan result of the web interface: the C/N of each way the
 * network of the mux is received through (its satconf elements) -
 * "<way>:<state>[:<0.01 dB>]" each, way f (the fixed dish) or r (the
 * rotor), state l (the FEC locked), n (it did not), c (no carrier), u (a
 * carrier, the demodulator did not lock on it) or -
 * (none measured); "" no way (no satconf has the network) */
static const void *
dvb_mux_dvbs_class_cn_scan_get ( void *o )
{
  const dvb_mux_t *lm = o;
  const struct dvb_mux_cn *c;
  size_t l = 0;
  int paths = 0, p;

#if ENABLE_LINUXDVB
  paths = linuxdvb_path_of_network(lm->mm_network);
#endif
  prop_sbuf[0] = '\0';
  for (p = MM_PATH_FIXED; p < MM_PATHS; p++) {
    if (!(paths & (1 << p)))
      continue;
    c = &lm->lm_cn[p];
    tvh_strlcatf(prop_sbuf, PROP_SBUF_LEN, l, "%s%c:", l ? " " : "", p == MM_PATH_ROTOR ? 'r' : 'f');
    if (c->last_t == 0)
      tvh_strlcatf(prop_sbuf, PROP_SBUF_LEN, l, "-");
    else if (c->last_fec == DVB_MUX_CN_NOCARRIER)
      tvh_strlcatf(prop_sbuf, PROP_SBUF_LEN, l, "c");
    else if (c->last_fec == DVB_MUX_CN_NOLOCK)
      tvh_strlcatf(prop_sbuf, PROP_SBUF_LEN, l, "u");
    else
      tvh_strlcatf(prop_sbuf, PROP_SBUF_LEN, l, "%c:%d", c->last_fec == DVB_MUX_CN_FEC ? 'l' : 'n', c->last);
    /* (":b": the data through the way are bad - after a field of the
     * value, empty without one) */
    if (dvb_mux_q_is_bad(lm, p))
      tvh_strlcatf(prop_sbuf, PROP_SBUF_LEN, l, "%s:b",
                   c->last_t && c->last_fec != DVB_MUX_CN_NOCARRIER &&
                   c->last_fec != DVB_MUX_CN_NOLOCK ? "" : ":");
  }
  return &prop_sbuf_ptr;
}

/* both ways in words: "fixed dish 7.2 dB, no FEC lock (15.12. 10:36), best
 * 7.9 dB (14.12.); rotor 12.2 dB (15.12. 10:51)" */
static const void *
dvb_mux_dvbs_class_cn_ways_get ( void *o )
{
  static const char *names[MM_PATHS] = { [MM_PATH_FIXED] = "fixed dish", [MM_PATH_ROTOR] = "rotor" };
  const dvb_mux_t *lm = o;
  const struct dvb_mux_cn *c;
  char t1[24], t2[24];
  struct tm tm;
  size_t l = 0;
  int p, first = 1;

  prop_sbuf[0] = '\0';
  for (p = MM_PATH_FIXED; p < MM_PATHS; p++) {
    c = &lm->lm_cn[p];
    if (c->last_t == 0 || names[p] == NULL)
      continue;
    t1[0] = t2[0] = '\0';
    if (localtime_r(&c->last_t, &tm))
      strftime(t1, sizeof(t1), "%d.%m. %H:%M", &tm);
    if (localtime_r(&c->best_t, &tm))
      strftime(t2, sizeof(t2), "%d.%m.", &tm);
    if (c->last_fec == DVB_MUX_CN_NOCARRIER || c->last_fec == DVB_MUX_CN_NOLOCK)
      tvh_strlcatf(prop_sbuf, PROP_SBUF_LEN, l, "%s%s %s (%s)", first ? "" : "; ", names[p],
                   c->last_fec == DVB_MUX_CN_NOLOCK ? "no lock" : "no carrier", t1);
    else
      tvh_strlcatf(prop_sbuf, PROP_SBUF_LEN, l, "%s%s %.1f dB%s (%s)", first ? "" : "; ", names[p],
                   c->last / 100.0, c->last_fec == DVB_MUX_CN_FEC ? "" : ", no FEC lock", t1);
    if (c->best_t && c->best - (c->last_fec >= DVB_MUX_CN_NOCARRIER ? INT16_MIN : c->last) >= 10)
      tvh_strlcatf(prop_sbuf, PROP_SBUF_LEN, l, ", best %.1f dB (%s)", c->best / 100.0, t2);
    first = 0;
  }
  return &prop_sbuf_ptr;
}

/* ---- the data through each way (lm_q) ---- */

static const char *dvb_mux_q_way_names[MM_PATHS] = {
  [MM_PATH_FIXED] = "fixed dish", [MM_PATH_ROTOR] = "rotor"
};

int
dvb_mux_quality_seen ( mpegts_mux_t *mm, int path, const dvb_path_meter_t *m )
{
  struct dvb_mux_q *q;
  dvb_mux_t *lm;
  time_t now = gclk();
  int verdict, was_bad, save = 0;

  if (path <= MM_PATH_NONE || path >= MM_PATHS || m->n == 0)
    return 0;
  /* (a sub-mux: the data come through its transponder) */
  while (mm && mpegts_mux_is_submux(mm))
    mm = mpegts_submux_parent(mm);
  if (mm == NULL || !idnode_is_instance(&mm->mm_id, &dvb_mux_dvbs_class))
    return 0;
  lm = (dvb_mux_t *)mm;
  dvb_mux_ways_check(mm);
  q = &lm->lm_q[path];
  was_bad = dvb_mux_q_is_bad(lm, path);
  verdict = dvb_path_meter_verdict(m, config.path_bad_windows,
                                   q->verdict == DVB_MUX_Q_BAD && !was_bad ? DVB_MUX_Q_UNKNOWN :
                                                                             q->verdict, q->data);
  if (verdict != q->verdict || (verdict == DVB_MUX_Q_BAD && !was_bad)) {
    if (verdict == DVB_MUX_Q_BAD || was_bad)
      tvhinfo(LS_MPEGTS, "%s - data through the %s: errors in %d of the last %d windows of %d s "
              "(%u packets each) - %s",
              mm->mm_nicename, dvb_mux_q_way_names[path], dvb_path_meter_bad(m->bits, m->n), m->n,
              DVB_MUX_Q_WINDOW, dvb_path_meter_data(m),
              verdict == DVB_MUX_Q_BAD ? "bad, clients take the other way" : "good again");
    q->verdict = verdict;
    q->verdict_t = now;
    save = 1;
  }
  /* (of a bad one the most: what lifts it is measured by that) */
  if (verdict != DVB_MUX_Q_BAD)
    q->data = 0;
  else if (!was_bad || dvb_path_meter_data(m) > q->data)
    q->data = dvb_path_meter_data(m);
  q->bits = m->bits;
  q->n = m->n;
  q->t = now;
  if (save || now - lm->lm_q_saved >= 6 * 3600) {
    lm->lm_q_saved = now;
    idnode_changed(&mm->mm_id);
  }
  return verdict == DVB_MUX_Q_BAD && !was_bad;
}

int
dvb_mux_path_bad_data ( const mpegts_mux_t *mm, int path )
{
  if (config.path_bad_windows <= 0 || path <= MM_PATH_NONE || path >= MM_PATHS)
    return 0;
  while (mm && mpegts_mux_is_submux(mm))
    mm = mpegts_submux_parent(mm);
  if (mm == NULL || !idnode_is_instance((idnode_t *)&mm->mm_id, &dvb_mux_dvbs_class))
    return 0;
  return dvb_mux_q_is_bad((const dvb_mux_t *)mm, path);
}

int
dvb_mux_path_cn_better ( const mpegts_mux_t *mm, int path, int other )
{
  const struct dvb_mux_cn *c, *c2;
  const dvb_mux_t *lm;
  int need;

  if (path <= MM_PATH_NONE || path >= MM_PATHS || other <= MM_PATH_NONE || other >= MM_PATHS)
    return 0;
  while (mm && mpegts_mux_is_submux(mm))
    mm = mpegts_submux_parent(mm);
  if (mm == NULL || !idnode_is_instance((idnode_t *)&mm->mm_id, &dvb_mux_dvbs_class))
    return 0;
  lm = (const dvb_mux_t *)mm;
  c = &lm->lm_cn[path];
  c2 = &lm->lm_cn[other];
  if (c->last_t == 0 || c->last_fec != DVB_MUX_CN_FEC || c2->last_t == 0 ||
      c->last - c2->last < DVB_MUX_CN_BETTER)
    return 0;
  need = dvb_mux_cn_need(lm, NULL);
  return need == INT_MIN || c2->last < need;
}

int
dvb_mux_path_locked ( const mpegts_mux_t *mm, int path )
{
  const struct dvb_mux_cn *c;

  if (path <= MM_PATH_NONE || path >= MM_PATHS)
    return 0;
  while (mm && mpegts_mux_is_submux(mm))
    mm = mpegts_submux_parent(mm);
  if (mm == NULL || !idnode_is_instance((idnode_t *)&mm->mm_id, &dvb_mux_dvbs_class))
    return 0;
  c = &((const dvb_mux_t *)mm)->lm_cn[path];
  return c->last_t != 0 && c->last_fec == DVB_MUX_CN_FEC;
}

/* saved: "<verdict>:<windows with errors>:<windows>:<time>:<verdict time>:
 * <packets per window of a bad verdict>" (the last one is newer); "" none */
static const void *
dvb_mux_q_saved_get ( const dvb_mux_t *lm, int path )
{
  const struct dvb_mux_q *q = &lm->lm_q[path];

  if (q->t == 0)
    prop_sbuf[0] = '\0';
  else
    snprintf(prop_sbuf, PROP_SBUF_LEN, "%d:%d:%d:%"PRId64":%"PRId64":%u", q->verdict, q->bits, q->n,
             (int64_t)q->t, (int64_t)q->verdict_t, q->data);
  return &prop_sbuf_ptr;
}

static int
dvb_mux_q_saved_set ( dvb_mux_t *lm, int path, const char *s )
{
  struct dvb_mux_q *q = &lm->lm_q[path];
  int verdict, bits, n;
  int64_t t, vt;
  uint32_t data = 0;

  memset(q, 0, sizeof(*q));
  if (s && sscanf(s, "%d:%d:%d:%"SCNd64":%"SCNd64":%u", &verdict, &bits, &n, &t, &vt, &data) >= 5) {
    q->verdict = verdict >= DVB_MUX_Q_UNKNOWN && verdict <= DVB_MUX_Q_BAD ? verdict : DVB_MUX_Q_UNKNOWN;
    q->bits = bits & ((1 << DVB_MUX_Q_WINDOWS) - 1);
    q->n = MIN(MAX(n, 0), DVB_MUX_Q_WINDOWS);
    q->t = t;
    q->verdict_t = vt;
    q->data = data;
    /* (made of windows without a stream, as they counted once) */
    if (q->verdict == DVB_MUX_Q_BAD && data == 0)
      memset(q, 0, sizeof(*q));
  }
  return 1;
}

static const void *
dvb_mux_dvbs_class_q_fixed_saved_get ( void *o )
  { return dvb_mux_q_saved_get(o, MM_PATH_FIXED); }
static int
dvb_mux_dvbs_class_q_fixed_saved_set ( void *o, const void *v )
  { return dvb_mux_q_saved_set(o, MM_PATH_FIXED, v); }
static const void *
dvb_mux_dvbs_class_q_rotor_saved_get ( void *o )
  { return dvb_mux_q_saved_get(o, MM_PATH_ROTOR); }
static int
dvb_mux_dvbs_class_q_rotor_saved_set ( void *o, const void *v )
  { return dvb_mux_q_saved_set(o, MM_PATH_ROTOR, v); }

/* both ways in words: "fixed dish bad since 16.12. 09:10 (errors in 6 of 6
 * windows, 16.12. 09:11); rotor good (0 of 6, 16.12. 08:22)" */
static const void *
dvb_mux_dvbs_class_q_ways_get ( void *o )
{
  static const char *verdicts[] = { "no verdict", "good", "bad" };
  const dvb_mux_t *lm = o;
  const struct dvb_mux_q *q;
  char t1[24], t2[24];
  struct tm tm;
  size_t l = 0;
  int p;

  prop_sbuf[0] = '\0';
  for (p = MM_PATH_FIXED; p < MM_PATHS; p++) {
    q = &lm->lm_q[p];
    if (q->t == 0 || dvb_mux_q_way_names[p] == NULL)
      continue;
    t1[0] = t2[0] = '\0';
    if (localtime_r(&q->t, &tm))
      strftime(t1, sizeof(t1), "%d.%m. %H:%M", &tm);
    if (q->verdict_t && localtime_r(&q->verdict_t, &tm))
      strftime(t2, sizeof(t2), "%d.%m. %H:%M", &tm);
    tvh_strlcatf(prop_sbuf, PROP_SBUF_LEN, l, "%s%s %s", l ? "; " : "", dvb_mux_q_way_names[p],
                 q->verdict == DVB_MUX_Q_BAD && !dvb_mux_q_is_bad(lm, p) ? "bad, too long ago to count," :
                 verdicts[q->verdict <= DVB_MUX_Q_BAD ? q->verdict : 0]);
    if (q->verdict != DVB_MUX_Q_UNKNOWN && t2[0])
      tvh_strlcatf(prop_sbuf, PROP_SBUF_LEN, l, " since %s", t2);
    tvh_strlcatf(prop_sbuf, PROP_SBUF_LEN, l, " (errors in %d of %d windows, %s)",
                 dvb_path_meter_bad(q->bits, q->n), q->n, t1);
  }
  return &prop_sbuf_ptr;
}

/* tuned for its BBFrames: what is shown and saved is what holds - not what
 * a scan tries until the frames confirmed it (lm_frames_trial) */
static const void *
dvb_mux_dvbs_class_frames_get ( void *o )
{
  static int frames;
  const dvb_mux_t *lm = o;

  frames = lm->lm_frames && !lm->lm_frames_trial;
  return &frames;
}

static int
dvb_mux_dvbs_class_frames_set ( void *o, const void *v )
{
  dvb_mux_t *lm = o;
  const int frames = !!*(const int *)v;

  if (frames == (lm->lm_frames && !lm->lm_frames_trial))
    return 0;
  lm->lm_frames = frames;
  lm->lm_frames_trial = 0;
  return 1;
}

/* the stream id of an input stream of a transponder is that of its chain
 * ("bbf-ts stream=<n>", which the BBFrames take): another one is not
 * taken - the chain is what is changed. (At the load the stream follows
 * the chain whatever order they come in: dvb_network_isi_load) */
static int
dvb_mux_dvbs_class_stream_id_set ( void *o, const void *v )
{
  dvb_mux_t *lm = o;
  const int id = *(const int *)v;
  const int isi = mpegts_submux_isi((mpegts_mux_t *)lm);

  if (id == lm->lm_tuning.dmc_fe_stream_id)
    return 0;
  if (isi >= 0 && id != isi) {
    if (!lm->mm_in_load)
      tvhwarn(LS_MPEGTS, "%s - the stream id of an input stream is that of its chain (%d), "
              "%d is not taken", lm->mm_nicename ?: "", isi, id);
    return 0;
  }
  lm->lm_tuning.dmc_fe_stream_id = id;
  return 1;
}

static const void *
dvb_mux_dvbs_class_orbital_get ( void *o )
{
  static char buf[16], *s = buf;
  dvb_mux_t *lm = o;
  if (lm->lm_tuning.u.dmc_fe_qpsk.orbital_pos == INT_MAX)
    buf[0] = '\0';
  else
    dvb_sat_position_to_str(lm->lm_tuning.u.dmc_fe_qpsk.orbital_pos, buf, sizeof(buf));
  return &s;
}

static int
dvb_mux_dvbs_class_orbital_set ( void *o, const void *s )
{
  dvb_mux_t *lm = o;
  int pos;

  pos = dvb_sat_position_from_str((const char *)s);

  if (pos != lm->lm_tuning.u.dmc_fe_qpsk.orbital_pos) {
    lm->lm_tuning.u.dmc_fe_qpsk.orbital_pos = pos;
    return 1;
  }
  return 0;
}

const idclass_t dvb_mux_dvbs_class =
{
  .ic_super      = &dvb_mux_class,
  .ic_class      = "dvb_mux_dvbs",
  .ic_caption    = N_("DVB-S multiplex"),
  .ic_changed    = dvb_mux_dvbs_class_changed,
  .ic_properties = (const property_t[]){
    {
      MUX_PROP_STR("delsys", N_("Delivery system"), dvbs, delsys, "DVB-S"),
      .desc     = N_("The delivery system used by your provider."),
    },
    {
      .type     = PT_U32,
      .id       = "frequency",
      .name     = N_("Frequency (kHz)"),
      .desc     = N_("The frequency of the mux/transponder in Hertz."),
      .off      = offsetof(dvb_mux_t, lm_tuning.dmc_fe_freq),
      .set      = dvb_mux_dvbs_class_frequency_set,
    },
    {
      .type     = PT_U32,
      .id       = "symbolrate",
      .name     = N_("Symbol rate (Sym/s)"),
      .desc     = N_("The symbol rate used on the mux/transponder."),
      .off      = offsetof(dvb_mux_t, lm_tuning.u.dmc_fe_qpsk.symbol_rate),
      .set      = dvb_mux_dvbs_class_symbol_rate_set,
    },
    {
      MUX_PROP_STR("polarisation", N_("Polarization"), dvbs, polarisation, NULL),
      .desc     = N_("The polarization used on the mux."),
    },
    {
      MUX_PROP_STR("modulation", N_("Modulation"), dvbs, qam, NULL),
      .desc     = N_("The modulation used on the mux."),
    },
    {
      MUX_PROP_STR("fec", N_("FEC"), dvbs, fec, "AUTO"),
      .desc     = N_("The forward error correction. "
                     "Most people will not need to change this setting."),
    },
    {
      MUX_PROP_STR("rolloff", N_("Rolloff"), dvbs, rolloff, "AUTO"),
      .desc     = N_("The rolloff used on the mux."),
      .opts     = PO_ADVANCED,
    },
    {
      MUX_PROP_STR("pilot", N_("Pilot"), dvbs, pilot, "AUTO"),
      .desc     = N_("Enable/disable pilot tone."),
      .opts     = PO_ADVANCED,
    },
    {
      .type     = PT_INT,
      .id       = "stream_id",
      .name     = N_("ISI (Stream ID)"),
      .desc     = N_("The stream ID used for the mux."),
      .off      = offsetof(dvb_mux_t, lm_tuning.dmc_fe_stream_id),
      .set      = dvb_mux_dvbs_class_stream_id_set,
      .def.i	= DVB_NO_STREAM_ID_FILTER,
      .opts     = PO_EXPERT
    },
    {
      MUX_PROP_STR("pls_mode", N_("PLS mode"), dvbs, pls_mode, "ROOT"),
      .desc     = N_("The Physical Layer Scrambling (PLS) mode "
                     "used on the mux."),
      .opts     = PO_EXPERT,
    },
    {
      .type     = PT_U32,
      .id       = "pls_code",
      .name     = N_("PLS code"),
      .desc     = N_("The Physical Layer Scrambling (PLS) code "
                     "used on the mux."),
      .off      = offsetof(dvb_mux_t, lm_tuning.dmc_fe_pls_code),
      .def.u32	= 1,
      .opts     = PO_EXPERT
    },
    {
      .type     = PT_BOOL,
      .id       = "frames",
      .name     = N_("Tune for BBFrames"),
      .desc     = N_("The tuner delivers the baseband frames of the "
                     "transponder in place of a transport stream: what "
                     "its sub-muxes are unpacked from (the input streams "
                     "of a multistream transponder, GSE, a transport "
                     "stream in generic frames). Needs a tuner whose "
                     "driver puts them out."),
      .get      = dvb_mux_dvbs_class_frames_get,
      .set      = dvb_mux_dvbs_class_frames_set,
      .opts     = PO_EXPERT
    },
    {
      .type     = PT_STR,
      .id       = "matype",
      .name     = N_("MATYPE"),
      .desc     = N_("The MATYPE of the stream the tuner locked at this "
                     "tune (DVB-S2): single or several input streams, a "
                     "transport stream or not. A scan tunes a transponder "
                     "for its BBFrames by it."),
      .get      = dvb_mux_dvbs_class_matype_get,
      .opts     = PO_EXPERT | PO_RDONLY | PO_NOSAVE
    },
    {
      .type     = PT_STR,
      .id       = "modcods",
      .name     = N_("MODCODs"),
      .desc     = N_("The modulations and code rates seen on the "
                     "transponder in the last 30 days, with their share of "
                     "the frames when each was seen last (a date: not seen "
                     "for a day). An ACM/VCM carrier: the list of the "
                     "tuner (Neumo driver), also of frames it could not "
                     "decode; others: the one the tuner locked to."),
      .get      = dvb_mux_dvbs_class_modcods_get,
      .opts     = PO_EXPERT | PO_RDONLY | PO_NOSAVE
    },
    {
      .type     = PT_STR,
      .id       = "modcod_worst",
      .name     = N_("Worst MODCOD"),
      .desc     = N_("Of the MODCODs seen in the last 30 days the one that "
                     "needs the most C/N."),
      .get      = dvb_mux_dvbs_class_modcod_worst_get,
      .opts     = PO_EXPERT | PO_RDONLY | PO_NOSAVE
    },
    {
      .type     = PT_DBL,
      .id       = "cn_need",
      .name     = N_("C/N needed"),
      .desc     = N_("The C/N (Es/N0, dB) the worst MODCOD needs to be "
                     "received quasi error free, by the ETSI tables, before "
                     "any margin of the tuner: APSK through the non-linear "
                     "amplifier of a satellite. None seen yet (the mux never "
                     "locked): that of the MODCOD of its tuning. 0: none "
                     "known, and for a sub-mux that is not tuned itself (its "
                     "transponder tells it)."),
      .get      = dvb_mux_dvbs_class_cn_need_get,
      .opts     = PO_EXPERT | PO_RDONLY | PO_NOSAVE
    },
    {
      .type     = PT_STR,
      .id       = "cn_ways",
      .name     = N_("C/N per way"),
      .desc     = N_("The C/N (Es/N0) the tuner measured through each way "
                     "(the fixed dish, the rotor) at the last tune through "
                     "it - any tune, the mean over it, also when the FEC did "
                     "not lock -, when; and the best of a tune in the last "
                     "30 days."),
      .get      = dvb_mux_dvbs_class_cn_ways_get,
      .opts     = PO_EXPERT | PO_RDONLY | PO_NOSAVE
    },
    {
      .type     = PT_STR,
      .id       = "cn_scan",
      .name     = N_("C/N per way (short)"),
      .desc     = N_("The C/N per way as the scan result shows it: "
                     "\"<way>:<state>[:<0.01 dB>]\" for each way of the "
                     "network, way f (fixed dish) or r (rotor), state l (FEC "
                     "locked), n (not locked), c (no carrier), u (a carrier, "
                     "no lock of the demodulator), - (none measured); "
                     "\":b\" behind a way with bad data (after an empty "
                     "value field where it has no value)."),
      .get      = dvb_mux_dvbs_class_cn_scan_get,
      .opts     = PO_EXPERT | PO_RDONLY | PO_NOSAVE | PO_HIDDEN
    },
    {
      .type     = PT_STR,
      .id       = "q_ways",
      .name     = N_("Data per way"),
      .desc     = N_("The data errors through each way (the fixed dish, "
                     "the rotor) at the last tune through it: in how many "
                     "of its last windows of 10 seconds, when; and the "
                     "verdict on the way since when - a bad way is not "
                     "taken by viewers and recordings while the other one "
                     "is not bad too (General: Bad data of a way)."),
      .get      = dvb_mux_dvbs_class_q_ways_get,
      .opts     = PO_EXPERT | PO_RDONLY | PO_NOSAVE
    },
    {
      .type     = PT_STR,
      .id       = "q_fixed_saved",
      .name     = N_("Data fixed dish (saved)"),
      .get      = dvb_mux_dvbs_class_q_fixed_saved_get,
      .set      = dvb_mux_dvbs_class_q_fixed_saved_set,
      /* (writable: "" forgets the verdict on the way) */
      .opts     = PO_STATE | PO_EXPERT | PO_HIDDEN
    },
    {
      .type     = PT_STR,
      .id       = "q_rotor_saved",
      .name     = N_("Data rotor (saved)"),
      .get      = dvb_mux_dvbs_class_q_rotor_saved_get,
      .set      = dvb_mux_dvbs_class_q_rotor_saved_set,
      /* (writable: "" forgets the verdict on the way) */
      .opts     = PO_STATE | PO_EXPERT | PO_HIDDEN
    },
    {
      .type     = PT_STR,
      .id       = "cn_fixed_saved",
      .name     = N_("C/N fixed dish (saved)"),
      .get      = dvb_mux_dvbs_class_cn_fixed_saved_get,
      .set      = dvb_mux_dvbs_class_cn_fixed_saved_set,
      /* (writable: "" forgets what was measured through the way) */
      .opts     = PO_STATE | PO_EXPERT | PO_HIDDEN
    },
    {
      .type     = PT_STR,
      .id       = "cn_rotor_saved",
      .name     = N_("C/N rotor (saved)"),
      .get      = dvb_mux_dvbs_class_cn_rotor_saved_get,
      .set      = dvb_mux_dvbs_class_cn_rotor_saved_set,
      /* (writable: "" forgets what was measured through the way) */
      .opts     = PO_STATE | PO_EXPERT | PO_HIDDEN
    },
    {
      .type     = PT_STR,
      .id       = "modcods_seen",
      .name     = N_("MODCODs seen (saved)"),
      .desc     = N_("The MODCODs as they are saved: number, share in per "
                     "mille, time seen."),
      .get      = dvb_mux_dvbs_class_modcods_seen_get,
      .set      = dvb_mux_dvbs_class_modcods_seen_set,
      .opts     = PO_STATE | PO_EXPERT | PO_RDONLY | PO_HIDDEN
    },
    {
      .type     = PT_U32,
      .id       = "lnb_ref",
      .name     = N_("LNB reference frequency (kHz)"),
      .desc     = N_("If this mux is a reference carrier for the LNB "
                     "alignment, the frequency at which it is transmitted. "
                     "The alignment measures how far off this frequency the "
                     "mux is received. Enter the published frequency, not one "
                     "that was measured with an LNB that has not been aligned. "
                     "Set it to 0 if the mux is not a reference carrier."),
      .off      = offsetof(dvb_mux_t, lm_lnb_ref),
      .opts     = PO_EXPERT,
    },
    {
      .type     = PT_TIME,
      .id       = "tuning_ok",
      .name     = N_("Tuning confirmed"),
      .desc     = N_("When a tune with the present tuning parameters last "
                     "locked. The NIT does not change such parameters, nor "
                     "adds another mux for the carrier, unless tunes failed "
                     "for a day after that."),
      .off      = offsetof(dvb_mux_t, lm_tuning_ok),
      .opts     = PO_STATE | PO_RDONLY | PO_EXPERT,
    },
    {
      .type     = PT_TIME,
      .id       = "tuning_failed_first",
      .name     = N_("Tuning failed since"),
      .off      = offsetof(dvb_mux_t, lm_tuning_failed_first),
      .opts     = PO_STATE | PO_RDONLY | PO_HIDDEN | PO_NOUI,
    },
    {
      .type     = PT_TIME,
      .id       = "tuning_failed",
      .name     = N_("Tuning failed last"),
      .off      = offsetof(dvb_mux_t, lm_tuning_failed),
      .opts     = PO_STATE | PO_RDONLY | PO_HIDDEN | PO_NOUI,
    },
    {
      .type     = PT_U32,
      .id       = "tuning_ok_key",
      .name     = N_("Tuning confirmed (key)"),
      .off      = offsetof(dvb_mux_t, lm_tuning_ok_key),
      .opts     = PO_STATE | PO_RDONLY | PO_HIDDEN | PO_NOUI,
    },
    {
      .type     = PT_INT,
      .id       = "tuning_ok_src",
      .name     = N_("Tuning confirmed (source)"),
      .off      = offsetof(dvb_mux_t, lm_tuning_ok_src),
      .opts     = PO_STATE | PO_RDONLY | PO_HIDDEN | PO_NOUI,
    },
    {
      .type     = PT_STR,
      .id       = "orbital",
      .name     = N_("Orbital position"),
      .desc     = N_("The orbital position of the satellite the mux is on."),
      .set      = dvb_mux_dvbs_class_orbital_set,
      .get      = dvb_mux_dvbs_class_orbital_get,
      .opts     = PO_ADVANCED | PO_RDONLY
    },
    {
      .type     = PT_U32,
      .id       = "dvb_satip_dvbc_freq",
      .name     = N_("SAT>IP DVB-C frequency (Hz)"),
      .off      = offsetof(dvb_mux_t, mm_dvb_satip_dvbc_freq),
      .desc     = N_("For example: 312000000. This frequency is 312MHz."),
      .opts     = PO_ADVANCED
    },
    {
      .type     = PT_U32,
      .id       = "dvb_satip_dvbt_freq",
      .name     = N_("SAT>IP DVB-T frequency (Hz)"),
      .off      = offsetof(dvb_mux_t, mm_dvb_satip_dvbt_freq),
      .desc     = N_("For example: 312000000. This frequency is 312MHz."),
      .opts     = PO_ADVANCED
    },
    {
      .type     = PT_U32,
      .id       = "dvb_satip_dvbs_freq",
      .name     = N_("SAT>IP DVB-S frequency (kHz)"),
      .off      = offsetof(dvb_mux_t, mm_dvb_satip_dvbs_freq),
      .desc     = N_("Virtual DVB-S frequency in kHz for SAT>IP clients. "
                     "When set, SAT>IP clients tune to this mux using "
                     "this frequency instead of the real transponder frequency. "
                     "Required for DVB-S2X MIS muxes sharing the same "
                     "physical frequency with different ISI values. "
                     "Example: 10701000 (= 10701 MHz)."),
      .opts     = PO_ADVANCED
    },
    {}
  }
};

/*
 * ATSC-T
 */

#define dvb_mux_atsc_t_class_delsys_get dvb_mux_class_delsys_get
#define dvb_mux_atsc_t_class_delsys_set dvb_mux_class_delsys_set

static htsmsg_t *
dvb_mux_atsc_t_class_delsys_enum (void *o, const char *lang)
{
  htsmsg_t *list = htsmsg_create_list();
  htsmsg_add_str(list, NULL, dvb_delsys2str(DVB_SYS_ATSC));
  htsmsg_add_str(list, NULL, dvb_delsys2str(DVB_SYS_ATSCMH));
  return list;
}

dvb_mux_class_R(atsc_t, modulation, qam, qam,
                     DVB_MOD_QAM_AUTO, DVB_MOD_QAM_256, DVB_MOD_VSB_8);

const idclass_t dvb_mux_atsc_t_class =
{
  .ic_super      = &dvb_mux_class,
  .ic_class      = "dvb_mux_atsc_t",
  .ic_caption    = N_("ATSC-T multiplex"),
  .ic_properties = (const property_t[]){
    {
      MUX_PROP_STR("delsys", N_("Delivery system"), atsc_t, delsys, "ATSC-T"),
      .desc     = N_("The delivery system used by your provider."),
    },
    {
      .type     = PT_U32,
      .id       = "frequency",
      .name     = N_("Frequency (Hz)"),
      .desc     = N_("The frequency of the mux (in Hertz)."),
      .off      = offsetof(dvb_mux_t, lm_tuning.dmc_fe_freq),
      .set      = dvb_mux_dvbt_class_frequency_set,
    },
    {
      MUX_PROP_STR("modulation", N_("Modulation"), atsc_t, qam, N_("QAM/AUTO")),
      .desc     = N_("The modulation used on the mux."),
    },
    {}
  }
};

/*
 * ATSC-C
 */

#define dvb_mux_atsc_c_class_delsys_get dvb_mux_class_delsys_get
#define dvb_mux_atsc_c_class_delsys_set dvb_mux_class_delsys_set

static htsmsg_t *
dvb_mux_atsc_c_class_delsys_enum (void *o, const char *lang)
{
  htsmsg_t *list = htsmsg_create_list();
  htsmsg_add_str(list, NULL, dvb_delsys2str(DVB_SYS_DVBC_ANNEX_B));
  return list;
}

const idclass_t dvb_mux_atsc_c_class =
{
  .ic_super      = &dvb_mux_class,
  .ic_class      = "dvb_mux_atsc_c",
  .ic_caption    = N_("ATSC-C multiplex"),
  .ic_properties = (const property_t[]){
    {
      MUX_PROP_STR("delsys", N_("Delivery system"), atsc_c, delsys, "ATSC-C"),
      .desc     = N_("The delivery system used by your provider."),
    },
    {
      .type     = PT_U32,
      .id       = "frequency",
      .name     = N_("Frequency (Hz)"),
      .desc     = N_("The frequency of the mux (in Hertz)."),
      .off      = offsetof(dvb_mux_t, lm_tuning.dmc_fe_freq),
      .set      = dvb_mux_dvbt_class_frequency_set,
    },
    {
      .type     = PT_U32,
      .id       = "symbolrate",
      .name     = N_("Symbol rate (Sym/s)"),
      .desc     = N_("The symbol rate."),
      .off      = offsetof(dvb_mux_t, lm_tuning.u.dmc_fe_qam.symbol_rate),
    },
    {
      MUX_PROP_STR("constellation", N_("Constellation"), dvbc, qam, N_("QAM/AUTO")),
      .desc     = N_("The quadrature amplitude modulation (QAM) used by the mux. "
                     "If you're not sure of the value leave as AUTO."),
    },
    {
      MUX_PROP_STR("fec", N_("FEC"), dvbc, fec, N_("AUTO")),
      .desc     = N_("The forward error correction used on the mux."),
    },
    {}
  }
};

/*
 * CableCARD
 */
const idclass_t dvb_mux_cablecard_class =
{
  .ic_super      = &dvb_mux_class,
  .ic_class      = "dvb_mux_cablecard",
  .ic_caption    = N_("CableCARD multiplex"),
  .ic_properties = (const property_t[]){
    {
      .type = PT_U32,
      .id   = "vchan",
      .name = N_("Channel"),
      .desc = N_("The channel on the cable provider's network."),
      .off  = offsetof(dvb_mux_t, lm_tuning.u.dmc_fe_cablecard.vchannel),
    },
    {
      .type = PT_U32,
      .id   = "frequency",
      .name = N_("Frequency (Hz)"),
      .desc = N_("The frequency of the mux (in Hertz)."),
      .off  = offsetof(dvb_mux_t, lm_tuning.dmc_fe_freq),
      .opts = PO_RDONLY,
    },
    {
      .type = PT_STR,
      .id   = "vchan_name",
      .name = N_("Callsign"),
      .desc = N_("The channel's name or callsign as set by the cable provider."),
      .off  = offsetof(dvb_mux_t, lm_tuning.u.dmc_fe_cablecard.name),
      .opts = PO_RDONLY,
    },
    {}
  }
};

/*
 * ISDB-T
 */

#define dvb_mux_isdb_t_class_delsys_get dvb_mux_class_delsys_get
#define dvb_mux_isdb_t_class_delsys_set dvb_mux_class_delsys_set

static htsmsg_t *
dvb_mux_isdb_t_class_delsys_enum (void *o, const char *lang)
{
  htsmsg_t *list = htsmsg_create_list();
  htsmsg_add_str(list, NULL, dvb_delsys2str(DVB_SYS_ISDBT));
  return list;
}

dvb_mux_class_X(isdb_t, isdbt, bandwidth, bw, bw,
                     DVB_BANDWIDTH_AUTO,  DVB_BANDWIDTH_10_MHZ,
                     DVB_BANDWIDTH_8_MHZ, DVB_BANDWIDTH_7_MHZ,
                     DVB_BANDWIDTH_6_MHZ, DVB_BANDWIDTH_5_MHZ,
                     DVB_BANDWIDTH_1_712_MHZ);
dvb_mux_class_X(isdb_t, isdbt, guard_interval, guard, guard,
                     DVB_GUARD_INTERVAL_AUTO, DVB_GUARD_INTERVAL_1_32,
                     DVB_GUARD_INTERVAL_1_16, DVB_GUARD_INTERVAL_1_8,
                     DVB_GUARD_INTERVAL_1_4, DVB_GUARD_INTERVAL_1_128,
                     DVB_GUARD_INTERVAL_19_128, DVB_GUARD_INTERVAL_19_256);
dvb_mux_class_X(isdb_t, isdbt, layers[0].modulation, isdbt_mod_a, qam,
                     DVB_MOD_QAM_AUTO, DVB_MOD_QPSK, DVB_MOD_QAM_16,
                     DVB_MOD_QAM_64, DVB_MOD_QAM_256);
dvb_mux_class_X(isdb_t, isdbt, layers[0].fec, isdbt_fec_a, fec,
                     DVB_FEC_AUTO, DVB_FEC_NONE,
                     DVB_FEC_1_2, DVB_FEC_2_3, DVB_FEC_3_4, DVB_FEC_4_5,
                     DVB_FEC_5_6, DVB_FEC_8_9, DVB_FEC_9_10);
dvb_mux_class_X(isdb_t, isdbt, layers[1].modulation, isdbt_mod_b, qam,
                     DVB_MOD_QAM_AUTO, DVB_MOD_QPSK, DVB_MOD_QAM_16,
                     DVB_MOD_QAM_64, DVB_MOD_QAM_256);
dvb_mux_class_X(isdb_t, isdbt, layers[1].fec, isdbt_fec_b, fec,
                     DVB_FEC_AUTO, DVB_FEC_NONE,
                     DVB_FEC_1_2, DVB_FEC_2_3, DVB_FEC_3_4, DVB_FEC_4_5,
                     DVB_FEC_5_6, DVB_FEC_8_9, DVB_FEC_9_10);
dvb_mux_class_X(isdb_t, isdbt, layers[2].modulation, isdbt_mod_c, qam,
                     DVB_MOD_QAM_AUTO, DVB_MOD_QPSK, DVB_MOD_QAM_16,
                     DVB_MOD_QAM_64, DVB_MOD_QAM_256);
dvb_mux_class_X(isdb_t, isdbt, layers[2].fec, isdbt_fec_c, fec,
                     DVB_FEC_AUTO, DVB_FEC_NONE,
                     DVB_FEC_1_2, DVB_FEC_2_3, DVB_FEC_3_4, DVB_FEC_4_5,
                     DVB_FEC_5_6, DVB_FEC_8_9, DVB_FEC_9_10);

const idclass_t dvb_mux_isdb_t_class =
{
  .ic_super      = &dvb_mux_class,
  .ic_class      = "dvb_mux_isdbt",
  .ic_caption    = N_("ISDB-T multiplex"),
  .ic_properties = (const property_t[]){
    {
      MUX_PROP_STR("delsys", N_("Delivery system"), isdb_t, delsys, "ISDB-T"),
      .desc     = N_("The delivery system used by your provider."),
    },
    {
      .type     = PT_U32,
      .id       = "frequency",
      .name     = N_("Frequency (Hz)"),
      .desc     = N_("The frequency of the mux (in Hertz)."),
      .off      = offsetof(dvb_mux_t, lm_tuning.dmc_fe_freq),
      .set      = dvb_mux_dvbt_class_frequency_set,
    },
    {
      MUX_PROP_STR("bandwidth", N_("Bandwidth"), isdb_t, bw, N_("AUTO")),
      .desc     = N_("The bandwidth the mux uses. "
                     "If you're not sure of the value leave as AUTO "
                     "but be aware that tuning may fail as some drivers "
                     "do not like the AUTO setting."),
    },
    {
      MUX_PROP_STR("guard_interval", N_("Guard interval"), isdb_t, guard, N_("AUTO")),
      .desc     = N_("The guard interval used by the mux. "
                     "If you're not sure of the value leave as AUTO."),
    },
    /* Layer A */
    {
      MUX_PROP_STR("layera_fec", N_("Layer A: FEC"), isdb_t, isdbt_fec_a, N_("AUTO")),
      .desc     = N_("The layer A forward error correction."),
    },
    {
      MUX_PROP_STR("layera_mod", N_("Layer A: Constellation"), isdb_t, isdbt_mod_a, N_("QAM/AUTO")),
      .desc     = N_("The layer A constellation."),
    },
    {
      .type     = PT_U32,
      .id       = "layera_segcnt",
      .name     = N_("Layer A: Segment count"),
      .desc     = N_("The layer A segment count."),
      .off      = offsetof(dvb_mux_t, lm_tuning.u.dmc_fe_isdbt.layers[0].segment_count),
    },
    {
      .type     = PT_U32,
      .id       = "layera_timint",
      .name     = N_("Layer A: Time interleaving"),
      .desc     = N_("The layer A time interleaving."),
      .off      = offsetof(dvb_mux_t, lm_tuning.u.dmc_fe_isdbt.layers[0].time_interleaving),
    },
    /* Layer B */
    {
      MUX_PROP_STR("layerb_fec", N_("Layer B: FEC"), isdb_t, isdbt_fec_b, N_("AUTO")),
      .desc     = N_("The layer B forward error correction."),
    },
    {
      MUX_PROP_STR("layerb_mod", N_("Layer B: Constellation"), isdb_t, isdbt_mod_b, N_("QAM/AUTO")),
      .desc     = N_("The layer B constellation."),
    },
    {
      .type     = PT_U32,
      .id       = "layerb_segcnt",
      .name     = N_("Layer B: Segment count"),
      .desc     = N_("The layer B segment count."),
      .off      = offsetof(dvb_mux_t, lm_tuning.u.dmc_fe_isdbt.layers[1].segment_count),
    },
    {
      .type     = PT_U32,
      .id       = "layerb_timint",
      .name     = N_("Layer B: Time interleaving"),
      .desc     = N_("The layer B time interleaving."),
      .off      = offsetof(dvb_mux_t, lm_tuning.u.dmc_fe_isdbt.layers[1].time_interleaving),
    },
    /* Layer C */
    {
      MUX_PROP_STR("layerc_fec", N_("Layer C: FEC"), isdb_t, isdbt_fec_c, N_("AUTO")),
      .desc     = N_("The layer C forward error correction."),
    },
    {
      MUX_PROP_STR("layerc_mod", N_("Layer C: Constellation"), isdb_t, isdbt_mod_c, N_("QAM/AUTO")),
      .desc     = N_("The layer C constellation."),
    },
    {
      .type     = PT_U32,
      .id       = "layerc_segcnt",
      .name     = N_("Layer C: Segment count"),
      .desc     = N_("The layer C segment count."),
      .off      = offsetof(dvb_mux_t, lm_tuning.u.dmc_fe_isdbt.layers[2].segment_count),
    },
    {
      .type     = PT_U32,
      .id       = "layerc_timint",
      .name     = N_("Layer C: Time interleaving"),
      .desc     = N_("The layer C time interleaving."),
      .off      = offsetof(dvb_mux_t, lm_tuning.u.dmc_fe_isdbt.layers[2].time_interleaving),
    },
    {}
  }
};

/*
 * ISDB-C
 */

const idclass_t dvb_mux_isdb_c_class =
{
  .ic_super      = &dvb_mux_class,
  .ic_class      = "dvb_mux_isdbc",
  .ic_caption    = N_("ISDB-C multiplex"),
  .ic_properties = (const property_t[]){
    {
      MUX_PROP_STR("delsys", N_("Delivery system"), dvbc, delsys, "DVB-C"),
      .desc     = N_("The delivery system used by your cable provider."),
    },
    {
      .type     = PT_U32,
      .id       = "frequency",
      .name     = N_("Frequency (Hz)"),
      .desc     = N_("The frequency of the mux (in Hertz)."),
      .off      = offsetof(dvb_mux_t, lm_tuning.dmc_fe_freq),
      .set      = dvb_mux_dvbt_class_frequency_set,
    },
    {
      .type     = PT_U32,
      .id       = "symbolrate",
      .name     = N_("Symbol rate (Sym/s)"),
      .desc     = N_("The symbol rate."),
      .off      = offsetof(dvb_mux_t, lm_tuning.u.dmc_fe_qam.symbol_rate),
    },
    {
      MUX_PROP_STR("constellation", N_("Constellation"), dvbc, qam, N_("QAM/AUTO")),
      .desc     = N_("The quadrature amplitude modulation (QAM) used by the mux. "
                     "If you're not sure of the value leave as AUTO."),
    },
    {
      MUX_PROP_STR("fec", N_("FEC"), dvbc, fec, N_("AUTO")),
      .desc     = N_("The forward error correction used on the mux."),
    },
    {
      .type     = PT_INT,
      .id       = "plp_id",
      .name     = N_("PLP ID"),
      .desc     = N_("The physical layer pipe ID. "
                     "Most people will not need to change this setting."),
      .off      = offsetof(dvb_mux_t, lm_tuning.dmc_fe_stream_id),
      .def.i	= DVB_NO_STREAM_ID_FILTER,
    },
    {
      .type     = PT_U32,
      .id       = "data_slice",
      .name     = N_("Data slice"),
      .desc     = N_("Data slice code."),
      .off      = offsetof(dvb_mux_t, lm_tuning.dmc_fe_data_slice),
      .def.u32	= 0,
      .opts     = PO_EXPERT
    },
    {}
  }
};

/*
 * ISDB-S
 */

#define dvb_mux_isdb_s_class_delsys_get dvb_mux_class_delsys_get
#define dvb_mux_isdb_s_class_delsys_set dvb_mux_class_delsys_set

static htsmsg_t *
dvb_mux_isdb_s_class_delsys_enum (void *o, const char *lang)
{
  htsmsg_t *list = htsmsg_create_list();
  htsmsg_add_str(list, NULL, dvb_delsys2str(DVB_SYS_ISDBS));
  return list;
}

const idclass_t dvb_mux_isdb_s_class =
{
  .ic_super      = &dvb_mux_class,
  .ic_class      = "dvb_mux_isdbs",
  .ic_caption    = N_("ISDB-S multiplex"),
  .ic_properties = (const property_t[]){
    {
      MUX_PROP_STR("delsys", N_("Delivery system"), isdb_s, delsys, "ISDB-S"),
      .desc     = N_("The delivery system used by your provider."),
    },
    {
      .type     = PT_U32,
      .id       = "frequency",
      .name     = N_("Frequency (kHz)"),
      .desc     = N_("The frequency of the mux (in Hertz)."),
      .off      = offsetof(dvb_mux_t, lm_tuning.dmc_fe_freq),
      .set      = dvb_mux_dvbs_class_frequency_set,
    },
    {
      .type     = PT_INT,
      .id       = "stream_id",
      .name     = N_("Stream ID"),
      .desc     = N_("The stream ID used for the mux."),
      .off      = offsetof(dvb_mux_t, lm_tuning.dmc_fe_stream_id),
      .def.i	= DVB_NO_STREAM_ID_FILTER,
      .opts     = PO_ADVANCED
    },
    {}
  }
};

/*
 * DTMB, fixme: review actually used parameters!
 */

dvb_mux_class_X(dtmb, ofdm, bandwidth, bw, bw,
                     DVB_BANDWIDTH_AUTO,  DVB_BANDWIDTH_10_MHZ,
                     DVB_BANDWIDTH_8_MHZ, DVB_BANDWIDTH_7_MHZ,
                     DVB_BANDWIDTH_6_MHZ, DVB_BANDWIDTH_5_MHZ,
                     DVB_BANDWIDTH_1_712_MHZ);
dvb_mux_class_R(dtmb, modulation, qam, qam,
                     DVB_MOD_QAM_AUTO, DVB_MOD_QPSK, DVB_MOD_QAM_16,
                     DVB_MOD_QAM_64, DVB_MOD_QAM_256);
dvb_mux_class_X(dtmb, ofdm, transmission_mode, mode, mode,
                     DVB_TRANSMISSION_MODE_AUTO, DVB_TRANSMISSION_MODE_32K,
                     DVB_TRANSMISSION_MODE_16K, DVB_TRANSMISSION_MODE_8K,
                     DVB_TRANSMISSION_MODE_2K, DVB_TRANSMISSION_MODE_1K);
dvb_mux_class_X(dtmb, ofdm, guard_interval, guard, guard,
                     DVB_GUARD_INTERVAL_AUTO, DVB_GUARD_INTERVAL_1_32,
                     DVB_GUARD_INTERVAL_1_16, DVB_GUARD_INTERVAL_1_8,
                     DVB_GUARD_INTERVAL_1_4, DVB_GUARD_INTERVAL_1_128,
                     DVB_GUARD_INTERVAL_19_128, DVB_GUARD_INTERVAL_19_256);
dvb_mux_class_X(dtmb, ofdm, hierarchy_information, hier, hier,
                     DVB_HIERARCHY_AUTO, DVB_HIERARCHY_NONE,
                     DVB_HIERARCHY_1, DVB_HIERARCHY_2, DVB_HIERARCHY_4);
dvb_mux_class_X(dtmb, ofdm, code_rate_HP, fechi, fechi,
                     DVB_FEC_AUTO, DVB_FEC_1_2, DVB_FEC_2_3, DVB_FEC_3_4,
                     DVB_FEC_3_5,  DVB_FEC_4_5, DVB_FEC_5_6, DVB_FEC_7_8);
dvb_mux_class_X(dtmb, ofdm, code_rate_LP, feclo, feclo,
                     DVB_FEC_AUTO, DVB_FEC_1_2, DVB_FEC_2_3, DVB_FEC_3_4,
                     DVB_FEC_3_5,  DVB_FEC_4_5, DVB_FEC_5_6, DVB_FEC_7_8);

#define dvb_mux_dtmb_class_delsys_get dvb_mux_class_delsys_get
#define dvb_mux_dtmb_class_delsys_set dvb_mux_class_delsys_set

static htsmsg_t *
dvb_mux_dtmb_class_delsys_enum (void *o, const char *lang)
{
  htsmsg_t *list = htsmsg_create_list();
  htsmsg_add_str(list, NULL, dvb_delsys2str(DVB_SYS_DTMB));
  return list;
}

static int
dvb_mux_dtmb_class_frequency_set ( void *o, const void *v )
{
  dvb_mux_t *lm = o;
  uint32_t val = *(uint32_t *)v;

  if (val < 1000)
    val *= 1000000;
  else if (val < 1000000)
    val *= 1000;

  if (val != lm->lm_tuning.dmc_fe_freq) {
    lm->lm_tuning.dmc_fe_freq = val;
    return 1;
  }
  return 0;
}

const idclass_t dvb_mux_dtmb_class =
{
  .ic_super      = &dvb_mux_class,
  .ic_class      = "dvb_mux_dtmb",
  .ic_caption    = N_("DTMB multiplex"),
  .ic_properties = (const property_t[]){
    {
      MUX_PROP_STR("delsys", N_("Delivery system"), dtmb, delsys, "DTMB"),
      .desc     = N_("The delivery system the mux uses. "
                     "Make sure that your tuner supports the delivery "
                     "system selected here."),
    },
    {
      .type     = PT_U32,
      .id       = "frequency",
      .name     = N_("Frequency (Hz)"),
      .desc     = N_("The frequency of the mux (in Hertz)."),
      .off      = offsetof(dvb_mux_t, lm_tuning.dmc_fe_freq),
      .set      = dvb_mux_dtmb_class_frequency_set,
    },
    {
      MUX_PROP_STR("bandwidth", N_("Bandwidth"), dtmb, bw, N_("AUTO")),
      .desc     = N_("The bandwidth the mux uses. "
                     "If you're not sure of the value leave as AUTO "
                     "but be aware that tuning may fail as some drivers "
                     "do not like the AUTO setting."),
    },
    {
      MUX_PROP_STR("constellation", N_("Constellation"), dtmb, qam, N_("QAM/AUTO")),
      .desc     = N_("The COFDM modulation used by the mux. "
                     "If you're not sure of the value leave as AUTO."),
    },
    {
      MUX_PROP_STR("transmission_mode", N_("Transmission mode"), dtmb, mode, N_("AUTO")),
      .desc     = N_("The transmission/OFDM mode used by the mux. "
                     "If you're not sure of the value leave as AUTO "
                     "but be aware that tuning may fail as some drivers "
                     "do not like the AUTO setting."),
    },
    {
      MUX_PROP_STR("guard_interval", N_("Guard interval"), dtmb, guard, N_("AUTO")),
      .desc     = N_("The guard interval used by the mux. "
                     "If you're not sure of the value leave as AUTO."),
    },
    {
      MUX_PROP_STR("hierarchy", N_("Hierarchy"), dtmb, hier, N_("AUTO")),
      .desc     = N_("The hierarchical modulation used by the mux. "
                     "Most people will not need to change this setting."),
    },
    {
      MUX_PROP_STR("fec_hi", N_("FEC high"), dtmb, fechi, N_("AUTO")),
      .desc     = N_("The forward error correction high value. "
                     "Most people will not need to change this setting."),
    },
    {
      MUX_PROP_STR("fec_lo", N_("FEC low"), dtmb, feclo, N_("AUTO")),
      .desc     = N_("The forward error correction low value. "
                     "Most people will not need to change this setting."),
    },
    {
      .type     = PT_INT,
      .id       = "plp_id",
      .name     = N_("PLP ID"),
      .desc     = N_("The physical layer pipe ID. "
                     "Most people will not need to change this setting."),
      .off      = offsetof(dvb_mux_t, lm_tuning.dmc_fe_stream_id),
      .def.i	= DVB_NO_STREAM_ID_FILTER,
    },
    {}
  }
};

/*
 * DAB
 */

#define dvb_mux_dab_class_delsys_get dvb_mux_class_delsys_get
#define dvb_mux_dab_class_delsys_set dvb_mux_class_delsys_set

static htsmsg_t *
dvb_mux_dab_class_delsys_enum (void *o, const char *lang)
{
  htsmsg_t *list = htsmsg_create_list();
  htsmsg_add_str(list, NULL, dvb_delsys2str(DVB_SYS_DAB));
  return list;
}

const idclass_t dvb_mux_dab_class =
{
  .ic_super      = &dvb_mux_class,
  .ic_class      = "dvb_mux_dab",
  .ic_caption    = N_("DAB multiplex"),
  .ic_properties = (const property_t[]){
    {
      MUX_PROP_STR("delsys", N_("Delivery system"), dab, delsys, "DAB"),
      .desc     = N_("The delivery system used by the mux."),
    },
    {
      .type     = PT_U32,
      .id       = "frequency",
      .name     = N_("Frequency (Hz)"),
      .desc     = N_("The frequency of the mux (in Hertz)."),
      .off      = offsetof(dvb_mux_t, lm_tuning.dmc_fe_freq),
      .set      = dvb_mux_dvbt_class_frequency_set,
    },
    {}
  }
};

/*
 * A carrier a software defined radio receives - or a window of the spectrum
 * it is tuned to for the carriers in it
 */

#define dvb_mux_sdr_class_delsys_get dvb_mux_class_delsys_get
#define dvb_mux_sdr_class_delsys_set dvb_mux_class_delsys_set

static htsmsg_t *
dvb_mux_sdr_class_delsys_enum (void *o, const char *lang)
{
  htsmsg_t *list = htsmsg_create_list();
  htsmsg_add_str(list, NULL, dvb_delsys2str(DVB_SYS_SDR));
  return list;
}

const idclass_t dvb_mux_sdr_class =
{
  .ic_super      = &dvb_mux_class,
  .ic_class      = "dvb_mux_sdr",
  .ic_caption    = N_("Radio carrier"),
  .ic_properties = (const property_t[]){
    {
      MUX_PROP_STR("delsys", N_("Delivery system"), sdr, delsys, "SDR"),
      .desc     = N_("The delivery system used by the mux."),
    },
    {
      .type     = PT_U32,
      .id       = "frequency",
      .name     = N_("Frequency (Hz)"),
      .desc     = N_("The frequency of the carrier (in Hertz): of an FM or "
                     "AM station, the middle of a DAB block. What is "
                     "there a scan finds out."),
      .off      = offsetof(dvb_mux_t, lm_tuning.dmc_fe_freq),
      .set      = dvb_mux_dvbt_class_frequency_set,
    },
    {
      .type     = PT_BOOL,
      .id       = "sdr_window",
      .name     = N_("Window"),
      .desc     = N_("A window of the spectrum the radio is tuned to: made "
                     "for the carriers in it, not shown."),
      .off      = offsetof(dvb_mux_t, lm_sdr_window),
      .opts     = PO_RDONLY | PO_HIDDEN | PO_EXPERT | PO_NOUI,
    },
    {}
  }
};

/* **************************************************************************
 * SDR networks: carriers and windows
 * *************************************************************************/

uint32_t
dvb_mux_sdr_chain_freq ( const char *chain, uint32_t centre )
{
  const char *a, *end;
  char *e;
  unsigned long khz;

  /* the address of the first stage: what follows its name, up to the next
   * stage; "khz=<n>" is at its start */
  if (chain == NULL)
    return centre;
  chain += strspn(chain, " ");
  a = chain + strcspn(chain, " /");
  a += strspn(a, " ");
  end = strchr(chain, '/');
  if (strncmp(a, "khz=", 4) || (end && a > end))
    return centre;
  khz = strtoul(a + 4, &e, 10);
  if (e == a + 4 || khz == 0 || khz > 4000000)
    return centre;
  return (uint32_t)khz * 1000;
}

mpegts_mux_t *
dvb_mux_sdr_scan_through ( mpegts_mux_t *mm )
{
  dvb_mux_t *lm = (dvb_mux_t *)mm;
  mpegts_mux_t *window;

  if (!idnode_is_instance(&mm->mm_id, &dvb_mux_sdr_class) || lm->lm_sdr_window ||
      mpegts_mux_is_submux(mm) || mm->mm_sub_parent == NULL)
    return NULL;
  window = mpegts_submux_parent(mm);
  return window && window->mm_hidden ? window : NULL;
}

/* **************************************************************************
 * Class methods
 * *************************************************************************/

/*
 * Tuning parameters a lock confirmed (DVB-S). A key of the parameters a
 * lock depends on - system, symbol rate, polarisation, stream and PLS -
 * tells whether the present ones are still those (another change, by
 * hand or by the NIT, makes them unconfirmed until the next lock).
 */
uint32_t
dvb_mux_tuning_key ( const dvb_mux_conf_t *dmc )
{
  uint32_t v[] = {
    dmc->dmc_fe_delsys, dmc->u.dmc_fe_qpsk.symbol_rate, dmc->u.dmc_fe_qpsk.polarisation,
    (uint32_t)dmc->dmc_fe_stream_id, dmc->dmc_fe_pls_mode, dmc->dmc_fe_pls_code
  };
  uint32_t h = 2166136261u;
  size_t i;

  for (i = 0; i < ARRAY_SIZE(v); i++) {
    h = (h ^ (v[i] & 0xffff)) * 16777619u;
    h = (h ^ (v[i] >> 16)) * 16777619u;
  }
  return h ?: 1;
}

/* a tune with the present parameters locked (src: DVB_MUX_TUNING_*);
 * saved when the parameters or the source changed, or a day after the
 * last save - not at every tune */
void
dvb_mux_tuning_confirmed ( dvb_mux_t *lm, int src )
{
  uint32_t key;
  time_t now = gclk();
  int save;

  if (lm->lm_tuning.dmc_fe_type != DVB_TYPE_S)
    return;
  key = dvb_mux_tuning_key(&lm->lm_tuning);
  /* a later plain lock does not lower what the demodulator confirmed */
  if (key == lm->lm_tuning_ok_key && lm->lm_tuning_ok_src > src)
    src = lm->lm_tuning_ok_src;
  /* (and after failures that were saved: the trust they took is back) */
  save = key != lm->lm_tuning_ok_key || src != lm->lm_tuning_ok_src ||
         now - lm->lm_tuning_ok_saved >= 24 * 3600 ||
         lm->lm_tuning_failed_first > lm->lm_tuning_ok;
  lm->lm_tuning_ok = now;
  lm->lm_tuning_ok_key = key;
  lm->lm_tuning_ok_src = src;
  if (save)
    idnode_changed(&lm->mm_id);
}

/* a tune with the present parameters failed (a scan, or a tune that did
 * not lock in its grace time); saved when the failures begin and when
 * they last a day (the trust ends then), not at each one */
void
dvb_mux_tuning_failed ( dvb_mux_t *lm )
{
  time_t now = gclk();
  int was = dvb_mux_tuning_trusted(lm), save = 0;

  if (lm->lm_tuning_failed_first <= lm->lm_tuning_ok) {
    lm->lm_tuning_failed_first = now;
    save = 1;
  }
  lm->lm_tuning_failed = now;
  if (was && !dvb_mux_tuning_trusted(lm)) {
    tvhinfo(LS_MPEGTS, "%s - tunes failed for a day: the NIT may change its tuning again",
            lm->mm_nicename);
    save = 1;
  }
  if (save)
    idnode_changed(&lm->mm_id);
}

/* the present parameters locked, and since then tunes did not fail for
 * a day (failures within a day may be the weather) */
int
dvb_mux_tuning_trusted ( const dvb_mux_t *lm )
{
  if (lm->lm_tuning.dmc_fe_type != DVB_TYPE_S || !lm->lm_tuning_ok ||
      lm->lm_tuning_ok_key != dvb_mux_tuning_key(&lm->lm_tuning))
    return 0;
  return lm->lm_tuning_failed_first <= lm->lm_tuning_ok ||
         lm->lm_tuning_failed - lm->lm_tuning_failed_first < 24 * 3600;
}

/* a mux a blindscan created whose scan failed goes again (a tasklet: the
 * scan is still finishing) */
static void
dvb_mux_blindscan_delete_cb ( void *opaque, int disarmed )
{
  char *uuid = opaque;
  mpegts_mux_t *mm;

  if (!disarmed) {
    tvh_mutex_lock(&global_lock);
    mm = mpegts_mux_find(uuid);
    /* nothing found, or the carrier is another mux (dvb_mux_blindscan_done) */
    /* (one that waits in a scan queue - the idle scan queues each mux
     * again at once - goes too: the delete takes it out of the queue; a
     * running scan is left alone) */
    if (mm && idnode_is_instance(&mm->mm_id, &dvb_mux_class) &&
        dvb_mux_blind_gone((dvb_mux_t *)mm) &&
        mm->mm_scan_state != MM_SCAN_STATE_ACTIVE) {
      tvhinfo(LS_MPEGTS, "%s - blindscan: deleted", mm->mm_nicename);
      mm->mm_delete(mm, 1);
    }
    tvh_mutex_unlock(&global_lock);
  }
  free(uuid);
}

/* another transponder of the network where a new mux locked: the same
 * polarisation, within a quarter of the lower symbol rate (the new one's
 * frequency is measured, not estimated from a spectrum as in lb_mux_at;
 * 1 MHz at least, a narrow carrier less: dvb_carrier_tolerance) */
static dvb_mux_t *
dvb_mux_blindscan_same ( dvb_mux_t *lm )
{
  mpegts_mux_t *mm;
  dvb_mux_t *lm2;
  uint32_t tol;

  LIST_FOREACH(mm, &lm->mm_network->mn_muxes, mm_network_link) {
    if (mm == (mpegts_mux_t *)lm || !idnode_is_instance(&mm->mm_id, &dvb_mux_class) ||
        mpegts_mux_is_submux(mm))
      continue;
    lm2 = (dvb_mux_t *)mm;
    if (lm2->lm_tuning.dmc_fe_type != DVB_TYPE_S ||
        !dvb_polarisation_same_side(lm2->lm_tuning.u.dmc_fe_qpsk.polarisation,
                                    lm->lm_tuning.u.dmc_fe_qpsk.polarisation))
      continue;
    tol = dvb_carrier_tolerance(MIN(lm2->lm_tuning.u.dmc_fe_qpsk.symbol_rate,
                                    lm->lm_tuning.u.dmc_fe_qpsk.symbol_rate), 250);
    if (deltaU32(lm2->lm_tuning.dmc_fe_freq, lm->lm_tuning.dmc_fe_freq) <= tol)
      return lm2;
  }
  return NULL;
}

int
dvb_mux_blindscan_done ( dvb_mux_t *lm, int result, htsmsg_t *content, int probing )
{
  mpegts_mux_t *mm = (mpegts_mux_t *)lm, *same = NULL;
  htsmsg_t *m = htsmsg_create_map();
  char ubuf[UUID_HEX_SIZE];
  int gone;

  /* moved to the carrier asked for: back where it was when the tuner found
   * none there, else it stays (and is saved: the lock may have found the
   * carrier just where it was asked for). A lock wrote the carrier into the
   * mux - symbol rate, modulation, FEC, the frequency measured - and
   * confirmed that tuning: the frequency stays then, also when the scan
   * failed after it or was stopped (no tables in its time), as that of a
   * mux that was not moved does */
  if (lm->lm_blindscan_freq0) {
    if ((result == MM_SCAN_FAIL || result == MM_SCAN_NONE) &&
        !(lm->lm_blindscan_tune & DVB_MUX_BLINDSCAN_LOCKED)) {
      tvhinfo(LS_MPEGTS, "%s - blindscan: nothing found at %u kHz, back at %u kHz",
              mm->mm_nicename, lm->lm_tuning.dmc_fe_freq, lm->lm_blindscan_freq0);
      lm->lm_tuning.dmc_fe_freq = lm->lm_blindscan_freq0;
    }
    lm->lm_blindscan_freq0 = 0;
    idnode_changed(&mm->mm_id);
  }

  htsmsg_add_str(m, "uuid", idnode_uuid_as_str(&mm->mm_network->mn_id, ubuf));
  htsmsg_add_u32(m, "freq", lm->lm_tuning.dmc_fe_freq);
  /* (the side of the LNB: R is V to a blindscan, L is H) */
  htsmsg_add_str(m, "pol", dvb_polarisation_same_side(lm->lm_tuning.u.dmc_fe_qpsk.polarisation,
                                                      DVB_POLARISATION_VERTICAL) ? "V" : "H");
  htsmsg_add_u32(m, "sr", lm->lm_tuning.u.dmc_fe_qpsk.symbol_rate);
  htsmsg_add_str(m, "result", result == MM_SCAN_FAIL ? "fail" : result == MM_SCAN_NONE ? "stopped" : "ok");
  /* the demodulator locked: what it found (a failed scan had no data) -
   * with the MATYPE of a DVB-S2 stream (TS or generic, single stream or
   * multistream) and the sub-muxes the scan made (input streams, ...) */
  if (lm->lm_blindscan_tune & DVB_MUX_BLINDSCAN_LOCKED) {
    mpegts_mux_t *mm2;
    int subs = 0;
    htsmsg_add_bool(m, "locked", 1);
    htsmsg_add_str(m, "delsys", dvb_delsys2str(lm->lm_tuning.dmc_fe_delsys));
    htsmsg_add_str(m, "modulation", dvb_qam2str(lm->lm_tuning.dmc_fe_modulation));
    htsmsg_add_str(m, "fec", dvb_fec2str(lm->lm_tuning.u.dmc_fe_qpsk.fec_inner));
    if (lm->lm_matype >= 0)
      htsmsg_add_s32(m, "matype", lm->lm_matype);
    MPEGTS_SUBMUX_FOREACH(mm2, mm)
      subs++;
    htsmsg_add_s32(m, "submuxes", subs);
  }
  /* a new mux that locked a transponder the network has: that one */
  if (result != MM_SCAN_FAIL && (lm->lm_blindscan_tune & DVB_MUX_BLINDSCAN_NEW))
    same = (mpegts_mux_t *)dvb_mux_blindscan_same(lm);
  if (same) {
    tvhinfo(LS_MPEGTS, "%s - blindscan: the carrier is %s, deleted", mm->mm_nicename,
            same->mm_nicename);
    htsmsg_add_str(m, "same", idnode_uuid_as_str(&same->mm_id, ubuf));
    htsmsg_add_str(m, "same_name", same->mm_nicename);
  }
  htsmsg_add_str(m, "mux", idnode_uuid_as_str(&mm->mm_id, ubuf));
  /* (a new mux whose scan failed or was stopped: it has nothing) */
  gone = ((result == MM_SCAN_FAIL || result == MM_SCAN_NONE) &&
          (lm->lm_blindscan_tune & DVB_MUX_BLINDSCAN_NEW)) || same;
  if (gone) {
    htsmsg_add_bool(m, "deleted", 1);
    /* no blind tune any more until it is deleted (an idle scan would tune
     * it blind again): NEW alone (dvb_mux_blind_gone) tells the tasklet to
     * delete it, and every reader that it is not tuned blind */
    lm->lm_blindscan_tune &= DVB_MUX_BLINDSCAN_NEW;
    tasklet_arm_alloc(dvb_mux_blindscan_delete_cb, strdup(ubuf));
  } else if (probing) {
    /* what the stages find in it comes with the next message */
    htsmsg_add_bool(m, "probing", 1);
  } else {
    lm->lm_blindscan_tune = 0;
  }
  /* what the scan got: the statistics of the PIDs */
  if (content)
    htsmsg_add_msg(m, "content", content);
  notify_by_msg("blindscan", m, 1, 0);
  return gone;
}

static htsmsg_t *
dvb_mux_config_save ( mpegts_mux_t *mm, char *filename, size_t fsize )
{
  char ubuf1[UUID_HEX_SIZE];
  char ubuf2[UUID_HEX_SIZE];
  htsmsg_t *c = htsmsg_create_map();
  if (filename == NULL) {
    mpegts_mux_save(mm, c, 1);
  } else {
    mpegts_mux_save(mm, c, 0);
    ((dvb_mux_t *)mm)->lm_tuning_ok_saved = ((dvb_mux_t *)mm)->lm_tuning_ok;
    snprintf(filename, fsize, "input/dvb/networks/%s/muxes/%s",
             idnode_uuid_as_str(&mm->mm_network->mn_id, ubuf1),
             idnode_uuid_as_str(&mm->mm_id, ubuf2));
  }
  return c;
}

static void
dvb_mux_display_name ( mpegts_mux_t *mm, char *buf, size_t len )
{
  dvb_mux_t *lm = (dvb_mux_t*)mm;
  dvb_network_t *ln = (dvb_network_t*)mm->mm_network;
  uint32_t freq = lm->lm_tuning.dmc_fe_freq, freq2;
  char extra[8], buf2[5], *p;

  if (lm->lm_tuning.dmc_fe_type == DVB_TYPE_CABLECARD)
    snprintf(buf, len, "%u", lm->lm_tuning.u.dmc_fe_cablecard.vchannel);
  else if (ln->ln_type == DVB_TYPE_SDR && freq < 30000000 && !lm->lm_sdr_window)
    /* long, medium and short wave are told in kHz */
    snprintf(buf, len, "%ukHz", (freq + 500) / 1000);
  else {
    if (ln->ln_type == DVB_TYPE_S) {
      const char *s = dvb_pol2str(lm->lm_tuning.u.dmc_fe_qpsk.polarisation);
      if (s) extra[0] = *s;
      extra[1] = '\0';
    } else {
      freq /= 1000;
      strcpy(extra, "MHz");
    }
    freq2 = freq % 1000;
    freq /= 1000;
    snprintf(buf2, sizeof(buf2), "%03d", freq2);
    p = buf2 + 2;
    while (freq2 && (freq2 % 10) == 0) {
      freq2 /= 10;
      *(p--) = '\0';
    }
    if (freq2)
      snprintf(buf, len, "%d.%s%s", freq, buf2, extra);
    else
      snprintf(buf, len, "%d%s", freq, extra);
    /* (the window of a radio, by its middle: no carrier) */
    if (ln->ln_type == DVB_TYPE_SDR && lm->lm_sdr_window && strlen(buf) + 8 < len)
      strcat(buf, " window");
  }
}

static void
dvb_mux_delete ( mpegts_mux_t *mm, int delconf )
{
  char ubuf1[UUID_HEX_SIZE];
  char ubuf2[UUID_HEX_SIZE];

  /* a new mux its blindscan let go (dvb_mux_blindscan_done) whose delete,
   * a tasklet, did not come before the end of tvheadend (tasklets run
   * disarmed then): deleted now as that would have, with its configuration
   * and its sub-muxes */
  if (!delconf && dvb_mux_blind_gone((dvb_mux_t *)mm)) {
    tvhinfo(LS_MPEGTS, "%s - blindscan: deleted", mm->mm_nicename);
    delconf = 1;
  }

  mtimer_disarm(&((dvb_mux_t *)mm)->lm_twin_timer);

  /* Remove config */
  if (delconf)
    hts_settings_remove("input/dvb/networks/%s/muxes/%s",
                      idnode_uuid_as_str(&mm->mm_network->mn_id, ubuf1),
                      idnode_uuid_as_str(&mm->mm_id, ubuf2));

  /* Delete the mux */
  mpegts_mux_delete(mm, delconf);
}

/* **************************************************************************
 * Creation/Config
 * *************************************************************************/

dvb_mux_t *
dvb_mux_create0
  ( dvb_network_t *ln,
    uint32_t onid, uint32_t tsid, const dvb_mux_conf_t *dmc,
    const char *uuid, htsmsg_t *conf )
{
  const idclass_t *idc;
  mpegts_mux_t *mm;
  dvb_mux_t *lm;
  htsmsg_t *c, *c2, *e;
  htsmsg_field_t *f;
  dvb_fe_delivery_system_t delsys;
  char ubuf1[UUID_HEX_SIZE];
  char ubuf2[UUID_HEX_SIZE];

  /* Class */
  if (ln->ln_type == DVB_TYPE_S) {
    idc = &dvb_mux_dvbs_class;
    delsys = DVB_SYS_DVBS;
  } else if (ln->ln_type == DVB_TYPE_C) {
    idc = &dvb_mux_dvbc_class;
    delsys = DVB_SYS_DVBC_ANNEX_A;
  } else if (ln->ln_type == DVB_TYPE_T) {
    idc = &dvb_mux_dvbt_class;
    delsys = DVB_SYS_DVBT;
  } else if (ln->ln_type == DVB_TYPE_ATSC_T) {
    idc = &dvb_mux_atsc_t_class;
    delsys = DVB_SYS_ATSC;
  } else if (ln->ln_type == DVB_TYPE_ATSC_C) {
    idc = &dvb_mux_atsc_c_class;
    delsys = DVB_SYS_DVBC_ANNEX_B;
  } else if (ln->ln_type == DVB_TYPE_CABLECARD) {
    idc = &dvb_mux_cablecard_class;
    delsys = DVB_SYS_DVBC_ANNEX_B;
  } else if (ln->ln_type == DVB_TYPE_ISDB_T) {
    idc = &dvb_mux_isdb_t_class;
    delsys = DVB_SYS_ISDBT;
  } else if (ln->ln_type == DVB_TYPE_ISDB_C) {
    idc = &dvb_mux_isdb_c_class;
    delsys = DVB_SYS_ISDBC;
  } else if (ln->ln_type == DVB_TYPE_ISDB_S) {
    idc = &dvb_mux_isdb_s_class;
    delsys = DVB_SYS_ISDBS;
  } else if (ln->ln_type == DVB_TYPE_DTMB) {
    idc = &dvb_mux_dtmb_class;
    delsys = DVB_SYS_DTMB;
  } else if (ln->ln_type == DVB_TYPE_DAB) {
    idc = &dvb_mux_dab_class;
    delsys = DVB_SYS_DAB;
  } else if (ln->ln_type == DVB_TYPE_SDR) {
    idc = &dvb_mux_sdr_class;
    delsys = DVB_SYS_SDR;
  } else {
    tvherror(LS_DVB, "unknown FE type %d", ln->ln_type);
    return NULL;
  }

  /* Create */
  mm = tvh_calloc(1, sizeof(dvb_mux_t));
  lm = (dvb_mux_t*)mm;

  /* Defaults */
  dvb_mux_conf_init((mpegts_network_t*)ln, &lm->lm_tuning, delsys);
  lm->lm_matype = -1;

  /* Parent init and load config */
  if (!(mm = mpegts_mux_create0(mm, idc, uuid,
                                (mpegts_network_t*)ln, onid, tsid, conf))) {
    free(mm);
    return NULL;
  }

  /* Tuning */
  if (dmc)
    memcpy(&lm->lm_tuning, dmc, sizeof(dvb_mux_conf_t));
  lm->lm_tuning.dmc_fe_type = ln->ln_type;
  /* (the confirmation the configuration has) */
  lm->lm_tuning_ok_saved = lm->lm_tuning_ok;
  /* (the C/N, the quality of the data and the MODCODs are those of the
   * transponder: an older sub-mux holds a copy of them) */
  if (mpegts_mux_is_submux(mm)) {
    memset(lm->lm_cn, 0, sizeof(lm->lm_cn));
    memset(lm->lm_q, 0, sizeof(lm->lm_q));
    lm->lm_nmodcods = 0;
  }

  /* a window a radio is tuned to is shown nowhere */
  mm->mm_hidden = ln->ln_type == DVB_TYPE_SDR && lm->lm_sdr_window;

  /* Callbacks */
  lm->mm_delete           = dvb_mux_delete;
  lm->mm_display_name     = dvb_mux_display_name;
  lm->mm_config_save      = dvb_mux_config_save;

  mpegts_mux_update_nice_name(mm);

  /* No config */
  if (!conf) return lm;

  /* Services */
  c2 = NULL;
  c = htsmsg_get_map(conf, "services");
  if (c == NULL)
    c = c2 = hts_settings_load_r(1, "input/dvb/networks/%s/muxes/%s/services",
                                 idnode_uuid_as_str(&ln->mn_id, ubuf1),
                                 idnode_uuid_as_str(&mm->mm_id, ubuf2));

  if (c) {
    HTSMSG_FOREACH(f, c) {
      if (!(e = htsmsg_get_map_by_field(f))) continue;
      mpegts_service_create1(htsmsg_field_name(f), (mpegts_mux_t *)lm, 0, 0, e);
    }
    htsmsg_destroy(c2);
  }

  if (ln->ln_type == DVB_TYPE_S) {
    if (ln->mn_satpos == INT_MAX) {
      /* Update the satellite position for the network settings */
      if (lm->lm_tuning.u.dmc_fe_qpsk.orbital_pos != INT_MAX)
        ln->mn_satpos = lm->lm_tuning.u.dmc_fe_qpsk.orbital_pos;
    }
    else {
      /* Update the satellite position for the mux setting */
      lm->lm_tuning.u.dmc_fe_qpsk.orbital_pos = ln->mn_satpos;
    }
    lm->lm_way_carrier = dvb_mux_carrier(lm);
  }

  return lm;
}
