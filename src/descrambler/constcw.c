/*
 *  tvheadend, constant code word interface
 *  Copyright (C) 2014 Jaroslav Kysela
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

#include <ctype.h>
#include "tvheadend.h"
#include "caclient.h"
#include "service.h"
#include "input.h"
#include "htsmsg.h"
#include "descrambler/caid.h"

/**
 *
 */
typedef struct constcw_service {
  th_descrambler_t;  
  LIST_ENTRY(constcw_service) cs_link;
} constcw_service_t;

/**
 *
 */
typedef struct constcw {
  caclient_t;

  char     ccw_name[128];

  /* From configuration */
  uint16_t ccw_caid;           /* CA ID */
  uint32_t ccw_providerid;     /* CA provider ID */
  uint16_t ccw_tsid;           /* transponder ID */
  uint16_t ccw_sid;            /* service ID */
  uint8_t  ccw_key_even[16];   /* DES or AES key */
  uint8_t  ccw_key_odd [16];   /* DES or AES key */
  char    *ccw_service;        /* UUID of the one service it is for, or none */
  LIST_ENTRY(constcw) ccw_link;
  int      ccw_linked;
  LIST_HEAD(, constcw_service) ccw_services; /* active services */
} constcw_t;

/* all clients, to find the one bound to a service (global_lock) */
static LIST_HEAD(, constcw) constcw_all;

/* bound to one service: the filter by the ids is not asked then - feeds
 * share their transponder and service id (1 and 1) too often */
static int
constcw_bound(const constcw_t *ccw)
{
  return ccw->ccw_service != NULL && ccw->ccw_service[0] != '\0';
}

static constcw_t *constcw_service_find(const char *uuid);

/*
 *
 */
static const char *
constcw_name(constcw_t *ccw)
{
  return idnode_get_title(&ccw->cac_id, NULL,
                          ccw->ccw_name, sizeof(ccw->ccw_name));
}

/**
 *
 */
static int
constcw_algo(caclient_t *cac)
{
  constcw_t *ccw = (constcw_t *)cac;

  if (idnode_is_instance(&ccw->cac_id, &caclient_ccw_des_ncb_class))
    return DESCRAMBLER_DES_NCB;
  if (idnode_is_instance(&ccw->cac_id, &caclient_ccw_aes_ecb_class))
    return DESCRAMBLER_AES_ECB;
  if (idnode_is_instance(&ccw->cac_id, &caclient_ccw_aes128_ecb_class))
    return DESCRAMBLER_AES128_ECB;
  return DESCRAMBLER_CSA_CBC;
}

/**
 *
 */
static int
constcw_key_size(caclient_t *cac)
{
  constcw_t *ccw = (constcw_t *)cac;

  if (idnode_is_instance(&ccw->cac_id, &caclient_ccw_aes128_ecb_class))
    return 16;
  return 8;
}

/*
 *
 */
static int
constcw_ecm_reset(th_descrambler_t *th)
{
  return 1;
}

/**
 * global_lock is held
 */
static void 
constcw_service_destroy(th_descrambler_t *td)
{
  constcw_service_t *ct = (constcw_service_t *)td; 
  
  LIST_SAFE_REMOVE(td, td_service_link);
  LIST_REMOVE(ct, cs_link);
  free(ct->td_nicename);
  free(ct);
}   

/**
 * global_lock is held. Not that we care about that, but either way, it is.
 */
