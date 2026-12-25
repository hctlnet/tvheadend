/*
 *  Tvheadend - Linux DVB DiseqC Rotor
 *
 *  Copyright (C) 2013 Adam Sutton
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

#ifndef ROTOR_TEST
#include "tvheadend.h"
#include "linuxdvb_private.h"
#include "settings.h"

#include <sys/ioctl.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <unistd.h>
#include <fcntl.h>
#include <assert.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <linux/dvb/frontend.h>

/* ms the external command has to answer in: it answers at once (in about
 * half a second) with the time the move takes. Its answer is looked for
 * from a timer, not waited for with global_lock; one that hangs is ended
 * after this time and its tune fails */
#define ROTOR_EXTCMD_TIMEOUT_MS 10000

/* When the time that the command has printed is over, it is asked once more
 * whether the dish is there (linuxdvb_rotor_external_tune) */
#define ROTOR_EXTCMD_NEAR   3 /* s: a rest of no more than this is waited for, but not checked again */
#define ROTOR_EXTCMD_WAITS  2 /* how often a dish that gets no closer is waited for, */
#define ROTOR_EXTCMD_WAITS2 5 /* ... and one that does */
#define ROTOR_EXTCMD_SILENT 3 /* a command that has not answered 0 after this many moves is not asked again */

#else /* ROTOR_TEST */

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <math.h>

typedef struct {
  double   ls_site_lat;
  double   ls_site_lon;
  double   ls_site_altitude;
  int      ls_site_lat_south;
  int      ls_site_lon_west;
} linuxdvb_satconf_t;

typedef struct {
  linuxdvb_satconf_t *lse_parent;
} linuxdvb_satconf_ele_t;

double gazimuth, gelevation;

#endif

#include "spawn.h"

/* **************************************************************************
 * Class definition
 * *************************************************************************/

typedef struct linuxdvb_rotor
{
#ifndef ROTOR_TEST
  linuxdvb_diseqc_t;
#endif

  uint32_t  lr_powerup_time;
  uint32_t  lr_cmd_time;

  double    lr_sat_lon;
  uint32_t  lr_position;

} linuxdvb_rotor_t;

#ifndef ROTOR_TEST

static void
linuxdvb_rotor_class_get_title
  ( idnode_t *o, const char *lang, char *dst, size_t dstsize )
{
  linuxdvb_diseqc_t *ld = (linuxdvb_diseqc_t*)o;
  snprintf(dst, dstsize, tvh_gettext_lang(lang, N_("Rotor: %s")), ld->ld_type);
}

extern const idclass_t linuxdvb_diseqc_class;

CLASS_DOC(linuxdvb_satconf)

const idclass_t linuxdvb_rotor_class = {
  .ic_super       = &linuxdvb_diseqc_class,
  .ic_class       = "linuxdvb_rotor",
  .ic_doc         = tvh_doc_linuxdvb_satconf_class,
  .ic_caption     = N_("TV Adapters - SatConfig - DiseqC Rotor"),
  .ic_get_title   = linuxdvb_rotor_class_get_title,
  .ic_properties  = (const property_t[]) {
    {
      .type    = PT_U32,
      .id      = "powerup_time",
      .name    = N_("Power up time (ms) (10-500)"),
      .desc    = N_("Time (in milliseconds) for the rotor to power up."),
      .off     = offsetof(linuxdvb_rotor_t, lr_powerup_time),
      .def.u32 = 100,
    },
    {
      .type    = PT_U32,
      .id      = "cmd_time",
      .name    = N_("Command time (ms) (10-300)"),
      .desc    = N_("Time (in milliseconds) for a command to complete."),
      .off     = offsetof(linuxdvb_rotor_t, lr_cmd_time),
      .def.u32 = 25
    },
    {}
  }
};

const idclass_t linuxdvb_rotor_gotox_class =
{
  .ic_super       = &linuxdvb_rotor_class,
  .ic_class       = "linuxdvb_rotor_gotox",
  .ic_caption     = N_("TV Adapters - SatConfig - GOTOX Rotor"),
  .ic_properties  = (const property_t[]) {
    {
      .type   = PT_U16,
      .id     = "position",
      .name   = N_("GOTOX position"),
      .desc   = N_("Satellite position."),
      .off    = offsetof(linuxdvb_rotor_t, lr_position),
    },
    {
      .type   = PT_DBL,
      .id     = "sat_lon",
      .name   = N_("Satellite longitude"),
      .desc   = N_("Satellite longitude (like 9.0 (east) or -33.0 (west))."),
      .off    = offsetof(linuxdvb_rotor_t, lr_sat_lon),
    },
    {}
  }
};

const idclass_t linuxdvb_rotor_external_class =
{
  .ic_super       = &linuxdvb_rotor_class,
  .ic_class       = "linuxdvb_rotor_external",
  .ic_caption     = N_("TV Adapters - SatConfig - External Rotor"),
  .ic_properties  = (const property_t[]) {
    {
      .type   = PT_U16,
      .id     = "position",
      .name   = N_("External position"),
      .desc   = N_("Position to send to the external command"),
      .off    = offsetof(linuxdvb_rotor_t, lr_position),
    },
    {
      .type   = PT_DBL,
      .id     = "sat_lon",
      .name   = N_("Satellite longitude"),
      .desc   = N_("Satellite longitude (like 9.0 (east) or -33.0 (west))."),
      .off    = offsetof(linuxdvb_rotor_t, lr_sat_lon),
    },
    {}
  }
};

