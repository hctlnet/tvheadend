/*
 *  Tvheadend - the stages that unpack a sub-mux out of its parent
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

#ifndef __TVH_MPEGTS_DECAP_H__
#define __TVH_MPEGTS_DECAP_H__

#include <tvh_decap_host.h>

/*
 * A sub-mux is a transport stream inside another mux: an input stream of a
 * multistream transponder, the TS in the datagrams of an MPE PID, a DAB
 * ensemble. What unpacks it is a chain of stages (tvh-decap): each turns
 * one kind of stream into another, the last one gives the TS. The stages
 * are those built into that library and those of its plugins, shared
 * libraries in a directory; tvheadend knows none of them by name.
 */

/* the stages there are: the plugins of plugindir are loaded (NULL: of the
 * directory the library was installed with) */
void mpegts_decap_init ( const char *plugindir );
void mpegts_decap_done ( void );

/* what tvheadend offers a stage: its log (subsystem decap) and its clock */
extern const decap_host_t mpegts_decap_host;

/* "TS", "GS", "IP" or "IQ" */
const char *mpegts_decap_kind_name ( decap_kind_t kind );

#endif /* __TVH_MPEGTS_DECAP_H__ */
