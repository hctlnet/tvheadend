/*
 *  tvheadend, EPG of the regional variants of a channel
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
#include "epg.h"
#include "epggrab.h"
#include "epg_variants.h"
#include "htsp_server.h"
#include "dvr/dvr.h"

/* The sections of a schedule come within seconds: the clients are told of
 * a change of the list this long after its first event */
#define EPG_VARIANT_NOTIFY_DELAY 10

typedef RB_HEAD(epg_variant_tree, epg_variant_event) epg_variant_tree_t;

typedef struct epg_variant {
  LIST_ENTRY(epg_variant) link;
  char             *name;
  epggrab_module_t *mod;        /* the module its last event came from */
  epg_variant_tree_t events;    /* by start, none overlaps another */
} epg_variant_t;

/* All of it for one channel (ch_epg_variants): there from the first event
 * stored until the channel has no variants any more */
struct epg_variants {
  LIST_HEAD(, epg_variant) list;
  gtimer_t  timer;              /* tells the clients of a change */
  int       timer_armed;
  uint32_t  hash;               /* of the events that differ, as told */
  time_t    updated;            /* when these became others */
};

/* **************************************************************************
 * Store
 * *************************************************************************/

static int
epg_variant_event_cmp(const epg_variant_event_t *a, const epg_variant_event_t *b)
{
  return a->start < b->start ? -1 : a->start > b->start;
}

static void
epg_variant_event_destroy(epg_variant_t *v, epg_variant_event_t *ev)
{
  RB_REMOVE(&v->events, ev, link);
  lang_str_destroy(ev->title);
  lang_str_destroy(ev->subtitle);
  lang_str_destroy(ev->summary);
  lang_str_destroy(ev->description);
  free(ev);
}

static epg_variant_t *
epg_variant_first(const channel_t *ch)
{
  return ch->ch_epg_variants ? LIST_FIRST(&ch->ch_epg_variants->list) : NULL;
}

#define EPG_VARIANT_FOREACH(v, ch) \
  for (v = epg_variant_first(ch); v; v = LIST_NEXT(v, link))

static epg_variant_t *
epg_variant_find(channel_t *ch, const char *name, int create)
{
  epg_variant_t *v;

  if (strempty(name))
    return NULL;
  EPG_VARIANT_FOREACH(v, ch)
    if (!strcmp(v->name, name))
      return v;
  if (!create)
    return NULL;
  if (ch->ch_epg_variants == NULL)
    ch->ch_epg_variants = tvh_calloc(1, sizeof(*ch->ch_epg_variants));
  v = tvh_calloc(1, sizeof(*v));
  v->name = tvh_strdup(name);
  RB_INIT(&v->events);
  LIST_INSERT_HEAD(&ch->ch_epg_variants->list, v, link);
  return v;
}

static void
epg_variant_destroy(epg_variant_t *v)
{
  epg_variant_event_t *ev;

  while ((ev = RB_FIRST(&v->events)) != NULL)
    epg_variant_event_destroy(v, ev);
  LIST_REMOVE(v, link);
  free(v->name);
  free(v);
}

void
epg_variant_free(channel_t *ch)
{
  epg_variant_t *v;

  if (ch->ch_epg_variants == NULL)
    return;
  while ((v = epg_variant_first(ch)) != NULL)
    epg_variant_destroy(v);
  gtimer_disarm(&ch->ch_epg_variants->timer);
  free(ch->ch_epg_variants);
  ch->ch_epg_variants = NULL;
}

time_t
epg_variant_updated(const channel_t *ch)
{
  return ch->ch_epg_variants ? ch->ch_epg_variants->updated : 0;
}

/* What was sent at this time before is gone */
static void
epg_variant_remove_overlap(epg_variant_t *v, epg_variant_event_t *ev)
{
  epg_variant_event_t *o;

  while ((o = RB_PREV(ev, link)) != NULL && o->stop > ev->start)
    epg_variant_event_destroy(v, o);
  while ((o = RB_NEXT(ev, link)) != NULL && o->start < ev->stop)
    epg_variant_event_destroy(v, o);
}

/* What another module of no lower priority sent for this time stays, as in
 * the schedule (_epg_object_set_grabber) */
