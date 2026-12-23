/* The dialog kit: one card, one label column, one row of buttons, one set of keys, so every dialog
 * in the shell looks and behaves like the others (dialogs/label_column.rs, dialog_alt_reset.rs). */
#define PC_MEM_TAG MEM_UI
#include "gui_dialog.h"
#include "gui_dlg_stubs.h"
#include <stdio.h>
#include <string.h>

#define DLG_PAD 18

/* Where a dialog of w x h sits: centred, plus how far its title bar was dragged (kept per dialog
 * kind for the session, as Photoshop keeps a dialog where it was left). grip_h: the title strip
 * that drags it; the dialog stays on screen by at least that strip. */
static int g_dx[256], g_dy[256], g_drag = -1, g_px, g_py, g_ox, g_oy;

Rect gui_dialog_place(App *a, int w, int h, int grip_h) {
	Ui *u = &a->ui;
	int k = a->dialog & 255;
	Rect grip = rect_xywh((u->fb.w - w) / 2 + g_dx[k], (u->fb.h - h) / 2 + g_dy[k], w, grip_h);
	if (u->pressed && !u->press_consumed && rect_contains(grip, u->mx, u->my)) {
		g_drag = k; g_px = u->mx; g_py = u->my; g_ox = g_dx[k]; g_oy = g_dy[k];
		u->press_consumed = true;
	}
	if (g_drag == k && u->down) { g_dx[k] = g_ox + u->mx - g_px; g_dy[k] = g_oy + u->my - g_py; }
	if (u->released || !u->down) { if (g_drag == k && !u->down) g_drag = -1; }
	if (rect_contains(grip, u->mx, u->my) || g_drag == k) u->cursor = IDC_SIZEALL;
	int x0 = iclamp((u->fb.w - w) / 2 + g_dx[k], S(u, 60) - w, u->fb.w - S(u, 60));
	int y0 = iclamp((u->fb.h - h) / 2 + g_dy[k], 0, u->fb.h - grip_h);
	g_dx[k] = x0 - (u->fb.w - w) / 2;
	g_dy[k] = y0 - (u->fb.h - h) / 2;
	return rect_xywh(x0, y0, w, h);
}

static void draw_scrim(App *a) {
	Ui *u = &a->ui;
	Rect all = rect_make(0, 0, u->fb.w, u->fb.h);
	if (!a->gpu_canvas_active) {
		fill_rect(&u->fb, all, rgba(0, 0, 0, 60));
		return;
	}
	Rect cr = rect_isect(a->gpu_canvas_rect, all);
	if (rect_is_empty(cr)) {
		fill_rect(&u->fb, all, rgba(0, 0, 0, 60));
		return;
	}
	/* Dim the chrome around the GPU canvas and tag untouched sentinel pixels (0x011E1E1E ->
	 * 0x021E1E1E) so HLSL_BLIT dims the underlying GPU canvas texture instead of hiding it. */
	fill_rect(&u->fb, rect_make(0, 0, u->fb.w, cr.y0), rgba(0, 0, 0, 60));
	fill_rect(&u->fb, rect_make(0, cr.y1, u->fb.w, u->fb.h), rgba(0, 0, 0, 60));
	fill_rect(&u->fb, rect_make(0, cr.y0, cr.x0, cr.y1), rgba(0, 0, 0, 60));
	fill_rect(&u->fb, rect_make(cr.x1, cr.y0, u->fb.w, cr.y1), rgba(0, 0, 0, 60));
	GdiFlush();
	for (int py = cr.y0; py < cr.y1; py++) {
		uint32_t *row = u->fb.px + (size_t)py * u->fb.w;
		for (int px = cr.x0; px < cr.x1; px++) {
			uint32_t v = row[px];
			if (v == 0x011E1E1Eu) {
				row[px] = 0x021E1E1Eu;
			} else {
				uint32_t r = (((v >> 16) & 255u) * 195u + 127u) / 255u;
				uint32_t g = (((v >> 8) & 255u) * 195u + 127u) / 255u;
				uint32_t b = ((v & 255u) * 195u + 127u) / 255u;
				row[px] = 0xFF000000u | (r << 16) | (g << 8) | b;
			}
		}
	}
}

