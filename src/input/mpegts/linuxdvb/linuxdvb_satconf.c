/*
 *  Tvheadend - Linux DVB satconf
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

#include "tvheadend.h"
#include "access.h"
#include "linuxdvb_private.h"
#include "settings.h"

#include <sys/ioctl.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <unistd.h>
#include <math.h>
#include <fcntl.h>
#include <assert.h>
#include <linux/dvb/dmx.h>
#include <linux/dvb/frontend.h>

static struct linuxdvb_satconf_type *
linuxdvb_satconf_type_find ( const char *type );

struct linuxdvb_satconf_type {
  int enable;
  int ports;
  const char *type;
  const char *name;
  const idclass_t *idc;
};

/* **************************************************************************
 * Types
 * *************************************************************************/

static const void *
linuxdvb_satconf_class_active_get ( void *obj )
{
  static int active;
  linuxdvb_satconf_t *ls = obj;
  linuxdvb_satconf_ele_t *lse;
  active = 0;
  /* Use mpegts_input_class_active_get to check only THIS frontend's enabled status,
   * not linuxdvb_frontend_class_active_get which also considers grouped frontends */
  if (*(int *)mpegts_input_class_active_get(ls->ls_frontend)) {
    TAILQ_FOREACH(lse, &ls->ls_elements, lse_link) {
      if (lse->lse_enabled) {
        active = 1;
        break;
      }
    }
  }
  return &active;
}

static linuxdvb_satconf_ele_t *
linuxdvb_satconf_class_find_ele( linuxdvb_satconf_t *ls, int idx )
{
  int i = 0;
  linuxdvb_satconf_ele_t *lse;
  TAILQ_FOREACH(lse, &ls->ls_elements, lse_link) {
    if (i == idx) break;
    i++;
  }
  return lse;
}

static const void *
linuxdvb_satconf_class_network_get( linuxdvb_satconf_t *ls, int idx )
{
  linuxdvb_satconf_ele_t *lse = linuxdvb_satconf_class_find_ele(ls, idx);
  if (lse)
    return idnode_set_as_htsmsg(lse->lse_networks);
  return NULL;
}

static int
linuxdvb_satconf_ele_class_network_set( void *o, const void *p );

static int
linuxdvb_satconf_class_network_set
  ( linuxdvb_satconf_t *ls, int idx, const void *networks )
{
  linuxdvb_satconf_ele_t *lse = linuxdvb_satconf_class_find_ele(ls, idx);
  if (lse)
    return linuxdvb_satconf_ele_class_network_set(lse, networks);
  return 0;
}

static htsmsg_t *
linuxdvb_satconf_class_network_enum( void *o, const char *lang )
{
  htsmsg_t *m = htsmsg_create_map();
  htsmsg_t *p = htsmsg_create_map();
  htsmsg_add_str(m, "type",  "api");
  htsmsg_add_str(m, "uri",   "idnode/load");
  htsmsg_add_str(m, "event", "mpegts_network");
  htsmsg_add_u32(p, "enum",  1);
  htsmsg_add_str(p, "class", dvb_network_dvbs_class.ic_class);
  htsmsg_add_msg(m, "params", p);

  return m;
}

static char *
linuxdvb_satconf_ele_class_network_rend( void *o, const char *lang );

static char *
linuxdvb_satconf_class_network_rend( linuxdvb_satconf_t *ls, int idx, const char *lang )
{
  linuxdvb_satconf_ele_t *lse = linuxdvb_satconf_class_find_ele(ls, idx);
  if (lse)
    return linuxdvb_satconf_ele_class_network_rend(lse, lang);
  return NULL;
}

#define linuxdvb_satconf_class_network_getset(x)\
static int \
linuxdvb_satconf_class_network_set##x ( void *o, const void *v )\
{\
  return linuxdvb_satconf_class_network_set(o, x, (void*)v);\
}\
static const void * \
linuxdvb_satconf_class_network_get##x ( void *o )\
{\
  return linuxdvb_satconf_class_network_get(o, x);\
}\
static char * \
linuxdvb_satconf_class_network_rend##x ( void *o, const char *lang )\
{\
  return linuxdvb_satconf_class_network_rend(o, x, lang);\
}

linuxdvb_satconf_class_network_getset(0);
linuxdvb_satconf_class_network_getset(1);
linuxdvb_satconf_class_network_getset(2);
linuxdvb_satconf_class_network_getset(3);

static void
linuxdvb_satconf_class_get_title
  ( idnode_t *p, const char *lang, char *dst, size_t dstsize )
{
  linuxdvb_satconf_t *ls = (linuxdvb_satconf_t*)p;
  struct linuxdvb_satconf_type *lst =
    linuxdvb_satconf_type_find(ls->ls_type);
  snprintf(dst, dstsize, "%s", lst ? lst->name : ls->ls_type);
}

static void
linuxdvb_satconf_class_changed ( idnode_t *s )
{
  linuxdvb_satconf_t  *ls  = (linuxdvb_satconf_t*)s;
  linuxdvb_frontend_t *lfe = (linuxdvb_frontend_t*)ls->ls_frontend;
  linuxdvb_adapter_t  *la  = lfe->lfe_adapter;
  linuxdvb_adapter_changed(la);
}

static const void *
linuxdvb_satconf_class_orbitalpos_get ( void *p )
{
  static int n;
  linuxdvb_satconf_t *ls = p;
  linuxdvb_satconf_ele_t *lse;
  n = 0;
  TAILQ_FOREACH(lse, &ls->ls_elements, lse_link)
    n++;
  return &n;
}

/* it is not known yet whether the new command confirms an arrival */
static void
linuxdvb_satconf_class_extcmd_notify ( void *o, const char *lang )
{
  linuxdvb_satconf_t *ls = o;

  ls->ls_ext_tells = 0;
}

/* A larger number of positions is taken for a typing error. */
#define LINUXDVB_ORBITAL_POS_MAX 256

static int
linuxdvb_satconf_class_orbitalpos_set
  ( void *p, const void *v )
{
  linuxdvb_satconf_ele_t *lse;
  linuxdvb_satconf_t *ls = p;
  int c = *(int*)linuxdvb_satconf_class_orbitalpos_get(p);
  int n = *(int*)v;
  char buf[22];

  if (n == c)
    return 0;

  /* A number out of range changes nothing. If the nearest valid one were used
   * instead, -1 would delete every position. (A satconf that already has more
   * positions keeps them.) */
  if (n < 0 || n > MAX(c, LINUXDVB_ORBITAL_POS_MAX)) {
    tvherror(LS_LINUXDVB, "the number of orbital positions must be between 0 and %d, not %d",
             LINUXDVB_ORBITAL_POS_MAX, n);
    return 0;
  }

  /* Add */
  if (n > c) {
    while (c < n) {
      lse = linuxdvb_satconf_ele_create0(NULL, NULL, ls);
      if (lse->lse_name == NULL) {
        snprintf(buf, sizeof(buf), "Position #%i", c + 1);
        lse->lse_name = tvh_strdup(buf);
      }
      c++;
    }

  /* Remove */
  } else {
    while (c > n) {
      lse = TAILQ_LAST(&ls->ls_elements, linuxdvb_satconf_ele_list);
      linuxdvb_satconf_ele_destroy(lse);
      c--;
    }
  }
  
  return 1;
}

static idnode_set_t *
linuxdvb_satconf_class_get_childs ( idnode_t *o )
{
  linuxdvb_satconf_t *ls = (linuxdvb_satconf_t*)o;
  linuxdvb_satconf_ele_t *lse;
  idnode_set_t *is = idnode_set_create(0);
  TAILQ_FOREACH(lse, &ls->ls_elements, lse_link)
    idnode_set_add(is, &lse->lse_id, NULL, NULL);
  return is;
}

static htsmsg_t *
linuxdvb_satconf_class_highvol_list ( void *o, const char *lang )
{
  static const struct strtab tab[] = {
    { N_("Do not set"),  0 },
    { N_("Normal"), 1 },
    { N_("Higher"), 2 }
  };
  return strtab2htsmsg(tab, 1, lang);
}

/*
 * Generic satconf
 */
 
CLASS_DOC(linuxdvb_satconf) /* Referenced by multiple classes. */
 
const idclass_t linuxdvb_satconf_class =
{
  .ic_class      = "linuxdvb_satconf",
  .ic_perm_def   = ACCESS_ADMIN,
  .ic_caption    = N_("DVB-S Satellite Configuration"),
  .ic_event      = "linuxdvb_satconf",
  .ic_get_title  = linuxdvb_satconf_class_get_title,
  .ic_doc        = tvh_doc_linuxdvb_satconf_class,
  .ic_changed    = linuxdvb_satconf_class_changed,
  .ic_properties = (const property_t[]) {
    {
      .type     = PT_BOOL,
      .id       = "active",
      .name     = N_("Active"),
      .opts     = PO_RDONLY | PO_NOSAVE | PO_NOUI,
      .get      = linuxdvb_satconf_class_active_get,
    },
    {
      .type     = PT_BOOL,
      .id       = "early_tune",
      .name     = N_("Tune before DiseqC"),
      .desc     = N_("One tune request (setup) is sent before the "
                     "DiseqC sequence (voltage, tone settings). "
                     "Some linux drivers require this procedure."),
      .off      = offsetof(linuxdvb_satconf_t, ls_early_tune),
      .opts     = PO_ADVANCED,
      .def.i    = 1
    },
    {
      .type     = PT_INT,
      .id       = "diseqc_repeats",
      .name     = N_("DiseqC repeats"),
      .desc     = N_("Number of repeats for the DiseqC commands "
                     "(default is zero - no DiseqC repeats). "
                     "Note: this represents the number of repeats, not "
                     "the number of requests - so 0 means 'send once: "
                     "don't repeat', 1 means 'send twice: send once, "
                     "then send one repeat', etc."),
      .off      = offsetof(linuxdvb_satconf_t, ls_diseqc_repeats),
      .opts     = PO_ADVANCED,
      .def.i    = 0
    },
    {
      .type     = PT_BOOL,
      .id       = "diseqc_full",
      .name     = N_("Full DiseqC"),
      .desc     = N_("Always send the whole DiseqC sequence including "
                     "LNB setup (voltage, tone). If this is not "
                     "checked, only changed settings are sent, which "
                     "may cause issues with some drivers. If the tuning "
                     "is not reliable, try activating this option."),
      .off      = offsetof(linuxdvb_satconf_t, ls_diseqc_full),
      .opts     = PO_ADVANCED,
      .def.i    = 1
    },
    {
      .type     = PT_BOOL,
      .id       = "lnb_poweroff",
      .name     = N_("Turn off LNB when idle"),
      .desc     = N_("Switch off the power to the LNB when idle. Note: "
                     "this may cause interference with other devices "
                     "when the LNB is powered back up. "
                     "'Power save' setting must also be enabled."),
      .off      = offsetof(linuxdvb_satconf_t, ls_lnb_poweroff),
      .opts     = PO_ADVANCED,
      .def.i    = 1
    },
    {
      .type     = PT_INT,
      .id       = "lnb_highvol",
      .name     = N_("Higher LNB voltage"),
      .desc     = N_("Some DVB devices have an optional ioctl that allows "
                     "changing between normal voltage for LNB (13V/18V) to "
                     "a higher voltage mode (usually, 14V/19V), meant to "
                     "compensate for voltage loss on long cabling. "
                     "Without that, it is not possible to properly switch "
                     "the polarization."),
      .list     = linuxdvb_satconf_class_highvol_list,
      .off      = offsetof(linuxdvb_satconf_t, ls_lnb_highvol),
      .opts     = PO_ADVANCED,
      .def.i    = 1
    },
    {}
  }
};

/*
 * Simple LNB only
 */
const idclass_t linuxdvb_satconf_lnbonly_class =
{
  .ic_super      = &linuxdvb_satconf_class,
  .ic_class      = "linuxdvb_satconf_lnbonly",
  .ic_doc        = tvh_doc_linuxdvb_satconf_class,
  .ic_caption    = N_("TV Adapters - SatConfig - Universal LNB (Simple)"),
  .ic_properties = (const property_t[]) {
    {
      .type     = PT_STR,
      .id       = "networks",
      .name     = N_("Networks"),
      .desc     = N_("The networks assigned to the device."),
      .islist   = 1,
      .get      = linuxdvb_satconf_class_network_get0,
      .set      = linuxdvb_satconf_class_network_set0,
      .list     = linuxdvb_satconf_class_network_enum,
      .rend     = linuxdvb_satconf_class_network_rend0,
      .opts     = PO_NOSAVE,
    },
    {}
  }
};

/*
 * 2 port switch
 */
const idclass_t linuxdvb_satconf_2port_class =
{
  .ic_super      = &linuxdvb_satconf_class,
  .ic_class      = "linuxdvb_satconf_2port",
  .ic_doc        = tvh_doc_linuxdvb_satconf_class,
  .ic_caption    = N_("TV Adapters - SatConfig - Tone Burst/2 Port"),
  .ic_properties = (const property_t[]) {
    {
      .type     = PT_STR,
      .id       = "network_a",
      .name     = N_("A"),
      .desc     = N_("Network for port A."),
      .islist   = 1,
      .get      = linuxdvb_satconf_class_network_get0,
      .set      = linuxdvb_satconf_class_network_set0,
      .list     = linuxdvb_satconf_class_network_enum,
      .rend     = linuxdvb_satconf_class_network_rend0,
      .opts     = PO_NOSAVE,
    },
    {
      .type     = PT_STR,
      .id       = "network_b",
      .name     = N_("B"),
      .desc     = N_("Network for port B."),
      .islist   = 1,
      .get      = linuxdvb_satconf_class_network_get1,
      .set      = linuxdvb_satconf_class_network_set1,
      .list     = linuxdvb_satconf_class_network_enum,
      .rend     = linuxdvb_satconf_class_network_rend1,
      .opts     = PO_NOSAVE,
    },
    {}
  }
};

/*
 * 4 port switch
 */
