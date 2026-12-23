/* The shared gradient stop editor (gui_grad_stops.h): ramp, stops, midpoints, selected-stop rows. */
#define PC_MEM_TAG MEM_UI
#include "gui_grad_stops.h"
#include "gui_dialog.h"
#include "gui_grad_presets.h"
#include <math.h>
#include <string.h>

#define TR_H 15.0f   /* a row of stop markers */
#define RAMP_H 24.0f
#define OFF_PX 26.0f /* how far off the bar a dragged stop is deleted */

void grad_stops_reset(GradStops *st) {
	memset(st, 0, sizeof *st);
	st->last_idx = -1;
}

int grad_stops_bar_h(Ui *u, bool hide_opacity) {
	return (hide_opacity ? 0 : S(u, TR_H)) + S(u, RAMP_H) + S(u, TR_H);
}

FxGradient grad_stops_shown(const GradStops *st, const FxGradient *g) {
	FxGradient out = *g;
	if (st->dragging && st->drag_off) {
		if (st->drag_kind == 0 && out.nc > 2) op_gradient_del_color_stop(&out, st->drag_idx);
		else if (st->drag_kind == 1 && out.na > 2) op_gradient_del_alpha_stop(&out, st->drag_idx);
	}
	return out;
}

static int stop_x(Rect ramp, float t) {
	int tw = imax(rect_w(ramp) - 2, 20);
	return ramp.x0 + 1 + (int)lroundf(fclamp(t, 0, 1) * (float)(tw - 1));
}

static float bar_t(Rect ramp, int mx) {
	int tw = imax(rect_w(ramp) - 2, 20);
	return fclamp((float)(mx - ramp.x0 - 1) / (float)imax(1, tw - 1), 0, 1);
}

static float mid_of(const float *mid, int i) {
	return mid[i] > 0.0f ? fclamp(mid[i], 0.05f, 0.95f) : 0.5f;
}

static int mid_x(Rect ramp, const float *at, const float *mid, int i) {
	return stop_x(ramp, at[i] + (at[i + 1] - at[i]) * mid_of(mid, i));
}

/* The selection stays in range when the gradient is replaced under it (preset, restore, undo). */
static void clamp_sel(GradStops *st, const FxGradient *g) {
	int k = st->sel_kind;
	int lim = k == 0 ? g->nc : k == 1 ? g->na : k == 2 ? g->nc - 1 : g->na - 1;
	if (lim <= 0) { st->sel_kind = 0; lim = g->nc; }
	st->sel_idx = iclamp(st->sel_idx, 0, imax(0, lim - 1));
}

static void draw_stop(Ui *u, int cx, int cy_edge, int sq, bool up, Color fill, bool sel) {
	Color bd = sel ? u->t.accent : u->t.text_dim;
	int hw = sq / 2, ptr = S(u, 5);
	int by0 = up ? cy_edge + ptr : cy_edge - ptr - sq;
	Rect body = rect_xywh(cx - hw, by0, sq, sq);
	for (int d = 0; d < ptr; d++) {
		int py = up ? (cy_edge + 1 + d) : (cy_edge - 1 - d);
		fill_rect(&u->fb, rect_make(cx - d, py, cx + d + 1, py + 1), bd);
	}
	fill_rrect(&u->fb, body, 1.0f, fill);
	stroke_rrect(&u->fb, body, 1.0f, sel ? 2.0f : 1.0f, bd);
}

static void draw_mid(Ui *u, int cx, int cy, int r, bool sel) {
	Color fill = sel ? u->t.accent : u->t.text_faint;
	for (int dy = -r; dy <= r; dy++) {
		int w = r - abs(dy);
		fill_rect(&u->fb, rect_make(cx - w, cy + dy, cx + w + 1, cy + dy + 1), fill);
	}
}