const idclass_t linuxdvb_rotor_usals_class =
{
  .ic_super       = &linuxdvb_rotor_class,
  .ic_class       = "linuxdvb_rotor_usals",
  .ic_caption     = N_("TV Adapters - SatConfig - USALS Rotor"),
  .ic_properties  = (const property_t[]) {
    {
      .type   = PT_DBL,
      .id     = "sat_lon",
      .name   = N_("Satellite longitude"),
      .desc   = N_("Satellite longitude (like 9.0 (east) or -33.0 (west))."),
      .off    = offsetof(linuxdvb_rotor_t, lr_sat_lon),
    },
 
    {}
  }
};

#endif /* ROTOR_TEST */

/*
 *
 */

static inline
int pos_to_integer( double pos )
{
  if (pos < 0)
    return (pos - 0.05) * 10;
  else
    return (pos + 0.05) * 10;
}

static inline
double to_radians( double val )
{
  return ((val * M_PI) / 180.0);
}

static inline
double to_degrees( double val )
{
  return ((val * 180.0) / M_PI);
}

static inline
double to_rev( double val )
{
  return val - floor(val / 360.0) * 360;
}

static
void sat_azimuth_and_elevation
  ( double site_lat, double site_lon, double site_alt, double sat_lon,
    double *azimuth, double *elevation )
{
  const double f     =  1.00 / 298.257;  // Earth flattening factor
  const double r_sat =  42164.57;        // Distance from earth centre to satellite
  const double r_eq  =   6378.14;        // Earth radius

  const double a0    =  0.58804392;
  const double a1    = -0.17941557;
  const double a2    =  0.29906946E-1;
  const double a3    = -0.25187400E-2;
  const double a4    =  0.82622101E-4;

  double sin_site_lat  = sin(to_radians(site_lat));
  double cos_site_lat  = cos(to_radians(site_lat));
  double Rstation      = r_eq / sqrt(1.00 - f*(2.00-f)*sin_site_lat*sin_site_lat);
  double Ra            = (Rstation+site_alt)*cos_site_lat;
  double Rz            = Rstation*(1.00-f)*(1.00-f)*sin_site_lat;
  double alfa_rx       = r_sat*cos(to_radians(sat_lon-site_lon)) - Ra;
  double alfa_ry       = r_sat*sin(to_radians(sat_lon-site_lon));
  double alfa_rz       = -Rz;
  double alfa_r_north  = -alfa_rx*sin_site_lat + alfa_rz*cos_site_lat;

  double alfa_r_zenith = alfa_rx*cos_site_lat + alfa_rz*sin_site_lat;
  double El_geometric  = to_degrees(atan(alfa_r_zenith/sqrt(alfa_r_north*alfa_r_north+alfa_ry*alfa_ry)));
  double x             = fabs(El_geometric+0.589);
  double refraction    = fabs(a0+a1*x+a2*x*x+a3*x*x*x+a4*x*x*x*x);

  *azimuth = 0.00;
  if (alfa_r_north < 0)
    *azimuth = 180+to_degrees(atan(alfa_ry/alfa_r_north));
  else
    *azimuth = to_rev(360+to_degrees(atan(alfa_ry/alfa_r_north)));

  *elevation = 0.00;
  if (El_geometric > 10.2)
    *elevation = El_geometric+0.01617*(cos(to_radians(fabs(El_geometric)))/
                                       sin(to_radians(fabs(El_geometric))));
  else
    *elevation = El_geometric+refraction;
  if (alfa_r_zenith < -3000)
    *elevation = -99;
}

/*
 * Site Latitude
 * Site Longtitude
 * Site Altitude
 * Satellite Longtitute
 */
static double
sat_angle( linuxdvb_rotor_t *lr, linuxdvb_satconf_ele_t *ls )
{
  linuxdvb_satconf_t *lsp = ls->lse_parent;
  double site_lat = lsp->ls_site_lat;
  double site_lon = lsp->ls_site_lon;
  double site_alt = lsp->ls_site_altitude;
  double sat_lon  = lr->lr_sat_lon;

  if (lsp->ls_site_lat_south)
    site_lat = -site_lat;
  if (lsp->ls_site_lon_west)
    site_lon = 360 - site_lon;
  if (sat_lon < 0)
    sat_lon = 360 + sat_lon;

  double azimuth, elevation;

#ifndef ROTOR_TEST
  tvhtrace(LS_DISEQC, "site: lat %.4f, lon %.4f, alt %.4f; sat lon %.4f",
                     site_lat, site_lon, site_alt, sat_lon);
#endif

  sat_azimuth_and_elevation(site_lat, site_lon, site_alt, sat_lon,
                            &azimuth, &elevation);

#ifndef ROTOR_TEST
  tvhtrace(LS_DISEQC, "rotor angle azimuth %.4f elevation %.4f", azimuth, elevation);
#else
  gazimuth = azimuth;
  gelevation = elevation;
#endif

  double rad_azimuth   = to_radians(azimuth);
  double rad_elevation = to_radians(elevation);
  double rad_site_lat  = to_radians(site_lat);
  double cos_elevation = cos(rad_elevation);
  double a, b, value;

  a = -cos_elevation * sin(rad_azimuth);
  b =  sin(rad_elevation) * cos(rad_site_lat) -
       cos_elevation * sin(rad_site_lat) * cos(rad_azimuth);

  value = 180 + to_degrees(atan(a/b));

  if (azimuth > 270) {
    value = value + 180;
    if (value > 360)
      value = 360 - (value-360);
  }
  if (azimuth < 90)
    value = 180 - value;

  int ret;

  if (site_lat >= 0) {
    ret = round(fabs(180 - value) * 10.0);
    if (value >= 180)
      ret = -(ret);
  } else if (value < 180) {
    ret = -round(fabs(value) * 10.0);
  } else {
    ret = round(fabs(360 - value) * 10.0);
  }

  return ret;
}

#ifndef ROTOR_TEST

/* **************************************************************************
 * Class methods
 * *************************************************************************/

