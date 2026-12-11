/* Blur Gallery's on-canvas pins (gui_blur_pins.c). */
#pragma once
#include "app.h"
#include "filters.h"

enum { BLUR_PINS_IDLE, BLUR_PINS_MOVED, BLUR_PINS_DONE };

bool gui_blur_pins_kind(FilterKind k);
void gui_blur_pins_draw(App *a, FilterKind k, FilterExParams *p, Rect target);
/* Press / drag / release on the canvas outside the dialog card: MOVED while dragging (redraw),
 * DONE when a pin settles or one is added or removed (re-run the preview). */
int gui_blur_pins_input(App *a, FilterKind k, FilterExParams *p, Rect target, Rect card);
int gui_blur_pin_selected(void);
bool gui_blur_pins_dragging(void);
void gui_blur_pins_reset(void);
