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

#ifndef __TVH_CHANNEL_VARIANTS_H__
#define __TVH_CHANNEL_VARIANTS_H__

#include "htsmsg.h"

struct channel;
struct service;

/*
 * A channel may have services that send the same programme but for some
 * regional windows a day. The services tell their variant by name
 * (s_variant); services of the same name are equal sources of it. One
 * variant is the default of the channel (ch_variant).
 *
 * All functions need the global_lock; a name returned belongs to a service.
 */

/* The variant that is played when none is asked for, NULL: the channel has
 * no variants (less than two names) */
const char *channel_variant_default(const struct channel *ch);

/* The channel the service is a regional variant of, NULL: none */
struct channel *channel_variant_channel(const struct service *s);

/* How a name that was asked for is taken */
typedef enum {
  CHANNEL_VARIANT_NONE,      /* the channel has no variants */
  CHANNEL_VARIANT_DEFAULT,   /* no name: the default one */
  CHANNEL_VARIANT_EXACT,     /* the one of this name */
  CHANNEL_VARIANT_UNKNOWN,   /* the channel has none of this name: the default */
} channel_variant_how_t;

/* The variant to play when this one is asked for (NULL or empty: none),
 * NULL: the channel has no variants. how (may be NULL) tells how the name
 * was taken: the one place that decides it */
const char *channel_variant_resolve
  (const struct channel *ch, const char *name, channel_variant_how_t *how);

/* Do the two names, as asked for, mean the same variant of the channel? */
int channel_variant_same
  (const struct channel *ch, const char *a, const char *b);

/* Has a service of the channel this name? */
int channel_variant_has_name(const struct channel *ch, const char *name);

/* No service of this variant can be started: the one to try in its place,
 * the default one, then any (NULL). Returns 0 when none is left */
int channel_variant_fallback(const struct channel *ch, const char **variant);

/* Is this service one of the variant? (A service without a name is one of
 * the default) */
int channel_variant_match
  (const struct channel *ch, const struct service *s, const char *name);

/* The variant of a service in this channel, NULL: the channel has none */
const char *channel_variant_of
  (const struct channel *ch, const struct service *s);

/* Returns whether the events of this service belong in the schedule of the
 * channel. In a channel with variants, only the services of the default
 * variant qualify (a service without a variant name counts as one of
 * them). In a channel without variants, every service does. */
int channel_variant_is_default
  (const struct channel *ch, const struct service *s);

/* The names, sorted, NULL: the channel has no variants */
htsmsg_t *channel_variant_names(const struct channel *ch);

/* The list for a property: the default and the names of the channel, or of
 * all channels (NULL) */
htsmsg_t *channel_variant_enum(const struct channel *ch, const char *lang);

/* The default may be another one now: its setting, the services of the
 * channel or their names were changed */
void channel_variant_refresh(struct channel *ch);

/* The services of the channel are others now (linked or unlinked from the
 * side of the service, a bouquet, the mapper): refresh, and tell the clients */
void channel_variant_services_changed(struct channel *ch);

/* Set the name of a service, returns 1 if it is another one. When it was the
 * last service of its name in a channel, the variant has the new name: its
 * EPG, the default and the recordings of the channel follow */
int service_set_variant(struct service *s, const char *name);

/* The new name of a variant in a list of renames, NULL: not renamed */
const char *channel_variant_renamed_to
  (const char *name, const char **from, const char **to, int count);

/* Has any channel a variant of this name? */
int channel_variant_name_used(const char *name);

/* Groups of services that look like variants of one channel: in one mux with
 * the same video and audio PID */
htsmsg_t *channel_variant_proposals(void);

/* The services with this text in their name (in any case), for those that
 * are in no group or in another one: as the groups have their services, and
 * not all of very many (more). name: of the channel they are meant for;
 * what theirs has beyond it is proposed as their variant */
htsmsg_t *channel_variant_services(const char *text, const char *name, int *more);

/* Put services in one channel: conf has channel (uuid, empty: a new one),
 * name, default, move, remove_empty, services [ { uuid, variant } ].
 * Returns the channel, NULL on bad arguments */
struct channel *channel_variant_apply(htsmsg_t *conf);

#endif /* __TVH_CHANNEL_VARIANTS_H__ */