/* linuxdvb_rotor_extcmd(): the command has not answered yet */
#define ROTOR_EXTCMD_PENDING (-2)
/* linuxdvb_rotor_extcmd(): the answer is not a time, so the dish cannot go there */
#define ROTOR_EXTCMD_REFUSED (-3)

/* a command that did not answer: ended (SIGTERM to its process group,
 * SIGKILL 5 s later). One that hangs - a positioner on the network that
 * does not answer - stayed otherwise, and could still send the dish to a
 * position no tune wants any more */
static void
linuxdvb_rotor_extcmd_end ( linuxdvb_satconf_t *ls )
{
  if (ls->ls_ext_pid > 0) {
    tvhdebug(LS_DISEQC, "external command for position %u not answered, ending it",
             ls->ls_ext_cmd_position);
    spawn_kill(ls->ls_ext_pid, SIGTERM, 5);
  }
  ls->ls_ext_pid = 0;
}

void
linuxdvb_rotor_extcmd_cancel ( linuxdvb_satconf_t *ls )
{
  if (ls->ls_ext_rd < 0)
    return;
  close(ls->ls_ext_rd);
  ls->ls_ext_rd = -1;
  /* (if it only had to confirm the arrival, the dish is still assumed to be
   * there, and the next tune asks again) */
  tvhdebug(LS_DISEQC, "external command for position %u not waited for: %s",
           ls->ls_ext_cmd_position,
           ls->ls_ext_check ? "the arrival of the dish is not confirmed"
                            : "where the dish stands is not known");
  linuxdvb_rotor_extcmd_end(ls);
}

int
linuxdvb_rotor_extcmd_pending ( linuxdvb_diseqc_t *ld, linuxdvb_satconf_t *ls )
{
  linuxdvb_rotor_t *lr = (linuxdvb_rotor_t *)ld;

  return ls->ls_ext_rd >= 0 && ls->ls_ext_cmd_position == lr->lr_position &&
         idnode_is_instance(&lr->ld_id, &linuxdvb_rotor_external_class);
}

/* Starts the command. Returns 0, or -1 if that fails. With check, the command
 * only has to say whether the dish has arrived. Otherwise it sends the dish
 * away, which is no longer assumed to be at its old position from now on. This
 * must not wait for the answer: the positioner may have taken the order and
 * only its reply gets lost, and then the next tune of a mux at the old position
 * would not bring the dish back */
static int
linuxdvb_rotor_extcmd_start
  (linuxdvb_rotor_t *lr, linuxdvb_satconf_ele_t *lse, int check)
{
  linuxdvb_satconf_t *ls = lse->lse_parent;
  int rd = -1;
  pid_t pid = 0;
  char satpos[10];
  char satlon[10];
  char satangle[10];

  char *argv[] = {NULL, satpos, satlon, satangle, NULL};
  int angle=sat_angle(lr,lse);

  /* (the type is set at the element, the command at the satconf - in the
   * advanced satconf only: a rotor of this type can be without one) */
  if (ls->ls_rotor_extcmd == NULL || *ls->ls_rotor_extcmd == '\0') {
    tvherror(LS_DISEQC, "external rotor: no command is set (\"External rotor command\" "
             "of the satellite configuration)");
    return -1;
  }
  snprintf(satpos, sizeof(satpos), "%u", lr->lr_position);
  snprintf(satlon, sizeof(satlon), "%.1f", lr->lr_sat_lon);
  snprintf(satangle, sizeof(satangle), "%d", angle);
  if (spawn_and_give_stdout(ls->ls_rotor_extcmd, argv, NULL, &rd, &pid, 1) < 0) {
    tvherror(LS_DISEQC, "cannot spawn external command");
    tvhinfo(LS_DISEQC, "linuxdvb_rotor_extcmd moving to %d returned %d", lr->lr_position, -1);
    return -1;
  }
  ls->ls_ext_rd = rd;
  ls->ls_ext_pid = pid;
  ls->ls_ext_cmd_position = lr->lr_position;
  ls->ls_ext_started = mclk();
  if (!check) {
    ls->ls_last_orbital_pos = 0;
    ls->ls_ext_check = 0;
  }
  tvhdebug(LS_DISEQC, "external command for position %u started%s", lr->lr_position,
           check ? " to see whether the dish is there" : "");
  return 0;
}

/* the seconds the move takes, -1 (no answer, or not in time),
 * ROTOR_EXTCMD_REFUSED (an answer that is no number), or
 * ROTOR_EXTCMD_PENDING while it may still answer */
static int
linuxdvb_rotor_extcmd_answer ( linuxdvb_satconf_t *ls )
{
  struct pollfd pfd = { .fd = ls->ls_ext_rd, .events = POLLIN };
  int outlen, pr;
  char outbuf[100];
  int ret = -1;

  do {
    pr = poll(&pfd, 1, 0);
  } while (pr < 0 && errno == EINTR);
  if (pr == 0) {
    if (mclk() - ls->ls_ext_started < ms2mono(ROTOR_EXTCMD_TIMEOUT_MS))
      return ROTOR_EXTCMD_PENDING;
    tvherror(LS_DISEQC, "external command did not answer within %d s", ROTOR_EXTCMD_TIMEOUT_MS / 1000);
    linuxdvb_rotor_extcmd_end(ls);
  } else {
    outlen = read(ls->ls_ext_rd, outbuf, 99);
    if (outlen>0) {
      outbuf[outlen]=0;
      tvhdebug(LS_DISEQC, "external command replied %s",outbuf);
      if (outbuf[0]>='0' && outbuf[0]<='9') {
        ret=atoi(outbuf);
      } else {
        outbuf[strcspn(outbuf, "\r\n")] = '\0';
        tvherror(LS_DISEQC, "external command does not move the dish to position %u: %s",
                 ls->ls_ext_cmd_position, outbuf);
        ret=ROTOR_EXTCMD_REFUSED;
      }
    } else {
      if (outlen==0)
        tvherror(LS_DISEQC, "no output from external command");
      else
        tvherror(LS_DISEQC, "error reading from external command");
    }
    /* it answered (or closed its output): it is not ended - the move it
     * started goes on */
    ls->ls_ext_pid = 0;
  }
  close(ls->ls_ext_rd);
  ls->ls_ext_rd = -1;
  tvhinfo(LS_DISEQC, "linuxdvb_rotor_extcmd moving to %d returned %d", ls->ls_ext_cmd_position, ret);
  return ret;
}