static int
epg_variant_outranked
  (epg_variant_t *v, const epggrab_module_t *mod, const epg_variant_event_t *src)
{
  epg_variant_event_t skel, *o;

  skel.start = src->start;
  if ((o = RB_FIND_LE(&v->events, &skel, link, epg_variant_event_cmp)) == NULL)
    o = RB_FIRST(&v->events);
  for (; o && o->start < src->stop; o = RB_NEXT(o, link))
    if (o->stop > src->start && o->mod && o->mod != mod &&
        o->mod->priority >= mod->priority)
      return 1;
  return 0;
}

static void epg_variant_notify_cb(void *aux);

void
epg_variant_event_store
  (channel_t *ch, const char *variant, epggrab_module_t *mod,
   const epg_variant_event_t *src)
{
  epg_variant_t *v;
  epg_variant_event_t *ev, *old;
  int changed = 0, full;

  lock_assert(&global_lock);

  /* (what is over is of no use, as in the schedule) */
  if (src->stop <= src->start || src->stop <= gclk() || src->title == NULL ||
      epg_channel_ignore_broadcast(ch, src->start))
    return;

  v = epg_variant_find(ch, variant, 1);
  if (mod) {
    if (epg_variant_outranked(v, mod, src))
      return;
    v->mod = mod;
  }

  ev = tvh_calloc(1, sizeof(*ev));
  ev->start = src->start;
  if ((old = RB_INSERT_SORTED(&v->events, ev, link, epg_variant_event_cmp))) {
    free(ev);
    ev = old;
  } else {
    changed = 1;
    /* A full schedule keeps the earlier programmes, like that of a channel. */
    if (v->events.entries > EPG_MAX_BROADCASTS) {
      epg_channel_warn_full(ch);
      old = RB_LAST(&v->events);
      full = old == ev;
      epg_variant_event_destroy(v, old);
      if (full)
        return;
    }
  }
  if (ev->stop != src->stop) {
    ev->stop = src->stop;
    changed = 1;
  }
  if (ev->genre != src->genre || ev->age_rating != src->age_rating) {
    ev->genre = src->genre;
    ev->age_rating = src->age_rating;
    changed = 1;
  }
  /* (a timer that follows this event has to know its new ID) */
  if (ev->eid != src->eid) {
    ev->eid = src->eid;
    changed = 1;
  }
  ev->mod = mod;
  changed |= lang_str_set2(&ev->title, src->title);
#define SET(f) \
  if (src->f) { \
    changed |= lang_str_set2(&ev->f, src->f); \
  } else if (ev->f) { \
    lang_str_destroy(ev->f); \
    ev->f = NULL; \
    changed = 1; \
  }
  SET(subtitle)
  SET(summary)
  SET(description)
#undef SET
  if (!changed)
    return;

  epg_variant_remove_overlap(v, ev);
  if (strcmp(variant, channel_variant_default(ch) ?: ""))
    dvr_variant_event_updated(ch, variant, ev);
  epg_variant_settle(ch);
}

void
epg_variant_settle(channel_t *ch)
{
  struct epg_variants *evs = ch->ch_epg_variants;

  if (evs == NULL || evs->timer_armed)
    return;
  evs->timer_armed = 1;
  gtimer_arm_rel(&evs->timer, epg_variant_notify_cb, ch, EPG_VARIANT_NOTIFY_DELAY);
}

const epg_variant_event_t *
epg_variant_event_find(channel_t *ch, const char *variant, time_t start)
{
  epg_variant_t *v = epg_variant_find(ch, variant, 0);
  epg_variant_event_t skel;

  if (v == NULL)
    return NULL;
  skel.start = start;
  return RB_FIND(&v->events, &skel, link, epg_variant_event_cmp);
}

int
epg_variant_has_events
  (channel_t *ch, const char *variant, time_t start, time_t stop)
{
  epg_variant_t *v = epg_variant_find(ch, variant, 0);
  const epg_variant_event_t *ev;

  if (v == NULL)
    return 0;
  RB_FOREACH(ev, &v->events, link) {
    if (ev->start >= stop)
      break;
    if (ev->stop > start)
      return 1;
  }
  return 0;
}

