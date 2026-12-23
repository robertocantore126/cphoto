/* The Type menu's commands that need the shell (L6): Warp Text's dialog, Paste Lorem Ipsum at the
 * typing caret, and Edit > Find and Replace Text. The document work is in engine_text_cmds.c. */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include "app_type.h"
#include "gui_dialog.h"
#include <stdio.h>
#include <string.h>

static const char *const WARP_STYLES[16] = {
	"None", "Arc", "Arc Lower", "Arc Upper", "Arch", "Bulge", "Shell Lower", "Shell Upper",
	"Flag", "Wave", "Fish", "Rise", "Fisheye", "Inflate", "Squeeze", "Twist"
};

static bool active_text_layer(const App *a) {
	const Layer *l = a->s.doc ? doc_active(a->s.doc) : NULL;
	return l && l->kind == LAYER_TEXT && l->text;
}

void app_type_warp_open(App *a) {
	if (!active_text_layer(a)) {
		snprintf(a->s.status, sizeof a->s.status, "Select a text layer to warp");
		return;
	}
	const Layer *l = doc_active(a->s.doc);
	a->warp_style = l->text->warp_style;
	a->warp_bend = l->text->warp_bend * 100.0f;
	a->warp_h = l->text->warp_h * 100.0f;
	a->warp_v = l->text->warp_v * 100.0f;
	a->dialog = DLG_WARP;
	a->ui.focus = 0;
}

void app_type_warp_dialog(App *a) {
	Ui *u = &a->ui;
	int w = S(u, 470), h = S(u, 250), y = 0;
	Rect c = gui_dialog_begin(a, "Warp Text", w, h, &y);
	if (a->warp_style < 0 || a->warp_style > 15) a->warp_style = 0;
	ui_dropdown(u, uid("tw.style", 0), gui_dialog_field(a, c, &y, "Style:", S(u, 170)), WARP_STYLES, 16, &a->warp_style, NULL);
	ui_number(u, uid("tw.bend", 0), gui_dialog_field(a, c, &y, "Bend:", S(u, 120)), &a->warp_bend, -100.0f, 100.0f, 1.0f, "%", 0);
	ui_number(u, uid("tw.hd", 0), gui_dialog_field(a, c, &y, "Horizontal Distortion:", S(u, 120)), &a->warp_h, -100.0f, 100.0f, 1.0f, "%", 0);
	ui_number(u, uid("tw.vd", 0), gui_dialog_field(a, c, &y, "Vertical Distortion:", S(u, 120)), &a->warp_v, -100.0f, 100.0f, 1.0f, "%", 0);
	int res = gui_dialog_buttons(a, c, uid("tw.btn", 0));
	if (res == 2) {
		/* Reset: Photoshop's default warp is a 50 % Arc */
		a->warp_style = 1;
		a->warp_bend = 50.0f;
		a->warp_h = a->warp_v = 0.0f;
	} else if (res > 0) {
		text_set_warp(&a->s, a->warp_style, a->warp_bend * 0.01f, a->warp_h * 0.01f, a->warp_v * 0.01f);
		a->dialog = DLG_NONE;
	} else if (res < 0) {
		a->dialog = DLG_NONE;
	}
}

void app_type_find_open(App *a) {
	if (!a->s.doc) return;
	a->dialog = DLG_FIND_TEXT;
	a->ui.focus = uid("fr.find", 0);
}

void app_type_find_dialog(App *a) {
	Ui *u = &a->ui;
	int w = S(u, 480), h = S(u, 230), y = 0;
	Rect c = gui_dialog_begin(a, "Find and Replace Text", w, h, &y);
	ui_text_field(u, uid("fr.find", 0), gui_dialog_field(a, c, &y, "Find:", S(u, 240)), a->find_buf, (int)sizeof a->find_buf, NULL);
	ui_text_field(u, uid("fr.repl", 0), gui_dialog_field(a, c, &y, "Replace With:", S(u, 240)), a->repl_buf, (int)sizeof a->repl_buf, NULL);
	/* OK is Replace All (the dialog has no Find Next step yet) */
	int res = gui_dialog_buttons(a, c, uid("fr.btn", 0));
	if (res > 0) {
		int n = 0;
		text_find_replace_all(&a->s, a->find_buf, a->repl_buf, &n);
		if (n > 0) snprintf(a->s.status, sizeof a->s.status, "Replaced %d occurrence%s", n, n == 1 ? "" : "s");
		a->dialog = DLG_NONE;
	} else if (res < 0) {
		a->dialog = DLG_NONE;
	}
}

void app_type_dialog(App *a) {
	if (a->dialog == DLG_WARP) app_type_warp_dialog(a);
	else if (a->dialog == DLG_FIND_TEXT) app_type_find_dialog(a);
}

/* Type > Paste Lorem Ipsum: at the caret while a text layer is being typed, else appended to the
 * active text layer, else a new text layer in the middle of the document. */
static void type_lorem(App *a) {
	if (app_type_editing()) {
		size_t len = strlen(text_lorem());
		TextRun st;
		text_style_at(&g_type.cur, g_type.cursor, &st);
		type_undo_push();
		text_insert(&g_type.cur, g_type.cursor, text_lorem(), len, &st);
		g_type.cursor += len;
		g_type.anchor = g_type.cursor;
		g_type.preferred_x = 0.0f;
		return;
	}
	text_insert_lorem(&a->s, 0, false);
}

bool app_type_cmd(App *a, const char *id) {
	if (!strcmp(id, "type.warpText")) { app_type_warp_open(a); return true; }
	if (!strcmp(id, "edit.findAndReplaceText")) { app_type_find_open(a); return true; }
	if (!strcmp(id, "type.pasteLoremIpsum")) { type_lorem(a); return true; }
	return false;
}