/*
 * The external command drives the dish to the position and tells how long
 * that takes. The command takes a good half second: its answer is not waited
 * for with the global lock held (web interface, HTSP and the other tuners
 * stood still meanwhile; tunes that fail one after the other, of muxes on a
 * position it refuses, kept them so for minutes). It is looked for each
 * second from the DiSEqC timer (ls_diseqc_again) until it came or its time
 * ran out; a tune for the same position meanwhile waits for the same
 * command, one for another position does not (linuxdvb_rotor_start). The
 * move it told is then recorded as that of every rotor (ls_last_queued_pos,
 * ls_rotor_arrival): it is not run again for a mux that starts while the
 * dish is under way there (linuxdvb_rotor_tune), nor while the dish stands
 * there.
 */
static int
linuxdvb_rotor_extcmd
  (linuxdvb_rotor_t *lr, linuxdvb_satconf_ele_t *lse, int check)
{
  linuxdvb_satconf_t *ls = lse->lse_parent;
  int ret;

  if (ls->ls_ext_rd >= 0 && ls->ls_ext_cmd_position != lr->lr_position)
    linuxdvb_rotor_extcmd_cancel(ls);
  if (ls->ls_ext_rd < 0 && linuxdvb_rotor_extcmd_start(lr, lse, check))
    return -1;
  ret = linuxdvb_rotor_extcmd_answer(ls);
  if (ret == ROTOR_EXTCMD_PENDING)
    return ret;
  /* the grace time had the time of the answer only
   * (linuxdvb_external_grace): the time of the move is added */
  if (ret > 0 && ls->ls_mmi)
    mpegts_mux_grace_extend(ls->ls_mmi->mmi_mux, ret);
  return ret;
}

/* the grace time of a tune that runs the command: the time the command may
 * take to answer (and the second its answer is looked for in) - the time
 * of the move is added when it came (linuxdvb_rotor_extcmd). The command
 * is not run here */
static int
linuxdvb_external_grace
  ( linuxdvb_rotor_t *lr, linuxdvb_satconf_ele_t *lse)
{
  if (linuxdvb_rotor_positioned((linuxdvb_diseqc_t *)lr, lse->lse_parent))
    return 0;
  return ROTOR_EXTCMD_TIMEOUT_MS / 1000 + 1;
}

/* the stored position (slot) a GOTOX or external rotor goes to: two of
 * them can have the same longitude (an old and a new one, 0.2 degrees
 * apart). -1 for USALS, its longitude is where it goes */
static int
linuxdvb_rotor_slot ( linuxdvb_rotor_t *lr )
{
  if (idnode_is_instance(&lr->ld_id, &linuxdvb_rotor_gotox_class) ||
      idnode_is_instance(&lr->ld_id, &linuxdvb_rotor_external_class))
    return (int)lr->lr_position;
  return -1;
}

/* a move to the position of the rotor that was sent and is not over: the
 * seconds left of it, else 0. The record of a move is ls_last_queued_pos
 * and ls_rotor_arrival, whatever sent it (a DiSEqC command or the external
 * one) and whether its mux still runs: the tune of a mux of the position
 * waits for the rest of it, and its grace time is that rest */
static int
linuxdvb_rotor_under_way ( linuxdvb_rotor_t *lr, linuxdvb_satconf_t *lsp )
{
  int64_t left;

  if (lsp->ls_last_queued_pos != pos_to_integer(lr->lr_sat_lon) ||
      lsp->ls_last_queued_slot != linuxdvb_rotor_slot(lr) || !lsp->ls_rotor_arrival)
    return 0;
  left = lsp->ls_rotor_arrival - mclk();
  return left > 0 ? (int)((left + sec2mono(1) - 1) / sec2mono(1)) : 0;
}

static int
linuxdvb_rotor_grace
  ( linuxdvb_diseqc_t *ld, dvb_mux_t *lm )
{
  linuxdvb_rotor_t *lr = (linuxdvb_rotor_t*)ld;
  linuxdvb_satconf_t *ls = ld->ld_satconf->lse_parent;
  int newpos, delta, tunit, min, res;

  /* (asked after the start of the mux: a move this tune joined - sent by a
   * mux that stopped since - or sent itself is recorded then) */
  if ((res = linuxdvb_rotor_under_way(lr, ls)) > 0)
    return res;

  if (idnode_is_instance(&lr->ld_id, &linuxdvb_rotor_external_class))
    return linuxdvb_external_grace(lr, ld->ld_satconf);

  if (!ls->ls_last_orbital_pos || ls->ls_motor_rate == 0)
    return ls->ls_max_rotor_move;

  newpos = pos_to_integer(lr->lr_sat_lon);

  tunit  = 10000; /* 1/1000 sec per one degree */

  delta  = abs(deltaI32(ls->ls_last_orbital_pos, newpos));

  /* ignore very small movements like 0.8W and 1W */
  if (delta <= 2)
    return 0;

  /* add one extra second, because of the rounding issue */
  res = ((ls->ls_motor_rate*delta+(tunit-1))/tunit) + 1;

  min = 1 + ls->ls_min_rotor_move;
  if (res < min)
    res = min;

  return res;
}