static void draw_markers(Ui *u, const GradStops *st, const FxGradient *g, Rect ramp, bool hide_opacity) {
	int sq = S(u, 10);
	if (!hide_opacity) {
		for (int i = 0; i < g->na; i++) {
			if (st->dragging && st->drag_off && st->drag_kind == 1 && st->drag_idx == i) continue;
			uint8_t gv = (uint8_t)lroundf(fclamp(g->aalpha[i], 0, 1) * 255.0f);
			draw_stop(u, stop_x(ramp, g->aat[i]), ramp.y0, sq, false, rgb(gv, gv, gv), st->sel_kind == 1 && st->sel_idx == i);
		}
		if (st->sel_kind == 1 || st->sel_kind == 3)
			for (int i = 0; i < g->na - 1; i++)
				draw_mid(u, mid_x(ramp, g->aat, g->amid, i), ramp.y0 - S(u, 5), S(u, 3), st->sel_kind == 3 && st->sel_idx == i);
	}
	for (int i = 0; i < g->nc; i++) {
		if (st->dragging && st->drag_off && st->drag_kind == 0 && st->drag_idx == i) continue;
		draw_stop(u, stop_x(ramp, g->cat[i]), ramp.y1, sq, true, color_f(g->crgb[i]), st->sel_kind == 0 && st->sel_idx == i);
	}
	if (st->sel_kind == 0 || st->sel_kind == 2)
		for (int i = 0; i < g->nc - 1; i++)
			draw_mid(u, mid_x(ramp, g->cat, g->cmid, i), ramp.y1 + S(u, 5), S(u, 3), st->sel_kind == 2 && st->sel_idx == i);
}

static void open_picker(App *a, GradStops *st, const FxGradient *g, int idx, int picker_return) {
	st->picking = true;
	st->pick_idx = idx;
	st->sel_kind = 0;
	st->sel_idx = idx;
	st->before = *g;
	memcpy(st->pick_rgb, g->crgb[idx], sizeof st->pick_rgb);
	app_open_color_for(a, st->pick_rgb, picker_return);
}

int grad_stops_pick_poll(App *a, GradStops *st, FxGradient *g) {
	if (!st->picking) return 0;
	int r = 0;
	if (st->pick_idx >= 0 && st->pick_idx < g->nc && memcmp(g->crgb[st->pick_idx], st->pick_rgb, sizeof st->pick_rgb) != 0) {
		memcpy(g->crgb[st->pick_idx], st->pick_rgb, sizeof st->pick_rgb);
		g->ckind[st->pick_idx] = GRAD_STOP_USER;
		r |= GS_CHANGED;
	}
	if (a->dialog != DLG_COLOR) {
		st->picking = false;
		if (memcmp(&st->before, g, sizeof *g) != 0) r |= GS_COMMIT;
	}
	return r;
}

/* A press on the bar: a midpoint of the selected row, else a stop (a double click on a colour stop
 * opens the Color Picker), else a new stop where it landed. */
static int bar_press(App *a, GradStops *st, Rect ramp, FxGradient *g, bool hide_opacity, int picker_return) {
	Ui *u = &a->ui;
	bool in_top = !hide_opacity && u->my < (ramp.y0 + ramp.y1) / 2;
	int hit = -1, hk = in_top ? 1 : 0;
	bool off_ramp = in_top ? u->my < ramp.y0 : u->my > ramp.y1;
	if (off_ramp && (in_top ? (st->sel_kind == 1 || st->sel_kind == 3) : (st->sel_kind == 0 || st->sel_kind == 2))) {
		int n = in_top ? g->na : g->nc;
		for (int i = 0; i < n - 1 && hit < 0; i++) {
			int mx = in_top ? mid_x(ramp, g->aat, g->amid, i) : mid_x(ramp, g->cat, g->cmid, i);
			if (abs(u->mx - mx) <= S(u, 5)) { hit = i; hk = in_top ? 3 : 2; }
		}
	}
	if (hit < 0 && off_ramp) {
		int n = in_top ? g->na : g->nc;
		const float *at = in_top ? g->aat : g->cat;
		int best = S(u, 7) + 1;
		for (int i = 0; i < n; i++) { /* the nearest stop, so close ones stay reachable */
			int d = abs(u->mx - stop_x(ramp, at[i]));
			if (d < best) { best = d; hit = i; }
		}
	}
	st->before = *g;
	if (hit >= 0) {
		double now = (double)plat_ticks() * 1000.0 / (double)plat_tick_freq();
		if (hk == 0 && st->last_kind == 0 && st->last_idx == hit && (now - st->last_ms) < 420.0) {
			st->last_idx = -1;
			open_picker(a, st, g, hit, picker_return);
			return -1;
		}
		st->last_kind = hk; st->last_idx = hit; st->last_ms = now;
		st->sel_kind = st->drag_kind = hk;
		st->sel_idx = st->drag_idx = hit;
		st->dragging = true;
		return 0;
	}
	float t = bar_t(ramp, u->mx), col[4];
	op_gradient_sample(g, t, col);
	int ni = in_top ? op_gradient_add_alpha_stop(g, t, col[3]) : op_gradient_add_color_stop(g, t, col);
	if (ni < 0) return 0;
	st->sel_kind = st->drag_kind = in_top ? 1 : 0;
	st->sel_idx = st->drag_idx = ni;
	st->dragging = true;
	return GS_CHANGED;
}

