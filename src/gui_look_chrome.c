/* LightCraft Edit-panel chrome widgets (L6): dividers, quiet pill buttons,
 * 52px accordion section bars, 30px subgroup titles, 40px flyout rows, and 3-way radios. */
#define PC_MEM_TAG MEM_UI
#include "gui_look.h"
#include <math.h>
#include <string.h>

void gui_look_divider(Ui *u, int x0, int x1, int y) {
	fill_rect(&u->fb, rect_make(x0, y, x1, y + 1), LC_DIV);
}

static bool raw_hover(Ui *u, Rect r) {
	if (!rect_contains(r, u->mx, u->my)) return false;
	if (u->popup.kind != POPUP_NONE && rect_contains(u->popup.r, u->mx, u->my)) return false;
	return true;
}

bool gui_look_pill(Ui *u, uint32_t id, Rect r, const char *label, bool active, bool enabled, const char *tip) {
	bool rh = raw_hover(u, r);
	if (tip && rh) ui_tip(u, true, id, r, tip);
	bool hov = enabled && ui_hover(u, r);
	bool click = enabled && ui_clicked(u, id, r);
	float rad = (float)S(u, 6);
	Color bg = active ? LC_BTN_ACT : (hov ? LC_BTN_HOV : LC_BTN);
	Color bdr = active ? rgb(0x64, 0x8e, 0xc4) : (enabled ? LC_BTN_BDR : rgb(0x3a, 0x3a, 0x3a));
	Color txt = active ? rgb(0xff, 0xff, 0xff) : (enabled ? LC_TEXT : LC_OFF);
	fill_rrect(&u->fb, r, rad, bg);
	stroke_rrect(&u->fb, r, rad, 1.0f, bdr);
	draw_text(&u->fb, r, label, FONT_MEDIUM, txt, ALIGN_CENTER);
	return click;
}

static void draw_chevron(Ui *u, float cx, float cy, float sz, bool open, Color c) {
	float t = fmax2(1.4f, u->sc * 1.4f);
	if (open) {
		draw_line(&u->fb, cx - sz, cy - sz * 0.45f, cx, cy + sz * 0.55f, t, c);
		draw_line(&u->fb, cx, cy + sz * 0.55f, cx + sz, cy - sz * 0.45f, t, c);
	} else {
		draw_line(&u->fb, cx - sz * 0.45f, cy - sz, cx + sz * 0.55f, cy, t, c);
		draw_line(&u->fb, cx + sz * 0.55f, cy, cx - sz * 0.45f, cy + sz, t, c);
	}
}

static void draw_eye_icon(Ui *u, float cx, float cy, float rad, bool is_off, Color c) {
	float t = fmax2(1.2f, u->sc * 1.2f);
	draw_line(&u->fb, cx - rad, cy, cx, cy - rad * 0.55f, t, c);
	draw_line(&u->fb, cx, cy - rad * 0.55f, cx + rad, cy, t, c);
	draw_line(&u->fb, cx - rad, cy, cx, cy + rad * 0.55f, t, c);
	draw_line(&u->fb, cx, cy + rad * 0.55f, cx + rad, cy, t, c);
	fill_circle(&u->fb, cx, cy, rad * 0.28f, c);
	if (is_off) draw_line(&u->fb, cx - rad * 0.85f, cy + rad * 0.7f, cx + rad * 0.85f, cy - rad * 0.7f, t * 1.15f, c);
}

