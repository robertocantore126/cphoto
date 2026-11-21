/* Gradient and Paint Bucket options + live Gradient Swatch & Preset Popover. */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include "gui_dialog.h"
#include "gui_dlg_gradient.h"
#include <stdio.h>

static bool g_grad_pop;
static Rect g_grad_anchor;

typedef struct {
	int sel_kind; /* 0=color, 1=alpha, 2=cmid, 3=amid */
	int sel_idx;
	bool dragging;
	int drag_kind, drag_idx;
	uint32_t owner;
	bool picking;
	uint32_t pick_owner;
	int pick_idx;
	float pick_rgb[3];
} GradEditorState;

static GradEditorState g_ge = { 0, 0, false, 0, 0, 0, false, 0, 0, { 0, 0, 0 } };

static void draw_stop_marker(Fb *fb, int cx, int y0, int h, bool point_up, Color fill, bool selected) {
	int hw = imax(4, h / 2 - 1);
	int body_y0 = point_up ? y0 + hw : y0;
	int body_y1 = point_up ? y0 + h : y0 + h - hw;
	fill_rect(fb, rect_make(cx - hw, body_y0, cx + hw + 1, body_y1), fill);
	for (int d = 0; d < hw; d++) {
		int py = point_up ? (y0 + d) : (y0 + h - 1 - d);
		int rx = d + 1;
		fill_rect(fb, rect_make(cx - rx, py, cx + rx + 1, py + 1), fill);
	}
	Color ring = selected ? rgb(255, 196, 64) : rgb(225, 225, 225);
	stroke_rrect(fb, rect_make(cx - hw, body_y0, cx + hw + 1, body_y1), 0.0f, 1.0f, ring);
}

static void draw_diamond(Fb *fb, int cx, int cy, int r, Color fill, bool selected) {
	for (int dy = -r; dy <= r; dy++) {
		int w = r - abs(dy);
		fill_rect(fb, rect_make(cx - w, cy + dy, cx + w + 1, cy + dy + 1), fill);
	}
	if (selected) stroke_rrect(fb, rect_make(cx - r, cy - r, cx + r + 1, cy + r + 1), 0.0f, 1.0f, rgb(255, 196, 64));
}

static void draw_grad_ramp_fx(Ui *u, Rect r, const FxGradient *g) {
	int w = rect_w(r), h = rect_h(r);
	if (w <= 2 || h <= 2) return;
	for (int y = r.y0 + 1; y < r.y1 - 1; y++) {
		int cy = (y - r.y0) / imax(1, S(u, 5));
		for (int x = r.x0 + 1; x < r.x1 - 1; x++) {
			float t = (float)(x - r.x0 - 1) / (float)imax(1, w - 3);
			float col[4];
			op_gradient_sample(g, g->reverse ? 1.0f - t : t, col);
			int cx = (x - r.x0) / imax(1, S(u, 5));
			float bgv = ((cx + cy) & 1) ? 0.72f : 0.50f;
			float al = col[3];
			uint8_t cr = (uint8_t)lroundf(fclamp(col[0] * al + bgv * (1.0f - al), 0, 1) * 255.0f);
			uint8_t cg = (uint8_t)lroundf(fclamp(col[1] * al + bgv * (1.0f - al), 0, 1) * 255.0f);
			uint8_t cb = (uint8_t)lroundf(fclamp(col[2] * al + bgv * (1.0f - al), 0, 1) * 255.0f);
			u->fb.px[(size_t)y * u->fb.w + x] = rgb(cr, cg, cb);
		}
	}
	stroke_rrect(&u->fb, r, u->t.radius_sm, fmax2(1.0f, u->sc), u->t.field_border);
}

static FxGradient *grad_active_target(App *a, bool *is_layer, Layer *scratch) {
	Document *d = a->s.doc;
	const Layer *l = d ? doc_active(d) : NULL;
	if (l && l->kind == LAYER_FILL && l->fill_kind == FILL_GRADIENT && cphoto_env_on("CPHOTO_FILL_LAYERS")) {
		*is_layer = true;
		*scratch = *l;
		return &scratch->fill_grad;
	}
	*is_layer = false;
	if (!a->s.grad.has_custom || a->s.grad.custom.nc <= 0) /* unedited: shows the live colours */
		op_gradient_init_preset(&a->s.grad.custom, a->s.grad.preset, a->s.fg, a->s.bg);
	return &a->s.grad.custom;
}