const epg_variant_event_t *
epg_variant_event_match
  (channel_t *ch, const char *variant, uint16_t eid, const lang_str_t *title,
   time_t start, time_t stop, time_t window, const epg_variant_event_t *latest)
{
  epg_variant_t *v = epg_variant_find(ch, variant, 0);
  const epg_variant_event_t *ev, *best = NULL;
  const lang_str_ele_t *t;
  const char *s;
  const time_t len = stop - start;
  time_t part, most = 0;

  if (v == NULL)
    return NULL;
  if (eid) {
    /* An event that was moved may still be in the list at its old time as
     * well. The event that was stored last is the current one. If that is
     * not known, the event nearest to the given start is chosen. */
    if (latest && latest->eid == eid &&
        llabs((int64_t)latest->start - start) <= window)
      return latest;
    RB_FOREACH(ev, &v->events, link)
      if (ev->eid == eid && llabs((int64_t)ev->start - start) <= window &&
          (best == NULL || llabs((int64_t)ev->start - start) <
                           llabs((int64_t)best->start - start)))
        best = ev;
    if (best)
      return best;
  }
  /* Match by title only among the events that overlap the given time,
   * because the same title may be shown again at another time. */
  RB_FOREACH(ev, &v->events, link) {
    if (ev->stop <= start)
      continue;
    if (ev->start >= stop)
      break;
    if (llabs((int64_t)ev->start - start) > window ||
        labs((long)(ev->stop - ev->start - len)) > len / 5)
      continue;
    t = ev->title ? RB_FIRST(ev->title) : NULL;
    s = t ? lang_str_get(title, t->lang) : NULL;
    if (s == NULL || strcasecmp(s, t->str))
      continue;
    part = MIN(ev->stop, stop) - MAX(ev->start, start);
    if (part > most) {
      most = part;
      best = ev;
    }
  }
  return best;
}

static void
epg_variant_dvr_conf_text(htsmsg_t *conf, const char *name, lang_str_t *text)
{
  if (text && !htsmsg_field_find(conf, name))
    lang_str_serialize(text, conf, name);
}

void
epg_variant_dvr_conf(channel_t *ch, htsmsg_t *conf)
{
  const char *variant = htsmsg_get_str(conf, "variant");
  const epg_variant_event_t *ev;
  int64_t start, stop;
  uint32_t eid;

  if (ch == NULL || strempty(variant) ||
      htsmsg_get_s64(conf, "start", &start) || htsmsg_get_s64(conf, "stop", &stop))
    return;
  ev = epg_variant_event_find(ch, variant, start);
  if (ev == NULL || ev->stop != stop)
    return;
  if (!htsmsg_field_find(conf, "dvb_eid"))
    htsmsg_add_u32(conf, "dvb_eid", ev->eid);
  else if (htsmsg_get_u32(conf, "dvb_eid", &eid) || eid != ev->eid)
    return;                     /* (the client means another event) */
  epg_variant_dvr_conf_text(conf, "title", ev->title);
  epg_variant_dvr_conf_text(conf, "subtitle", ev->subtitle);
  epg_variant_dvr_conf_text(conf, "summary", ev->summary);
  epg_variant_dvr_conf_text(conf, "description", ev->description ?: ev->summary);
  if (ev->genre && !htsmsg_field_find(conf, "content_type"))
    htsmsg_add_u32(conf, "content_type", ev->genre / 16);
  if (ev->age_rating && !htsmsg_field_find(conf, "age_rating"))
    htsmsg_add_u32(conf, "age_rating", ev->age_rating);
}

/* **************************************************************************
 * What differs
 * *************************************************************************/

/* Event IDs say nothing here: a broadcaster may give the same programme
 * another ID in each variant, and another programme the same. The end time
 * is compared as well, because a variant may show the same programme for
 * longer */
static int
epg_variant_event_equal(const epg_variant_event_t *a, const epg_variant_event_t *b)
{
  return a->stop == b->stop &&
         lang_str_compare(a->title, b->title) == 0 &&
         lang_str_compare(a->subtitle, b->subtitle) == 0 &&
         lang_str_compare(a->summary, b->summary) == 0 &&
         lang_str_compare(a->description, b->description) == 0;
}

typedef struct epg_variant_ref {
  const epg_variant_t       *v;
  const epg_variant_event_t *ev;
} epg_variant_ref_t;

static int
epg_variant_ref_cmp(const void *a, const void *b)
{
  const epg_variant_ref_t *ra = a, *rb = b;

  if (ra->ev->start != rb->ev->start)
    return ra->ev->start < rb->ev->start ? -1 : 1;
  return strcmp(ra->v->name, rb->v->name);
}

