/*
 *  tvheadend, regional variants of a channel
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
#include "channels.h"
#include "channel_variants.h"
#include "epg_variants.h"
#include "service.h"
#include "service_mapper.h"
#include "htsp_server.h"
#include "input.h"
#include "dvr/dvr.h"
#include "subscriptions.h"

/* **************************************************************************
 * Names
 * *************************************************************************/

#define CH_SERVICE_FOREACH(ilm, ch) \
  LIST_FOREACH(ilm, &(ch)->ch_services, ilm_in2_link)

static const char *
service_variant(const idnode_list_mapping_t *ilm)
{
  const char *s = ((const service_t *)ilm->ilm_in1)->s_variant;
  return strempty(s) ? NULL : s;
}

const char *
channel_variant_default(const channel_t *ch)
{
  const idnode_list_mapping_t *ilm;
  const char *s, *first = NULL, *def = NULL;
  int several = 0;

  CH_SERVICE_FOREACH(ilm, ch) {
    if ((s = service_variant(ilm)) == NULL)
      continue;
    if (first && strcmp(first, s))
      several = 1;
    if (first == NULL || strcasecmp(s, first) < 0)
      first = s;
    if (ch->ch_variant && !strcmp(s, ch->ch_variant))
      def = s;
  }
  /* (none set, or one that no service has any more: the first by name) */
  return several ? (def ?: first) : NULL;
}

const char *
channel_variant_resolve
  (const channel_t *ch, const char *name, channel_variant_how_t *how)
{
  const idnode_list_mapping_t *ilm;
  const char *s, *def = channel_variant_default(ch);
  channel_variant_how_t h = def ? CHANNEL_VARIANT_DEFAULT : CHANNEL_VARIANT_NONE;

  if (def && !strempty(name)) {
    h = CHANNEL_VARIANT_UNKNOWN;
    CH_SERVICE_FOREACH(ilm, ch)
      if ((s = service_variant(ilm)) != NULL && !strcmp(s, name)) {
        h = CHANNEL_VARIANT_EXACT;
        def = s;
        break;
      }
  }
  if (how)
    *how = h;
  return def;
}

int
channel_variant_same(const channel_t *ch, const char *a, const char *b)
{
  const char *va = channel_variant_resolve(ch, a, NULL);
  const char *vb = channel_variant_resolve(ch, b, NULL);

  return strcmp(va ?: "", vb ?: "") == 0;
}

int
channel_variant_has_name(const channel_t *ch, const char *name)
{
  const idnode_list_mapping_t *ilm;

  if (!strempty(name))
    CH_SERVICE_FOREACH(ilm, ch)
      if (!strcmp(service_variant(ilm) ?: "", name))
        return 1;
  return 0;
}

int
channel_variant_name_used(const char *name)
{
  const channel_t *ch;

  CHANNEL_FOREACH(ch)
    if (channel_variant_default(ch) && channel_variant_has_name(ch, name))
      return 1;
  return 0;
}

int
channel_variant_fallback(const channel_t *ch, const char **variant)
{
  const char *def = channel_variant_default(ch);

  if (*variant == NULL)
    return 0;
  *variant = def && strcmp(*variant, def) ? def : NULL;
  return 1;
}

const char *
channel_variant_of(const channel_t *ch, const service_t *s)
{
  const char *def = channel_variant_default(ch);

  return def && !strempty(s->s_variant) ? s->s_variant : def;
}

int
channel_variant_is_default(const channel_t *ch, const service_t *s)
{
  const char *def = channel_variant_default(ch);

  return def == NULL || strempty(s->s_variant) || !strcmp(s->s_variant, def);
}

channel_t *
channel_variant_channel(const service_t *s)
{
  const idnode_list_mapping_t *ilm;

  if (strempty(s->s_variant))
    return NULL;
  LIST_FOREACH(ilm, &s->s_channels, ilm_in1_link)
    if (channel_variant_default((channel_t *)ilm->ilm_in2))
      return (channel_t *)ilm->ilm_in2;
  return NULL;
}

int
channel_variant_match(const channel_t *ch, const service_t *s, const char *name)
{
  const char *v = channel_variant_of(ch, s);

  return v == NULL || name == NULL || !strcmp(v, name);
}

static int
channel_variant_name_cmp(const void *a, const void *b)
{
  return strcasecmp(*(const char **)a, *(const char **)b);
}

typedef struct variant_names {
  const char **name;
  int          count, size;
} variant_names_t;

static void
variant_names_add(variant_names_t *n, const channel_t *ch)
{
  const idnode_list_mapping_t *ilm;
  const char *s;
  int i;

  if (channel_variant_default(ch) == NULL)
    return;
  CH_SERVICE_FOREACH(ilm, ch) {
    if ((s = service_variant(ilm)) == NULL)
      continue;
    for (i = 0; i < n->count && strcmp(n->name[i], s); i++);
    if (i < n->count)
      continue;
    if (n->count == n->size) {
      n->size += 32;
      n->name = tvh_realloc(n->name, n->size * sizeof(*n->name));
    }
    n->name[n->count++] = s;
  }
}