static void
constcw_service_start(caclient_t *cac, service_t *t)
{
  constcw_t *ccw = (constcw_t *)cac, *own;
  constcw_service_t *ct;
  th_descrambler_t *td;
  elementary_stream_t *st;
  mpegts_service_t *mt;
  char buf[128], ubuf[UUID_HEX_SIZE];
  caid_t *c;
  const int bound = constcw_bound(ccw);

  extern const idclass_t mpegts_service_class;
  if (!idnode_is_instance(&t->s_id, &mpegts_service_class))
    return;
  mt = (mpegts_service_t *)t;

  LIST_FOREACH(ct, &ccw->ccw_services, cs_link)
    if (ct->td_service == t)
      break;

  idnode_uuid_as_str(&t->s_id, ubuf);
  if (bound) {
    if (strcmp(ubuf, ccw->ccw_service))
      return;
  } else {
    /* If there is a key for just this service, only that one is used. */
    own = constcw_service_find(ubuf);
    if (own && own->cac_enabled) {
      if (ct)
        descrambler_remove((th_descrambler_t *)ct);
      return;
    }

    if (mt->s_dvb_forcecaid && mt->s_dvb_forcecaid != ccw->ccw_caid)
      return;

    if (service_id16(mt) != ccw->ccw_sid)
      return;

    if (mt->s_dvb_mux->mm_tsid != ccw->ccw_tsid)
      return;
  }

  if (ct)
    return;

  if (!bound && !mt->s_dvb_forcecaid) {
    tvh_mutex_lock(&t->s_stream_mutex);
    TAILQ_FOREACH(st, &t->s_components.set_filter, es_filter_link) {
      LIST_FOREACH(c, &st->es_caids, link) {
        if (c->use && c->caid == ccw->ccw_caid &&
            c->providerid == ccw->ccw_providerid)
          break;
      }
      if (c) break;
    }
    tvh_mutex_unlock(&t->s_stream_mutex);
    if (st == NULL)
      return;
  }

  ct                   = tvh_calloc(1, sizeof(constcw_service_t));
  td                   = (th_descrambler_t *)ct;
  snprintf(buf, sizeof(buf), "constcw-%s", constcw_name(ccw));
  td->td_nicename      = tvh_strdup(buf);
  td->td_service       = t;
  td->td_stop          = constcw_service_destroy;
  td->td_ecm_reset     = constcw_ecm_reset;
  tvh_mutex_lock(&t->s_stream_mutex);
  LIST_INSERT_HEAD(&t->s_descramblers, td, td_service_link);
  tvh_mutex_unlock(&t->s_stream_mutex);

  LIST_INSERT_HEAD(&ccw->ccw_services, ct, cs_link);

  descrambler_keys(td, constcw_algo(cac),
                   0, ccw->ccw_key_even, ccw->ccw_key_odd);
}


/**
 *
 */
static void
constcw_free(caclient_t *cac)
{
  constcw_t *ccw = (constcw_t *)cac;
  constcw_service_t *ct;

  while((ct = LIST_FIRST(&ccw->ccw_services)) != NULL)
    descrambler_remove((th_descrambler_t *)ct);
  if (ccw->ccw_linked)
    LIST_REMOVE(ccw, ccw_link);
  free(ccw->ccw_service);
}

/**
 *
 */
static int
nibble(char c)
{
  switch(c) {
  case '0' ... '9':
    return c - '0';
  case 'a' ... 'f':
    return c - 'a' + 10;
  case 'A' ... 'F':
    return c - 'A' + 10;
  default:
    return 0;
  }
}

/**
 *
 */
static void
constcw_conf_changed(caclient_t *cac)
{
  constcw_t *ccw = (constcw_t *)cac;
  constcw_service_t *ct;

  if (!ccw->ccw_linked) {
    LIST_INSERT_HEAD(&constcw_all, ccw, ccw_link);
    ccw->ccw_linked = 1;
  }
  if (cac->cac_enabled) {
    /* the services that run with it take a key that changed at once */
    LIST_FOREACH(ct, &ccw->ccw_services, cs_link)
      descrambler_keys((th_descrambler_t *)ct, constcw_algo(cac),
                       0, ccw->ccw_key_even, ccw->ccw_key_odd);
    caclient_set_status(cac, CACLIENT_STATUS_CONNECTED);
  } else {
    caclient_set_status(cac, CACLIENT_STATUS_NONE);
  }
}

/**
 *
 */
static int
constcw_class_key_set(void *o, const void *v, uint8_t *dkey)
{
  const char *s = v ?: "";
  int keysize = constcw_key_size(o);
  char key[16];
  int i, u, l;

  for(i = 0; i < keysize; i++) {
    while(*s != 0 && !isxdigit(*s)) s++;
    u = *s ? nibble(*s++) : 0;
    while(*s != 0 && !isxdigit(*s)) s++;
    l = *s ? nibble(*s++) : 0;
    key[i] = (u << 4) | l;
  }
  i = memcmp(dkey, key, keysize) != 0;
  memcpy(dkey, key, keysize);
  return i;
}