/* The events of the variants of the channel that the default does not have.
 * Where nothing of the default was received (yet), nothing is known to
 * differ */
static epg_variant_ref_t *
epg_variant_diff(channel_t *ch, int *count)
{
  const char *def = channel_variant_default(ch);
  epg_variant_t *v, *d = def ? epg_variant_find(ch, def, 0) : NULL;
  const epg_variant_event_t *first, *last, *same;
  epg_variant_event_t *ev;
  epg_variant_ref_t *r = NULL;
  const time_t now = gclk();
  int n = 0, size = 0;

  *count = 0;
  if (d == NULL || (first = RB_FIRST(&d->events)) == NULL)
    return NULL;
  last = RB_LAST(&d->events);

  EPG_VARIANT_FOREACH(v, ch) {
    /* (no service has this name any more: its list runs out) */
    if (v == d || !channel_variant_has_name(ch, v->name))
      continue;
    RB_FOREACH(ev, &v->events, link) {
      if (ev->stop <= now || ev->stop <= first->start)
        continue;
      if (ev->start >= last->stop)
        break;
      same = RB_FIND(&d->events, ev, link, epg_variant_event_cmp);
      if (same && epg_variant_event_equal(ev, same))
        continue;
      if (n == size) {
        size = size ? size * 2 : 64;
        r = tvh_realloc(r, size * sizeof(*r));
      }
      r[n].v = v;
      r[n++].ev = ev;
    }
  }
  if (n)
    qsort(r, n, sizeof(*r), epg_variant_ref_cmp);
  *count = n;
  return r;
}

/* what a variant shows at this time */
static const epg_variant_event_t *
epg_variant_at(channel_t *ch, const char *variant, time_t at)
{
  epg_variant_t *v = variant ? epg_variant_find(ch, variant, 0) : NULL;
  const epg_variant_event_t *ev;

  if (v)
    RB_FOREACH(ev, &v->events, link) {
      if (ev->start > at)
        break;
      if (ev->stop > at)
        return ev;
    }
  return NULL;
}

int
epg_variant_replaced(channel_t *ch, const char *variant, time_t at)
{
  const epg_variant_event_t *a = epg_variant_at(ch, variant, at);
  const epg_variant_event_t *b = epg_variant_at(ch, channel_variant_default(ch), at);

  return a && b && a != b &&
         (a->start != b->start || !epg_variant_event_equal(a, b));
}

int
epg_variant_shared(channel_t *ch, time_t start, time_t stop)
{
  const char *def = channel_variant_default(ch), *name;
  epg_variant_t *d = def ? epg_variant_find(ch, def, 0) : NULL, *v;
  epg_variant_event_t *ev, *o;
  htsmsg_t *names;
  htsmsg_field_t *f;
  time_t at = start;
  int r = 1;

  if (d == NULL)
    return 0;
  /* the default one tells of all this time */
  RB_FOREACH(ev, &d->events, link) {
    if (ev->stop <= start)
      continue;
    if (ev->start > at)
      break;
    if ((at = ev->stop) >= stop)
      break;
  }
  if (at < stop)
    return 0;
  /* and each other one has the same events */
  names = channel_variant_names(ch);
  HTSMSG_FOREACH(f, names) {
    name = htsmsg_field_get_str(f);
    if (name == NULL || !strcmp(name, def))
      continue;
    if ((v = epg_variant_find(ch, name, 0)) == NULL) {
      r = 0;
      break;
    }
    RB_FOREACH(ev, &d->events, link) {
      if (ev->stop <= start)
        continue;
      if (ev->start >= stop)
        break;
      o = RB_FIND(&v->events, ev, link, epg_variant_event_cmp);
      if (o == NULL || o->stop != ev->stop || !epg_variant_event_equal(ev, o)) {
        r = 0;
        break;
      }
    }
    if (!r)
      break;
  }
  htsmsg_destroy(names);
  return r;
}

void
epg_variant_foreach
  (channel_t *ch,
   void (*cb)(channel_t *ch, const char *variant,
              const epg_variant_event_t *ev, void *aux), void *aux)
{
  int i, count;
  epg_variant_ref_t *r = epg_variant_diff(ch, &count);

  for (i = 0; i < count; i++)
    cb(ch, r[i].v->name, r[i].ev, aux);
  free(r);
}

