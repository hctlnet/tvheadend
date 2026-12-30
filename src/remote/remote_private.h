/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 *  Remote control - what its files share
 */
#ifndef __TVH_REMOTE_PRIVATE_H__
#define __TVH_REMOTE_PRIVATE_H__

#include "tvheadend.h"
#include "htsbuf.h"
#include "htsmsg.h"

#define REMOTE_MSG_MAX  (256*1024)     /* longest answer accepted from a TV */

/*
 * Connections. The clock is getmonoclock(): mclk() only moves now and then
 */
/* a socket that reads and writes for at most timeout s at a time, or -1 */
int remote_connect ( const char *address, int port, int timeout );
/* Sends the request, answer: the body if the status is 200. 0 = done,
 * -1 = could not connect, -2 = no or another answer within timeout s */
int remote_http    ( const char *address, int port, int timeout, htsbuf_queue_t *request,
                     char **answer, int *status );

/*
 * Websocket client
 */
typedef struct remote_ws {
  int    fd;                           /* -1 = closed */
  void  *ssl;
  void  *ctx;
  int64_t until;                       /* for what is being read */
  int   *cancel;                       /* atomic, set: stop waiting; NULL = none */
  char   cert[65];                     /* SHA-256 of the certificate, empty = without TLS */
} remote_ws_t;

int   remote_ws_open  ( remote_ws_t *ws, const char *address, int port, int tls, const char *path );
void  remote_ws_close ( remote_ws_t *ws );
int   remote_ws_send  ( remote_ws_t *ws, int opcode, const char *data, size_t len );
/* 1 = something to read, 0 = nothing within ms, -1 = error */
int   remote_ws_wait  ( remote_ws_t *ws, int ms );
/* one text message, NULL with *err = 0: none within ms */
char *remote_ws_recv  ( remote_ws_t *ws, int ms, int *err );

/*
 * LG's network remote control (SSAP, JSON over a websocket)
 */

typedef struct remote_ssap {
  remote_ws_t main;                    /* requests */
  remote_ws_t input;                   /* buttons */
  int         registered;
  int         seq;
  int         pin;
  char        address[128];
} remote_ssap_t;

enum {
  REMOTE_PAIR_OK,
  REMOTE_PAIR_REFUSED,                 /* no or no longer valid key, declined */
  REMOTE_PAIR_ERROR                    /* connection lost, no answer */
};

void remote_ssap_reset    ( remote_ssap_t *s, int *cancel );
void remote_ssap_close    ( remote_ssap_t *s );
/* cert: what the TV has to show, NULL = any, also without TLS. 0 = open,
 * -1 = no connection, -2 = it shows another one */
int  remote_ssap_open     ( remote_ssap_t *s, const char *address, const char *cert );
/* key: in/out. ask: the TV may ask its viewer, wait for the answer */
int  remote_ssap_register ( remote_ssap_t *s, char *key, size_t keylen, int ask );
/* the payload of the answer, NULL = none (then the connection is closed) */
htsmsg_t *remote_ssap_request ( remote_ssap_t *s, const char *uri, htsmsg_t *payload );
int  remote_ssap_button   ( remote_ssap_t *s, const char *name );

/*
 * Samsung's network remote control
 */
/* 1 = on, 0 = standby, -1 = no answer */
int remote_samsung_power  ( const char *address );
/* starts TVF or brings it to the front: 0 = done. The TV has to be on */
int remote_samsung_launch ( const char *address );
/* REMOTE_PAIR_xxx. token: in/out. key: NULL = only pair, the TV asks its viewer */
int remote_samsung_key    ( const char *address, char *token, size_t tokenlen,
                            const char *key, int *cancel );

/*
 * TVF (its Kodi compatible JSON-RPC over HTTP)
 */
typedef struct remote_tvf {
  char address[128];
  int  port;
  char username[64];
  char password[64];
  int  timeout;                        /* s to wait for the answer, 0 = as usual */
  int  denied;                         /* the last call: wrong or no login */
  int  sent;                           /* the last call: went out */
  int  no_state;                       /* this TVF does not have TVF.GetState */
} remote_tvf_t;

/* calls: list of { method, params }; returns the list of answers or NULL */
htsmsg_t *remote_tvf_call ( remote_tvf_t *t, htsmsg_t *calls );
/* one call without interest in its result: 0 = done, 1 = refused,
 * -1 = could not connect, -2 = no answer */
int remote_tvf_do ( remote_tvf_t *t, const char *method, htsmsg_t *params );
/* { type, id, title, speed, percentage[, audio, subtitles][, state] } or NULL */
htsmsg_t *remote_tvf_playing ( remote_tvf_t *t );

/*
 * Wake-on-LAN
 */
int  remote_mac_parse ( const char *str, uint8_t mac[6] );
void remote_wake      ( const char *mac, const char *address );
/* the MAC address of a neighbour we have just talked to: 0 = found */
int  remote_mac_find  ( const char *address, char mac[18] );

/*
 * A TV and the thread that talks to it
 */
enum {
  REMOTE_KIND_LG,
  REMOTE_KIND_SAMSUNG,                 /* its own remote control only switches it */
  REMOTE_KIND_TVF                      /* any other: there is only TVF to talk to */
};

typedef struct remote_tv_conf {
  char *name;
  char *address;
  char *mac;
  char *users;                         /* one per line, empty = everybody */
  char *key;                           /* from pairing */
  char *cert;                          /* LG: hash of its certificate */
  char *app;                           /* TVF's application id */
  char *tvf_username;
  char *tvf_password;
  int   tvf_port;
  int   kind;                          /* REMOTE_KIND_xxx */
  int   mac_learned;                   /* nobody typed it in */
  int   pin;                           /* LG: only talk to the one with that cert */
} remote_tv_conf_t;

typedef struct remote_tv remote_tv_t;

/* from the thread of a TV: key, cert or MAC address in conf are news. conf is what
 * the thread works with, the TV may have got another address meanwhile */
typedef void remote_learned_t ( const char *uuid, const remote_tv_conf_t *conf );

remote_tv_t *remote_tv_start ( const char *uuid, const remote_tv_conf_t *conf,
                               remote_learned_t *learned );
void remote_tv_configure ( remote_tv_t *tv, const remote_tv_conf_t *conf );
/* begin: only tell it, to end several at the same time */
void remote_tv_stop_begin ( remote_tv_t *tv );
void remote_tv_stop      ( remote_tv_t *tv );
/* 0 = queued, else an errno. arg: channel number, recording id
 * or the number of a track from 1 on, 0 = no subtitles */
int  remote_tv_command   ( remote_tv_t *tv, const char *cmd, uint32_t arg );
/* is TVF what the TV shows? */
int  remote_tv_in_front  ( remote_tv_t *tv );
/* adds what is known; looked = somebody is watching the page */
void remote_tv_status    ( remote_tv_t *tv, htsmsg_t *out, int looked );

void remote_tv_conf_copy ( remote_tv_conf_t *dst, const remote_tv_conf_t *src );
void remote_tv_conf_free ( remote_tv_conf_t *c );

/*
 * Staying signed in. The functions with a connection send the answer, except
 * for remote_session_access(): the rights of the one who asks or NULL.
 */
struct http_connection;
struct access;
void remote_logo_hash ( char out[65], int id );
struct access *remote_session_access ( struct http_connection *hc );
void remote_session_challenge ( struct http_connection *hc );
void remote_session_login     ( struct http_connection *hc );
void remote_session_logout    ( struct http_connection *hc );
void remote_session_init      ( void );
void remote_session_done      ( void );

#endif /* __TVH_REMOTE_PRIVATE_H__ */
