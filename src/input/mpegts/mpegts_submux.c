/*
 *  Tvheadend - the input of sub-muxes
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
 * A sub-mux is a transport stream inside another mux, its parent: an input
 * stream of a multistream transponder, the TS in the datagrams of an MPE
 * PID, a PLP out of T2-MI, a DAB ensemble. It is not tuned itself. This
 * input starts it with a raw subscription on the parent - for the PIDs the
 * first stage of its chain needs, or for the BBFrames where the parent is
 * tuned for them - and runs what comes through the chain (the stages of
 * tvh-decap) on a thread of the sub-mux. What the last stage gives is the
 * transport stream of the sub-mux and goes into its normal input path. So
 * a parent, its services and all its sub-muxes share one tuner, whatever
 * input delivers the parent; a parent may be a sub-mux itself.
 *
 * The input knows no stage by name: one way of running, for every chain.
 * It is virtual and never busy; the real limit is the subscription on the
 * parent, which a tuner serves like any other.
 */

#include "tvheadend.h"
#include "input.h"
#include "subscriptions.h"
#include "streaming.h"
#include "profile.h"
#include "input/mpegts/mpegts_dvb.h"
#include "input/mpegts/mpegts_decap.h"
#include "input/mpegts/mpegts_network_scan.h"

/* bytes the queue of a sub-mux takes before it drops (the tuner of the
 * parent does not wait for the thread of the sub-mux); with BBFrames the
 * whole transponder comes, with samples the whole window: some seconds of
 * either */
#define SUBMUX_QUEUE_SIZE     (4 * 1024 * 1024)
#define SUBMUX_QUEUE_SIZE_RAW (32 * 1024 * 1024)

/* what the subscription on the parent takes from the clients of the
 * sub-mux besides their weight: the inputs keep tuners from the EPG and
 * from scans by these flags, and take their priority for streaming by them */
#define SUBMUX_CLIENT_FLAGS \
  (SUBSCRIPTION_STREAMING | SUBSCRIPTION_EPG | SUBSCRIPTION_INITSCAN | \
   SUBSCRIPTION_IDLESCAN | SUBSCRIPTION_USERSCAN)

#define SUBMUX_CHAIN_MAX      8     /* stages of a chain */
#define SUBMUX_IN_PIDS        32    /* PIDs a first stage may ask for */

typedef struct mpegts_submux mpegts_submux_t;

/* a stage of a running chain */
typedef struct submux_link {
  const decap_stage_t *sl_stage;
  const char          *sl_address;  /* in sm_chain */
  void                *sl_inst;
  mpegts_submux_t     *sl_sm;
  int                  sl_index;
} submux_link_t;

struct mpegts_submux {
  mpegts_mux_instance_t *sm_mmi;
  th_subscription_t     *sm_sub;    /* raw subscription on the parent */
  profile_chain_t        sm_prch;
  streaming_queue_t      sm_sq;
  pthread_t              sm_thread;
  char                   sm_name[256]; /* its name at the start, for the thread */
  int64_t                sm_last_dispatch; /* to the input path (its thread) */
  int                    sm_run;    /* atomic */
  char                  *sm_chain;  /* the text of the chain, cut into its parts */
  int                    sm_nlinks;
  submux_link_t          sm_links[SUBMUX_CHAIN_MAX];
  decap_gs_source_t     *sm_source; /* the parent delivers BBFrames: the frames out of its packets */
  decap_iq_source_t     *sm_iq;     /* the parent delivers I/Q samples: out of its packets */
  sbuf_t                 sm_out;    /* what the last stage gave */
  /* the PIDs the clients of the sub-mux take, for the thread that feeds the
   * last stage (which then need not make all of its TS): count -1, all */
  tvh_mutex_t            sm_pids_lock;
  uint16_t              *sm_pids;
  int                    sm_pids_count;
  int                    sm_pids_changed;  /* atomic */
  /* how a stage of the chain receives - one that demodulates what a radio
   * delivers: the thread asks it twice a second, the monitor shows what it
   * said the way a tuner's values are shown */
  /* what the subscription on the parent last told: it delivers, or why it
   * did not start (for a scan of the sub-mux that sees no data) */
  int                    sm_parent_delivers;
  int                    sm_parent_code;
  int                    sm_scan_looks;    /* (global lock) */
  decap_host_t           sm_host;          /* what its stages are given: the host, and what it knows of this sub-mux */
  int                    sm_signal_link;   /* the stage, -1: none tells */
  int64_t                sm_signal_next;   /* the thread: when to ask again */
  tvh_mutex_t            sm_signal_lock;
  decap_signal_t         sm_signal;
  int                    sm_signal_valid;
  mtimer_t               sm_monitor;
  uint64_t               sm_in_packets;
  uint64_t               sm_out_packets;
  uint64_t               sm_scrambled; /* packets of the parent that came scrambled */
};

static mpegts_input_t *submux_input;

/* **************************************************************************
 * The chain of a sub-mux
 * *************************************************************************/

/* the text of a chain, cut in place into the names of its stages and their
 * addresses ("" none); returns how many stages, -1: too many, or one
 * without a name */
static int
submux_chain_cut ( char *chain, const char **name, const char **address, int max )
{
  char *s = chain;
  char *next;
  char *a;
  char *end;
  int n = 0;

  while (s != NULL) {
    next = strchr(s, '/');
    if (next)
      *next++ = '\0';
    s += strspn(s, " ");
    a = s + strcspn(s, " ");
    if (*a) {
      *a++ = '\0';
      a += strspn(a, " ");
    }
    for (end = a + strlen(a); end > a && end[-1] == ' '; )
      *--end = '\0';
    if (*s == '\0' || n == max)
      return -1;
    name[n] = s;
    address[n] = a;
    n++;
    s = next;
  }
  return n;
}

/* the input stream a chain picks out of the BBFrames of a transponder, -1
 * none: only "bbf-ts stream=<n>" */
static int
submux_chain_isi ( const char *text )
{
  const char *name[SUBMUX_CHAIN_MAX];
  const char *address[SUBMUX_CHAIN_MAX];
  char *chain = strdup(text ?: "");
  char *end;
  long isi = -1;

  if (submux_chain_cut(chain, name, address, SUBMUX_CHAIN_MAX) == 1 &&
      !strcmp(name[0], "bbf-ts") && !strncmp(address[0], "stream=", 7)) {
    isi = strtol(address[0] + 7, &end, 10);
    if (end == address[0] + 7 || *end != '\0' || isi < 0 || isi > 255)
      isi = -1;
  }
  free(chain);
  return isi;
}

int
mpegts_submux_isi ( const mpegts_mux_t *mm )
{
  if (!mpegts_mux_is_submux(mm) ||
      !idnode_is_instance((idnode_t *)&mm->mm_id, &dvb_mux_dvbs_class))
    return -1;
  return submux_chain_isi(mm->mm_sub_chain);
}

void
mpegts_submux_label ( const mpegts_mux_t *mm, char *buf, size_t len )
{
  const char *name[SUBMUX_CHAIN_MAX];
  const char *address[SUBMUX_CHAIN_MAX];
  char *chain = strdup(mm->mm_sub_chain ?: "");
  const int n = submux_chain_cut(chain, name, address, SUBMUX_CHAIN_MAX);

  const decap_stage_t *st;

  /* what the probe that found it calls it, else the address it is at,
   * else what the stage that makes it calls itself */
  if (mm->mm_sub_label && mm->mm_sub_label[0])
    snprintf(buf, len, "%s", mm->mm_sub_label);
  else if (n <= 0)
    snprintf(buf, len, "%s", mm->mm_sub_chain ?: "");
  else if (address[n - 1][0])
    snprintf(buf, len, "%s", address[n - 1]);
  else if ((st = decap_stage_find(name[n - 1])) != NULL && st->title)
    snprintf(buf, len, "%s", st->title);
  else
    snprintf(buf, len, "%s", name[n - 1]);
  free(chain);
}

