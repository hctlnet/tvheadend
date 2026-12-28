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

#ifndef __TVH_EPG_VARIANTS_H__
#define __TVH_EPG_VARIANTS_H__

#include "htsmsg.h"
#include "lang_str.h"
#include "redblack.h"

struct channel;
struct epggrab_module;

/*
 * The schedule of a channel is that of its default variant. What the
 * services of each variant send is kept beside it, the default too: with
 * that, what differs is known whichever variant is the default, and a new
 * default has its schedule at once.
 */
typedef struct epg_variant_event {
  RB_ENTRY(epg_variant_event) link;
  time_t      start;
  time_t      stop;
  uint16_t    eid;
  uint8_t     genre;        /* EIT code of the first genre, 0 = none */
  uint8_t     age_rating;
  lang_str_t *title;
  lang_str_t *subtitle;
  lang_str_t *summary;
  lang_str_t *description;
  struct epggrab_module *mod; /* where it came from (set when stored) */
} epg_variant_event_t;

/* All need the global_lock */

/* An event of a variant: the fields of ev are copied */
void epg_variant_event_store
  (struct channel *ch, const char *variant, struct epggrab_module *mod,
   const epg_variant_event_t *ev);

/* The event a variant has at this start time, NULL: none */
const epg_variant_event_t *epg_variant_event_find
  (struct channel *ch, const char *variant, time_t start);

/* Returns whether the variant has events of its own that overlap the time
 * from start to stop. Without such events, nothing is known about what the
 * variant shows then. */
int epg_variant_has_events
  (struct channel *ch, const char *variant, time_t start, time_t stop);

/* Finds the event of a variant that a recording with this title, running
 * from start to stop, belongs to. Returns NULL if there is none. An event
 * with the given ID (0 if unknown) is chosen if it starts within the window
 * around start; latest, if not NULL, is an event of this variant that was
 * just stored and takes precedence over an older one with the same ID.
 * Otherwise the event must have the same title and about the same length
 * and must overlap the recording. If several events qualify, the one with
 * the largest overlap is chosen. */
const epg_variant_event_t *epg_variant_event_match
  (struct channel *ch, const char *variant, uint16_t eid,
   const lang_str_t *title, time_t start, time_t stop, time_t window,
   const epg_variant_event_t *latest);

/* A recording to be made (conf with variant, start and stop): when that is
 * an event of the variant, its ID goes to conf, and the recording follows
 * its changes, see dvr_variant_event_updated(). The texts, the genre and the
 * age rating of the event are added as well, unless conf has them already. */
void epg_variant_dvr_conf(struct channel *ch, htsmsg_t *conf);

/* Does the variant show something else than the default one at this time? */
int epg_variant_replaced(struct channel *ch, const char *variant, time_t at);

/* Something that depends on what the variants show changed: what follows
 * them is looked at again (dvr_variant_check()) once the changes are in,
 * as after a change of their events */
void epg_variant_settle(struct channel *ch);

/* Is it known that all variants show the same from start to stop? Not where
 * the events of one are missing: then nothing is known */
int epg_variant_shared(struct channel *ch, time_t start, time_t stop);

/* Each event of the variants that the default variant does not have */
void epg_variant_foreach
  (struct channel *ch,
   void (*cb)(struct channel *ch, const char *variant,
              const epg_variant_event_t *ev, void *aux), void *aux);

/* The events of the variants that the default variant does not have,
 * sorted by time, each a map added to the list l; add_channel (may be NULL)
 * puts the fields in that tell the channel */
void epg_variant_events
  (struct channel *ch, const char *lang, htsmsg_t *l,
   void (*add_channel)(struct channel *ch, htsmsg_t *m));

/* The default variant is another one: its events become the schedule */
void epg_variant_default_changed(struct channel *ch);

/* Variants got other names, all at once */
void epg_variant_renamed
  (struct channel *ch, const char **from, const char **to, int count);

/* When the list of epg_variant_events() became another one, 0: never */
time_t epg_variant_updated(const struct channel *ch);

/* The channel goes away */
void epg_variant_free(struct channel *ch);

/* EPG database: all events of one channel, each given to a writer (that
 * frees it, 0 = ok); and one read back */
int epg_variant_serialize
  (struct channel *ch, int (*writer)(void *aux, htsmsg_t *m), void *aux);
int epg_variant_deserialize(htsmsg_t *m);

#endif /* __TVH_EPG_VARIANTS_H__ */