static Rect dialog_card(App *a, const char *title, int w, int h, int *y, bool dim) {
	Ui *u = &a->ui;
	/* a light scrim: the document must stay readable behind the dialog (UX audit, UX-020) */
	if (dim) draw_scrim(a);
	Rect c = gui_dialog_place(a, w, h, S(u, DLG_PAD) + S(u, 30));
	fill_rrect(&u->fb, rect_make(c.x0 + S(u, 3), c.y0 + S(u, 4), c.x1 + S(u, 3), c.y1 + S(u, 4)), u->t.radius * 2, rgba(0, 0, 0, 100));
	fill_rrect(&u->fb, c, u->t.radius * 2, u->t.card);
	stroke_rrect(&u->fb, c, u->t.radius * 2, fmax2(1, u->sc), u->t.field_border);
	draw_text(&u->fb, rect_make(c.x0 + S(u, DLG_PAD), c.y0 + S(u, DLG_PAD), c.x1 - S(u, DLG_PAD), c.y0 + S(u, DLG_PAD) + S(u, 24)),
		title, FONT_HEADING, u->t.text, ALIGN_LEFT);
	*y = c.y0 + S(u, DLG_PAD) + S(u, 34);
	return c;
}

Rect gui_dialog_begin(App *a, const char *title, int w, int h, int *y) {
	return dialog_card(a, title, w, h, y, true);
}

Rect gui_dialog_begin_nodim(App *a, const char *title, int w, int h, int *y) {
	return dialog_card(a, title, w, h, y, false);
}

int gui_dialog_label_col(App *a) { return S(&a->ui, 112); }

Rect gui_dialog_row(App *a, Rect c, int *y, int h) {
	Rect r = rect_make(c.x0 + S(&a->ui, DLG_PAD), *y, c.x1 - S(&a->ui, DLG_PAD), *y + h);
	*y += h + S(&a->ui, 8);
	return r;
}

Rect gui_dialog_field(App *a, Rect c, int *y, const char *label, int w) {
	Ui *u = &a->ui;
	int fh = S(u, 26);
	draw_text(&u->fb, rect_make(c.x0 + S(u, DLG_PAD), *y, c.x0 + S(u, DLG_PAD) + gui_dialog_label_col(a), *y + fh),
		label, FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	Rect f = rect_xywh(c.x0 + S(u, DLG_PAD) + gui_dialog_label_col(a), *y, w, fh);
	*y += fh + S(u, 8);
	return f;
}

int gui_dialog_buttons(App *a, Rect c, uint32_t id) {
	Ui *u = &a->ui;
	int pad = S(u, DLG_PAD), bw = S(u, 96), bh = S(u, 30);
	Rect ok = rect_xywh(c.x1 - pad - bw, c.y1 - pad - bh, bw, bh);
	Rect cancel = rect_xywh(ok.x0 - S(u, 10) - bw, ok.y0, bw, bh);
	if (!a->dlg_readonly && ui_text_button(u, id, ok, "OK", true, true)) return 1;
	if (a->dlg_readonly) ui_text_button(u, id, ok, "OK", true, false);
	bool alt = (u->mods & KMOD_ALT) != 0;
	if (ui_text_button(u, id + 1, cancel, alt ? "Reset" : "Cancel", false, true)) return alt ? 2 : -1;
	if (u->focus == 0 && ui_key(u, VK_RETURN) && !a->dlg_readonly) return 1;
	if (u->focus == 0 && ui_key(u, VK_ESCAPE)) return -1;
	return 0;
}

/* Which shell a dead id opens, for the preview mode. */
struct PreviewId { const char *id; int dlg; };
static const struct PreviewId PREVIEW_IDS[] = {
	{ "edit.fill", DLG_FILL },
	{ "edit.stroke", DLG_STROKE },
	{ "select.modify.feather", DLG_FEATHER },
	{ "select.modify.expand", DLG_FEATHER },
	{ "select.modify.contract", DLG_FEATHER },
	{ "select.modify.border", DLG_FEATHER },
	{ "select.modify.smooth", DLG_FEATHER },
	{ "select.colorRange", DLG_COLOR_RANGE },
	{ "file.export.exportAs", DLG_EXPORT_AS },
	{ "edit.preferences.general", DLG_PREFS },
	{ "layer.new.group", DLG_NEW_GROUP },
	{ "layer.newFillLayer.solidColor", DLG_SOLID },
	{ "layer.newFillLayer.pattern", DLG_PATTERN },
};

bool gui_dlg_preview(App *a, const char *id) {
	if (!gui_preview() || !id) return false;
	/* a live command keeps running normally; only a dead one opens its shell */
	if (cmd_live(id) && strcmp(gui_alias(id), "file.export.exportAs") != 0) return false;
	for (size_t i = 0; i < sizeof PREVIEW_IDS / sizeof PREVIEW_IDS[0]; i++)
		if (!strcmp(PREVIEW_IDS[i].id, id)) {
			a->dialog = PREVIEW_IDS[i].dlg;
			a->dlg_readonly = true;
			a->ui.focus = 0;
			return true;
		}
	return false;
}