static int
constcw_class_key_even_set(void *o, const void *v)
{
  constcw_t *ccw = o;
  return constcw_class_key_set(o, v, ccw->ccw_key_even);
}

static int
constcw_class_key_odd_set(void *o, const void *v)
{
  constcw_t *ccw = o;
  return constcw_class_key_set(o, v, ccw->ccw_key_odd);
}

static const void *
constcw_class_key_get(void *o, const uint8_t *key)
{
  if (constcw_key_size(o) == 8) {
    snprintf(prop_sbuf, PROP_SBUF_LEN,
             "%02x:%02x:%02x:%02x:%02x:%02x:%02x:%02x",
             key[0x0], key[0x1], key[0x2], key[0x3],
             key[0x4], key[0x5], key[0x6], key[0x7]);
  } else {
    snprintf(prop_sbuf, PROP_SBUF_LEN,
             "%02x:%02x:%02x:%02x:%02x:%02x:%02x:%02x:"
             "%02x:%02x:%02x:%02x:%02x:%02x:%02x:%02x",
             key[0x0], key[0x1], key[0x2], key[0x3],
             key[0x4], key[0x5], key[0x6], key[0x7],
             key[0x8], key[0x9], key[0xa], key[0xb],
             key[0xc], key[0xd], key[0xe], key[0xf]);
  }
  return &prop_sbuf_ptr;
}

static const void *
constcw_class_key_even_get(void *o)
{
  constcw_t *ccw = o;
  return constcw_class_key_get(o, ccw->ccw_key_even);
}

static const void *
constcw_class_key_odd_get(void *o)
{
  constcw_t *ccw = o;
  return constcw_class_key_get(o, ccw->ccw_key_odd);
}

static property_group_t caclient_ic_groups[] = {
    {
      .name   = N_("Client"),
      .number = 1,
    },
    {
      .name   = N_("Filter"),
      .number = 2,
    },
    {
      .name   = N_("Keys"),
      .number = 3,
    },
    {}
};

const idclass_t caclient_ccw_csa_cbc_class =
{
  .ic_super      = &caclient_class,
  .ic_class      = "caclient_ccw_csa_cbc",
  .ic_caption    = N_("CSA CBC Constant Code Word"),
  .ic_groups     = caclient_ic_groups,
  .ic_properties = (const property_t[]){
    {
      .type     = PT_U16,
      .id       = "caid",
      .name     = N_("CA ID"),
      .desc     = N_("Conditional Access Identification."),
      .off      = offsetof(constcw_t, ccw_caid),
      .opts     = PO_HEXA,
      .def.u16  = 0x2600,
      .group    = 2,
    },
    {
      .type     = PT_U32,
      .id       = "providerid",
      .name     = N_("Provider ID"),
      .desc     = N_("The provider's ID."),
      .off      = offsetof(constcw_t, ccw_providerid),
      .opts     = PO_HEXA,
      .def.u32  = 0,
      .group    = 2,
    },
    {
      .type     = PT_U16,
      .id       = "tsid",
      .name     = N_("Transponder ID"),
      .desc     = N_("The transponder ID."),
      .off      = offsetof(constcw_t, ccw_tsid),
      .opts     = PO_HEXA,
      .def.u16  = 1,
      .group    = 2,
    },
    {
      .type     = PT_U16,
      .id       = "sid",
      .name     = N_("Service ID"),
      .desc     = N_("The service ID."),
      .off      = offsetof(constcw_t, ccw_sid),
      .opts     = PO_HEXA,
      .def.u16  = 1,
      .group    = 2,
    },
    {
      .type     = PT_STR,
      .id       = "service",
      .name     = N_("Service"),
      .desc     = N_("The UUID of the one service the key is for. With "
                     "it the CA, transponder and service IDs are not "
                     "asked: feeds share those too often. Empty: any "
                     "service the IDs fit."),
      .off      = offsetof(constcw_t, ccw_service),
      .opts     = PO_EXPERT,
      .group    = 2,
    },
    {
      .type     = PT_STR,
      .id       = "key_even",
      .name     = N_("Even key"),
      .desc     = N_("Even key."),
      .set      = constcw_class_key_even_set,
      .get      = constcw_class_key_even_get,
      .opts     = PO_PASSWORD,
      .def.s    = "00:00:00:00:00:00:00:00",
      .group    = 3,
    },
    {
      .type     = PT_STR,
      .id       = "key_odd",
      .name     = N_("Odd key"),
      .desc     = N_("Odd key."),
      .set      = constcw_class_key_odd_set,
      .get      = constcw_class_key_odd_get,
      .opts     = PO_PASSWORD,
      .def.s    = "00:00:00:00:00:00:00:00",
      .group    = 3,
    },
    { }
  }
};

