#ifndef PC_GUI_GRAD_STOPS_H
#define PC_GUI_GRAD_STOPS_H

/* The one gradient stop editor: the ramp with its opacity and colour stops and midpoints, and the
 * fields of the selected stop. The Gradient Editor dialog, the Properties panel of a Gradient Fill
 * layer and the Gradient tool's popover all draw it, as PhotoCraft's panels share craft-color's
 * GradientEditor. Each caller owns a GradStops (selection and gesture state). */
#include "app.h"

typedef struct {
	int sel_kind, sel_idx; /* 0=color stop, 1=opacity stop, 2=color midpoint, 3=opacity midpoint */
	bool dragging, drag_off;
	int drag_kind, drag_idx;
	int last_kind, last_idx; /* the last stop pressed, for the double click */
	double last_ms;
	bool picking; /* the Color Picker edits pick_rgb for colour stop pick_idx */
	int pick_idx;
	float pick_rgb[3];
	FxGradient before; /* the gradient when the gesture or pick began: only a change commits */
} GradStops;

/* What a call did: GS_CHANGED shows the gradient live, GS_COMMIT ends one user action (one
 * history step for a caller that commits per action; the dialog commits on OK instead). */
enum { GS_CHANGED = 1, GS_COMMIT = 2 };

void grad_stops_reset(GradStops *st);
int grad_stops_bar_h(Ui *u, bool hide_opacity);
/* The gradient as shown: a stop dragged off the bar is gone until the button comes back. */
FxGradient grad_stops_shown(const GradStops *st, const FxGradient *g);
/* Draws and handles the bar in r (height grad_stops_bar_h). keys: Delete, Insert and the arrows act
 * on the selected stop (the dialog always; a panel only while the pointer is over it). */
int grad_stops_bar(App *a, GradStops *st, uint32_t id, Rect r, FxGradient *g, bool hide_opacity, bool keys);
/* The selected stop's rows: Color (swatch, User/Foreground/Background) and Location, or Opacity
 * and Location, or Midpoint. picker_return is the dialog the Color Picker goes back to. */
int grad_stops_fields(App *a, GradStops *st, uint32_t id, Rect inner, int *y, FxGradient *g, bool hide_opacity, int picker_return);
int grad_stops_fields_h(Ui *u, const GradStops *st, bool hide_opacity);
/* Copies the Color Picker's live colour into the picked stop; commits once the picker closed. */
int grad_stops_pick_poll(App *a, GradStops *st, FxGradient *g);

#endif
