#ifndef PC_GUI_GRAD_PRESETS_H
#define PC_GUI_GRAD_PRESETS_H

#include "app.h"

#define GRAD_PRESET_MAX 256

typedef struct {
	char name[48];
	char group[24];
	FxGradient grad;
	bool builtin;
} GradPreset;

void grad_presets_init(void);
int grad_presets_count(void);
const GradPreset *grad_presets_get(int idx);
void grad_presets_resolve(const App *a, int idx, FxGradient *out);
int grad_presets_group_count(void);
const char *grad_presets_group_name(int gi);
int grad_presets_add(const char *name, const FxGradient *g);
bool grad_presets_rename(int idx, const char *name);
bool grad_presets_delete(int idx);
bool grad_presets_update(int idx, const FxGradient *g);

/* Draw a gradient's real colour + opacity stops over a checkerboard in `r`. */
void grad_draw_ramp_rect(Ui *u, Rect r, const FxGradient *g, bool selected);
void grad_draw_ramp_rect_ex(Ui *u, Rect r, const FxGradient *g, bool selected, bool show_reverse);

/* Converters between Gradient Map Adjust and FxGradient (map ignores opacity). */
void grad_from_adjust(const Adjust *adj, FxGradient *g);
void grad_to_adjust(const FxGradient *g, Adjust *adj);

/* Apply `src` (preserving target style/angle/scale/vec if applicable) to the active
 * Gradient Map, Gradient Fill layer, or Gradient tool without modifying FG/BG. */
void grad_apply_to_active_target(App *a, const FxGradient *src, bool commit);

#endif
