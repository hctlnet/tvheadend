/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 *  Remote control - the thread of a TV and what each kind of TV adds to it
 */
#ifndef __TVH_REMOTE_WORKER_H__
#define __TVH_REMOTE_WORKER_H__

#include "remote_private.h"
#include "tvhlog.h"

#define LAUNCH_AGAIN      12           /* s until TVF is started once more */
#define TOGGLE_TIME       12           /* s until a Samsung's power key may be pressed again */
/* where TVF is all there is to ask */
#define REMOTE_TVF_ASLEEP 2            /* s: one put to sleep still takes connections */
#define REMOTE_CLOSED_MS  3000         /* between polls while it is not open */

typedef struct remote_worker remote_worker_t;

/*
 * What a kind of TV can do. All of it runs in the thread of the TV; NULL = it can not
 */
typedef struct remote_kind {
  int   timeout;                       /* s to wait for TVF, 0 = as usual */
  int   closed_ms;                     /* between polls while TVF is not in front, 0 = as usual */
  int   needs_key;                     /* nothing works without pairing */
  /* looks what the TV does, for the page */
  void (*poll)  ( remote_worker_t *w );
  /* before a command: 1 = TVF is there, 0 = no, the viewer has been told */
  int  (*ready) ( remote_worker_t *w );
  /* on the way to an open TVF: 1 = the TV is on (and TVF there if there is no
   * start()), 0 = not yet, -1 = given up, the viewer has been told */
  int  (*reach) ( remote_worker_t *w );
  /* TVF does not answer or is not in front: start it, or see how far it is */
  void (*start) ( remote_worker_t *w );
  /* TVF plays what it should: 1 = and is in front, 0 = not yet */
  int  (*front) ( remote_worker_t *w );
  void (*key)   ( remote_worker_t *w, int k );
  /* before switching off: 1 = on, 0 = off, -1 = given up, the viewer has been
   * told. coming: it is being switched on */
  int  (*is_on) ( remote_worker_t *w, int coming );
  int  (*off)   ( remote_worker_t *w );
  /* REMOTE_PAIR_xxx */
  int  (*pair)  ( remote_worker_t *w, char *key, size_t keylen );
  /* 1 = on, 0 = standby, -1 = no answer; for a TV that TVF is asked about */
  int  (*power) ( const char *address );
} remote_kind_t;

extern const remote_kind_t remote_kind_lg, remote_kind_samsung, remote_kind_tvf;

enum { POWER_UNKNOWN, POWER_OFF, POWER_ON };
enum { OPEN_NONE, OPEN_CHANNEL, OPEN_RECORDING, OPEN_RECORDING_START };

typedef struct remote_cmd {
  TAILQ_ENTRY(remote_cmd) link;
  char     name[24];
  uint32_t arg;
  int64_t  queued;
} remote_cmd_t;

/* the last request that needs the TV on; a newer one replaces it */
typedef struct remote_pending {
  int      active;
  int      kind;                       /* OPEN_xxx */
  uint32_t id;
  int      cold;                       /* the TV or TVF had to be started */
  int      sent;                       /* times opened */
  int64_t  until;
  int64_t  launched;
  int64_t  standby;                    /* Samsung: seen in standby since */
  int64_t  ready;                      /* TVF answers since */
  int64_t  opened;
  int64_t  woken;
} remote_pending_t;

struct remote_tv {
  char              uuid[UUID_HEX_SIZE];
  pthread_t         thread;
  tvh_mutex_t       lock;              /* all below */
  tvh_cond_t        cond;
  int               stop;
  int               cancel;            /* atomic: give up waiting for the TV */
  int               conf_gen;
  remote_tv_conf_t  conf;
  TAILQ_HEAD(, remote_cmd) cmds;
  int               ncmds;
  int64_t           looked;
  remote_learned_t *learned;

  /* what the page shows */
  int               power;
  int               paired;            /* -1 = not known yet */
  int               pairing;
  int               starting;
  char              app[128];
  htsmsg_t         *tvf;               /* what TVF plays */
  const char       *tvf_problem;       /* why that is not known */
  int               volume;            /* -1 = the TV does not know */
  int               muted;             /* -1 = the TV does not know */
  uint32_t          msg_seq;
  char              msg[32];
};

/* only for the thread */
struct remote_worker {
  remote_tv_t      *tv;
  const remote_kind_t *kind;
  remote_tv_conf_t  conf;
  int               conf_gen;
  remote_tvf_t      tvf;
  remote_ssap_t     ssap;
  remote_pending_t  pending;
  int64_t           next_open;
  int               power;
  int               paired;
  int               silent;            /* polls TVF did not answer */
  int64_t           answered;          /* when TVF last did, only for TVs without SSAP */
  int64_t           hold;              /* Samsung: switching off until then */
  int64_t           toggled;           /* Samsung: power key sent to switch on */
  int64_t           off_until;         /* "off" came while the TV was coming up:
                                        * switch it off as soon as it is there */
  int               refused;           /* LG: does not take the key */
  int               cert_told;         /* LG: said that its certificate has changed */
  int               mac_known;
  char              app[128];
};

/* name: as TVF knows it, button: as an LG knows it, NULL = has none */
typedef struct remote_key {
  const char *name;
  const char *button;
  int         tv;                      /* always the TV's own */
} remote_key_t;

extern const remote_key_t remote_keys[];

/* remote_tv.c */
void worker_message  ( remote_worker_t *w, const char *code );
void worker_publish  ( remote_worker_t *w );
int  worker_in_front ( remote_worker_t *w );
void worker_new_key  ( remote_worker_t *w, const char *key );
/* what the page shows of TVF from now on. m: is freed later, NULL = nothing */
void worker_playing  ( remote_worker_t *w, htsmsg_t *m, const char *problem );

/* remote_tv_tvf.c: for all where only TVF tells what it shows */
void worker_tvf_poll  ( remote_worker_t *w );
int  worker_tvf_ready ( remote_worker_t *w );
void worker_tvf_key   ( remote_worker_t *w, int k );

#endif /* __TVH_REMOTE_WORKER_H__ */
