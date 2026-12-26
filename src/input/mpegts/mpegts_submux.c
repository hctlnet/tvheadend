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
#include "config.h"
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
/* bytes of its own transport stream that are collected before they are handed
 * on although the stages are not done with what they were given */
#define SUBMUX_OUT_SIZE       (1024 * 1024)

/* what the subscription on the parent takes from the clients of the
 * sub-mux besides their weight: the inputs keep tuners from the EPG and
 * from scans by these flags, and take their priority for streaming by them
 * (those of the client that weighs most) */
#define SUBMUX_CLIENT_FLAGS \
  (SUBSCRIPTION_STREAMING | SUBSCRIPTION_EPG | SUBSCRIPTION_INITSCAN | \
   SUBSCRIPTION_IDLESCAN | SUBSCRIPTION_USERSCAN | \
   SUBSCRIPTION_PATH_FIXED | SUBSCRIPTION_PATH_ROTOR)
/* ... and SUBSCRIPTION_NOMOVE while every client has it: a sub-mux is
 * never tuned itself, the tuner of its parent moves the dish. An EPG grab
 * of a sub-mux moves it no more than one of a mux at the top; a viewer of
 * the sub-mux moves it as for any mux */

#define SUBMUX_CHAIN_MAX      8     /* stages of a chain */
#define SUBMUX_IN_PIDS        32    /* PIDs a first stage may ask for */

typedef struct mpegts_submux mpegts_submux_t;

/* a stage of a running chain */
typedef struct submux_link {
  const decap_stage_t *sl_stage;
  const char          *sl_address;  /* in sm_chain, or sl_own */
  char                *sl_own;      /* the address with the field of config.dab_audio */
  void                *sl_inst;
  mpegts_submux_t     *sl_sm;
  int                  sl_index;
} submux_link_t;