void
epg_variant_events
  (channel_t *ch, const char *lang, htsmsg_t *l,
   void (*add_channel)(channel_t *ch, htsmsg_t *m))
{
  epg_variant_ref_t *r;
  const epg_variant_event_t *ev;
  htsmsg_t *m;
  int i, count;

  lock_assert(&global_lock);

  r = epg_variant_diff(ch, &count);
  for (i = 0; i < count; i++) {
    ev = r[i].ev;
    m = htsmsg_create_map();
    if (add_channel)
      add_channel(ch, m);
    htsmsg_add_str(m, "variant", r[i].v->name);
    htsmsg_add_s64(m, "start", ev->start);
    htsmsg_add_s64(m, "stop", ev->stop);
    htsmsg_add_str2(m, "title", lang_str_get(ev->title, lang));
    htsmsg_add_str2(m, "subtitle", lang_str_get(ev->subtitle, lang));
    htsmsg_add_str2(m, "summary", lang_str_get(ev->summary, lang));
    htsmsg_add_str2(m, "description", lang_str_get(ev->description, lang));
    if (ev->genre)
      htsmsg_add_u32(m, "contentType", ev->genre);
    if (ev->age_rating)
      htsmsg_add_u32(m, "ageRating", ev->age_rating);
    htsmsg_add_msg(l, NULL, m);
  }
  free(r);
}

static uint32_t
epg_variant_hash(uint32_t h, const void *data, size_t len)
{
  const uint8_t *p = data;

  while (len--)
    h = (h ^ *p++) * 16777619;  /* FNV-1a */
  return h;
}

static uint32_t
epg_variant_hash_str(uint32_t h, const lang_str_t *s)
{
  lang_str_ele_t *e;

  if (s)
    RB_FOREACH(e, s, link)
      h = epg_variant_hash(h, e->str, strlen(e->str));
  return h;
}

/* The list is another one: its clients get the channel again, with the time
 * of the change */
static void
epg_variant_autorec
  (channel_t *ch, const char *variant, const epg_variant_event_t *ev, void *aux)
{
  dvr_autorec_check_variant_event(ch, variant, ev);
}

static void
epg_variant_notify(channel_t *ch)
{
  struct epg_variants *evs = ch->ch_epg_variants;
  epg_variant_ref_t *r;
  const epg_variant_event_t *ev;
  int i, count;
  uint32_t h = 2166136261U;

  r = epg_variant_diff(ch, &count);
  for (i = 0; i < count; i++) {
    ev = r[i].ev;
    h = epg_variant_hash(h, r[i].v->name, strlen(r[i].v->name));
    h = epg_variant_hash(h, &ev->start, sizeof(ev->start));
    h = epg_variant_hash(h, &ev->stop, sizeof(ev->stop));
    h = epg_variant_hash_str(h, ev->title);
    h = epg_variant_hash_str(h, ev->subtitle);
    h = epg_variant_hash_str(h, ev->summary);
    h = epg_variant_hash_str(h, ev->description);
  }
  free(r);
  if (count == 0)
    h = 0;
  if (evs == NULL || h == evs->hash)
    return;
  evs->hash = h;
  evs->updated = MAX(gclk(), evs->updated + 1);
  tvhdebug(LS_EPG, "%s: %d events differ between its variants",
           channel_get_name(ch, channel_blank_name), count);
  htsp_channel_update(ch);
  epg_variant_foreach(ch, epg_variant_autorec, NULL);
}

static void
epg_variant_notify_cb(void *aux)
{
  channel_t *ch = aux;
  epg_variant_t *v;
  epg_variant_event_t *ev;

  ch->ch_epg_variants->timer_armed = 0;
  EPG_VARIANT_FOREACH(v, ch)
    while ((ev = RB_FIRST(&v->events)) != NULL && ev->stop <= gclk())
      epg_variant_event_destroy(v, ev);
  dvr_variant_check(ch);
  epg_variant_notify(ch);
}

/* **************************************************************************
 * Changes of the channel
 * *************************************************************************/

/* (epg_genre_list_destroy() frees the list head too, this one is local) */
static void
epg_variant_genre_clear(epg_genre_list_t *l)
{
  epg_genre_t *g;

  while ((g = LIST_FIRST(l)) != NULL) {
    LIST_REMOVE(g, link);
    free(g);
  }
}