void
mpegts_submux_type ( const mpegts_mux_t *mm, char *buf, size_t len )
{
  const char *name[SUBMUX_CHAIN_MAX];
  const char *address[SUBMUX_CHAIN_MAX];
  char *chain = strdup(mm->mm_sub_chain ?: "");
  const int n = submux_chain_cut(chain, name, address, SUBMUX_CHAIN_MAX);
  const decap_stage_t *st = n > 0 ? decap_stage_find(name[n - 1]) : NULL;

  if (n <= 0)
    *buf = '\0';
  else
    snprintf(buf, len, "%s", st && st->title ? st->title : name[n - 1]);
  free(chain);
}

/* the mux a sub-mux is in */
static mpegts_mux_t *
submux_parent ( const mpegts_mux_t *mm )
{
  return mm->mm_sub_parent ? mpegts_mux_find(mm->mm_sub_parent) : NULL;
}

/* the parent of a sub-mux, NULL for another mux */
mpegts_mux_t *
mpegts_submux_parent ( const mpegts_mux_t *mm )
{
  return submux_parent(mm);
}

/* what the parent gives its sub-muxes: its transport stream, or - a
 * transponder that is tuned for them - its BBFrames */
static decap_kind_t
submux_parent_kind ( mpegts_mux_t *parent )
{
  if (mpegts_mux_is_submux(parent))
    return DECAP_TS;
  if (idnode_is_instance(&parent->mm_id, &dvb_mux_dvbs_class) &&
      ((dvb_mux_t *)parent)->lm_frames)
    return DECAP_GS;
  /* a window of the spectrum: the samples of a radio */
  if (idnode_is_instance(&parent->mm_id, &dvb_mux_sdr_class))
    return DECAP_IQ;
  return DECAP_TS;
}

mpegts_mux_t *
mpegts_submux_find ( mpegts_mux_t *parent, const char *chain )
{
  char ubuf[UUID_HEX_SIZE];
  mpegts_mux_t *sub;

  idnode_uuid_as_str(&parent->mm_id, ubuf);
  LIST_FOREACH(sub, &parent->mm_network->mn_muxes, mm_network_link)
    if (sub->mm_sub_parent && !strcmp(sub->mm_sub_parent, ubuf) &&
        sub->mm_sub_chain && !strcmp(sub->mm_sub_chain, chain))
      return sub;
  return NULL;
}

void
mpegts_submux_info ( mpegts_mux_t *mm, char *buf, size_t len )
{
  mpegts_mux_t *parent = mpegts_mux_is_submux(mm) ? submux_parent(mm) : NULL;
  htsmsg_field_t *f;
  htsmsg_t *e;
  const char *chain, *info;

  *buf = '\0';
  if (parent == NULL || parent->mm_probe_finds == NULL)
    return;
  HTSMSG_FOREACH(f, parent->mm_probe_finds) {
    if ((e = htsmsg_field_get_map(f)) == NULL)
      continue;
    chain = htsmsg_get_str(e, "chain");
    info = htsmsg_get_str(e, "info");
    if (chain && info && !strcmp(chain, mm->mm_sub_chain)) {
      snprintf(buf, len, "%s", info);
      return;
    }
  }
}

void
mpegts_submux_found_streams ( mpegts_mux_t *mm, char *buf, size_t len )
{
  htsmsg_field_t *f;
  htsmsg_t *e;
  const char *chain, *out, *label, *info;
  char svc[16];
  size_t n = 0;

  *buf = '\0';
  if (mm->mm_probe_finds == NULL)
    return;
  HTSMSG_FOREACH(f, mm->mm_probe_finds) {
    if ((e = htsmsg_field_get_map(f)) == NULL)
      continue;
    chain = htsmsg_get_str(e, "chain");
    out = htsmsg_get_str(e, "out");
    /* (a TS is a sub-mux - but one that was only told, or only wraps what is
     * found in it: none is made of it) */
    if (chain == NULL || out == NULL ||
        (!strcmp(out, "TS") && !htsmsg_get_bool_or_default(e, "told", 0) &&
         !htsmsg_get_bool_or_default(e, "wrap", 0)))
      continue;
    label = htsmsg_get_str(e, "label");
    info = htsmsg_get_str(e, "info");
    /* (the service of the mux the stream is in, where one has it) */
    svc[0] = '\0';
    if (htsmsg_get_u32_or_default(e, "service", 0))
      snprintf(svc, sizeof(svc), "\t%u", htsmsg_get_u32_or_default(e, "service", 0));
    n += snprintf(buf + n, n < len ? len - n : 0, "%s%s\t%s\t%s%s", n ? "\n" : "", chain,
                  label ?: "", info ?: "", svc);
    if (n >= len) {
      buf[len - 1] = '\0';
      return;
    }
  }
}

/*
 * The scan of a sub-mux saw no data. A scan waits in the queue for a tuner
 * and fails when the mux was tuned and nothing came: for a sub-mux the
 * tuner is that of its parent mux.
 *   0: it was looked at - its parent delivered, or was tuned and gave
 *      nothing: the scan decides as it is
 *   1: its parent is being tuned, nothing is told yet: the scan looks again
 *   2: its parent got no tuner, or lost it to another client: the scan goes
 *      back into the queue
 */
#define SUBMUX_SCAN_LOOKS 12

int
mpegts_submux_scan_wait ( mpegts_mux_t *mm )
{
  mpegts_mux_instance_t *mmi = mm->mm_active;
  mpegts_submux_t *sm;
  mpegts_mux_t *parent;
  int code;

  lock_assert(&global_lock);

  if (!mpegts_mux_is_submux(mm) || mmi == NULL || (sm = mmi->mmi_submux) == NULL)
    return 0;
  if (atomic_get(&sm->sm_parent_delivers)) {
    /* a sub-mux in a sub-mux: that one may wait for its own parent */
    parent = submux_parent(mm);
    return parent && parent != mm ? mpegts_submux_scan_wait(parent) : 0;
  }
  code = atomic_get(&sm->sm_parent_code);
  if (code == SM_CODE_NO_FREE_ADAPTER || code == SM_CODE_SUBSCRIPTION_OVERRIDDEN)
    return 2;
  if (code == 0)
    return ++sm->sm_scan_looks <= SUBMUX_SCAN_LOOKS ? 1 : 0;
  return 0;
}

const char *
mpegts_submux_stream_kind ( mpegts_mux_t *mm )
{
  return mpegts_decap_kind_name(submux_parent_kind(mm));
}

