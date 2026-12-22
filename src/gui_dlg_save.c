/* The unsaved-changes prompt, in the shell instead of a system MessageBox (dialogs/discard_ui.rs):
 * Save keeps the document, Don't Save drops the edits, Cancel stops the action. */
#define PC_MEM_TAG MEM_UI
#include "gui_dialog.h"
#include <stdio.h>

/* What the prompt was about, now that it is answered: 1 new, 2 open, 3 close, 4 quit, 5 revert. */
static void do_action(App *self, int act, bool discard) {
	self->discard_action = discard ? act : 0;
	if (act == 1) { self->dialog = DLG_NEW; self->dlg_readonly = false; self->ui.focus = 0; }
	else if (act == 2) {
		uint64_t before = self->s.doc ? self->s.doc->id : 0;
		cmd_run(&self->s, "file.open");
		if ((self->s.doc ? self->s.doc->id : 0) != before) app_after_document(self);
		self->discard_action = 0;
	}
	else if (act == 3) {
		uint64_t before = self->s.doc ? self->s.doc->id : 0;
		cmd_run(&self->s, "file.close");
		if ((self->s.doc ? self->s.doc->id : 0) != before) app_after_document(self);
		self->discard_action = 0;
	}
	else if (act == 4) PostMessageW(self->hwnd, WM_CLOSE, 0, 0);
	else if (act == 5) {
		cmd_run(&self->s, "file.revert");
		self->discard_action = 0;
	} else {
		self->discard_action = 0;
	}
}

bool app_save_poll(App *a) {
	if (!session_save_poll(&a->s)) return false;
	a->dirty_chrome = true;
	int act = a->after_save;
	if (!act || session_saving(&a->s)) return true;
	a->after_save = 0;
	if (!a->s.save_ok) return true; /* the message said why: nothing is closed */
	if (!a->s.modified) do_action(a, act, false);
	else { a->save_action = act; a->dialog = DLG_SAVE_PROMPT; a->ui.focus = 0; } /* changes made since */
	return true;
}

void gui_dlg_save_prompt(App *a) {
	Ui *u = &a->ui;
	int w = S(u, 460), h = S(u, 180), y = 0;
	Rect c = gui_dialog_begin(a, "Unsaved Changes", w, h, &y);
	char msg[300];
	Document *d = a->s.doc;
	snprintf(msg, sizeof msg, "Save changes to \"%s\" before closing?", d ? d->name : "the document");
	draw_text(&u->fb, rect_make(c.x0 + S(u, 18), y, c.x1 - S(u, 18), y + S(u, 24)), msg, FONT_BODY, u->t.text, ALIGN_LEFT);
	y += S(u, 40);
	int pad = S(u, 18), bh = S(u, 30), bw = S(u, 110);
	Rect cancel = rect_xywh(c.x1 - pad - bw, c.y1 - pad - bh, bw, bh);
	Rect dont = rect_xywh(cancel.x0 - S(u, 8) - S(u, 120), cancel.y0, S(u, 120), bh);
	Rect save = rect_xywh(dont.x0 - S(u, 8) - bw, cancel.y0, bw, bh);
	int action = a->save_action;
	bool go_save = ui_text_button(u, uid("sp.save", 0), save, "Save", true, true) || (u->focus == 0 && ui_key(u, VK_RETURN));
	bool go_dont = ui_text_button(u, uid("sp.dont", 0), dont, "Don't Save", false, true);
	bool go_cancel = ui_text_button(u, uid("sp.cancel", 0), cancel, "Cancel", false, true) || (u->focus == 0 && ui_key(u, VK_ESCAPE));
	if (go_cancel) {
		a->dialog = DLG_NONE;
		a->save_action = 0;
		a->discard_action = 0;
		return;
	}
	if (go_save) {
		a->dialog = DLG_NONE;
		cmd_run(&a->s, "file.save");
		if (session_saving(&a->s)) { a->after_save = action; a->save_action = 0; a->discard_action = 0; return; }
		if (a->s.modified) { a->save_action = 0; a->discard_action = 0; return; } /* the save itself was cancelled */
	}
	if (!go_save && !go_dont) return;
	a->dialog = DLG_NONE;
	a->save_action = 0;
	do_action(a, action, go_dont);
}
