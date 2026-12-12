/* LightCraft Edit-panel UI for ADJ_PHOTO_LOOK (docs/PLAN-EDIT-PANEL-PARITY.md).
 * Owns its #2d2d2d chrome, single scroll area, per-document state, 8 accordion bars,
 * and declarative row walker from src/adjust_look_map.c. */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include "gui_look.h"
#include <stdio.h>

void app_look_draw_flyout(App *a, Rect body, int *yp, int flyout_id, Adjust *n, bool *ch, bool *cm);

static void sync_look_state(App *a) {
	if (a->look_ui.doc != a->s.doc) {
		memset(&a->look_ui, 0, sizeof a->look_ui);
		a->look_ui.doc = a->s.doc;
		a->look_ui.open_mask = (1 << LOOK_SEC_LIGHT);
	}
}

static void draw_header_and_profile(App *a, Rect body, int *yp, Adjust *n, bool *ch, bool *cm) {
	Ui *u = &a->ui;
	int x0 = body.x0 + S(u, 24), x1 = body.x1 - S(u, 22);
	int y = *yp + S(u, 14);
	int th = S(u, 28);
	if (y + th >= body.y0 && y <= body.y1)
		draw_text(&u->fb, rect_make(x0, y, x1, y + th), "Edit", FONT_HEADING, LC_TEXT, ALIGN_LEFT);
	y += th + S(u, 10);

	int bh = S(u, 24), gap = S(u, 8);
	int w_auto = S(u, 46), w_bw = S(u, 46), w_hdr = S(u, 44), w_rst = S(u, 52);
	if (y + bh >= body.y0 && y <= body.y1) {
		int x = x0;
		gui_look_pill(u, uid("lk.auto", 0), rect_xywh(x, y, w_auto, bh), "Auto", false, false, "Auto tone not yet wired");
		x += w_auto + gap;
		if (gui_look_pill(u, uid("lk.bw", 0), rect_xywh(x, y, w_bw, bh), "B&W", n->look_bw, true, "Toggle Black & White treatment")) {
			n->look_bw = !n->look_bw;
			*ch = *cm = true;
		}
		x += w_bw + gap;
		gui_look_pill(u, uid("lk.hdr", 0), rect_xywh(x, y, w_hdr, bh), "HDR", false, false, "Requires HDR pipeline");
		Rect rr = (x + w_hdr + gap + w_rst <= x1) ? rect_xywh(x1 - w_rst, y, w_rst, bh) : rect_xywh(x0, y + bh + S(u, 6), w_rst, bh);
		if (gui_look_pill(u, uid("lk.rst", 0), rr, "Reset", false, true, "Reset all Photo Look settings")) {
			adj_look_init_defaults(n);
			*ch = *cm = true;
		}
		if (rr.y0 > y) y = rr.y0;
	}
	y += bh + S(u, 14);
	gui_look_divider(u, body.x0, body.x1, y);
	y += 1;

	/* Profile row (56px) */
	int pr_h = S(u, 56), lh = S(u, 16), dh = S(u, 26), bw = S(u, 28);
	if (y + pr_h >= body.y0 && y <= body.y1) {
		draw_text(&u->fb, rect_make(x0, y + S(u, 6), x1, y + S(u, 6) + lh), "Profile", FONT_SMALL, LC_DIM, ALIGN_LEFT);
		const char *names[ADJ_LOOK_PRESET_COUNT];
		for (int i = 0; i < ADJ_LOOK_PRESET_COUNT; i++) names[i] = adj_look_preset_name(i);
		int sel = iclamp(n->look_preset, 0, ADJ_LOOK_PRESET_COUNT - 1);
		Rect dr = rect_make(x0, y + S(u, 24), x1 - bw - S(u, 6), y + S(u, 24) + dh);
		if (ui_dropdown(u, uid("lk.prof", 0), dr, names, ADJ_LOOK_PRESET_COUNT, &sel, NULL)) {
			adj_look_apply_preset(n, sel);
			*ch = *cm = true;
		}
		Rect br = rect_xywh(x1 - bw, y + S(u, 23), bw, S(u, 28));
		gui_look_pill(u, uid("lk.brw", 0), br, "::", false, false, "Browse Profiles not yet wired");
	}
	y += pr_h;

	if (n->look_preset != 0) {
		int rh = S(u, 45);
		Rect ar = rect_make(body.x0, y, body.x1, y + rh);
		if (ar.y1 >= body.y0 && ar.y0 <= body.y1) {
			int res = gui_look_slider_row(u, uid("lk.pamt", 0), ar, "Amount", &n->look_intensity,
				0, 200, 100, 0, "%", TRACK_PLAIN, 0, 0, true, NULL);
			if (res) { *ch = true; if (res == 2) *cm = true; }
		}
		y += rh;
	}
	gui_look_divider(u, body.x0, body.x1, y);
	*yp = y + 1;
}