static htsmsg_t *
variant_names_list(variant_names_t *n)
{
  htsmsg_t *l;
  int i;

  if (n->count == 0)
    return NULL;
  qsort(n->name, n->count, sizeof(*n->name), channel_variant_name_cmp);
  l = htsmsg_create_list();
  for (i = 0; i < n->count; i++)
    htsmsg_add_str(l, NULL, n->name[i]);
  free(n->name);
  return l;
}

htsmsg_t *
channel_variant_names(const channel_t *ch)
{
  variant_names_t n = { NULL, 0, 0 };

  variant_names_add(&n, ch);
  return variant_names_list(&n);
}

htsmsg_t *
channel_variant_enum(const channel_t *ch, const char *lang)
{
  htsmsg_t *l = htsmsg_create_list(), *names;
  htsmsg_field_t *f;
  variant_names_t n = { NULL, 0, 0 };
  const char *s;

  if (ch)
    variant_names_add(&n, ch);
  else
    CHANNEL_FOREACH(ch)
      variant_names_add(&n, ch);
  names = variant_names_list(&n);
  htsmsg_add_msg(l, NULL, htsmsg_create_key_val("", tvh_gettext_lang(lang, N_("Default"))));
  if (names) {
    HTSMSG_FOREACH(f, names)
      if ((s = htsmsg_field_get_str(f)) != NULL)
        htsmsg_add_msg(l, NULL, htsmsg_create_key_val(s, s));
    htsmsg_destroy(names);
  }
  return l;
}

/* The default may be another one now (its setting, the services of the
 * channel or their names changed) */
void
channel_variant_refresh(channel_t *ch)
{
  const char *def = channel_variant_default(ch);
  char *old = ch->ch_variant_active;

  if (strcmp(def ?: "", old ?: "") == 0)
    return;
  ch->ch_variant_active = def ? tvh_strdup(def) : NULL;
  if (def == NULL)
    epg_variant_free(ch);
  else if (old) {
    dvr_variant_default_changed(ch, old);
    epg_variant_default_changed(ch);
  }
  free(old);
}

void
channel_variant_services_changed(channel_t *ch)
{
  channel_variant_refresh(ch);
  dvr_autorec_services_changed(ch);
  htsp_channel_update(ch);
}

const char *
channel_variant_renamed_to
  (const char *name, const char **from, const char **to, int count)
{
  int i;

  if (!strempty(name))
    for (i = 0; i < count; i++)
      if (!strcmp(name, from[i]))
        return to[i];
  return NULL;
}

/* Variants of the channel have other names now, all at once (two may have
 * changed places): what is kept by name follows. Returns 1 if the default,
 * as set, is one of them */
static int
channel_variant_renamed
  (channel_t *ch, const char **from, const char **to, int count)
{
  const char *s;
  int r = 0;

  if (count == 0)
    return 0;
  /* (the same variant is in use: no change of the default) */
  if ((s = channel_variant_renamed_to(ch->ch_variant_active, from, to, count))) {
    free(ch->ch_variant_active);
    ch->ch_variant_active = tvh_strdup(s);
  }
  if ((s = channel_variant_renamed_to(ch->ch_variant, from, to, count))) {
    free(ch->ch_variant);
    ch->ch_variant = tvh_strdup(s);
    r = 1;
  }
  /* They compare names with the default variant, so that one is renamed first. */
  epg_variant_renamed(ch, from, to, count);
  dvr_variant_renamed(ch, from, to, count);
  subscription_variant_renamed(ch, from, to, count);
  return r;
}

/* The name alone; returns the old one, to be freed */
static char *
service_variant_swap(service_t *s, const char *name)
{
  char *old, *new = strempty(name) ? NULL : tvh_strdup(name);

  /* (the source info of a stream reads it with this lock only) */
  tvh_mutex_lock(&s->s_stream_mutex);
  old = s->s_variant;
  s->s_variant = new;
  tvh_mutex_unlock(&s->s_stream_mutex);
  return old;
}

int
service_set_variant(service_t *s, const char *name)
{
  idnode_list_mapping_t *ilm;
  channel_t *ch;
  const char *from, *to;
  char *old;

  if (strcmp(name ?: "", s->s_variant ?: "") == 0)
    return 0;
  old = service_variant_swap(s, name);

  LIST_FOREACH(ilm, &s->s_channels, ilm_in1_link) {
    ch = (channel_t *)ilm->ilm_in2;
    from = old;
    to = s->s_variant;
    /* the last service of this name: the variant has the new one */
    if (from && to && !channel_variant_has_name(ch, from) &&
        channel_variant_renamed(ch, &from, &to, 1))
      idnode_changed(&ch->ch_id);     /* (saves it, refreshes, tells) */
    else
      channel_variant_services_changed(ch);
  }
  free(old);
  return 1;
}

/* **************************************************************************
 * Proposals
 * *************************************************************************/