const idclass_t linuxdvb_satconf_4port_class =
{
  .ic_super      = &linuxdvb_satconf_class,
  .ic_class      = "linuxdvb_satconf_4port",
  .ic_doc        = tvh_doc_linuxdvb_satconf_class,
  .ic_caption    = N_("TV Adapters - SatConfig - 4-Port"),
  .ic_properties = (const property_t[]) {
    {
      .type     = PT_STR,
      .id       = "network_aa",
      .name     = N_("AA"),
      .desc     = N_("Network for port AA."),
      .islist   = 1,
      .get      = linuxdvb_satconf_class_network_get0,
      .set      = linuxdvb_satconf_class_network_set0,
      .list     = linuxdvb_satconf_class_network_enum,
      .rend     = linuxdvb_satconf_class_network_rend0,
      .opts     = PO_NOSAVE,
    },
    {
      .type     = PT_STR,
      .id       = "network_ab",
      .name     = N_("AB"),
      .desc     = N_("Network for port AB."),
      .islist   = 1,
      .get      = linuxdvb_satconf_class_network_get1,
      .set      = linuxdvb_satconf_class_network_set1,
      .list     = linuxdvb_satconf_class_network_enum,
      .rend     = linuxdvb_satconf_class_network_rend1,
      .opts     = PO_NOSAVE,
    },
    {
      .type     = PT_STR,
      .id       = "network_ba",
      .name     = N_("BA"),
      .desc     = N_("Network for port BA."),
      .islist   = 1,
      .get      = linuxdvb_satconf_class_network_get2,
      .set      = linuxdvb_satconf_class_network_set2,
      .list     = linuxdvb_satconf_class_network_enum,
      .rend     = linuxdvb_satconf_class_network_rend2,
      .opts     = PO_NOSAVE,
    },
    {
      .type     = PT_STR,
      .id       = "network_bb",
      .name     = N_("BB"),
      .desc     = N_("Network for port BB."),
      .islist   = 1,
      .get      = linuxdvb_satconf_class_network_get3,
      .set      = linuxdvb_satconf_class_network_set3,
      .list     = linuxdvb_satconf_class_network_enum,
      .rend     = linuxdvb_satconf_class_network_rend3,
      .opts     = PO_NOSAVE,
    },
    {}
  }
};

/*
 * Unicable (EN50494)
 */
static const void *
linuxdvb_satconf_class_en50494_id_get ( void *p )
{
  linuxdvb_satconf_t *ls = p;
  linuxdvb_satconf_ele_t *lse = TAILQ_FIRST(&ls->ls_elements);
  return &(((linuxdvb_en50494_t*)lse->lse_en50494)->le_id);
}

static int
linuxdvb_satconf_class_en50494_id_set
  ( void *p, const void *v )
{
  linuxdvb_satconf_t *ls = p;
  linuxdvb_satconf_ele_t *lse;
  TAILQ_FOREACH(lse, &ls->ls_elements, lse_link)
    (((linuxdvb_en50494_t*)lse->lse_en50494)->le_id) = *(uint16_t*)v;
  return 1;
}

static const void *
linuxdvb_satconf_class_en50494_pin_get ( void *p )
{
  linuxdvb_satconf_t *ls = p;
  linuxdvb_satconf_ele_t *lse = TAILQ_FIRST(&ls->ls_elements);
  return &(((linuxdvb_en50494_t*)lse->lse_en50494)->le_pin);
}

static int
linuxdvb_satconf_class_en50494_pin_set
  ( void *p, const void *v )
{
  linuxdvb_satconf_t *ls = p;
  linuxdvb_satconf_ele_t *lse;
  TAILQ_FOREACH(lse, &ls->ls_elements, lse_link)
    (((linuxdvb_en50494_t*)lse->lse_en50494)->le_pin) = *(uint16_t*)v;
  return 1;
}

static const void *
linuxdvb_satconf_class_en50494_freq_get ( void *p )
{
  linuxdvb_satconf_t *ls = p;
  linuxdvb_satconf_ele_t *lse = TAILQ_FIRST(&ls->ls_elements);
  return &(((linuxdvb_en50494_t*)lse->lse_en50494)->le_frequency);
}

static int
linuxdvb_satconf_class_en50494_freq_set
  ( void *p, const void *v )
{
  linuxdvb_satconf_t *ls = p;
  linuxdvb_satconf_ele_t *lse;
  TAILQ_FOREACH(lse, &ls->ls_elements, lse_link)
    (((linuxdvb_en50494_t*)lse->lse_en50494)->le_frequency) = *(uint16_t*)v;
  return 1;
}

static const void *
linuxdvb_satconf_class_en50494_group_get ( void *p )
{
  linuxdvb_satconf_t *ls = p;
  linuxdvb_satconf_ele_t *lse = TAILQ_FIRST(&ls->ls_elements);
  return &(((linuxdvb_en50494_t*)lse->lse_en50494)->le_group_id);
}

static int
linuxdvb_satconf_class_en50494_group_set
  ( void *p, const void *v )
{
  linuxdvb_satconf_t *ls = p;
  linuxdvb_satconf_ele_t *lse;
  uint16_t new_group = *(uint16_t*)v;

  TAILQ_FOREACH(lse, &ls->ls_elements, lse_link)
    (((linuxdvb_en50494_t*)lse->lse_en50494)->le_group_id) = new_group;
  return 1;
}

static const void *
linuxdvb_satconf_class_en50494_master_get ( void *p )
{
  linuxdvb_satconf_t *ls = p;
  linuxdvb_satconf_ele_t *lse = TAILQ_FIRST(&ls->ls_elements);
  return &(((linuxdvb_en50494_t*)lse->lse_en50494)->le_is_master);
}

static int
linuxdvb_satconf_class_en50494_master_set
  ( void *p, const void *v )
{
  linuxdvb_satconf_t *ls = p;
  linuxdvb_satconf_ele_t *lse;

  TAILQ_FOREACH(lse, &ls->ls_elements, lse_link)
    (((linuxdvb_en50494_t*)lse->lse_en50494)->le_is_master) = *(int*)v;
  return 1;
}

/* the descriptions of a Unicable group and its master, for both Unicable
 * satconf classes; the element classes have the same (linuxdvb_en50494.c:
 * xgettext takes the strings to translate from the .c files) */
#define LINUXDVB_UNICABLE_GROUP_DESC \
  N_("Unicable elements in the same group share one cable: their " \
     "commands are sent one at a time, those of the slaves through the " \
     "tuner of a master. None = no group.")
#define LINUXDVB_UNICABLE_MASTER_DESC \
  N_("This tuner can send the Unicable commands for the " \
     "members of its group. Of several masters of a group the one " \
     "with the lowest number that can send does: its tuner is enabled, " \
     "its cable is on the group (not switched to another element) and it " \
     "runs no blindscan. A master stays on while a slave of its group " \
     "receives, also with power save. Without a master that can send, a " \
     "slave sends itself. A master on an RF input of a Neumo card is left " \
     "out: its demod may listen on another input.")

const idclass_t linuxdvb_satconf_en50494_class =
{
  .ic_super      = &linuxdvb_satconf_class,
  .ic_class      = "linuxdvb_satconf_en50494",
  .ic_doc        = tvh_doc_linuxdvb_satconf_class,
  .ic_caption    = N_("TV Adapters - SatConfig - EN50494/UniCable I"),
  .ic_properties = (const property_t[]) {
    {
      .type     = PT_U16,
      .id       = "id",
      .name     = N_("SCR (ID)"),
      .desc     = N_("SCR (Satellite Channel Router) ID."),
      .get      = linuxdvb_satconf_class_en50494_id_get,
      .set      = linuxdvb_satconf_class_en50494_id_set,
      .list     = linuxdvb_en50494_id_list,
      .opts     = PO_NOSAVE,
    },
    {
      .type     = PT_U16,
      .id       = "frequency",
      .name     = N_("Frequency (MHz)"),
      .desc     = N_("User Band Frequency (in MHz)."),
      .get      = linuxdvb_satconf_class_en50494_freq_get,
      .set      = linuxdvb_satconf_class_en50494_freq_set,
      .opts     = PO_NOSAVE,
    },
    {
      .type     = PT_U16,
      .id       = "pin",
      .name     = N_("PIN"),
      .desc     = N_("PIN."),
      .get      = linuxdvb_satconf_class_en50494_pin_get,
      .set      = linuxdvb_satconf_class_en50494_pin_set,
      .list     = linuxdvb_en50494_pin_list,
      .opts     = PO_NOSAVE,
    },
    {
      .type     = PT_U16,
      .id       = "unicable_group",
      .name     = N_("Unicable group"),
      .desc     = LINUXDVB_UNICABLE_GROUP_DESC,
      .get      = linuxdvb_satconf_class_en50494_group_get,
      .set      = linuxdvb_satconf_class_en50494_group_set,
      .list     = linuxdvb_en50494_group_list,
      .opts     = PO_NOSAVE | PO_ADVANCED,
    },
    {
      .type     = PT_BOOL,
      .id       = "is_master",
      .name     = N_("Unicable master"),
      .desc     = LINUXDVB_UNICABLE_MASTER_DESC,
      .get      = linuxdvb_satconf_class_en50494_master_get,
      .set      = linuxdvb_satconf_class_en50494_master_set,
      .opts     = PO_NOSAVE | PO_ADVANCED,
    },
    {
      .type     = PT_STR,
      .id       = "network_a",
      .name     = N_("Network A"),
      .desc     = N_("Network for port A."),
      .islist   = 1,
      .get      = linuxdvb_satconf_class_network_get0,
      .set      = linuxdvb_satconf_class_network_set0,
      .list     = linuxdvb_satconf_class_network_enum,
      .rend     = linuxdvb_satconf_class_network_rend0,
      .opts     = PO_NOSAVE,
    },
    {
      .type     = PT_STR,
      .id       = "network_b",
      .name     = N_("Network B"),
      .desc     = N_("Network for port B."),
      .islist   = 1,
      .get      = linuxdvb_satconf_class_network_get1,
      .set      = linuxdvb_satconf_class_network_set1,
      .list     = linuxdvb_satconf_class_network_enum,
      .rend     = linuxdvb_satconf_class_network_rend1,
      .opts     = PO_NOSAVE,
    },
    {}
  }
};

const idclass_t linuxdvb_satconf_en50607_class =
{
  .ic_super      = &linuxdvb_satconf_class,
  .ic_class      = "linuxdvb_satconf_en50607",
  .ic_doc        = tvh_doc_linuxdvb_satconf_class,
  .ic_caption    = N_("TV Adapters - SatConfig - EN50607/UniCable II"),
  .ic_properties = (const property_t[]) {
    {
      .type     = PT_U16,
      .id       = "id",
      .name     = N_("SCR (ID)"),
      .desc     = N_("SCR (Satellite Channel Router) ID."),
      .get      = linuxdvb_satconf_class_en50494_id_get,
      .set      = linuxdvb_satconf_class_en50494_id_set,
      .list     = linuxdvb_en50607_id_list,
      .opts     = PO_NOSAVE,
    },
    {
      .type     = PT_U16,
      .id       = "frequency",
      .name     = N_("Frequency (MHz)"),
      .desc     = N_("User Band Frequency (in MHz)."),
      .get      = linuxdvb_satconf_class_en50494_freq_get,
      .set      = linuxdvb_satconf_class_en50494_freq_set,
      .opts     = PO_NOSAVE,
    },
    {
      .type     = PT_U16,
      .id       = "pin",
      .name     = N_("PIN"),
      .desc     = N_("PIN."),
      .get      = linuxdvb_satconf_class_en50494_pin_get,
      .set      = linuxdvb_satconf_class_en50494_pin_set,
      .list     = linuxdvb_en50494_pin_list,
      .opts     = PO_NOSAVE,
    },
    {
      .type     = PT_U16,
      .id       = "unicable_group",
      .name     = N_("Unicable group"),
      .desc     = LINUXDVB_UNICABLE_GROUP_DESC,
      .get      = linuxdvb_satconf_class_en50494_group_get,
      .set      = linuxdvb_satconf_class_en50494_group_set,
      .list     = linuxdvb_en50494_group_list,
      .opts     = PO_NOSAVE | PO_ADVANCED,
    },
    {
      .type     = PT_BOOL,
      .id       = "is_master",
      .name     = N_("Unicable master"),
      .desc     = LINUXDVB_UNICABLE_MASTER_DESC,
      .get      = linuxdvb_satconf_class_en50494_master_get,
      .set      = linuxdvb_satconf_class_en50494_master_set,
      .opts     = PO_NOSAVE | PO_ADVANCED,
    },
    {
      .type     = PT_STR,
      .id       = "network_a",
      .name     = N_("Network A"),
      .desc     = N_("Network for port A."),
      .islist   = 1,
      .get      = linuxdvb_satconf_class_network_get0,
      .set      = linuxdvb_satconf_class_network_set0,
      .list     = linuxdvb_satconf_class_network_enum,
      .rend     = linuxdvb_satconf_class_network_rend0,
      .opts     = PO_NOSAVE,
    },
    {
      .type     = PT_STR,
      .id       = "network_b",
      .name     = N_("Network B"),
      .desc     = N_("Network for port B."),
      .islist   = 1,
      .get      = linuxdvb_satconf_class_network_get1,
      .set      = linuxdvb_satconf_class_network_set1,
      .list     = linuxdvb_satconf_class_network_enum,
      .rend     = linuxdvb_satconf_class_network_rend1,
      .opts     = PO_NOSAVE,
    },
    {
      .type     = PT_STR,
      .id       = "network_c",
      .name     = N_("Network C"),
      .desc     = N_("Network for port C."),
      .islist   = 1,
      .get      = linuxdvb_satconf_class_network_get2,
      .set      = linuxdvb_satconf_class_network_set2,
      .list     = linuxdvb_satconf_class_network_enum,
      .rend     = linuxdvb_satconf_class_network_rend2,
      .opts     = PO_NOSAVE,
    },
    {
      .type     = PT_STR,
      .id       = "network_d",
      .name     = N_("Network D"),
      .desc     = N_("Network for port D."),
      .islist   = 1,
      .get      = linuxdvb_satconf_class_network_get3,
      .set      = linuxdvb_satconf_class_network_set3,
      .list     = linuxdvb_satconf_class_network_enum,
      .rend     = linuxdvb_satconf_class_network_rend3,
      .opts     = PO_NOSAVE,
    },
    {}
  }
};

/*
 * Advanced
 */