static void draw_disabled_stub(Ui *u, Rect body, int *yp, const LookRowSpec *r, int idx) {
	int x0 = body.x0 + S(u, 24), x1 = body.x1 - S(u, 22);
	int h = S(u, 30);
	Rect row = rect_make(body.x0, *yp, body.x1, *yp + h);
	if (row.y1 >= body.y0 && row.y0 <= body.y1) {
		if (r->kind == LR_CHECKBOX) {
			gui_look_disabled_checkbox(u, uid("lk.r", idx), row, r->label, r->tip);
		} else if (r->kind == LR_CHMIX_BTNS || r->kind == LR_LENS_BRUSH) {
			gui_look_pill(u, uid("lk.r", idx), rect_make(x0, *yp + S(u, 3), x1, *yp + S(u, 27)), r->label, false, false, r->tip);
		} else {
			draw_text(&u->fb, rect_make(x0, *yp, x0 + S(u, 104), *yp + h), r->label, FONT_BODY, LC_OFF, ALIGN_LEFT);
			const char *val = r->kind == LR_WB_ROW ? "As Shot" : (r->kind == LR_LENS_READOUT ? "None" : "Off");
			gui_look_pill(u, uid("lk.r", idx), rect_make(x0 + S(u, 108), *yp + S(u, 3), x1, *yp + S(u, 27)), val, false, false, r->tip);
		}
	}
	*yp += h + S(u, 2);
}

static void draw_row(App *a, Rect body, int *yp, const LookRowSpec *r, int idx, Adjust *n, bool *ch, bool *cm) {
	Ui *u = &a->ui;
	if (r->dep == LDEP_HDR_ON) return;
	if (r->kind == LR_SUBTITLE) {
		int h = S(u, 30);
		if (*yp + h >= body.y0 && *yp <= body.y1) gui_look_subtitle(u, rect_make(body.x0, *yp, body.x1, *yp + h), r->label);
		*yp += h;
	} else if (r->kind == LR_SLIDER) {
		int h = S(u, 45);
		Rect rr = rect_make(body.x0, *yp, body.x1, *yp + h);
		if (rr.y1 >= body.y0 && rr.y0 <= body.y1) {
			bool live = r->field_off >= 0 && look_row_dep_met(r, n);
			float dummy = r->def;
			float *ptr = r->field_off >= 0 ? (float *)((char *)n + r->field_off) : &dummy;
			const char *tip = r->field_off < 0 ? r->tip : (!live ? "Inactive until parent amount is non-zero" : NULL);
			int res = gui_look_slider_row(u, uid("lk.sl", idx), rr, r->label, ptr, r->lo, r->hi, r->def,
				r->decimals, r->suffix, r->track, r->col_lo, r->col_hi, live, tip);
			if (res) { *ch = true; if (res == 2) *cm = true; }
		}
		*yp += h;
	} else if (r->kind == LR_RADIO3) {
		int h = S(u, 34);
		Rect rr = rect_make(body.x0, *yp, body.x1, *yp + h);
		if (rr.y1 >= body.y0 && rr.y0 <= body.y1) {
			if (gui_look_radio3(u, uid("lk.r3", idx), rr, "Highlight", "Color", "Paint", &n->look_vig_style, true, NULL))
				*ch = *cm = true;
		}
		*yp += h;
	} else if (r->kind == LR_FLYOUT) {
		int h = S(u, 40);
		bool en = r->field_off >= 0;
		bool open = en && ((a->look_ui.flyout_mask & (1 << r->flyout_id)) != 0);
		const char *title = (r->flyout_id == LFLY_MIXER && n->look_bw) ? "B&W Mixer" : r->label;
		Rect rr = rect_make(body.x0, *yp, body.x1, *yp + h);
		if (rr.y1 >= body.y0 && rr.y0 <= body.y1) {
			if (gui_look_flyout_row(u, uid("lk.fl", idx), rr, r->flyout_id, title, open, en, r->tip)) {
				a->look_ui.flyout_mask ^= (1 << r->flyout_id);
				open = !open;
			}
		}
		*yp += h + S(u, 4);
		if (open) {
			app_look_draw_flyout(a, body, yp, r->flyout_id, n, ch, cm);
			*yp += S(u, 6);
		}
	} else {
		draw_disabled_stub(u, body, yp, r, idx);
	}
}