int
mpegts_submux_chain_check ( mpegts_mux_t *parent, const char *text, char *err, size_t errlen )
{
  const char *name[SUBMUX_CHAIN_MAX];
  const char *address[SUBMUX_CHAIN_MAX];
  char *chain = strdup(text ?: "");
  const int n = submux_chain_cut(chain, name, address, SUBMUX_CHAIN_MAX);
  decap_kind_t kind = submux_parent_kind(parent);
  const decap_stage_t *st;
  int i, r = 0;

  if (n <= 0) {
    snprintf(err, errlen, "not \"stage address / stage address\" with up to %d stages",
             SUBMUX_CHAIN_MAX);
    r = -1;
  }
  for (i = 0; r == 0 && i < n; i++) {
    st = decap_stage_find(name[i]);
    if (st == NULL) {
      snprintf(err, errlen, "no stage '%s'", name[i]);
      r = -1;
    } else if (st->in != kind) {
      snprintf(err, errlen, "the stage %s takes %s, %s gives %s", st->name,
               mpegts_decap_kind_name(st->in), i ? "the stage before it" : "the mux",
               mpegts_decap_kind_name(kind));
      r = -1;
    } else {
      kind = st->out;
    }
  }
  if (r == 0 && kind != DECAP_TS) {
    snprintf(err, errlen, "the chain ends with %s, not with a transport stream",
             mpegts_decap_kind_name(kind));
    r = -1;
  }
  free(chain);
  return r;
}

/* a new sub-mux: the tuning of its parent (what its network class needs) and
 * its settings, the parent, the chain, the label - not what belongs to the TS
 * of the parent (its ids, its EPG module, its character set, a SID filter) or
 * to the mux itself. An input stream of a transponder has its stream id in
 * its tuning, for a tuner that picks the stream itself */
mpegts_mux_t *
mpegts_submux_create ( mpegts_mux_t *parent, const char *chain, const char *label )
{
  static const char *const drop[] = {
    "parent", "parent_service", "chain", "label", "frames", "scan_result",
    "scan_first", "scan_last", "scan_tried", "scan_lock", "scan_signal",
    "scan_signal_scale", "scan_snr", "scan_snr_scale", "uuid", "name", "created",
    "network", "network_uuid",
    "pnetwork_name", "num_svc", "num_chn", "onid", "tsid", "cridauth",
    "epg_module_id", "charset", "sid_filter",
  };
  mpegts_network_t *mn = parent->mm_network;
  mpegts_mux_t *sub;
  htsmsg_t *conf;
  char ubuf[UUID_HEX_SIZE];
  size_t i;
  int isi;

  if (mn->mn_mux_create2 == NULL)
    return NULL;
  conf = htsmsg_create_map();
  idnode_save(&parent->mm_id, conf);
  for (i = 0; i < ARRAY_SIZE(drop); i++)
    htsmsg_delete_field(conf, drop[i]);
  htsmsg_add_str(conf, "parent", idnode_uuid_as_str(&parent->mm_id, ubuf));
  htsmsg_add_str(conf, "chain", chain);
  if (label)
    htsmsg_add_str(conf, "label", label);
  isi = submux_chain_isi(chain);
  if (isi >= 0 && !mpegts_mux_is_submux(parent) &&
      idnode_is_instance(&parent->mm_id, &dvb_mux_dvbs_class))
    htsmsg_set_s32(conf, "stream_id", isi);
  sub = mn->mn_mux_create2(mn, conf);
  htsmsg_destroy(conf);
  if (sub)
    idnode_changed(&sub->mm_id);
  return sub;
}

/* a tuner could take the parent now: it runs, or one is free for it */
static int
submux_parent_free ( mpegts_mux_t *parent, int flags )
{
  mpegts_mux_instance_t *mmi;
  mpegts_input_t *mi;

  if (parent->mm_active)
    return 1;
  parent->mm_create_instances(parent);
  LIST_FOREACH(mmi, &parent->mm_instances, mmi_mux_link) {
    mi = mmi->mmi_input;
    if (!mmi->mmi_tune_failed &&
        mi->mi_is_enabled(mi, parent, flags, 1) == MI_IS_ENABLED_OK &&
        mi->mi_get_weight(mi, parent, flags, 1) == 0)
      return 1;
  }
  return 0;
}

/* a tuner of the network gives BBFrames (frames) / picks an input stream
 * itself */
static int
submux_network_has ( mpegts_network_t *mn, int frames )
{
  mpegts_network_link_t *mnl;

  LIST_FOREACH(mnl, &mn->mn_inputs, mnl_mn_link)
    if (frames ? mnl->mnl_input->mi_frames : mnl->mnl_input->mi_isi)
      return 1;
  return 0;
}

int
mpegts_submux_isi_reachable ( mpegts_mux_t *mm )
{
  mpegts_mux_t *parent;

  /* (no tuners yet: they may come) */
  if (mpegts_submux_isi(mm) < 0 || LIST_EMPTY(&mm->mm_network->mn_inputs) ||
      submux_network_has(mm->mm_network, 0))
    return 1;
  parent = submux_parent(mm);
  return parent && submux_parent_kind(parent) == DECAP_GS && submux_network_has(mm->mm_network, 1);
}

int
mpegts_submux_scan_streams ( mpegts_mux_t *mm, int weight, int flags, int delay )
{
  mpegts_network_t *mn = mm->mm_network;
  mpegts_mux_t *sub;
  char ubuf[UUID_HEX_SIZE];
  int n = 0;

  /* (with no tuner that picks an input stream either, the transponder is
   * scanned as it is: what its demodulator gives is all there is) */
  if (mpegts_mux_is_submux(mm) || !idnode_is_instance(&mm->mm_id, &dvb_mux_dvbs_class) ||
      LIST_EMPTY(&mn->mn_inputs) || submux_network_has(mn, 1) || !submux_network_has(mn, 0))
    return 0;
  idnode_uuid_as_str(&mm->mm_id, ubuf);
  LIST_FOREACH(sub, &mn->mn_muxes, mm_network_link)
    if (sub->mm_sub_parent && !strcmp(sub->mm_sub_parent, ubuf) &&
        mpegts_submux_isi(sub) >= 0) {
      if (n++ == 0)
        tvhdebug(LS_DECAP, "%s - no tuner hears it as BBFrames: its input streams are scanned",
                 mm->mm_nicename);
      mpegts_network_scan_queue_add(sub, weight, flags, delay);
    }
  return n > 0;
}

/* the output of a stage goes to the next one, that of the last one is the
 * transport stream of the sub-mux */
static void
submux_link_out ( void *opaque, const decap_unit_t *u )
{
  const submux_link_t *l = opaque;
  mpegts_submux_t *sm = l->sl_sm;
  const submux_link_t *next;

  if (l->sl_index + 1 < sm->sm_nlinks) {
    next = &sm->sm_links[l->sl_index + 1];
    next->sl_stage->feed(next->sl_inst, u);
  } else {
    sm->sm_out_packets += u->len / 188;
    sbuf_append(&sm->sm_out, u->data, u->len);
  }
}

/* a frame or samples of the parent, for the first stage */
static void
submux_source_out ( void *opaque, const decap_unit_t *u )
{
  const mpegts_submux_t *sm = opaque;

  sm->sm_links[0].sl_stage->feed(sm->sm_links[0].sl_inst, u);
}

/* what a stage is told of the stream the sub-mux is unpacked from (decap_host_t
 * info(), from open(): the global lock is held): "service", the name of the
 * service of the parent mux that carries it, and "provider", its provider -
 * what a stage gives what it makes of the stream, or hands to its command */