static int bar_drag(Ui *u, GradStops *st, Rect ramp, FxGradient *g) {
	int r = 0, k = st->drag_kind, i = st->drag_idx;
	float t = bar_t(ramp, u->mx);
	bool off = u->my < ramp.y0 - S(u, OFF_PX) || u->my > ramp.y1 + S(u, OFF_PX);
	if (k == 0 || k == 1) {
		bool now_off = (k == 0 ? g->nc : g->na) > 2 && off;
		if (now_off != st->drag_off) { st->drag_off = now_off; r = GS_CHANGED; }
		float *at = k == 0 ? &g->cat[i] : &g->aat[i];
		if (!now_off && fabsf(t - *at) > 1e-4f) {
			*at = t;
			st->sel_idx = st->drag_idx = k == 0 ? op_gradient_sort_color_stops(g, i) : op_gradient_sort_alpha_stops(g, i);
			r = GS_CHANGED;
		}
	} else {
		const float *at = k == 2 ? g->cat : g->aat;
		float *mid = k == 2 ? g->cmid : g->amid;
		int n = k == 2 ? g->nc : g->na;
		float span = i + 1 < n ? at[i + 1] - at[i] : 0.0f;
		if (span > 1e-4f) {
			float m = fclamp((t - at[i]) / span, 0.05f, 0.95f);
			if (fabsf(m - mid[i]) > 1e-4f) { mid[i] = m; r = GS_CHANGED; }
		}
	}
	return r;
}

static int bar_release(GradStops *st, FxGradient *g) {
	int r = 0;
	if (st->drag_off) {
		if (st->drag_kind == 0 && g->nc > 2) st->sel_idx = op_gradient_del_color_stop(g, st->drag_idx);
		else if (st->drag_kind == 1 && g->na > 2) st->sel_idx = op_gradient_del_alpha_stop(g, st->drag_idx);
		r = GS_CHANGED;
	}
	st->dragging = false;
	st->drag_off = false;
	if (memcmp(&st->before, g, sizeof *g) != 0) r |= GS_COMMIT;
	return r;
}

/* Delete/Backspace removes the selected stop (two of a kind stay), Insert adds one halfway, the
 * arrows move it by 1 % (Shift 5 %). Each is one action. */
static int bar_keys(Ui *u, GradStops *st, FxGradient *g) {
	if (u->focus != 0) return 0;
	int k = st->sel_kind;
	if ((k == 0 || k == 1) && (ui_key(u, VK_DELETE) || ui_key(u, VK_BACK))) {
		if (k == 0 && g->nc > 2) { st->sel_idx = op_gradient_del_color_stop(g, st->sel_idx); return GS_CHANGED | GS_COMMIT; }
		if (k == 1 && g->na > 2) { st->sel_idx = op_gradient_del_alpha_stop(g, st->sel_idx); return GS_CHANGED | GS_COMMIT; }
	}
	if (ui_key(u, VK_INSERT)) {
		bool op = k == 1 || k == 3;
		float col[4];
		op_gradient_sample(g, 0.5f, col);
		int ni = op ? op_gradient_add_alpha_stop(g, 0.5f, col[3]) : op_gradient_add_color_stop(g, 0.5f, col);
		if (ni >= 0) { st->sel_kind = op ? 1 : 0; st->sel_idx = ni; return GS_CHANGED | GS_COMMIT; }
	}
	int dir = ui_key(u, VK_RIGHT) ? 1 : (ui_key(u, VK_LEFT) ? -1 : 0);
	if (dir != 0 && (k == 0 || k == 1)) {
		float step = (u->mods & KMOD_SHIFT) ? 0.05f : 0.01f;
		float *at = k == 0 ? &g->cat[st->sel_idx] : &g->aat[st->sel_idx];
		*at = fclamp(*at + (float)dir * step, 0.0f, 1.0f);
		st->sel_idx = k == 0 ? op_gradient_sort_color_stops(g, st->sel_idx) : op_gradient_sort_alpha_stops(g, st->sel_idx);
		return GS_CHANGED | GS_COMMIT;
	}
	return 0;
}