void gui_look_section_header(Ui *u, int sec, Rect r, const char *title, bool open, bool is_off,
	bool solo_mode, bool can_eye, int *out_action) {
	*out_action = LC_SEC_ACT_NONE;
	uint32_t id = uid("lk.sec", sec);
	uint32_t eye_id = uid("lk.eye", sec);
	uint32_t menu_id = uid("lk.secm", sec);
	bool hov = ui_hover(u, r);
	Rect eye_r = rect_xywh(r.x1 - S(u, 44), r.y0 + (rect_h(r) - S(u, 22)) / 2, S(u, 24), S(u, 22));
	bool eye_hov = can_eye && ui_hover(u, eye_r);
	if (hov) fill_rect(&u->fb, r, LC_SEC_HOV);

	if (can_eye && ui_clicked(u, eye_id, eye_r)) {
		*out_action = LC_SEC_ACT_EYE;
	} else if (!eye_hov && ui_clicked(u, id, r)) {
		*out_action = (u->mods & KMOD_ALT) ? LC_SEC_ACT_SOLO : LC_SEC_ACT_TOGGLE;
	}
	if (hov && u->rpressed && !u->press_consumed) {
		ui_open_popup(u, POPUP_MENU, menu_id, rect_xywh(u->mx, u->my, 1, 1));
		ui_popup_item(u, "Solo Mode", NULL, true, false, solo_mode);
		ui_popup_item(u, "Reset Section", NULL, can_eye, true, false);
		u->press_consumed = true;
	}
	int pick;
	if (ui_popup_result(u, menu_id, &pick)) {
		if (pick == 0) *out_action = LC_SEC_ACT_SOLO_MODE;
		else if (pick == 1) *out_action = LC_SEC_ACT_RESET;
	}

	float cy = 0.5f * (r.y0 + r.y1);
	draw_chevron(u, (float)(r.x0 + S(u, 30)), cy, (float)S(u, 3.6f), open, LC_DIM);
	draw_text(&u->fb, rect_make(r.x0 + S(u, 44), r.y0, r.x1 - S(u, 48), r.y1),
		title, FONT_SEMIBOLD, is_off ? LC_OFF : LC_TEXT, ALIGN_LEFT);

	if (can_eye && (hov || is_off)) {
		if (eye_hov) {
			fill_rrect(&u->fb, eye_r, (float)S(u, 4), LC_BTN_HOV);
			ui_tip(u, true, eye_id, eye_r, is_off ? "Enable section" : "Temporarily disable section");
		}
		draw_eye_icon(u, 0.5f * (eye_r.x0 + eye_r.x1), cy, (float)S(u, 6.2f), is_off, is_off ? LC_OFF : LC_DIM);
	}
}

void gui_look_subtitle(Ui *u, Rect r, const char *title) {
	draw_text(&u->fb, rect_make(r.x0 + S(u, 24), r.y0, r.x1 - S(u, 22), r.y1),
		title, FONT_SEMIBOLD, LC_LABEL, ALIGN_LEFT);
}

static void draw_flyout_glyph(Ui *u, Rect tile, int flyout_id, Color c) {
	float cx = 0.5f * (tile.x0 + tile.x1), cy = 0.5f * (tile.y0 + tile.y1);
	float d = (float)S(u, 6);
	float t = fmax2(1.3f, u->sc * 1.3f);
	if (flyout_id == LFLY_CURVE) {
		draw_line(&u->fb, cx - d, cy + d, cx - d * 0.25f, cy + d * 0.45f, t, c);
		draw_line(&u->fb, cx - d * 0.25f, cy + d * 0.45f, cx + d * 0.25f, cy - d * 0.45f, t, c);
		draw_line(&u->fb, cx + d * 0.25f, cy - d * 0.45f, cx + d, cy - d, t, c);
	} else if (flyout_id == LFLY_MIXER) {
		fill_circle(&u->fb, cx - d * 0.45f, cy - d * 0.3f, (float)S(u, 2.4f), rgb(0xe0, 0x52, 0x52));
		fill_circle(&u->fb, cx + d * 0.45f, cy - d * 0.3f, (float)S(u, 2.4f), rgb(0x52, 0xc0, 0x62));
		fill_circle(&u->fb, cx, cy + d * 0.45f, (float)S(u, 2.4f), rgb(0x52, 0x86, 0xe0));
	} else if (flyout_id == LFLY_GRADING) {
		stroke_circle(&u->fb, cx - d * 0.35f, cy + d * 0.25f, (float)S(u, 3.2f), t, c);
		stroke_circle(&u->fb, cx + d * 0.35f, cy + d * 0.25f, (float)S(u, 3.2f), t, c);
		stroke_circle(&u->fb, cx, cy - d * 0.35f, (float)S(u, 3.2f), t, c);
	} else {
		stroke_circle(&u->fb, cx, cy, (float)S(u, 5.2f), t, c);
	}
}