/* the dish went to the position of the rotor last (not: another one, or
 * not moved from here yet). A move that was sent and is not booked yet
 * (its mux or blindscan stopped before the dish was there) counts: under
 * way the dish stands nowhere, its time over it stands where it went */
int
linuxdvb_rotor_positioned
  ( linuxdvb_diseqc_t *ld, linuxdvb_satconf_t *lsp )
{
  linuxdvb_rotor_t *lr = (linuxdvb_rotor_t *)ld;
  int pos = lsp->ls_last_orbital_pos, slot = lsp->ls_last_rotor_slot;

  if (lsp->ls_last_queued_pos && lsp->ls_rotor_arrival) {
    if (lsp->ls_rotor_arrival > mclk())
      return 0;
    pos = lsp->ls_last_queued_pos;
    slot = lsp->ls_last_queued_slot;
  }
  return pos && abs(pos_to_integer(lr->lr_sat_lon) - pos) <= 2 &&
         slot == linuxdvb_rotor_slot(lr);
}

int
linuxdvb_rotor_unconfirmed
  ( linuxdvb_diseqc_t *ld, linuxdvb_satconf_t *lsp )
{
  return lsp->ls_ext_check &&
         idnode_is_instance(&ld->ld_id, &linuxdvb_rotor_external_class) &&
         linuxdvb_rotor_positioned(ld, lsp);
}

static int
linuxdvb_rotor_check_orbital_pos
  ( linuxdvb_rotor_t *lr, dvb_mux_t *lm, linuxdvb_satconf_ele_t *ls )
{
  linuxdvb_satconf_t *lsp = ls->lse_parent;
  int pos = pos_to_integer(lr->lr_sat_lon);
  char dir;

  if (!linuxdvb_rotor_positioned((linuxdvb_diseqc_t *)lr, lsp))
    return 0;

  dir = 'E';
  if (pos < 0) {
    pos = -(pos);
    dir = 'W';
  }
  tvhdebug(LS_DISEQC, "rotor already positioned to %i.%i%c",
                     pos / 10, pos % 10, dir);
  return 1;
}

/* GotoX */
static int
linuxdvb_rotor_gotox_tune
  ( linuxdvb_rotor_t *lr, dvb_mux_t *lm,
    linuxdvb_satconf_t *lsp, linuxdvb_satconf_ele_t *ls )
{
  int i, fd = linuxdvb_satconf_fe_fd(lsp);

  for (i = 0; i <= ls->lse_parent->ls_diseqc_repeats; i++) {
    if (linuxdvb_diseqc_send(fd, 0xE0, 0x31, 0x6B, 1, (int)lr->lr_position)) {
      tvherror(LS_DISEQC, "failed to set GOTOX pos %d", lr->lr_position);
      return -1;
    }
    tvh_safe_usleep(MINMAX(lr->lr_cmd_time, 10, 300) * 1000);
  }

  tvhdebug(LS_DISEQC, "rotor GOTOX pos %d sent", lr->lr_position);

  return linuxdvb_rotor_grace((linuxdvb_diseqc_t*)lr,lm);
}

/*
 * External
 *
 * The command says how long the dish takes, but not whether it gets there: a
 * motor may be blocked, a limit may be in the way, or somebody presses the stop
 * button of the positioner. All muxes of the position would then be received
 * from the wrong satellite, and no tune would send the dish off again. So the
 * command is run once more when its time is over (check). It answers 0 if the
 * dish is there. Otherwise it sends the dish off again and answers with the
 * time that is left. If the dish gets no closer, the tune fails and the
 * position is unknown.
 *
 * Some commands know no more than a fixed time. As long as a command has never
 * answered 0, another time from it proves nothing, and the first one counts.
 */
static int
linuxdvb_rotor_external_tune
  ( linuxdvb_rotor_t *lr, dvb_mux_t *lm,
    linuxdvb_satconf_t *lsp, linuxdvb_satconf_ele_t *ls, int check )
{
  int res = linuxdvb_rotor_extcmd(lr, ls, check), closer;

  if (res == ROTOR_EXTCMD_PENDING) {
    /* (the grace time covers the move, not this question) */
    if (check && lsp->ls_mmi)
      mpegts_mux_grace_extend(lsp->ls_mmi->mmi_mux, 1);
    return res;
  }

  if (res == 0) {
    lsp->ls_ext_check = 0;
    lsp->ls_ext_tells = 1;
    return 0;
  }

  if (!check) {
    if (res > 0) {
      lsp->ls_ext_check = lsp->ls_ext_tells > -ROTOR_EXTCMD_SILENT;
      lsp->ls_ext_waits = 1;
      lsp->ls_ext_left = res;
    }
    return MAX(res, -1);
  }

  if (res == ROTOR_EXTCMD_REFUSED && lsp->ls_ext_tells > 0) {
    /* The command knows whether the dish is there. It is not, and the
     * positioner does not take the order any more: it may have lost its
     * position in a power cut, for example. */
    linuxdvb_satconf_rotor_unknown(lsp);
    return -1;
  }

  if (res < 0) {
    /* The dish has had its time, so the mux is tuned as if it had arrived.
     * The next tune asks again. */
    tvhdebug(LS_DISEQC, "position %u: the external command did not confirm that the dish is there",
             lr->lr_position);
    return 0;
  }

  closer = res < lsp->ls_ext_left;
  if (!closer && lsp->ls_ext_tells <= 0) {
    lsp->ls_ext_check = 0;
    if (--lsp->ls_ext_tells == -ROTOR_EXTCMD_SILENT)
      tvhinfo(LS_DISEQC, "the external command never answers 0 when the dish should be there: "
              "from now on only the time it prints counts");
    return 0;
  }
  if (res <= ROTOR_EXTCMD_NEAR) {
    /* A motor that runs on a little may never stop exactly where the command
     * wants it, so this has to do. */
    lsp->ls_ext_check = 0;
  } else if (++lsp->ls_ext_waits > (closer ? ROTOR_EXTCMD_WAITS2 : ROTOR_EXTCMD_WAITS)) {
    tvherror(LS_DISEQC, "the dish does not reach position %u: the external command still asks for "
             "%d s after the time of %d moves", lr->lr_position, res, lsp->ls_ext_waits - 1);
    linuxdvb_satconf_rotor_unknown(lsp);
    return -1;
  } else {
    tvhwarn(LS_DISEQC, "the dish is not at position %u yet, the external command asks for another %d s",
            lr->lr_position, res);
  }
  lsp->ls_ext_left = res;
  return res;
}

