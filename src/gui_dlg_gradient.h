#ifndef PC_GUI_DLG_GRADIENT_H
#define PC_GUI_DLG_GRADIENT_H

#include "app.h"

enum {
	GRAD_TARGET_TOOL = 0,
	GRAD_TARGET_FILL = 1,
	GRAD_TARGET_FX = 2,
	GRAD_TARGET_MAP = 3,
	GRAD_TARGET_PRESET = 4,
	GRAD_TARGET_SHAPE = 5,
};

void gui_open_gradient_editor(App *a, int target_kind, FxGradient *fx_grad, int layer_idx, int preset_idx, int return_dialog, bool hide_opacity);
void gui_gradient_editor_sync_live(App *a);
void gui_dlg_gradient(App *a);

#endif
