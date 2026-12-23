/* The Paint mode: one bar with a few pencils and watercolors, and the closed shape under the right button. */
#ifndef PC_APP_PAINT_MODE_H
#define PC_APP_PAINT_MODE_H

#include "app.h"

bool app_paint_mode_on(void);
void app_paint_mode_toggle(App *a);        /* the button in the menu bar */
void app_paint_mode_button(App *a, Rect menu_bar);
bool app_paint_mode_bar(App *a, Rect bar); /* the options bar while one of its brushes is chosen; false: not now */
bool app_paint_mode_press(App *a, int sx, int sy, int button, int mods);
bool app_paint_mode_key(App *a, int vk, int mods);
void app_paint_mode_pick(App *a, int brush); /* in the order of the bar */

#endif