static int
submux_host_info ( void *ctx, const char *key, char *buf, size_t len )
{
  const mpegts_submux_t *sm = ctx;
  mpegts_mux_t *mm = sm->sm_mmi->mmi_mux;
  mpegts_mux_t *parent;
  mpegts_service_t *svc;
  const char *text;
  int provider = !strcmp(key, "provider");

  if ((!provider && strcmp(key, "service")) || mm->mm_sub_service == 0 ||
      (parent = submux_parent(mm)) == NULL)
    return 0;
  svc = mpegts_service_find(parent, mm->mm_sub_service, 0, 0, NULL);
  if (svc == NULL)
    return 0;
  text = provider ? svc->s_dvb_provider : svc->s_dvb_svcname;
  if (text == NULL || text[0] == '\0')
    return 0;
  strlcpy(buf, text, len);
  return 1;
}

/* the stages of the chain of mm, opened, from an input of this kind;
 * 0, else the log says what is wrong with the chain */
static int
submux_chain_open ( mpegts_submux_t *sm, const mpegts_mux_t *mm, decap_kind_t kind )
{
  const char *name[SUBMUX_CHAIN_MAX];
  const char *address[SUBMUX_CHAIN_MAX];
  const decap_stage_t *st;
  submux_link_t *l;
  int n;
  int i;

  sm->sm_chain = strdup(mm->mm_sub_chain);
  n = submux_chain_cut(sm->sm_chain, name, address, SUBMUX_CHAIN_MAX);
  if (n <= 0) {
    tvherror(LS_DECAP, "%s - its chain is not \"stage address / stage address\" "
             "with up to %d stages", sm->sm_name, SUBMUX_CHAIN_MAX);
    return -1;
  }
  for (i = 0; i < n; i++) {
    st = decap_stage_find(name[i]);
    if (st == NULL) {
      tvherror(LS_DECAP, "%s - no stage '%s' (the plugin with it is not loaded?)",
               sm->sm_name, name[i]);
      return -1;
    }
    if (st->in != kind) {
      tvherror(LS_DECAP, "%s - the stage %s takes %s, %s gives %s", sm->sm_name,
               st->name, mpegts_decap_kind_name(st->in),
               i ? "the stage before it" : "its parent", mpegts_decap_kind_name(kind));
      return -1;
    }
    kind = st->out;
    l = &sm->sm_links[i];
    l->sl_stage = st;
    l->sl_address = address[i];
    l->sl_sm = sm;
    l->sl_index = i;
  }
  if (kind != DECAP_TS) {
    tvherror(LS_DECAP, "%s - its chain ends with %s, not with a transport stream",
             sm->sm_name, mpegts_decap_kind_name(kind));
    return -1;
  }
  sm->sm_nlinks = n;
  sm->sm_host = mpegts_decap_host;
  sm->sm_host.ctx = sm;
  sm->sm_host.info = submux_host_info;
  for (i = 0; i < n; i++) {
    l = &sm->sm_links[i];
    l->sl_inst = l->sl_stage->open(&sm->sm_host, l->sl_address, submux_link_out, l);
    if (l->sl_inst == NULL) {
      tvherror(LS_DECAP, "%s - the stage %s does not take the address '%s'",
               sm->sm_name, l->sl_stage->name, l->sl_address);
      return -1;
    }
    if (sm->sm_signal_link < 0 && DECAP_STAGE_HAS(l->sl_stage, signal))
      sm->sm_signal_link = i;
  }
  return 0;
}

/* **************************************************************************
 * How a stage receives: shown and passed on as what a tuner tells
 * *************************************************************************/

/* the thread: the stage is asked, what it says is kept for the monitor */
static void
submux_signal_ask ( mpegts_submux_t *sm )
{
  const submux_link_t *l = &sm->sm_links[sm->sm_signal_link];
  decap_signal_t st;
  int valid;

  memset(&st, 0, sizeof(st));
  valid = l->sl_stage->signal(l->sl_inst, &st) == 0;
  tvh_mutex_lock(&sm->sm_signal_lock);
  sm->sm_signal = st;
  sm->sm_signal_valid = valid;
  tvh_mutex_unlock(&sm->sm_signal_lock);
  sm->sm_signal_next = mclk() + ms2mono(500);
}

/* a counter of the stage as the 32 bits the status has: both of a pair
 * halved until they fit, their ratio stays */
static void
submux_signal_pair ( uint64_t total, uint64_t errors, int *tc, int *ec )
{
  while (total > INT32_MAX) {
    total >>= 1;
    errors >>= 1;
  }
  *tc = (int)total;
  *ec = (int)errors;
}

/* once a second: the status of the sub-mux gets what the stage said - the
 * signal to noise ratio, the bits corrected, the blocks lost - and the
 * level of the tuner of its parent; its services get it as their signal
 * status */
static void
submux_monitor_cb ( void *aux )
{
  mpegts_submux_t *sm = aux;
  mpegts_mux_instance_t *mmi = sm->sm_mmi;
  mpegts_mux_instance_t *pmmi;
  mpegts_mux_t *parent;
  streaming_message_t msg;
  signal_status_t sigstat;
  decap_signal_t st;
  service_t *s;
  signal_status_scale_t level_scale = SIGNAL_STATUS_SCALE_UNKNOWN;
  int level = 0;
  int valid;

  lock_assert(&global_lock);

  mtimer_arm_rel(&sm->sm_monitor, submux_monitor_cb, sm, sec2mono(1));
  tvh_mutex_lock(&sm->sm_signal_lock);
  st = sm->sm_signal;
  valid = sm->sm_signal_valid;
  tvh_mutex_unlock(&sm->sm_signal_lock);
  if (!valid)
    return;

  parent = submux_parent(mmi->mmi_mux);
  pmmi = parent ? parent->mm_active : NULL;
  if (pmmi) {
    tvh_mutex_lock(&pmmi->tii_stats_mutex);
    level = pmmi->tii_stats.signal;
    level_scale = pmmi->tii_stats.signal_scale;
    tvh_mutex_unlock(&pmmi->tii_stats_mutex);
  }

  memset(&sigstat, 0, sizeof(sigstat));
  tvh_mutex_lock(&mmi->tii_stats_mutex);
  mmi->tii_stats.signal = level;
  mmi->tii_stats.signal_scale = level_scale;
  mmi->tii_stats.snr = st.has_snr && st.lock ? st.snr_mdb : 0;
  mmi->tii_stats.snr_scale = st.has_snr ? SIGNAL_STATUS_SCALE_DECIBEL : SIGNAL_STATUS_SCALE_UNKNOWN;
  submux_signal_pair(st.tc_bit, st.ec_bit, &mmi->tii_stats.tc_bit, &mmi->tii_stats.ec_bit);
  submux_signal_pair(st.tc_block, st.ec_block, &mmi->tii_stats.tc_block, &mmi->tii_stats.ec_block);
  atomic_set(&mmi->tii_stats.unc, mmi->tii_stats.ec_block);
  /* (a scan of the sub-mux runs: how its stage receives it goes into the means of the scan) */
  mpegts_mux_scan_signal(mmi->mmi_mux, st.lock, mmi->tii_stats.signal, mmi->tii_stats.signal_scale,
                         mmi->tii_stats.snr, mmi->tii_stats.snr_scale);
  sigstat.status_text  = signal2str(st.lock ? SIGNAL_GOOD : SIGNAL_NONE);
  sigstat.snr          = mmi->tii_stats.snr;
  sigstat.snr_scale    = mmi->tii_stats.snr_scale;
  sigstat.signal       = mmi->tii_stats.signal;
  sigstat.signal_scale = mmi->tii_stats.signal_scale;
  sigstat.ber          = mmi->tii_stats.ber;
  sigstat.unc          = atomic_get(&mmi->tii_stats.unc);
  sigstat.ec_bit       = mmi->tii_stats.ec_bit;
  sigstat.tc_bit       = mmi->tii_stats.tc_bit;
  sigstat.ec_block     = mmi->tii_stats.ec_block;
  sigstat.tc_block     = mmi->tii_stats.tc_block;
  tvh_mutex_unlock(&mmi->tii_stats_mutex);

  memset(&msg, 0, sizeof(msg));
  msg.sm_type = SMT_SIGNAL_STATUS;
  msg.sm_data = &sigstat;
  LIST_FOREACH(s, &mmi->mmi_mux->mm_transports, s_active_link) {
    tvh_mutex_lock(&s->s_stream_mutex);
    streaming_service_deliver(s, streaming_msg_clone(&msg));
    tvh_mutex_unlock(&s->s_stream_mutex);
  }
}