/* USALS */
static int
linuxdvb_rotor_usals_tune
  ( linuxdvb_rotor_t *lr, dvb_mux_t *lm,
    linuxdvb_satconf_t *lsp, linuxdvb_satconf_ele_t *ls )
{
  static const uint8_t xtable[10] =
         { 0x00, 0x02, 0x03, 0x05, 0x06, 0x08, 0x0A, 0x0B, 0x0D, 0x0E };

  int i, angle = sat_angle(lr, ls), fd = linuxdvb_satconf_fe_fd(lsp);
  uint32_t cmd = 0xE000;

  if (angle < 0) {
    angle = -(angle);
    cmd   = 0xD000; 
  }
  cmd |= (angle / 10) * 0x10 + xtable[angle % 10];

  tvhdebug(LS_DISEQC, "rotor USALS goto %0.1f%c (motor %0.1f %sclockwise)",
           fabs(lr->lr_sat_lon), (lr->lr_sat_lon > 0.0) ? 'E' : 'W',
           ((double)angle / 10.0), (cmd & 0xF000) == 0xD000 ? "counter-" : "");

  for (i = 0; i <= lsp->ls_diseqc_repeats; i++) {
    if (linuxdvb_diseqc_send(fd, 0xE0, 0x31, 0x6E, 2,
                             (cmd >> 8) & 0xff, cmd & 0xff)) {
      tvherror(LS_DISEQC, "failed to send USALS command");
      return -1;
    }
    tvh_safe_usleep(MINMAX(lr->lr_cmd_time, 10, 300) * 1000);
  }

  return linuxdvb_rotor_grace((linuxdvb_diseqc_t*)lr,lm);
}

static int
linuxdvb_rotor_tune
  ( linuxdvb_diseqc_t *ld, dvb_mux_t *lm,
    linuxdvb_satconf_t *lsp, linuxdvb_satconf_ele_t *ls,
    int vol, int pol, int band, int freq )
{
  linuxdvb_rotor_t *lr = (linuxdvb_rotor_t*)ld;
  int res, pending, nomove, check;

  nomove = lsp->ls_mmi && (lsp->ls_mmi->mmi_start_flags & SUBSCRIPTION_NOMOVE);

  /* The time of a move is over, so the external command has to say whether the
   * dish is there. It sends the dish off again if it is not, so a start that
   * must not move the dish does not ask */
  check = !nomove && linuxdvb_rotor_unconfirmed(ld, lsp);

  if (!check && linuxdvb_rotor_check_orbital_pos(lr, lm, ls))
    return 0;

  /* sent there by the tune of a mux before (or by a blindscan) that ended
   * before the dish was there: what is left of the time, no command again
   * (its time over, the dish is positioned: above) */
  if ((res = linuxdvb_rotor_under_way(lr, lsp)) > 0) {
    tvhdebug(LS_DISEQC, "rotor on its way to %0.1f%c, %d s left",
             fabs(lr->lr_sat_lon), (lr->lr_sat_lon > 0.0) ? 'E' : 'W', res);
    if (lsp->ls_ext_check && !nomove)
      lsp->ls_diseqc_again = LINUXDVB_AGAIN_ARRIVED;
    return res;
  }

  /* the external command started for this position by the call before
   * (the voltage is set): its answer is looked for */
  pending = linuxdvb_rotor_extcmd_pending(ld, lsp);

  /* a start that must not move the dish (SUBSCRIPTION_NOMOVE: a mux kept
   * warm, an OTA EPG grab): the frontend keeps it away while the dish is
   * known to stand elsewhere, this is for a dish that left between its
   * check and the tune */
  if (!pending && nomove) {
    tvhdebug(LS_DISEQC, "rotor not moved to %0.1f%c for a mux kept warm or an EPG grab",
             fabs(lr->lr_sat_lon), (lr->lr_sat_lon > 0.0) ? 'E' : 'W');
    return -1;
  }

  /* Force to 18v (quicker movement) */
  if (!pending && !check && linuxdvb_satconf_start(lsp, MINMAX(lr->lr_powerup_time, 10, 500), 1))
    return -1;

  /* GotoX */
  if (idnode_is_instance(&lr->ld_id, &linuxdvb_rotor_gotox_class))
    res = linuxdvb_rotor_gotox_tune(lr, lm, lsp, ls);
  /* External */
  else if (idnode_is_instance(&lr->ld_id, &linuxdvb_rotor_external_class))
    res = linuxdvb_rotor_external_tune(lr, lm, lsp, ls, check);
  /* USALS */
  else
    res = linuxdvb_rotor_usals_tune(lr, lm, lsp, ls);

  /* called again in a second (not counted as a move under way) */
  if (res == ROTOR_EXTCMD_PENDING) {
    lsp->ls_diseqc_again = LINUXDVB_AGAIN_ANSWER;
    return 1;
  }
  if (res < 0)
    return res;

  if (!idnode_is_instance(&lr->ld_id, &linuxdvb_rotor_external_class))
    lsp->ls_ext_check = 0;
  else if (res > 0 && lsp->ls_ext_check)
    lsp->ls_diseqc_again = LINUXDVB_AGAIN_ARRIVED;
  lsp->ls_last_queued_pos = pos_to_integer(lr->lr_sat_lon);
  lsp->ls_last_queued_slot = linuxdvb_rotor_slot(lr);
  return res;
}

