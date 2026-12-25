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
#include "config.h"
#include "input.h"
#include "lang_codes.h"
#include "descrambler/caid.h"
#include "descrambler/dvbcam.h"
#include "dvb_psi_pmt.h"
#include "dvb_psi_hbbtv.h"
#include "tsdemux.h"
#if ENABLE_DECAP
#include "input/mpegts/mpegts_decap.h"
#endif

#if ENABLE_MPEGTS_DVB
#include "input/mpegts/mpegts_dvb.h"
#endif

/*
 * Stream type 0x80 is of the range a network uses as it likes. Upstream
 * reads it as MPEG-2 video everywhere: North American cable has its video
 * there (DigiCipher II) - over a cable tuner, and as well over IPTV, from a
 * file or a pipe. On a DVB mux it is data - a DAB ensemble, the feed of a
 * transmitter -, and nothing in a PMT tells the two apart: a service with
 * such a stream would be television, with a video stream that is none.
 * So by the mux: no video on a DVB-S, DVB-T or DVB-C mux (and in what is
 * unpacked from one - there it is a private stream, for the stages), video
 * as upstream has it on any other.
 */
static inline int
dvb_psi_pmt_0x80_video ( mpegts_mux_t *mm )
{
#if ENABLE_MPEGTS_DVB
  return mm == NULL || !(idnode_is_instance(&mm->mm_id, &dvb_mux_dvbs_class) ||
                         idnode_is_instance(&mm->mm_id, &dvb_mux_dvbt_class) ||
                         idnode_is_instance(&mm->mm_id, &dvb_mux_dvbc_class));
#else
  return 1;
#endif
}

/*
 * PMT processing
 */