static void handle_section_action(App *a, int sec, int act, Adjust *n, bool *ch, bool *cm) {
	if (act == LC_SEC_ACT_TOGGLE) {
		bool was = (a->look_ui.open_mask & (1 << sec)) != 0;
		if (a->look_ui.solo_mode) a->look_ui.open_mask = was ? 0 : (1 << sec);
		else a->look_ui.open_mask ^= (1 << sec);
	} else if (act == LC_SEC_ACT_SOLO) {
		a->look_ui.open_mask = (a->look_ui.open_mask == (1 << sec)) ? 0 : (1 << sec);
	} else if (act == LC_SEC_ACT_EYE) {
		n->look_off ^= (1 << sec);
		*ch = *cm = true;
	} else if (act == LC_SEC_ACT_SOLO_MODE) {
		a->look_ui.solo_mode = !a->look_ui.solo_mode;
		if (a->look_ui.solo_mode && (a->look_ui.open_mask & (1 << sec))) a->look_ui.open_mask = (1 << sec);
	} else if (act == LC_SEC_ACT_RESET) {
		look_reset_section(n, sec);
		*ch = *cm = true;
	}
}

void app_draw_photo_look_panel(App *a, Rect body, Layer *l) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	sync_look_state(a);
	fill_rect(&u->fb, body, LC_BG);
	fb_set_clip(&u->fb, body);
	if (u->wheel != 0.0f && ui_hover(u, body)) {
		a->look_ui.scroll -= (int)lroundf(u->wheel * S(u, 36));
		u->wheel = 0.0f;
	}

	Adjust next = l->adjust;
	bool ch = false, cm = false;
	int y0 = body.y0 - a->look_ui.scroll;
	int y = y0;
	draw_header_and_profile(a, body, &y, &next, &ch, &cm);

	int nrows = 0;
	const LookRowSpec *rows = look_panel_rows(&nrows);
	int sec_h = S(u, 52);
	for (int sec = 0; sec < LOOK_SEC_COUNT; sec++) {
		bool open = (a->look_ui.open_mask & (1 << sec)) != 0;
		bool is_off = (next.look_off & (1 << sec)) != 0;
		bool can_eye = look_section_has_live(sec);
		Rect hr = rect_make(body.x0, y, body.x1, y + sec_h);
		int act = LC_SEC_ACT_NONE;
		if (hr.y1 >= body.y0 && hr.y0 <= body.y1)
			gui_look_section_header(u, sec, hr, look_section_title(sec), open, is_off, a->look_ui.solo_mode, can_eye, &act);
		if (act != LC_SEC_ACT_NONE) handle_section_action(a, sec, act, &next, &ch, &cm);
		y += sec_h;
		if (open) {
			for (int i = 0; i < nrows; i++)
				if (rows[i].section == sec) draw_row(a, body, &y, &rows[i], i, &next, &ch, &cm);
			y += S(u, 8);
		}
		gui_look_divider(u, body.x0, body.x1, y);
		y += 1;
	}

	int content_h = (y - y0) + S(u, 16);
	int max_scroll = imax(0, content_h - rect_h(body));
	a->look_ui.scroll = iclamp(a->look_ui.scroll, 0, max_scroll);
	if (max_scroll > 0) {
		int th = imax(S(u, 24), rect_h(body) * rect_h(body) / content_h);
		int ty = body.y0 + (int)((double)a->look_ui.scroll / (double)max_scroll * (rect_h(body) - th));
		fill_rrect(&u->fb, rect_make(body.x1 - S(u, 5), ty, body.x1 - S(u, 1), ty + th), 2.0f, rgba(255, 255, 255, 48));
	}
	if (ch || cm) layer_adjust_set(s, s->doc->active, &next, cm);
}