const idclass_t linuxdvb_satconf_advanced_class =
{
  .ic_super      = &linuxdvb_satconf_class,
  .ic_class      = "linuxdvb_satconf_advanced",
  .ic_doc        = tvh_doc_linuxdvb_satconf_class,
  .ic_caption    = N_("TV Adapters - SatConfig - Advanced"),
  .ic_get_childs = linuxdvb_satconf_class_get_childs,
  .ic_properties = (const property_t[]) {
    {
      .type     = PT_INT,
      .id       = "orbital_pos",
      .name     = N_("Orbital positions"),
      .desc     = N_("Orbital positions."),
      .get      = linuxdvb_satconf_class_orbitalpos_get,
      .set      = linuxdvb_satconf_class_orbitalpos_set,
      .intextra = INTEXTRA_RANGE(0, LINUXDVB_ORBITAL_POS_MAX, 1),
    },
    {
      .type     = PT_BOOL,
      .id       = "switch_rotor",
      .name     = N_("Switch before rotor"),
      .desc     = N_("If the DiseqC switch is located before the rotor "
                     "(i.e. tuner - switch - rotor), enable this."),
      .off      = offsetof(linuxdvb_satconf_t, ls_switch_rotor),
      .opts     = PO_ADVANCED,
    },
    {
      .type     = PT_U32,
      .id       = "max_rotor_move",
      .name     = N_("Rotor initialization time (seconds)"),
      .desc     = N_("Upon start, Tvheadend doesn't know the last rotor "
                     "position. This value defines the initial rotor "
                     "movement. Tvheadend waits the specified time when "
                     "the first movement is requested."),
      .off      = offsetof(linuxdvb_satconf_t, ls_max_rotor_move),
      .opts     = PO_ADVANCED,
      .def.u32  = 120
    },
    {
      .type     = PT_U32,
      .id       = "min_rotor_move",
      .name     = N_("Minimum rotor time (seconds)"),
      .desc     = N_("The minimum delay after the rotor movement "
                     "command is sent."),
      .off      = offsetof(linuxdvb_satconf_t, ls_min_rotor_move),
      .opts     = PO_ADVANCED,
    },
    {
      .type     = PT_DBL,
      .id       = "site_lat",
      .name     = N_("Site latitude"),
      .desc     = N_("Site latitude."),
      .off      = offsetof(linuxdvb_satconf_t, ls_site_lat),
      .opts     = PO_ADVANCED,
    },
    {
      .type     = PT_DBL,
      .id       = "site_lon",
      .name     = N_("Site longitude"),
      .desc     = N_("Site longitude."),
      .off      = offsetof(linuxdvb_satconf_t, ls_site_lon),
      .opts     = PO_ADVANCED,
    },
    {
      .type     = PT_BOOL,
      .id       = "site_lat_south",
      .name     = N_("Southern hemisphere (latitude direction)"),
      .desc     = N_("Southern hemisphere (latitude direction)."),
      .off      = offsetof(linuxdvb_satconf_t, ls_site_lat_south),
      .opts     = PO_ADVANCED,
      .def.i    = 0
    },
    {
      .type     = PT_BOOL,
      .id       = "site_lon_west",
      .name     = N_("Western hemisphere (latitude direction)"),
      .desc     = N_("Western hemisphere (latitude direction)."),
      .off      = offsetof(linuxdvb_satconf_t, ls_site_lon_west),
      .opts     = PO_ADVANCED,
      .def.i    = 0
    },
    {
      .type     = PT_INT,
      .id       = "site_altitude",
      .name     = N_("Altitude (meters)"),
      .desc     = N_("Altitude (in meters)."),
      .off      = offsetof(linuxdvb_satconf_t, ls_site_altitude),
      .opts     = PO_ADVANCED,
      .def.i    = 0
    },
    {
      .type     = PT_STR,
      .id       = "external_cmd",
      .name     = N_("External rotor command"),
      .desc     = N_("Command that moves the dish. It is run with the position, "
                     "the longitude of the satellite and the motor angle, and "
                     "prints how many seconds the move takes, or 0 if the dish "
                     "is already there. It has 10 seconds to answer, and an "
                     "answer that is not a number means that the dish cannot go "
                     "there. When the time of the move is over it is run again: "
                     "if the dish has not arrived, the command should send it "
                     "off again and print the time that is left. A command that "
                     "never prints 0 is not asked again after a few moves, and "
                     "only the time it prints counts. Run with the word 'where' "
                     "alone, the command must not move the dish; it prints the "
                     "position the dish stands at, or -1 if it stands at none "
                     "of them."),
      .off      = offsetof(linuxdvb_satconf_t, ls_rotor_extcmd),
      .notify   = linuxdvb_satconf_class_extcmd_notify,
      .opts     = PO_ADVANCED,
      .def.i    = 0
    },
    {
      .type     = PT_U32,
      .id       = "motor_rate",
      .name     = N_("Motor rate (milliseconds/deg)"),
      .desc     = N_("Motor rate (in milliseconds/deg)."),
      .off      = offsetof(linuxdvb_satconf_t, ls_motor_rate),
    },
    {}
  }
};


/* **************************************************************************
 * Types
 * *************************************************************************/

/* Types/classes */
static struct linuxdvb_satconf_type linuxdvb_satconf_types[] = {
  {
    .type   = "simple",
    .name   = N_("Universal LNB only"),
    .idc    = &linuxdvb_satconf_lnbonly_class,
    .ports  = 1,
    .enable = 1,
  },
  {
    .type   = "2port",
    .name   = N_("2-Port switch (universal LNB)"),
    .idc    = &linuxdvb_satconf_2port_class,
    .ports  = 2,
    .enable = 1,
  },
  {
    .type   = "4port",
    .name   = N_("4-Port switch (universal LNB)"),
    .idc    = &linuxdvb_satconf_4port_class,
    .ports  = 4,
    .enable = 1,
  },
  {
    .type   = "en50494",
    .name   = N_("Unicable I switch (universal LNB)"),
    .idc    = &linuxdvb_satconf_en50494_class,
    .ports  = 2,
    .enable = 1,
  },
  {
    .type   = "en50607",
    .name   = N_("Unicable II switch (universal LNB)"),
    .idc    = &linuxdvb_satconf_en50607_class,
    .ports  = 4,
    .enable = 1,
  },
  {
    .type   = "advanced",
    .name   = N_("Advanced (non-universal LNBs, rotors, etc.)"),
    .idc    = &linuxdvb_satconf_advanced_class,
    .ports  = 0,
    .enable = 0,
  },
};

/* Find type (with default) */
static struct linuxdvb_satconf_type *
linuxdvb_satconf_type_find ( const char *type )
{
  int i;
  for (i = 0; i < ARRAY_SIZE(linuxdvb_satconf_types); i++)
    if (!strcmp(type ?: "", linuxdvb_satconf_types[i].type))
      return linuxdvb_satconf_types+i;
  return linuxdvb_satconf_types;
}

/* List of types */
htsmsg_t *
linuxdvb_satconf_type_list ( void *p, const char *lang )
{
  int i;
  htsmsg_t *e, *m = htsmsg_create_list();
  for (i = 0; i < ARRAY_SIZE(linuxdvb_satconf_types); i++) {
    e = htsmsg_create_map();
    htsmsg_add_str(e, "key", linuxdvb_satconf_types[i].type);
    htsmsg_add_str(e, "val", linuxdvb_satconf_types[i].name);
    htsmsg_add_msg(m, NULL, e);
  }
  return m;
}

/*
 * Frontend callbacks
 */

/* the way the satconf receives the mux: through a rotor or a fixed dish */
int
linuxdvb_satconf_get_path
  ( linuxdvb_satconf_t *ls, mpegts_mux_t *mm )
{
  linuxdvb_satconf_ele_t *lse = linuxdvb_satconf_find_ele(ls, mm, MM_PATH_NONE);
  return lse ? linuxdvb_path_of_ele(lse) : MM_PATH_NONE;
}

int
linuxdvb_satconf_get_priority
  ( linuxdvb_satconf_t *ls, mpegts_mux_t *mm )
{
  linuxdvb_satconf_ele_t *lse = linuxdvb_satconf_find_ele(ls, mm, MM_PATH_NONE);
  return lse ? lse->lse_priority : 0;
}

void
linuxdvb_satconf_post_stop_mux
  ( linuxdvb_satconf_t *ls )
{
  linuxdvb_satconf_ele_t *lse = ls->ls_diseqc_lse;

  ls->ls_mmi = NULL;
  ls->ls_mmi_lse = NULL;
  ls->ls_drive = NULL;
  ls->ls_diseqc_orphan = 0;
  /* a DiSEqC wait counts while its timer runs: the tune it went on with
   * after its end can have returned before it was over (an RF input to
   * try again, a failure). Nothing waits then - the power save and the
   * close of the device would wait for it for ever; it ends as its timer
   * would without a mux: the rotor is where it went, a polarizer command
   * is not waited for */
  if (ls->ls_active_diseqc && !mtimer_armed(&ls->ls_diseqc_timer)) {
    if (lse && ls->ls_active_diseqc == lse->lse_rotor)
      lse->lse_rotor->ld_post(lse->lse_rotor, ls, lse);
    else if (lse && lse->lse_lnb && ls->ls_active_diseqc == (linuxdvb_diseqc_t *)lse->lse_lnb)
      linuxdvb_lnb_polarizer_cancel(lse->lse_lnb);
    ls->ls_active_diseqc = NULL;
    ls->ls_diseqc_lse = NULL;
    ls->ls_diseqc_again = 0;
  }
  /* no other try for the RF input of a mux that is gone */
  mtimer_disarm(&ls->ls_rf_timer);
  ls->ls_rf_retries = 0;
}

/* a pending DiSEqC wait ends without going on: its timer would tune the mux
 * started now with the element of the one before (a rotor or polarizer of
 * that one on its way) */
static void
linuxdvb_satconf_cancel_diseqc ( linuxdvb_satconf_t *ls )
{
  linuxdvb_satconf_ele_t *lse = ls->ls_diseqc_lse;

  mtimer_disarm(&ls->ls_diseqc_timer);
  if (lse && lse->lse_lnb && ls->ls_active_diseqc == (linuxdvb_diseqc_t *)lse->lse_lnb)
    linuxdvb_lnb_polarizer_cancel(lse->lse_lnb);
  ls->ls_active_diseqc = NULL;
  ls->ls_diseqc_lse = NULL;
  ls->ls_diseqc_again = 0;
  ls->ls_diseqc_orphan = 0;
}

/* where the dish of the satconf stands is not known: the next tune through
 * a rotor sends it to its position (an external command finds it there,
 * or drives it back) */
void
linuxdvb_satconf_rotor_unknown ( linuxdvb_satconf_t *ls )
{
  ls->ls_last_orbital_pos = 0;
  ls->ls_last_rotor_slot = 0;
  ls->ls_last_queued_pos = 0;
  ls->ls_last_queued_slot = 0;
  ls->ls_rotor_arrival = 0;
  ls->ls_ext_check = 0;
}

/* ... because the device it was sent through goes: a rotor fed by the LNB
 * voltage stops on its way (linuxdvb_rotor_feed_lost) */
void
linuxdvb_satconf_wait_feed_lost ( linuxdvb_satconf_t *ls )
{
  linuxdvb_satconf_ele_t *lse = ls->ls_diseqc_lse;

  if (ls->ls_active_diseqc == NULL)
    return;
  if (lse && lse->lse_rotor && ls->ls_active_diseqc == lse->lse_rotor)
    linuxdvb_rotor_feed_lost(lse->lse_rotor, ls);
  linuxdvb_satconf_cancel_diseqc(ls);
}

/* ... because the path is set up anew, through lfe (the start of a mux, a
 * blindscan). Through the tuner the wait was sent through: no more. Through
 * another one (the wait was the master's and the mux goes to a slave that
 * sets the input up, or the other way round): that tuner's device, kept
 * open for the wait, feeds the LNB no more - it closes, else its idle demod
 * holds the RF input and the new one's reservation is told "busy" for good */
static void
linuxdvb_satconf_end_wait ( linuxdvb_satconf_t *ls, linuxdvb_frontend_t *lfe )
{
  linuxdvb_frontend_t *holder = linuxdvb_satconf_wait_fe(ls);

  if (holder == NULL || holder == lfe) {
    linuxdvb_satconf_cancel_diseqc(ls);
    return;
  }
  linuxdvb_satconf_wait_feed_lost(ls);
#if ENABLE_LINUXDVB_NEUMO
  linuxdvb_frontend_wait_close(holder);
#endif
}

int
linuxdvb_satconf_power_save
  ( linuxdvb_satconf_t *ls )
{
  if (ls->ls_active_diseqc) /* wait for the timer to finish things */
    return 1;
#if ENABLE_LINUXDVB_NEUMO
  /* a blindscan has the demod of the tuner (through another frontend of it,
   * the device is one) or its RF input: the voltage would go off under the
   * slice it takes. Looked at again (the monitor), or done by the end of
   * the blindscan */
  if (ls->ls_frontend &&
      linuxdvb_frontend_blindscan_busy((linuxdvb_frontend_t *)ls->ls_frontend))
    return 1;
#endif
  mtimer_disarm(&ls->ls_diseqc_timer);
  if (ls->ls_frontend && ls->ls_lnb_poweroff) {
    linuxdvb_diseqc_set_volt(ls, -1);
    linuxdvb_satconf_reset(ls);
  }
  return 0;
}

/*
 * Tuning the mux through the way would move the dish: its rotor went
 * somewhere else last, or it was not moved from here yet (where it stands
 * is not known then)
 */
int
linuxdvb_satconf_dish_elsewhere
  ( linuxdvb_satconf_t *ls, mpegts_mux_t *mm, int path )
{
  linuxdvb_satconf_ele_t *lse = linuxdvb_satconf_find_ele(ls, mm, path);

  return lse && lse->lse_rotor && !linuxdvb_rotor_positioned(lse->lse_rotor, ls);
}

/*
 * nomove: for a start that does not move the dish (SUBSCRIPTION_NOMOVE) -
 * no rotor time, and the external rotor command is not asked for it (the
 * command moves the dish when it does not stand there)
 */
int
linuxdvb_satconf_get_grace
  ( linuxdvb_satconf_t *ls, mpegts_mux_t *mm, int nomove )
{
  linuxdvb_satconf_ele_t *lse = linuxdvb_satconf_find_ele(ls, mm, MM_PATH_NONE);
  if (lse == NULL)
    return 0;

  int i, r = 10;
  linuxdvb_diseqc_t      *lds[] = {
    (linuxdvb_diseqc_t*)lse->lse_en50494,
    (linuxdvb_diseqc_t*)lse->lse_switch,
    (linuxdvb_diseqc_t*)lse->lse_rotor,
    (linuxdvb_diseqc_t*)lse->lse_lnb
  };

  /* Add diseqc delay (the LNB: the time its polarizer takes) */
  for (i = 0; i < 4; i++) {
    if (nomove && lds[i] == (linuxdvb_diseqc_t*)lse->lse_rotor)
      continue;
    if (lds[i] && lds[i]->ld_grace)
      r += lds[i]->ld_grace(lds[i], (dvb_mux_t*)mm);
  }

  return r;
}

int
linuxdvb_satconf_start ( linuxdvb_satconf_t *ls, int delay, int vol )
{
  if (vol >= 0 && linuxdvb_diseqc_set_volt(ls, vol))
    return -1;

  if (ls->ls_last_tone_off != 1) {
    tvhtrace(LS_DISEQC, "initial tone off");
    if (ioctl(linuxdvb_satconf_fe_fd(ls), FE_SET_TONE, SEC_TONE_OFF)) {
      tvherror(LS_DISEQC, "failed to disable tone");
      return -1;
    }
    ls->ls_last_tone_off = 1;
  }
  /* the linuxdvb_diseqc_set_volt() fcn already sleeps for 15ms */
  if (delay > 15) {
    tvhtrace(LS_DISEQC, "initial sleep %dms", delay);
    tvh_safe_usleep((delay-15)*1000);
  }
  return 0;
}

static void linuxdvb_satconf_ele_tune_cb ( void *o );
#if ENABLE_LINUXDVB_NEUMO
static void linuxdvb_satconf_rf_retry_cb ( void *o );
#endif