/* the PIDs of a transport stream the first stage names for its address;
 * 0: it takes all of them */
static int
submux_first_pids ( const mpegts_submux_t *sm, uint16_t *p )
{
  const submux_link_t *l = &sm->sm_links[0];
  int n = 0;

  if (DECAP_STAGE_HAS(l->sl_stage, in_pids))
    n = l->sl_stage->in_pids(l->sl_address, p, SUBMUX_IN_PIDS);
  return n > 0 ? (n < SUBMUX_IN_PIDS ? n : SUBMUX_IN_PIDS) : 0;
}

/* the PIDs of the parent the chain needs: that of the BBFrames, those the
 * first stage names for its address, or all of them */
static void
submux_parent_pids ( const mpegts_submux_t *sm, mpegts_apids_t *pids )
{
  uint16_t p[SUBMUX_IN_PIDS];
  int n;
  int i;

  if (sm->sm_source) {
    mpegts_pid_add(pids, DVB_BBFRAMES_PID, MPS_WEIGHT_RAW);
    return;
  }
  if (sm->sm_iq) {
    mpegts_pid_add(pids, DECAP_IQ_PID, MPS_WEIGHT_RAW);
    return;
  }
  n = submux_first_pids(sm, p);
  if (n <= 0) {
    pids->all = 1;
    return;
  }
  for (i = 0; i < n; i++)
    mpegts_pid_add(pids, p[i], MPS_WEIGHT_RAW);
}

/* **************************************************************************
 * The PIDs the clients of a sub-mux take
 * *************************************************************************/

/* the PIDs clients take the packets of (not only its tables): their number,
 * and into pids unless it is NULL */
static int
submux_pids_taken ( mpegts_mux_t *mm, uint16_t *pids )
{
  mpegts_pid_t *mp;
  int n = 0;

  RB_FOREACH(mp, &mm->mm_pids, mp_link)
    if (mp->mp_pid < MPEGTS_FULLMUX_PID &&
        (mp->mp_type & (MPS_SERVICE | MPS_RAW | MPS_STREAM)) != 0) {
      if (pids)
        pids[n] = mp->mp_pid;
      n++;
    }
  return n;
}

/* they changed (with the output lock of the input): for a last stage that
 * can leave out what nobody takes - a DAB ensemble makes the audio of the
 * services someone listens to. A client of the whole mux takes all */
static void
submux_pids_update ( mpegts_mux_instance_t *mmi )
{
  mpegts_submux_t *sm = mmi->mmi_submux;
  mpegts_mux_t *mm = mmi->mmi_mux;
  const mpegts_pid_sub_t *mps;
  uint16_t *pids;
  int all = 0;
  int n = 0;

  lock_assert(&mmi->mmi_input->mi_output_lock);
  if (sm == NULL || !DECAP_STAGE_HAS(sm->sm_links[sm->sm_nlinks - 1].sl_stage, out_pids))
    return;
  LIST_FOREACH(mps, &mm->mm_all_subs, mps_svcraw_link)
    if (mps->mps_type & MPS_ALL)
      all = 1;
  if (!all)
    n = submux_pids_taken(mm, NULL);
  tvh_mutex_lock(&sm->sm_pids_lock);
  if (n > 0) {
    pids = realloc(sm->sm_pids, n * sizeof(*pids));
    if (pids != NULL) {
      sm->sm_pids = pids;
      n = submux_pids_taken(mm, pids);
    } else {
      all = 1;          /* without the memory for the list: all */
    }
  }
  sm->sm_pids_count = all ? -1 : n;
  atomic_set(&sm->sm_pids_changed, 1);
  tvh_mutex_unlock(&sm->sm_pids_lock);
}

/* to the last stage, on the thread that feeds the chain */
static void
submux_pids_apply ( mpegts_submux_t *sm )
{
  const submux_link_t *l = &sm->sm_links[sm->sm_nlinks - 1];

  if (!atomic_get(&sm->sm_pids_changed))
    return;
  tvh_mutex_lock(&sm->sm_pids_lock);
  atomic_set(&sm->sm_pids_changed, 0);
  if (sm->sm_pids_count < 0)
    tvhdebug(LS_DECAP, "%s - its clients take all its PIDs", sm->sm_name);
  else
    tvhdebug(LS_DECAP, "%s - its clients take %d of its PIDs", sm->sm_name, sm->sm_pids_count);
  l->sl_stage->out_pids(l->sl_inst, sm->sm_pids, sm->sm_pids_count);
  tvh_mutex_unlock(&sm->sm_pids_lock);
}

/* **************************************************************************
 * The stream of a sub-mux
 * *************************************************************************/

/* the parent does not come: the clients of the sub-mux are told. The thread
 * must not wait for the global lock while it is to stop */
static void
submux_tuning_error ( mpegts_submux_t *sm )
{
  mpegts_mux_instance_t *mmi = sm->sm_mmi;

  while (atomic_get(&sm->sm_run)) {
    if (tvh_mutex_trylock(&global_lock) == 0) {
      if (mmi->mmi_mux->mm_active == mmi)
        mmi->mmi_input->mi_error(mmi->mmi_input, mmi->mmi_mux, TSS_TUNING);
      tvh_mutex_unlock(&global_lock);
      return;
    }
    tvh_safe_usleep(10000);
  }
}

/* packets of the transport stream of the parent, for the first stage - but
 * not those that are still scrambled (the PIDs are taken as they are, or
 * the descrambler of their service has no key): the runs between them */
static void
submux_ts_packets ( mpegts_submux_t *sm, const submux_link_t *l, const uint8_t *data, size_t len )
{
  decap_unit_t u = { .stream = 0, .flags = 0 };
  size_t run = 0;
  size_t i;

  for (i = 0; i < len; i += 188) {
    if ((data[i + 3] & 0xc0) == 0)
      continue;
    sm->sm_scrambled++;
    if (i > run) {
      u.data = data + run;
      u.len = i - run;
      sm->sm_in_packets += u.len / 188;
      l->sl_stage->feed(l->sl_inst, &u);
    }
    run = i + 188;
  }
  if (len > run) {
    u.data = data + run;
    u.len = len - run;
    sm->sm_in_packets += u.len / 188;
    l->sl_stage->feed(l->sl_inst, &u);
  }
}

/* packets of the parent: through the chain, and what came out of it into
 * the input path of the sub-mux */