struct mpegts_submux {
  mpegts_mux_instance_t *sm_mmi;
  th_subscription_t     *sm_sub;    /* raw subscription on the parent */
  tvh_uuid_t             sm_carry_svc;  /* the service of the parent that carries ... */
  uint16_t               sm_carry_pids[SUBMUX_IN_PIDS]; /* ... these PIDs for it */
  int                    sm_carry_n;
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
  /* what the subscription on the parent last told: it delivers, or why it
   * did not start (for a scan of the sub-mux that sees no data) */
  int                    sm_parent_delivers;
  int                    sm_parent_code;
  int64_t                sm_parent_start;  /* when the service of the parent that it is taken
                                            * from was started (global lock) */
  int                    sm_scan_looks;    /* (global lock) */
  /* ... and for how long a scan waits for the first packet of its own: what
   * its stages say they may take (start_ms), from when the parent delivers;
   * when the first one came (0: none yet) */
  int                    sm_start_ms;
  int64_t                sm_delivers_since; /* atomic */
  int64_t                sm_out_since;      /* atomic */
  decap_host_t           sm_host;          /* what its stages are given: the host, and what it knows of this sub-mux */
  tvh_uuid_t             sm_mux_uuid;      /* the sub-mux: for what its last stage has beside its stream */
  /* how a stage of the chain receives - one that demodulates what a radio
   * delivers: the thread asks it twice a second, the monitor shows what it
   * said the way a tuner's values are shown */
  int                    sm_signal_link;   /* the stage, -1: none tells */
  int64_t                sm_signal_next;   /* the thread: when to ask again */
  tvh_mutex_t            sm_signal_lock;
  decap_signal_t         sm_signal;
  int                    sm_signal_valid;
  int64_t                sm_signal_at;     /* when the stage last gave its values */
  /* what its stages count (decap_stats_t): the units they lost and dropped
   * as broken, shown as the transport errors of the sub-mux; asked by the
   * thread with the signal, kept under sm_signal_lock */
  int                    sm_stats_any;     /* a stage counts */
  uint64_t               sm_stats_bad;
  uint64_t               sm_stats_told;    /* ... of it in the transport errors (the monitor) */
  /* The part of it that was missing before a stage. This is a fault of the
   * reception, unless the queue of the sub-mux has dropped something. A broken
   * unit, on the other hand, may have been broadcast like that */
  uint64_t               sm_stats_lost;
  uint64_t               sm_stats_lost_told;
  size_t                 sm_dropped_told;  /* the drops of the queue known to the monitor */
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

/* a chain cut into its stages: the names and addresses point into its own
 * copy of the text */
typedef struct submux_chain {
  char       *sc_text;
  const char *sc_name[SUBMUX_CHAIN_MAX];
  const char *sc_address[SUBMUX_CHAIN_MAX];
  int         sc_n;   /* the stages; -1: too many, or one without a name */
} submux_chain_t;

/* the chain of a text (NULL: ""); how many stages it has */
static int
submux_chain_parse ( submux_chain_t *c, const char *text )
{
  c->sc_text = strdup(text ?: "");
  c->sc_n = c->sc_text ? submux_chain_cut(c->sc_text, c->sc_name, c->sc_address, SUBMUX_CHAIN_MAX)
                       : -1;
  return c->sc_n;
}

static void
submux_chain_free ( submux_chain_t *c )
{
  free(c->sc_text);
  c->sc_text = NULL;
}

/* the stages of a chain, for a parent that gives this kind: each one known,
 * each takes what the one before gives, the last one gives what is wanted
 * (a TS, for a sub-mux). 0, else -1 and why */
static int
submux_chain_resolve_to ( const submux_chain_t *c, decap_kind_t kind, decap_kind_t want,
                          const decap_stage_t **stage, char *err, size_t errlen )
{
  const decap_stage_t *st;
  int i;

  if (c->sc_n <= 0) {
    snprintf(err, errlen, "not \"stage address / stage address\" with up to %d stages",
             SUBMUX_CHAIN_MAX);
    return -1;
  }
  for (i = 0; i < c->sc_n; i++) {
    st = decap_stage_find(c->sc_name[i]);
    if (st == NULL) {
      snprintf(err, errlen, "no stage '%s' (the plugin with it is not loaded?)", c->sc_name[i]);
      return -1;
    }
#ifdef DECAP_MADE_NOTHING
    if (DECAP_STAGE_VALUE(st, made) & DECAP_MADE_NOTHING) {
      snprintf(err, errlen, "the stage %s only tells names, it unpacks nothing", st->name);
      return -1;
    }
#endif
    if (st->in != kind) {
      snprintf(err, errlen, "the stage %s takes %s, %s gives %s", st->name,
               mpegts_decap_kind_name(st->in), i ? "the stage before it" : "the parent mux",
               mpegts_decap_kind_name(kind));
      return -1;
    }
    stage[i] = st;
    kind = st->out;
  }
  if (kind != want) {
    snprintf(err, errlen, "the chain ends with %s, not with %s",
             mpegts_decap_kind_name(kind),
             want == DECAP_TS ? "a transport stream" : mpegts_decap_kind_name(want));
    return -1;
  }
  return 0;
}

static int
submux_chain_resolve ( const submux_chain_t *c, decap_kind_t kind, const decap_stage_t **stage,
                       char *err, size_t errlen )
{
  return submux_chain_resolve_to(c, kind, DECAP_TS, stage, err, errlen);
}

char *
mpegts_submux_chain_canon ( const char *text )
{
  submux_chain_t c;
  size_t len, o = 0;
  char *s;
  int i;

  if (submux_chain_parse(&c, text) <= 0) {
    submux_chain_free(&c);
    return strdup(text ?: "");
  }
  /* (no longer than the text with " / " for each "/") */
  len = strlen(text) + 2 * SUBMUX_CHAIN_MAX + 1;
  if ((s = malloc(len)) != NULL)
    for (i = 0; i < c.sc_n; i++)
      o += snprintf(s + o, len - o, "%s%s%s%s", i ? " / " : "", c.sc_name[i],
                    c.sc_address[i][0] ? " " : "", c.sc_address[i]);
  submux_chain_free(&c);
  return s;
}

/* What tells the stream of a chain from another: the chain without the
 * address fields its stages name as their options (decap_stage_t.options:
 * how a stage works on a stream, not which stream - "aac=latm" of the DAB
 * stages, "audio=aac" of a station). A probe tells a chain without them and
 * a user may put them in: the chain is the sub-mux it was all the same.
 * Into buf; -1 for a text that is no chain or does not fit (it is compared
 * as it is then). Stages that are not loaded have no options known */
#define SUBMUX_IDENT_MAX 768

static int
submux_chain_identity ( const char *text, char *buf, size_t len )
{
  char copy[SUBMUX_IDENT_MAX];
  const char *name[SUBMUX_CHAIN_MAX];
  const char *address[SUBMUX_CHAIN_MAX];
  size_t o = 0;
  int n, i;

  if (text == NULL || strlen(text) >= sizeof(copy))
    return -1;
  strcpy(copy, text);
  if ((n = submux_chain_cut(copy, name, address, SUBMUX_CHAIN_MAX)) <= 0)
    return -1;
  for (i = 0; i < n; i++) {
    o += snprintf(buf + o, len - o, "%s%s ", i ? " / " : "", name[i]);
    if (o >= len)
      return -1;
    o += decap_addr_identity(decap_stage_find(name[i]), address[i], buf + o, len - o);
    if (o >= len)
      return -1;
  }
  return 0;
}

int
mpegts_submux_chain_same ( const char *a, const char *b )
{
  char ia[SUBMUX_IDENT_MAX], ib[SUBMUX_IDENT_MAX];

  if (a == NULL || b == NULL)
    return 0;
  if (!strcmp(a, b))
    return 1;
  return submux_chain_identity(a, ia, sizeof(ia)) == 0 &&
         submux_chain_identity(b, ib, sizeof(ib)) == 0 && !strcmp(ia, ib);
}

/* the input stream a chain picks out of the BBFrames of a transponder, -1
 * none: only "bbf-ts stream=<n>" */
static int
submux_chain_isi ( const char *text )
{
  submux_chain_t c;
  char *end;
  long isi = -1;

  /* (asked for each sub-mux in the searches of a network, under
   * global_lock: the chains of other stages are not copied and cut) */
  if (text == NULL || strncmp(text + strspn(text, " "), "bbf-ts", 6))
    return -1;
  if (submux_chain_parse(&c, text) == 1 &&
      !strcmp(c.sc_name[0], "bbf-ts") && !strncmp(c.sc_address[0], "stream=", 7)) {
    isi = strtol(c.sc_address[0] + 7, &end, 10);
    if (end == c.sc_address[0] + 7 || *end != '\0' || isi < 0 || isi > 255)
      isi = -1;
  }
  submux_chain_free(&c);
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

/*
 * What a sub-mux is called.
 *
 * The probe that finds it has a label for each stage of its chain - what
 * the find of that stage was called: "PID 301", "ISI 171", the name of a DAB
 * ensemble, an address, nothing. They are stored one after the other, a tab
 * between (mm_sub_label). A label stored before that was so, or one a user
 * gave, names the whole: what it starts with of the stages before the last,
 * as they call their finds ("ISI <n>", "PID <n>", "T2MI <n>"), is theirs,
 * the rest that of the last.
 *
 * A stream of its chain that gives no TS of its own - an input stream with
 * GSE, "gse stream=171" - is a level above the sub-mux: the sub-mux is
 * called by what comes after it. A PID or a multicast group is no level:
 * it is where the sub-mux is, its address.
 */
#define SUBMUX_LABEL_LEN 64

/* the labels of the n stages, in `text` (a copy of mm_sub_label, cut in
 * place) and `canon` */
static void
submux_stage_labels ( char *text, const char *const *name, const char *const *address, int n,
                      const char **label, char canon[][SUBMUX_LABEL_LEN] )
{
  char *s = text;
  char *t;
  size_t l;
  int parts = 1;
  int i;

  for (t = text; *t; t++)
    if (*t == '\t')
      parts++;
  for (i = 0; i < n; i++)
    label[i] = "";
  if (n <= 0)
    return;
  if (parts == n) {
    for (i = 0; i < n; i++) {
      label[i] = s;
      if ((t = strchr(s, '\t')) != NULL) {
        *t = '\0';
        s = t + 1;
      }
    }
    return;
  }
  /* one label for the whole */
  for (t = text; *t; t++)
    if (*t == '\t')
      *t = ' ';
  for (i = 0; i < n - 1; i++) {
    canon[i][0] = '\0';
    if (!strncmp(address[i], "stream=", 7))
      snprintf(canon[i], SUBMUX_LABEL_LEN, "ISI %s", address[i] + 7);
    else if (!strncmp(address[i], "pid=", 4))
      snprintf(canon[i], SUBMUX_LABEL_LEN, "%s %s", !strcmp(name[i], "t2mi") ? "T2MI" : "PID",
               address[i] + 4);
    l = strlen(canon[i]);
    if (l == 0 || strncmp(s, canon[i], l) || (s[l] != ' ' && s[l] != '\0'))
      break;
    label[i] = canon[i];
    s += l;
    s += strspn(s, " ");
  }
  label[n - 1] = s;
}

/* how many stages at the start of a chain are levels above what it ends
 * in: up to the last stream that is not its last stage */
static int
submux_chain_levels ( const char *const *address, int n )
{
  int levels = 0;
  int i;

  for (i = 0; i < n - 1; i++)
    if (!strncmp(address[i], "stream=", 7))
      levels = i + 1;
  return levels;
}

mpegts_service_t *
mpegts_submux_carrier ( const mpegts_mux_t *mm )
{
  mpegts_mux_t *parent;

  if (mm->mm_sub_service == 0 || (parent = mpegts_submux_parent(mm)) == NULL)
    return NULL;
  return mpegts_service_find(parent, mm->mm_sub_service, 0, 0, NULL);
}

/* the name of the service of its parent a sub-mux is carried in, NULL: it
 * is in none, or that one has no name */
static const char *
submux_carrier_name ( const mpegts_mux_t *mm )
{
  mpegts_service_t *svc = mpegts_submux_carrier(mm);

  return svc && svc->s_dvb_svcname && svc->s_dvb_svcname[0] ? svc->s_dvb_svcname : NULL;
}

/* whether what a stage calls its find is a name of its own, not where the
 * find is in other words: the multicast group ("239.1.2.3:1234" at
 * "239.1.2.3:1234;cmd=x"), the PID ("PID 301", "T2MI 4096" at "pid=...") */
static int
submux_label_names ( const char *label, const char *address )
{
  const char *num;
  size_t l;

  if (label == NULL || label[0] == '\0')
    return 0;
  if (address == NULL)
    return 1;
  l = strlen(label);
  if (!strncmp(address, label, l))
    return 0;
  if (!strncmp(address, "pid=", 4)) {
    num = address + 4;
    if (l > strlen(num) + 1 && !strcmp(label + l - strlen(num), num) &&
        label[l - strlen(num) - 1] == ' ' && strchr(label, ' ') == label + l - strlen(num) - 1)
      return 0;
  }
  return 1;
}

/* What a stream found in a service is called: as that service - it stands
 * in its place - and, where the find has a name of its own, that after it.
 * 0: the service has no name */
int
mpegts_submux_carried_label ( const char *carrier, const char *label, const char *address,
                              char *buf, size_t len )
{
  const int own = submux_label_names(label, address);

  if (carrier == NULL || carrier[0] == '\0')
    return 0;
  snprintf(buf, len, "%s%s%s", carrier, own ? " \xc2\xb7 " : "", own ? label : "");
  return 1;
}

/* the levels a sub-mux lies below in its parent, as they are called ("ISI
 * 171"); "" none */
void
mpegts_submux_level ( const mpegts_mux_t *mm, char *buf, size_t len )
{
  submux_chain_t c;
  const char *label[SUBMUX_CHAIN_MAX];
  char canon[SUBMUX_CHAIN_MAX][SUBMUX_LABEL_LEN];
  char *text = strdup(mm->mm_sub_label ?: "");
  const int n = submux_chain_parse(&c, mm->mm_sub_chain);
  const char *const *name = c.sc_name;
  const char *const *address = c.sc_address;
  size_t o = 0;
  int levels;
  int i;

  *buf = '\0';
  if (n > 0) {
    submux_stage_labels(text, name, address, n, label, canon);
    levels = submux_chain_levels(address, n);
    for (i = 0; i < levels && o + 1 < len; i++) {
      /* (a stream is called by its number where its find had no label) */
      /* (a stream of the BBFrames of a T2-MI PID is a PLP, of a
       * transponder an input stream) */
      if (label[i][0])
        o += snprintf(buf + o, len - o, "%s%s", o ? " " : "", label[i]);
      else if (!strncmp(address[i], "stream=", 7))
        o += snprintf(buf + o, len - o, "%s%s %s", o ? " " : "",
                      i > 0 && !strcmp(name[i - 1], "t2mi") ? "PLP" : "ISI", address[i] + 7);
    }
  }
  free(text);
  submux_chain_free(&c);
}

/* the name of a sub-mux below its parent and the levels it lies below: that
 * of the service it is carried in (and its own after it); else its labels
 * from the last level on; else the address it is at; else what the stage
 * that makes it calls itself */
void
mpegts_submux_label ( const mpegts_mux_t *mm, char *buf, size_t len )
{
  submux_chain_t c;
  const char *label[SUBMUX_CHAIN_MAX];
  char canon[SUBMUX_CHAIN_MAX][SUBMUX_LABEL_LEN];
  char *text = strdup(mm->mm_sub_label ?: "");
  const int n = submux_chain_parse(&c, mm->mm_sub_chain);
  const char *const *name = c.sc_name;
  const char *const *address = c.sc_address;
  const decap_stage_t *st;
  size_t o = 0;
  int i;

  *buf = '\0';
  if (n <= 0) {
    snprintf(buf, len, "%s", mm->mm_sub_chain ?: "");
  } else {
    submux_stage_labels(text, name, address, n, label, canon);
    /* (what the mux calls it is what its last stage is called) */
    if (mm->mm_sub_given && mm->mm_sub_given[0])
      label[n - 1] = mm->mm_sub_given;
    if (!mpegts_submux_carried_label(submux_carrier_name(mm), label[n - 1], address[n - 1], buf, len)) {
      for (i = submux_chain_levels(address, n); i < n && o + 1 < len; i++)
        if (label[i][0])
          o += snprintf(buf + o, len - o, "%s%s", o ? " " : "", label[i]);
      if (o == 0) {
        if (address[n - 1][0])
          snprintf(buf, len, "%s", address[n - 1]);
        else if ((st = decap_stage_find(name[n - 1])) != NULL)
          snprintf(buf, len, "%s", st->title);
        else
          snprintf(buf, len, "%s", name[n - 1]);
      }
    }
  }
  free(text);
  submux_chain_free(&c);
}

/* what a sub-mux is called by itself, without the levels it lies below
 * and the service it is carried in: the name given to it, else the label
 * of its last stage (empty without one) */
void
mpegts_submux_own_label ( const mpegts_mux_t *mm, char *buf, size_t len )
{
  submux_chain_t c;
  const char *label[SUBMUX_CHAIN_MAX];
  char canon[SUBMUX_CHAIN_MAX][SUBMUX_LABEL_LEN];
  char *text = strdup(mm->mm_sub_label ?: "");
  const int n = submux_chain_parse(&c, mm->mm_sub_chain);

  *buf = '\0';
  if (n > 0 && text) {
    submux_stage_labels(text, c.sc_name, c.sc_address, n, label, canon);
    snprintf(buf, len, "%s",
             mm->mm_sub_given && mm->mm_sub_given[0] ? mm->mm_sub_given : label[n - 1]);
  }
  free(text);
  submux_chain_free(&c);
}

/* (a stage has a title: the registry of tvh-decap takes none without) */
void
mpegts_submux_type ( const mpegts_mux_t *mm, char *buf, size_t len )
{
  submux_chain_t c;
  const int n = submux_chain_parse(&c, mm->mm_sub_chain);
  const decap_stage_t *st = n > 0 ? decap_stage_find(c.sc_name[n - 1]) : NULL;

  if (n <= 0)
    *buf = '\0';
  else
    snprintf(buf, len, "%s", st ? st->title : c.sc_name[n - 1]);
  submux_chain_free(&c);
}

/* the transponder at the root of a sub-mux (in a sub-mux ...), mm itself
 * for a mux at the top; a cycle in the configuration ends the walk */
mpegts_mux_t *
mpegts_submux_root ( mpegts_mux_t *mm )
{
  mpegts_mux_t *p;
  int depth = 0;

  while (mpegts_mux_is_submux(mm) && depth++ < 64 && (p = mpegts_submux_parent(mm)) != NULL)
    mm = p;
  return mm;
}

/* a sub-mux on the sub-mux input holds a raw subscription to its parent:
 * when the parent goes (deleted, set to ignore), that subscription would be
 * unsubscribed without UNSUBSCRIBE_FINAL and stay as a zombie, which a later
 * reweight links into the list of subscriptions again. Its children stop
 * first, and free their subscriptions themselves. A sub-mux that a tuner
 * takes directly (an input stream) does not hang on the parent and runs on;
 * the grandchildren hang on the children, which only stop */
void
mpegts_submux_stop_children ( mpegts_mux_t *parent )
{
  mpegts_mux_t *sub;

  lock_assert(&global_lock);
  MPEGTS_SUBMUX_FOREACH(sub, parent)
    if (sub->mm_active && sub->mm_active->mmi_submux)
      sub->mm_stop(sub, 1, SM_CODE_SOURCE_DELETED);
}

int
mpegts_submux_on_parent ( const mpegts_mux_t *mm )
{
  const mpegts_submux_t *sm = mm->mm_active ? mm->mm_active->mmi_submux : NULL;

  lock_assert(&global_lock);
  return sm != NULL && sm->sm_sub != NULL && sm->sm_sub->ths_current_instance != NULL;
}

/* the sub-muxes of a mux that is deleted go with it, theirs too: they
 * would stay with a parent that is not there, never to start again. The
 * list changes with each delete: the walk starts over each time */
void
mpegts_submux_delete_children ( mpegts_mux_t *parent )
{
  mpegts_mux_t *sub;

  lock_assert(&global_lock);
again:
  MPEGTS_SUBMUX_FOREACH(sub, parent)
    if (!sub->mm_deleting) {
      tvhinfo(LS_DECAP, "%s - deleted with its parent", sub->mm_nicename);
      sub->mm_delete(sub, 1);
      goto again;
    }
}

/* (a level deeper than any chain makes is a loop of parent links) */
static int
submux_tree_has_services ( mpegts_mux_t *mm, int depth )
{
  mpegts_mux_t *sub;

  if (!LIST_EMPTY(&mm->mm_services))
    return 1;
  if (depth >= 16)
    return 0;
  MPEGTS_SUBMUX_FOREACH(sub, mm)
    if (!sub->mm_deleting && submux_tree_has_services(sub, depth + 1))
      return 1;
  return 0;
}

int
mpegts_submux_tree_has_services ( mpegts_mux_t *mm )
{
  lock_assert(&global_lock);
  return submux_tree_has_services(mm, 0);
}

/* Does the chain start in the BBFrames of a transponder ("bbf-ts stream=<n>",
 * "gse stream=<n>")? If its first stage is unknown, because the plugin is not
 * loaded, the answer is no. */
static int
submux_chain_of_frames ( const char *text )
{
  const decap_stage_t *st = NULL;
  submux_chain_t c;

  if (submux_chain_parse(&c, text) > 0)
    st = decap_stage_find(c.sc_name[0]);
  submux_chain_free(&c);
  return st != NULL && st->in == DECAP_GS;
}

static int
submux_tree_mapped ( mpegts_mux_t *mm, int depth )
{
  mpegts_service_t *s;
  mpegts_mux_t *sub;

  LIST_FOREACH(s, &mm->mm_services, s_dvb_mux_link)
    if (!LIST_EMPTY(&s->s_channels))
      return 1;
  if (depth >= 16)
    return 0;
  MPEGTS_SUBMUX_FOREACH(sub, mm)
    if (!sub->mm_deleting && (depth > 0 || !submux_chain_of_frames(sub->mm_sub_chain)) &&
        submux_tree_mapped(sub, depth + 1))
      return 1;
  return 0;
}

int
mpegts_submux_ts_mapped ( mpegts_mux_t *mm )
{
  lock_assert(&global_lock);
  return submux_tree_mapped(mm, 0);
}

mpegts_mux_t *
mpegts_submux_find ( mpegts_mux_t *parent, const char *chain )
{
  char want[SUBMUX_IDENT_MAX], has[SUBMUX_IDENT_MAX];
  const int ident = submux_chain_identity(chain, want, sizeof(want)) == 0;
  mpegts_mux_t *sub;

  /* (by what the chains are of, not by their text: mpegts_submux_chain_same()) */
  MPEGTS_SUBMUX_FOREACH(sub, parent) {
    if (sub->mm_sub_chain == NULL)
      continue;
    if (!strcmp(sub->mm_sub_chain, chain))
      return sub;
    if (ident && submux_chain_identity(sub->mm_sub_chain, has, sizeof(has)) == 0 && !strcmp(has, want))
      return sub;
  }
  return NULL;
}

/* a field of what the last scan of the parent found at the chain of a
 * sub-mux ("info", "content"), into buf; "" none */
static void
submux_find_field ( mpegts_mux_t *mm, const char *field, char *buf, size_t len )
{
  mpegts_mux_t *parent = mpegts_mux_is_submux(mm) ? mpegts_submux_parent(mm) : NULL;
  htsmsg_field_t *f;
  htsmsg_t *e;
  const char *chain, *value;

  *buf = '\0';
  if (parent == NULL || parent->mm_probe_finds == NULL)
    return;
  HTSMSG_FOREACH(f, parent->mm_probe_finds) {
    if ((e = htsmsg_field_get_map(f)) == NULL)
      continue;
    chain = htsmsg_get_str(e, "chain");
    value = htsmsg_get_str(e, field);
    if (chain && value && mpegts_submux_chain_same(chain, mm->mm_sub_chain)) {
      snprintf(buf, len, "%s", value);
      return;
    }
  }
}

void
mpegts_submux_info ( mpegts_mux_t *mm, char *buf, size_t len )
{
  submux_find_field(mm, "info", buf, len);
}

void
mpegts_submux_content ( mpegts_mux_t *mm, char *buf, size_t len )
{
  submux_find_field(mm, "content", buf, len);
}


/* a field of a line of found_streams: names come from the broadcast, a tab
 * or a line break in them would make fields and lines of their own */
static const char *
submux_found_field ( const char *in, char *out, size_t len )
{
  size_t i;

  if (in == NULL)
    return "";
  for (i = 0; in[i] && i + 1 < len; i++)
    out[i] = (in[i] == '\t' || in[i] == '\n' || in[i] == '\r') ? ' ' : in[i];
  out[i] = '\0';
  return out;
}

void
mpegts_submux_found_streams ( mpegts_mux_t *mm, char *buf, size_t len )
{
  htsmsg_field_t *f;
  htsmsg_t *e;
  const char *chain, *out, *label, *info, *content;
  mpegts_service_t *ms;
  char name[256];
  char lbuf[256], ibuf[512], cbuf[40];
  char svc[16];
  uint32_t sid;
  size_t n = 0, w;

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
    content = htsmsg_get_str(e, "content");
    /* (the service of the mux the stream is in, where one has it: it is
     * called as that service, like a sub-mux in one; empty before a content) */
    svc[0] = '\0';
    if (content)
      snprintf(svc, sizeof(svc), "\t");
    if ((sid = htsmsg_get_u32_or_default(e, "service", 0)) != 0) {
      snprintf(svc, sizeof(svc), "\t%u", sid);
      ms = mpegts_service_find(mm, sid, 0, 0, NULL);
      if (ms && mpegts_submux_carried_label(ms->s_dvb_svcname, label, htsmsg_get_str(e, "address"),
                                            name, sizeof(name)))
        label = name;
    }
    w = snprintf(buf + n, len - n, "%s%s\t%s\t%s%s%s%s", n ? "\n" : "", chain,
                 submux_found_field(label, lbuf, sizeof(lbuf)),
                 submux_found_field(info, ibuf, sizeof(ibuf)), svc,
                 content ? "\t" : "", submux_found_field(content, cbuf, sizeof(cbuf)));
    /* whole lines only: one that does not fit goes, with the rest */
    if (w >= len - n) {
      buf[n] = '\0';
      return;
    }
    n += w;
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
 *   3: its parent delivers, but its stages may still take their time to
 *      their first packet (or it just came, or tables of it came that are
 *      not whole yet): the scan looks again in a second
 */
#define SUBMUX_SCAN_LOOKS 12

/* a table the scan waits for came and is not whole yet. tvheadend takes a
 * table for whole when it came a second time; a stage may send its tables
 * seldom - one that hands on segments of a TS has the PAT and the PMT once
 * in each (seen: every four seconds) */
static int
mpegts_submux_tables_came ( mpegts_mux_t *mm )
{
  mpegts_table_t *mt;
  int r = 0;

  tvh_mutex_lock(&mm->mm_tables_lock);
  LIST_FOREACH(mt, &mm->mm_tables, mt_link)
    if ((mt->mt_flags & MT_QUICKREQ) && mt->mt_count && !mt->mt_complete) {
      r = 1;
      break;
    }
  tvh_mutex_unlock(&mm->mm_tables_lock);
  return r;
}

int
mpegts_submux_scan_wait ( mpegts_mux_t *mm )
{
  mpegts_mux_instance_t *mmi = mm->mm_active;
  mpegts_submux_t *sm;
  mpegts_mux_t *parent;
  int64_t since;
  int code;

  lock_assert(&global_lock);

  if (!mpegts_mux_is_submux(mm) || mmi == NULL || (sm = mmi->mmi_submux) == NULL)
    return 0;
  if (atomic_get(&sm->sm_parent_delivers)) {
    /* a sub-mux in a sub-mux: that one may wait for its own parent */
    parent = mpegts_submux_parent(mm);
    if (parent && (code = mpegts_submux_scan_wait(parent)) != 0)
      return code;
    /* stages that do not deliver at once (a receiver that waits for the name
     * of a station, a program that is started) are given the time they say
     * they may take; and the first packets are not the tables yet */
    since = atomic_get_s64(&sm->sm_out_since);
    if (since == 0 && sm->sm_start_ms > 0 &&
        mclk() - atomic_get_s64(&sm->sm_delivers_since) < ms2mono(sm->sm_start_ms))
      return 3;
    if (since != 0 && sm->sm_start_ms > 0 && mclk() - since < sec2mono(2))
      return 3;
    /* (the scan ends by itself when its tables are whole: this only keeps it
     * from giving up between the first and the second coming of a table,
     * for as long as the stage may take to its first packet) */
    if (since != 0 && sm->sm_start_ms > 0 && mclk() - since < ms2mono(sm->sm_start_ms) &&
        mpegts_submux_tables_came(mm))
      return 3;
    return 0;
  }
  code = atomic_get(&sm->sm_parent_code);
  if (code == SM_CODE_NO_FREE_ADAPTER || code == SM_CODE_SUBSCRIPTION_OVERRIDDEN)
    return 2;
  if (code == 0) {
    /* (a client waits until every tuner has tried the transponder. A scan
     * gives up with a tune that has no signal, as the scan of the
     * transponder itself does) */
    if (mpegts_mux_tune_dead(mm))
      return 0;
    return ++sm->sm_scan_looks <= SUBMUX_SCAN_LOOKS ? 1 : 0;
  }
  return 0;
}

/* whether the sub-mux gets the stream it is unpacked from. If it lies in
 * another sub-mux, that one has to get its own stream too: it counts as
 * delivering as soon as it has started */
static int
submux_gets_stream ( const mpegts_mux_t *mm )
{
  mpegts_submux_t *sm;

  while (mm && mm->mm_active && (sm = mm->mm_active->mmi_submux) != NULL) {
    if (!atomic_get(&sm->sm_parent_delivers))
      return 0;
    mm = mpegts_submux_parent(mm);
  }
  return 1;
}

void
mpegts_submux_scan_ends ( mpegts_mux_t *mm )
{
  lock_assert(&global_lock);

  if (mm->mm_active == NULL || mm->mm_active->mmi_submux == NULL)
    return;
  mm->mm_scan_rx.path = mpegts_mux_path_tuned(mm);
  mm->mm_scan_rx.looked = submux_gets_stream(mm) || mpegts_mux_tune_no_signal(mm);
}

const char *
mpegts_submux_stream_kind ( mpegts_mux_t *mm )
{
  return mpegts_decap_kind_name(mpegts_decap_mux_kind(mm));
}

int
mpegts_submux_chain_check ( mpegts_mux_t *parent, const char *text, char *err, size_t errlen )
{
  const decap_stage_t *stage[SUBMUX_CHAIN_MAX];
  submux_chain_t c;
  int r;

  submux_chain_parse(&c, text);
  r = submux_chain_resolve(&c, mpegts_decap_mux_kind(parent), stage, err, errlen);
  submux_chain_free(&c);
  return r;
}

int
mpegts_submux_chain_stages
  ( mpegts_mux_t *mm, const char *text, decap_kind_t want, const decap_stage_t **stage,
    const char **address, int max, char **copy, char *err, size_t errlen )
{
  const decap_stage_t *st[SUBMUX_CHAIN_MAX];
  submux_chain_t c;
  int i, n;

  *copy = NULL;
  n = submux_chain_parse(&c, text);
  if (submux_chain_resolve_to(&c, mpegts_decap_mux_kind(mm), want, st, err, errlen)) {
    submux_chain_free(&c);
    return -1;
  }
  if (n > max) {
    snprintf(err, errlen, "more than %d stages", max);
    submux_chain_free(&c);
    return -1;
  }
  for (i = 0; i < n; i++) {
    stage[i] = st[i];
    address[i] = c.sc_address[i];
  }
  /* (the addresses point into the text of the chain: the caller's now) */
  *copy = c.sc_text;
  return n;
}

/* the service of the parent whose PMT lists the PIDs the first stage of the
 * chain names - as a scan finds it for a sub-mux it found: its PIDs are
 * taken through that service then, descrambled where it is scrambled. 0:
 * none, more than one, or a first stage that names no PIDs */
uint16_t
mpegts_submux_chain_service ( mpegts_mux_t *parent, const char *text )
{
  const decap_stage_t *stage[SUBMUX_CHAIN_MAX];
  submux_chain_t c;
  uint16_t pids[SUBMUX_IN_PIDS];
  char err[160];
  uint16_t sid = 0;
  int n = 0;

  submux_chain_parse(&c, text);
  if (submux_chain_resolve(&c, mpegts_decap_mux_kind(parent), stage, err, sizeof(err)) == 0 &&
      DECAP_STAGE_HAS(stage[0], in_pids))
    n = stage[0]->in_pids(c.sc_address[0], pids, SUBMUX_IN_PIDS);
  if (n > 0)
    sid = mpegts_decap_service_of_pids(parent, pids, MIN(n, SUBMUX_IN_PIDS));
  submux_chain_free(&c);
  return sid;
}

/* the first stage of the chain of a sub-mux - the one that takes what its
 * parent gives - and the address of that stage; NULL: no sub-mux, or its
 * chain is none for its parent */
const decap_stage_t *
mpegts_submux_first_stage ( const mpegts_mux_t *sub, char *address, size_t len )
{
  const decap_stage_t *stage[SUBMUX_CHAIN_MAX];
  const decap_stage_t *st = NULL;
  mpegts_mux_t *parent = mpegts_submux_parent(sub);
  submux_chain_t c;
  char err[160];

  if (parent == NULL || !mpegts_mux_is_submux(sub))
    return NULL;
  submux_chain_parse(&c, sub->mm_sub_chain);
  if (submux_chain_resolve(&c, mpegts_decap_mux_kind(parent), stage, err, sizeof(err)) == 0) {
    st = stage[0];
    strlcpy(address, c.sc_address[0] ?: "", len);
  }
  submux_chain_free(&c);
  return st;
}

/* A sub-mux given its chain by hand - made through the API, or its chain
 * changed: as a scan has it, its PIDs are taken through the service whose
 * PMT lists them (0: as they are), the name the parent gave the old stream
 * goes, and it is named anew. The stream id in its tuning follows the
 * chain: an input stream of a transponder is tuned directly by the stream
 * of its chain (as the load sets it, dvb_network_isi_load), another
 * sub-mux has that of its parent (as mpegts_submux_create gives it). The
 * service it is carried in */
uint16_t
mpegts_submux_chain_new ( mpegts_mux_t *sub )
{
  mpegts_mux_t *parent = mpegts_submux_parent(sub);
  uint16_t sid;
  int isi;

  lock_assert(&global_lock);
  if ((isi = mpegts_submux_isi(sub)) >= 0)
    ((dvb_mux_t *)sub)->lm_tuning.dmc_fe_stream_id = isi;
  else if (parent && idnode_is_instance(&sub->mm_id, &dvb_mux_dvbs_class) &&
           idnode_is_instance(&parent->mm_id, &dvb_mux_dvbs_class))
    ((dvb_mux_t *)sub)->lm_tuning.dmc_fe_stream_id =
      ((dvb_mux_t *)parent)->lm_tuning.dmc_fe_stream_id;
  sid = parent && sub->mm_sub_chain ? mpegts_submux_chain_service(parent, sub->mm_sub_chain) : 0;
  sub->mm_sub_service = sid;
  free(sub->mm_sub_given);
  sub->mm_sub_given = NULL;
  mpegts_mux_update_nice_name(sub);
  mpegts_mux_update_names(sub);
  idnode_changed(&sub->mm_id);
  return sid;
}

/* a new sub-mux: the tuning of its parent (what its network class needs) and
 * its settings, the parent, the chain, the label - not what belongs to the TS
 * of the parent (its ids, also the ONID its SDT told, its EPG module, its
 * character set, a SID filter) or to the mux itself (the name the mux it is
 * in gives it). An input stream of a transponder has its stream id in its
 * tuning, for a tuner that picks the stream itself. (All the parent saves
 * is taken but what was measured of it - PO_STATE - and this list: a
 * setting a mux gets later goes into new sub-muxes unless it is named here) */
mpegts_mux_t *
mpegts_submux_create ( mpegts_mux_t *parent, const char *chain, const char *label )
{
  static const char *const drop[] = {
    "parent", "parent_service", "chain", "label", "sub_given", "frames", "uuid", "name", "created",
    "network", "network_uuid",
    "pnetwork_name", "num_svc", "num_chn", "onid", "sdt_onid", "tsid", "cridauth",
    "services_tsid", "services_onid", "services_other",
    "epg_module_id", "charset", "sid_filter", "sdr_window",
    /* a sub-mux comes out of its parent's stream: what the parent is
     * fetched by, its entry in a playlist and its SAT>IP frequencies are
     * not the sub-mux's (an automatic IPTV network matches its muxes by the
     * URL, the SAT>IP server by these frequencies) */
    "iptv_url", "iptv_ret_url", "iptv_url_cmpid", "iptv_substitute", "use_libav",
    "iptv_interface", "iptv_muxname", "channel_number", "iptv_sname", "iptv_epgid",
    "iptv_icon", "iptv_respawn", "iptv_kill", "iptv_kill_timeout", "iptv_env",
    "iptv_hdr", "iptv_tags", "iptv_satip_dvbt_freq", "iptv_satip_dvbc_freq",
    "iptv_satip_dvbs_freq", "iptv_buffer_limit", "iptv_send_reports", "iptv_atsc",
    "dvb_satip_dvbc_freq", "dvb_satip_dvbt_freq", "dvb_satip_dvbs_freq",
    /* nor whether the parent is on (a new sub-mux is), the settings of the
     * TS of the parent and its fast zap settings */
    "enabled", "tsid_zero", "pmt_06_ac3", "eit_tsid_nocheck", "prebuffer",
    "ecm_prefetch",
  };
  const idclass_t *ic;
  const property_t *p;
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
  for (ic = parent->mm_id.in_class; ic; ic = ic->ic_super)
    for (p = ic->ic_properties; p && p->id; p++)
      if (p->opts & PO_STATE)
        htsmsg_delete_field(conf, p->id);
  htsmsg_add_str(conf, "parent", idnode_uuid_as_str(&parent->mm_id, ubuf));
  htsmsg_add_str(conf, "chain", chain);
  if (label)
    htsmsg_add_str(conf, "label", label);
  isi = submux_chain_isi(chain);
  if (isi >= 0 && !mpegts_mux_is_submux(parent) &&
      idnode_is_instance(&parent->mm_id, &dvb_mux_dvbs_class))
    htsmsg_set_s32(conf, "stream_id", isi);
  /* what is found in a window of a radio is a carrier: a mux at its own
   * frequency, where its chain receives it */
  if (idnode_is_instance(&parent->mm_id, &dvb_mux_sdr_class))
    htsmsg_set_u32(conf, "frequency",
                   dvb_mux_sdr_chain_freq(chain, ((dvb_mux_t *)parent)->lm_tuning.dmc_fe_freq));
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

/* a tuner of the network that is on gives BBFrames (frames) / picks an
 * input stream itself; frames -1: any tuner that is on */
static int
submux_network_has ( mpegts_network_t *mn, int frames )
{
  mpegts_network_link_t *mnl;
  mpegts_input_t *mi;

  LIST_FOREACH(mnl, &mn->mn_inputs, mnl_mn_link) {
    mi = mnl->mnl_input;
    if (mi->mi_enabled && (frames < 0 || (frames ? mi->mi_frames : mi->mi_isi)))
      return 1;
  }
  return 0;
}

/* a tuner of the network that is on gives BBFrames (one turned off takes
 * no mux: a transponder tuned for them would wait for it for good) */
int
mpegts_submux_network_frames ( mpegts_network_t *mn )
{
  return submux_network_has(mn, 1);
}

int
mpegts_submux_isi_reachable ( mpegts_mux_t *mm )
{
  mpegts_mux_t *parent;

  /* (no tuners on yet: they may come, or be turned on) */
  if (mpegts_submux_isi(mm) < 0 || !submux_network_has(mm->mm_network, -1) ||
      submux_network_has(mm->mm_network, 0))
    return 1;
  parent = mpegts_submux_parent(mm);
  return parent && mpegts_decap_mux_kind(parent) == DECAP_GS && submux_network_has(mm->mm_network, 1);
}

/* the scan of a transponder is that of its input streams: no tuner of its
 * network that is on hears it as BBFrames, one picks input streams itself
 * (with no tuner that picks an input stream either, the transponder is
 * scanned as it is: what its demodulator gives is all there is) */
static int
submux_scan_by_streams ( mpegts_mux_t *mm )
{
  mpegts_network_t *mn = mm->mm_network;

  return !mpegts_mux_is_submux(mm) && idnode_is_instance(&mm->mm_id, &dvb_mux_dvbs_class) &&
         !LIST_EMPTY(&mn->mn_inputs) && !submux_network_has(mn, 1) && submux_network_has(mn, 0);
}

/* ... and so is its scan result: read when one of them was, failed when
 * all of them did - with the times of theirs -, none as long as one of them
 * was never scanned. (It had none for good: queued again at every start as
 * a mux never scanned, and all its streams scanned again each time.) */
void
mpegts_submux_streams_result ( mpegts_mux_t *mm )
{
  mpegts_mux_t *sub;
  time_t seen = 0, first = 0, tried = 0;
  int ok = 0, fail = 0, none = 0, r;

  if (!submux_scan_by_streams(mm))
    return;
  MPEGTS_SUBMUX_FOREACH(sub, mm) {
    if (mpegts_submux_isi(sub) < 0 || sub->mm_enabled != MM_ENABLE)
      continue;
    if (sub->mm_scan_result == MM_SCAN_OK || sub->mm_scan_result == MM_SCAN_PARTIAL)
      ok++;
    else if (sub->mm_scan_result == MM_SCAN_FAIL)
      fail++;
    else
      none++;
    seen = MAX(seen, sub->mm_scan_last_seen);
    tried = MAX(tried, sub->mm_scan_tried);
    if (sub->mm_scan_first && (first == 0 || sub->mm_scan_first < first))
      first = sub->mm_scan_first;
  }
  r = ok ? MM_SCAN_OK : (fail && !none) ? MM_SCAN_FAIL : MM_SCAN_NONE;
  if (r == MM_SCAN_NONE ||
      (mm->mm_scan_result == r && mm->mm_scan_last_seen == seen && mm->mm_scan_tried == tried))
    return;
  mm->mm_scan_result = r;
  mm->mm_scan_last_seen = seen;
  mm->mm_scan_tried = tried;
  if (first && (mm->mm_scan_first == 0 || first < mm->mm_scan_first))
    mm->mm_scan_first = first;
  idnode_changed(&mm->mm_id);
}

int
mpegts_submux_scan_streams ( mpegts_mux_t *mm, int weight, int flags, int delay )
{
  mpegts_mux_t *sub;
  int n = 0;

  if (!submux_scan_by_streams(mm))
    return 0;
  MPEGTS_SUBMUX_FOREACH(sub, mm)
    if (mpegts_submux_isi(sub) >= 0) {
      if (n++ == 0)
        tvhdebug(LS_DECAP, "%s - no tuner hears it as BBFrames: its input streams are scanned",
                 mm->mm_nicename);
      /* (a user scan of ways: the streams go through them) */
      if (mm->mm_scan_paths && sub->mm_scan_state != MM_SCAN_STATE_ACTIVE)
        sub->mm_scan_paths = mm->mm_scan_paths;
      mpegts_network_scan_queue_add(sub, weight, flags, delay);
    }
  /* (what they told so far; the ways are the streams' now) */
  if (n > 0) {
    mm->mm_scan_paths = 0;
    mpegts_submux_streams_result(mm);
  }
  return n > 0;
}

/* Passes the output of the stages on to the input path of the sub-mux, which
 * drops what it cannot keep up with */
static void
submux_out_dispatch ( mpegts_submux_t *sm )
{
  sm->sm_last_dispatch = mclk();
  mpegts_input_recv_packets(sm->sm_mmi, &sm->sm_out, MPEGTS_DATA_NO_HOLD, NULL);
}

/* The output of a stage goes to the next one, that of the last one is the
 * transport stream of the sub-mux. This is collected until the stages are done
 * with what the parent sent, or until there is a lot of it: a stage that puts
 * files together may make many megabytes out of the packet that completes one.
 * Nothing is collected any more once the sub-mux is being stopped */
static void
submux_link_out ( void *opaque, const decap_unit_t *u )
{
  const submux_link_t *l = opaque;
  mpegts_submux_t *sm = l->sl_sm;
  const submux_link_t *next;
  size_t off, n;

  if (l->sl_index + 1 < sm->sm_nlinks) {
    next = &sm->sm_links[l->sl_index + 1];
    /* (a stage closed already, or not opened: nothing goes to it - out()
     * comes from feed() only, by the contract, but a stage may not keep it) */
    if (next->sl_inst)
      next->sl_stage->feed(next->sl_inst, u);
  } else if (atomic_get(&sm->sm_run)) {
    if (sm->sm_out_packets == 0 && u->len >= 188)
      atomic_set_s64(&sm->sm_out_since, mclk());
    sm->sm_out_packets += u->len / 188;
    for (off = 0; off < u->len; off += n) {
      n = MIN(u->len - off, SUBMUX_OUT_SIZE);
      sbuf_append(&sm->sm_out, u->data + off, n);
      if (sm->sm_out.sb_ptr >= SUBMUX_OUT_SIZE)
        submux_out_dispatch(sm);
    }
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
 * what a stage gives what it makes of the stream, or hands to its command;
 * "name", what the parent mux calls the sub-mux beside its stream */
static int
submux_host_info ( void *ctx, const char *key, char *buf, size_t len )
{
  const mpegts_submux_t *sm = ctx;
  mpegts_service_t *svc;
  const char *text;
  int provider = !strcmp(key, "provider");

  if (!strcmp(key, "name")) {
    text = sm->sm_mmi->mmi_mux->mm_sub_given;
    if (text == NULL || text[0] == '\0')
      return 0;
    strlcpy(buf, text, len);
    return 1;
  }
  if ((!provider && strcmp(key, "service")) ||
      (svc = mpegts_submux_carrier(sm->sm_mmi->mmi_mux)) == NULL)
    return 0;
  text = provider ? svc->s_dvb_provider : svc->s_dvb_svcname;
  if (text == NULL || text[0] == '\0')
    return 0;
  strlcpy(buf, text, len);
  return 1;
}

/* (the thread that feeds the stages) */
static void
submux_side ( void *opaque, const decap_side_t *side )
{
  const mpegts_submux_t *sm = opaque;

  mpegts_logo_side(&sm->sm_mux_uuid, side);
}

/* the field config.dab_audio gives the DAB stages ("aac=..."), NULL none */
static const char *
submux_dab_audio_field ( void )
{
  switch (config.dab_audio) {
  case DAB_AUDIO_LC_LATM: return "aac=lc+latm";
  case DAB_AUDIO_ADTS:    return "aac=adts";
  case DAB_AUDIO_LATM:    return "aac=latm";
  default:                return NULL;
  }
}

/* key is an option of the stage (decap_stage_t.options: keys with ","
 * between them) */
static int
submux_stage_option ( const decap_stage_t *st, const char *key )
{
  size_t n = strlen(key), k;
  const char *o;

  if (!DECAP_STAGE_HAS(st, options))
    return 0;
  for (o = st->options; *o; o += k + (o[k] == ',')) {
    k = strcspn(o, ",");
    if (k == n && !strncmp(o, key, n))
      return 1;
  }
  return 0;
}

/* the address has the field "<key>=..." (fields with ";" between them) */
static int
submux_address_field ( const char *address, const char *key )
{
  size_t n = strlen(key);
  const char *f = address;

  while (f) {
    if (!strncmp(f, key, n) && f[n] == '=')
      return 1;
    if ((f = strchr(f, ';')) != NULL)
      f++;
  }
  return 0;
}

/* the address of a stage with the field of config.dab_audio added, when
 * the stage has that option and the chain did not set it; NULL else */
static char *
submux_address_own ( const decap_stage_t *st, const char *address )
{
  const char *field = submux_dab_audio_field();
  size_t len;
  char *s;

  if (field == NULL || !submux_stage_option(st, "aac") || submux_address_field(address, "aac"))
    return NULL;
  len = strlen(address) + strlen(field) + 2;
  if ((s = malloc(len)) != NULL)
    snprintf(s, len, "%s%s%s", address, address[0] ? ";" : "", field);
  return s;
}

/* the stages of the chain of mm, opened, from an input of this kind;
 * 0, else the log says what is wrong with the chain */
static int
submux_chain_open ( mpegts_submux_t *sm, const mpegts_mux_t *mm, decap_kind_t kind )
{
  const decap_stage_t *stage[SUBMUX_CHAIN_MAX];
  submux_chain_t c;
  submux_link_t *l;
  char err[160];
  int n;
  int i;

  /* (the addresses of the links point into the text: the sub-mux keeps it) */
  n = submux_chain_parse(&c, mm->mm_sub_chain);
  sm->sm_chain = c.sc_text;
  if (submux_chain_resolve(&c, kind, stage, err, sizeof(err))) {
    tvherror(LS_DECAP, "%s - its chain does not run: %s", sm->sm_name, err);
    return -1;
  }
  for (i = 0; i < n; i++) {
    l = &sm->sm_links[i];
    l->sl_stage = stage[i];
    l->sl_own = submux_address_own(stage[i], c.sc_address[i]);
    l->sl_address = l->sl_own ?: c.sc_address[i];
    l->sl_sm = sm;
    l->sl_index = i;
  }
  sm->sm_nlinks = n;
  /* what its stages may take to their first packet, one after the other */
  sm->sm_start_ms = 0;
  for (i = 0; i < n; i++)
    sm->sm_start_ms += DECAP_STAGE_VALUE(sm->sm_links[i].sl_stage, start_ms);
  sm->sm_host = mpegts_decap_host;
  sm->sm_host.ctx = sm;
  sm->sm_host.info = submux_host_info;
  for (i = 0; i < n; i++) {
    l = &sm->sm_links[i];
    l->sl_inst = l->sl_stage->open(&sm->sm_host, l->sl_address, submux_link_out, l);
    if (l->sl_inst == NULL && l->sl_own) {
      /* (a stage of a library that cannot give it: as the chain says) */
      tvhwarn(LS_DECAP, "%s - the stage %s does not take '%s' (DAB+ audio of the "
              "configuration): it runs as its chain says", sm->sm_name,
              l->sl_stage->name, l->sl_address);
      l->sl_address = c.sc_address[i];
      free(l->sl_own);
      l->sl_own = NULL;
      l->sl_inst = l->sl_stage->open(&sm->sm_host, l->sl_address, submux_link_out, l);
    }
    if (l->sl_inst == NULL) {
      tvherror(LS_DECAP, "%s - the stage %s does not take the address '%s'",
               sm->sm_name, l->sl_stage->name, l->sl_address);
      return -1;
    }
    if (sm->sm_signal_link < 0 && DECAP_STAGE_HAS(l->sl_stage, signal))
      sm->sm_signal_link = i;
    if (DECAP_STAGE_HAS(l->sl_stage, stats))
      sm->sm_stats_any = 1;
  }
  /* what the last stage has beside its stream: the logos of the services
   * of the TS it makes */
  if (n > 0 && DECAP_STAGE_HAS(sm->sm_links[n - 1].sl_stage, side)) {
    sm->sm_mux_uuid = mm->mm_id.in_uuid;
    sm->sm_links[n - 1].sl_stage->side(sm->sm_links[n - 1].sl_inst, submux_side, sm);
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
  const submux_link_t *l;
  decap_signal_t st;
  decap_stats_t ss;
  uint64_t bad = 0, lost = 0;
  int valid = 0, i;

  memset(&st, 0, sizeof(st));
  if (sm->sm_signal_link >= 0) {
    l = &sm->sm_links[sm->sm_signal_link];
    valid = l->sl_stage->signal(l->sl_inst, &st) == 0;
  }
  for (i = 0; sm->sm_stats_any && i < sm->sm_nlinks; i++) {
    l = &sm->sm_links[i];
    memset(&ss, 0, sizeof(ss));
    if (l->sl_inst && DECAP_STAGE_HAS(l->sl_stage, stats) && l->sl_stage->stats(l->sl_inst, &ss) == 0) {
      bad += ss.lost + ss.errors;
      lost += ss.lost;
    }
  }
  tvh_mutex_lock(&sm->sm_signal_lock);
  sm->sm_signal = st;
  sm->sm_signal_valid = valid;
  sm->sm_signal_at = mclk();
  sm->sm_stats_bad = bad;
  sm->sm_stats_lost = lost;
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

/* The stage is only asked while data arrives. If there has been none for this
 * long, it receives nothing: the parent has stopped, or its tuner has lost the
 * signal */
#define SUBMUX_SIGNAL_OLD 3 /* s */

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
  size_t dropped;
  uint64_t bad, lost;

  lock_assert(&global_lock);

  mtimer_arm_rel(&sm->sm_monitor, submux_monitor_cb, sm, sec2mono(1));
  tvh_mutex_lock(&sm->sm_sq.sq_mutex);
  dropped = sm->sm_sq.sq_dropped;
  tvh_mutex_unlock(&sm->sm_sq.sq_mutex);
  if (dropped != sm->sm_dropped_told)
    atomic_set(&mmi->mmi_rx_dropped, 1);
  sm->sm_dropped_told = dropped;
  tvh_mutex_lock(&sm->sm_signal_lock);
  st = sm->sm_signal;
  valid = sm->sm_signal_valid;
  if (sm->sm_signal_at + sec2mono(SUBMUX_SIGNAL_OLD) < mclk())
    st.lock = 0;
  bad = sm->sm_stats_bad;
  lost = sm->sm_stats_lost;
  tvh_mutex_unlock(&sm->sm_signal_lock);
  /* what the stages lost or dropped: transport errors of the sub-mux
   * (Status - Stream), added to those its own packets tell - the field is
   * a counter that the input path counts up and "Clear statistics" sets
   * to 0; written over with the sum since the chain opened, both were
   * gone a second later */
  if (sm->sm_stats_any) {
    if (bad > sm->sm_stats_told)
      atomic_add(&mmi->tii_stats.te, (int)MIN(bad - sm->sm_stats_told, (uint64_t)INT32_MAX));
    sm->sm_stats_told = bad;
    if (lost > sm->sm_stats_lost_told)
      atomic_add(&mmi->mmi_rx_errors,
                 (int)MIN(lost - sm->sm_stats_lost_told, (uint64_t)INT32_MAX));
    sm->sm_stats_lost_told = lost;
  }
  if (!valid)
    return;

  parent = mpegts_submux_parent(mmi->mmi_mux);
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

/* the PIDs of the parent the chain needs: that of the BBFrames or the
 * samples, those the first stage names for its address, or all of them */
static void
submux_parent_pids ( const mpegts_submux_t *sm, mpegts_apids_t *pids )
{
  uint16_t p[SUBMUX_IN_PIDS];
  int n = sm->sm_source || sm->sm_iq ? 0 : submux_first_pids(sm, p);
  int i;

  if (n <= 0) {
    mpegts_decap_kind_pids(sm->sm_source ? DECAP_GS : sm->sm_iq ? DECAP_IQ : DECAP_TS, pids);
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

/* the parent cannot be received: the clients of the sub-mux are told */
static void
submux_tuning_error ( mpegts_mux_instance_t *mmi, mpegts_submux_t *sm )
{
  mmi->mmi_input->mi_error(mmi->mmi_input, mmi->mmi_mux, TSS_TUNING);
}

/* The subscription on the parent has a tuner. If this is not the one the
 * sub-mux began with, that one had no signal, or somebody else took it. The
 * services of the sub-mux would give up five seconds after the time limit of
 * that tuner (submux_input_get_grace) and stop the new tune when it has hardly
 * begun, so they wait as long as they would for a first start */
static void
submux_parent_started ( mpegts_mux_instance_t *mmi, mpegts_submux_t *sm )
{
  const service_t *t = sm->sm_sub ? sm->sm_sub->ths_service : NULL;

  if (t == NULL || t->s_start_time == sm->sm_parent_start)
    return;
  sm->sm_parent_start = t->s_start_time;
  tvhdebug(LS_DECAP, "%s - its parent is started again: its services wait for it anew",
           sm->sm_name);
  mpegts_mux_grace_renew(mmi->mmi_mux);
}

/* Calls cb with the global lock, from the thread of the sub-mux. The sub-mux
 * is stopped with this lock held, and the stop waits for the thread, so the
 * thread must not wait for the lock */
static void
submux_call_locked
  ( mpegts_submux_t *sm, void (*cb) ( mpegts_mux_instance_t *mmi, mpegts_submux_t *sm ) )
{
  mpegts_mux_instance_t *mmi = sm->sm_mmi;

  while (atomic_get(&sm->sm_run)) {
    if (tvh_mutex_trylock(&global_lock) == 0) {
      if (mmi->mmi_mux->mm_active == mmi && mmi->mmi_submux == sm)
        cb(mmi, sm);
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
  if ((sm->sm_signal_link >= 0 || sm->sm_stats_any) && mclk() >= sm->sm_signal_next)
    submux_signal_ask(sm);
  if (sm->sm_source || sm->sm_iq)
    sm->sm_in_packets += mpegts_decap_source_packets(sm->sm_source, sm->sm_iq, data, len);
  else
    submux_ts_packets(sm, l, data, len - len % 188);
  /* (a slow stream goes on in pieces of some size, as the input path does
   * it for a tuner - by the clock of this sub-mux: the sub-muxes share the
   * input, the one of a busy stream would hold the others back) */
  if (sm->sm_out.sb_ptr &&
      (sm->sm_out.sb_ptr >= 100 * 188 || !monocmpfastsec(mclk(), sm->sm_last_dispatch)))
    submux_out_dispatch(sm);
}

static void
submux_process ( mpegts_submux_t *sm, streaming_message_t *msg )
{
  switch (msg->sm_type) {
  case SMT_MPEGTS:
    submux_packets(sm, pktbuf_ptr(msg->sm_data), pktbuf_len(msg->sm_data));
    break;
  case SMT_GRACE:
    submux_call_locked(sm, submux_parent_started);
    break;
  case SMT_START:
    tvhdebug(LS_DECAP, "%s - its parent delivers", sm->sm_name);
    atomic_set(&sm->sm_parent_code, 0);
    atomic_set_s64(&sm->sm_delivers_since, mclk());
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
    submux_call_locked(sm, submux_tuning_error);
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
  if (sm->sm_carry_n > 0) {
    service_t *t = service_find_by_uuid0(&sm->sm_carry_svc);
    if (t)
      mpegts_service_uncarry((mpegts_service_t *)t, sm->sm_carry_pids, sm->sm_carry_n);
    sm->sm_carry_n = 0;
  }
  profile_chain_close(&sm->sm_prch);
  if (atomic_get(&sm->sm_run)) {
    tvh_mutex_lock(&sm->sm_sq.sq_mutex);
    atomic_set(&sm->sm_run, 0);
    tvh_cond_signal(&sm->sm_sq.sq_cond, 0);
    tvh_mutex_unlock(&sm->sm_sq.sq_mutex);
    pthread_join(sm->sm_thread, NULL);
  }
  if (sm->sm_sq.sq_dropped)
    tvhwarn(LS_DECAP, "%s - %zu message(s) of its parent dropped: its queue was full",
            sm->sm_name, sm->sm_sq.sq_dropped);
  streaming_queue_deinit(&sm->sm_sq);
  /* from the front: what a closing stage might still put out finds the
   * next one open; a closed one is forgotten at once */
  for (i = 0; i < sm->sm_nlinks; i++)
    if (sm->sm_links[i].sl_inst) {
      decap_stats_t ss;
      /* (the thread that fed it is gone: it may be asked here) */
      memset(&ss, 0, sizeof(ss));
      if (DECAP_STAGE_HAS(sm->sm_links[i].sl_stage, stats) &&
          sm->sm_links[i].sl_stage->stats(sm->sm_links[i].sl_inst, &ss) == 0 && (ss.in || ss.out))
        tvhdebug(LS_DECAP, "%s - stage %s: %"PRIu64" in, %"PRIu64" out, %"PRIu64" lost, "
                 "%"PRIu64" broken, %"PRIu64" resyncs", sm->sm_name, sm->sm_links[i].sl_stage->name,
                 ss.in, ss.out, ss.lost, ss.errors, ss.resyncs);
      sm->sm_links[i].sl_stage->close(sm->sm_links[i].sl_inst);
      sm->sm_links[i].sl_inst = NULL;
    }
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
  for (i = 0; i < SUBMUX_CHAIN_MAX; i++)
    free(sm->sm_links[i].sl_own);
  free(sm->sm_chain);
  free(sm);
}

/* the parent is arbitrated like the most important client of the sub-mux:
 * its weight, and its flags the inputs choose a tuner by; it never moves a
 * dish while no client does (a client being opened is not linked yet: its
 * weight and flags come as arguments) */
static void
submux_reweight ( mpegts_mux_instance_t *mmi, int opening_weight, int opening_flags )
{
  mpegts_submux_t *sm = mmi->mmi_submux;
  const service_t *s;
  const th_subscription_t *ths;
  int w = opening_weight;
  int fl = opening_flags;
  int nomove = opening_weight <= 0 || (opening_flags & SUBSCRIPTION_NOMOVE);

  lock_assert(&global_lock);
  if (sm == NULL || sm->sm_sub == NULL)
    return;
  /* a zombie is out of the list of subscriptions: it must not get in again */
  if (atomic_get(&sm->sm_sub->ths_state) == SUBSCRIPTION_ZOMBIE)
    return;
  tvh_mutex_lock(&mmi->mmi_input->mi_output_lock);
  LIST_FOREACH(s, &mmi->mmi_mux->mm_transports, s_active_link)
    LIST_FOREACH(ths, &s->s_subscriptions, ths_service_link) {
      if (ths->ths_weight > w) {
        w = ths->ths_weight;
        fl = ths->ths_flags;
      }
      if (!(ths->ths_flags & SUBSCRIPTION_NOMOVE))
        nomove = 0;
    }
  tvh_mutex_unlock(&mmi->mmi_input->mi_output_lock);
  if (w <= 0)
    return;
  sm->sm_sub->ths_flags = (sm->sm_sub->ths_flags & ~(SUBMUX_CLIENT_FLAGS | SUBSCRIPTION_NOMOVE)) |
                          (fl & SUBMUX_CLIENT_FLAGS) | (nomove ? SUBSCRIPTION_NOMOVE : 0);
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

/* the transponder of a sub-mux: the mux at the top, which a tuner tunes */
static mpegts_mux_t *
submux_transponder ( mpegts_mux_t *mm )
{
  mpegts_mux_t *parent;

  while (mpegts_mux_is_submux(mm) && (parent = mpegts_submux_parent(mm)) != NULL)
    mm = parent;
  return mm;
}

/* A sub-mux runs on the tune of its transponder, so a subscription joins it
 * under the same conditions as the transponder itself (mi_join_ok): not at
 * all if it asks for the other way (-1), and not while the other way is
 * better and free (0). In the latter case the sub-mux only ends if nothing
 * but background work holds the transponder; otherwise the subscription
 * joins it as it is (mpegts_mux_instance_start) */
static int
submux_input_join_ok ( mpegts_input_t *mi, mpegts_mux_t *mm, int flags, int weight )
{
  mpegts_mux_t *top = submux_transponder(mm);
  mpegts_input_t *ti;

  if (top == mm || top->mm_active == NULL || (ti = top->mm_active->mmi_input) == NULL ||
      ti->mi_join_ok == NULL)
    return 1;
  return ti->mi_join_ok(ti, top, flags, weight);
}

/* The way in which the transponder will be received: a sub-mux that failed in
 * one way is tried again in the other one, just as the transponder is. If
 * neither way has a signal, its subscription on the parent has tried both of
 * them on every tuner before the sub-mux failed, or will do so after this
 * start. No way is given then, so a sub-mux that has failed is not started a
 * second time to go through all of that again */
static int
submux_input_tune_path
  ( mpegts_input_t *mi, mpegts_mux_t *mm, int flags, int weight, int *later )
{
  *later = 0;
#if ENABLE_LINUXDVB
  mpegts_mux_t *top = submux_transponder(mm);
  if (top != mm)
    return linuxdvb_path_none_receives(top) ? MM_PATH_NONE :
           linuxdvb_path_of_start(top, flags, weight);
#endif
  return MM_PATH_NONE;
}

static int
submux_input_is_enabled ( mpegts_input_t *mi, mpegts_mux_t *mm, int flags, int weight )
{
  mpegts_mux_t *parent;

  if (mm == NULL)
    return MI_IS_ENABLED_OK;
  if (!mpegts_mux_is_submux(mm))
    return MI_IS_ENABLED_NEVER;
  /* (the way asked for is not the one its transponder is tuned through:
   * not now - but where that tune ends for the subscription) */
  if (weight >= 0 && submux_input_join_ok(mi, mm, flags, weight) < 0 &&
      !mpegts_mux_tune_ends(mm, weight))
    return MI_IS_ENABLED_RETRY;
  /* an input stream comes out of the BBFrames of its transponder, not out of
   * one tuned for its TS (only a tuner takes the stream then, directly) */
  if (mpegts_submux_isi(mm) >= 0) {
    parent = mpegts_submux_parent(mm);
    if (parent == NULL || mpegts_decap_mux_kind(parent) != DECAP_GS)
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
  parent = mpegts_submux_parent(mm);
  if (parent == NULL)
    return SUBMUX_PRIO_DIRECT;
  if (submux_parent_free(parent, flags) || !submux_direct_other(mm, flags))
    return SUBMUX_PRIO_PARENT;
  return SUBMUX_PRIO_DIRECT;
}

/* A sub-mux costs what it costs to receive its parent: nothing while that runs,
 * otherwise the weight of what the cheapest tuner for it is doing now. If no
 * tuner can take the parent at the moment, that is as much as the subscription
 * itself weighs, and it waits for one. (The start of a sub-mux without a tuner
 * for its parent fails, and a subscription does not try an instance again that
 * has failed, even if the tuner is free a moment later.) */
static int
submux_input_get_weight ( mpegts_input_t *mi, mpegts_mux_t *mm, int flags, int weight )
{
  mpegts_mux_t *parent;
  mpegts_mux_instance_t *mmi;
  int w, best = -1, busy = 0;

  if (mm == NULL || !mpegts_mux_is_submux(mm) ||
      (parent = mpegts_submux_parent(mm)) == NULL || parent->mm_active)
    return 0;
  /* (the flags with which submux_subscribe asks for the parent) */
  flags &= SUBMUX_CLIENT_FLAGS | SUBSCRIPTION_NOMOVE;
  parent->mm_create_instances(parent);
  LIST_FOREACH(mmi, &parent->mm_instances, mmi_mux_link) {
    if (mmi->mmi_tune_failed)
      continue;
    mi = mmi->mmi_input;
    switch (mi->mi_is_enabled(mi, parent, flags, weight)) {
    case MI_IS_ENABLED_OK:
      w = mi->mi_get_weight(mi, parent, flags, weight);
      if (w > 0 && mi->mi_free_weight &&
          weight >= mi->mi_free_weight && w < mi->mi_free_weight)
        w = 0;
      if (best < 0 || w < best)
        best = w;
      break;
    case MI_IS_ENABLED_RETRY:
      busy = 1;
      break;
    default:
      break;
    }
  }
  if (best >= 0)
    return best;
  /* (if there is no tuner at all, the start gives the reason) */
  return busy ? weight : 0;
}

static int
submux_input_warm_mux ( mpegts_input_t *mi, mpegts_mux_instance_t *mmi )
{
  return 0;   /* other sub-muxes keep running */
}

static int
submux_input_get_grace ( mpegts_input_t *mi, mpegts_mux_t *mm )
{
  mpegts_mux_t *parent = mpegts_submux_parent(mm);
  mpegts_mux_instance_t *pmmi = parent ? parent->mm_active : NULL;

  /* the parent is tuned first */
  return (pmmi ? mpegts_input_grace(pmmi->mmi_input, parent) : 10) + 5;
}

static void
submux_input_display_name ( mpegts_input_t *mi, char *buf, size_t len )
{
  snprintf(buf, len, "Sub-mux");
}

/* the subscription on the parent, for the PIDs the chain needs, or through
 * a service of the parent (an empty sub-mux where it has no access, not a
 * retry every few seconds) */
static th_subscription_t *
submux_subscribe ( mpegts_submux_t *sm, mpegts_mux_t *parent, mpegts_service_t *svc,
                   int weight, int flags, int *error )
{
  th_subscription_t *ths;
  mpegts_apids_t pids;

  mpegts_pid_init(&pids);
  if (svc == NULL)
    submux_parent_pids(sm, &pids);
#if ENABLE_DVBBUFFER
  /* The stages get the stream of a warm parent live, not the content of
   * its ring first: what they make of it would start that much behind */
  parent->mm_backlog_off++;
#endif
  ths = mpegts_decap_subscribe(&sm->sm_prch, &sm->sm_sq.sq_st, parent, svc, &pids, weight,
                               flags & (SUBMUX_CLIENT_FLAGS | SUBSCRIPTION_NOMOVE),
                               "sub-mux", sm->sm_name, error);
#if ENABLE_DVBBUFFER
  parent->mm_backlog_off--;
#endif
  mpegts_pid_done(&pids);
  return ths;
}

/* the service of the parent the PIDs of the sub-mux are streams of, where
 * it names one: it carries them from now on (its PMT is read anew when it
 * starts). NULL: none - the PIDs are taken as they are */
static mpegts_service_t *
submux_parent_service ( mpegts_submux_t *sm, const mpegts_mux_t *mm )
{
  mpegts_service_t *svc;
  uint16_t p[SUBMUX_IN_PIDS];
  int n;

  if (mm->mm_sub_service == 0 || sm->sm_source)
    return NULL;
  svc = mpegts_submux_carrier(mm);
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
  uuid_duplicate(&sm->sm_carry_svc, &svc->s_id.in_uuid);
  memcpy(sm->sm_carry_pids, p, n * sizeof(p[0]));
  sm->sm_carry_n = n;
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
  parent = mpegts_submux_parent(mm);
  if (parent == NULL) {
    tvherror(LS_DECAP, "%s - its parent mux is not there", mm->mm_nicename);
    return SM_CODE_TUNING_FAILED;
  }
  kind = mpegts_decap_mux_kind(parent);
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
  /* (a full queue drops packets, never a start or a stop of the parent) */
  streaming_queue_init_ctrl(&sm->sm_sq, 0, kind == DECAP_TS ? SUBMUX_QUEUE_SIZE : SUBMUX_QUEUE_SIZE_RAW);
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
  svc = submux_parent_service(sm, mm);
  /* (with the flags of the client it starts for: the inputs keep tuners
   * from the EPG and the scans by them, and give streaming its priority;
   * the dish is not moved for a client that never moves it) */
  sm->sm_sub = submux_subscribe(sm, parent, svc, weight > 0 ? weight : 10,
                                mmi->mmi_start_flags, &error);
  if (sm->sm_sub == NULL) {
    tvhdebug(LS_DECAP, "%s - cannot subscribe to its parent %s (%s)", mm->mm_nicename,
             parent->mm_nicename, streaming_code2txt(error ?: SM_CODE_TUNING_FAILED));
    tvh_mutex_lock(&mi->mi_output_lock);
    mmi->mmi_submux = NULL;
    tvh_mutex_unlock(&mi->mi_output_lock);
    submux_free(sm);
    return error ?: SM_CODE_TUNING_FAILED;
  }
  if (sm->sm_sub->ths_service)
    sm->sm_parent_start = sm->sm_sub->ths_service->s_start_time;
  tvhdebug(LS_DECAP, "%s - from the %s of %s%s by \"%s\"", mm->mm_nicename,
           kind == DECAP_GS ? "BBFrames" : kind == DECAP_IQ ? "samples" : "transport stream",
           parent->mm_nicename,
           svc ? ", through its service" : "", mm->mm_sub_chain);

  /* the values of its last reception no longer apply: until a stage has
   * reported something, there is no signal */
  if (sm->sm_signal_link >= 0) {
    tvh_mutex_lock(&mmi->tii_stats_mutex);
    mmi->tii_stats.signal = 0;
    mmi->tii_stats.signal_scale = SIGNAL_STATUS_SCALE_UNKNOWN;
    mmi->tii_stats.snr = 0;
    mmi->tii_stats.snr_scale = SIGNAL_STATUS_SCALE_UNKNOWN;
    tvh_mutex_unlock(&mmi->tii_stats_mutex);
  }
  if (sm->sm_signal_link >= 0 || sm->sm_stats_any)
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
  parent = mpegts_submux_parent(mmi->mmi_mux);
  if (parent && parent->mm_network)
    mpegts_network_scan_soon(parent->mm_network, 0);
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
  mi->mi_join_ok      = submux_input_join_ok;
  mi->mi_tune_path    = submux_input_tune_path;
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