static void grad_editor_track_press(Ui *u, uint32_t id_base, Rect top_tr, Rect bot_tr, FxGradient *g, bool *ch, bool *cm) {
	if (!u->pressed || u->press_consumed) return;
	uint32_t tid = id_base + 1;
	int hit_r = S(u, 7);
	if (rect_contains(top_tr, u->mx, u->my)) {
		int tx0 = top_tr.x0, tw = imax(rect_w(top_tr), 24);
		u->press_consumed = true;
		u->active = tid;
		g_ge.owner = id_base;
		g_ge.dragging = false;
		int hit = -1, hit_k = 1;
		if (g_ge.sel_kind == 1 || g_ge.sel_kind == 3) {
			for (int i = 0; i < g->na - 1; i++) {
				float m = g->amid[i] > 0.0f ? fclamp(g->amid[i], 0.13f, 0.87f) : 0.5f;
				float mt = g->aat[i] + (g->aat[i + 1] - g->aat[i]) * m;
				int mx = tx0 + (int)lroundf(mt * (float)(tw - 1));
				if (abs(u->mx - mx) <= S(u, 6)) { hit = i; hit_k = 3; break; }
			}
		}
		if (hit < 0) {
			for (int i = 0; i < g->na; i++) {
				int sx = tx0 + (int)lroundf(fclamp(g->aat[i], 0.0f, 1.0f) * (float)(tw - 1));
				if (abs(u->mx - sx) <= hit_r) { hit = i; hit_k = 1; break; }
			}
		}
		if (hit >= 0) {
			g_ge.sel_kind = g_ge.drag_kind = hit_k;
			g_ge.sel_idx = g_ge.drag_idx = hit;
			g_ge.dragging = true;
		} else if (g->na < FX_MAX_STOPS) {
			float t = fclamp((float)(u->mx - tx0) / (float)imax(1, tw - 1), 0.0f, 1.0f);
			float col[4];
			op_gradient_sample(g, t, col);
			int ni = op_gradient_add_alpha_stop(g, t, col[3]);
			if (ni >= 0) {
				g_ge.sel_kind = g_ge.drag_kind = 1;
				g_ge.sel_idx = g_ge.drag_idx = ni;
				g_ge.dragging = true;
				*ch = *cm = true;
			}
		}
	} else if (rect_contains(bot_tr, u->mx, u->my)) {
		int tx0 = bot_tr.x0, tw = imax(rect_w(bot_tr), 24);
		u->press_consumed = true;
		u->active = tid;
		g_ge.owner = id_base;
		g_ge.dragging = false;
		int hit = -1, hit_k = 0;
		if (g_ge.sel_kind == 0 || g_ge.sel_kind == 2) {
			for (int i = 0; i < g->nc - 1; i++) {
				float m = g->cmid[i] > 0.0f ? fclamp(g->cmid[i], 0.13f, 0.87f) : 0.5f;
				float mt = g->cat[i] + (g->cat[i + 1] - g->cat[i]) * m;
				int mx = tx0 + (int)lroundf(mt * (float)(tw - 1));
				if (abs(u->mx - mx) <= S(u, 6)) { hit = i; hit_k = 2; break; }
			}
		}
		if (hit < 0) {
			for (int i = 0; i < g->nc; i++) {
				int sx = tx0 + (int)lroundf(fclamp(g->cat[i], 0.0f, 1.0f) * (float)(tw - 1));
				if (abs(u->mx - sx) <= hit_r) { hit = i; hit_k = 0; break; }
			}
		}
		if (hit >= 0) {
			g_ge.sel_kind = g_ge.drag_kind = hit_k;
			g_ge.sel_idx = g_ge.drag_idx = hit;
			g_ge.dragging = true;
		} else if (g->nc < FX_MAX_STOPS) {
			float t = fclamp((float)(u->mx - tx0) / (float)imax(1, tw - 1), 0.0f, 1.0f);
			float col[4];
			op_gradient_sample(g, t, col);
			int ni = op_gradient_add_color_stop(g, t, col);
			if (ni >= 0) {
				g_ge.sel_kind = g_ge.drag_kind = 0;
				g_ge.sel_idx = g_ge.drag_idx = ni;
				g_ge.dragging = true;
				*ch = *cm = true;
			}
		}
	}
}