static int
variant_service_in(const service_t *s, const channel_t *ch)
{
  const idnode_list_mapping_t *ilm;

  LIST_FOREACH(ilm, &s->s_channels, ilm_in1_link)
    if ((channel_t *)ilm->ilm_in2 == ch)
      return 1;
  return 0;
}

#if ENABLE_MPEGTS

typedef struct variant_service {
  mpegts_service_t *s;
  const char       *name;
  int               video, audio;
  int               used;
} variant_service_t;

typedef struct variant_group {
  variant_service_t **svc;
  int                 count;
  mpegts_network_t   *mn;
  char               *name;       /* of the channel */
  char              **variants;   /* of each service */
  int                 sure;       /* the names have a common part */
} variant_group_t;

#define VARIANT_WORDS 16

typedef struct variant_words {
  int         count;
  const char *w[VARIANT_WORDS];
  int         len[VARIANT_WORDS];
} variant_words_t;

static void
variant_split(const char *s, variant_words_t *w)
{
  w->count = 0;
  while (*s && w->count < VARIANT_WORDS) {
    while (*s == ' ') s++;
    if (*s == '\0') break;
    w->w[w->count] = s;
    while (*s && *s != ' ') s++;
    w->len[w->count] = s - w->w[w->count];
    w->count++;
  }
}

static int
variant_word_equal(const variant_words_t *a, int i, const variant_words_t *b, int j)
{
  return a->len[i] == b->len[j] && !strncmp(a->w[i], b->w[j], a->len[i]);
}

static char *
variant_join(const variant_words_t *w, int from, int to, int skip)
{
  char buf[256];
  size_t l = 0;
  int i;

  buf[0] = '\0';
  for (i = from; i < to; i++, skip = 0)
    if (w->len[i] > skip)
      tvh_strlcatf(buf, sizeof(buf), l, "%s%.*s", l ? " " : "",
                   w->len[i] - skip, w->w[i] + skip);
  return tvh_strdup(buf);
}

/* The common part of the names is the channel, the rest the variant: by
 * words from both ends ("WDR HD Köln", "NDR FS HH HD"), and where not even
 * the first word is the same, by its first characters ("ORF2St HD").
 * Returns whether they have a common part; without, each name is its
 * variant and the first one the channel */
static int
variant_names_split
  (const char *const *names, int count, char ***variants, char **common)
{
  variant_words_t *w = tvh_calloc(count, sizeof(*w));
  int i, head, tail, chars = 0, min = VARIANT_WORDS, sure;
  char *a, *b, **v;

  for (i = 0; i < count; i++) {
    variant_split(names[i], &w[i]);
    min = MIN(min, w[i].count);
  }
  for (head = 0; head < min; head++) {
    for (i = 1; i < count && variant_word_equal(&w[0], head, &w[i], head); i++);
    if (i < count) break;
  }
  for (tail = 0; tail < min - head; tail++) {
    for (i = 1; i < count && variant_word_equal(&w[0], w[0].count - 1 - tail,
                                                &w[i], w[i].count - 1 - tail); i++);
    if (i < count) break;
  }
  if (head == 0 && min > tail) {
    for (chars = 0; chars < w[0].len[0]; chars++) {
      for (i = 1; i < count && chars < w[i].len[0] &&
                  w[i].w[0][chars] == w[0].w[0][chars]; i++);
      if (i < count) break;
    }
    /* (not within a UTF-8 character) */
    while (chars > 0 && (w[0].w[0][chars] & 0xc0) == 0x80)
      chars--;
    if (chars < 3)
      chars = 0;
  }

  sure = head > 0 || chars > 0;
  v = tvh_calloc(count, sizeof(char *));
  for (i = 0; i < count; i++) {
    v[i] = variant_join(&w[i], head, w[i].count - tail, chars);
    if (v[i][0] == '\0') {
      free(v[i]);
      v[i] = tvh_strdup(names[i]);
    }
  }
  if (!sure) {
    *common = tvh_strdup(names[0]);
  } else {
    if (head) {
      a = variant_join(&w[0], 0, head, 0);
    } else {
      a = tvh_malloc(chars + 1);
      memcpy(a, w[0].w[0], chars);
      a[chars] = '\0';
    }
    b = variant_join(&w[0], w[0].count - tail, w[0].count, 0);
    *common = tvh_malloc(strlen(a) + strlen(b) + 2);
    sprintf(*common, "%s%s%s", a, a[0] && b[0] ? " " : "", b);
    free(a);
    free(b);
  }
  *variants = v;
  free(w);
  return sure;
}

static void
variant_group_names(variant_group_t *g)
{
  const char **names = tvh_calloc(g->count, sizeof(*names));
  int i;

  for (i = 0; i < g->count; i++)
    names[i] = g->svc[i]->name;
  g->sure = variant_names_split(names, g->count, &g->variants, &g->name);
  free(names);
}

/* What the name of a service has beyond that of the channel: its variant
 * there. NULL: they have nothing in common */
