/*
 *  Tvheadend - DSM-CC object carousel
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

#include "tvheadend.h"

#if ENABLE_ZLIB

#include <zlib.h>
#include "uuid.h"
#include "dsmcc_oc.h"

#define OC_MAX_MODULES   1024
#define OC_MAX_MODULE    (64 * 1024 * 1024)  /* module, also decompressed */
/* all module buffers being collected at once (DoS cap): a module is not
 * started while the sum would go over this, so a carousel that lists many
 * huge modules cannot make us allocate OC_MAX_MODULES * OC_MAX_MODULE. Real
 * EPG carousels are a few MiB; completed modules free their buffer, so a
 * larger legitimate carousel still makes progress across repetitions. */
#define OC_MAX_BYTES     (256 * 1024 * 1024)
#define OC_MAX_KEY       16
/* the objects of the modules read (bindings, file contents until they are
 * delivered): a carousel can hold that many, their bodies that many bytes */
#define OC_MAX_OBJECTS   65536
#define OC_MAX_OBJ_BYTES (256 * 1024 * 1024)
/* the buckets of the objects, by module and key: so many at first, twice as
 * many whenever there are more objects than buckets (the keys are the
 * broadcast's: a table that stayed small made every lookup a walk over
 * dozens of objects, and a hash it can foresee puts them all in one
 * bucket - so the hash has a seed of its own for each carousel) */
#define OC_HASH_MIN      1024
/* the bindings one walk of the tree looks at: four for each object a
 * carousel may hold (a walk runs after every module; directories that
 * bind the same objects over and over made it as long as the broadcast
 * liked, with the global lock held) */
#define OC_MAX_WALK      (4 * OC_MAX_OBJECTS)
/* A walk delays the next one by this many microseconds for each binding that
 * it has looked at. This is about a hundred times as long as the walk takes,
 * but not noticeable with the few hundred objects of an ordinary carousel. */
#define OC_WALK_PAUSE    10
/* The compressed modules of a carousel may unpack to this much within
 * OC_UNPACK_TIME. A module of some kilobytes can unpack to 64 MiB, and a
 * new version of it does so again. */
#define OC_MAX_UNPACK    ((size_t)256 * 1024 * 1024)
#define OC_UNPACK_TIME   sec2mono(600)
/* a carousel is taken for one without files if its DSI has not pointed to a
 * directory for this long */
#define OC_NODIR_TIME    sec2mono(5)
#define OC_MODULE_HASH   256
#define OC_MAX_NAME      128
#define OC_MAX_DEPTH     16
#define OC_MAX_PATH      1024
#define OC_MAX_FAILS     3     /* give up on a module after this many decompress fails */

#define DSMCC_DII        0x1002
#define DSMCC_DDB        0x1003
#define DSMCC_DSI        0x1006

#define TAG_BIOP         0x49534F06  /* BIOPProfileBody */
#define TAG_OBJECT_LOC   0x49534F50  /* BIOP::ObjectLocation */

typedef struct oc_ref {
  int      valid;
  uint16_t module;
  uint8_t  keylen;
  uint8_t  key[OC_MAX_KEY];
} oc_ref_t;

typedef struct oc_module {
  uint16_t id;
  uint8_t  version;
  uint8_t  done;           /* read and its objects parsed */
  uint8_t  compressed;
  uint8_t  fails;          /* decompression failures of this version */
  uint16_t block_size;     /* of the DII that lists the module */
  uint32_t size;           /* in the carousel */
  uint32_t orig_size;      /* decompressed (compressed_module_descriptor) */
  uint32_t nblocks, have;
  uint32_t objects;        /* the number of objects parsed from it */
  uint16_t next;           /* module with the same hash of its ID (index + 1) */
  uint8_t *data;           /* blocks while collecting */
  uint8_t *got;            /* one byte per block */
} oc_module_t;

typedef struct oc_object {
  struct oc_object *next;  /* in its hash bucket */
  oc_ref_t ref;
  char     kind[4];        /* "srg", "dir", "fil", ... */
  uint8_t *body;           /* dir/srg: the bindings; fil: content until delivered */
  size_t   len;
  int      delivered;
  uint32_t walk;           /* generation of the last walk that entered it */
} oc_object_t;