static int
epg_variant_broadcast_cmp(const epg_broadcast_t *a, const epg_broadcast_t *b)
{
  return a->start < b->start ? -1 : a->start > b->start;
}

/* Returns the event of the schedule that is the same except for its ID, if any */
static epg_broadcast_t *
epg_variant_in_schedule(channel_t *ch, const epg_variant_event_t *ev)
{
  epg_broadcast_t skel, *ebc;

  skel.start = ev->start;
  ebc = RB_FIND(&ch->ch_epg_schedule, &skel, sched_link, epg_variant_broadcast_cmp);
  if (ebc && ebc->stop == ev->stop &&
      lang_str_compare(ebc->title, ev->title) == 0 &&
      lang_str_compare(ebc->subtitle, ev->subtitle) == 0 &&
      lang_str_compare(ebc->summary, ev->summary) == 0 &&
      lang_str_compare(ebc->description, ev->description) == 0)
    return ebc;
  return NULL;
}

/* An event of the variant into the schedule of the channel, as the EIT
 * module does it. An event that the schedule already has only gets the ID of this
 * variant: the schedule knows more about it than this list (episode, series link,
 * HD, ...), and writing it again would clear all that */
static int
epg_variant_to_schedule
  (channel_t *ch, epggrab_module_t *mod, const epg_variant_event_t *ev)
{
  epg_broadcast_t *ebc;
  epg_genre_list_t genre;
  epg_changes_t changes = 0;
  int save = 0;

  if ((ebc = epg_variant_in_schedule(ch, ev)) != NULL)
    return ev->eid ? epg_broadcast_set_dvb_eid(ebc, ev->eid, &changes) : 0;
  ebc = epg_broadcast_find_by_time(ch, mod, ev->start, ev->stop, 1,
                                   &save, &changes);
  if (ebc == NULL)            /* a grabber of higher priority was there */
    return save;
  save |= epg_broadcast_set_dvb_eid(ebc, ev->eid, &changes);
  save |= epg_broadcast_set_title(ebc, ev->title, &changes);
  if (ev->subtitle)
    save |= epg_broadcast_set_subtitle(ebc, ev->subtitle, &changes);
  if (ev->summary)
    save |= epg_broadcast_set_summary(ebc, ev->summary, &changes);
  if (ev->description)
    save |= epg_broadcast_set_description(ebc, ev->description, &changes);
  if (ev->genre) {
    LIST_INIT(&genre);
    epg_genre_list_add_by_eit(&genre, ev->genre);
    save |= epg_broadcast_set_genre(ebc, &genre, &changes);
    epg_variant_genre_clear(&genre);
  }
  if (ev->age_rating)
    save |= epg_broadcast_set_age_rating(ebc, ev->age_rating, &changes);
  save |= epg_broadcast_change_finish(ebc, changes, 0);
  return save;
}

void
epg_variant_default_changed(channel_t *ch)
{
  const char *def = channel_variant_default(ch);
  epg_variant_t *v = def ? epg_variant_find(ch, def, 0) : NULL;
  epg_variant_event_t *ev, *first, *last;
  epg_broadcast_t *ebc, *next;
  int save = 0;

  if (v == NULL || v->mod == NULL || ch->ch_epg_parent ||
      (first = RB_FIRST(&v->events)) == NULL)
    return;
  last = RB_LAST(&v->events);

  /* First what only the old default has: beside it an event that overlaps it
   * would be cut, or dropped (epg_cut_window) */
  for (ebc = RB_FIRST(&ch->ch_epg_schedule); ebc; ebc = next) {
    next = RB_NEXT(ebc, sched_link);
    if (ebc->grabber == v->mod && ebc->stop > first->start &&
        ebc->start < last->stop &&
        epg_variant_event_find(ch, def, ebc->start) == NULL) {
      epg_channel_remove_broadcast(ch, ebc);
      save = 1;
    }
  }
  RB_FOREACH(ev, &v->events, link)
    if (ev->stop > gclk())
      save |= epg_variant_to_schedule(ch, ev->mod ?: v->mod, ev);
  if (save)
    epg_updated();
  epg_variant_notify(ch);
}