/* the device the rotor was sent through goes before the dish is there (its
 * demod is taken for another RF input, or another tuner sets the input up):
 * a motor fed by the LNB voltage stops where it is - where, is not known,
 * and the move is forgotten. An external positioner drives on: its move
 * stays recorded */
void
linuxdvb_rotor_feed_lost ( linuxdvb_diseqc_t *ld, linuxdvb_satconf_t *lsp )
{
  if (idnode_is_instance(&ld->ld_id, &linuxdvb_rotor_external_class))
    return;
  lsp->ls_last_orbital_pos = 0;
  lsp->ls_last_queued_pos = 0;
  lsp->ls_rotor_arrival = 0;
}

static int
linuxdvb_rotor_start
  ( linuxdvb_diseqc_t *ld, dvb_mux_t *lm,
    linuxdvb_satconf_t *lsp, linuxdvb_satconf_ele_t *ls )
{
  linuxdvb_rotor_t *lr = (linuxdvb_rotor_t*)ld;
  int pos = pos_to_integer(lr->lr_sat_lon), slot = linuxdvb_rotor_slot(lr);
  /* the external command sent the dish to another position and did not
   * answer yet: not waited for, where the dish stands is not known; for
   * this position the tune waits for its answer */
  if (lsp->ls_ext_rd >= 0 && !linuxdvb_rotor_extcmd_pending(ld, lsp))
    linuxdvb_rotor_extcmd_cancel(lsp);
  lsp->ls_ext_waits = 0;
  lsp->ls_ext_left = 0;
  if (lsp->ls_last_queued_pos == pos && lsp->ls_last_queued_slot == slot)
    return 1;
  /* a move to another position was sent by a tune whose wait ended with
   * it: still under way, the dish stands somewhere between (the rotor time
   * is the longest then); its time over, it arrived */
  if (lsp->ls_last_queued_pos && lsp->ls_rotor_arrival) {
    lsp->ls_last_orbital_pos = lsp->ls_rotor_arrival > mclk() ? 0 : lsp->ls_last_queued_pos;
    lsp->ls_last_rotor_slot = lsp->ls_last_queued_slot;
  }
  lsp->ls_last_queued_pos = 0;
  lsp->ls_rotor_arrival = 0;
  return 0;
}

static int
linuxdvb_rotor_post
  ( linuxdvb_diseqc_t *ld,
    linuxdvb_satconf_t *lsp, linuxdvb_satconf_ele_t *ls )
{
  linuxdvb_rotor_t *lr = (linuxdvb_rotor_t*)ld;

  lsp->ls_last_queued_pos = 0;
  lsp->ls_rotor_arrival = 0;
  /* The wait ended (the mux stopped) before the external command answered. It
   * is not waited for any longer, and it is not known where the dish stands,
   * unless the command only had to confirm that */
  if (lsp->ls_ext_rd >= 0) {
    linuxdvb_rotor_extcmd_cancel(lsp);
    if (!lsp->ls_ext_check)
      return 0;
  }
  lsp->ls_last_orbital_pos = pos_to_integer(lr->lr_sat_lon);
  lsp->ls_last_rotor_slot = linuxdvb_rotor_slot(lr);
  return 0;
}

/*
 * Where the dish stands, by the external command ("<command> where": the
 * slot of the stored satellite it stands on, -1 none or under way) - asked
 * without the global lock (the caller let it go; the WLAN of a positioner
 * may take a few seconds). -2: no answer.
 */
#define ROTOR_WHERE_TIMEOUT_MS 10000
int
linuxdvb_rotor_ext_where ( const char *cmd )
{
  char *argv[] = { NULL, (char *)"where", NULL };
  struct pollfd pfd;
  char buf[64];
  int rd = -1, n = 0, r, pr;
  pid_t pid = 0;
  int64_t end = mclk() + ms2mono(ROTOR_WHERE_TIMEOUT_MS);

  if (cmd == NULL || !*cmd ||
      spawn_and_give_stdout(cmd, argv, NULL, &rd, &pid, 1) < 0)
    return -2;
  pfd.fd = rd;
  pfd.events = POLLIN;
  while (n < (int)sizeof(buf) - 1 && mclk() < end) {
    do {
      pr = poll(&pfd, 1, 200);
    } while (pr < 0 && errno == EINTR);
    if (pr == 0)
      continue;
    r = pr > 0 ? read(rd, buf + n, sizeof(buf) - 1 - n) : -1;
    if (r <= 0)
      break;
    n += r;
    if (memchr(buf, '\n', n))
      break;
  }
  close(rd);
  if (mclk() >= end && pid > 0)
    spawn_kill(pid, SIGTERM, 5);
  buf[n] = '\0';
  if (n == 0 || !(buf[0] == '-' || (buf[0] >= '0' && buf[0] <= '9')))
    return -2;
  r = atoi(buf);
  return r < 0 ? -1 : r;
}

/* the slot of an external rotor (its stored position), -1 for another kind */
int
linuxdvb_rotor_ext_slot ( linuxdvb_diseqc_t *ld )
{
  linuxdvb_rotor_t *lr = (linuxdvb_rotor_t *)ld;

  return ld && idnode_is_instance(&lr->ld_id, &linuxdvb_rotor_external_class)
         ? (int)lr->lr_position : -1;
}