static char *
variant_name_beyond(const char *channel, const char *service)
{
  const char *names[2] = { channel, service };
  char **v, *common, *r = NULL;

  if (strempty(channel))
    return NULL;
  if (variant_names_split(names, 2, &v, &common)) {
    r = v[1];
    v[1] = NULL;
  }
  free(v[0]);
  free(v[1]);
  free(v);
  free(common);
  return r;
}

static void
variant_group_free(variant_group_t *g)
{
  int i;

  for (i = 0; i < g->count; i++) {
    free(g->variants ? g->variants[i] : NULL);
    free(g->svc[i]);
  }
  free(g->variants);
  free(g->svc);
  free(g->name);
}

static int
variant_group_cmp(const void *a, const void *b)
{
  const variant_group_t *ga = a, *gb = b;

  return strcasecmp(ga->name, gb->name);
}

static int
variant_service_cmp(const void *a, const void *b)
{
  const variant_service_t *sa = *(variant_service_t **)a;
  const variant_service_t *sb = *(variant_service_t **)b;
  int r = strcasecmp(sa->name, sb->name);

  return r ?: (int)service_id16(sa->s) - (int)service_id16(sb->s);
}

/* All services of one name are sources of one programme, no variants */
static int
variant_group_one_name(const variant_group_t *g)
{
  int i;

  for (i = 1; i < g->count; i++)
    if (strcmp(g->svc[0]->name, g->svc[i]->name))
      return 0;
  return 1;
}

static int
variant_mux_services(mpegts_mux_t *mm, variant_service_t **res)
{
  mpegts_service_t *s;
  elementary_stream_t *st;
  variant_service_t *a = NULL;
  const char *name;
  int n = 0, size = 0, video, audio;

  LIST_FOREACH(s, &mm->mm_services, s_dvb_mux_link) {
    if (!s->s_is_enabled((service_t *)s, 0) || strempty(s->s_dvb_svcname))
      continue;
    if ((name = service_get_channel_name((service_t *)s)) == NULL)
      continue;
    video = audio = -1;
    tvh_mutex_lock(&s->s_stream_mutex);
    TAILQ_FOREACH(st, &s->s_components.set_all, es_link) {
      if (video < 0 && SCT_ISVIDEO(st->es_type))
        video = st->es_pid;
      else if (audio < 0 && SCT_ISAUDIO(st->es_type))
        audio = st->es_pid;
    }
    tvh_mutex_unlock(&s->s_stream_mutex);
    if (video <= 0)
      continue;
    if (n == size) {
      size = size ? size * 2 : 32;
      a = tvh_realloc(a, size * sizeof(*a));
    }
    a[n].s = s;
    a[n].name = name;
    a[n].video = video;
    a[n].audio = audio;
    a[n++].used = 0;
  }
  *res = a;
  return n;
}

static void
variant_group_add(variant_group_t *g, const variant_service_t *vs)
{
  g->svc = tvh_realloc(g->svc, (g->count + 1) * sizeof(*g->svc));
  g->svc[g->count] = tvh_malloc(sizeof(*vs));
  *g->svc[g->count++] = *vs;
}

/* The groups of a mux; a group whose channel name one of this network has
 * already (from another mux) goes into that one */
static void
variant_mux_groups(mpegts_mux_t *mm, variant_group_t **groups, int *count)
{
  variant_service_t *a;
  variant_group_t g, *o;
  int i, j, n = variant_mux_services(mm, &a);

  for (i = 0; i < n; i++) {
    if (a[i].used)
      continue;
    memset(&g, 0, sizeof(g));
    g.mn = mm->mm_network;
    for (j = i; j < n; j++)
      if (!a[j].used && a[j].video == a[i].video && a[j].audio == a[i].audio) {
        a[j].used = 1;
        variant_group_add(&g, &a[j]);
      }
    if (g.count < 2 || variant_group_one_name(&g)) {
      variant_group_free(&g);
      continue;
    }
    qsort(g.svc, g.count, sizeof(*g.svc), variant_service_cmp);
    variant_group_names(&g);
    for (j = 0; j < *count; j++) {
      o = *groups + j;
      if (o->mn == g.mn && o->sure && g.sure && !strcasecmp(o->name, g.name))
        break;
    }
    if (j < *count) {
      o->svc = tvh_realloc(o->svc, (o->count + g.count) * sizeof(*o->svc));
      memcpy(o->svc + o->count, g.svc, g.count * sizeof(*g.svc));
      o->variants = tvh_realloc(o->variants, (o->count + g.count) * sizeof(char *));
      memcpy(o->variants + o->count, g.variants, g.count * sizeof(char *));
      o->count += g.count;
      free(g.svc);
      free(g.variants);
      free(g.name);
    } else {
      *groups = tvh_realloc(*groups, (*count + 1) * sizeof(g));
      (*groups)[(*count)++] = g;
    }
  }
  free(a);
}