static void grad_editor_track_drag(Ui *u, uint32_t id_base, Rect top_tr, Rect bot_tr, FxGradient *g, bool *ch, bool *cm) {
	if (u->active != id_base + 1 || !g_ge.dragging || g_ge.owner != id_base) return;
	int tx0 = top_tr.x0, tw = imax(rect_w(top_tr), 24);
	float t = fclamp((float)(u->mx - tx0) / (float)imax(1, tw - 1), 0.0f, 1.0f);
	if (u->down) {
		if (g_ge.drag_kind == 0) {
			if (g->nc > 2 && abs(u->my - ((bot_tr.y0 + bot_tr.y1) / 2)) > S(u, 22)) {
				g_ge.sel_idx = op_gradient_del_color_stop(g, g_ge.drag_idx);
				g_ge.sel_kind = 0; g_ge.dragging = false; *ch = *cm = true;
			} else if (fabsf(t - g->cat[g_ge.drag_idx]) > 1e-4f) {
				g->cat[g_ge.drag_idx] = t;
				g_ge.sel_idx = g_ge.drag_idx = op_gradient_sort_color_stops(g, g_ge.drag_idx);
				*ch = true;
			}
		} else if (g_ge.drag_kind == 1) {
			if (g->na > 2 && abs(u->my - ((top_tr.y0 + top_tr.y1) / 2)) > S(u, 22)) {
				g_ge.sel_idx = op_gradient_del_alpha_stop(g, g_ge.drag_idx);
				g_ge.sel_kind = 1; g_ge.dragging = false; *ch = *cm = true;
			} else if (fabsf(t - g->aat[g_ge.drag_idx]) > 1e-4f) {
				g->aat[g_ge.drag_idx] = t;
				g_ge.sel_idx = g_ge.drag_idx = op_gradient_sort_alpha_stops(g, g_ge.drag_idx);
				*ch = true;
			}
		} else if (g_ge.drag_kind == 2 && g_ge.drag_idx + 1 < g->nc) {
			float span = g->cat[g_ge.drag_idx + 1] - g->cat[g_ge.drag_idx];
			if (span > 1e-4f) {
				float m = fclamp((t - g->cat[g_ge.drag_idx]) / span, 0.13f, 0.87f);
				if (fabsf(m - g->cmid[g_ge.drag_idx]) > 1e-4f) { g->cmid[g_ge.drag_idx] = m; *ch = true; }
			}
		} else if (g_ge.drag_kind == 3 && g_ge.drag_idx + 1 < g->na) {
			float span = g->aat[g_ge.drag_idx + 1] - g->aat[g_ge.drag_idx];
			if (span > 1e-4f) {
				float m = fclamp((t - g->aat[g_ge.drag_idx]) / span, 0.13f, 0.87f);
				if (fabsf(m - g->amid[g_ge.drag_idx]) > 1e-4f) { g->amid[g_ge.drag_idx] = m; *ch = true; }
			}
		}
	} else if (u->released) {
		g_ge.dragging = false;
		*cm = true;
	}
}

static void grad_editor_draw_markers(Ui *u, Rect top_tr, Rect bot_tr, const FxGradient *g) {
	int tx0 = top_tr.x0, tw = imax(rect_w(top_tr), 24), tr_h = rect_h(top_tr);
	for (int i = 0; i < g->na; i++) {
		int sx = tx0 + (int)lroundf(fclamp(g->aat[i], 0.0f, 1.0f) * (float)(tw - 1));
		uint8_t av = (uint8_t)lroundf(fclamp(g->aalpha[i], 0.0f, 1.0f) * 255.0f);
		draw_stop_marker(&u->fb, sx, top_tr.y0 + 1, tr_h - 2, false, rgb(av, av, av), g_ge.sel_kind == 1 && g_ge.sel_idx == i);
	}
	if (g_ge.sel_kind == 1 || g_ge.sel_kind == 3) {
		for (int i = 0; i < g->na - 1; i++) {
			float m = g->amid[i] > 0.0f ? fclamp(g->amid[i], 0.13f, 0.87f) : 0.5f;
			int mx = tx0 + (int)lroundf((g->aat[i] + (g->aat[i + 1] - g->aat[i]) * m) * (float)(tw - 1));
			draw_diamond(&u->fb, mx, (top_tr.y0 + top_tr.y1) / 2, S(u, 4), rgb(210, 210, 210), g_ge.sel_kind == 3 && g_ge.sel_idx == i);
		}
	}
	for (int i = 0; i < g->nc; i++) {
		int sx = tx0 + (int)lroundf(fclamp(g->cat[i], 0.0f, 1.0f) * (float)(tw - 1));
		draw_stop_marker(&u->fb, sx, bot_tr.y0 + 1, tr_h - 2, true, color_f(g->crgb[i]), g_ge.sel_kind == 0 && g_ge.sel_idx == i);
	}
	if (g_ge.sel_kind == 0 || g_ge.sel_kind == 2) {
		for (int i = 0; i < g->nc - 1; i++) {
			float m = g->cmid[i] > 0.0f ? fclamp(g->cmid[i], 0.13f, 0.87f) : 0.5f;
			int mx = tx0 + (int)lroundf((g->cat[i] + (g->cat[i + 1] - g->cat[i]) * m) * (float)(tw - 1));
			draw_diamond(&u->fb, mx, (bot_tr.y0 + bot_tr.y1) / 2, S(u, 4), rgb(210, 210, 210), g_ge.sel_kind == 2 && g_ge.sel_idx == i);
		}
	}
}