const idclass_t caclient_ccw_des_ncb_class =
{
  .ic_super      = &caclient_class,
  .ic_class      = "caclient_ccw_des_ncb",
  .ic_caption    = N_("DES NCB Constant Code Word"),
  .ic_groups     = caclient_ic_groups,
  .ic_properties = (const property_t[]){
    {
      .type     = PT_U16,
      .id       = "caid",
      .name     = N_("CA ID"),
      .desc     = N_("Conditional Access Identification."),
      .off      = offsetof(constcw_t, ccw_caid),
      .opts     = PO_HEXA,
      .def.u16  = 0x2600,
      .group    = 2,
    },
    {
      .type     = PT_U32,
      .id       = "providerid",
      .name     = N_("Provider ID"),
      .desc     = N_("The provider's ID."),
      .off      = offsetof(constcw_t, ccw_providerid),
      .opts     = PO_HEXA,
      .def.u32  = 0,
      .group    = 2,
    },
    {
      .type     = PT_U16,
      .id       = "tsid",
      .name     = N_("Transponder ID"),
      .desc     = N_("The transponder ID."),
      .off      = offsetof(constcw_t, ccw_tsid),
      .opts     = PO_HEXA,
      .def.u16  = 1,
      .group    = 2,
    },
    {
      .type     = PT_U16,
      .id       = "sid",
      .name     = N_("Service ID"),
      .desc     = N_("The service ID."),
      .off      = offsetof(constcw_t, ccw_sid),
      .opts     = PO_HEXA,
      .def.u16  = 1,
      .group    = 2,
    },
    {
      .type     = PT_STR,
      .id       = "key_even",
      .name     = N_("Even key"),
      .desc     = N_("Even key."),
      .set      = constcw_class_key_even_set,
      .get      = constcw_class_key_even_get,
      .opts     = PO_PASSWORD,
      .def.s    = "00:00:00:00:00:00:00:00",
      .group    = 3,
    },
    {
      .type     = PT_STR,
      .id       = "key_odd",
      .name     = N_("Odd key"),
      .desc     = N_("Odd key."),
      .set      = constcw_class_key_odd_set,
      .get      = constcw_class_key_odd_get,
      .opts     = PO_PASSWORD,
      .def.s    = "00:00:00:00:00:00:00:00",
      .group    = 3,
    },
    { }
  }
};

const idclass_t caclient_ccw_aes_ecb_class =
{
  .ic_super      = &caclient_class,
  .ic_class      = "caclient_ccw_aes_ecb",
  .ic_caption    = N_("AES ECB Constant Code Word"),
  .ic_groups     = caclient_ic_groups,
  .ic_properties = (const property_t[]){
    {
      .type     = PT_U16,
      .id       = "caid",
      .name     = N_("CA ID"),
      .desc     = N_("Conditional Access Identification."),
      .off      = offsetof(constcw_t, ccw_caid),
      .opts     = PO_HEXA,
      .def.u16  = 0x2600,
      .group    = 2,
    },
    {
      .type     = PT_U32,
      .id       = "providerid",
      .name     = N_("Provider ID"),
      .desc     = N_("The provider's ID."),
      .off      = offsetof(constcw_t, ccw_providerid),
      .opts     = PO_HEXA,
      .def.u32  = 0,
      .group    = 2,
    },
    {
      .type     = PT_U16,
      .id       = "tsid",
      .name     = N_("Transponder ID"),
      .desc     = N_("The transponder ID."),
      .off      = offsetof(constcw_t, ccw_tsid),
      .opts     = PO_HEXA,
      .def.u16  = 1,
      .group    = 2,
    },
    {
      .type     = PT_U16,
      .id       = "sid",
      .name     = N_("Service ID"),
      .desc     = N_("The service ID."),
      .off      = offsetof(constcw_t, ccw_sid),
      .opts     = PO_HEXA,
      .def.u16  = 1,
      .group    = 2,
    },
    {
      .type     = PT_STR,
      .id       = "key_even",
      .name     = N_("Even key"),
      .desc     = N_("Even key."),
      .set      = constcw_class_key_even_set,
      .get      = constcw_class_key_even_get,
      .opts     = PO_PASSWORD,
      .def.s    = "00:00:00:00:00:00:00:00",
      .group    = 3,
    },
    {
      .type     = PT_STR,
      .id       = "key_odd",
      .name     = N_("Odd key"),
      .desc     = N_("Odd key."),
      .set      = constcw_class_key_odd_set,
      .get      = constcw_class_key_odd_get,
      .opts     = PO_PASSWORD,
      .def.s    = "00:00:00:00:00:00:00:00",
      .group    = 3,
    },
    { }
  }
};

