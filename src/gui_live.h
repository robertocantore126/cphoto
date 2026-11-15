/* Whether a control is live: exactly the commands that exist. Every menu item, toolbar button and
 * shortcut asks this, so a command turning up in the engine turns all of them on together. */
#ifndef PC_GUI_LIVE_H
#define PC_GUI_LIVE_H

#include "app.h"

bool cmd_live(const char *id);        /* a command with this id exists in cphoto */
const char *gui_alias(const char *id); /* the catalogue's id -> the id cphoto knows (or id itself) */
bool gui_preview(void);               /* CPHOTO_GUI_PREVIEW=1: dead controls open their shell */

#endif