int grad_stops_bar(App *a, GradStops *st, uint32_t id, Rect r, FxGradient *g, bool hide_opacity, bool keys) {
	Ui *u = &a->ui;
	int res = 0;
	clamp_sel(st, g);
	int y = r.y0 + (hide_opacity ? 0 : S(u, TR_H));
	Rect ramp = rect_make(r.x0, y, r.x1, y + S(u, RAMP_H));
	Rect area = rect_make(r.x0 - S(u, 6), r.y0, r.x1 + S(u, 6), r.y1);
	if (u->pressed && !u->press_consumed && rect_contains(area, u->mx, u->my)) {
		u->press_consumed = true;
		st->dragging = st->drag_off = false;
		int pr = bar_press(a, st, ramp, g, hide_opacity, a->dialog);
		if (pr < 0) return 0; /* the Color Picker opened */
		res |= pr;
		u->active = id;
	}
	if (u->active == id && st->dragging) {
		if (u->down) res |= bar_drag(u, st, ramp, g);
		else { res |= bar_release(st, g); u->active = 0; }
	}
	if (keys && !st->dragging) res |= bar_keys(u, st, g);
	FxGradient shown = grad_stops_shown(st, g);
	grad_draw_ramp_rect_ex(u, ramp, &shown, false, false);
	draw_markers(u, st, g, ramp, hide_opacity);
	return res;
}

int grad_stops_fields_h(Ui *u, const GradStops *st, bool hide_opacity) {
	bool mid = st->sel_kind == 2 || (st->sel_kind == 3 && !hide_opacity);
	return mid ? S(u, 30) : S(u, 60);
}