/* The channel to put the services in: the one that most of them have */
static channel_t *
variant_group_channel(const variant_group_t *g, int *services)
{
  const idnode_list_mapping_t *ilm, *ilm2;
  channel_t *ch, *best = NULL;
  int i, j, n, max = 0;

  for (i = 0; i < g->count; i++)
    LIST_FOREACH(ilm, &g->svc[i]->s->s_channels, ilm_in1_link) {
      ch = (channel_t *)ilm->ilm_in2;
      for (j = n = 0; j < g->count; j++)
        LIST_FOREACH(ilm2, &g->svc[j]->s->s_channels, ilm_in1_link)
          if (ilm2->ilm_in2 == ilm->ilm_in2)
            n++;
      if (n > max) {
        max = n;
        best = ch;
      }
    }
  *services = max;
  return best;
}

static htsmsg_t *
variant_service_msg(mpegts_service_t *s, const char *name, const char *variant)
{
  const idnode_list_mapping_t *ilm;
  htsmsg_t *e = htsmsg_create_map(), *cl = htsmsg_create_list(), *c;
  char buf[256], ubuf[UUID_HEX_SIZE];

  htsmsg_add_str(e, "uuid", idnode_uuid_as_str(&s->s_id, ubuf));
  htsmsg_add_str(e, "name", name);
  htsmsg_add_u32(e, "sid", service_id16(s));
  s->s_dvb_mux->mm_display_name(s->s_dvb_mux, buf, sizeof(buf));
  htsmsg_add_str(e, "mux", buf);
  htsmsg_add_str(e, "network", s->s_dvb_mux->mm_network->mn_network_name ?: "");
  htsmsg_add_str(e, "variant", variant);
  LIST_FOREACH(ilm, &s->s_channels, ilm_in1_link) {
    c = htsmsg_create_map();
    htsmsg_add_str(c, "uuid", idnode_uuid_as_str(ilm->ilm_in2, ubuf));
    htsmsg_add_str(c, "name", channel_get_name((channel_t *)ilm->ilm_in2, channel_blank_name));
    htsmsg_add_msg(cl, NULL, c);
  }
  htsmsg_add_msg(e, "channels", cl);
  return e;
}

/* The variants the channel of the group has from other services, which
 * were put there by hand: they are of the group as the channel has it */
static void
variant_group_others(const variant_group_t *g, const channel_t *ch, htsmsg_t *l)
{
  const idnode_list_mapping_t *ilm;
  variant_group_t o;
  variant_service_t vs;
  service_t *s;
  int i;

  memset(&o, 0, sizeof(o));
  memset(&vs, 0, sizeof(vs));
  CH_SERVICE_FOREACH(ilm, ch) {
    s = (service_t *)ilm->ilm_in1;
    if (strempty(s->s_variant) ||
        !idnode_is_instance(&s->s_id, &mpegts_service_class))
      continue;
    for (i = 0; i < g->count && (service_t *)g->svc[i]->s != s; i++);
    if (i < g->count)
      continue;
    vs.s = (mpegts_service_t *)s;
    vs.name = service_get_channel_name(s) ?: "";
    variant_group_add(&o, &vs);
  }
  if (o.count)
    qsort(o.svc, o.count, sizeof(*o.svc), variant_service_cmp);
  for (i = 0; i < o.count; i++)
    htsmsg_add_msg(l, NULL, variant_service_msg(o.svc[i]->s, o.svc[i]->name,
                                                o.svc[i]->s->s_variant));
  variant_group_free(&o);
}

static htsmsg_t *
variant_group_msg(const variant_group_t *g)
{
  mpegts_service_t *s;
  htsmsg_t *m = htsmsg_create_map(), *l = htsmsg_create_list();
  const char *def = NULL, *v;
  channel_t *ch;
  char ubuf[UUID_HEX_SIZE];
  int i, n, named = 0, mapped = 0;

  ch = variant_group_channel(g, &n);
  for (i = 0; i < g->count; i++) {
    s = g->svc[i]->s;
    if (!strempty(s->s_variant))
      named++;
    v = strempty(s->s_variant) ? g->variants[i] : s->s_variant;
    htsmsg_add_msg(l, NULL, variant_service_msg(s, g->svc[i]->name, v));
    if (ch == NULL || !variant_service_in((service_t *)s, ch))
      continue;
    if (def == NULL)
      def = v;
    if (!strempty(s->s_variant))
      mapped++;
  }
  /* (a channel that has but one or two of them is not theirs yet) */
  if (ch && n * 2 > g->count)
    variant_group_others(g, ch, l);
  if (ch && channel_variant_default(ch))
    def = channel_variant_default(ch);
  htsmsg_add_str(m, "name", ch ? channel_get_name(ch, g->name) : g->name);
  htsmsg_add_bool(m, "autoname", ch && ch->ch_autoname);
  /* (some of the services are variants of the channel already; the others may
   * have been left out on purpose) */
  htsmsg_add_bool(m, "has_variants", mapped > 1);
  htsmsg_add_str(m, "common_name", g->name);
  htsmsg_add_str(m, "network", g->mn->mn_network_name ?: "");
  htsmsg_add_bool(m, "sure", g->sure);
  htsmsg_add_bool(m, "done", ch && n == g->count && named == g->count);
  if (ch)
    htsmsg_add_str(m, "channel", idnode_uuid_as_str(&ch->ch_id, ubuf));
  htsmsg_add_str(m, "default", def ?: g->variants[0]);
  htsmsg_add_msg(m, "services", l);
  return m;
}