const idclass_t caclient_ccw_aes128_ecb_class =
{
  .ic_super      = &caclient_class,
  .ic_class      = "caclient_ccw_aes128_ecb",
  .ic_caption    = N_("AES128 ECB Constant Code Word"),
  .ic_groups     = caclient_ic_groups,
  .ic_properties = (const property_t[]){
    {
      .type     = PT_U16,
      .id       = "caid",
      .name     = N_("CA ID"),
      .desc     = N_("Conditional Access Identification."),
      .off      = offsetof(constcw_t, ccw_caid),
      .opts     = PO_HEXA,
      .def.u16  = 0x2600,
      .group    = 2,
    },
    {
      .type     = PT_U32,
      .id       = "providerid",
      .name     = N_("Provider ID"),
      .desc     = N_("The provider's ID."),
      .off      = offsetof(constcw_t, ccw_providerid),
      .opts     = PO_HEXA,
      .def.u32  = 0,
      .group    = 2,
    },
    {
      .type     = PT_U16,
      .id       = "tsid",
      .name     = N_("Transponder ID"),
      .desc     = N_("The transponder ID."),
      .off      = offsetof(constcw_t, ccw_tsid),
      .opts     = PO_HEXA,
      .def.u16  = 1,
      .group    = 2,
    },
    {
      .type     = PT_U16,
      .id       = "sid",
      .name     = N_("Service ID"),
      .desc     = N_("The service ID"),
      .off      = offsetof(constcw_t, ccw_sid),
      .opts     = PO_HEXA,
      .def.u16  = 1,
      .group    = 2,
    },
    {
      .type     = PT_STR,
      .id       = "key_even",
      .name     = N_("Even key"),
      .desc     = N_("Even key."),
      .set      = constcw_class_key_even_set,
      .get      = constcw_class_key_even_get,
      .opts     = PO_PASSWORD,
      .def.s    = "00:00:00:00:00:00:00:00:00:00:00:00:00:00:00:00",
      .group    = 3,
    },
    {
      .type     = PT_STR,
      .id       = "key_odd",
      .name     = N_("Odd key"),
      .desc     = N_("Odd key."),
      .set      = constcw_class_key_odd_set,
      .get      = constcw_class_key_odd_get,
      .opts     = PO_PASSWORD,
      .def.s    = "00:00:00:00:00:00:00:00:00:00:00:00:00:00:00:00",
      .group    = 3,
    },
    { }
  }
};

/* the client bound to a service (global_lock) */
static constcw_t *
constcw_service_find(const char *uuid)
{
  constcw_t *ccw;

  LIST_FOREACH(ccw, &constcw_all, ccw_link)
    if (constcw_bound(ccw) && !strcmp(ccw->ccw_service, uuid))
      return ccw;
  return NULL;
}

/* whether a constant key is kept for just this service (global_lock) */
int
constcw_service_has_key(struct service *t)
{
  char ubuf[UUID_HEX_SIZE];

  return constcw_service_find(idnode_uuid_as_str(&t->s_id, ubuf)) != NULL;
}

/* whether the PMT of the service names the CA system (s_stream_mutex not
 * held) */
static int
constcw_service_lists_caid(service_t *t, uint16_t caid)
{
  elementary_stream_t *st;
  caid_t *c = NULL;

  tvh_mutex_lock(&t->s_stream_mutex);
  TAILQ_FOREACH(st, &t->s_components.set_all, es_link) {
    LIST_FOREACH(c, &st->es_caids, link)
      if (c->use && c->caid == caid)
        break;
    if (c) break;
  }
  tvh_mutex_unlock(&t->s_stream_mutex);
  return c != NULL;
}