static void
submux_packets ( mpegts_submux_t *sm, const uint8_t *data, size_t len )
{
  const submux_link_t *l = &sm->sm_links[0];

  submux_pids_apply(sm);
  if (sm->sm_signal_link >= 0 && mclk() >= sm->sm_signal_next)
    submux_signal_ask(sm);
  if (sm->sm_source) {
    for ( ; len >= 188; data += 188, len -= 188)
      if (data[0] == 0x47 && (((data[1] & 0x1f) << 8) | data[2]) == DVB_BBFRAMES_PID) {
        sm->sm_in_packets++;
        decap_gs_source_packet(sm->sm_source, data);
      }
  } else if (sm->sm_iq) {
    sm->sm_in_packets += len / 188;
    for ( ; len >= 188; data += 188, len -= 188)
      decap_iq_source_packet(sm->sm_iq, data);
  } else {
    submux_ts_packets(sm, l, data, len - len % 188);
  }
  /* (a slow stream goes on in pieces of some size, as the input path does
   * it for a tuner - by the clock of this sub-mux: the sub-muxes share the
   * input, the one of a busy stream would hold the others back) */
  if (sm->sm_out.sb_ptr &&
      (sm->sm_out.sb_ptr >= 100 * 188 || !monocmpfastsec(mclk(), sm->sm_last_dispatch))) {
    sm->sm_last_dispatch = mclk();
    mpegts_input_recv_packets(sm->sm_mmi, &sm->sm_out, MPEGTS_DATA_NO_HOLD, NULL);
  }
}

static void
submux_process ( mpegts_submux_t *sm, streaming_message_t *msg )
{
  switch (msg->sm_type) {
  case SMT_MPEGTS:
    submux_packets(sm, pktbuf_ptr(msg->sm_data), pktbuf_len(msg->sm_data));
    break;
  case SMT_START:
    tvhdebug(LS_DECAP, "%s - its parent delivers", sm->sm_name);
    atomic_set(&sm->sm_parent_code, 0);
    atomic_set(&sm->sm_parent_delivers, 1);
    break;
  case SMT_STOP:
    tvhdebug(LS_DECAP, "%s - its parent stopped (%s)", sm->sm_name,
             streaming_code2txt(msg->sm_code));
    atomic_set(&sm->sm_parent_delivers, 0);
    atomic_set(&sm->sm_parent_code, msg->sm_code);
    break;
  case SMT_NOSTART:
  case SMT_NOSTART_WARN:
    atomic_set(&sm->sm_parent_delivers, 0);
    atomic_set(&sm->sm_parent_code, msg->sm_code);
    /* a busy tuner: the sub-mux waits as any mux that waits for one (its
     * subscription tries again), a scan or an EPG grab may keep it so */
    if (msg->sm_code == SM_CODE_NO_FREE_ADAPTER)
      tvhdebug(LS_DECAP, "%s - its parent cannot start (%s)", sm->sm_name,
               streaming_code2txt(msg->sm_code));
    else
      tvhwarn(LS_DECAP, "%s - its parent cannot start (%s)", sm->sm_name,
              streaming_code2txt(msg->sm_code));
    submux_tuning_error(sm);
    break;
  default:
    break;
  }
}

/* drains the queue of the subscription on the parent: the tuner thread of
 * the parent only queues */
static void *
submux_thread ( void *aux )
{
  mpegts_submux_t *sm = aux;
  streaming_queue_t *sq = &sm->sm_sq;
  streaming_message_t *msg;

  /* sm_run is tested and cleared with the mutex of the queue: the stop
   * cannot come between the test and the wait and get lost */
  tvh_mutex_lock(&sq->sq_mutex);
  while (atomic_get(&sm->sm_run)) {
    msg = TAILQ_FIRST(&sq->sq_queue);
    if (msg == NULL) {
      tvh_cond_wait(&sq->sq_cond, &sq->sq_mutex);
      continue;
    }
    streaming_queue_remove(sq, msg);
    tvh_mutex_unlock(&sq->sq_mutex);
    submux_process(sm, msg);
    streaming_msg_free(msg);
    tvh_mutex_lock(&sq->sq_mutex);
  }
  tvh_mutex_unlock(&sq->sq_mutex);
  return NULL;
}

/* the subscription and the thread end, then the stages (all calls of a
 * stage come one after the other: the thread fed them) */
static void
submux_free ( mpegts_submux_t *sm )
{
  int i;

  lock_assert(&global_lock);

  mtimer_disarm(&sm->sm_monitor);
  if (sm->sm_sub) {
    subscription_unsubscribe(sm->sm_sub, UNSUBSCRIBE_FINAL);
    sm->sm_sub = NULL;
  }
  profile_chain_close(&sm->sm_prch);
  if (atomic_get(&sm->sm_run)) {
    tvh_mutex_lock(&sm->sm_sq.sq_mutex);
    atomic_set(&sm->sm_run, 0);
    tvh_cond_signal(&sm->sm_sq.sq_cond, 0);
    tvh_mutex_unlock(&sm->sm_sq.sq_mutex);
    pthread_join(sm->sm_thread, NULL);
  }
  streaming_queue_deinit(&sm->sm_sq);
  for (i = sm->sm_nlinks - 1; i >= 0; i--)
    if (sm->sm_links[i].sl_inst)
      sm->sm_links[i].sl_stage->close(sm->sm_links[i].sl_inst);
  if (sm->sm_source) {
    if (decap_gs_source_counter(sm->sm_source))
      tvhinfo(LS_DECAP, "%s - the stream number of the frames of its parent counts them: "
              "one stream", sm->sm_name);
    decap_gs_source_destroy(sm->sm_source);
  }
  decap_iq_source_destroy(sm->sm_iq);
  if (sm->sm_scrambled)
    tvhlog(sm->sm_in_packets ? LOG_DEBUG : LOG_WARNING, LS_DECAP,
           "%s - %"PRIu64" packets of its parent came scrambled, %"PRIu64" clear",
           sm->sm_name, sm->sm_scrambled, sm->sm_in_packets);
  if (sm->sm_in_packets)
    tvhdebug(LS_DECAP, "%s - %"PRIu64" packets of its parent, %"PRIu64" of its own",
             sm->sm_name, sm->sm_in_packets, sm->sm_out_packets);
  sbuf_free(&sm->sm_out);
  tvh_mutex_destroy(&sm->sm_pids_lock);
  tvh_mutex_destroy(&sm->sm_signal_lock);
  free(sm->sm_pids);
  free(sm->sm_chain);
  free(sm);
}

/* the parent is arbitrated like the most important client of the sub-mux:
 * its weight, and its flags the inputs choose a tuner by (a client being
 * opened is not linked yet: its weight and flags come as arguments) */
static void
submux_reweight ( mpegts_mux_instance_t *mmi, int opening_weight, int opening_flags )
{
  mpegts_submux_t *sm = mmi->mmi_submux;
  const service_t *s;
  const th_subscription_t *ths;
  int w = opening_weight;
  int fl = opening_flags;

  lock_assert(&global_lock);
  if (sm == NULL || sm->sm_sub == NULL)
    return;
  /* a zombie is out of the list of subscriptions: it must not get in again */
  if (atomic_get(&sm->sm_sub->ths_state) == SUBSCRIPTION_ZOMBIE)
    return;
  tvh_mutex_lock(&mmi->mmi_input->mi_output_lock);
  LIST_FOREACH(s, &mmi->mmi_mux->mm_transports, s_active_link)
    LIST_FOREACH(ths, &s->s_subscriptions, ths_service_link)
      if (ths->ths_weight > w) {
        w = ths->ths_weight;
        fl = ths->ths_flags;
      }
  tvh_mutex_unlock(&mmi->mmi_input->mi_output_lock);
  if (w <= 0)
    return;
  sm->sm_sub->ths_flags = (sm->sm_sub->ths_flags & ~SUBMUX_CLIENT_FLAGS) |
                          (fl & SUBMUX_CLIENT_FLAGS);
  /* in its place in the list of subscriptions, which the scheduler goes
   * through by weight, and the scheduler runs again */
  if (sm->sm_sub->ths_weight != w) {
    tvhdebug(LS_DECAP, "%s - the subscription on its parent gets the weight %d (it had %d)",
             mmi->mmi_mux->mm_nicename, w, sm->sm_sub->ths_weight);
    subscription_change_weight(sm->sm_sub, w);
  }
}