/* FE_SET_RF_INPUT answered "busy": try again this often, this far apart */
#define LINUXDVB_RF_RETRIES  8
#define LINUXDVB_RF_RETRY_MS 250

static int
linuxdvb_satconf_ele_tune ( linuxdvb_satconf_ele_t *lse )
{
  int r, i, vol, pol, band, freq;
  uint32_t f;
  linuxdvb_satconf_t *ls = lse->lse_parent;

  /* Get beans in a row */
  mpegts_mux_instance_t *mmi   = ls->ls_mmi;

  if (mmi == NULL && ls->ls_active_diseqc) {
    linuxdvb_frontend_t *holder = linuxdvb_satconf_wait_fe(ls);

    /* handle the rotor position update */
    if (ls->ls_active_diseqc == lse->lse_rotor)
      lse->lse_rotor->ld_post(lse->lse_rotor, ls, lse);
    else if (lse->lse_lnb && ls->ls_active_diseqc == (linuxdvb_diseqc_t *)lse->lse_lnb)
      linuxdvb_lnb_polarizer_cancel(lse->lse_lnb);
    ls->ls_active_diseqc = NULL;
    ls->ls_diseqc_lse = NULL;
    ls->ls_diseqc_orphan = 0;
    /* the device the wait was sent through stayed open for it: now what the
     * stop of the mux left. The satconf's own tuner: the power save of its
     * LNB. A slave that had set the input up: its idle device closes, which
     * switches the LNB off (the satconf's own tuner sent nothing and may be
     * closed) */
    if (holder == (linuxdvb_frontend_t *)ls->ls_frontend)
      linuxdvb_satconf_power_save(ls);
    if (holder)
      linuxdvb_frontend_diseqc_done(holder);
    return 0;
  }
  /* the mux stopped while a timer was pending: nothing to tune */
  if (mmi == NULL)
    return 0;

  linuxdvb_frontend_t   *lfe   = (linuxdvb_frontend_t*)(ls->ls_drive ?: ls->ls_frontend);
  dvb_mux_t             *lm    = (dvb_mux_t*)mmi->mmi_mux;
  linuxdvb_diseqc_t     *lds[] = {
    ls->ls_switch_rotor ? (linuxdvb_diseqc_t*)lse->lse_switch :
                          (linuxdvb_diseqc_t*)lse->lse_rotor,
    ls->ls_switch_rotor ? (linuxdvb_diseqc_t*)lse->lse_rotor  :
                          (linuxdvb_diseqc_t*)lse->lse_switch,
    (linuxdvb_diseqc_t*)lse->lse_en50494,
    (linuxdvb_diseqc_t*)lse->lse_lnb
  };

#if ENABLE_LINUXDVB_NEUMO
  /*
   * RF Input selection (Neumo DVB driver): the RF input of a virtual
   * frontend (-1 = the frontend has none, the driver default stays)
   */
  int8_t rf_input_to_use = lfe->lfe_rf_input;

  tvhtrace(LS_DISEQC, "tune: lfe_rf_input=%d, neumo_supported=%d",
           lfe->lfe_rf_input, lfe->lfe_neumo_supported);

  /* the device closed to give a slave's reservation back: open it again */
  if (linuxdvb_frontend_rf_port(lfe) && lfe->lfe_fe_fd <= 0 &&
      linuxdvb_frontend_rf_input_reopen(lfe))
    return -1;

  /* Only attempt RF input selection if Neumo driver is supported and RF input is specified */
  if (linuxdvb_frontend_rf_port(lfe) && lfe->lfe_fe_fd > 0) {
    /* Set RF input (Unicable: DiSEqC from slaves too). An idle demod that
     * still holds the input - the last tuner on it stopped and the next
     * mux, of the other band or polarisation, starts at once; a tune
     * stopped in its rotor or polarizer wait - is closed and the input
     * reserved again: as a slave the tuner may not change the voltage or
     * the tone, it would listen to the wrong band */
    int unicable = lse->lse_en50494 ? 1 : 0, again, closed;
    int rf_result = linuxdvb_frontend_rf_input_reserve(lfe, unicable,
                      ls->ls_rf_retries < LINUXDVB_RF_RETRIES, &again, &closed);
    int rf_errno = errno;
    if (again) {
      ls->ls_rf_retries++;
      tvhdebug(LS_DISEQC, "RF input %d still held by an idle tuner (%d device(s) closed now), "
               "trying again (%d/%d)", rf_input_to_use, closed, ls->ls_rf_retries,
               LINUXDVB_RF_RETRIES);
      mtimer_arm_rel(&ls->ls_rf_timer, linuxdvb_satconf_rf_retry_cb, ls,
                     ms2mono(LINUXDVB_RF_RETRY_MS));
      return 0;
    }
    /* FE_SET_RF_INPUT returns enum fe_ioctl_result. Unless it succeeded, the
     * driver did not switch: the demod would still listen on the previous RF
     * input (another LNB/satellite), so the tune must not go on */
    switch (rf_result) {
    case FE_RESERVATION_MASTER:
      /* the input was free: the driver turned voltage and tone off, a
       * DiSEqC switch may have lost its position - send everything again */
      ls->ls_last_switch = NULL;
      ls->ls_last_toneburst = 0;
      /* fall through */
    case FE_RESERVATION_SLAVE:
      /* RF input changed: the driver turned voltage/tone off on the old one,
       * so re-apply them even if they look unchanged; a slave must send its
       * FE_SET_VOLTAGE too, the driver decides (veto) */
      ls->ls_last_vol = 0;
      ls->ls_last_tone_off = 0;
      /* fall through */
    case FE_RESERVATION_UNCHANGED:
      tvhtrace(LS_DISEQC, "set RF input %d (unicable=%d, result=%d)",
               rf_input_to_use, unicable, rf_result);
      /* Signal frontend to include DTV_SET_SEC_CONFIGURED in tune */
      lfe->lfe_sec_configured = 1;
      ls->ls_rf_retries = 0;
      break;
    case FE_RESERVATION_NOT_SUPPORTED:
      /* this demod has no RF input selection: tune as without it */
      tvhtrace(LS_DISEQC, "RF input selection not supported, tuning without");
      break;
    case FE_RESERVATION_RETRY:
      /* RF input busy (e.g. its master demod has not configured it yet) */
      if (++ls->ls_rf_retries <= LINUXDVB_RF_RETRIES) {
        tvhdebug(LS_DISEQC, "RF input %d busy, trying again (%d/%d)",
                 rf_input_to_use, ls->ls_rf_retries, LINUXDVB_RF_RETRIES);
        mtimer_arm_rel(&ls->ls_rf_timer, linuxdvb_satconf_rf_retry_cb, ls,
                       ms2mono(LINUXDVB_RF_RETRY_MS));
        return 0;
      }
      tvherror(LS_DISEQC, "RF input %d still busy, tuning failed", rf_input_to_use);
      return -1;
    default:
      /* FE_RESERVATION_FAILED, RELEASED (only for a release request), errors */
      tvherror(LS_DISEQC, "FE_SET_RF_INPUT %d failed: result=%d%s%s", rf_input_to_use,
               rf_result, rf_result < 0 ? ", " : "", rf_result < 0 ? strerror(rf_errno) : "");
      return -1;
    }
  }
#endif

  if (lse->lse_lnb) {
    pol  = lse->lse_lnb->lnb_pol (lse->lse_lnb, lm) & 0x1;
    band = lse->lse_lnb->lnb_band(lse->lse_lnb, lm) & 0x1;
    freq = lse->lse_lnb->lnb_freq(lse->lse_lnb, lm);
  } else {
    tvherror(LS_LINUXDVB, "LNB is not defined!!!");
    return -1;
  }
  if (!lse->lse_en50494) {
    vol = pol;
    /* an LNB may need a fixed voltage (external polarizer) */
    if (lse->lse_lnb->lnb_vol && (r = lse->lse_lnb->lnb_vol(lse->lse_lnb, lm)) >= 0)
      vol = r;
  } else {
    vol  = 0; /* 13V */
  }

#if ENABLE_LINUXDVB_NEUMO
  /* the driver's slave on an input another tuner set up and uses now (its
   * setup fits the mux, linuxdvb_frontend_is_enabled() saw to it): voltage,
   * tone and switch are the master's - nothing to send, the driver refuses
   * a change (the tone off before DiSEqC fails the tune). With Unicable each
   * tuner sends for its own user band */
  if (lfe->lfe_rf_slave && !lse->lse_en50494 && linuxdvb_frontend_rf_input_others(lfe) > 0) {
    tvhdebug(LS_DISEQC, "RF input %d is set up by another tuner: tuning as its slave, "
             "no LNB or DiSEqC commands", lfe->lfe_rf_input);
    return linuxdvb_frontend_tune1(lfe, mmi, freq);
  }
#endif

  /*
   * Disable tone (en50494 don't use tone)
   * The 22khz tone is used for signalling band (universal LNB)
   * and also for the DiseqC commands. It's necessary to turn
   * tone off before communication with DiseqC devices.
   */

  if (!lse->lse_en50494 || lse->lse_switch || lse->lse_rotor) {
    if (ls->ls_diseqc_full) {
      ls->ls_last_tone_off = 0; /* force */
      if (linuxdvb_satconf_start(ls, 0, vol))
        return -1;
    }
  }

  /* Diseqc */  
  ls->ls_active_diseqc = NULL;
  ls->ls_diseqc_lse = NULL;
  for (i = ls->ls_diseqc_idx; i < ARRAY_SIZE(lds); i++) {
    if (!lds[i]) continue;
    ls->ls_diseqc_again = 0;
    r = lds[i]->ld_tune(lds[i], lm, ls, lse, vol, pol, band, freq);

    /* Error */
    if (r < 0) return r;

    /* Pending: the next device after the wait, or this one again (its
     * command did not answer yet, or is to say whether the dish has arrived) */
    if (r != 0) {
      ls->ls_active_diseqc = lds[i];
      ls->ls_diseqc_lse = lse;
      ls->ls_diseqc_fe = (mpegts_input_t *)lfe;
      if (lds[i] == lse->lse_rotor && ls->ls_diseqc_again != LINUXDVB_AGAIN_ANSWER)
        ls->ls_rotor_arrival = mclk() + sec2mono(r);
      /* the time the polarizer asks for is known only now: the grace time
       * had its answer only (linuxdvb_lnb_polarizer_grace) */
      if (lds[i] == (linuxdvb_diseqc_t *)lse->lse_lnb && !ls->ls_diseqc_again)
        mpegts_mux_grace_extend(mmi->mmi_mux, r);
      tvhtrace(LS_DISEQC, "waiting %d seconds to finish setup for %s", r, lds[i]->ld_type);
      mtimer_arm_rel(&ls->ls_diseqc_timer, linuxdvb_satconf_ele_tune_cb, lse, sec2mono(r));
      ls->ls_diseqc_idx = ls->ls_diseqc_again ? i : i + 1;
      ls->ls_diseqc_again = 0;
      return 0;
    }
  }

  /* Do post things (store position for rotor) */
  if (lse->lse_rotor)
    lse->lse_rotor->ld_post(lse->lse_rotor, ls, lse);

  /* LNB settings */
  /* EN50494 devices have another mechanism to select polarization */

  /* Set the voltage */
  if (linuxdvb_diseqc_set_volt(ls, vol))
    return -1;

  /* Set the tone (en50494 don't use tone) */
  if (!lse->lse_en50494) {
    if (ls->ls_last_tone_off != band + 1) {
      ls->ls_last_tone_off = 0;
      tvhtrace(LS_DISEQC, "set diseqc tone %s", band ? "on" : "off");
      if (ioctl(lfe->lfe_fe_fd, FE_SET_TONE, band ? SEC_TONE_ON : SEC_TONE_OFF)) {
        tvherror(LS_DISEQC, "failed to set diseqc tone (e=%s)", strerror(errno));
        return -1;
      }
      ls->ls_last_tone_off = band + 1;
      tvh_safe_usleep(20000); // Allow LNB to settle before tuning
    }
  }

  /* the mux of the wait is gone (linuxdvb_frontend_mux_instance_delete): the
   * LNB is set up for the tuner sharing it, this one tunes nothing - not that
   * tuner's mux, a failure of it would go to that tuner's stream; what the
   * stop of the mux left to the wait's end is done now */
  if (ls->ls_diseqc_orphan) {
    ls->ls_diseqc_orphan = 0;
    if (ls->ls_frontend)
      linuxdvb_frontend_diseqc_done((linuxdvb_frontend_t *)ls->ls_frontend);
    return 0;
  }

  /* Frontend */
  /* use en50494 tuning frequency, if needed (not channel frequency) */
  f = lse->lse_en50494
    ? ((linuxdvb_en50494_t*)lse->lse_en50494)->le_tune_freq
    : freq;
  return linuxdvb_frontend_tune1(lfe, mmi, f);
}

#if ENABLE_LINUXDVB_NEUMO
/* the tuning of a mux the LNB, the switch and the rotor read (they read
 * nothing else of it) */
static dvb_mux_t *
linuxdvb_satconf_blindscan_mux ( uint32_t freq, int vertical )
{
  dvb_mux_t *lm = calloc(1, sizeof(*lm));

  if (lm == NULL)
    return NULL;
  lm->lm_tuning.dmc_fe_type = DVB_TYPE_S;
  lm->lm_tuning.dmc_fe_delsys = DVB_SYS_DVBS2;
  lm->lm_tuning.dmc_fe_freq = freq;
  lm->lm_tuning.u.dmc_fe_qpsk.polarisation = vertical ? DVB_POLARISATION_VERTICAL
                                                     : DVB_POLARISATION_HORIZONTAL;
  lm->lm_tuning.u.dmc_fe_qpsk.symbol_rate = 22000000;
  return lm;
}

/* the frequency the demodulator gets for this one (the LNB's), and its band;
 * nothing is sent. 0 without an LNB */
uint32_t
linuxdvb_satconf_blindscan_if
  ( linuxdvb_satconf_ele_t *lse, uint32_t freq, int vertical, int *band )
{
  dvb_mux_t *lm;
  uint32_t f;

  if (lse->lse_lnb == NULL || (lm = linuxdvb_satconf_blindscan_mux(freq, vertical)) == NULL)
    return 0;
  if (band)
    *band = lse->lse_lnb->lnb_band(lse->lse_lnb, lm) & 0x1;
  f = lse->lse_lnb->lnb_freq(lse->lse_lnb, lm);
  free(lm);
  return f;
}

/*
 * The direction of the conversion of the RF path at f: 1 when a higher
 * transponder frequency is a higher one at the tuner, -1 when lower; 0
 * without an LNB. The LNB's (a C band LNB turns it round, two frequencies in
 * the band of f), and a Unicable I SCR turns it round once more: it mixes
 * with its oscillator above the LNB's frequency, user band = (T + 350) * 4 MHz
 * - LNB frequency (EN 50494; the tune computes it so, linuxdvb_en50494_freq0).
 * Unicable II does not (the blindscan through an Inverto 5520 found the
 * carriers where they are).
 */