void
epg_variant_renamed
  (channel_t *ch, const char **from, const char **to, int count)
{
  epg_variant_t **v = tvh_calloc(count + 1, sizeof(*v)), *o;
  int i, j;

  /* (all found by their old names first: two may change places) */
  for (i = 0; i < count; i++)
    v[i] = epg_variant_find(ch, from[i], 0);
  for (i = 0; i < count; i++) {
    if (v[i] == NULL)
      continue;
    /* Look for a list that already has the new name: the list of a
     * variant that was given this name earlier in this call, or the list
     * of a variant that keeps its name. A list that is still waiting for
     * its own new name does not count. */
    for (j = 0; j < i && (v[j] == NULL || strcmp(to[j], to[i])); j++);
    o = j < i ? v[j] : NULL;
    if (o == NULL)
      EPG_VARIANT_FOREACH(o, ch) {
        if (o == v[i] || strcmp(o->name, to[i]))
          continue;
        for (j = 0; j < count && v[j] != o; j++);
        if (j == count)
          break;
      }
    if (o) {
      /* The variant joins that one, whose list is kept. */
      epg_variant_destroy(v[i]);
      v[i] = NULL;
      continue;
    }
    free(v[i]->name);
    v[i]->name = tvh_strdup(to[i]);
  }
  free(v);
  epg_variant_settle(ch);       /* (notifies the clients) */
}

/* **************************************************************************
 * EPG database
 * *************************************************************************/

int
epg_variant_serialize
  (channel_t *ch, int (*writer)(void *aux, htsmsg_t *m), void *aux)
{
  epg_variant_t *v;
  epg_variant_event_t *ev;
  htsmsg_t *m;
  char ubuf[UUID_HEX_SIZE];

  EPG_VARIANT_FOREACH(v, ch)
    RB_FOREACH(ev, &v->events, link) {
      if (ev->stop <= gclk())
        continue;
      m = htsmsg_create_map();
      htsmsg_add_str(m, "ch", idnode_uuid_as_str(&ch->ch_id, ubuf));
      htsmsg_add_str(m, "variant", v->name);
      if (ev->mod)
        htsmsg_add_str(m, "grabber", ev->mod->id);
      htsmsg_add_s64(m, "start", ev->start);
      htsmsg_add_s64(m, "stop", ev->stop);
      htsmsg_add_u32(m, "eid", ev->eid);
      htsmsg_add_u32(m, "genre", ev->genre);
      htsmsg_add_u32(m, "age", ev->age_rating);
      lang_str_serialize(ev->title, m, "tit");
      lang_str_serialize(ev->subtitle, m, "sti");
      lang_str_serialize(ev->summary, m, "sum");
      lang_str_serialize(ev->description, m, "des");
      if (writer(aux, m))
        return 1;
    }
  return 0;
}

int
epg_variant_deserialize(htsmsg_t *m)
{
  const char *s = htsmsg_get_str(m, "ch");
  const char *variant = htsmsg_get_str(m, "variant");
  channel_t *ch = s ? channel_find_by_uuid(s) : NULL;
  epg_variant_event_t ev;
  int64_t start, stop;

  if (ch == NULL || strempty(variant) ||
      htsmsg_get_s64(m, "start", &start) || htsmsg_get_s64(m, "stop", &stop) ||
      stop <= gclk() || channel_variant_default(ch) == NULL)
    return 0;
  memset(&ev, 0, sizeof(ev));
  ev.start       = start;
  ev.stop        = stop;
  ev.eid         = htsmsg_get_u32_or_default(m, "eid", 0);
  ev.genre       = htsmsg_get_u32_or_default(m, "genre", 0);
  ev.age_rating  = htsmsg_get_u32_or_default(m, "age", 0);
  ev.title       = lang_str_deserialize(m, "tit");
  ev.subtitle    = lang_str_deserialize(m, "sti");
  ev.summary     = lang_str_deserialize(m, "sum");
  ev.description = lang_str_deserialize(m, "des");
  s = htsmsg_get_str(m, "grabber");
  epg_variant_event_store(ch, variant, s ? epggrab_module_find_by_id(s) : NULL, &ev);
  lang_str_destroy(ev.title);
  lang_str_destroy(ev.subtitle);
  lang_str_destroy(ev.summary);
  lang_str_destroy(ev.description);
  return 1;
}