/* **************************************************************************
 * The input
 * *************************************************************************/

const idclass_t mpegts_submux_input_class =
{
  .ic_super      = &mpegts_input_class,
  .ic_class      = "mpegts_submux_input",
  .ic_caption    = N_("Sub-mux input"),
  .ic_properties = (const property_t[]){
    {}
  }
};

static int
submux_input_is_enabled ( mpegts_input_t *mi, mpegts_mux_t *mm, int flags, int weight )
{
  mpegts_mux_t *parent;

  if (mm == NULL)
    return MI_IS_ENABLED_OK;
  if (!mpegts_mux_is_submux(mm))
    return MI_IS_ENABLED_NEVER;
  /* an input stream comes out of the BBFrames of its transponder, not out of
   * one tuned for its TS (only a tuner takes the stream then, directly) */
  if (mpegts_submux_isi(mm) >= 0) {
    parent = submux_parent(mm);
    if (parent == NULL || submux_parent_kind(parent) != DECAP_GS)
      return MI_IS_ENABLED_NEVER;
  }
  return MI_IS_ENABLED_OK;
}

/* a tuner that hears no BBFrames could take an input stream directly (or
 * after what it holds now) */
static int
submux_direct_other ( mpegts_mux_t *mm, int flags )
{
  mpegts_mux_instance_t *mmi;
  mpegts_input_t *mi;

  LIST_FOREACH(mmi, &mm->mm_instances, mmi_mux_link) {
    mi = mmi->mmi_input;
    if (mi != submux_input && !mi->mi_frames && !mmi->mmi_tune_failed &&
        mi->mi_is_enabled(mi, mm, flags, 1) != MI_IS_ENABLED_NEVER)
      return 1;
  }
  return 0;
}

/* an input stream a tuner could also take directly goes through its
 * transponder when that runs or a tuner is free for it (more input streams
 * come out of it then, with no tuner more); directly when none is free and a
 * tuner that hears no BBFrames can take it - on one that does, the
 * transponder costs no more than the stream */
#define SUBMUX_PRIO_PARENT   1000
#define SUBMUX_PRIO_DIRECT  -1000

static int
submux_input_get_priority ( mpegts_input_t *mi, mpegts_mux_t *mm, int flags )
{
  mpegts_mux_t *parent;

  if (mm == NULL || mpegts_submux_isi(mm) < 0)
    return mpegts_input_get_priority(mi, mm, flags);
  parent = submux_parent(mm);
  if (parent == NULL)
    return SUBMUX_PRIO_DIRECT;
  if (submux_parent_free(parent, flags) || !submux_direct_other(mm, flags))
    return SUBMUX_PRIO_PARENT;
  return SUBMUX_PRIO_DIRECT;
}

static int
submux_input_get_weight ( mpegts_input_t *mi, mpegts_mux_t *mm, int flags, int weight )
{
  return 0;   /* never busy */
}

static int
submux_input_warm_mux ( mpegts_input_t *mi, mpegts_mux_instance_t *mmi )
{
  return 0;   /* other sub-muxes keep running */
}

static int
submux_input_get_grace ( mpegts_input_t *mi, mpegts_mux_t *mm )
{
  mpegts_mux_t *parent = submux_parent(mm);
  mpegts_mux_instance_t *pmmi = parent ? parent->mm_active : NULL;

  /* the parent is tuned first */
  return (pmmi ? mpegts_input_grace(pmmi->mmi_input, parent) : 10) + 5;
}

static void
submux_input_display_name ( mpegts_input_t *mi, char *buf, size_t len )
{
  snprintf(buf, len, "Sub-mux");
}

/* the subscription on the parent, for the PIDs the chain needs. It starts
 * now (ONESHOT: as a new one it would wait for the next run of the
 * scheduler), then it is one like the others: it moves to another tuner
 * when it loses its own */
static th_subscription_t *
submux_subscribe ( mpegts_submux_t *sm, mpegts_mux_t *parent, mpegts_service_t *svc,
                   int weight, int *error )
{
  th_subscription_t *ths;
  mpegts_service_t *ms;
  mpegts_apids_t pids;
  int r;

  profile_chain_init(&sm->sm_prch, NULL, svc ? (void *)svc : (void *)parent, 0);
  sm->sm_prch.prch_st = &sm->sm_sq.sq_st;
  sm->sm_prch.prch_flags = SUBSCRIPTION_MPEGTS;
  /* through a service of the parent: its streams, descrambled ("no access"
   * keeps it up - an empty sub-mux, not a retry every few seconds) */
  if (svc)
    ths = subscription_create_from_service(&sm->sm_prch, NULL, weight, "sub-mux",
                                           SUBSCRIPTION_MPEGTS | SUBSCRIPTION_ONESHOT |
                                           SUBSCRIPTION_CONTACCESS,
                                           NULL, NULL, sm->sm_name, error);
  else
    ths = subscription_create_from_mux(&sm->sm_prch, NULL, weight, "sub-mux",
                                       SUBSCRIPTION_MPEGTS | SUBSCRIPTION_ONESHOT,
                                       NULL, NULL, sm->sm_name, error);
  if (ths == NULL)
    return NULL;
  ths->ths_flags &= ~SUBSCRIPTION_ONESHOT;
  if (svc)
    return ths;
  ms = (mpegts_service_t *)ths->ths_service;
  mpegts_pid_init(&pids);
  submux_parent_pids(sm, &pids);
  r = ms->s_update_pids(ms, &pids);
  mpegts_pid_done(&pids);
  if (r) {
    subscription_unsubscribe(ths, UNSUBSCRIBE_FINAL);
    return NULL;
  }
  return ths;
}

/* the service of the parent the PIDs of the sub-mux are streams of, where
 * it names one: it carries them from now on (its PMT is read anew when it
 * starts). NULL: none - the PIDs are taken as they are */
static mpegts_service_t *
submux_parent_service ( const mpegts_submux_t *sm, const mpegts_mux_t *mm, mpegts_mux_t *parent )
{
  mpegts_service_t *svc;
  uint16_t p[SUBMUX_IN_PIDS];
  int n;

  if (mm->mm_sub_service == 0 || sm->sm_source)
    return NULL;
  svc = mpegts_service_find(parent, mm->mm_sub_service, 0, 0, NULL);
  /* (a service that is switched off starts for nobody) */
  if (svc && !svc->s_enabled)
    svc = NULL;
  n = submux_first_pids(sm, p);
  if (svc == NULL || n == 0) {
    tvhwarn(LS_DECAP, "%s - %s: its PIDs are taken as they are, not descrambled",
            sm->sm_name, svc ? "its first stage names no PIDs for a service to carry"
                             : "the service of its parent is not there, or switched off");
    return NULL;
  }
  mpegts_service_carry(svc, p, n);
  return svc;
}