int
linuxdvb_satconf_blindscan_ele_dir
  ( linuxdvb_satconf_ele_t *lse, uint32_t f, int vertical )
{
  uint32_t i0, i1;
  int b0, b1, dir;

  if (lse == NULL || lse->lse_lnb == NULL)
    return 0;
  i0 = linuxdvb_satconf_blindscan_if(lse, f, vertical, &b0);
  i1 = linuxdvb_satconf_blindscan_if(lse, f + 1000, vertical, &b1);
  if (b0 != b1) {
    i1 = i0;
    i0 = linuxdvb_satconf_blindscan_if(lse, f - 1000, vertical, NULL);
  }
  dir = i1 >= i0 ? 1 : -1;
  if (lse->lse_en50494 && linuxdvb_unicable_is_en50494(lse->lse_en50494->ld_type))
    dir = -dir;
  return dir;
}

/* the same for the RF path of mm (the side of the LNB its polarisation is
 * on: R with V, L with H - as a blindscan takes a circular transponder,
 * dvb_polarisation_same_side) */
int
linuxdvb_satconf_blindscan_dir ( linuxdvb_satconf_t *ls, mpegts_mux_t *mm )
{
  dvb_mux_t *lm = (dvb_mux_t *)mm;

  return linuxdvb_satconf_blindscan_ele_dir(linuxdvb_satconf_find_ele(ls, mm, MM_PATH_NONE),
           lm->lm_tuning.dmc_fe_freq,
           dvb_polarisation_same_side(lm->lm_tuning.u.dmc_fe_qpsk.polarisation,
                                      DVB_POLARISATION_VERTICAL));
}

/* the transponder frequency (kHz) the demodulator's tuned one is the one
 * of, after a tune of the element for f: f - but through Unicable II the
 * user band has the whole MHz of the command in its middle (up to 500 kHz
 * from f's; linuxdvb_en50494_t le_tune_if) */
uint32_t
linuxdvb_satconf_blindscan_ele_ref
  ( linuxdvb_satconf_ele_t *lse, uint32_t f, int vertical )
{
  linuxdvb_en50494_t *le;
  uint32_t req;
  int64_t d;

  if (lse == NULL || lse->lse_en50494 == NULL || lse->lse_lnb == NULL)
    return f;
  le = (linuxdvb_en50494_t *)lse->lse_en50494;
  if (le->le_tune_if == 0)
    return f;
  req = linuxdvb_satconf_blindscan_if(lse, f, vertical, NULL);
  d = (int64_t)le->le_tune_if - req;
  if (d < -600 || d > 600)        /* another tune since (a slave's) */
    return f;
  return (uint32_t)((int64_t)f + linuxdvb_satconf_blindscan_ele_dir(lse, f, vertical) * d);
}

/* the same for the tune of mm */
uint32_t
linuxdvb_satconf_blindscan_ref ( linuxdvb_satconf_t *ls, mpegts_mux_t *mm )
{
  dvb_mux_t *lm = (dvb_mux_t *)mm;

  return linuxdvb_satconf_blindscan_ele_ref(linuxdvb_satconf_find_ele(ls, mm, MM_PATH_NONE),
           lm->lm_tuning.dmc_fe_freq,
           dvb_polarisation_same_side(lm->lm_tuning.u.dmc_fe_qpsk.polarisation,
                                      DVB_POLARISATION_VERTICAL));
}

/* the RF input for a blindscan: a DiSEqC path needs it alone (the blindscan
 * made sure no other tuner uses it), with Unicable the others stay. 0: it
 * has it; -1: not to be had; else the input is still busy - the ms after
 * which to try again (*tries counts; the blindscan waits them without
 * global_lock, as a tune leaves them to a timer) */
static int
linuxdvb_satconf_blindscan_rf_input
  ( linuxdvb_satconf_ele_t *lse, linuxdvb_frontend_t *lfe, int *tries )
{
  int r, again, closed;

  if (linuxdvb_frontend_rf_port(lfe)) {
    /* (the device closed to give a slave's reservation back: open again) */
    if (lfe->lfe_fe_fd <= 0 && linuxdvb_frontend_rf_input_reopen(lfe))
      return -1;
    /* as a tune reserves it (linuxdvb_frontend_rf_input_reserve): an
     * "unchanged" after a slave's reservation is a slave's still */
    r = linuxdvb_frontend_rf_input_reserve(lfe, lse->lse_en50494 ? 1 : 0,
                                           *tries < LINUXDVB_RF_RETRIES, &again, &closed);
    if (again) {
      (*tries)++;
      tvhdebug(LS_DISEQC, "blindscan: RF input %d still held by an idle tuner (%d device(s) "
               "closed now), trying again (%d/%d)", lfe->lfe_rf_input, closed, *tries,
               LINUXDVB_RF_RETRIES);
      return LINUXDVB_RF_RETRY_MS;
    }
    if (r != FE_RESERVATION_MASTER && r != FE_RESERVATION_NOT_SUPPORTED &&
        !(r == FE_RESERVATION_UNCHANGED && (!lfe->lfe_rf_slave || lse->lse_en50494)) &&
        !(r == FE_RESERVATION_SLAVE && lse->lse_en50494)) {
      /* (another tuner sets the input up just now: looked at again) */
      if (r == FE_RESERVATION_RETRY && (*tries)++ < LINUXDVB_RF_RETRIES)
        return LINUXDVB_RF_RETRY_MS;
      tvherror(LS_DISEQC, "blindscan: RF input %d not available (result=%d)", lfe->lfe_rf_input, r);
      return -1;
    }
    linuxdvb_satconf_reset(lse->lse_parent);
  }
  return 0;
}

/*
 * The rotor of the element of a blindscan, before its spectrum: the dish is
 * sent to the position (a switch in front of the rotor set first) as a tune
 * sends it. With global_lock. The ms the move takes, the blindscan waits
 * them without the lock; 0: no rotor, or the dish stands there; -1: it
 * could not be sent. *again: called again after the time told, waited
 * without the lock - the RF input is still busy, the external rotor
 * command has not answered yet (then its answer is looked for; the switch
 * is not sent again), or it is to say whether the dish has arrived. st:
 * zero at the first call.
 *
 * Every blindscan begins here, with or without a rotor, as the start of a
 * mux begins (linuxdvb_satconf_start_mux): a wait a stopped mux left ends -
 * its timer would come back in the middle of the blindscan and book where
 * that mux sent the dish - and the rotor learns of a move sent before
 * (under way: where the dish stands is not known). The move sent here is
 * recorded and waited for as that of a tune: when the blindscan ends before
 * the dish is there, the wait goes on as that of a stopped mux - the device
 * stays open for it (linuxdvb_frontend_demod_close) and its end books the
 * position.
 */
int
linuxdvb_satconf_blindscan_rotor
  ( linuxdvb_satconf_ele_t *lse, linuxdvb_frontend_t *lfe,
    linuxdvb_blindscan_path_t *st, int *again )
{
  linuxdvb_satconf_t *ls = lse->lse_parent;
  dvb_mux_t *lm;
  int r = 0, vol, pol, band, f, pending, check;

  *again = 0;
  if (!st->started) {
    linuxdvb_satconf_end_wait(ls, lfe);
    if (lse->lse_rotor)
      lse->lse_rotor->ld_start(lse->lse_rotor, NULL, ls, lse);
    st->started = 1;
  } else if (lse->lse_rotor && ls->ls_active_diseqc == lse->lse_rotor) {
    /* (the blindscan itself has waited for the move it sent) */
    linuxdvb_satconf_cancel_diseqc(ls);
  }
  if (lse->lse_rotor == NULL)
    return 0;
  pending = linuxdvb_rotor_extcmd_pending(lse->lse_rotor, ls);
  check = linuxdvb_rotor_unconfirmed(lse->lse_rotor, ls);
  if (!pending && !check && linuxdvb_rotor_positioned(lse->lse_rotor, ls))
    return 0;
  if (lse->lse_lnb == NULL)
    return -1;
  if (!pending && !st->rf_done) {
    if ((r = linuxdvb_satconf_blindscan_rf_input(lse, lfe, &st->rf_tries)) != 0) {
      *again = r > 0;
      return r;
    }
    st->rf_done = 1;
  }
  /* (checked only now, because the reservation closes the tuner's own device as
   * well while the RF input is busy, and opens it again) */
  if (lfe->lfe_fe_fd <= 0)
    return -1;
  if ((lm = linuxdvb_satconf_blindscan_mux(11000000, 0)) == NULL)
    return -1;
  pol  = lse->lse_lnb->lnb_pol (lse->lse_lnb, lm) & 0x1;
  band = lse->lse_lnb->lnb_band(lse->lse_lnb, lm) & 0x1;
  f    = lse->lse_lnb->lnb_freq(lse->lse_lnb, lm);
  vol  = pol;
  /* (a switch asks for no wait: linuxdvb_switch_tune) */
  if (!pending && !check && ls->ls_switch_rotor && lse->lse_switch)
    r = lse->lse_switch->ld_tune(lse->lse_switch, lm, ls, lse, vol, pol, band, f) < 0 ? -1 : 0;
  if (r >= 0) {
    ls->ls_diseqc_again = 0;
    r = lse->lse_rotor->ld_tune(lse->lse_rotor, lm, ls, lse, vol, pol, band, f);
    *again = r > 0 && ls->ls_diseqc_again;
    /* (as linuxdvb_satconf_ele_tune: without a mux the end of the timer
     * books the position) */
    if (r > 0 && ls->ls_diseqc_again != LINUXDVB_AGAIN_ANSWER) {
      tvhinfo(LS_DISEQC, "blindscan: the dish moves to its position, %d s", r);
      ls->ls_rotor_arrival = mclk() + sec2mono(r);
      ls->ls_active_diseqc = lse->lse_rotor;
      ls->ls_diseqc_lse = lse;
      ls->ls_diseqc_fe = (mpegts_input_t *)lfe;
      mtimer_arm_rel(&ls->ls_diseqc_timer, linuxdvb_satconf_ele_tune_cb, lse, sec2mono(r));
    }
    ls->ls_diseqc_again = 0;
  }
  free(lm);
  return r > 0 ? r * 1000 : r;
}

/* the blindscan waited for its dish (linuxdvb_satconf_blindscan_rotor): the
 * wait ends, the position of the element is the one the satconf knows the
 * dish at. (An external rotor command that has not answered: not waited
 * for any more, where the dish stops is not known - linuxdvb_rotor_post) */
void
linuxdvb_satconf_blindscan_rotor_done ( linuxdvb_satconf_ele_t *lse )
{
  linuxdvb_satconf_cancel_diseqc(lse->lse_parent);
  if (lse->lse_rotor)
    lse->lse_rotor->ld_post(lse->lse_rotor, lse->lse_parent, lse);
}

/*
 * The live view of a blindscan (linuxdvb_blindscan_live) leaves the dish
 * where it stands: it is moved by hand meanwhile, past the satconf. It
 * begins as a blindscan does, without the move (linuxdvb_satconf_
 * blindscan_rotor): a wait a stopped mux left ends, an external command
 * that has not answered is not waited for - and from then on where the
 * dish stands is not known. With global_lock
 */
void
linuxdvb_satconf_blindscan_stay ( linuxdvb_satconf_ele_t *lse, linuxdvb_frontend_t *lfe )
{
  linuxdvb_satconf_t *ls = lse->lse_parent;

  linuxdvb_rotor_extcmd_cancel(ls);
  linuxdvb_satconf_end_wait(ls, lfe);
  linuxdvb_satconf_rotor_unknown(ls);
}

/*
 * The RF path for a blindscan: as linuxdvb_satconf_ele_tune() sets it up for
 * a mux of this frequency and polarisation, but without a mux and without
 * tuning, in the blindscan's thread with global_lock (the frontend is
 * reserved for it: no mux starts on this satconf meanwhile). A rotor is not
 * moved here: the blindscan sent it before (linuxdvb_satconf_blindscan_rotor).
 *
 * 0: the path is set, *ifreq is the frequency at the demodulator; -1: it
 * failed. Else a wait: the ms after which it is called again with the same
 * st (zero at the first call), which the blindscan waits without
 * global_lock, as a tune leaves them to a timer - an RF input that is still
 * busy, and what a device asks for: only the LNB does, for the command of
 * its polarizer (a second while it has not answered, then the time it
 * tells). They were slept here with the lock held.
 */
int
linuxdvb_satconf_blindscan_path
  ( linuxdvb_satconf_ele_t *lse, linuxdvb_frontend_t *lfe,
    uint32_t freq, int vertical, uint32_t *ifreq, linuxdvb_blindscan_path_t *st )
{
  linuxdvb_satconf_t *ls = lse->lse_parent;
  linuxdvb_diseqc_t *lds[] = {
    lse->lse_switch, (linuxdvb_diseqc_t *)lse->lse_en50494, (linuxdvb_diseqc_t *)lse->lse_lnb
  };
  dvb_mux_t *lm;
  int r, i, again, pol, band, vol, f;

  if (lse->lse_lnb == NULL)
    return -1;
  if (!st->rf_done) {
    if ((r = linuxdvb_satconf_blindscan_rf_input(lse, lfe, &st->rf_tries)) != 0)
      return r;
    st->rf_done = 1;
  }
  /* (after the reservation, which opens the device: see above) */
  if (lfe->lfe_fe_fd <= 0)
    return -1;

  /* the LNB and the switch read only the tuning of a mux */
  if ((lm = linuxdvb_satconf_blindscan_mux(freq, vertical)) == NULL)
    return -1;
  pol  = lse->lse_lnb->lnb_pol (lse->lse_lnb, lm) & 0x1;
  band = lse->lse_lnb->lnb_band(lse->lse_lnb, lm) & 0x1;
  f    = lse->lse_lnb->lnb_freq(lse->lse_lnb, lm);
  vol  = lse->lse_en50494 ? 0 : pol;
  if (!lse->lse_en50494 && lse->lse_lnb->lnb_vol && (r = lse->lse_lnb->lnb_vol(lse->lse_lnb, lm)) >= 0)
    vol = r;

  r = 0;
  if (!st->started && (!lse->lse_en50494 || lse->lse_switch) && ls->ls_diseqc_full) {
    ls->ls_last_tone_off = 0;
    r = linuxdvb_satconf_start(ls, 0, vol);
  }
  st->started = 1;
  for (i = st->idx; r >= 0 && i < ARRAY_SIZE(lds); i++) {
    if (lds[i] == NULL)
      continue;
    ls->ls_diseqc_again = 0;
    r = lds[i]->ld_tune(lds[i], lm, ls, lse, vol, pol, band, f);
    again = ls->ls_diseqc_again;
    ls->ls_diseqc_again = 0;
    if (r > 0) {
      /* a wait the device asks for: after it the next device, or this one
       * again when it asks for that (its command did not answer yet; ten
       * times at most) */
      if (again && ++st->tries < 10) {
        st->idx = i;
      } else {
        st->idx = i + 1;
        st->tries = 0;
      }
      free(lm);
      return r * 1000;
    }
    st->tries = 0;
  }
  free(lm);
  if (r)
    return -1;
  if (linuxdvb_diseqc_set_volt(ls, vol))
    return -1;
  if (!lse->lse_en50494 && ls->ls_last_tone_off != band + 1) {
    ls->ls_last_tone_off = 0;
    if (ioctl(lfe->lfe_fe_fd, FE_SET_TONE, band ? SEC_TONE_ON : SEC_TONE_OFF)) {
      tvherror(LS_DISEQC, "blindscan: failed to set tone (e=%s)", strerror(errno));
      return -1;
    }
    ls->ls_last_tone_off = band + 1;
    tvh_safe_usleep(20000);
  }
  *ifreq = lse->lse_en50494 ? ((linuxdvb_en50494_t *)lse->lse_en50494)->le_tune_freq : f;
  return 0;
}