bool gui_look_flyout_row(Ui *u, uint32_t id, Rect r, int flyout_id, const char *title,
	bool open, bool enabled, const char *tip) {
	Rect box = rect_make(r.x0 + S(u, 24), r.y0 + S(u, 4), r.x1 - S(u, 22), r.y1 - S(u, 4));
	bool rh = raw_hover(u, box);
	if (tip && rh) ui_tip(u, true, id, box, tip);
	bool hov = enabled && ui_hover(u, box);
	bool click = enabled && ui_clicked(u, id, box);
	fill_rrect(&u->fb, box, (float)S(u, 4), hov ? LC_FLY_HOV : LC_FLY_BG);
	stroke_rrect(&u->fb, box, (float)S(u, 4), 1.0f, open ? LC_BTN_BDR : rgb(0x36, 0x36, 0x36));
	Rect tile = rect_xywh(box.x0 + S(u, 6), box.y0 + (rect_h(box) - S(u, 24)) / 2, S(u, 24), S(u, 24));
	draw_flyout_glyph(u, tile, flyout_id, enabled ? LC_LABEL : LC_OFF);
	draw_text(&u->fb, rect_make(tile.x1 + S(u, 6), box.y0, box.x1 - S(u, 22), box.y1),
		title, FONT_SEMIBOLD, enabled ? LC_TEXT : LC_OFF, ALIGN_LEFT);
	draw_chevron(u, (float)(box.x1 - S(u, 12)), 0.5f * (box.y0 + box.y1), (float)S(u, 3.4f), open, enabled ? LC_DIM : LC_OFF);
	return click;
}

bool gui_look_radio3(Ui *u, uint32_t id, Rect r, const char *l0, const char *l1, const char *l2,
	int *val, bool enabled, const char *tip) {
	const char *lbl[3] = { l0, l1, l2 };
	int x0 = r.x0 + S(u, 24), x1 = r.x1 - S(u, 22), gap = S(u, 4);
	int cw = (x1 - x0 - gap * 2) / 3;
	int y0 = r.y0 + (rect_h(r) - S(u, 24)) / 2;
	bool changed = false;
	for (int i = 0; i < 3; i++) {
		Rect cell = rect_xywh(x0 + i * (cw + gap), y0, cw, S(u, 24));
		if (gui_look_pill(u, id + (uint32_t)(i + 1), cell, lbl[i], *val == i, enabled, tip)) {
			*val = i;
			changed = true;
		}
	}
	return changed;
}

void gui_look_disabled_checkbox(Ui *u, uint32_t id, Rect r, const char *label, const char *tip) {
	Rect row = rect_make(r.x0 + S(u, 24), r.y0, r.x1 - S(u, 22), r.y1);
	if (tip && raw_hover(u, row)) ui_tip(u, true, id, row, tip);
	int box = S(u, 14);
	Rect b = rect_xywh(row.x0, (row.y0 + row.y1 - box) / 2, box, box);
	fill_rrect(&u->fb, b, (float)S(u, 3), LC_BTN);
	stroke_rrect(&u->fb, b, (float)S(u, 3), 1.0f, rgb(0x3e, 0x3e, 0x3e));
	draw_text(&u->fb, rect_make(b.x1 + S(u, 8), row.y0, row.x1, row.y1), label, FONT_BODY, LC_OFF, ALIGN_LEFT);
}