#endif

htsmsg_t *
channel_variant_proposals(void)
{
  htsmsg_t *l = htsmsg_create_list();
#if ENABLE_MPEGTS
  mpegts_network_t *mn;
  mpegts_mux_t *mm;
  variant_group_t *groups = NULL;
  int i, count = 0;

  lock_assert(&global_lock);
  LIST_FOREACH(mn, &mpegts_network_all, mn_global_link)
    LIST_FOREACH(mm, &mn->mn_muxes, mm_network_link)
      variant_mux_groups(mm, &groups, &count);
  if (count)
    qsort(groups, count, sizeof(*groups), variant_group_cmp);
  for (i = 0; i < count; i++) {
    htsmsg_add_msg(l, NULL, variant_group_msg(&groups[i]));
    variant_group_free(&groups[i]);
  }
  free(groups);
#endif
  return l;
}

#define VARIANT_SERVICES_MAX 50

#if ENABLE_MPEGTS
/* Is the text, which is in lower case, a part of the name? */
static int
variant_name_has(const char *name, const char *lower)
{
  char buf[256];

  strlcpy(buf, name, sizeof(buf));
  return strstr(utf8_lowercase_inplace(buf), lower) != NULL;
}
#endif

htsmsg_t *
channel_variant_services(const char *text, const char *name, int *more)
{
  htsmsg_t *l = htsmsg_create_list();
#if ENABLE_MPEGTS
  mpegts_network_t *mn;
  mpegts_mux_t *mm;
  mpegts_service_t *s;
  variant_group_t g;
  variant_service_t vs;
  char *lower = tvh_strdup(text), *v;
  int i;

  lock_assert(&global_lock);
  memset(&g, 0, sizeof(g));
  memset(&vs, 0, sizeof(vs));
  utf8_lowercase_inplace(lower);
  LIST_FOREACH(mn, &mpegts_network_all, mn_global_link)
    LIST_FOREACH(mm, &mn->mn_muxes, mm_network_link)
      LIST_FOREACH(s, &mm->mm_services, s_dvb_mux_link) {
        if (!s->s_is_enabled((service_t *)s, 0) || strempty(s->s_dvb_svcname))
          continue;
        vs.s = s;
        vs.name = service_get_channel_name((service_t *)s);
        if (vs.name && variant_name_has(vs.name, lower))
          variant_group_add(&g, &vs);
      }
  if (g.count)
    qsort(g.svc, g.count, sizeof(*g.svc), variant_service_cmp);
  for (i = 0; i < g.count && i < VARIANT_SERVICES_MAX; i++) {
    s = g.svc[i]->s;
    v = strempty(s->s_variant) ? variant_name_beyond(name, g.svc[i]->name) : NULL;
    htsmsg_add_msg(l, NULL, variant_service_msg(s, g.svc[i]->name,
                                                v ?: (s->s_variant ?: "")));
    free(v);
  }
  *more = g.count > VARIANT_SERVICES_MAX;
  variant_group_free(&g);
  free(lower);
#else
  *more = 0;
#endif
  return l;
}

/* **************************************************************************
 * Mapping
 * *************************************************************************/

typedef struct variant_apply_service {
  service_t *s;
  char      *old;       /* its name before */
  int        here;      /* it was a service of the channel */
} variant_apply_service_t;

/* A service was taken out of a channel */
typedef struct variant_apply_left {
  channel_t *ch;
  int        svc;       /* which one */
} variant_apply_left_t;

typedef struct variant_apply {
  variant_apply_service_t *svc;
  int                      count;
  variant_apply_left_t    *left;
  int                      left_count;
} variant_apply_t;

/* Take the service out of its other channels; what follows for these is
 * done at the end, when the channel it goes to has it */
static void
variant_take_out(variant_apply_t *a, int svc, channel_t *ch)
{
  service_t *s = a->svc[svc].s;
  idnode_list_mapping_t *ilm, *next;

  for (ilm = LIST_FIRST(&s->s_channels); ilm; ilm = next) {
    next = LIST_NEXT(ilm, ilm_in1_link);
    if ((channel_t *)ilm->ilm_in2 == ch)
      continue;
    a->left = tvh_realloc(a->left, (a->left_count + 1) * sizeof(*a->left));
    a->left[a->left_count].ch = (channel_t *)ilm->ilm_in2;
    a->left[a->left_count++].svc = svc;
    idnode_list_unlink(ilm, s);
  }
}

/* Remove the services that are no longer wanted from the channel. One that no
 * longer exists has left it already. */