static int
submux_input_start_mux ( mpegts_input_t *mi, mpegts_mux_instance_t *mmi, int weight )
{
  mpegts_mux_t *mm = mmi->mmi_mux;
  mpegts_mux_t *parent;
  mpegts_service_t *svc;
  mpegts_submux_t *sm;
  decap_kind_t kind;
  int error = 0;

  lock_assert(&global_lock);

  if (mmi->mmi_submux)
    return 0;
  parent = submux_parent(mm);
  if (parent == NULL || parent == mm) {
    tvherror(LS_DECAP, "%s - its parent mux is not there", mm->mm_nicename);
    return SM_CODE_TUNING_FAILED;
  }
  kind = submux_parent_kind(parent);
  sm = calloc(1, sizeof(*sm));
  /* the thread logs a copy: a running sub-mux may be renamed, and
   * mm_nicename is freed then */
  strlcpy(sm->sm_name, mm->mm_nicename ?: "", sizeof(sm->sm_name));
  sm->sm_mmi = mmi;
  sm->sm_pids_count = -1;
  sm->sm_signal_link = -1;
  tvh_mutex_init(&sm->sm_signal_lock, NULL);
  tvh_mutex_init(&sm->sm_pids_lock, NULL);
  sbuf_init(&sm->sm_out);
  streaming_queue_init(&sm->sm_sq, 0, kind == DECAP_TS ? SUBMUX_QUEUE_SIZE : SUBMUX_QUEUE_SIZE_RAW);
  if (kind == DECAP_GS)
    sm->sm_source = decap_gs_source_create(submux_source_out, sm);
  if (kind == DECAP_IQ)
    sm->sm_iq = decap_iq_source_create(submux_source_out, sm);
  if (submux_chain_open(sm, mm, kind)) {
    submux_free(sm);
    return SM_CODE_TUNING_FAILED;
  }
  atomic_set(&sm->sm_run, 1);
  if (tvh_thread_create(&sm->sm_thread, NULL, submux_thread, sm, "submux")) {
    atomic_set(&sm->sm_run, 0);
    submux_free(sm);
    return SM_CODE_TUNING_FAILED;
  }
  mmi->mmi_submux = sm;
  /* what its clients take so far, before the first packet comes */
  tvh_mutex_lock(&mi->mi_output_lock);
  submux_pids_update(mmi);
  tvh_mutex_unlock(&mi->mi_output_lock);
  svc = submux_parent_service(sm, mm, parent);
  sm->sm_sub = submux_subscribe(sm, parent, svc, weight > 0 ? weight : 10, &error);
  if (sm->sm_sub == NULL) {
    tvhdebug(LS_DECAP, "%s - cannot subscribe to its parent %s (%s)", mm->mm_nicename,
             parent->mm_nicename, streaming_code2txt(error ?: SM_CODE_TUNING_FAILED));
    tvh_mutex_lock(&mi->mi_output_lock);
    mmi->mmi_submux = NULL;
    tvh_mutex_unlock(&mi->mi_output_lock);
    submux_free(sm);
    return error ?: SM_CODE_TUNING_FAILED;
  }
  tvhdebug(LS_DECAP, "%s - from the %s of %s%s by \"%s\"", mm->mm_nicename,
           kind == DECAP_GS ? "BBFrames" : kind == DECAP_IQ ? "samples" : "transport stream",
           parent->mm_nicename,
           svc ? ", through its service" : "", mm->mm_sub_chain);

  if (sm->sm_signal_link >= 0)
    mtimer_arm_rel(&sm->sm_monitor, submux_monitor_cb, sm, sec2mono(1));

  /* the tables of the sub-mux open their PIDs before the stream comes */
  mm->mm_active = mmi;
  psi_tables_install(mi, mm, DVB_SYS_DVBS);
  return 0;
}

/* a client comes or goes: the subscription on the parent follows */
static void
submux_input_open_service
  ( mpegts_input_t *mi, mpegts_service_t *s, int flags, int first, int weight )
{
  mpegts_mux_instance_t *mmi = s->s_dvb_mux->mm_active;

  mpegts_input_open_service(mi, s, flags, first, weight);
  if (mmi)
    submux_reweight(mmi, weight, flags);
}

static void
submux_input_close_service ( mpegts_input_t *mi, mpegts_service_t *s )
{
  mpegts_mux_instance_t *mmi = s->s_dvb_mux->mm_active;

  mpegts_input_close_service(mi, s);
  if (mmi)
    submux_reweight(mmi, 0, 0);
}

/* the PIDs its clients take changed (with the output lock) */
static void
submux_input_update_pids ( mpegts_input_t *mi, mpegts_mux_t *mm )
{
  if (mm->mm_active)
    submux_pids_update(mm->mm_active);
}

static void
submux_input_stop_mux ( mpegts_input_t *mi, mpegts_mux_instance_t *mmi )
{
  mpegts_submux_t *sm = mmi->mmi_submux;
  mpegts_mux_t *parent;

  if (sm == NULL)
    return;
  /* (a change of its PIDs may be on its way to it, with this lock) */
  tvh_mutex_lock(&mi->mi_output_lock);
  mmi->mmi_submux = NULL;
  tvh_mutex_unlock(&mi->mi_output_lock);
  submux_free(sm);
  /* the tuner of the parent may be free now: the scans go on at once, not
   * at the next timer of their networks */
  parent = submux_parent(mmi->mmi_mux);
  if (parent && parent->mm_network)
    mtimer_arm_rel(&parent->mm_network->mn_scan_timer, mpegts_network_scan_timer_cb,
                   parent->mm_network, 0);
  mpegts_network_scan_kick(parent ? parent->mm_network : NULL);
}

/* **************************************************************************
 * Init
 * *************************************************************************/

void
mpegts_submux_create_instance ( mpegts_mux_t *mm )
{
  mpegts_input_t *mi = submux_input;

  if (mi && mpegts_mux_is_submux(mm))
    mi->mi_create_mux_instance(mi, mm);
}

void
mpegts_submux_init ( void )
{
  mpegts_input_t *mi;

  mi = mpegts_input_create0(calloc(1, sizeof(mpegts_input_t)),
                            &mpegts_submux_input_class, NULL, NULL);
  if (mi == NULL)
    return;
  mi->mi_enabled      = 1;
  mi->mi_is_enabled   = submux_input_is_enabled;
  mi->mi_get_weight   = submux_input_get_weight;
  mi->mi_get_priority = submux_input_get_priority;
  mi->mi_warm_mux     = submux_input_warm_mux;
  mi->mi_get_grace    = submux_input_get_grace;
  mi->mi_display_name = submux_input_display_name;
  mi->mi_start_mux    = submux_input_start_mux;
  mi->mi_stop_mux     = submux_input_stop_mux;
  mi->mi_open_service = submux_input_open_service;
  mi->mi_close_service = submux_input_close_service;
  mi->mi_update_pids  = submux_input_update_pids;
  submux_input = mi;
}

void
mpegts_submux_done ( void )
{
  mpegts_input_t *mi = submux_input;

  if (mi == NULL)
    return;
  /* like the other inputs: deleting one needs the global lock (it is
   * released while the input threads are joined) */
  tvh_mutex_lock(&global_lock);
  submux_input = NULL;
  mpegts_input_stop_all(mi);
  mpegts_input_delete(mi, 0);
  tvh_mutex_unlock(&global_lock);
}
