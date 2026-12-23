/* New Layer and Duplicate Layer (dialogs/new_layer_ui.rs, duplicate_layer_ui.rs): the name is the
 * only field with a function today, so the mode and opacity are live and the rest is dead. */
#define PC_MEM_TAG MEM_UI
#include "gui_dialog.h"
#include <stdio.h>

static bool name_field(App *a, uint32_t id, Rect r, char *buf, int cap) {
	Ui *u = &a->ui;
	bool done = false;
	if (u->pressed && !u->press_consumed && ui_hover(u, r)) {
		u->focus = id;
		u->edit_fresh = false;
		snprintf(u->edit, sizeof u->edit, "%s", buf);
		u->press_consumed = true;
	}
	ui_text_field(u, id, r, buf, cap, &done);
	return done;
}

void gui_dlg_new_layer(App *a) {
	Ui *u = &a->ui;
	int w = S(u, 420), h = S(u, 250), y = 0;
	Rect c = gui_dialog_begin(a, "New Layer", w, h, &y);
	ui_disabled_push(u, a->dlg_readonly);
	Rect name = gui_dialog_field(a, c, &y, "Name:", S(u, 190));
	name_field(a, uid("nl.name", 0), name, a->layer_name, sizeof a->layer_name);
	static const char *colors[] = { "None", "Red", "Orange", "Yellow", "Green", "Blue", "Violet", "Gray" };
	Rect cr = gui_dialog_field(a, c, &y, "Color:", S(u, 150));
	ui_disabled_push(u, true);
	int csel = 0;
	ui_dropdown(u, uid("nl.color", 0), cr, colors, 8, &csel, NULL);
	ui_disabled_pop(u);
	Rect mr = gui_dialog_field(a, c, &y, "Mode:", S(u, 150));
	BlendMode mode = (BlendMode)a->layer_mode;
	if (gui_blend_dropdown(a, uid("nl.mode", 0), mr, &mode)) a->layer_mode = mode;
	Rect orow = gui_dialog_field(a, c, &y, "Opacity:", S(u, 60));
	ui_number(u, uid("nl.op", 0), orow, &a->layer_opacity, 0, 100, 0.5f, "%", 0);
	ui_disabled_pop(u);
	int res = gui_dialog_buttons(a, c, uid("nl.btn", 0));
	if (res > 0) {
		Session *s = &a->s;
		a->dialog = DLG_NONE;
		if (cmd_run(s, "layer.new") && doc_active(s->doc)) {
			/* the dialog's name, mode and opacity belong to the New Layer step, not three more */
			Layer *l = doc_active_mut(s->doc);
			if (a->layer_name[0]) snprintf(l->name, sizeof l->name, "%s", a->layer_name);
			l->blend = (BlendMode)a->layer_mode;
			l->opacity = fclamp(a->layer_opacity / 100.0f, 0.0f, 1.0f);
			session_invalidate_layer(s, l);
			history_amend(s);
		}
	} else if (res < 0) {
		a->dialog = DLG_NONE;
	}
}

void gui_dlg_duplicate_layer(App *a) {
	Ui *u = &a->ui;
	int w = S(u, 420), h = S(u, 220), y = 0;
	Rect c = gui_dialog_begin(a, "Duplicate Layer", w, h, &y);
	ui_disabled_push(u, a->dlg_readonly);
	Rect name = gui_dialog_field(a, c, &y, "As:", S(u, 190));
	name_field(a, uid("dl.name", 0), name, a->layer_name, sizeof a->layer_name);
	Rect dr = gui_dialog_field(a, c, &y, "Destination:", S(u, 170));
	ui_disabled_push(u, true);
	static const char *dests[] = { "Document" };
	int d = 0;
	ui_dropdown(u, uid("dl.dest", 0), dr, dests, 1, &d, NULL);
	ui_disabled_pop(u);
	ui_disabled_pop(u);
	int res = gui_dialog_buttons(a, c, uid("dl.btn", 0));
	if (res > 0) {
		Session *s = &a->s;
		a->dialog = DLG_NONE;
		if (cmd_run(s, "layer.duplicate") && a->layer_name[0]) layer_rename(s, s->doc->active, a->layer_name);
	} else if (res < 0) {
		a->dialog = DLG_NONE;
	}
}