struct dsmcc_oc {
  dsmcc_oc_ops_t ops;
  void          *opaque;
  size_t         probe_limit;
  int            root;          /* 0 unknown, 1 wanted, -1 not wanted */
  oc_ref_t       gateway;       /* service gateway (DSI) */
  int            missing;       /* objects of the tree not read yet (last walk) */
  uint32_t       walk;          /* generation of the current/last tree walk */
  int            walk_due;      /* the tree has changed since then */
  int64_t        walk_at;       /* no other walk before this time */
  int64_t        nodir_at;      /* time of the first DSI without a directory */
  size_t         unpacked;      /* since unpack_at (OC_MAX_UNPACK) */
  int64_t        unpack_at;
  int            truncated;     /* not all objects fitted into the limits */
  size_t         bytes;         /* module buffers allocated right now */
  size_t        *shared;        /* what all carousels of a budget hold: module
                                 * buffers and objects (dsmcc_oc_budget) */
  size_t         shared_max;
  int            nmodules;
  oc_module_t    modules[OC_MAX_MODULES];
  uint16_t       module_hash[OC_MODULE_HASH]; /* index + 1 of the first one */
  oc_object_t  **objects;       /* nbuckets of them (a power of two) */
  size_t         nbuckets;
  uint32_t       seed;          /* of the hash */
  size_t         nobjects;
  size_t         obj_bytes;     /* the objects and their bodies */
};