static void
variant_apply_remove(const variant_apply_t *a, channel_t *ch, htsmsg_t *list)
{
  idnode_list_mapping_t *ilm;
  htsmsg_field_t *f;
  service_t *s;
  int i;

  if (list == NULL)
    return;
  HTSMSG_FOREACH(f, list) {
    if ((s = service_find_by_uuid(htsmsg_field_get_str(f) ?: "")) == NULL)
      continue;
    for (i = 0; i < a->count && a->svc[i].s != s; i++);
    if (i < a->count)             /* (it is one of the variants) */
      continue;
    LIST_FOREACH(ilm, &s->s_channels, ilm_in1_link)
      if ((channel_t *)ilm->ilm_in2 == ch) {
        idnode_list_unlink(ilm, s);
        idnode_changed(&s->s_id);
        break;
      }
  }
}

/* Has a service of the channel that is not one of these this name? */
static int
variant_apply_name_kept
  (const variant_apply_t *a, const channel_t *ch, const char *name)
{
  const idnode_list_mapping_t *ilm;
  int i;

  CH_SERVICE_FOREACH(ilm, ch) {
    if (strcmp(service_variant(ilm) ?: "", name))
      continue;
    for (i = 0; i < a->count && &a->svc[i].s->s_id != ilm->ilm_in1; i++);
    if (i == a->count)
      return 1;
  }
  return 0;
}

/* Was the service in the channel before? The target channel has all of them by
 * now, while no other channel has gained any. */
static int
variant_apply_was_in
  (const variant_apply_service_t *svc, const channel_t *ch, int target)
{
  return target ? svc->here : variant_service_in(svc->s, ch);
}

/* The variants of the channel whose services all got one other name: that
 * one is its new name. All names are set before, so two that change places
 * are two renames and no state in between. target tells whether this is the
 * channel that the services are assigned to. Returns 1 if the configured
 * default variant was renamed */
static int
variant_apply_renames(variant_apply_t *a, channel_t *ch, int target)
{
  const char **from = tvh_calloc(a->count, sizeof(*from));
  const char **to = tvh_calloc(a->count, sizeof(*to));
  const char *old, *new;
  int i, j, r, n = 0;

  for (i = 0; i < a->count; i++) {
    old = a->svc[i].old;
    new = a->svc[i].s->s_variant;
    if (!variant_apply_was_in(&a->svc[i], ch, target) ||
        old == NULL || new == NULL || !strcmp(old, new) ||
        variant_apply_name_kept(a, ch, old) ||
        channel_variant_renamed_to(old, from, to, n))
      continue;
    for (j = 0; j < a->count; j++)
      if (variant_apply_was_in(&a->svc[j], ch, target) &&
          !strcmp(a->svc[j].old ?: "", old) &&
          strcmp(a->svc[j].s->s_variant ?: "", new))
        break;
    if (j < a->count)             /* (split: no one new name) */
      continue;
    from[n] = old;
    to[n++] = new;
  }
  r = channel_variant_renamed(ch, from, to, n);
  free(from);
  free(to);
  return r;
}

/* Has the channel already been handled for an earlier service that was renamed? */
static int
variant_apply_seen(const variant_apply_t *a, int svc, const channel_t *ch)
{
  int i;

  for (i = 0; i < svc; i++)
    if (strcmp(a->svc[i].old ?: "", a->svc[i].s->s_variant) &&
        variant_service_in(a->svc[i].s, ch))
      return 1;
  return 0;
}

/* The services may belong to other channels as well. Their variants are renamed
 * there, too, together with everything that refers to them by name. Each channel
 * is handled only once, because two names that have been swapped would otherwise
 * be swapped back. */
static void
variant_apply_others(variant_apply_t *a, const channel_t *ch)
{
  idnode_list_mapping_t *ilm;
  channel_t *ch2;
  int i;

  for (i = 0; i < a->count; i++) {
    if (!strcmp(a->svc[i].old ?: "", a->svc[i].s->s_variant))
      continue;
    LIST_FOREACH(ilm, &a->svc[i].s->s_channels, ilm_in1_link) {
      ch2 = (channel_t *)ilm->ilm_in2;
      if (ch2 == ch || variant_apply_seen(a, i, ch2))
        continue;
      if (variant_apply_renames(a, ch2, 0))
        idnode_changed(&ch2->ch_id);    /* (saves and refreshes it) */
      else
        channel_variant_services_changed(ch2);
    }
  }
}

/* The channels the services were taken out of. One left without services
 * can record nothing any more: its timers go to the channel its services
 * went to, for the variant they are there */