/*
 * Tells whether two elements use the same LNB. They do if they are on the same
 * cable and if the switch and the Unicable unit select the same input. The
 * elements of one satconf are always on the same cable, those of two tuners only
 * if the tuners share an RF input. All positions of a dish with a rotor use the
 * same LNB.
 */
int
linuxdvb_satconf_same_lnb
  ( const linuxdvb_satconf_ele_t *a, const linuxdvb_satconf_ele_t *b )
{
  const linuxdvb_en50494_t *u1 = (const linuxdvb_en50494_t *)a->lse_en50494;
  const linuxdvb_en50494_t *u2 = (const linuxdvb_en50494_t *)b->lse_en50494;

  if (a == b)
    return 1;
  if (a->lse_lnb == NULL || b->lse_lnb == NULL ||
      strcmp(a->lse_lnb->ld_type, b->lse_lnb->ld_type))
    return 0;
  if (a->lse_parent != b->lse_parent &&
      !linuxdvb_frontend_shares_input((linuxdvb_frontend_t *)a->lse_parent->ls_frontend,
                                      (linuxdvb_frontend_t *)b->lse_parent->ls_frontend))
    return 0;
  if ((u1 == NULL) != (u2 == NULL) ||
      (u1 && (strcmp(u1->ld_type, u2->ld_type) || u1->le_position != u2->le_position)))
    return 0;
  return linuxdvb_switch_same(a->lse_switch, b->lse_switch);
}

/*
 * Sets the correction of a local oscillator (kHz) at every element that uses the
 * same LNB as lse. Returns the number of these elements.
 */
int
linuxdvb_satconf_set_lnb_corr ( linuxdvb_satconf_ele_t *lse, int band, int corr )
{
  tvh_hardware_t *th;
  linuxdvb_adapter_t *la;
  linuxdvb_frontend_t *lfe;
  linuxdvb_satconf_ele_t *e;
  int n = 0, changed;

  lock_assert(&global_lock);
  LINUXDVB_FOREACH_FRONTEND(th, la, lfe) {
    if (lfe->lfe_satconf == NULL)
      continue;
    changed = 0;
    TAILQ_FOREACH(e, &lfe->lfe_satconf->ls_elements, lse_link) {
      if (!linuxdvb_satconf_same_lnb(lse, e))
        continue;
      linuxdvb_lnb_set_corr(e->lse_lnb, band, corr);
      idnode_notify_changed(&e->lse_lnb->ld_id);
      changed = 1;
      n++;
    }
    if (changed)
      linuxdvb_adapter_changed(la);
  }
  return n;
}

/* a blindscan gives the tuner back: what it started and does not wait for
 * any more ends - an external rotor command that has not answered (where
 * the dish stops is not known), the command of a polarizer; the next tune
 * sets the RF path up again */
void
linuxdvb_satconf_blindscan_end ( linuxdvb_satconf_t *ls )
{
  linuxdvb_satconf_ele_t *lse;

  linuxdvb_rotor_extcmd_cancel(ls);
  TAILQ_FOREACH(lse, &ls->ls_elements, lse_link)
    if (lse->lse_lnb && ls->ls_active_diseqc != (linuxdvb_diseqc_t *)lse->lse_lnb)
      linuxdvb_lnb_polarizer_cancel(lse->lse_lnb);
  linuxdvb_satconf_reset(ls);
}
#endif

/* a tune from a timer failed (the start of the mux had already returned):
 * the subscriptions of the mux take another tuner. oneshot: as when its
 * start fails, a scan of the mux fails and the work of one try on it ends
 * (mpegts_mux_tune_failed) - it held the tuner until its own timeout */
static void
linuxdvb_satconf_tune_failed ( linuxdvb_satconf_t *ls, int oneshot )
{
  mpegts_mux_instance_t *mmi = ls->ls_mmi;
  mpegts_mux_t *mm;

  if (mmi == NULL || mmi->mmi_input == NULL)
    return;
  mm = mmi->mmi_mux;
  /* (the clients take the other way next, if there is one. This does not
   * apply when the element of the mux is being removed) */
  if (oneshot)
    linuxdvb_path_tune_failed(mmi, mm->mm_path_tune);
  mmi->mmi_input->mi_error(mmi->mmi_input, mm, TSS_TUNING);
  if (oneshot)
    mpegts_mux_tune_failed(mm);
}

/* A tuner has set its RF path up after a wait, usually for the dish. Tuners
 * that share the RF input could not join it until now. The scan queue of the
 * network is told, as it would only learn of it when the first scan ends, and
 * the other tuners would stand still until then */
static void
linuxdvb_satconf_setup_done ( linuxdvb_satconf_t *ls )
{
  const linuxdvb_frontend_t *lfe = (linuxdvb_frontend_t *)(ls->ls_drive ?: ls->ls_frontend);
  linuxdvb_frontend_t *lfe2;

  if (ls->ls_mmi == NULL || lfe->lfe_in_setup)
    return;
  /* (a slave that tuned at the start: its time to find a signal begins now) */
  lfe2 = (linuxdvb_frontend_t *)ls->ls_mmi->mmi_input;
  if (lfe2 != lfe && lfe2->lfe_tune_start > 0)
    lfe2->lfe_tune_start = mclk();
  mpegts_network_scan_soon(ls->ls_mmi->mmi_mux->mm_network, 0);
}

static void
linuxdvb_satconf_ele_tune_cb ( void *o )
{
  linuxdvb_satconf_ele_t *lse = o;

  if (linuxdvb_satconf_ele_tune(lse))
    linuxdvb_satconf_tune_failed(lse->lse_parent, 1);
  else
    linuxdvb_satconf_setup_done(lse->lse_parent);
}

#if ENABLE_LINUXDVB_NEUMO
/* the RF input was busy: try again, for the mux being tuned now (its
 * element is looked up again, the configuration may have changed) */
static void
linuxdvb_satconf_rf_retry_cb ( void *o )
{
  linuxdvb_satconf_t *ls = o;
  linuxdvb_satconf_ele_t *lse;

  if (ls->ls_mmi == NULL)
    return;
  lse = ls->ls_mmi_lse ?: linuxdvb_satconf_find_ele(ls, ls->ls_mmi->mmi_mux, MM_PATH_NONE);
  if (lse == NULL || linuxdvb_satconf_ele_tune(lse))
    linuxdvb_satconf_tune_failed(ls, 1);
  else
    linuxdvb_satconf_setup_done(ls);
}
#endif

int
linuxdvb_satconf_lnb_freq
  ( linuxdvb_satconf_t *ls, mpegts_mux_instance_t *mmi )
{
  int f;
  linuxdvb_satconf_ele_t *lse = linuxdvb_satconf_find_ele(ls, mmi->mmi_mux, MM_PATH_NONE);
  dvb_mux_t              *lm  = (dvb_mux_t*)mmi->mmi_mux;

  if (!lse || !lse->lse_lnb)
    return -1;

  f = lse->lse_lnb->lnb_freq(lse->lse_lnb, lm);
  if (f == (uint32_t)-1)
    return -1;

  /* calculate tuning frequency for en50494 */
  if (lse->lse_en50494) {
    f = lse->lse_en50494->ld_freq(lse->lse_en50494, lm, f);
    if (f < 0) {
      tvherror(LS_EN50494, "invalid tuning freq");
      return -1;
    }
  }
  return f;
}

int
linuxdvb_satconf_start_mux
  ( linuxdvb_satconf_t *ls, mpegts_mux_instance_t *mmi, int skip_diseqc )
{
  int r, f;
  linuxdvb_satconf_ele_t *lse = linuxdvb_satconf_find_ele(ls, mmi->mmi_mux, MM_PATH_NONE);
  linuxdvb_frontend_t    *lfe;

  /* skip_diseqc: the frontend of the satconf joins an RF input in use (its
   * LNB settings are set), else the tuner setting it up (ls_drive) */
  lfe = (linuxdvb_frontend_t*)(skip_diseqc ? ls->ls_frontend :
                               (ls->ls_drive ?: ls->ls_frontend));

  /* Not fully configured */
  if (!lse) return SM_CODE_TUNING_FAILED;

  /* Test run */
  // Note: basically this ensures the tuning params are acceptable
  //       for the FE, so that if they're not we don't have to wait
  //       for things like rotors and switches
  //       the en50494 have to skip this test
  if (!lse->lse_lnb)
    return SM_CODE_TUNING_FAILED;

  if (skip_diseqc) {
    f = linuxdvb_satconf_lnb_freq(ls, mmi);
    if (f < 0)
      return SM_CODE_TUNING_FAILED;
#if ENABLE_LINUXDVB_NEUMO
    /* the input is set up by another tuner: listen on it, as its slave */
    if (linuxdvb_frontend_rf_port(lfe) && linuxdvb_frontend_rf_input_slave(lfe))
      return SM_CODE_TUNING_FAILED;
#endif
    return linuxdvb_frontend_tune1(lfe, mmi, f);
  }
  if (ls->ls_early_tune) {
    f = linuxdvb_satconf_lnb_freq(ls, mmi);
    if (f < 0)
      return SM_CODE_TUNING_FAILED;
    r = linuxdvb_frontend_tune0(lfe, mmi, f);
    if (r) return r;
  } else {
    /* Clear the frontend settings, open frontend fd */
    r = linuxdvb_frontend_clear(lfe, mmi);
    if (r) return r;
  }

  /* Diseqc: a wait of the mux before ends (the rotor of this one, if it is
   * on its way to the same position, is waited for, not sent again:
   * linuxdvb_rotor_tune()). So does an external rotor command that has not
   * answered yet, unless this mux waits for its answer too: a mux through an
   * element without a rotor would leave it open, and the dish that it sends
   * away would still count as standing at its old place */
  linuxdvb_satconf_end_wait(ls, lfe);
  if (lse->lse_rotor == NULL || !linuxdvb_rotor_extcmd_pending(lse->lse_rotor, ls))
    linuxdvb_rotor_extcmd_cancel(ls);
  ls->ls_mmi        = mmi;
  ls->ls_mmi_lse    = lse;
  ls->ls_diseqc_idx = 0;
  ls->ls_rf_retries = 0;
  mtimer_disarm(&ls->ls_rf_timer);
  if (lse->lse_rotor)
    lse->lse_rotor->ld_start(lse->lse_rotor, (dvb_mux_t *)mmi->mmi_mux, ls, lse);

  return linuxdvb_satconf_ele_tune(lse);
}

/*
 *
 */
void
linuxdvb_satconf_reset
  ( linuxdvb_satconf_t *ls )
{
  ls->ls_last_switch = NULL;
  ls->ls_last_vol = 0;
  ls->ls_last_toneburst = 0;
  ls->ls_last_tone_off = 0;
}

/*
 * return 0 if passed mux cannot be used simultanously with given
 * diseqc config
 */
/*
 * A tuner of another demod with satconf ls on the same RF input can be
 * joined for mm: it is set up for a mux of the same position, band and
 * polarisation (in its satconf). With Unicable every tuner has its own user
 * band: nothing to fit. Not while it is being set up.
 */
int
linuxdvb_satconf_rf_input_fits
  ( linuxdvb_satconf_t *ls, linuxdvb_satconf_t *own, mpegts_mux_t *mm, int path )
{
  linuxdvb_satconf_ele_t *lse;

  if (ls->ls_mmi == NULL || ls->ls_mmi->mmi_mux == NULL)
    return 0;
  lse = ls->ls_mmi_lse ?: linuxdvb_satconf_find_ele(ls, ls->ls_mmi->mmi_mux, MM_PATH_NONE);
  if (lse && lse->lse_en50494)
    return 1;
  lse = own ? linuxdvb_satconf_find_ele(own, mm, path) : NULL;
  if (lse && lse->lse_en50494)
    return 1;
  return linuxdvb_satconf_match_mux(ls, mm, path);
}

int
linuxdvb_satconf_match_mux
  ( linuxdvb_satconf_t *ls, mpegts_mux_t *mm, int path )
{
  mpegts_mux_instance_t *mmi = ls->ls_mmi;

  if (mmi == NULL || mmi->mmi_mux == NULL)
    return 1;
  if (path < MM_PATH_NONE)
    return 0;

  /* (the element of mm: that of the way its tune takes - a position both
   * a fixed dish and the rotor reach has one of each, the same position
   * through the other way is another LNB) */
  linuxdvb_satconf_ele_t *lse1 = linuxdvb_satconf_find_ele(ls, mm, path);
  /* (the element the LNB is set up through: the mux it was set up for may be
   * stopped, its way of then unknown now) */
  linuxdvb_satconf_ele_t *lse2 = ls->ls_mmi_lse ?: linuxdvb_satconf_find_ele(ls, mmi->mmi_mux, MM_PATH_NONE);
  dvb_mux_t *lm1 = (dvb_mux_t*)mmi->mmi_mux;
  dvb_mux_t *lm2 = (dvb_mux_t*)mm;

#if ENABLE_TRACE
  char buf1[256], buf2[256];
  dvb_mux_conf_str(&lm1->lm_tuning, buf1, sizeof(buf1));
  dvb_mux_conf_str(&lm2->lm_tuning, buf2, sizeof(buf2));
  tvhtrace(LS_DISEQC, "match mux 1 - %s", buf1);
  tvhtrace(LS_DISEQC, "match mux 2 - %s", buf2);
#endif

  if (lse1 == NULL || lse1 != lse2) {
    tvhtrace(LS_DISEQC, "match position failed");
    return 0;
  }
  if (lse1->lse_lnb == NULL || lse1->lse_lnb->lnb_match == NULL ||
      !lse1->lse_lnb->lnb_match(lse1->lse_lnb, lm1, lm2)) {
    tvhtrace(LS_DISEQC, "match LNB failed");
    return 0;
  }
  if (lse1->lse_en50494 && !lse1->lse_en50494->ld_match(lse1->lse_en50494, lm1, lm2)) {
    tvhtrace(LS_DISEQC, "match en50494 failed");
    return 0;
  }
  return 1;
}