static int fields_mid(Ui *u, GradStops *st, uint32_t id, Rect inner, int *y, FxGradient *g, bool op_m) {
	int fh = S(u, 24), lw = S(u, 74), gap = S(u, 6), rx = inner.x0 + lw, nw = S(u, 72), r = 0;
	int cnt = op_m ? g->na : g->nc;
	int idx = iclamp(st->sel_idx, 0, imax(0, cnt - 2));
	float *arr = op_m ? g->amid : g->cmid;
	float mid = mid_of(arr, idx) * 100.0f;
	draw_text(&u->fb, rect_xywh(inner.x0, *y, lw, fh), "Midpoint", FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
	int n = ui_number(u, id + 1, rect_xywh(rx, *y, nw, fh), &mid, 5, 95, 1, "%", 0);
	int s = ui_slider(u, id + 2, rect_xywh(rx + nw + gap, *y, inner.x1 - (rx + nw + gap), fh), &mid, 5, 95, 50, 0);
	if (n || s) { arr[idx] = fclamp(mid * 0.01f, 0.05f, 0.95f); r = GS_CHANGED | ((n == 2 || s == 2) ? GS_COMMIT : 0); }
	*y += fh + gap;
	return r;
}

/* Location and the Delete button of the selected colour (op false) or opacity stop. */
static int fields_location(Ui *u, GradStops *st, uint32_t id, Rect inner, int *y, FxGradient *g, int idx, bool op) {
	int fh = S(u, 24), lw = S(u, 74), gap = S(u, 6), rx = inner.x0 + lw, nw = S(u, 72), r = 0;
	float *at = op ? g->aat : g->cat;
	float loc = fclamp(at[idx], 0, 1) * 100.0f;
	draw_text(&u->fb, rect_xywh(inner.x0, *y, lw, fh), "Location", FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
	int n = ui_number(u, id + 5, rect_xywh(rx, *y, nw, fh), &loc, 0, 100, 1, "%", 0);
	if (n) {
		at[idx] = fclamp(loc * 0.01f, 0, 1);
		st->sel_idx = op ? op_gradient_sort_alpha_stops(g, idx) : op_gradient_sort_color_stops(g, idx);
		r = GS_CHANGED | (n == 2 ? GS_COMMIT : 0);
	}
	Rect del_r = rect_xywh(rx + nw + gap, *y, fh, fh);
	ui_tip(u, ui_hover(u, del_r), id + 6, del_r, "Delete Stop");
	if (ui_icon_button(u, id + 7, del_r, "trash", false, (op ? g->na : g->nc) > 2)) {
		st->sel_idx = op ? op_gradient_del_alpha_stop(g, idx) : op_gradient_del_color_stop(g, idx);
		r = GS_CHANGED | GS_COMMIT;
	}
	*y += fh + gap;
	return r;
}

int grad_stops_fields(App *a, GradStops *st, uint32_t id, Rect inner, int *y, FxGradient *g, bool hide_opacity, int picker_return) {
	Ui *u = &a->ui;
	int fh = S(u, 24), lw = S(u, 74), gap = S(u, 6), rx = inner.x0 + lw, r = 0;
	clamp_sel(st, g);
	if (st->sel_kind == 2 || (st->sel_kind == 3 && !hide_opacity))
		return fields_mid(u, st, id, inner, y, g, st->sel_kind == 3);
	if (st->sel_kind == 1 && !hide_opacity) {
		int idx = iclamp(st->sel_idx, 0, g->na - 1), nw = S(u, 72);
		float op = fclamp(g->aalpha[idx], 0, 1) * 100.0f;
		draw_text(&u->fb, rect_xywh(inner.x0, *y, lw, fh), "Opacity", FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
		int n = ui_number(u, id + 3, rect_xywh(rx, *y, nw, fh), &op, 0, 100, 1, "%", 0);
		int s = ui_slider(u, id + 4, rect_xywh(rx + nw + gap, *y, inner.x1 - (rx + nw + gap), fh), &op, 0, 100, 100, 0);
		if (n || s) { g->aalpha[idx] = fclamp(op * 0.01f, 0, 1); r = GS_CHANGED | ((n == 2 || s == 2) ? GS_COMMIT : 0); }
		*y += fh + gap;
		return r | fields_location(u, st, id, inner, y, g, idx, true);
	}
	if (st->sel_kind != 0) { st->sel_kind = 0; st->sel_idx = 0; }
	int idx = iclamp(st->sel_idx, 0, g->nc - 1);
	draw_text(&u->fb, rect_xywh(inner.x0, *y, lw, fh), "Color", FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
	Rect sw = rect_xywh(rx, *y, S(u, 72), fh);
	fill_rrect(&u->fb, rect_make(sw.x0 + 2, sw.y0 + 2, sw.x1 - 2, sw.y1 - 2), u->t.radius_sm, color_f(g->crgb[idx]));
	stroke_rrect(&u->fb, sw, u->t.radius_sm, 1.0f, u->t.field_border);
	ui_tip(u, ui_hover(u, sw), id + 8, sw, "Set the stop's colour (or click the image)");
	if (ui_clicked(u, id + 9, sw)) open_picker(a, st, g, idx, picker_return);
	static const char *ck_lbls[3] = { "User Color", "Foreground", "Background" };
	int ck = iclamp(g->ckind[idx], 0, 2);
	if (ui_dropdown(u, id + 10, rect_xywh(sw.x1 + gap, *y, inner.x1 - (sw.x1 + gap), fh), ck_lbls, 3, &ck, NULL) && ck != g->ckind[idx]) {
		g->ckind[idx] = (uint8_t)ck;
		op_gradient_resolve_fg_bg(g, a->s.fg, a->s.bg);
		r = GS_CHANGED | GS_COMMIT;
	}
	*y += fh + gap;
	return r | fields_location(u, st, id, inner, y, g, idx, false);
}