static void
variant_apply_left(variant_apply_t *a, channel_t *ch, int remove_empty)
{
  const char **from = tvh_calloc(a->left_count + 1, sizeof(*from));
  const char **to = tvh_calloc(a->left_count + 1, sizeof(*to));
  channel_t *ch2;
  const char *variant, *def;
  int i, j, n;

  for (i = 0; i < a->left_count; i++) {
    if ((ch2 = a->left[i].ch) == NULL)
      continue;
    variant = NULL;
    for (j = i, n = 0; j < a->left_count; j++) {
      if (a->left[j].ch != ch2)
        continue;
      a->left[j].ch = NULL;
      variant = a->svc[a->left[j].svc].s->s_variant;
      if (a->svc[a->left[j].svc].old && variant) {
        from[n] = a->svc[a->left[j].svc].old;
        to[n++] = variant;
      }
    }
    if (LIST_FIRST(&ch2->ch_services) == NULL && ch2 != ch) {
      /* A timer without a variant name recorded the default variant of
       * that channel. ch_variant_active still names it, because the channel
       * has not been refreshed since its services left, so pass the name
       * that variant has now. A channel without variants has no default:
       * all its services count as the same. */
      def = channel_variant_renamed_to(ch2->ch_variant_active, from, to, n);
      dvr_channel_merged(ch2, ch, def ?: variant, from, to, n);
      /* (not while it is recorded from) */
      if (remove_empty && !dvr_channel_in_use(ch2)) {
        channel_delete(ch2, 1);
        continue;
      }
    }
    idnode_changed(&ch2->ch_id);
  }
  free(from);
  free(to);
}

static void
variant_apply_free(variant_apply_t *a)
{
  int i;

  for (i = 0; i < a->count; i++)
    free(a->svc[i].old);
  free(a->svc);
  free(a->left);
}

channel_t *
channel_variant_apply(htsmsg_t *conf)
{
  htsmsg_t *services = htsmsg_get_list(conf, "services"), *m;
  const char *uuid = htsmsg_get_str(conf, "channel");
  const char *name = htsmsg_get_str(conf, "name");
  const char *def = htsmsg_get_str(conf, "default");
  const int move = htsmsg_get_bool_or_default(conf, "move", 1);
  const int remove_empty = htsmsg_get_bool_or_default(conf, "remove_empty", 0);
  htsmsg_field_t *f;
  channel_t *ch = NULL;
  service_t *s;
  variant_apply_t a = { NULL, 0, NULL, 0 };
  int i, first = -1;

  lock_assert(&global_lock);

  if (services == NULL)
    return NULL;
  /* all or nothing: a service that is gone, or no name for it */
  HTSMSG_FOREACH(f, services) {
    if ((m = htsmsg_get_map_by_field(f)) == NULL ||
        (s = service_find_by_uuid(htsmsg_get_str(m, "uuid") ?: "")) == NULL ||
        strempty(htsmsg_get_str(m, "variant")))
      return NULL;
    a.count++;
  }
  if (a.count == 0)
    return NULL;
  if (!strempty(uuid) && (ch = channel_find_by_uuid(uuid)) == NULL)
    return NULL;

  /* The names first, then the services, then what follows from both, once:
   * the states in between mean nothing (two services of one name for a
   * moment are no variants) */
  a.svc = tvh_calloc(a.count, sizeof(*a.svc));
  i = 0;
  HTSMSG_FOREACH(f, services) {
    m = htsmsg_get_map_by_field(f);
    name = htsmsg_get_str(m, "variant");
    s = a.svc[i].s = service_find_by_uuid(htsmsg_get_str(m, "uuid"));
    a.svc[i].here = ch && variant_service_in(s, ch);
    if (strcmp(s->s_variant ?: "", name))
      a.svc[i].old = service_variant_swap(s, name);
    else
      a.svc[i].old = tvh_strdup(name);
    if (first < 0 || !strcmp(name, def ?: ""))
      first = i;
    i++;
  }
  name = htsmsg_get_str(conf, "name");

  if (ch == NULL) {
    if (move)
      variant_take_out(&a, first, NULL);
    /* as the mapper makes it, with its tags */
    if (LIST_FIRST(&a.svc[first].s->s_channels) == NULL)
      ch = service_mapper_process(&service_mapper_conf.d, a.svc[first].s, NULL);
    if (ch == NULL)
      ch = channel_create(NULL, NULL, NULL);
  }
  if (ch == NULL) {
    variant_apply_free(&a);
    return NULL;
  }

  if (!strempty(name) && strcmp(name, channel_get_name(ch, ""))) {
    channel_set_name(ch, name);
    ch->ch_autoname = 0;
  }
  /* (they leave before the others are renamed, because the name of a variant
   * that is gone must not keep another one from getting it) */
  variant_apply_remove(&a, ch, htsmsg_get_list(conf, "remove"));
  for (i = 0; i < a.count; i++) {
    s = a.svc[i].s;
    if (move)
      variant_take_out(&a, i, ch);
    service_mapper_link(s, ch, ch);
    idnode_changed(&s->s_id);
  }
  variant_apply_renames(&a, ch, 1);
  /* (after the renames: this is the name the default has now) */
  if (!strempty(def) && strcmp(def, ch->ch_variant ?: "")) {
    free(ch->ch_variant);
    ch->ch_variant = tvh_strdup(def);
  }
  variant_apply_left(&a, ch, remove_empty);
  variant_apply_others(&a, ch);
  variant_apply_free(&a);
  /* (refreshes, saves and tells the clients) */
  idnode_changed(&ch->ch_id);
  return ch;
}