static void grad_editor_group_box(Ui *u, Rect r, const char *title) {
	fill_rrect(&u->fb, r, u->t.radius_sm, rgba(255, 255, 255, 8));
	stroke_rrect(&u->fb, r, u->t.radius_sm, fmax2(1.0f, u->sc), u->t.separator);
	draw_text(&u->fb, rect_xywh(r.x0 + S(u, 8), r.y0 + S(u, 3), S(u, 90), S(u, 16)), title, FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
}

static int grad_editor_top_bar(App *a, uint32_t id_base, int tx0, int tx1, int y, FxGradient *g, bool *ch, bool *cm) {
	Ui *u = &a->ui;
	int fh = S(u, 22);
	bool narrow = (tx1 - tx0) < S(u, 300);
	static const char *methods[3] = { "Classic", "Perceptual", "Linear" };
	int m = iclamp(g->method, 0, 2);
	draw_text(&u->fb, rect_xywh(tx0, y, S(u, 52), fh), "Method:", FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
	if (ui_dropdown(u, id_base + 50, rect_xywh(tx0 + S(u, 54), y, narrow ? (tx1 - tx0 - S(u, 54)) : S(u, 96), fh), methods, 3, &m, NULL) && m != g->method) {
		g->method = m; *ch = *cm = true;
	}
	int sy = narrow ? y + fh + S(u, 4) : y;
	float sm = fclamp(g->smoothness, 0.0f, 1.0f) * 100.0f;
	draw_text(&u->fb, rect_xywh(narrow ? tx0 : tx1 - S(u, 134), sy, S(u, 78), fh), "Smoothness:", FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
	int sn = ui_number(u, id_base + 51, rect_xywh(tx1 - S(u, 54), sy, S(u, 54), fh), &sm, 0, 100, 1, "%", 0);
	if (sn) { g->smoothness = fclamp(sm * 0.01f, 0.0f, 1.0f); *ch = true; if (sn == 2) *cm = true; }
	return (narrow ? fh * 2 + S(u, 4) : fh) + S(u, 6);
}

static int grad_editor_opacity_box(Ui *a_u, uint32_t id_base, int tx0, int tx1, int y, FxGradient *g, bool *ch, bool *cm) {
	int fh = S(a_u, 22), pad = S(a_u, 8);
	bool narrow = (tx1 - tx0) < S(a_u, 300);
	int bh = narrow ? S(a_u, 74) : S(a_u, 48);
	Rect box = rect_make(tx0, y, tx1, y + bh);
	grad_editor_group_box(a_u, box, "Opacity");
	int ry = y + S(a_u, 20), rx = tx0 + pad;
	bool is_op = (g_ge.sel_kind == 1);
	int idx = iclamp(g_ge.sel_idx, 0, g->na - 1);
	float op = is_op ? g->aalpha[idx] * 100.0f : 100.0f;
	float loc = is_op ? g->aat[idx] * 100.0f : (g_ge.sel_kind == 3 && g_ge.sel_idx + 1 < g->na ? (g->amid[g_ge.sel_idx] > 0.0f ? g->amid[g_ge.sel_idx] : 0.5f) * 100.0f : 0.0f);
	ui_disabled_push(a_u, !is_op);
	draw_text(&a_u->fb, rect_xywh(rx, ry, S(a_u, 52), fh), "Opacity:", FONT_SMALL, a_u->t.text_dim, ALIGN_LEFT);
	int on = ui_number(a_u, id_base + 30, rect_xywh(rx + S(a_u, 54), ry, S(a_u, 52), fh), &op, 0, 100, 0.5f, "%", 0);
	if (on && is_op) { g->aalpha[idx] = fclamp(op * 0.01f, 0.0f, 1.0f); *ch = true; if (on == 2) *cm = true; }
	ui_disabled_pop(a_u);
	bool is_pos = is_op || g_ge.sel_kind == 3;
	ui_disabled_push(a_u, !is_pos);
	int py = narrow ? ry + fh + S(a_u, 4) : ry;
	int px = narrow ? rx : rx + S(a_u, 114);
	draw_text(&a_u->fb, rect_xywh(px, py, S(a_u, 54), fh), "Position:", FONT_SMALL, a_u->t.text_dim, ALIGN_LEFT);
	int ln = ui_number(a_u, id_base + 31, rect_xywh(px + S(a_u, 54), py, S(a_u, 52), fh), &loc, is_op ? 0.0f : 13.0f, is_op ? 100.0f : 87.0f, 0.5f, "%", 0);
	if (ln && is_op) { g->aat[idx] = fclamp(loc * 0.01f, 0.0f, 1.0f); g_ge.sel_idx = op_gradient_sort_alpha_stops(g, idx); *ch = true; if (ln == 2) *cm = true; }
	else if (ln && g_ge.sel_kind == 3 && g_ge.sel_idx + 1 < g->na) { g->amid[g_ge.sel_idx] = fclamp(loc * 0.01f, 0.13f, 0.87f); *ch = true; if (ln == 2) *cm = true; }
	ui_disabled_pop(a_u);
	if (ui_text_button(a_u, id_base + 32, rect_xywh(tx1 - pad - S(a_u, 52), ry, S(a_u, 52), fh), "Delete", false, is_op && g->na > 2)) {
		g_ge.sel_idx = op_gradient_del_alpha_stop(g, idx); *ch = *cm = true;
	}
	return bh + S(a_u, 6);
}

static int grad_editor_color_box(App *a, uint32_t id_base, int tx0, int tx1, int y, FxGradient *g, bool *ch, bool *cm) {
	Ui *u = &a->ui;
	int fh = S(u, 22), pad = S(u, 8);
	bool narrow = (tx1 - tx0) < S(u, 310);
	int bh = narrow ? S(u, 74) : S(u, 48);
	Rect box = rect_make(tx0, y, tx1, y + bh);
	grad_editor_group_box(u, box, "Color");
	int ry = y + S(u, 20), rx = tx0 + pad;
	bool is_col = (g_ge.sel_kind == 0);
	int idx = iclamp(g_ge.sel_idx, 0, g->nc - 1);
	if (g_ge.picking && g_ge.pick_owner == id_base) {
		int pidx = iclamp(g_ge.pick_idx, 0, g->nc - 1);
		if (memcmp(g->crgb[pidx], g_ge.pick_rgb, 12) != 0) {
			memcpy(g->crgb[pidx], g_ge.pick_rgb, 12);
			*ch = true;
		}
		if (a->dialog != DLG_COLOR) { g_ge.picking = false; *cm = true; }
	}
	static const char *ctypes[3] = { "Custom", "FG", "BG" };
	int ct = 0;
	ui_disabled_push(u, !is_col);
	draw_text(&u->fb, rect_xywh(rx, ry, S(u, 36), fh), "Type:", FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
	if (ui_dropdown(u, id_base + 9, rect_xywh(rx + S(u, 38), ry, S(u, 70), fh), ctypes, 3, &ct, NULL) && is_col) {
		if (ct == 1) { memcpy(g->crgb[idx], a->s.fg, 12); *ch = *cm = true; }
		else if (ct == 2) { memcpy(g->crgb[idx], a->s.bg, 12); *ch = *cm = true; }
	}
	Rect sw = rect_xywh(rx + S(u, 114), ry, S(u, 26), fh);
	Color sc = is_col ? color_f(g->crgb[idx]) : rgba(90, 90, 90, 255);
	fill_rrect(&u->fb, sw, u->t.radius_sm, sc);
	stroke_rrect(&u->fb, sw, u->t.radius_sm, fmax2(1, u->sc), u->t.field_border);
	if (is_col && ui_clicked(u, id_base + 10, sw)) {
		memcpy(g_ge.pick_rgb, g->crgb[idx], 12);
		g_ge.picking = true;
		g_ge.pick_owner = id_base;
		g_ge.pick_idx = idx;
		app_open_color_for(a, g_ge.pick_rgb, a->dialog);
	}
	ui_disabled_pop(u);
	bool is_pos = is_col || g_ge.sel_kind == 2;
	ui_disabled_push(u, !is_pos);
	float loc = is_col ? g->cat[idx] * 100.0f : (g_ge.sel_kind == 2 && g_ge.sel_idx + 1 < g->nc ? (g->cmid[g_ge.sel_idx] > 0.0f ? g->cmid[g_ge.sel_idx] : 0.5f) * 100.0f : 0.0f);
	int py = narrow ? ry + fh + S(u, 4) : ry;
	int px = narrow ? rx : sw.x1 + S(u, 8);
	draw_text(&u->fb, rect_xywh(px, py, S(u, 52), fh), "Position:", FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
	int ln = ui_number(u, id_base + 11, rect_xywh(px + S(u, 54), py, S(u, 48), fh), &loc, is_col ? 0.0f : 13.0f, is_col ? 100.0f : 87.0f, 0.5f, "%", 0);
	if (ln && is_col) { g->cat[idx] = fclamp(loc * 0.01f, 0.0f, 1.0f); g_ge.sel_idx = op_gradient_sort_color_stops(g, idx); *ch = true; if (ln == 2) *cm = true; }
	else if (ln && g_ge.sel_kind == 2 && g_ge.sel_idx + 1 < g->nc) { g->cmid[g_ge.sel_idx] = fclamp(loc * 0.01f, 0.13f, 0.87f); *ch = true; if (ln == 2) *cm = true; }
	ui_disabled_pop(u);
	if (ui_text_button(u, id_base + 12, rect_xywh(tx1 - pad - S(u, 52), narrow ? py : ry, S(u, 52), fh), "Delete", false, is_col && g->nc > 2)) {
		g_ge.sel_idx = op_gradient_del_color_stop(g, idx); *ch = *cm = true;
	}
	return bh + S(u, 4);
}

int gui_grad_editor(App *a, uint32_t id_base, Rect r, FxGradient *g, bool *changed, bool *commit) {
	Ui *u = &a->ui;
	bool ch = false, cm = false;
	if (g->nc <= 0) op_gradient_init_preset(g, 0, a->s.fg, a->s.bg);
	if (g->na <= 0) { g->na = 2; g->aat[0] = 0.0f; g->aat[1] = 1.0f; g->aalpha[0] = 1.0f; g->aalpha[1] = 1.0f; }
	if (g_ge.sel_kind == 0) g_ge.sel_idx = iclamp(g_ge.sel_idx, 0, g->nc - 1);
	else if (g_ge.sel_kind == 1) g_ge.sel_idx = iclamp(g_ge.sel_idx, 0, g->na - 1);
	else if (g_ge.sel_kind == 2) g_ge.sel_idx = iclamp(g_ge.sel_idx, 0, imax(0, g->nc - 2));
	else if (g_ge.sel_kind == 3) g_ge.sel_idx = iclamp(g_ge.sel_idx, 0, imax(0, g->na - 2));

	int pad = S(u, 4), tr_h = S(u, 14), ramp_h = S(u, 28);
	int tx0 = r.x0 + pad, tx1 = r.x1 - pad, y = r.y0;
	y += grad_editor_top_bar(a, id_base, tx0, tx1, y, g, &ch, &cm);
	y += grad_editor_opacity_box(u, id_base, tx0, tx1, y, g, &ch, &cm);

	Rect top_tr = rect_make(tx0, y, tx1, y + tr_h);
	Rect ramp = rect_make(tx0, y + tr_h + S(u, 1), tx1, y + tr_h + S(u, 1) + ramp_h);
	Rect bot_tr = rect_make(tx0, ramp.y1 + S(u, 1), tx1, ramp.y1 + S(u, 1) + tr_h);

	draw_grad_ramp_fx(u, ramp, g);
	grad_editor_track_press(u, id_base, top_tr, bot_tr, g, &ch, &cm);
	grad_editor_track_drag(u, id_base, top_tr, bot_tr, g, &ch, &cm);
	grad_editor_draw_markers(u, top_tr, bot_tr, g);
	y = bot_tr.y1 + S(u, 8);
	y += grad_editor_color_box(a, id_base, tx0, tx1, y, g, &ch, &cm);

	if (changed) *changed = ch;
	if (commit) *commit = cm;
	return y - r.y0;
}

static void draw_grad_ramp(App *a, Rect r, int preset, bool transparency, bool reverse) {
	Ui *u = &a->ui;
	FxGradient g = { 0 };
	op_gradient_init_preset(&g, preset, a->s.fg, a->s.bg);
	g.reverse = reverse;
	if (!transparency) { for (int i = 0; i < g.na; i++) g.aalpha[i] = 1.0f; }
	draw_grad_ramp_fx(u, r, &g);
}

void gui_opts_gradient(App *a, Rect bar) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	bool is_layer = false;
	Layer scratch;
	FxGradient *ag = grad_active_target(a, &is_layer, &scratch);

	int x = gui_bar_icon(a, bar, "gradient");
	int sw_h = S(u, 22), sw_w = S(u, 96);
	Rect sw = rect_xywh(x, (bar.y0 + bar.y1 - sw_h) / 2, sw_w, sw_h);
	draw_grad_ramp_fx(u, sw, ag);
	g_grad_anchor = sw;
	if (ui_hover(u, sw) && u->pressed && !u->press_consumed) {
		u->press_consumed = true;
		g_grad_pop = false;
		gui_open_gradient_editor(a, is_layer ? GRAD_TARGET_FILL : GRAD_TARGET_TOOL, NULL,
			is_layer && a->s.doc ? a->s.doc->active : -1, -1, DLG_NONE, false);
	}
	x = sw.x1 + S(u, 10);
	static const char *types[] = { "Linear", "Radial", "Angle", "Reflected", "Diamond" };
	int t = is_layer ? ag->style : (int)s->grad.type;
	x = gui_label_at(a, x, bar, "Type:");
	if (ui_dropdown(u, uid("opt.gtype", 0), gui_field_at(a, &x, bar, S(u, 92)), types, 5, &t, NULL)) {
		s->grad.type = (GradientType)t;
		if (is_layer) {
			ag->style = t;
			layer_fill_set(s, s->doc->active, &scratch, true);
		}
	}
	if (!is_layer) {
		x = gui_label_at(a, x, bar, "Mode:");
		gui_blend_dropdown(a, uid("opt.gmode", 0), gui_field_at(a, &x, bar, S(u, 112)), &s->grad.mode);
		float op = s->grad.opacity * 100;
		x = gui_label_at(a, x, bar, "Opacity:");
		if (ui_number(u, uid("opt.gop", 0), gui_field_at(a, &x, bar, S(u, 50)), &op, 1, 100, 0.5f, "%", 0)) s->grad.opacity = op / 100;
		Rect opsl = rect_xywh(x - S(u, 6), (bar.y0 + bar.y1 - S(u, 22)) / 2, S(u, 62), S(u, 22));
		if (ui_slider(u, uid("opt.gopsl", 0), opsl, &op, 1, 100, 100, 0)) s->grad.opacity = op / 100;
		x = opsl.x1 + S(u, 8);
	} else {
		static const char *methods[3] = { "Classic", "Perceptual", "Linear" };
		int m = iclamp(ag->method, 0, 2);
		x = gui_label_at(a, x, bar, "Method:");
		if (ui_dropdown(u, uid("opt.gmth", 0), gui_field_at(a, &x, bar, S(u, 92)), methods, 3, &m, NULL)) {
			ag->method = m;
			layer_fill_set(s, s->doc->active, &scratch, true);
		}
	}
	bool rev = is_layer ? ag->reverse : s->grad.reverse;
	if (ui_checkbox(u, uid("opt.grev", 0), rect_xywh(x, bar.y0, S(u, 74), rect_h(bar)), "Reverse", &rev)) {
		s->grad.reverse = rev;
		if (is_layer) { ag->reverse = rev; layer_fill_set(s, s->doc->active, &scratch, true); }
	}
	x += S(u, 78);
	bool dith = is_layer ? ag->dither : s->grad.dither;
	if (ui_checkbox(u, uid("opt.gdith", 0), rect_xywh(x, bar.y0, S(u, 68), rect_h(bar)), "Dither", &dith)) {
		s->grad.dither = dith;
		if (is_layer) { ag->dither = dith; layer_fill_set(s, s->doc->active, &scratch, true); }
	}
	x += S(u, 72);
	if (cphoto_env_on("CPHOTO_FILL_LAYERS")) {
		ui_checkbox(u, uid("opt.gnd", 0), rect_xywh(x, bar.y0, S(u, 118), rect_h(bar)), "Non-Destructive", &s->grad.non_destructive);
		x += S(u, 122);
	}
	ui_checkbox(u, uid("opt.gtrans", 0), rect_xywh(x, bar.y0, S(u, 102), rect_h(bar)), "Transparency", &s->grad.transparency);
}

static Rect grad_pop_rect(Ui *u) {
	int pw = S(u, 376), ph = S(u, 296);
	int px = iclamp(g_grad_anchor.x0, S(u, 4), u->fb.w - pw - S(u, 4));
	int py = g_grad_anchor.y1 + S(u, 4);
	return rect_xywh(px, py, pw, ph);
}

bool gui_opts_grad_popover_open(App *a) { return g_grad_pop && a->s.tool == TOOL_GRADIENT; }

bool gui_opts_grad_popover_at(App *a, int x, int y) {
	return gui_opts_grad_popover_open(a) && rect_contains(grad_pop_rect(&a->ui), x, y);
}

void gui_opts_grad_overlay(App *a) {
	if (!g_grad_pop) return;
	if (a->s.tool != TOOL_GRADIENT) { g_grad_pop = false; return; }
	Ui *u = &a->ui;
	Rect pop = grad_pop_rect(u);
	int pw = rect_w(pop);
	if (a->dialog != DLG_COLOR && (ui_key(u, VK_ESCAPE) || (u->pressed && !u->press_consumed && !rect_contains(pop, u->mx, u->my) && !rect_contains(g_grad_anchor, u->mx, u->my)))) {
		g_grad_pop = false;
		return;
	}
	fill_rrect(&u->fb, rect_make(pop.x0 + S(u, 2), pop.y0 + S(u, 4), pop.x1 + S(u, 2), pop.y1 + S(u, 5)), u->t.radius, rgba(0, 0, 0, 96));
	fill_rrect(&u->fb, pop, u->t.radius, u->t.card);
	stroke_rrect(&u->fb, pop, u->t.radius, fmax2(1.0f, u->sc), u->t.field_border);

	bool is_layer = false;
	Layer scratch;
	FxGradient *ag = grad_active_target(a, &is_layer, &scratch);
	bool ch = false, cm = false;

	/* Preset swatches row */
	int y = pop.y0 + S(u, 10), pad = S(u, 10);
	int sw_n = 6, sw_g = S(u, 4);
	int sw_w = (pw - pad * 2 - sw_g * (sw_n - 1)) / sw_n;
	int sw_h = S(u, 22);
	for (int i = 0; i < sw_n; i++) {
		Rect sr = rect_xywh(pop.x0 + pad + i * (sw_w + sw_g), y, sw_w, sw_h);
		draw_grad_ramp(a, sr, i, a->s.grad.transparency, ag->reverse);
		if (ui_hover(u, sr)) stroke_rrect(&u->fb, sr, u->t.radius_sm, fmax2(1.5f, u->sc), u->t.accent);
		if (ui_hover(u, sr) && u->pressed && !u->press_consumed) {
			u->press_consumed = true;
			a->s.grad.preset = i;
			op_gradient_init_preset(ag, i, a->s.fg, a->s.bg);
			if (!is_layer) a->s.grad.has_custom = false; /* a preset follows the colours again */
			ch = cm = true;
		}
	}
	y += sw_h + S(u, 10);

	bool ed_ch = false, ed_cm = false;
	gui_grad_editor(a, uid("opt.ged", 0), rect_make(pop.x0 + pad, y, pop.x1 - pad, pop.y1 - S(u, 8)), ag, &ed_ch, &ed_cm);
	ch = ch || ed_ch;
	cm = cm || ed_cm;
	if (!is_layer && (ed_ch || ed_cm)) a->s.grad.has_custom = true; /* edited stops stay as edited */
	if (is_layer && (ch || cm)) {
		a->s.grad.custom = *ag;
		layer_fill_set(&a->s, a->s.doc->active, &scratch, cm);
	}
	if (rect_contains(pop, u->mx, u->my) && u->pressed) u->press_consumed = true;
}

void gui_opts_bucket(App *a, Rect bar) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	int x = gui_bar_icon(a, bar, "paint-bucket");
	x = gui_label_at(a, x, bar, "Mode:");
	gui_blend_dropdown(a, uid("opt.bmode", 0), gui_field_at(a, &x, bar, S(u, 130)), &s->bucket.mode);
	float op = s->bucket.opacity * 100;
	x = gui_label_at(a, x, bar, "Opacity:");
	if (ui_number(u, uid("opt.bop", 0), gui_field_at(a, &x, bar, S(u, 52)), &op, 1, 100, 0.5f, "%", 0)) s->bucket.opacity = op / 100;
	Rect opsl = rect_xywh(x - S(u, 6), (bar.y0 + bar.y1 - S(u, 22)) / 2, S(u, 68), S(u, 22));
	if (ui_slider(u, uid("opt.bopsl", 0), opsl, &op, 1, 100, 100, 0)) s->bucket.opacity = op / 100;
	x = opsl.x1 + S(u, 10);
	x = gui_label_at(a, x, bar, "Tolerance:");
	ui_number(u, uid("opt.btol", 0), gui_field_at(a, &x, bar, S(u, 52)), &s->bucket.tolerance, 0, 255, 0.5f, NULL, 0);
	ui_checkbox(u, uid("opt.baa", 0), rect_xywh(x, bar.y0, S(u, 86), rect_h(bar)), "Anti-alias", &s->bucket.antialias);
	x += S(u, 94);
	ui_checkbox(u, uid("opt.bcont", 0), rect_xywh(x, bar.y0, S(u, 96), rect_h(bar)), "Contiguous", &s->bucket.contiguous);
	x += S(u, 104);
	ui_checkbox(u, uid("opt.ball", 0), rect_xywh(x, bar.y0, S(u, 90), rect_h(bar)), "All Layers", &s->bucket.all_layers);
}
