/* LightCraft Edit-panel UI for ADJ_PHOTO_LOOK (docs/PLAN-EDIT-PANEL-PARITY.md).
 * Owns its #2d2d2d chrome, single scroll area, per-document state, 8 accordion bars,
 * Custom Profile Save/Rename/Delete manager, and declarative row walker. */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include "gui_look.h"
#include "adjust_look_profiles.h"
#include <stdio.h>
#include <string.h>

void app_look_draw_flyout(App *a, Rect body, int *yp, int flyout_id, Adjust *n, bool *ch, bool *cm);

static void sync_look_state(App *a) {
	if (a->look_ui.doc != a->s.doc) {
		memset(&a->look_ui, 0, sizeof a->look_ui);
		a->look_ui.doc = a->s.doc;
		a->look_ui.open_mask = (1 << LOOK_SEC_LIGHT);
		snprintf(a->look_ui.profile_name, sizeof a->look_ui.profile_name, "My Look");
	}
}

static void apply_auto_tone(App *a, Adjust *n) {
	const Document *d = a->s.doc;
	double sum = 0.0, sum2 = 0.0;
	int cnt = 0;
	if (d && d->w > 0 && d->h > 0) {
		for (int li = 0; li < d->nlayers; li++) {
			const Layer *ly = d->layers[li];
			if (!ly->visible || ly->kind != LAYER_RASTER) continue;
			int step = (imax(d->w, d->h) + 47) / 48; /* rounded up: at most 48 samples a side */
			int sw = imax(1, d->w / step), sh = imax(1, d->h / step);
			float buf[48 * 48 * 4];
			surface_read_rgba_step(&ly->pixels, -ly->ox, -ly->oy, sw, sh, step, buf);
			for (int i = 0; i < sw * sh; i++) {
				const float *px = buf + i * 4;
				if (px[3] < 0.05f) continue;
				double L = 0.299 * px[0] + 0.587 * px[1] + 0.114 * px[2];
				sum += L; sum2 += L * L; cnt++;
			}
			break;
		}
	}
	double mean = cnt > 0 ? sum / cnt : 0.45;
	double std = cnt > 0 ? sqrt(fmax(0.0, sum2 / cnt - mean * mean)) : 0.22;
	n->look_exposure = fclamp((float)((0.48 - mean) * 2.2), -2.0f, 2.0f);
	n->look_contrast = fclamp((float)((0.24 - std) * 140.0), -25.0f, 35.0f);
	n->look_highlights = -18.0f;
	n->look_shadows = 22.0f;
	n->look_whites = 10.0f;
	n->look_blacks = -8.0f;
	n->look_vibrance = 14.0f;
}

static void draw_profile_manager(App *a, Rect body, int *yp, Adjust *n, bool *ch, bool *cm) {
	Ui *u = &a->ui;
	int x0 = body.x0 + S(u, 24), x1 = body.x1 - S(u, 22), gap = S(u, 6);
	int fh = S(u, 24), bh = S(u, 24);
	int cidx = adj_look_custom_find(n->look_preset);
	bool is_custom = cidx >= 0;

	if (*yp + fh + bh + S(u, 14) >= body.y0 && *yp <= body.y1) {
		bool enter = false;
		ui_text_field(u, uid("lk.pname", 0), rect_make(x0, *yp, x1, *yp + fh),
			a->look_ui.profile_name, (int)sizeof a->look_ui.profile_name, &enter);
		int y2 = *yp + fh + S(u, 6);
		int bw = (x1 - x0 - gap * 2) / 3;
		if (gui_look_pill(u, uid("lk.psav", 0), rect_xywh(x0, y2, bw, bh), "Save", false, true, "Save current settings (all sections) as custom profile") || enter) {
			int saved = adj_look_custom_save(a->look_ui.profile_name, n);
			if (saved >= 0) {
				n->look_preset = adj_look_custom_id(saved);
				*ch = *cm = true;
			}
		}
		if (gui_look_pill(u, uid("lk.pren", 0), rect_xywh(x0 + bw + gap, y2, bw, bh), "Rename", false, is_custom, "Rename selected custom profile")) {
			adj_look_custom_rename(cidx, a->look_ui.profile_name);
		}
		if (gui_look_pill(u, uid("lk.pdel", 0), rect_xywh(x0 + (bw + gap) * 2, y2, bw, bh), "Delete", false, is_custom, "Delete selected custom profile")) {
			adj_look_custom_delete(cidx);
			n->look_preset = 0;
			*ch = *cm = true;
		}
	}
	*yp += fh + bh + S(u, 14);
}