static inline uint16_t get16(const uint8_t *p) { return (p[0] << 8) | p[1]; }
static inline uint32_t get32(const uint8_t *p)
{
  return ((uint32_t)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
}

/* ------------------------------------------------------------------------
 * Objects
 * ----------------------------------------------------------------------*/

static int ref_eq ( const oc_ref_t *a, const oc_ref_t *b )
{
  return a->module == b->module && a->keylen == b->keylen &&
         !memcmp(a->key, b->key, a->keylen);
}

/* (FNV-1a from the seed, then mixed so that every bit reaches the low ones
 * the bucket is taken from) */
static uint32_t ref_hash ( const dsmcc_oc_t *oc, const oc_ref_t *ref )
{
  uint32_t h = 2166136261u ^ oc->seed;
  uint8_t i;
  h = (h ^ (ref->module & 0xff)) * 16777619u;
  h = (h ^ (ref->module >> 8)) * 16777619u;
  for (i = 0; i < ref->keylen; i++)
    h = (h ^ ref->key[i]) * 16777619u;
  h ^= h >> 16; h *= 0x85ebca6bu;
  h ^= h >> 13; h *= 0xc2b2ae35u;
  h ^= h >> 16;
  return h;
}

static oc_object_t **object_bucket ( const dsmcc_oc_t *oc, const oc_ref_t *ref )
{
  return &oc->objects[ref_hash(oc, ref) & (oc->nbuckets - 1)];
}

static oc_object_t *object_find ( dsmcc_oc_t *oc, const oc_ref_t *ref )
{
  oc_object_t *o;
  for (o = *object_bucket(oc, ref); o; o = o->next)
    if (ref_eq(&o->ref, ref))
      return o;
  return NULL;
}

/* a new object, into a table that keeps up with their number (one that
 * cannot grow stays as it is: slower, not wrong) */
static void object_insert ( dsmcc_oc_t *oc, oc_object_t *obj )
{
  oc_object_t **t, **b, *o;
  size_t n = oc->nbuckets * 2, i;
  if (oc->nobjects >= oc->nbuckets && oc->nbuckets < OC_MAX_OBJECTS &&
      (t = calloc(n, sizeof(*t))) != NULL) {
    for (i = 0; i < oc->nbuckets; i++)
      while ((o = oc->objects[i]) != NULL) {
        oc->objects[i] = o->next;
        b = &t[ref_hash(oc, &o->ref) & (n - 1)];
        o->next = *b;
        *b = o;
      }
    free(oc->objects);
    oc->objects = t;
    oc->nbuckets = n;
  }
  b = object_bucket(oc, &obj->ref);
  obj->next = *b;
  *b = obj;
}

/* What a carousel holds counts twice: against its own limits (oc->bytes
 * for the module buffers, oc->obj_bytes for the objects), and - buffers and
 * objects as one sum - against the budget it shares with the other
 * carousels of its mux. Each limit alone left the other open: buffers are
 * freed as modules complete, the objects unpacked from them stay. */
static int shared_room ( const dsmcc_oc_t *oc, size_t n )
{
  return !oc->shared || (*oc->shared <= oc->shared_max && n <= oc->shared_max - *oc->shared);
}

static void shared_add ( dsmcc_oc_t *oc, size_t n )
{
  if (oc->shared) *oc->shared += n;
}

static void shared_sub ( dsmcc_oc_t *oc, size_t n )
{
  if (oc->shared) *oc->shared -= n;
}

static void object_free ( dsmcc_oc_t *oc, oc_object_t *o )
{
  oc->obj_bytes -= sizeof(*o) + (o->body ? o->len : 0);
  shared_sub(oc, sizeof(*o) + (o->body ? o->len : 0));
  oc->nobjects--;
  free(o->body);
  free(o);
}

/* the objects of a module go when the module changes. This removes those of all
 * modules in a set, which has a bit for each module ID */
static void objects_drop_modules ( dsmcc_oc_t *oc, const uint8_t *set )
{
  oc_object_t **pp, *o;
  size_t i;
  for (i = 0; i < oc->nbuckets; i++) {
    pp = &oc->objects[i];
    while ((o = *pp) != NULL) {
      if (set[o->ref.module >> 3] & (1 << (o->ref.module & 7))) {
        *pp = o->next;
        object_free(oc, o);
      } else {
        pp = &o->next;
      }
    }
  }
}

/*
 * IOR -> object location (module, object key) of a BIOPProfileBody;
 * returns the bytes used, -1 on an error
 */
static int parse_ior ( const uint8_t *p, size_t len, oc_ref_t *ref )
{
  size_t o = 0, tl, gap, n, i;
  memset(ref, 0, sizeof(*ref));
  if (len < 4) return -1;
  /* the type_id, then alignment_gap up to 4 bytes (TR 101 202 table 4.3):
   * none after the aliases of DVB ("dir\0", ...), but after the full names
   * ISO/IEC 13818-6 allows ("DSM::Directory\0").
   * (by subtraction: 4 + tl wraps where size_t has 32 bits) */
  tl = get32(p);
  if (tl > len - 4) return -1;
  gap = (4 - tl % 4) % 4;
  if (len - 4 - tl < gap + 4) return -1;
  o = 4 + tl + gap;
  n = get32(p + o); o += 4;
  for (i = 0; i < n; i++) {
    uint32_t tag, plen;
    if (o + 8 > len) return -1;
    tag = get32(p + o); plen = get32(p + o + 4); o += 8;
    if (plen > len - o) return -1;
    if (tag == TAG_BIOP && plen >= 2) {
      const uint8_t *b = p + o;
      size_t q = 2, c, cnt = b[1];
      for (c = 0; c < cnt; c++) {
        uint32_t ctag;
        size_t clen;
        if (q + 5 > plen) break;
        ctag = get32(b + q); clen = b[q + 4]; q += 5;
        if (q + clen > plen) break;
        if (ctag == TAG_OBJECT_LOC && clen >= 9) {
          const uint8_t *l = b + q;
          size_t kl = l[8];
          if (kl <= OC_MAX_KEY && 9 + kl <= clen) {
            ref->valid = 1;
            ref->module = get16(l + 4);
            ref->keylen = kl;
            memcpy(ref->key, l + 9, kl);
          }
        }
        q += clen;
      }
    }
    o += plen;
  }
  return o;
}

/*
 * the kind of an object (objectKind, as the type_id of its IOR) by its alias:
 * DVB sends only these ("dir\0", TR 101 202 table 4.4); the full names of
 * ISO/IEC 13818-6 are taken to theirs, anything else is kept to 3 characters
 */
static void parse_kind ( char kind[4], const uint8_t *s, size_t len )
{
  static const struct { const char *full, *alias; } kinds[] = {
    { "DSM::Directory",      "dir" },
    { "DSM::File",           "fil" },
    { "DSM::Stream",         "str" },
    { "DSM::ServiceGateway", "srg" },
    { "BIOP::StreamEvent",   "ste" },
  };
  size_t i, l = len;
  while (l && s[l - 1] == '\0') l--;   /* the terminator is in the length */
  memset(kind, 0, 4);
  for (i = 0; i < ARRAY_SIZE(kinds); i++)
    if (l == strlen(kinds[i].full) && !memcmp(s, kinds[i].full, l)) {
      strcpy(kind, kinds[i].alias);
      return;
    }
  memcpy(kind, s, l < 3 ? l : 3);
}

/* keep the content of an object if there is room for it */
static void object_keep ( dsmcc_oc_t *oc, oc_object_t *obj,
                          const uint8_t *d, size_t len )
{
  if (len <= OC_MAX_OBJ_BYTES - oc->obj_bytes - sizeof(*obj) &&
      shared_room(oc, sizeof(*obj) + len) &&
      (obj->body = malloc(len ? len : 1)) != NULL) {
    memcpy(obj->body, d, len);
    obj->len = len;
  } else {
    oc->truncated = 1;
  }
}

/* the BIOP messages of a complete module */
static void parse_module_objects ( dsmcc_oc_t *oc, oc_module_t *m,
                                   const uint8_t *d, size_t len )
{
  size_t o = 0;
  while (o + 12 <= len && !memcmp(d + o, "BIOP", 4)) {
    size_t msize = get32(d + o + 8), end = o + 12 + msize, q = o + 12;
    size_t kl, kindl, oil, sci, i, blen;
    oc_object_t *obj;
    if (msize > len - o - 12) break;
    if (q + 1 > end) break;
    kl = d[q]; q++;
    if (kl > OC_MAX_KEY || q + kl + 4 > end) break;
    /* a carousel from the broadcast: its objects are bounded in number and
     * in bytes, whatever its modules unpack to */
    if (oc->nobjects >= OC_MAX_OBJECTS ||
        oc->obj_bytes + sizeof(*obj) > OC_MAX_OBJ_BYTES ||
        !shared_room(oc, sizeof(*obj))) {
      oc->truncated = 1;
      break;
    }
    obj = calloc(1, sizeof(*obj));
    if (!obj) break;
    obj->ref.valid = 1;
    obj->ref.module = m->id;
    obj->ref.keylen = kl;
    memcpy(obj->ref.key, d + q, kl); q += kl;
    kindl = get32(d + q); q += 4;
    if (kindl > end - q) { free(obj); break; }
    parse_kind(obj->kind, d + q, kindl); q += kindl;
    if (q + 2 > end) { free(obj); break; }
    oil = get16(d + q); q += 2 + oil;
    if (q + 1 > end) { free(obj); break; }
    sci = d[q]; q++;
    for (i = 0; i < sci; i++) {
      if (q + 6 > end) break;
      q += 6 + get16(d + q + 4);
    }
    if (q + 4 > end) { free(obj); break; }
    blen = get32(d + q); q += 4;
    if (blen > end - q) { free(obj); break; }
    if (!strcmp(obj->kind, "fil")) {
      /* content_length + content */
      if (blen >= 4 && get32(d + q) <= blen - 4)
        object_keep(oc, obj, d + q + 4, get32(d + q));
    } else if (!strcmp(obj->kind, "srg") || !strcmp(obj->kind, "dir")) {
      object_keep(oc, obj, d + q, blen);
    }
    object_insert(oc, obj);
    m->objects++;
    oc->nobjects++;
    oc->obj_bytes += sizeof(*obj) + (obj->body ? obj->len : 0);
    shared_add(oc, sizeof(*obj) + (obj->body ? obj->len : 0));
    o = end;
  }
}

/* ------------------------------------------------------------------------
 * Directory tree
 * ----------------------------------------------------------------------*/

/* (returns non-zero to end the walk over the bindings of the directory) */
typedef int (*binding_cb)(dsmcc_oc_t *oc, void *aux, const char *name,
                          const char *kind, const oc_ref_t *ref);

static void dir_bindings ( dsmcc_oc_t *oc, const oc_object_t *dir,
                           binding_cb cb, void *aux )
{
  const uint8_t *b = dir->body;
  size_t len = dir->len, q = 2, n, i;
  if (!b || len < 2) return;
  n = get16(b);
  for (i = 0; i < n; i++) {
    char name[OC_MAX_NAME] = "", kind[8] = "";
    size_t nc, c;
    oc_ref_t ref;
    int r;
    if (q + 1 > len) return;
    nc = b[q]; q++;
    for (c = 0; c < nc; c++) {
      size_t il, kl;
      if (q + 1 > len) return;
      il = b[q]; q++;
      if (q + il > len) return;
      if (il && il < sizeof(name)) {
        memcpy(name, b + q, il); name[il] = '\0';
      }
      q += il;
      if (q + 1 > len) return;
      kl = b[q]; q++;
      if (q + kl > len) return;
      if (kl && kl < sizeof(kind)) {
        memcpy(kind, b + q, kl); kind[kl] = '\0';
      }
      q += kl;
    }
    if (q + 1 > len) return;
    q++; /* bindingType */
    r = parse_ior(b + q, len - q, &ref);
    if (r < 0) return;
    q += r;
    if (q + 2 > len) return;
    q += 2 + get16(b + q); /* objectInfo */
    /* names with a path separator or "." / ".." are not followed */
    if (!name[0] || strchr(name, '/') || !strcmp(name, ".") || !strcmp(name, ".."))
      continue;
    if (cb(oc, aux, name, kind, &ref))
      return;
  }
}

/* the names of the root directory, all of them (the one a caller wants
 * may come late) */
typedef struct root_names {
  char **names;
  int    count, size;
} root_names_t;

static int root_cb ( dsmcc_oc_t *oc, void *aux, const char *name,
                     const char *kind, const oc_ref_t *ref )
{
  root_names_t *rn = aux;
  char **n;
  if (rn->count == rn->size) {
    int size = rn->size ? 2 * rn->size : 64;
    if ((n = realloc(rn->names, size * sizeof(*n))) == NULL) return 0;
    rn->names = n;
    rn->size = size;
  }
  if ((rn->names[rn->count] = strdup(name)) != NULL)
    rn->count++;
  return 0;
}

typedef struct walk {
  char path[OC_MAX_PATH];
  int  depth;
  int  missing;   /* reachable objects not read yet */
  int  bindings;  /* looked at in this walk */
} walk_t;

static int walk_cb ( dsmcc_oc_t *oc, void *aux, const char *name,
                     const char *kind, const oc_ref_t *ref )
{
  walk_t *w = aux;
  oc_object_t *o;
  size_t l = strlen(w->path);
  /* more bindings than a carousel can have objects for: the walk ends, the
   * tree counts as not read (the read ends with the time its caller has) */
  if (++w->bindings > OC_MAX_WALK) { w->missing++; return 1; }
  if (!ref->valid) return 0;
  if (l + 1 + strlen(name) + 1 > sizeof(w->path)) return 0;
  o = object_find(oc, ref);
  if (!o) { w->missing++; return 0; }
  if (l) w->path[l++] = '/';
  strcpy(w->path + l, name);
  if (!strcmp(o->kind, "dir")) {
    /* enter a directory once per walk: a directory reachable over more than
     * one path (a DAG, or a cycle within the depth limit) is otherwise
     * re-expanded, and the work grows with fanout^depth */
    if (o->walk != oc->walk && w->depth < OC_MAX_DEPTH) {
      o->walk = oc->walk;
      w->depth++;
      dir_bindings(oc, o, walk_cb, w);
      w->depth--;
    }
  } else if (!strcmp(o->kind, "fil") && !o->delivered && o->body) {
    o->delivered = 1;
    if (oc->ops.file)
      oc->ops.file(oc->opaque, w->path, o->body, o->len);
    oc->obj_bytes -= o->len;
    shared_sub(oc, o->len);
    free(o->body);
    o->body = NULL;
  }
  w->path[l ? l - 1 : 0] = '\0';
  return w->bindings > OC_MAX_WALK;
}

/* look at the root once it is there, deliver what is complete */
static void update_tree ( dsmcc_oc_t *oc )
{
  oc_object_t *srg;
  walk_t w;
  int64_t now;
  oc->walk_due = 0;
  if (!oc->gateway.valid || oc->root < 0) return;
  srg = object_find(oc, &oc->gateway);
  if (!srg) return;
  if (oc->root == 0) {
    root_names_t rn = { NULL, 0, 0 };
    int r, i;
    dir_bindings(oc, srg, root_cb, &rn);
    r = oc->ops.root ? oc->ops.root(oc->opaque, (const char *const *)rn.names, rn.count) : 0;
    for (i = 0; i < rn.count; i++)
      free(rn.names[i]);
    free(rn.names);
    oc->root = r < 0 ? -1 : 1;
    if (oc->root < 0) return;
  }
  /* not right after a long walk; dsmcc_oc_section() tries again later */
  now = getmonoclock();
  if (now < oc->walk_at) {
    oc->walk_due = 1;
    return;
  }
  memset(&w, 0, sizeof(w));
  if (++oc->walk == 0) oc->walk = 1;   /* a fresh generation, never 0 */
  srg->walk = oc->walk;
  dir_bindings(oc, srg, walk_cb, &w);
  oc->missing = w.missing;
  oc->walk_at = now + (int64_t)w.bindings * OC_WALK_PAUSE;
}

/* ------------------------------------------------------------------------
 * Modules
 * ----------------------------------------------------------------------*/

/* free the collected blocks of a module and account the freed bytes */
static void module_free_data ( dsmcc_oc_t *oc, oc_module_t *m )
{
  if (m->data) {
    oc->bytes -= m->size;
    shared_sub(oc, m->size);
    free(m->data);
    m->data = NULL;
  }
  free(m->got);
  m->got = NULL;
}

static void module_reset ( dsmcc_oc_t *oc, oc_module_t *m )
{
  module_free_data(oc, m);
  m->have = 0;
  m->done = 0;
}

static oc_module_t *module_find ( dsmcc_oc_t *oc, uint16_t id )
{
  int i;
  for (i = oc->module_hash[id % OC_MODULE_HASH]; i; i = oc->modules[i - 1].next)
    if (oc->modules[i - 1].id == id)
      return &oc->modules[i - 1];
  return NULL;
}

/* the memory comes from calloc(), so all fields of a new module are zero */
static oc_module_t *module_add ( dsmcc_oc_t *oc, uint16_t id )
{
  oc_module_t *m;
  if (oc->nmodules >= OC_MAX_MODULES) return NULL;
  m = &oc->modules[oc->nmodules++];
  m->id = id;
  m->next = oc->module_hash[id % OC_MODULE_HASH];
  oc->module_hash[id % OC_MODULE_HASH] = oc->nmodules;
  return m;
}

static int module_wanted ( dsmcc_oc_t *oc, const oc_module_t *m )
{
  if (oc->root < 0) return 0;
  if (oc->root > 0) return 1;
  /* the probe looks for the root: small modules only, also unpacked */
  return m->size <= oc->probe_limit &&
         (!m->compressed || m->orig_size <= oc->probe_limit);
}

/* whether a module may be collected and unpacked now (OC_MAX_UNPACK) */
static int unpack_room ( dsmcc_oc_t *oc, const oc_module_t *m )
{
  int64_t now;
  if (!m->compressed) return 1;
  now = getmonoclock();
  if (oc->unpack_at == 0 || now - oc->unpack_at >= OC_UNPACK_TIME) {
    oc->unpack_at = now;
    oc->unpacked = 0;
  }
  return m->orig_size <= OC_MAX_UNPACK - oc->unpacked;
}

static void module_complete ( dsmcc_oc_t *oc, oc_module_t *m )
{
  uint8_t *d = m->data;
  size_t len = m->size;
  uint8_t *out = NULL;
  if (m->compressed) {
    z_stream z;
    uLongf olen = m->orig_size;
    if (!olen || olen > OC_MAX_MODULE) goto fail;
    out = malloc(olen);
    if (!out) goto fail;
    memset(&z, 0, sizeof(z));
    if (inflateInit(&z) != Z_OK) goto fail;
    z.next_in = d; z.avail_in = len;
    z.next_out = out; z.avail_out = olen;
    if (inflate(&z, Z_FINISH) != Z_STREAM_END) { inflateEnd(&z); goto fail; }
    len = olen - z.avail_out;
    inflateEnd(&z);
    d = out;
    /* (unpacked: its blocks make room for its objects in the budget) */
    module_free_data(oc, m);
  }
  /* (handle_dii() has already removed the objects of its last version) */
  parse_module_objects(oc, m, d, len);
  free(out);
  module_free_data(oc, m);
  m->done = 1;
  update_tree(oc);
  return;
fail:
  free(out);
  if (++m->fails >= OC_MAX_FAILS) {
    /* a module that never decompresses (wrong/garbage compressed data) would
     * be collected and fail again on every repetition and keep
     * dsmcc_oc_complete from ever returning; give up on it (the OTA/probe
     * timeout still bounds the read if the tree really needed it) */
    module_free_data(oc, m);
    m->done = 1;
  } else {
    module_reset(oc, m);  /* collect it again */
  }
}

/* ------------------------------------------------------------------------
 * Messages
 * ----------------------------------------------------------------------*/

/*
 * This DSI does not point to a directory. The modules then contain something
 * other than files, such as a software update for receivers, whose DSI lists
 * groups of modules. If no other DSI follows, there will be no root directory to
 * wait for.
 */
static void no_directory ( dsmcc_oc_t *oc )
{
  int64_t now;
  if (oc->root || oc->gateway.valid) return;
  now = getmonoclock();
  if (oc->nodir_at == 0) {
    oc->nodir_at = now;
  } else if (now - oc->nodir_at >= OC_NODIR_TIME) {
    if (oc->ops.root) oc->ops.root(oc->opaque, NULL, 0);
    oc->root = -1;
  }
}

static void handle_dsi ( dsmcc_oc_t *oc, const uint8_t *m, size_t len )
{
  oc_ref_t ref;
  size_t q = 20, cl;
  if (q + 2 > len) return;
  cl = get16(m + q); q += 2 + cl;
  if (q + 2 > len) return;
  q += 2; /* privateDataLength: ServiceGatewayInfo follows */
  if (parse_ior(m + q, len - q, &ref) < 0 || !ref.valid) {
    no_directory(oc);
    return;
  }
  if (oc->gateway.valid && ref_eq(&oc->gateway, &ref)) return;
  oc->gateway = ref;
  update_tree(oc);
}

static void handle_dii ( dsmcc_oc_t *oc, const uint8_t *m, size_t len )
{
  size_t q = 4, cl, n, i;
  uint16_t bs;
  uint8_t drop[65536 / 8];
  int dropped = 0;
  if (q + 2 + 10 > len) return;
  bs = get16(m + q); q += 2;
  q += 1 + 1 + 4 + 4; /* windowSize ackPeriod tCDownloadWindow tCDownloadScenario */
  if (q + 2 > len) return;
  cl = get16(m + q); q += 2 + cl;
  if (q + 2 > len) return;
  n = get16(m + q); q += 2;
  for (i = 0; i < n; i++) {
    uint16_t id;
    uint32_t size, orig = 0;
    uint8_t ver, il;
    int comp = 0;
    oc_module_t *mod;
    if (q + 8 > len) break;
    id = get16(m + q); size = get32(m + q + 2); ver = m[q + 6]; il = m[q + 7];
    if (q + 8 + il > len) break;
    /* BIOP::ModuleInfo: three timeouts, taps, userInfo descriptors */
    {
      const uint8_t *mi = m + q + 8;
      size_t t = 12, tc, k, ul, ue;
      if (t + 1 <= il) {
        tc = mi[t]; t++;
        for (k = 0; k < tc && t + 7 <= il; k++)
          t += 7 + mi[t + 6]; /* id use association_tag selector */
        if (t + 1 <= il) {
          ul = mi[t]; t++; ue = t + ul;
          while (t + 2 <= ue && ue <= il) {
            if (mi[t] == 0x09 && mi[t + 1] >= 5 && t + 7 <= ue) {
              comp = 1;
              orig = get32(mi + t + 3);
            }
            t += 2 + mi[t + 1];
          }
        }
      }
    }
    q += 8 + il;
    if (!size || size > OC_MAX_MODULE) continue;
    /* a module whose blocks a DDB cannot number (blockNumber has 16 bits)
     * would never be complete */
    if (!bs || (size + bs - 1) / bs > 65536) continue;
    mod = module_find(oc, id);
    if (!mod) {
      if (!(mod = module_add(oc, id))) continue;
    } else if (mod->version == ver && mod->size == size && mod->block_size == bs) {
      continue;
    } else {
      /* also another block size: the blocks collected so far do not fit */
      module_reset(oc, mod);
      if (mod->objects) {
        if (!dropped) memset(drop, 0, sizeof(drop));
        drop[id >> 3] |= 1 << (id & 7);
        mod->objects = 0;
        dropped = 1;
      }
    }
    mod->version = ver;
    mod->size = size;
    mod->compressed = comp;
    mod->orig_size = orig;
    mod->block_size = bs;
    mod->fails = 0;    /* a new module version may well decompress */
    mod->nblocks = (size + bs - 1) / bs;
  }
  if (dropped) {
    objects_drop_modules(oc, drop);
    update_tree(oc);   /* (what the tree misses now) */
  }
}

static void handle_ddb ( dsmcc_oc_t *oc, const uint8_t *m, size_t len )
{
  oc_module_t *mod;
  uint16_t id, bno;
  uint8_t ver;
  size_t off, n;
  if (len < 6) return;
  id = get16(m); ver = m[2]; bno = get16(m + 4);
  mod = module_find(oc, id);
  if (!mod || mod->done || mod->version != ver || bno >= mod->nblocks) return;
  if (!module_wanted(oc, mod)) return;
  /* the block size of the module's DII: bno < nblocks keeps off < size */
  off = (size_t)bno * mod->block_size;
  n = bno + 1 < mod->nblocks ? mod->block_size : mod->size - off;
  if (len - 6 < n || (bno + 1 < mod->nblocks && len - 6 != n)) return;
  if (!mod->data) {
    uint8_t *data, *got;
    /* keep the sum of the module buffers under the cap; the module is just
     * not started here and is retried on the next carousel repetition once
     * others have completed and freed theirs */
    if (oc->bytes + mod->size > OC_MAX_BYTES) return;
    if (!shared_room(oc, mod->size)) return;
    if (!unpack_room(oc, mod)) return;
    data = malloc(mod->size);
    got = calloc(mod->nblocks, 1);
    if (!data || !got) { free(data); free(got); return; }
    mod->data = data;
    mod->got = got;
    if (mod->compressed) oc->unpacked += mod->orig_size;
    oc->bytes += mod->size;
    shared_add(oc, mod->size);
  }
  if (mod->got[bno]) return;
  memcpy(mod->data + off, m + 6, n);
  mod->got[bno] = 1;
  if (++mod->have == mod->nblocks)
    module_complete(oc, mod);
}

void
dsmcc_oc_section ( dsmcc_oc_t *oc, const uint8_t *sec, size_t len )
{
  const uint8_t *h;
  size_t hl, alen, mlen;
  uint16_t msg;
  if (!oc || oc->root < 0 || len < 8 + 12) return;
  if (sec[0] != 0x3B && sec[0] != 0x3C) return;
  h = sec + 8; hl = len - 8;
  /* dsmccMessageHeader / dsmccDownloadDataHeader */
  if (h[0] != 0x11 || h[1] != 0x03) return;
  msg = get16(h + 2);
  alen = h[9];
  mlen = get16(h + 10);
  if (12 + alen > hl) return;
  /* messageLength counts the adaptation header too (ISO/IEC 13818-6) */
  mlen = mlen >= alen ? mlen - alen : 0;
  if (mlen > hl - 12 - alen) mlen = hl - 12 - alen;
  h += 12 + alen;
  if (sec[0] == 0x3B && msg == DSMCC_DSI)
    handle_dsi(oc, h, mlen);
  else if (sec[0] == 0x3B && msg == DSMCC_DII)
    handle_dii(oc, h, mlen);
  else if (sec[0] == 0x3C && msg == DSMCC_DDB)
    handle_ddb(oc, h, mlen);
  if (oc->walk_due)
    update_tree(oc);
}

/* by the tree, not by the modules listed: a module a newer DII lists no
 * more, or one of another carousel on the PID, is never read */
int
dsmcc_oc_complete ( dsmcc_oc_t *oc )
{
  if (!oc || oc->root <= 0 || !oc->walk || oc->walk_due || oc->missing) return 0;
  /* (the root itself may be gone with a new version of its module) */
  return oc->gateway.valid && object_find(oc, &oc->gateway) != NULL;
}

void
dsmcc_oc_stats ( dsmcc_oc_t *oc, int *modules, int *read, int *missing )
{
  int i;
  *modules = *read = *missing = 0;
  if (!oc) return;
  *modules = oc->nmodules;
  for (i = 0; i < oc->nmodules; i++) {
    if (oc->modules[i].done)
      (*read)++;
    else if (oc->modules[i].data)
      *missing += oc->modules[i].nblocks - oc->modules[i].have;
    else
      *missing += oc->modules[i].nblocks;
  }
}

int
dsmcc_oc_truncated ( const dsmcc_oc_t *oc )
{
  return oc && oc->truncated;
}

dsmcc_oc_t *
dsmcc_oc_create ( const dsmcc_oc_ops_t *ops, void *opaque, size_t probe_limit )
{
  dsmcc_oc_t *oc = calloc(1, sizeof(*oc));
  if (!oc) return NULL;
  oc->nbuckets = OC_HASH_MIN;
  if ((oc->objects = calloc(oc->nbuckets, sizeof(*oc->objects))) == NULL) {
    free(oc);
    return NULL;
  }
  uuid_random((uint8_t *)&oc->seed, sizeof(oc->seed));
  if (ops) oc->ops = *ops;
  oc->opaque = opaque;
  oc->probe_limit = probe_limit;
  return oc;
}

void
dsmcc_oc_budget ( dsmcc_oc_t *oc, size_t *used, size_t max )
{
  if (oc) {
    oc->shared = used;
    oc->shared_max = max;
  }
}

void
dsmcc_oc_destroy ( dsmcc_oc_t *oc )
{
  oc_object_t *o;
  size_t b;
  int i;
  if (!oc) return;
  for (i = 0; i < oc->nmodules; i++)
    module_reset(oc, &oc->modules[i]);
  for (b = 0; b < oc->nbuckets; b++)
    while ((o = oc->objects[b]) != NULL) {
      oc->objects[b] = o->next;
      object_free(oc, o);
    }
  free(oc->objects);
  free(oc);
}

#endif /* ENABLE_ZLIB */