/* a service goes for good: the client that kept its key has no one to
 * give it to any more (global_lock) */
void
constcw_service_deleted(struct service *t)
{
  char ubuf[UUID_HEX_SIZE];
  constcw_t *ccw = constcw_service_find(idnode_uuid_as_str(&t->s_id, ubuf));

  if (ccw)
    idnode_delete(&ccw->cac_id);
}

/*
 * The constant key (a BISS-1 control word, DVB-CSA) of one service: a
 * client bound to the service keeps it, made here or - one being there -
 * given the new key. No key (NULL): that client goes. A service whose PMT
 * names no BISS gets the CA id forced: without one the descrambler does
 * not start for it. A running service takes the key at once. The key is
 * told nowhere (global_lock).
 */
int
constcw_service_key_set(struct service *t, const uint8_t *cw)
{
  extern const idclass_t mpegts_service_class;
  mpegts_service_t *mt;
  constcw_t *ccw;
  htsmsg_t *conf;
  char ubuf[UUID_HEX_SIZE], key[32], name[160];
  const uint16_t caid = 0x2600;
  int forced;

  lock_assert(&global_lock);
  if (!idnode_is_instance(&t->s_id, &mpegts_service_class))
    return EINVAL;
  mt = (mpegts_service_t *)t;
  idnode_uuid_as_str(&t->s_id, ubuf);
  ccw = constcw_service_find(ubuf);

  if (cw == NULL) {
    if (ccw == NULL)
      return 0;
    tvhinfo(LS_CACLIENT, "%s: constant key removed", t->s_nicename);
    idnode_delete(&ccw->cac_id);
    if (mt->s_dvb_forcecaid == caid) {
      mt->s_dvb_forcecaid = 0;
      idnode_changed(&t->s_id);
    }
    /* a client that is not bound to the service may have a key for it, too */
    if (t->s_status == SERVICE_RUNNING)
      descrambler_service_start(t);
    return 0;
  }

  snprintf(key, sizeof(key), "%02x:%02x:%02x:%02x:%02x:%02x:%02x:%02x",
           cw[0], cw[1], cw[2], cw[3], cw[4], cw[5], cw[6], cw[7]);
  conf = htsmsg_create_map();
  htsmsg_add_str(conf, "key_even", key);
  htsmsg_add_str(conf, "key_odd", key);
  htsmsg_add_bool(conf, "enabled", 1);
  if (ccw) {
    idnode_update(&ccw->cac_id, conf);
  } else {
    snprintf(name, sizeof(name), "BISS %s", mt->s_dvb_svcname ?: t->s_nicename);
    htsmsg_add_str(conf, "class", "caclient_ccw_csa_cbc");
    htsmsg_add_str(conf, "name", name);
    htsmsg_add_str(conf, "service", ubuf);
    htsmsg_add_u32(conf, "caid", caid);
    htsmsg_add_u32(conf, "tsid", mt->s_dvb_mux->mm_tsid);
    htsmsg_add_u32(conf, "sid", service_id16(mt));
    ccw = (constcw_t *)caclient_create(NULL, conf, 1);
  }
  memset(key, 0, sizeof(key));
  htsmsg_destroy(conf);
  if (ccw == NULL)
    return EINVAL;
  forced = 0;
  if (!mt->s_dvb_forcecaid && !constcw_service_lists_caid(t, caid)) {
    mt->s_dvb_forcecaid = caid;
    idnode_changed(&t->s_id);
    forced = 1;
  }
  tvhinfo(LS_CACLIENT, "%s: constant key set%s", t->s_nicename,
          forced ? ", CA id 0x2600 forced" : "");
  if (t->s_status == SERVICE_RUNNING)
    descrambler_service_start(t);
  return 0;
}

/*
 *
 */
caclient_t *constcw_create(void)
{
  constcw_t *ccw = tvh_calloc(1, sizeof(*ccw));

  ccw->cac_free         = constcw_free;
  ccw->cac_start        = constcw_service_start;
  ccw->cac_conf_changed = constcw_conf_changed;
  return (caclient_t *)ccw;
}