/* **************************************************************************
 * Create/Delete satconf
 * *************************************************************************/

linuxdvb_satconf_t *
linuxdvb_satconf_create
  ( linuxdvb_frontend_t *lfe, htsmsg_t *conf )
{
  int i;
  htsmsg_t *l, *e;
  htsmsg_field_t *f;
  linuxdvb_satconf_ele_t *lse;
  const char *str, *type = NULL, *uuid = NULL;
  struct linuxdvb_satconf_type *lst;

  if (conf) {
    type = htsmsg_get_str(conf, "type");
    uuid = htsmsg_get_str(conf, "uuid");
  }

  lst = linuxdvb_satconf_type_find(type);
  assert(lst);
  
  linuxdvb_satconf_t *ls = tvh_calloc(1, sizeof(linuxdvb_satconf_t));
  ls->ls_frontend = (mpegts_input_t*)lfe;
  ls->ls_type     = lst->type;
  TAILQ_INIT(&ls->ls_elements);

  ls->ls_early_tune = 1;
  ls->ls_diseqc_full = 1;
  ls->ls_max_rotor_move = 120;
  ls->ls_ext_rd = -1;
  ls->ls_ext_pid = 0;

  /* Create node */
  if (idnode_insert(&ls->ls_id, uuid, lst->idc, 0)) {
    free(ls);
    return NULL;
  }

  /* Load config */
  if (conf) {

    /* Load elements */
    // Note: we do things this way else the orbital_pos field in advanced
    // will result in extra elements
    if ((l = htsmsg_get_list(conf, "elements"))) {
      HTSMSG_FOREACH(f, l) {
        if (!(e = htsmsg_field_get_map(f))) continue;

        /* Fix config */
        if ((str = htsmsg_get_str(e, "network")) &&
            !htsmsg_get_list(e, "networks")) {
          htsmsg_t *l = htsmsg_create_list();
          htsmsg_add_str(l, NULL, str);
          htsmsg_add_msg(e, "networks", l);
        }
        if (lst->enable)
          htsmsg_set_bool(e, "enabled", 1);
        lse = linuxdvb_satconf_ele_create0(htsmsg_get_str(e, "uuid"), e, ls);
      }
    }
    
    /* Load node */
    idnode_load(&ls->ls_id, conf);
  }
  
  /* Create elements */
  lse = TAILQ_FIRST(&ls->ls_elements);
  for (i = 0; i < lst->ports; i++) {
    if (!lse)
      lse = linuxdvb_satconf_ele_create0(NULL, NULL, ls);
    if (lst->enable)
      lse->lse_enabled = 1;
    if (!lse->lse_lnb)
      lse->lse_lnb = linuxdvb_lnb_create0(NULL, NULL, lse);
    if (lst->ports > 1) {
      if (!strcmp(lst->type, "en50494")) {
        if (!lse->lse_en50494)
          lse->lse_en50494 = linuxdvb_en50494_create0(UNICABLE_I_NAME, NULL, lse, i);
      } else if (!strcmp(lst->type, "en50607")) {
        if (!lse->lse_en50494)
          lse->lse_en50494 = linuxdvb_en50494_create0(UNICABLE_II_NAME, NULL, lse, i);
      } else {
        if (!lse->lse_switch)
          lse->lse_switch = linuxdvb_switch_create0("Generic", NULL, lse, i, -1);
      }
    }
    lse = TAILQ_NEXT(lse, lse_link);
  }

  return ls;
}

void
linuxdvb_satconf_save ( linuxdvb_satconf_t *ls, htsmsg_t *m )
{
  linuxdvb_satconf_ele_t *lse;
  htsmsg_t *l, *e, *c;
  char ubuf[UUID_HEX_SIZE];
  htsmsg_add_str(m, "type", ls->ls_type);
  idnode_save(&ls->ls_id, m);
  l = htsmsg_create_list();
  TAILQ_FOREACH(lse, &ls->ls_elements, lse_link){
    e = htsmsg_create_map();
    idnode_save(&lse->lse_id, e);
    htsmsg_add_str(e, "uuid", idnode_uuid_as_str(&lse->lse_id, ubuf));
    if (lse->lse_lnb) {
      c = htsmsg_create_map();
      idnode_save(&lse->lse_lnb->ld_id, c);
      htsmsg_add_msg(e, "lnb_conf", c);
    }
    if (lse->lse_switch) {
      c = htsmsg_create_map();
      idnode_save(&lse->lse_switch->ld_id, c);
      htsmsg_add_msg(e, "switch_conf", c);
    }
    if (lse->lse_rotor) {
      c = htsmsg_create_map();
      idnode_save(&lse->lse_rotor->ld_id, c);
      htsmsg_add_msg(e, "rotor_conf", c);
    }
    if (lse->lse_en50494) {
      c = htsmsg_create_map();
      idnode_save(&lse->lse_en50494->ld_id, c);
      htsmsg_add_msg(e, "en50494_conf", c);
    }
    htsmsg_add_msg(l, NULL, e);
  }
  htsmsg_add_msg(m, "elements", l);
}

/* **************************************************************************
 * Class definition
 * *************************************************************************/

extern const idclass_t mpegts_input_class;

static const void *
linuxdvb_satconf_ele_class_network_get( void *o )
{
  linuxdvb_satconf_ele_t *ls  = o;
  return idnode_set_as_htsmsg(ls->lse_networks);
}

/* the networks of the input (frontend): those of the enabled elements */
static void
linuxdvb_satconf_networks_apply ( linuxdvb_satconf_t *ls )
{
  linuxdvb_satconf_ele_t *lse;
  htsmsg_t *l = htsmsg_create_list();
  char ubuf[UUID_HEX_SIZE];
  int i;

  TAILQ_FOREACH(lse, &ls->ls_elements, lse_link)
    if (lse->lse_enabled)
      for (i = 0; i < lse->lse_networks->is_count; i++)
        htsmsg_add_str(l, NULL, idnode_uuid_as_str(lse->lse_networks->is_array[i], ubuf));
  mpegts_input_class_network_set(ls->ls_frontend, l);
  htsmsg_destroy(l);
}

/* an element is switched on or off: its networks come to the input or go,
 * and what is tuned through one switched off ends (its clients take
 * another element or tuner) */
static void
linuxdvb_satconf_ele_class_enabled_notify ( void *o, const char *lang )
{
  linuxdvb_satconf_ele_t *lse = o;
  linuxdvb_satconf_t *ls = lse->lse_parent;

  linuxdvb_satconf_networks_apply(ls);
  if (!lse->lse_enabled)
    linuxdvb_frontend_ele_gone(ls, lse);
}

static int
linuxdvb_satconf_ele_class_network_set( void *o, const void *p )
{
  linuxdvb_satconf_ele_t *ls  = o;
  const htsmsg_t *msg = p;
  mpegts_network_t *mn;
  idnode_set_t *n = idnode_set_create(0);
  htsmsg_field_t *f;
  const char *str;
  int i, save;

  HTSMSG_FOREACH(f, msg) {
    if (!(str = htsmsg_field_get_str(f))) continue;
    if (!(mn = mpegts_network_find(str))) continue;
    idnode_set_add(n, &mn->mn_id, NULL, NULL);
  }

  save = n->is_count != ls->lse_networks->is_count;
  if (!save) {
    for (i = 0; i < n->is_count; i++)
      if (!idnode_set_exists(ls->lse_networks, n->is_array[i])) {
        save = 1;
        break;
      }
  }
  if (save) {
    /* update the local (antenna satconf) network list */
    idnode_set_free(ls->lse_networks);
    ls->lse_networks = n;
    linuxdvb_satconf_networks_apply(ls->lse_parent);
  } else {
    idnode_set_free(n);
  }
  return save;
}

static void
linuxdvb_satconf_network_delete1
  ( linuxdvb_satconf_t *ls, mpegts_network_t *mn, int delconf )
{
  linuxdvb_satconf_ele_t *lse;

  TAILQ_FOREACH(lse, &ls->ls_elements, lse_link)
    if (idnode_set_remove(lse->lse_networks, &mn->mn_id) && delconf)
      idnode_changed(&lse->lse_id);
}


/*
 * A network is deleted: out of the network lists of all satconf elements,
 * the disabled ones too (their networks have no link to the frontend, the
 * links go with the network) - the lists would keep a pointer to the freed
 * network. Saved when its configuration is deleted (not at shutdown).
 */
void
linuxdvb_satconf_network_delete ( mpegts_network_t *mn, int delconf )
{
  tvh_hardware_t *th;
  linuxdvb_adapter_t *la;
  linuxdvb_frontend_t *lfe;

  LINUXDVB_FOREACH_FRONTEND(th, la, lfe)
    if (lfe->lfe_satconf)
      linuxdvb_satconf_network_delete1(lfe->lfe_satconf, mn, delconf);
}

static htsmsg_t *
linuxdvb_satconf_ele_class_network_enum( void *o, const char *lang )
{
  linuxdvb_satconf_ele_t *ls  = o;
  if (ls == NULL) return NULL;
  return mpegts_input_class_network_enum(ls->lse_parent->ls_frontend, lang);
}

static char *
linuxdvb_satconf_ele_class_network_rend( void *o, const char *lang )
{
  linuxdvb_satconf_ele_t *ls  = o;
  htsmsg_t               *l   = idnode_set_as_htsmsg(ls->lse_networks);
  char                   *str = htsmsg_list_2_csv(l, ',', 1);
  htsmsg_destroy(l);
  return str;
}

static int
linuxdvb_satconf_ele_class_lnbtype_set ( void *o, const void *p )
{
  linuxdvb_satconf_ele_t *ls  = o;
  const char             *str = p; 
  if (ls->lse_lnb && !strcmp(str ?: "", ls->lse_lnb->ld_type))
    return 0;
  if (ls->lse_lnb) linuxdvb_lnb_destroy(ls->lse_lnb);
  ls->lse_lnb = linuxdvb_lnb_create0(str, NULL, ls);
  return 1;
}

static const void *
linuxdvb_satconf_ele_class_lnbtype_get ( void *o )
{
  linuxdvb_satconf_ele_t *ls = o;
  prop_ptr = ls->lse_lnb ? ls->lse_lnb->ld_type : NULL;
  return &prop_ptr;
}

static int
linuxdvb_satconf_ele_class_en50494type_set ( void *o, const void *p )
{
  linuxdvb_satconf_ele_t *ls  = o;
  const char             *str = p;
  if (ls->lse_en50494 && !strcmp(str ?: "", ls->lse_en50494->ld_type))
    return 0;
  if (ls->lse_en50494)
    linuxdvb_en50494_destroy(ls->lse_en50494);
  ls->lse_en50494 = linuxdvb_en50494_create0(str, NULL, ls, 0);
  return 1;
}

static const void *
linuxdvb_satconf_ele_class_en50494type_get ( void *o )
{
  linuxdvb_satconf_ele_t *ls = o;
  prop_ptr = ls->lse_en50494 ? ls->lse_en50494->ld_type : NULL;
  return &prop_ptr;
}

static int
linuxdvb_satconf_ele_class_switchtype_set ( void *o, const void *p )
{
  linuxdvb_satconf_ele_t *ls  = o;
  const char             *str = p; 
  if (ls->lse_switch && !strcmp(str ?: "", ls->lse_switch->ld_type))
    return 0;
  if (ls->lse_switch) linuxdvb_switch_destroy(ls->lse_switch);
  ls->lse_switch = linuxdvb_switch_create0(str, NULL, ls, -1, -1);
  return 1;
}

static const void *
linuxdvb_satconf_ele_class_switchtype_get ( void *o )
{
  linuxdvb_satconf_ele_t *ls = o;
  prop_ptr = ls->lse_switch ? ls->lse_switch->ld_type : NULL;
  return &prop_ptr;
}

static int
linuxdvb_satconf_ele_class_rotortype_set ( void *o, const void *p )
{
  linuxdvb_satconf_ele_t *ls  = o;
  const char             *str = p; 
  if (ls->lse_rotor && !strcmp(str ?: "", ls->lse_rotor->ld_type))
    return 0;
  if (ls->lse_rotor) {
    /* (nobody would wait for the answer of its command any more) */
    if (linuxdvb_rotor_extcmd_pending(ls->lse_rotor, ls->lse_parent))
      linuxdvb_rotor_extcmd_cancel(ls->lse_parent);
    linuxdvb_rotor_destroy(ls->lse_rotor);
  }
  ls->lse_rotor = linuxdvb_rotor_create0(str, NULL, ls);
  return 1;
}

static const void *
linuxdvb_satconf_ele_class_rotortype_get ( void *o )
{
  linuxdvb_satconf_ele_t *ls = o;
  prop_ptr = ls->lse_rotor ? ls->lse_rotor->ld_type : NULL;
  return &prop_ptr;
}

static void
linuxdvb_satconf_ele_class_get_title
  ( idnode_t *o, const char *lang, char *dst, size_t dstsize )
{
  snprintf(dst, dstsize, "%s", ((linuxdvb_satconf_ele_t *)o)->lse_name);
}

static idnode_set_t *
linuxdvb_satconf_ele_class_get_childs ( idnode_t *o )
{
  linuxdvb_satconf_ele_t *ls = (linuxdvb_satconf_ele_t*)o;
  idnode_set_t *is = idnode_set_create(0);
  if (ls->lse_lnb)
    idnode_set_add(is, &ls->lse_lnb->ld_id, NULL, NULL);
  if (ls->lse_switch)
    idnode_set_add(is, &ls->lse_switch->ld_id, NULL, NULL);
  if (ls->lse_rotor)
    idnode_set_add(is, &ls->lse_rotor->ld_id, NULL, NULL);
  if (ls->lse_en50494)
    idnode_set_add(is, &ls->lse_en50494->ld_id, NULL, NULL);
  return is;
}

static void
linuxdvb_satconf_ele_class_changed ( idnode_t *in )
{
  linuxdvb_satconf_ele_t *lse = (linuxdvb_satconf_ele_t*)in;
  linuxdvb_satconf_class_changed(&lse->lse_parent->ls_id);
}

static const void *
linuxdvb_satconf_ele_class_active_get ( void *obj )
{
  static int active;
  linuxdvb_satconf_ele_t *lse = obj;
  active = 0;
  /* Use mpegts_input_class_active_get to check only THIS frontend's enabled status,
   * not linuxdvb_frontend_class_active_get which also considers grouped frontends */
  if (*(int *)mpegts_input_class_active_get(lse->lse_parent->ls_frontend))
    active = lse->lse_enabled;
  return &active;
}

