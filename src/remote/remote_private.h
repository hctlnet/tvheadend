/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 *  Remote control - what its files share
 */
#ifndef __TVH_REMOTE_PRIVATE_H__
#define __TVH_REMOTE_PRIVATE_H__

#include "tvheadend.h"
#include "htsmsg.h"

#define REMOTE_MSG_MAX  (256*1024)     /* longest answer accepted from a TV */

/*
 * LG's network remote control (SSAP, JSON over a websocket)
 */
typedef struct remote_ws {
  int    fd;                           /* -1 = closed */
  void  *ssl;
  void  *ctx;
} remote_ws_t;

typedef struct remote_ssap {
  remote_ws_t main;                    /* requests */
  remote_ws_t input;                   /* buttons */
  int         registered;
  int         seq;
  char        address[128];
} remote_ssap_t;

enum {
  REMOTE_PAIR_OK,
  REMOTE_PAIR_REFUSED,                 /* no or no longer valid key, declined */
  REMOTE_PAIR_ERROR                    /* connection lost, no answer */
};

void remote_ssap_reset    ( remote_ssap_t *s );
void remote_ssap_close    ( remote_ssap_t *s );
int  remote_ssap_open     ( remote_ssap_t *s, const char *address );
/* key: in/out. ask: the TV may ask its viewer, wait for the answer */
int  remote_ssap_register ( remote_ssap_t *s, char *key, size_t keylen, int ask );
/* the payload of the answer, NULL = none (then the connection is closed) */
htsmsg_t *remote_ssap_request ( remote_ssap_t *s, const char *uri, htsmsg_t *payload );
int  remote_ssap_button   ( remote_ssap_t *s, const char *name );

/*
 * TVF (its Kodi compatible JSON-RPC over HTTP)
 */
typedef struct remote_tvf {
  char address[128];
  int  port;
  char username[64];
  char password[64];
  int  denied;                         /* the last call: wrong or no login */
} remote_tvf_t;

/* calls: list of { method, params }; returns the list of answers or NULL */
htsmsg_t *remote_tvf_call ( remote_tvf_t *t, htsmsg_t *calls );
/* one call without interest in its result: 0 = done, 1 = refused, -1 = no answer */
int remote_tvf_do ( remote_tvf_t *t, const char *method, htsmsg_t *params );

/*
 * Wake-on-LAN
 */
int  remote_mac_parse ( const char *str, uint8_t mac[6] );
void remote_wake      ( const char *mac, const char *address );

/*
 * A TV and the thread that talks to it
 */
typedef struct remote_tv_conf {
  char *name;
  char *address;
  char *mac;
  char *users;                         /* comma separated, empty = everybody */
  char *key;                           /* from pairing */
  char *app;                           /* TVF's application id */
  char *tvf_username;
  char *tvf_password;
  int   tvf_port;
} remote_tv_conf_t;

typedef struct remote_tv remote_tv_t;

remote_tv_t *remote_tv_start ( const char *uuid, const remote_tv_conf_t *conf,
                               void (*key_changed)(const char *uuid, const char *key) );
void remote_tv_configure ( remote_tv_t *tv, const remote_tv_conf_t *conf );
void remote_tv_stop      ( remote_tv_t *tv );
/* 0 = queued, else an errno. arg: channel number or recording id */
int  remote_tv_command   ( remote_tv_t *tv, const char *cmd, uint32_t arg );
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
struct access *remote_session_access ( struct http_connection *hc );
void remote_session_challenge ( struct http_connection *hc );
void remote_session_login     ( struct http_connection *hc );
void remote_session_logout    ( struct http_connection *hc );
void remote_session_init      ( void );
void remote_session_done      ( void );

#endif /* __TVH_REMOTE_PRIVATE_H__ */