static inline uint16_t
extract_2byte(const uint8_t *ptr)
{
  return (((uint16_t)ptr[0]) << 8) | ptr[1];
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

/**
 * Add a CA descriptor
 */
static int
psi_desc_add_ca
  (mpegts_table_t *mt, elementary_set_t *set,
   uint16_t caid, uint32_t provid, uint16_t pid)
{
  elementary_stream_t *st;
  caid_t *c;
  int r = 0;

  tvhdebug(mt->mt_subsys, "%s:  caid %04X (%s) provider %08X pid %04X",
           mt->mt_name, caid, caid2name(caid), provid, pid);

  st = elementary_stream_find(set, pid);
  if (st == NULL || st->es_type != SCT_CA) {
    st = elementary_stream_create(set, pid, SCT_CA);
    r |= PMT_UPDATE_NEW_CA_STREAM;
  }

  st->es_delete_me = 0;

  st->es_position = 0x40000;

  LIST_FOREACH(c, &st->es_caids, link) {
    if(c->caid == caid) {
      if (c->pid > 0 && c->pid != pid)
        r |= PMT_UPDATE_CAID_PID;
      c->pid = pid;
      c->delete_me = 0;

      if(c->providerid != provid) {
        c->providerid = provid;
        r |= PMT_UPDATE_CA_PROVIDER_CHANGE;
      }
      return r;
    }
  }

  c = tvh_malloc(sizeof(caid_t));

  c->caid = caid;
  c->providerid = provid;
  c->use = 1;
  c->pid = pid;
  c->delete_me = 0;
  c->filter = 0;
  LIST_INSERT_HEAD(&st->es_caids, c, link);
  r |= PMT_UPDATE_NEW_CAID;
  return r;
}

/**
 * Parser for CA descriptors
 */
static int 
psi_desc_ca
  (mpegts_table_t *mt, elementary_set_t *set, const uint8_t *buffer, int size)
{
  int r = 0;
  int i;
  uint32_t provid = 0;
  uint16_t caid, pid;

  if (size < 4)
    return 0;

  caid = extract_2byte(buffer);
  pid = extract_pid(buffer + 2);

  switch (caid & 0xFF00) {
  case 0x0100: // SECA/Mediaguard
    if (size < 6)
      return 0;
    provid = extract_2byte(buffer + 4);

    //Add extra providers, if any
    for (i = 17; i + 4 <= size; i += 15){
      uint16_t xpid = extract_pid(buffer + i);
      uint16_t xprovid = extract_2byte(buffer + i + 2);

      r |= psi_desc_add_ca(mt, set, caid, xprovid, xpid);
    }
    break;
  case 0x0500:// Viaccess
    for (i = 4; i + 5 <= size;) {
      uint8_t nano    = buffer[i++];
      uint8_t nanolen = buffer[i++];

      if (nano == 0x14) {
        provid = (buffer[i] << 16) | (buffer[i + 1] << 8) | (buffer[i + 2] & 0xf0);
        break;
      }

      i += nanolen;
    }
    break;
  case 0x4a00:
    if (caid == 0x4ad2)//streamguard
       provid=0;
    if (caid != 0x4aee && caid != 0x4ad2) { // Bulcrypt
       provid = size < 5 ? 0 : buffer[4];
    }
    break;
  case 0x1800: // Nagra
    if (size == 0x7)
      provid = extract_2byte(buffer + 5);
    else
      provid = 0;
    break;
  default:
    provid = 0;
    break;
  }

  r |= psi_desc_add_ca(mt, set, caid, provid, pid);

  return r;
}

/**
 * Parser for teletext descriptor
 */
static int
psi_desc_teletext(elementary_set_t *set, const uint8_t *ptr, int size,
                  int parent_pid, int *position, int *initial_page)
{
  int r = 0;
  int first;
  const char *lang;
  elementary_stream_t *st;

  while(size >= 5) {
    int page = (ptr[3] & 0x7 ?: 8) * 100 + (ptr[4] >> 4) * 10 + (ptr[4] & 0xf);
    int type = ptr[3] >> 3;

    /* 1 = initial page (the first one, if one per language); the page
     * number 0xff is reserved (no page) */
    if(type == 1 && page > 0 && ptr[4] != 0xff && *initial_page == 0)
      *initial_page = page;

    if(page > 0 && (type == 2 || type == 5)) {
      // 2 = subtitle page, 5 = subtitle page [hearing impaired]

      // We put the teletext subtitle driven streams on a list of pids
      // higher than normal MPEG TS (0x2000 ++)
      int pid = DVB_TELETEXT_BASE + page;
    
      st = elementary_stream_find_parent(set, pid, parent_pid);
      /* first entry of this page in this PMT (es_delete_me: not seen yet) */
      first = st == NULL || st->es_type != SCT_TEXTSUB || st->es_delete_me;
      if (st == NULL || st->es_type != SCT_TEXTSUB) {
        r |= PMT_UPDATE_NEW_STREAM;
        st = elementary_stream_create_parent(set, pid, parent_pid, SCT_TEXTSUB);
      }

      lang = lang_code_get2((const char*)ptr, 3);
      if(memcmp(st->es_lang,lang,3)) {
        r |= PMT_UPDATE_LANGUAGE;
        memcpy(st->es_lang, lang, 4);
      }

      /* a page listed twice (as 2 and as 5) keeps the type of its first
       * entry - taking each in turn changed it on every PMT and restarted
       * the service */
      if(first && st->es_subtitle_type != type) {
        r |= PMT_UPDATE_SUBTITLE_TYPE;
        st->es_subtitle_type = type;
      }

      // Check es_delete_me so we only compute position once per PMT update
      if(st->es_position != *position && st->es_delete_me) {
        st->es_position = *position;
        r |= PMT_REORDERED;
      }
      st->es_delete_me = 0;
      (*position)++;
    }
    ptr += 5;
    size -= 5;
  }
  return r;
}

/**
 * Audio type from the component_type of the AC-3 and Enhanced AC-3
 * descriptors (EN 300 468 annex D): service_type 2 = visually impaired
 * (audio description), 3 = hearing impaired; full_service_flag
 */
static void
psi_desc_ac3_component(const uint8_t *ptr, int size, int *audio_type,
                       int *receiver_mix)
{
  if (size < 2 || !(ptr[0] & 0x80)) /* component_type_flag */
    return;
  /* full_service_flag 0: to be combined with another (main) service; a
   * complete main service (service_type 0) is always complete */
  if ((ptr[1] >> 3) & 0x07)
    *receiver_mix = !(ptr[1] & 0x40);
  switch ((ptr[1] >> 3) & 0x07) {   /* service_type */
  case 0x02:
    *audio_type = 3;
    break;
  case 0x03:
    *audio_type = 2;
    break;
  default:
    break;
  }
}

/**
 * Audio type from the AAC_type of the AAC descriptor (the component_type
 * values of stream_content 0x6, EN 300 468 table 26)
 */
static void
psi_desc_aac_type(const uint8_t *ptr, int size, int *audio_type,
                  int *receiver_mix)
{
  if (size < 3 || !(ptr[1] & 0x80)) /* AAC_type_flag */
    return;
  switch (ptr[2]) {
  case 0x42: /* HE-AAC receiver-mixed supplementary audio */
  case 0x46: /* HE-AAC v2 receiver-mixed supplementary audio */
  case 0x47: /* HE-AAC receiver mix audio description */
  case 0x49: /* HE-AAC v2 receiver mix audio description */
    *receiver_mix = 1;
    break;
  default:
    *receiver_mix = 0;
    break;
  }
  switch (ptr[2]) {
  case 0x40: /* HE-AAC audio description for the visually impaired */
  case 0x44: /* HE-AAC v2 audio description ... */
  case 0x47: /* HE-AAC receiver mix audio description ... */
  case 0x48: /* HE-AAC broadcaster mix audio description ... */
  case 0x49: /* HE-AAC v2 receiver mix audio description ... */
  case 0x4a: /* HE-AAC v2 broadcaster mix audio description ... */
    *audio_type = 3;
    break;
  case 0x41: /* HE-AAC audio for the hard of hearing */
  case 0x45: /* HE-AAC v2 audio for the hard of hearing */
    *audio_type = 2;
    break;
  default:
    break;
  }
}

/**
 * Parser for supplementary audio descriptor (EN 300 468 6.4.11)
 */
static void
psi_desc_supplementary_audio(const uint8_t *ptr, int size,
                             int *audio_type, const char **lang,
                             int *receiver_mix)
{
  if (size < 2 || ptr[0] != 0x06)
    return;

  /* mix_type 0: supplementary stream, mixed with the main audio by the
   * receiver; 1: complete and independent */
  *receiver_mix = !(ptr[1] & 0x80);

  switch ((ptr[1] >> 2) & 0x1f) { /* editorial_classification */
  case 0x01: /* audio description for the visually impaired */
  case 0x03: /* spoken subtitles for the visually impaired */
    *audio_type = 3;
    break;
  case 0x02: /* clean audio for the hearing impaired */
    *audio_type = 2;
    break;
  default:
    break;
  }

  /* language_code_present, overrides the ISO 639 descriptor */
  if ((ptr[1] & 0x01) && size >= 5)
    *lang = lang_code_get2((const char*)ptr + 2, 3);
}

/* the PIDs of private sections (stream type 0x05) of its last PMT that
 * are no HbbTV streams: those an AIT may come on all the same (at most
 * max); their number. With s_stream_mutex */
static int
dvb_pmt_ait_probe_pids(mpegts_service_t *s, uint16_t *out, int max)
{
  const elementary_stream_t *es;
  const char *p;
  char *end, *e;
  unsigned long pid, type;
  int n = 0;

  for (p = s->s_pmt_streams; p && *p && n < max; p++) {
    pid = strtoul(p, &end, 10);
    if (end == p || *end != ':')
      break;
    type = strtoul(end + 1, &e, 10);
    if (e != end + 1 && type == 0x05 && pid < 0x1fff &&
        ((es = elementary_stream_find(&s->s_components, pid)) == NULL ||
         es->es_type != SCT_HBBTV))
      out[n++] = pid;
    if ((p = strchr(end, ',')) == NULL)
      break;
  }
  return n;
}

/**
 *
 */
static void
dvb_pmt_hbbtv_table_remove(mpegts_mux_t *mm, elementary_stream_t *st)
{
  mpegts_table_t *mt = mpegts_table_find(mm, "hbbtv", st);
  if (mt)
    mpegts_table_destroy(mt);
}

/*
 * The RDS of an audio stream (MPEG audio, AAC) whose ancillary data
 * descriptor tells RDS via UECP: the UECP frames in its audio frames - at
 * the end of an MPEG audio frame, in the data stream elements of AAC
 * (parsers.c takes them out) - make a stream of their own, an RDS stream as
 * one on a PID of its own is - for a client that shows the radio text of a
 * station. It is
 * a child of the audio stream on a PID beyond the TS ones, as a teletext
 * subtitle page is. None where the service has an RDS stream on a PID: the
 * clients take that one (but a PID of text sections is one by its stream
 * type only, it may have no text: both then). Returns the PMT update flags
 */
static uint32_t
psi_pmt_rds_streams(elementary_set_t *set)
{
  elementary_stream_t *st, *rds;
  uint32_t update = 0;

  TAILQ_FOREACH(st, &set->set_all, es_link)
    if (st->es_type == SCT_RDS && st->es_parent_pid == 0 && !st->es_delete_me &&
        !st->es_rds_sections)
      return 0;
  TAILQ_FOREACH(st, &set->set_all, es_link) {
    if ((st->es_type != SCT_MPEG2AUDIO && st->es_type != SCT_AAC && st->es_type != SCT_MP4A) ||
        st->es_delete_me || !st->es_rds_uecp ||
        st->es_pid <= 0 || st->es_pid >= 8192)
      continue;
    rds = elementary_stream_find_parent(set, DVB_RDS_ANC_BASE + st->es_pid, st->es_pid);
    if (rds == NULL || rds->es_type != SCT_RDS) {
      update |= PMT_UPDATE_NEW_STREAM;
      rds = elementary_stream_create_parent(set, DVB_RDS_ANC_BASE + st->es_pid,
                                            st->es_pid, SCT_RDS);
      rds->es_type = SCT_RDS;
    }
    rds->es_delete_me = 0;
    /* (behind all streams of the PMT, as the teletext subtitles are) */
    if (rds->es_position != st->es_position + 2000) {
      rds->es_position = st->es_position + 2000;
      update |= PMT_REORDERED;
    }
    if (memcmp(rds->es_lang, st->es_lang, 4)) {
      memcpy(rds->es_lang, st->es_lang, 4);
      update |= PMT_UPDATE_LANGUAGE;
    }
  }
  return update;
}

/**
 * PMT parser, from ISO 13818-1 and ETSI EN 300 468
 */
uint32_t
dvb_psi_parse_pmt
  (mpegts_table_t *mt, const char *nicename, elementary_set_t *set,
   const uint8_t *ptr, int len)
{
  uint16_t pcr_pid, pid;
  uint8_t estype;
  int dllen;
#if ENABLE_DECAP
  const uint8_t *es_desc = NULL;
  int es_desc_len = 0;
#endif
  uint8_t dtag, dlen;
  streaming_component_type_t hts_stream_type;
  elementary_stream_t *st, *next;
  uint32_t update = 0;
  int composition_id;
  int ancillary_id;
  int program_ca = 0;  /* the program is scrambled (a CA descriptor for all of it) */
  int es_ca;           /* ... this stream (one of its own) */
  int subtitling_type;
  int component_tag;
  int version;
  int position;
  int tt_position;
  int tt_initial_page;
  int video_stream;
  int rds_uecp;
  int ancillary_data;  /* its ancillary_data_identifier, -1 no descriptor */
  int rds_sections;    /* a PID of text sections: an RDS stream of that text */
  int ac4;
  int pcr_shared = 0;
  const char *lang;
  const char *supp_lang;
  uint8_t audio_type, audio_version;
  int supp_audio_type;
  int codec_audio_type;
  int supp_receiver_mix;
  int codec_receiver_mix;
  int receiver_mix;
  mpegts_mux_t *mux = mt->mt_mux;
  /* the service of the set, when it is one of a mux */
  mpegts_service_t *ms = set->set_service && set->set_service->s_source_type == S_MPEG_TS
                         ? (mpegts_service_t *)set->set_service : NULL;
  caid_t *c, *cn;
  char listed[2048];   /* all the streams of the largest PMT: ~200 of 9 bytes */
  size_t listed_len = 0;
  int listed_es;       /* this stream is in the list: its note may follow */
  int data_id;         /* its data broadcast id, -1 none */
  uint32_t data_oui[4];/* ... of a system software update: whose receivers it is for */
  int data_ouis, q, e;
  int hbbtv;           /* it signals HbbTV applications (an AIT) */
  uint8_t rcs_tables[8];/* the tables an RCS content descriptor names ... */
  int rcs_ntables;     /* ... how many, -1 no such descriptor */

  listed[0] = '\0';
  version = (ptr[2] >> 1) & 0x1f;
  pcr_pid = extract_pid(ptr + 5);
  dllen   = (ptr[7] & 0xf) << 8 | ptr[8];
  
  if(set->set_pcr_pid != pcr_pid) {
    set->set_pcr_pid = pcr_pid;
    update |= PMT_UPDATE_PCR;
  }
  tvhdebug(mt->mt_subsys, "%s:  pcr_pid %04X", mt->mt_name, pcr_pid);

  ptr += 9;
  len -= 9;

  /* Mark all streams for deletion */
  TAILQ_FOREACH(st, &set->set_all, es_link) {
    st->es_delete_me = 1;

    LIST_FOREACH(c, &st->es_caids, link)
      c->delete_me = 1;
  }

  // Common descriptors
  while(dllen > 1) {
    dtag = ptr[0];
    dlen = ptr[1];

    tvhlog_hexdump(mt->mt_subsys, ptr, dlen + 2);
    len -= 2; ptr += 2; dllen -= 2; 
    if(dlen > len)
      break;

    switch(dtag) {
    case DVB_DESC_CA:
      update |= psi_desc_ca(mt, set, ptr, dlen);
      program_ca = 1;
      break;

    default:
      break;
    }
    len -= dlen; ptr += dlen; dllen -= dlen;
  }

#if ENABLE_DECAP
  /* what the streams of this PMT announce */
  if (ms) {
    ms->s_announced_count = 0;
    ms->s_other_pids_count = 0;
  }
#endif

  position = 0;
  while(len >= 5) {
    estype  = ptr[0];
    pid     = extract_pid(ptr + 1);
    dllen   = (ptr[3] & 0xf) << 8 | ptr[4];
    tvhdebug(mt->mt_subsys, "%s:  pid %04X estype %d", mt->mt_name, pid, estype);
    tvhlog_hexdump(mt->mt_subsys, ptr, 5);
    /* what the PMT lists, as it lists it */
    listed_es = listed_len + 12 < sizeof(listed);
    if (listed_es)
      listed_len += snprintf(listed + listed_len, sizeof(listed) - listed_len, "%s%u:%u",
                             listed_len ? "," : "", pid, estype);
    data_id = -1;
    data_ouis = 0;
    hbbtv = 0;
    rcs_ntables = -1;

    ptr += 5;
    len -= 5;
#if ENABLE_DECAP
    es_desc = ptr;
    es_desc_len = MIN(dllen, len);
#endif

    hts_stream_type = SCT_UNKNOWN;
    composition_id = -1;
    ancillary_id = -1;
    component_tag = -1;
    subtitling_type = -1;
    rds_uecp = 0;
    ancillary_data = -1;
    rds_sections = 0;
    es_ca = 0;
    ac4 = 0;
    tt_position = 1000;
    tt_initial_page = 0;
    lang = NULL;
    supp_lang = NULL;
    audio_type = 0;
    supp_audio_type = -1;
    codec_audio_type = -1;
    supp_receiver_mix = -1;
    codec_receiver_mix = -1;
    audio_version = 0;
    video_stream = 0;

    switch(estype) {
    case 0x01:
    case 0x02:
      hts_stream_type = SCT_MPEG2VIDEO;
      break;

    case 0x03:
    case 0x04:
      hts_stream_type = SCT_MPEG2AUDIO;
      audio_version = 2; /* Assume Layer 2 */
      break;

    case 0x05:
      /* private sections: of HbbTV applications? (below) */
      break;

    case 0x0c:
      /* DSM-CC stream descriptors: the stream events of HbbTV applications */
      if (config.hbbtv)
        hts_stream_type = SCT_DSMCC;
      break;

    case 0x06:
      /* 0x06 is Chinese Cable TV AC-3 audio track */
      /* but mark it so only when no more descriptors exist */
      if (dllen <= 1 && mux->mm_pmt_ac3 == MM_AC3_PMT_06)
        hts_stream_type = SCT_AC3;
      break;

    case 0x0f:
      hts_stream_type = SCT_MP4A;
      break;

    case 0x11:
      hts_stream_type = SCT_AAC;
      break;

    case 0x1b:
      hts_stream_type = SCT_H264;
      break;

    case 0x24:
      hts_stream_type = SCT_HEVC;
      break;

    case 0x80:
      if (dvb_psi_pmt_0x80_video(mux))
        hts_stream_type = SCT_MPEG2VIDEO;
      break;

    case 0x81:
      hts_stream_type = SCT_AC3;
      break;

    case 0x87:	/* ATSC */
      hts_stream_type = SCT_EAC3;
      break;

    case 0xff:
      /* A PID of stream type 0xFF with no descriptor in a radio service:
       * some stations send the text of what is on there, in short private
       * sections (table 0xF2: the text ended by a NUL, a CRC32; 13E
       * 12149 V). Its RDS stream gets RadioText of such sections only -
       * a PID with anything else in it makes none. */
      if (dllen == 0 && ms && service_is_radio((service_t *)ms)) {
        hts_stream_type = SCT_RDS;
        rds_sections = 1;
      }
      break;

    default:
      break;
    }

    while(dllen > 1) {
      dtag = ptr[0];
      dlen = ptr[1];

      tvhlog_hexdump(mt->mt_subsys, ptr, dlen + 2);
      len -= 2; ptr += 2; dllen -= 2; 
      if(dlen > len)
        break;

      switch(dtag) {
      case DVB_DESC_CA:
        update |= psi_desc_ca(mt, set, ptr, dlen);
        es_ca = 1;
        break;

      case DVB_DESC_VIDEO_STREAM:
        video_stream = dlen > 0 && SCT_ISVIDEO(hts_stream_type);
        break;

      case DVB_DESC_STREAM_ID:
        component_tag = dlen >= 1 ? ptr[0] : -1;
        break;

      case DVB_DESC_REGISTRATION:
        if(mux->mm_pmt_ac3 != MM_AC3_PMT_N05 && dlen == 4 &&
           ptr[0] == 'A' && ptr[1] == 'C' && ptr[2] == '-' &&  ptr[3] == '3')
          hts_stream_type = SCT_AC3;
        /* seen also these formats: */
        /* LU-A, ADV1 */
        break;

      case DVB_DESC_LANGUAGE:
        lang = lang_code_get2((const char*)ptr, 3);
        audio_type = ptr[3];
        break;

      case DVB_DESC_TELETEXT:
        if(estype == 0x06) {
          hts_stream_type = SCT_TELETEXT;
          update |= psi_desc_teletext(set, ptr, dlen, pid, &tt_position,
                                      &tt_initial_page);
        }
        break;

      case DVB_DESC_AC3:
        if(estype == 0x06 || estype == 0x81)
          hts_stream_type = SCT_AC3;
        psi_desc_ac3_component(ptr, dlen, &codec_audio_type, &codec_receiver_mix);
        break;

      case DVB_DESC_AAC:
        if(estype == 0x0f)
          hts_stream_type = SCT_MP4A;
        else if(estype == 0x11)
          hts_stream_type = SCT_AAC;
        psi_desc_aac_type(ptr, dlen, &codec_audio_type, &codec_receiver_mix);
        break;

      case DVB_DESC_SUBTITLE:
        if(dlen < 8 || video_stream)
          break;

        lang = lang_code_get2((const char*)ptr, 3);
        subtitling_type = ptr[3];
        composition_id = extract_2byte(ptr + 4);
        ancillary_id   = extract_2byte(ptr + 6);
        hts_stream_type = SCT_DVBSUB;
        break;

      case DVB_DESC_EAC3:
        if(estype == 0x06 || estype == 0x81)
          hts_stream_type = SCT_EAC3;
        psi_desc_ac3_component(ptr, dlen, &codec_audio_type, &codec_receiver_mix);
        break;

      case DVB_DESC_EXTENSION:
        if(dlen < 1)
          break;

        if(ptr[0] == 0x15) /* descriptor_tag_extension : AC-4 */
          ac4 = 1;

        if((estype == 0x06 || estype == 0x81) && ac4)
          hts_stream_type = SCT_AC4;

        psi_desc_supplementary_audio(ptr, dlen, &supp_audio_type, &supp_lang,
                                     &supp_receiver_mix);
        break;

      case DVB_DESC_ANCILLARY_DATA:
        if(dlen < 1)
          break;

        ancillary_data = ptr[0];
        if((ptr[0] & 0x40) == 0x40) /* ancillary_data_id : RDS via UECP */
          rds_uecp = 1;

        if(rds_uecp && hts_stream_type == SCT_UNKNOWN && estype == 0x89)
          hts_stream_type = SCT_RDS;
        break;

      case DVB_DESC_DATA_BROADCAST_ID:
        /* what the data of the stream is for. A system software update
         * (ETSI TS 102 006) tells the makers whose receivers it is for:
         * a list of OUIs, each with a selector */
        if (dlen < 2)
          break;
        data_id = (ptr[0] << 8) | ptr[1];
        if (data_id != DVB_DATA_BROADCAST_ID_SSU || dlen < 3)
          break;
        e = MIN(dlen, 3 + ptr[2]);
        for (q = 3; q + 6 <= e; q += 6 + ptr[q + 5])
          if (data_ouis < ARRAY_SIZE(data_oui))
            data_oui[data_ouis++] = (ptr[q] << 16) | (ptr[q + 1] << 8) | ptr[q + 2];
        break;

      case DVB_DESC_APP_SIGNALLING:
        /* the types of the applications its AIT has, each with the version
         * of that: of HbbTV ones? */
        for (q = 0; q + 3 <= dlen; q += 3)
          if ((((ptr[q] & 0x7f) << 8) | ptr[q + 1]) == DVB_APP_TYPE_HBBTV)
            hbbtv = 1;
        break;

      case DVB_DESC_RCS_CONTENT:
        /* the tables it carries if it is a stream of the signalling of a
         * return channel (what the tag means there only) */
        rcs_ntables = 0;
        for (q = 0; q < dlen && rcs_ntables < (int)ARRAY_SIZE(rcs_tables); q++)
          rcs_tables[rcs_ntables++] = ptr[q];
        break;

      default:
        break;
      }
      len -= dlen; ptr += dlen; dllen -= dlen;
    }

    /* (the note of the stream behind its entry: ":b<id>" and ".<OUI>"s,
     * ":h" for one that signals HbbTV applications) */
    if (listed_es && data_id >= 0 && listed_len + 8 + 7 * data_ouis < sizeof(listed)) {
      listed_len += snprintf(listed + listed_len, sizeof(listed) - listed_len, ":b%04x", data_id);
      for (q = 0; q < data_ouis; q++)
        listed_len += snprintf(listed + listed_len, sizeof(listed) - listed_len, ".%06x",
                               data_oui[q]);
    }
    if (listed_es && hbbtv && listed_len + 3 < sizeof(listed))
      listed_len += snprintf(listed + listed_len, sizeof(listed) - listed_len, ":h");
    /* (":a<identifier>" behind one with an ancillary data descriptor: which
     * data its audio frames carry, RDS for one) */
    if (listed_es && ancillary_data >= 0 && listed_len + 5 < sizeof(listed))
      listed_len += snprintf(listed + listed_len, sizeof(listed) - listed_len, ":a%02x",
                             ancillary_data);
    /* (":r" and the ids of the tables, two hex digits each, behind one with
     * an RCS content descriptor) */
    if (listed_es && rcs_ntables >= 0 && listed_len + 3 + 2 * rcs_ntables < sizeof(listed)) {
      listed_len += snprintf(listed + listed_len, sizeof(listed) - listed_len, ":r");
      for (q = 0; q < rcs_ntables; q++)
        listed_len += snprintf(listed + listed_len, sizeof(listed) - listed_len, "%02x",
                               rcs_tables[q]);
    }

    /* private sections of HbbTV applications: the PMT says so (an
     * application signalling descriptor that names them), or an AIT of
     * them came on the PID all the same (dvb_ait_probe_callback()) - and
     * not every stream of private sections */
    if (estype == 0x05 && config.hbbtv &&
        (hbbtv || (ms && mpegts_service_ait_pid(ms, pid))))
      hts_stream_type = SCT_HBBTV;

    if (supp_lang)
      lang = supp_lang;
    /* the codec descriptors (AC-3, E-AC-3, AAC) when the ISO 639
     * descriptor says nothing; the supplementary audio descriptor wins */
    if (codec_audio_type >= 0 && audio_type == 0)
      audio_type = codec_audio_type;
    if (supp_audio_type >= 0)
      audio_type = supp_audio_type;
    receiver_mix = 0;
    if (supp_receiver_mix >= 0)
      receiver_mix = supp_receiver_mix;
    else if (codec_receiver_mix >= 0)
      receiver_mix = codec_receiver_mix;

#if ENABLE_DECAP
    /* a stream tvheadend makes nothing of: a stage may tell it as its own
     * by what the PMT says of it, the service announces it then */
    if (hts_stream_type == SCT_UNKNOWN && ms) {
      mpegts_decap_pmt_stream(ms, pid, estype, es_desc, es_desc_len, program_ca || es_ca);
      /* ... and whatever it is, it is a stream of this service */
      if (ms->s_other_pids_count < MPEGTS_SERVICE_OTHER_PIDS)
        ms->s_other_pids[ms->s_other_pids_count++] = pid;
    }
#else
    /* (whether a stream is scrambled is told to the stages only) */
    (void)program_ca;
    (void)es_ca;
#endif

    /* a PID a sub-mux is unpacked from: a stream of the service whatever is
     * in it - carried and descrambled with it, not decoded */
    if (ms && mpegts_service_carries(ms, pid))
      hts_stream_type = SCT_PRIVATE;

    if (hts_stream_type != SCT_UNKNOWN) {

      st = elementary_stream_find(set, pid);
      if (st == NULL || st->es_type != hts_stream_type) {
        update |= PMT_UPDATE_NEW_STREAM;
        st = elementary_stream_create(set, pid, hts_stream_type);
      }

      if (st->es_type != hts_stream_type) {
        update |= PMT_UPDATE_STREAM_CHANGE;
        st->es_type = hts_stream_type;
        st->es_audio_version = audio_version;
      }

      st->es_delete_me = 0;

      tvhdebug(mt->mt_subsys, "%s:    type %s position %d",
               mt->mt_name, streaming_component_type2txt(st->es_type), position);
      if (lang)
        tvhdebug(mt->mt_subsys, "%s:    language %s", mt->mt_name, lang);
      if (composition_id != -1)
        tvhdebug(mt->mt_subsys, "%s:    composition_id %d", mt->mt_name, composition_id);
      if (ancillary_id != -1)
        tvhdebug(mt->mt_subsys, "%s:    ancillary_id %d", mt->mt_name, ancillary_id);

      if(st->es_position != position) {
        update |= PMT_REORDERED;
        st->es_position = position;
      }

      if(lang && memcmp(st->es_lang, lang, 3)) {
        update |= PMT_UPDATE_LANGUAGE;
        memcpy(st->es_lang, lang, 4);
      }

      if(st->es_audio_type != audio_type) {
        update |= PMT_UPDATE_AUDIO_TYPE;
        st->es_audio_type = audio_type;
        st->es_audio_version = audio_version;
      }

      if(st->es_receiver_mix != receiver_mix) {
        update |= PMT_UPDATE_RECEIVER_MIX;
        st->es_receiver_mix = receiver_mix;
      }

      /* FIXME: it might make sense that PMT info has greater priority */
      /*        but we use this field only for MPEG1/2/3 audio which */
      /*        is detected in the parser code */
      if(audio_version && !st->es_audio_version) {
        update |= PMT_UPDATE_AUDIO_VERSION;
        st->es_audio_version = audio_version;
      }

      if(composition_id != -1 && st->es_composition_id != composition_id) {
        st->es_composition_id = composition_id;
        update |= PMT_UPDATE_COMPOSITION_ID;
      }

      if(ancillary_id != -1 && st->es_ancillary_id != ancillary_id) {
        st->es_ancillary_id = ancillary_id;
        update |= PMT_UPDATE_ANCILLARY_ID;
      }

      if(subtitling_type != -1 && st->es_subtitle_type != subtitling_type) {
        st->es_subtitle_type = subtitling_type;
        update |= PMT_UPDATE_SUBTITLE_TYPE;
      }

      if(st->es_type == SCT_TELETEXT &&
         st->es_teletext_initial_page != tt_initial_page) {
        st->es_teletext_initial_page = tt_initial_page;
        update |= PMT_UPDATE_TELETEXT_PAGE;
      }

      if(st->es_rds_uecp != rds_uecp) {
        st->es_rds_uecp = rds_uecp;
        update |= PMT_UPDATE_RDS_UECP;
      }

      if(st->es_rds_sections != rds_sections) {
        st->es_rds_sections = rds_sections;
        update |= PMT_UPDATE_RDS_UECP;
      }

      /* (what else the frames carry changes nothing for the clients: the
       * list of the streams tells it, and is saved with it) */
      st->es_ancillary_data = ancillary_data > 0 ? ancillary_data : 0;

      if(component_tag >= 0 ?
           !st->es_component_tag_set || st->es_component_tag != component_tag :
           st->es_component_tag_set) {
        st->es_component_tag = component_tag >= 0 ? component_tag : 0;
        st->es_component_tag_set = component_tag >= 0;
        update |= PMT_UPDATE_COMPONENT_TAG;
      }

      if (st->es_pid == set->set_pcr_pid)
        pcr_shared = 1;
    }
    position++;
  }

  update |= psi_pmt_rds_streams(set);

  /* the list of the streams, for a service: kept when it is another now */
  if (ms) {
    if (strcmp(ms->s_pmt_streams ?: "", listed)) {
      free(ms->s_pmt_streams);
      ms->s_pmt_streams = strdup(listed);
      update |= PMT_UPDATE_STREAM_LIST;
    }
    /* (an AIT of a stream it lists no more) */
    if (mpegts_service_ait_pids_keep(ms))
      update |= PMT_UPDATE_STREAM_LIST;
  }

  /* Handle PCR 'elementary stream' */
  if (!pcr_shared) {
    /* (a stream the PMT lists no more, or as nothing tvheadend takes, on
     * the PID of the PCR: it goes first - the stream of the PCR is made by
     * its PID and would be that one else, kept with its old type) */
    st = elementary_stream_find(set, set->set_pcr_pid);
    if (st && st->es_delete_me && st->es_type != SCT_PCR) {
      if (st->es_type == SCT_HBBTV)
        dvb_pmt_hbbtv_table_remove(mt->mt_mux, st);
      elementary_set_stream_destroy(set, st);
      update |= PMT_UPDATE_STREAM_DELETED;
    }
    st = elementary_stream_type_modify(set, set->set_pcr_pid, SCT_PCR);
    st->es_delete_me = 0;
  }

  /* Scan again to see if any streams should be deleted */
  for(st = TAILQ_FIRST(&set->set_all); st != NULL; st = next) {
    next = TAILQ_NEXT(st, es_link);

    for(c = LIST_FIRST(&st->es_caids); c != NULL; c = cn) {
      cn = LIST_NEXT(c, link);
      if (c->delete_me) {
        LIST_REMOVE(c, link);
        free(c);
        update |= PMT_UPDATE_CAID_DELETED;
      }
    }

    if(st->es_delete_me) {
      if (st->es_type == SCT_HBBTV)
        dvb_pmt_hbbtv_table_remove(mt->mt_mux, st);
      elementary_set_stream_destroy(set, st);
      update |= PMT_UPDATE_STREAM_DELETED;
    }
  }

  /* teletext subtitles belong to the component of their teletext stream */
  TAILQ_FOREACH(st, &set->set_all, es_link) {
    if(st->es_type != SCT_TEXTSUB || st->es_parent_pid == 0)
      continue;
    TAILQ_FOREACH(next, &set->set_all, es_link)
      if(next->es_pid == st->es_parent_pid && next->es_type == SCT_TELETEXT)
        break;
    if(next == NULL)
      continue;
    if(st->es_component_tag_set != next->es_component_tag_set ||
       st->es_component_tag != next->es_component_tag) {
      st->es_component_tag = next->es_component_tag;
      st->es_component_tag_set = next->es_component_tag_set;
      update |= PMT_UPDATE_COMPONENT_TAG;
    }
  }

  if(update & PMT_REORDERED)
    elementary_set_sort_streams(set);

  if (update) {
    tvhdebug(mt->mt_subsys, "%s: Service \"%s\" PMT (version %d) updated"
     "%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s",
     mt->mt_name,
     nicename, version,
     update&PMT_UPDATE_PCR               ? ", PCR PID changed":"",
     update&PMT_UPDATE_NEW_STREAM        ? ", New elementary stream":"",
     update&PMT_UPDATE_STREAM_CHANGE     ? ", Changed elementary stream":"",
     update&PMT_UPDATE_STREAM_DELETED    ? ", Stream deleted":"",
     update&PMT_UPDATE_LANGUAGE          ? ", Language changed":"",
     update&PMT_UPDATE_AUDIO_TYPE        ? ", Audio type changed":"",
     update&PMT_UPDATE_RECEIVER_MIX      ? ", Receiver mix changed":"",
     update&PMT_UPDATE_AUDIO_VERSION     ? ", Audio version changed":"",
     update&PMT_UPDATE_FRAME_DURATION    ? ", Frame duration changed":"",
     update&PMT_UPDATE_COMPOSITION_ID    ? ", Composition ID changed":"",
     update&PMT_UPDATE_ANCILLARY_ID      ? ", Ancillary ID changed":"",
     update&PMT_UPDATE_NEW_CA_STREAM     ? ", New CA stream":"",
     update&PMT_UPDATE_NEW_CAID          ? ", New CAID":"",
     update&PMT_UPDATE_CA_PROVIDER_CHANGE? ", CA provider changed":"",
     update&PMT_UPDATE_CAID_DELETED      ? ", CAID deleted":"",
     update&PMT_UPDATE_CAID_PID          ? ", CAID PID changed":"",
     update&PMT_UPDATE_RDS_UECP          ? ", RDS UECP flag changed":"",
     update&PMT_UPDATE_COMPONENT_TAG     ? ", Component tag changed":"",
     update&PMT_UPDATE_SUBTITLE_TYPE     ? ", Subtitle type changed":"",
     update&PMT_UPDATE_TELETEXT_PAGE     ? ", Teletext initial page changed":"",
     update&PMT_REORDERED                ? ", PIDs reordered":"",
     update&PMT_UPDATE_STREAM_LIST       ? ", List of streams changed":"");
  }

  return update;
}

int
dvb_pmt_callback
  (mpegts_table_t *mt, const uint8_t *ptr, int len, int tableid)
{
  int r, sect, last, ver, restart, nprobe, i;
  uint32_t update;
  uint16_t sid, probe[32];
  mpegts_mux_t *mm = mt->mt_mux;
  mpegts_service_t *s;
  elementary_stream_t *es;
  mpegts_psi_table_state_t *st  = NULL;

  /* Start */
  if (len < 2) return -1;
  sid = extract_svcid(ptr);
  r   = dvb_table_begin((mpegts_psi_table_t *)mt, ptr, len,
                        tableid, sid, 9, &st, &sect, &last, &ver, 0);
  if (r != 1) return r;
  if (mm->mm_sid_filter > 0 && sid != mm->mm_sid_filter)
    goto end;

  /* Find service */
  LIST_FOREACH(s, &mm->mm_services, s_dvb_mux_link)
    if (service_id16(s) == sid) break;
  if (!s) return -1;

  /* Process */
  tvhdebug(mt->mt_subsys, "%s: sid %04X (%d)", mt->mt_name, sid, sid);
  update = 0;
  tvh_mutex_lock(&s->s_stream_mutex);
  /* Keep buffered TS packets ahead of any stream reconfiguration. */
  if (s->s_status == SERVICE_RUNNING)
    ts_remux_flush(s);
  update = dvb_psi_parse_pmt(mt, service_nicename((service_t *)s),
                             &s->s_components, ptr, len);
  if (update) {
    if (s->s_status == SERVICE_RUNNING)
      elementary_set_filter_build(&s->s_components);
    service_request_save((service_t*)s);
  }
  /* Only restart if something that our clients worry about did change */
  restart = 0;
  if (update) {
    /* (nor does the list of what the PMT has change what they get) */
    if (update & ~(PMT_UPDATE_NEW_CA_STREAM |
                   PMT_UPDATE_NEW_CAID |
                   PMT_UPDATE_CA_PROVIDER_CHANGE |
                   PMT_UPDATE_CAID_DELETED |
                   PMT_UPDATE_CAID_PID |
                   PMT_UPDATE_STREAM_LIST)) {
      restart = s->s_status == SERVICE_RUNNING;
    }
  }
  /* autoenable; a stream it carries for a sub-mux makes a service one as
   * audio or video do */
  if (elementary_stream_has_audio_or_video(&s->s_components) ||
      elementary_stream_type_find(&s->s_components, SCT_PRIVATE)) {
    mpegts_service_autoenable(s, "PAT and PMT");
    s->s_verified = 1;
  }
  tvh_mutex_unlock(&s->s_stream_mutex);
  if (restart)
    service_restart((service_t*)s);
  if (update & (PMT_UPDATE_NEW_CA_STREAM|PMT_UPDATE_NEW_CAID|
                PMT_UPDATE_CAID_DELETED|PMT_UPDATE_CAID_PID))
    descrambler_caid_changed((service_t *)s);

  TAILQ_FOREACH(es, &s->s_components.set_filter, es_filter_link) {
    if (es->es_type != SCT_HBBTV) continue;
    tvhdebug(mt->mt_subsys, "%s:    install hbbtv pid %04X (%d)",
             mt->mt_name, es->es_pid, es->es_pid);
    mpegts_table_add(mm, DVB_HBBTV_BASE, DVB_HBBTV_MASK,
                     dvb_hbbtv_callback, es, "hbbtv", LS_TBL_BASE,
                     MT_CRC | MT_FULL | MT_QUICKREQ | MT_ONESHOT,
                     es->es_pid, MPS_WEIGHT_HBBTV_SCAN);

  }

  /* its other private sections: whether an AIT of HbbTV applications comes
   * on them all the same (one table a PID of the mux, whichever services
   * list it). A scan does not wait for it (no MT_QUICKREQ): most of these
   * PIDs never carry one, and the scan would last its whole time */
  if (config.hbbtv) {
    tvh_mutex_lock(&s->s_stream_mutex);
    nprobe = dvb_pmt_ait_probe_pids(s, probe, ARRAY_SIZE(probe));
    tvh_mutex_unlock(&s->s_stream_mutex);
    for (i = 0; i < nprobe; i++)
      mpegts_table_add(mm, DVB_HBBTV_BASE, DVB_HBBTV_MASK,
                       dvb_ait_probe_callback, mm, "ait-probe", LS_TBL_BASE,
                       MT_CRC | MT_FULL | MT_FASTSWITCH | MT_ONESHOT,
                       probe[i], MPS_WEIGHT_HBBTV_SCAN);
  }

#if ENABLE_LINUXDVB_CA
  dvbcam_pmt_data(s, ptr, len);
#endif

  /* Finish */
end:
  return dvb_table_end((mpegts_psi_table_t *)mt, st, sect);
}