const idclass_t linuxdvb_satconf_ele_class =
{
  .ic_class      = "linuxdvb_satconf_ele",
  .ic_perm_def   = ACCESS_ADMIN,
  .ic_caption    = N_("Satconf"),
  .ic_doc        = tvh_doc_linuxdvb_satconf_class,
  .ic_event      = "linuxdvb_satconf_ele",
  .ic_get_title  = linuxdvb_satconf_ele_class_get_title,
  .ic_get_childs = linuxdvb_satconf_ele_class_get_childs,
  .ic_changed    = linuxdvb_satconf_ele_class_changed,
  .ic_properties = (const property_t[]) {
    {
      .type     = PT_BOOL,
      .id       = "active",
      .name     = N_("Active"),
      .opts     = PO_RDONLY | PO_NOSAVE | PO_NOUI,
      .get      = linuxdvb_satconf_ele_class_active_get,
    },
    {
      .type     = PT_BOOL,
      .id       = "enabled",
      .name     = N_("Enabled"),
      .off      = offsetof(linuxdvb_satconf_ele_t, lse_enabled),
      .notify   = linuxdvb_satconf_ele_class_enabled_notify,
    },
    {
      .type     = PT_STR,
      .id       = "displayname",
      .name     = N_("Name"),
      .off      = offsetof(linuxdvb_satconf_ele_t, lse_name),
      .notify   = idnode_notify_title_changed_lang,
    },
    {
      .type     = PT_INT,
      .id       = "priority",
      .name     = N_("Priority"),
      .off      = offsetof(linuxdvb_satconf_ele_t, lse_priority),
      .def.i    = 1,
      .opts     = PO_ADVANCED,
    },
    {
      .type     = PT_STR,
      .id       = "networks",
      .name     = N_("Networks"),
      .islist   = 1,
      .set      = linuxdvb_satconf_ele_class_network_set,
      .get      = linuxdvb_satconf_ele_class_network_get,
      .list     = linuxdvb_satconf_ele_class_network_enum,
      .rend     = linuxdvb_satconf_ele_class_network_rend,
    },
    {
      .type     = PT_STR,
      .id       = "lnb_type",
      .name     = N_("LNB type"),
      .set      = linuxdvb_satconf_ele_class_lnbtype_set,
      .get      = linuxdvb_satconf_ele_class_lnbtype_get,
      .list     = linuxdvb_lnb_list,
      .def.s    = "Universal",
    },
    {
      .type     = PT_STR,
      .id       = "switch_type",
      .name     = N_("Switch type"),
      .set      = linuxdvb_satconf_ele_class_switchtype_set,
      .get      = linuxdvb_satconf_ele_class_switchtype_get,
      .list     = linuxdvb_switch_list,
      .def.s    = "None",
    },
    {
      .type     = PT_STR,
      .id       = "rotor_type",
      .name     = N_("Rotor type"),
      .set      = linuxdvb_satconf_ele_class_rotortype_set,
      .get      = linuxdvb_satconf_ele_class_rotortype_get,
      .list     = linuxdvb_rotor_list,
      .def.s    = "None",
    },
    {
      .type     = PT_STR,
      .id       = "en50494_type",
      .name     = N_("Unicable type"),
      .set      = linuxdvb_satconf_ele_class_en50494type_set,
      .get      = linuxdvb_satconf_ele_class_en50494type_get,
      .list     = linuxdvb_en50494_list,
      .def.s    = "None",
    },
    {}
  }
};

/* **************************************************************************
 * Creation/Config
 * *************************************************************************/

void
linuxdvb_satconf_ele_destroy ( linuxdvb_satconf_ele_t *ls )
{
  linuxdvb_satconf_t *lsp = ls->lse_parent;

  /* a rotor or polarizer wait of this element: its timer would come back
   * with it - the wait ends here, the tune of its mux fails and where a
   * rotor stopped is not known. (The wait of another element of the satconf
   * goes on: the admin takes position 3 away while position 1 waits for
   * its rotor.) Without a mux - it stopped in the wait - the device kept
   * open for the wait closes as at its end */
  if (lsp->ls_active_diseqc && lsp->ls_diseqc_lse == ls) {
    linuxdvb_frontend_t *holder = linuxdvb_satconf_wait_fe(lsp);

    linuxdvb_satconf_cancel_diseqc(lsp);
    lsp->ls_last_orbital_pos = 0;
    lsp->ls_last_queued_pos = 0;
    linuxdvb_satconf_tune_failed(lsp, 0);
    if (lsp->ls_mmi == NULL && holder)
      linuxdvb_frontend_diseqc_done(holder);
  }
  /* an external rotor command of its rotor, still to answer */
  if (ls->lse_rotor)
    linuxdvb_rotor_extcmd_cancel(lsp);
  /* the element the switch was set for last: the Unicable code reads it
   * (linuxdvb_unicable_master_on_group), and a new element at its address
   * would count as "switch already set" */
  if (lsp->ls_last_switch == ls)
    lsp->ls_last_switch = NULL;
  /* ... and the one the LNB is set up through (it is then not known) */
  if (lsp->ls_mmi_lse == ls)
    lsp->ls_mmi_lse = NULL;
  TAILQ_REMOVE(&ls->lse_parent->ls_elements, ls, lse_link);
  idnode_save_check(&ls->lse_id, 1);
  idnode_unlink(&ls->lse_id);
  if (ls->lse_lnb)     linuxdvb_lnb_destroy(ls->lse_lnb);
  if (ls->lse_switch)  linuxdvb_switch_destroy(ls->lse_switch);
  if (ls->lse_rotor)   linuxdvb_rotor_destroy(ls->lse_rotor);
  if (ls->lse_en50494) linuxdvb_en50494_destroy(ls->lse_en50494);
  idnode_set_free(ls->lse_networks);
  free(ls->lse_name);
  free(ls);
}

linuxdvb_satconf_ele_t *
linuxdvb_satconf_ele_create0
  ( const char *uuid, htsmsg_t *conf, linuxdvb_satconf_t *ls )
{
  htsmsg_t *e;
  linuxdvb_satconf_ele_t *lse = tvh_calloc(1, sizeof(*lse));
  if (idnode_insert(&lse->lse_id, uuid, &linuxdvb_satconf_ele_class, 0)) {
    free(lse);
    return NULL;
  }
  lse->lse_networks = idnode_set_create(0);
  lse->lse_parent = ls;
  TAILQ_INSERT_TAIL(&ls->ls_elements, lse, lse_link);
  if (conf)
    idnode_load(&lse->lse_id, conf);

  /* Config */
  if (conf) {

    /* LNB */
    if (lse->lse_lnb && (e = htsmsg_get_map(conf, "lnb_conf")))
      idnode_load(&lse->lse_lnb->ld_id, e);

    /* Switch */
    if (lse->lse_switch && (e = htsmsg_get_map(conf, "switch_conf")))
      idnode_load(&lse->lse_switch->ld_id, e);

    /* Rotor */
    if (lse->lse_rotor && (e = htsmsg_get_map(conf, "rotor_conf")))
      idnode_load(&lse->lse_rotor->ld_id, e);

    /* EN50494 */
    if (lse->lse_en50494 && (e = htsmsg_get_map(conf, "en50494_conf")))
      idnode_load(&lse->lse_en50494->ld_id, e);
  }

  /* Create default LNB */
  if (!lse->lse_lnb)
    lse->lse_lnb = linuxdvb_lnb_create0(NULL, NULL, lse);

  return lse;
}

void
linuxdvb_satconf_destroy ( linuxdvb_satconf_t *ls, int delconf )
{
  linuxdvb_satconf_ele_t *lse, *nxt;
  char ubuf[UUID_HEX_SIZE];
  if (delconf)
    hts_settings_remove("input/linuxdvb/satconfs/%s", idnode_uuid_as_str(&ls->ls_id, ubuf));
  mtimer_disarm(&ls->ls_diseqc_timer);
  mtimer_disarm(&ls->ls_rf_timer);
  for (lse = TAILQ_FIRST(&ls->ls_elements); lse != NULL; lse = nxt) {
    nxt = TAILQ_NEXT(lse, lse_link);
    linuxdvb_satconf_ele_destroy(lse);
  }
  linuxdvb_rotor_extcmd_cancel(ls);
  idnode_save_check(&ls->ls_id, 1);
  idnode_unlink(&ls->ls_id);
  free(ls->ls_rotor_extcmd);
  free(ls);
}

/******************************************************************************
 * DiseqC
 *****************************************************************************/

static void
linuxdvb_diseqc_class_get_title
  ( idnode_t *o, const char *lang, char *dst, size_t dstsize )
{
  linuxdvb_diseqc_t *ld = (linuxdvb_diseqc_t*)o;
  snprintf(dst, dstsize, "%s", ld->ld_type);
}

static void
linuxdvb_diseqc_class_changed ( idnode_t *o )
{
  linuxdvb_diseqc_t *ld = (linuxdvb_diseqc_t*)o;
  if (ld->ld_satconf)
    linuxdvb_satconf_ele_class_changed(&ld->ld_satconf->lse_id);
}

static const void *
linuxdvb_diseqc_class_active_get ( void *obj )
{
  static int active;
  linuxdvb_diseqc_t *ld = obj;
  if (ld->ld_satconf)
    return linuxdvb_satconf_ele_class_active_get(ld->ld_satconf);
  active = 1;
  return &active;
}

const idclass_t linuxdvb_diseqc_class =
{
  .ic_class       = "linuxdvb_diseqc",
  .ic_perm_def    = ACCESS_ADMIN,
  .ic_caption     = N_("DiseqC"),
  .ic_event       = "linuxdvb_diseqc",
  .ic_get_title   = linuxdvb_diseqc_class_get_title,
  .ic_changed     = linuxdvb_diseqc_class_changed,
  .ic_properties = (const property_t[]) {
    {
      .type     = PT_BOOL,
      .id       = "active",
      .name     = N_("Active"),
      .opts     = PO_RDONLY | PO_NOSAVE | PO_NOUI,
      .get      = linuxdvb_diseqc_class_active_get,
    },
    {}
  }
};

linuxdvb_diseqc_t *
linuxdvb_diseqc_create0
  ( linuxdvb_diseqc_t *ld, const char *uuid, const idclass_t *idc,
    htsmsg_t *conf, const char *type, linuxdvb_satconf_ele_t *parent )
{
  /* Insert */
  if (idnode_insert(&ld->ld_id, uuid, idc, 0)) {
    free(ld);
    return NULL;
  }

  assert(type != NULL);
  ld->ld_type    = tvh_strdup(type);
  ld->ld_satconf = parent;
  
  /* Load config */
  if (conf)
    idnode_load(&ld->ld_id, conf);

  return ld;
}

void
linuxdvb_diseqc_destroy ( linuxdvb_diseqc_t *ld )
{
  idnode_save_check(&ld->ld_id, 1);
  idnode_unlink(&ld->ld_id);
  free((void *)ld->ld_type);
}

int
linuxdvb_diseqc_raw_send
  (int fd, int len, ...)
{
  int i;
  va_list ap;
  struct dvb_diseqc_master_cmd message;
  char buf[256];
  size_t c = 0;

  /* Build message */
  message.msg_len = len;
  va_start(ap, len);
  for (i = 0; i < len; i++) {
    message.msg[i] = (uint8_t)va_arg(ap, int);
    if (tvhtrace_enabled())
      tvh_strlcatf(buf, sizeof(buf), c, "%02X ", message.msg[i]);
  }
  va_end(ap);

  if (tvhtrace_enabled())
    tvhtrace(LS_DISEQC, "sending raw diseqc (len %d) %s", len, buf);

  /* Send */
  if (ioctl(fd, FE_DISEQC_SEND_MASTER_CMD, &message)) {
    tvherror(LS_DISEQC, "failed to send diseqc cmd (e=%s)", strerror(errno));
    return -1;
  }
  return 0;
}

int
linuxdvb_diseqc_send
  (int fd, uint8_t framing, uint8_t addr, uint8_t cmd, int len, ...)
{
  int i;
  va_list ap;
  struct dvb_diseqc_master_cmd message;
  char buf[256];
  size_t c = 0;

  /* Build message */
  memset(&message, 0, sizeof(message));
  message.msg_len = len + 3;
  message.msg[0]  = framing;
  message.msg[1]  = addr;
  message.msg[2]  = cmd;
  va_start(ap, len);
  for (i = 0; i < len; i++) {
    message.msg[3 + i] = (uint8_t)va_arg(ap, int);
    if (tvhtrace_enabled())
      tvh_strlcatf(buf, sizeof(buf), c, "%02X ", message.msg[3 + i]);
  }
  va_end(ap);

  if (tvhtrace_enabled())
    tvhtrace(LS_DISEQC, "sending diseqc (len %d) %02X %02X %02X %s",
             len + 3, framing, addr, cmd, buf);

  /* Send */
  if (ioctl(fd, FE_DISEQC_SEND_MASTER_CMD, &message)) {
    tvherror(LS_DISEQC, "failed to send diseqc cmd (e=%s)", strerror(errno));
    return -1;
  }
  return 0;
}

int
linuxdvb_diseqc_set_volt2 ( linuxdvb_satconf_t *ls, int vol )
{
  int r;

  vol = vol < 0 ? -1 : !!(vol > 0);
  /* Already set ? */
  if (vol >= 0 && ls->ls_last_vol == vol + 1)
    return 0;
  /* High voltage handling */
  if (ls->ls_lnb_highvol > 0) {
    int v = ls->ls_lnb_highvol > 1 ? 1 : 0;
    tvhtrace(LS_DISEQC, "set high voltage %d", v);
    if (ioctl(linuxdvb_satconf_fe_fd(ls), FE_ENABLE_HIGH_LNB_VOLTAGE, v))
      tvherror(LS_DISEQC, "failed to set high voltage %d (e=%s)", v, strerror(errno));
  }
  /* Set voltage */
  tvhtrace(LS_DISEQC, "set voltage %dV", vol ? (vol < 0 ? 0 : 18) : 13);
  r = ioctl(linuxdvb_satconf_fe_fd(ls), FE_SET_VOLTAGE,
            vol ? (vol < 0 ? SEC_VOLTAGE_OFF : SEC_VOLTAGE_18) : SEC_VOLTAGE_13);
  if (r) {
    ls->ls_last_vol = 0;
    /* > 0: a result of the driver, errno is not set (Neumo driver:
     * FE_UNICABLE_DISEQC_RETRY, another tuner sends a Unicable command on
     * the cable now) */
    if (r > 0)
      return r;
    tvherror(LS_DISEQC, "failed to set voltage (e=%s)", strerror(errno));
    return -1;
  }
  if (vol >= 0)
    tvh_safe_usleep(15000);
  ls->ls_last_vol = vol + 1;
  return 0;
}

int
linuxdvb_diseqc_set_volt ( linuxdvb_satconf_t *ls, int vol )
{
  int r = linuxdvb_diseqc_set_volt2(ls, vol);

  if (r > 0)
    tvherror(LS_DISEQC, "failed to set voltage (driver result %d)", r);
  return r ? -1 : 0;
}

/******************************************************************************
 * Editor Configuration
 *
 * vim:sts=2:ts=2:sw=2:et
 *****************************************************************************/