/* the answer of "where" (slot, -1 none, -2 none came) is where the dish of
 * the satconf stands: at the position of its external rotor of that slot,
 * or at none known. Not while a move ng sent is under way (its own record
 * stands then) */
void
linuxdvb_rotor_ext_seen ( linuxdvb_satconf_t *ls, int slot )
{
  linuxdvb_satconf_ele_t *lse;
  linuxdvb_rotor_t *lr;

  if (slot == -2 || ls->ls_ext_rd >= 0 ||
      (ls->ls_last_queued_pos && ls->ls_rotor_arrival > mclk()))
    return;
  ls->ls_last_queued_pos = 0;
  ls->ls_rotor_arrival = 0;
  ls->ls_last_orbital_pos = 0;
  ls->ls_last_rotor_slot = 0;
  ls->ls_ext_check = 0;
  if (slot < 0)
    return;
  TAILQ_FOREACH(lse, &ls->ls_elements, lse_link) {
    lr = (linuxdvb_rotor_t *)lse->lse_rotor;
    if (lr && idnode_is_instance(&lr->ld_id, &linuxdvb_rotor_external_class) &&
        (int)lr->lr_position == slot) {
      ls->ls_last_orbital_pos = pos_to_integer(lr->lr_sat_lon);
      ls->ls_last_rotor_slot = slot;
      return;
    }
  }
}

/* **************************************************************************
 * Create / Config
 * *************************************************************************/

struct {
  const char      *name;
  const idclass_t *idc;
} linuxdvb_rotor_all[] = {
  {
    .name = N_("GOTOX"),
    .idc  = &linuxdvb_rotor_gotox_class
  },
  {
    .name = N_("EXTERNAL"),
    .idc  = &linuxdvb_rotor_external_class
  },
  {
    .name = N_("USALS"),
    .idc  = &linuxdvb_rotor_usals_class
  }
};

htsmsg_t *
linuxdvb_rotor_list ( void *o, const char *lang )
{
  int i;
  htsmsg_t *m = htsmsg_create_list(); 
  htsmsg_add_msg(m, NULL, htsmsg_create_key_val("", tvh_gettext_lang(lang, N_("None"))));
  for (i = 0; i < ARRAY_SIZE(linuxdvb_rotor_all); i++)
    htsmsg_add_msg(m, NULL, htsmsg_create_key_val(linuxdvb_rotor_all[i].name, tvh_gettext_lang(lang, linuxdvb_rotor_all[i].name)));
  return m;
}

linuxdvb_diseqc_t *
linuxdvb_rotor_create0
  ( const char *name, htsmsg_t *conf, linuxdvb_satconf_ele_t *ls )
{
  int i;
  linuxdvb_diseqc_t *ld = NULL;
  linuxdvb_rotor_t *lr;

  for (i = 0; i < ARRAY_SIZE(linuxdvb_rotor_all); i++) {
    if (!strcmp(name ?: "", linuxdvb_rotor_all[i].name)) {
      ld = linuxdvb_diseqc_create0(tvh_calloc(1, sizeof(linuxdvb_rotor_t)),
                                   NULL, linuxdvb_rotor_all[i].idc, conf,
                                   linuxdvb_rotor_all[i].name, ls);
      if (ld) {
        ld->ld_start = linuxdvb_rotor_start;
        ld->ld_tune  = linuxdvb_rotor_tune;
        ld->ld_grace = linuxdvb_rotor_grace;
        ld->ld_post  = linuxdvb_rotor_post;
        lr = (linuxdvb_rotor_t *)ld;
        if (lr->lr_powerup_time == 0)
          lr->lr_powerup_time = 100;
        if (lr->lr_cmd_time == 0)
          lr->lr_cmd_time = 25;
      }
    }
  }
                                 
  return ld;
}

void
linuxdvb_rotor_destroy ( linuxdvb_diseqc_t *lr )
{
  linuxdvb_diseqc_destroy(lr);
  free(lr);
}

#else /* ROTOR_TEST */

int main(int argc, char *argv[])
{
  if (argc < 5) {
    fprintf(stderr, "Usage: <site_latitude> <site_lontitude> <site_altitude> <sat_longtitude>\n");
    return 1;
  }
  linuxdvb_rotor_t lr;
  linuxdvb_satconf_t ls;
  linuxdvb_satconf_ele_t lse;
  int angle;

  memset(&lr, 0, sizeof(lr));
  memset(&ls, 0, sizeof(ls));
  memset(&lse, 0, sizeof(lse));

  lse.lse_parent = &ls;

  ls.ls_site_lat = atof(argv[1]);
  ls.ls_site_lon = atof(argv[2]);
  ls.ls_site_altitude = atof(argv[3]);
  lr.lr_sat_lon  = atof(argv[4]);

  angle = sat_angle(&lr, &lse);

  printf("Input values:\n");
  printf("  %20s: %.4f\n", "Site Latidude", ls.ls_site_lat);
  printf("  %20s: %.4f\n", "Site Longtitude", ls.ls_site_lon);
  printf("  %20s: %.4f\n", "Site Altitude", ls.ls_site_altitude);
  printf("  %20s: %.4f\n", "Satellite Longtitude", lr.lr_sat_lon);
  printf("\nResult:\n");
  printf("  %20s: %.4f\n", "Azimuth", gazimuth);
  printf("  %20s: %.4f\n", "Elevation", gelevation);
  printf("  %20s: %.1f %sclockwise\n", "Angle", (double)abs(angle) / 10.0, angle < 0 ? "counter-" : "");
  return 0;
}

#endif

/******************************************************************************
 * Editor Configuration
 *
 * vim:sts=2:ts=2:sw=2:et
 *****************************************************************************/