static void draw_header_and_profile(App *a, Rect body, int *yp, Adjust *n, bool *ch, bool *cm) {
	Ui *u = &a->ui;
	int x0 = body.x0 + S(u, 24), x1 = body.x1 - S(u, 22);
	int y = *yp + S(u, 14), th = S(u, 28);
	if (y + th >= body.y0 && y <= body.y1)
		draw_text(&u->fb, rect_make(x0, y, x1, y + th), "Edit", FONT_HEADING, LC_TEXT, ALIGN_LEFT);
	y += th + S(u, 10);

	int bh = S(u, 24), gap = S(u, 8);
	int w_auto = S(u, 46), w_bw = S(u, 46), w_hdr = S(u, 44), w_rst = S(u, 52);
	if (y + bh >= body.y0 && y <= body.y1) {
		int x = x0;
		if (gui_look_pill(u, uid("lk.auto", 0), rect_xywh(x, y, w_auto, bh), "Auto", false, true, "Auto-balance Exposure, Contrast, and Tone")) {
			apply_auto_tone(a, n);
			*ch = *cm = true;
		}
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

	/* Profile row (56px) + Custom Profile Manager toggle */
	int pr_h = S(u, 56), lh = S(u, 16), dh = S(u, 26), bw = S(u, 28);
	int nc = adj_look_custom_count(), total = ADJ_LOOK_PRESET_COUNT + nc;
	if (y + pr_h >= body.y0 && y <= body.y1) {
		draw_text(&u->fb, rect_make(x0, y + S(u, 6), x1, y + S(u, 6) + lh), "Profile", FONT_SMALL, LC_DIM, ALIGN_LEFT);
		const char *names[ADJ_LOOK_PRESET_COUNT + LOOK_CUSTOM_MAX];
		bool seps[ADJ_LOOK_PRESET_COUNT + LOOK_CUSTOM_MAX] = { 0 };
		for (int i = 0; i < ADJ_LOOK_PRESET_COUNT; i++) names[i] = adj_look_preset_name(i);
		for (int i = 0; i < nc; i++) {
			names[ADJ_LOOK_PRESET_COUNT + i] = adj_look_custom_name(i);
			if (i == 0) seps[ADJ_LOOK_PRESET_COUNT] = true;
		}
		int cur = adj_look_custom_find(n->look_preset); /* a deleted profile shows as Neutral (Custom) */
		int sel = cur >= 0 ? ADJ_LOOK_PRESET_COUNT + cur : n->look_preset >= 0 && n->look_preset < ADJ_LOOK_PRESET_COUNT ? n->look_preset : 0;
		Rect dr = rect_make(x0, y + S(u, 24), x1 - bw - S(u, 6), y + S(u, 24) + dh);
		if (ui_dropdown(u, uid("lk.prof", 0), dr, names, total, &sel, nc > 0 ? seps : NULL)) {
			if (sel < ADJ_LOOK_PRESET_COUNT) adj_look_apply_preset(n, sel);
			else {
				adj_look_custom_apply(n, sel - ADJ_LOOK_PRESET_COUNT);
				snprintf(a->look_ui.profile_name, sizeof a->look_ui.profile_name, "%s", adj_look_custom_name(sel - ADJ_LOOK_PRESET_COUNT));
			}
			*ch = *cm = true;
		}
		Rect br = rect_xywh(x1 - bw, y + S(u, 23), bw, S(u, 28));
		if (gui_look_pill(u, uid("lk.brw", 0), br, "::", a->look_ui.profile_mgr, true, "Save, rename, or delete custom profiles"))
			a->look_ui.profile_mgr = !a->look_ui.profile_mgr;
	}
	y += pr_h;
	if (a->look_ui.profile_mgr) draw_profile_manager(a, body, &y, n, ch, cm);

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

static void draw_ctrl_row(Ui *u, Rect body, int *yp, const LookRowSpec *r, int idx, Adjust *n, bool *ch, bool *cm) {
	int x0 = body.x0 + S(u, 24), x1 = body.x1 - S(u, 22), h = S(u, 30);
	Rect row = rect_make(body.x0, *yp, body.x1, *yp + h);
	if (row.y1 >= body.y0 && row.y0 <= body.y1) {
		if (r->kind == LR_CHECKBOX && r->field_off >= 0) {
			bool *bv = (bool *)((char *)n + r->field_off);
			if (ui_checkbox(u, uid("lk.cb", idx), rect_make(x0, *yp, x1, *yp + h), r->label, bv)) *ch = *cm = true;
		} else if (r->kind == LR_CHECKBOX) {
			gui_look_disabled_checkbox(u, uid("lk.r", idx), row, r->label, r->tip);
		} else if (r->kind == LR_WB_ROW) {
			static const char *wb[9] = { "As Shot", "Auto", "Daylight", "Cloudy", "Shade", "Tungsten", "Fluorescent", "Flash", "Custom" };
			static const float wb_t[9][2] = { {0,0}, {4,2}, {0,0}, {18,4}, {32,8}, {-42,-6}, {-12,22}, {12,2}, {0,0} };
			draw_text(&u->fb, rect_make(x0, *yp, x0 + S(u, 96), *yp + h), r->label, FONT_BODY, LC_DIM, ALIGN_LEFT);
			int sel = iclamp(n->look_wb_mode, 0, 8);
			if (ui_dropdown(u, uid("lk.wb", 0), rect_make(x0 + S(u, 100), *yp + S(u, 3), x1, *yp + S(u, 27)), wb, 9, &sel, NULL)) {
				n->look_wb_mode = sel;
				if (sel != 8) { n->look_temp = wb_t[sel][0]; n->look_tint = wb_t[sel][1]; }
				*ch = *cm = true;
			}
		} else if (r->kind == LR_DROPDOWN && r->field_off >= 0) {
			static const char *foc[4] = { "Subject (Center)", "Upper", "Lower", "Tilt-Shift" };
			static const char *shp[4] = { "Circle", "5-Blade", "6-Blade", "8-Blade" };
			bool is_foc = strcmp(r->id, "lensBlur.focus") == 0;
			draw_text(&u->fb, rect_make(x0, *yp, x0 + S(u, 96), *yp + h), r->label, FONT_BODY, LC_DIM, ALIGN_LEFT);
			int *iv = (int *)((char *)n + r->field_off);
			if (ui_dropdown(u, uid("lk.dd", idx), rect_make(x0 + S(u, 100), *yp + S(u, 3), x1, *yp + S(u, 27)), is_foc ? foc : shp, 4, iv, NULL))
				*ch = *cm = true;
		} else if (r->kind == LR_CHMIX_BTNS) {
			if (gui_look_pill(u, uid("lk.swp", 0), rect_make(x0, *yp + S(u, 3), x1, *yp + S(u, 27)), r->label, false, true, "Swap Red and Blue output channels")) {
				for (int c = 0; c < 3; c++) { float tmp = n->look_chmix[0][c]; n->look_chmix[0][c] = n->look_chmix[2][c]; n->look_chmix[2][c] = tmp; }
				*ch = *cm = true;
			}
		} else if (r->kind == LR_LENS_BRUSH) {
			gui_look_pill(u, uid("lk.r", idx), rect_make(x0, *yp + S(u, 3), x1, *yp + S(u, 27)), r->label, false, false, r->tip);
		} else {
			draw_text(&u->fb, rect_make(x0, *yp, x0 + S(u, 104), *yp + h), r->label, FONT_BODY, LC_OFF, ALIGN_LEFT);
			const char *val = r->kind == LR_LENS_READOUT ? "Standard" : "Off";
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
			const char *tip = r->field_off < 0 ? r->tip : (!live ? "Inactive until parent toggle/amount is enabled" : NULL);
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
		draw_ctrl_row(u, body, yp, r, idx, n, ch, cm);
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
