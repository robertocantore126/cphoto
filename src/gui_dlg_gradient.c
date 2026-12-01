/* Modal Photoshop-style Gradient Editor dialog (DLG_GRADIENT_EDITOR). */
#define PC_MEM_TAG MEM_UI
#include "gui_dlg_gradient.h"
#include "gui_dialog.h"
#include "gui_grad_presets.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static struct {
	FxGradient work, saved;
	FxGradient *fx_ptr;
	int target_kind, layer_idx, fx_idx, preset_idx, return_dialog;
	bool hide_opacity;
	char name[48];
	int sel_kind, sel_idx; /* 0=color, 1=alpha, 2=cmid, 3=amid */
	bool dragging;
	int drag_kind, drag_idx;
	int last_kind, last_idx;
	double last_ms;
	bool picking;
	int pick_idx;
	int active_preset;
} g_ge = { .fx_idx = -1, .last_idx = -1, .active_preset = -1 };

static void ge_apply_live(App *a, bool commit) {
	op_gradient_resolve_fg_bg(&g_ge.work, a->s.fg, a->s.bg);
	Document *d = a->s.doc;
	if (g_ge.target_kind == GRAD_TARGET_MAP && d && g_ge.layer_idx >= 0 && g_ge.layer_idx < d->nlayers) {
		Adjust next = d->layers[g_ge.layer_idx]->adjust;
		grad_to_adjust(&g_ge.work, &next);
		layer_adjust_set(&a->s, g_ge.layer_idx, &next, commit);
	} else if (g_ge.target_kind == GRAD_TARGET_FILL && d && g_ge.layer_idx >= 0 && g_ge.layer_idx < d->nlayers) {
		Layer next = *d->layers[g_ge.layer_idx];
		next.fill_grad = g_ge.work;
		layer_fill_set(&a->s, g_ge.layer_idx, &next, commit);
		a->s.grad.custom = g_ge.work;
		a->s.grad.has_custom = true;
	} else if (g_ge.target_kind == GRAD_TARGET_FX && d && g_ge.layer_idx >= 0 && g_ge.layer_idx < d->nlayers) {
		Layer *l = doc_layer_mut(d, g_ge.layer_idx);
		Fx *fx = layer_fx_mut(l);
		if (g_ge.fx_idx >= 0 && g_ge.fx_idx < fx->n) {
			fx->e[g_ge.fx_idx].grad = g_ge.work;
			fx->e[g_ge.fx_idx].has_grad = true;
			fx->e[g_ge.fx_idx].enabled = true;
			g_ge.fx_ptr = &fx->e[g_ge.fx_idx].grad;
		} else if (g_ge.fx_ptr) {
			*g_ge.fx_ptr = g_ge.work;
		}
		fx->on = true;
		if (a->fx_preview) session_refresh_layer_fx(&a->s, l);
	} else if (g_ge.target_kind == GRAD_TARGET_PRESET) {
		if (commit && g_ge.preset_idx >= 0) grad_presets_update(g_ge.preset_idx, &g_ge.work);
	} else {
		a->s.grad.custom = g_ge.work;
		a->s.grad.has_custom = true;
	}
}

static void ge_restore(App *a) {
	g_ge.work = g_ge.saved;
	Document *d = a->s.doc;
	if (g_ge.target_kind == GRAD_TARGET_MAP && d && g_ge.layer_idx >= 0 && g_ge.layer_idx < d->nlayers) {
		Adjust next = d->layers[g_ge.layer_idx]->adjust;
		grad_to_adjust(&g_ge.saved, &next);
		layer_adjust_set(&a->s, g_ge.layer_idx, &next, false);
	} else if (g_ge.target_kind == GRAD_TARGET_FILL && d && g_ge.layer_idx >= 0 && g_ge.layer_idx < d->nlayers) {
		Layer next = *d->layers[g_ge.layer_idx];
		next.fill_grad = g_ge.saved;
		layer_fill_set(&a->s, g_ge.layer_idx, &next, false);
	} else if (g_ge.target_kind == GRAD_TARGET_FX && d && g_ge.layer_idx >= 0 && g_ge.layer_idx < d->nlayers) {
		Layer *l = doc_layer_mut(d, g_ge.layer_idx);
		Fx *fx = layer_fx_mut(l);
		if (g_ge.fx_idx >= 0 && g_ge.fx_idx < fx->n) {
			fx->e[g_ge.fx_idx].grad = g_ge.saved;
			g_ge.fx_ptr = &fx->e[g_ge.fx_idx].grad;
		} else if (g_ge.fx_ptr) {
			*g_ge.fx_ptr = g_ge.saved;
		}
		if (a->fx_preview) session_refresh_layer_fx(&a->s, l);
	} else if (g_ge.target_kind == GRAD_TARGET_TOOL) {
		a->s.grad.custom = g_ge.saved;
	}
}

void gui_gradient_editor_sync_live(App *a) {
	if (g_ge.picking && g_ge.pick_idx >= 0 && g_ge.pick_idx < g_ge.work.nc)
		g_ge.work.ckind[g_ge.pick_idx] = GRAD_STOP_USER;
	ge_apply_live(a, false);
}

void gui_open_gradient_editor(App *a, int target_kind, FxGradient *fx_grad, int layer_idx, int preset_idx, int return_dialog, bool hide_opacity) {
	if (!a) return;
	grad_presets_init();
	memset(&g_ge, 0, sizeof g_ge);
	g_ge.target_kind = target_kind;
	g_ge.fx_ptr = fx_grad;
	g_ge.layer_idx = layer_idx;
	g_ge.fx_idx = -1;
	g_ge.preset_idx = preset_idx;
	g_ge.return_dialog = return_dialog;
	g_ge.hide_opacity = hide_opacity;
	g_ge.last_idx = -1;
	g_ge.active_preset = preset_idx;
	snprintf(g_ge.name, sizeof g_ge.name, "Custom");

	Document *d = a->s.doc;
	if (target_kind == GRAD_TARGET_MAP && d && layer_idx >= 0 && layer_idx < d->nlayers) {
		grad_from_adjust(&d->layers[layer_idx]->adjust, &g_ge.work);
	} else if (target_kind == GRAD_TARGET_FILL && d && layer_idx >= 0 && layer_idx < d->nlayers) {
		g_ge.work = d->layers[layer_idx]->fill_grad;
	} else if (target_kind == GRAD_TARGET_FX && fx_grad) {
		g_ge.work = *fx_grad;
		if (d && layer_idx >= 0 && layer_idx < d->nlayers && d->layers[layer_idx]->fx) {
			const Fx *fx = d->layers[layer_idx]->fx;
			for (int i = 0; i < fx->n; i++) {
				if (&fx->e[i].grad == fx_grad) { g_ge.fx_idx = i; break; }
			}
			if (g_ge.fx_idx < 0 && a->fx_sel_idx >= 0 && a->fx_sel_idx < fx->n)
				g_ge.fx_idx = a->fx_sel_idx;
		}
	} else if (target_kind == GRAD_TARGET_PRESET) {
		const GradPreset *p = grad_presets_get(preset_idx);
		if (p) {
			grad_presets_resolve(a, preset_idx, &g_ge.work);
			snprintf(g_ge.name, sizeof g_ge.name, "%s", p->name);
		}
	} else {
		if (!a->s.grad.has_custom || a->s.grad.custom.nc < 2)
			op_gradient_init_preset(&a->s.grad.custom, a->s.grad.preset, a->s.fg, a->s.bg);
		g_ge.work = a->s.grad.custom;
	}
	if (g_ge.work.nc < 2) op_gradient_init_preset(&g_ge.work, 0, a->s.fg, a->s.bg);
	op_gradient_resolve_fg_bg(&g_ge.work, a->s.fg, a->s.bg);
	g_ge.saved = g_ge.work;
	a->dialog = DLG_GRADIENT_EDITOR;
	a->dlg_readonly = false;
	a->ui.focus = 0;
}

static void draw_stop(Fb *fb, int cx, int y0, int h, bool up, Color fill, bool sel) {
	int hw = imax(4, h / 2 - 1);
	int by0 = up ? y0 + hw : y0, by1 = up ? y0 + h : y0 + h - hw;
	fill_rect(fb, rect_make(cx - hw, by0, cx + hw + 1, by1), fill);
	for (int d = 0; d < hw; d++) {
		int py = up ? (y0 + d) : (y0 + h - 1 - d);
		fill_rect(fb, rect_make(cx - d - 1, py, cx + d + 2, py + 1), fill);
	}
	stroke_rrect(fb, rect_make(cx - hw, by0, cx + hw + 1, by1), 0.0f, sel ? 2.0f : 1.0f,
		sel ? rgb(255, 196, 64) : rgb(225, 225, 225));
}

static void draw_mid(Fb *fb, int cx, int cy, int r, Color fill, bool sel) {
	for (int dy = -r; dy <= r; dy++) {
		int w = r - abs(dy);
		fill_rect(fb, rect_make(cx - w, cy + dy, cx + w + 1, cy + dy + 1), fill);
	}
	if (sel) stroke_rrect(fb, rect_make(cx - r, cy - r, cx + r + 1, cy + r + 1), 0.0f, 1.0f, rgb(255, 196, 64));
}

static void ge_preset_grid(App *a, Rect c, int *y) {
	Ui *u = &a->ui;
	int pad = S(u, 4), cs = S(u, 36), ch = S(u, 24), gap = S(u, 5);
	int cols = imax(1, (rect_w(c) - pad * 2) / (cs + gap));
	int n = grad_presets_count();
	int rows = imin(3, (n + cols - 1) / cols);
	int gh = rows * (ch + gap) + pad;
	Rect box = rect_xywh(c.x0, *y, rect_w(c), gh);
	fill_rrect(&u->fb, box, u->t.radius_sm, u->t.field);
	stroke_rrect(&u->fb, box, u->t.radius_sm, 1.0f, u->t.separator);
	for (int i = 0; i < n && i < cols * 3; i++) {
		Rect cell = rect_xywh(c.x0 + pad + (i % cols) * (cs + gap), *y + pad + (i / cols) * (ch + gap), cs, ch);
		FxGradient pg;
		grad_presets_resolve(a, i, &pg);
		grad_draw_ramp_rect(u, cell, &pg, g_ge.active_preset == i);
		if (ui_clicked(u, uid("ge.pre", i), cell)) {
			const GradPreset *p = grad_presets_get(i);
			g_ge.active_preset = i;
			int st = g_ge.work.style;
			float ang = g_ge.work.angle, sc = g_ge.work.scale;
			bool al = g_ge.work.align, hv = g_ge.work.has_vec;
			bool rev = g_ge.work.reverse, dith = g_ge.work.dither;
			float x0 = g_ge.work.x0, y0 = g_ge.work.y0, x1 = g_ge.work.x1, y1 = g_ge.work.y1;
			g_ge.work = pg;
			g_ge.work.style = st; g_ge.work.angle = ang; g_ge.work.scale = sc;
			g_ge.work.align = al; g_ge.work.has_vec = hv;
			g_ge.work.reverse = rev; g_ge.work.dither = dith;
			g_ge.work.x0 = x0; g_ge.work.y0 = y0; g_ge.work.x1 = x1; g_ge.work.y1 = y1;
			if (p) snprintf(g_ge.name, sizeof g_ge.name, "%s", p->name);
			g_ge.sel_kind = 0; g_ge.sel_idx = 0;
			ge_apply_live(a, false);
		}
	}
	*y += gh + S(u, 8);
}

static bool ge_handle_strip(App *a, Rect top_tr, Rect bot_tr) {
	Ui *u = &a->ui;
	FxGradient *g = &g_ge.work;
	bool ch = false;
	int hit_r = S(u, 7), tx0 = bot_tr.x0, tw = imax(rect_w(bot_tr), 24);
	if (u->pressed && !u->press_consumed) {
		bool in_top = !g_ge.hide_opacity && rect_contains(top_tr, u->mx, u->my);
		bool in_bot = rect_contains(bot_tr, u->mx, u->my);
		if (in_top || in_bot) {
			u->press_consumed = true;
			u->active = uid("ge.strip", 0);
			g_ge.dragging = false;
			int hit = -1, hk = in_top ? 1 : 0;
			if (in_top && (g_ge.sel_kind == 1 || g_ge.sel_kind == 3)) {
				for (int i = 0; i < g->na - 1; i++) {
					float m = g->amid[i] > 0.0f ? fclamp(g->amid[i], 0.13f, 0.87f) : 0.5f;
					int mx = tx0 + (int)lroundf((g->aat[i] + (g->aat[i + 1] - g->aat[i]) * m) * (float)(tw - 1));
					if (abs(u->mx - mx) <= S(u, 6)) { hit = i; hk = 3; break; }
				}
			} else if (in_bot && (g_ge.sel_kind == 0 || g_ge.sel_kind == 2)) {
				for (int i = 0; i < g->nc - 1; i++) {
					float m = g->cmid[i] > 0.0f ? fclamp(g->cmid[i], 0.13f, 0.87f) : 0.5f;
					int mx = tx0 + (int)lroundf((g->cat[i] + (g->cat[i + 1] - g->cat[i]) * m) * (float)(tw - 1));
					if (abs(u->mx - mx) <= S(u, 6)) { hit = i; hk = 2; break; }
				}
			}
			if (hit < 0) {
				int cnt = in_top ? g->na : g->nc;
				const float *arr = in_top ? g->aat : g->cat;
				for (int i = 0; i < cnt; i++) {
					int sx = tx0 + (int)lroundf(fclamp(arr[i], 0, 1) * (float)(tw - 1));
					if (abs(u->mx - sx) <= hit_r) { hit = i; hk = in_top ? 1 : 0; break; }
				}
			}
			if (hit >= 0) {
				double now = (double)plat_ticks() * 1000.0 / (double)plat_tick_freq();
				if (hk == 0 && g_ge.last_kind == 0 && g_ge.last_idx == hit && (now - g_ge.last_ms) < 420.0) {
					g_ge.picking = true;
					g_ge.pick_idx = hit;
					g_ge.sel_kind = 0; g_ge.sel_idx = hit;
					g_ge.last_idx = -1;
					app_open_color_for(a, g->crgb[hit], DLG_GRADIENT_EDITOR);
					return false;
				}
				g_ge.last_kind = hk; g_ge.last_idx = hit; g_ge.last_ms = now;
				g_ge.sel_kind = g_ge.drag_kind = hk;
				g_ge.sel_idx = g_ge.drag_idx = hit;
				g_ge.dragging = true;
			} else {
				float t = fclamp((float)(u->mx - tx0) / (float)imax(1, tw - 1), 0, 1);
				float col[4];
				op_gradient_sample(g, t, col);
				int ni = in_top ? op_gradient_add_alpha_stop(g, t, col[3]) : op_gradient_add_color_stop(g, t, col);
				if (ni >= 0) {
					g_ge.sel_kind = g_ge.drag_kind = in_top ? 1 : 0;
					g_ge.sel_idx = g_ge.drag_idx = ni;
					g_ge.dragging = true;
					ch = true;
				}
			}
		}
	}
	if (u->active == uid("ge.strip", 0) && g_ge.dragging) {
		float t = fclamp((float)(u->mx - tx0) / (float)imax(1, tw - 1), 0, 1);
		if (u->down) {
			if (g_ge.drag_kind == 0) {
				if (g->nc > 2 && abs(u->my - (bot_tr.y0 + bot_tr.y1) / 2) > S(u, 26)) {
					g_ge.sel_idx = op_gradient_del_color_stop(g, g_ge.drag_idx);
					g_ge.sel_kind = 0; g_ge.dragging = false; ch = true;
				} else if (fabsf(t - g->cat[g_ge.drag_idx]) > 1e-4f) {
					g->cat[g_ge.drag_idx] = t;
					g_ge.sel_idx = g_ge.drag_idx = op_gradient_sort_color_stops(g, g_ge.drag_idx);
					ch = true;
				}
			} else if (g_ge.drag_kind == 1) {
				if (g->na > 2 && abs(u->my - (top_tr.y0 + top_tr.y1) / 2) > S(u, 26)) {
					g_ge.sel_idx = op_gradient_del_alpha_stop(g, g_ge.drag_idx);
					g_ge.sel_kind = 1; g_ge.dragging = false; ch = true;
				} else if (fabsf(t - g->aat[g_ge.drag_idx]) > 1e-4f) {
					g->aat[g_ge.drag_idx] = t;
					g_ge.sel_idx = g_ge.drag_idx = op_gradient_sort_alpha_stops(g, g_ge.drag_idx);
					ch = true;
				}
			} else if (g_ge.drag_kind == 2 && g_ge.drag_idx + 1 < g->nc) {
				float span = g->cat[g_ge.drag_idx + 1] - g->cat[g_ge.drag_idx];
				if (span > 1e-4f) { g->cmid[g_ge.drag_idx] = fclamp((t - g->cat[g_ge.drag_idx]) / span, 0.13f, 0.87f); ch = true; }
			} else if (g_ge.drag_kind == 3 && g_ge.drag_idx + 1 < g->na) {
				float span = g->aat[g_ge.drag_idx + 1] - g->aat[g_ge.drag_idx];
				if (span > 1e-4f) { g->amid[g_ge.drag_idx] = fclamp((t - g->aat[g_ge.drag_idx]) / span, 0.13f, 0.87f); ch = true; }
			}
		} else {
			g_ge.dragging = false;
			u->active = 0;
		}
	}
	return ch;
}

static bool ge_stops_section(App *a, Rect c, int *y) {
	Ui *u = &a->ui;
	FxGradient *g = &g_ge.work;
	int fh = S(u, 24), bh = S(u, 60);
	Rect box = rect_xywh(c.x0, *y, rect_w(c), bh);
	fill_rrect(&u->fb, box, u->t.radius_sm, rgba(255, 255, 255, 8));
	stroke_rrect(&u->fb, box, u->t.radius_sm, 1.0f, u->t.separator);
	draw_text(&u->fb, rect_xywh(box.x0 + S(u, 8), box.y0 + S(u, 4), S(u, 80), S(u, 16)), "Stops", FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
	int rx = box.x0 + S(u, 8), ry = box.y0 + S(u, 24);
	bool ch = false;
	if ((g_ge.sel_kind == 1 || g_ge.sel_kind == 3) && !g_ge.hide_opacity) {
		bool is_op = g_ge.sel_kind == 1;
		int idx = iclamp(g_ge.sel_idx, 0, g->na - 1);
		float op = is_op ? g->aalpha[idx] * 100.0f : 100.0f;
		float loc = is_op ? g->aat[idx] * 100.0f : (idx + 1 < g->na ? (g->amid[idx] > 0.0f ? g->amid[idx] : 0.5f) * 100.0f : 50.0f);
		ui_disabled_push(u, !is_op);
		draw_text(&u->fb, rect_xywh(rx, ry, S(u, 52), fh), "Opacity:", FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
		if (ui_number(u, uid("ge.op", 0), rect_xywh(rx + S(u, 54), ry, S(u, 58), fh), &op, 0, 100, 1, "%", 0) && is_op) {
			g->aalpha[idx] = fclamp(op * 0.01f, 0, 1); ch = true;
		}
		ui_disabled_pop(u);
		draw_text(&u->fb, rect_xywh(rx + S(u, 122), ry, S(u, 56), fh), "Location:", FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
		if (ui_number(u, uid("ge.loc", 0), rect_xywh(rx + S(u, 180), ry, S(u, 58), fh), &loc, is_op ? 0 : 13, is_op ? 100 : 87, 1, "%", 0)) {
			if (is_op) { g->aat[idx] = fclamp(loc * 0.01f, 0, 1); g_ge.sel_idx = op_gradient_sort_alpha_stops(g, idx); ch = true; }
			else if (idx + 1 < g->na) { g->amid[idx] = fclamp(loc * 0.01f, 0.13f, 0.87f); ch = true; }
		}
		if (ui_text_button(u, uid("ge.del", 0), rect_xywh(box.x1 - S(u, 72), ry, S(u, 64), fh), "Delete", false, is_op && g->na > 2)) {
			g_ge.sel_idx = op_gradient_del_alpha_stop(g, idx); ch = true;
		}
	} else {
		bool is_col = g_ge.sel_kind == 0;
		int idx = iclamp(g_ge.sel_idx, 0, g->nc - 1);
		draw_text(&u->fb, rect_xywh(rx, ry, S(u, 40), fh), "Color:", FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
		Rect sw = rect_xywh(rx + S(u, 42), ry + S(u, 2), S(u, 36), fh - S(u, 4));
		fill_rect(&u->fb, sw, color_f(g->crgb[idx]));
		stroke_rrect(&u->fb, sw, u->t.radius_sm, 1.0f, u->t.field_border);
		if (is_col && ui_clicked(u, uid("ge.sw", 0), sw)) {
			g_ge.picking = true; g_ge.pick_idx = idx;
			app_open_color_for(a, g->crgb[idx], DLG_GRADIENT_EDITOR);
		}
		static const char *ck_lbls[3] = { "User Color", "Foreground", "Background" };
		int ck = is_col ? iclamp(g->ckind[idx], 0, 2) : 0;
		ui_disabled_push(u, !is_col);
		if (ui_dropdown(u, uid("ge.ck", 0), rect_xywh(rx + S(u, 84), ry, S(u, 102), fh), ck_lbls, 3, &ck, NULL) && is_col && ck != g->ckind[idx]) {
			g->ckind[idx] = (uint8_t)ck;
			op_gradient_resolve_fg_bg(g, a->s.fg, a->s.bg);
			ch = true;
		}
		ui_disabled_pop(u);
		float loc = is_col ? g->cat[idx] * 100.0f : (idx + 1 < g->nc ? (g->cmid[idx] > 0.0f ? g->cmid[idx] : 0.5f) * 100.0f : 50.0f);
		draw_text(&u->fb, rect_xywh(rx + S(u, 194), ry, S(u, 54), fh), "Location:", FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
		if (ui_number(u, uid("ge.loc", 0), rect_xywh(rx + S(u, 250), ry, S(u, 56), fh), &loc, is_col ? 0 : 13, is_col ? 100 : 87, 1, "%", 0)) {
			if (is_col) { g->cat[idx] = fclamp(loc * 0.01f, 0, 1); g_ge.sel_idx = op_gradient_sort_color_stops(g, idx); ch = true; }
			else if (idx + 1 < g->nc) { g->cmid[idx] = fclamp(loc * 0.01f, 0.13f, 0.87f); ch = true; }
		}
		if (ui_text_button(u, uid("ge.del", 0), rect_xywh(box.x1 - S(u, 72), ry, S(u, 64), fh), "Delete", false, is_col && g->nc > 2)) {
			g_ge.sel_idx = op_gradient_del_color_stop(g, idx); ch = true;
		}
	}
	*y += bh + S(u, 8);
	return ch;
}

static bool ge_draw_ramp_section(App *a, Rect inner, int *y) {
	Ui *u = &a->ui;
	int tr_h = S(u, 14), ramp_h = S(u, 36);
	Rect top_tr = rect_xywh(inner.x0, *y, rect_w(inner), g_ge.hide_opacity ? 0 : tr_h);
	if (!g_ge.hide_opacity) *y += tr_h + S(u, 2);
	Rect ramp = rect_xywh(inner.x0, *y, rect_w(inner), ramp_h);
	*y += ramp_h + S(u, 2);
	Rect bot_tr = rect_xywh(inner.x0, *y, rect_w(inner), tr_h);
	*y += tr_h + S(u, 8);
	grad_draw_ramp_rect(u, ramp, &g_ge.work, false);
	int tx0 = ramp.x0, tw = imax(rect_w(ramp), 24);
	if (!g_ge.hide_opacity) {
		for (int i = 0; i < g_ge.work.na; i++) {
			int sx = tx0 + (int)lroundf(fclamp(g_ge.work.aat[i], 0, 1) * (float)(tw - 1));
			uint8_t gv = (uint8_t)lroundf(fclamp(g_ge.work.aalpha[i], 0, 1) * 255.0f);
			draw_stop(&u->fb, sx, top_tr.y0 + 1, tr_h - 2, false, rgb(gv, gv, gv), g_ge.sel_kind == 1 && g_ge.sel_idx == i);
		}
		if (g_ge.sel_kind == 1 || g_ge.sel_kind == 3) {
			for (int i = 0; i < g_ge.work.na - 1; i++) {
				float md = g_ge.work.amid[i] > 0.0f ? fclamp(g_ge.work.amid[i], 0.13f, 0.87f) : 0.5f;
				int mx = tx0 + (int)lroundf((g_ge.work.aat[i] + (g_ge.work.aat[i + 1] - g_ge.work.aat[i]) * md) * (float)(tw - 1));
				draw_mid(&u->fb, mx, (top_tr.y0 + top_tr.y1) / 2, S(u, 4), rgb(210, 210, 210), g_ge.sel_kind == 3 && g_ge.sel_idx == i);
			}
		}
	}
	for (int i = 0; i < g_ge.work.nc; i++) {
		int sx = tx0 + (int)lroundf(fclamp(g_ge.work.cat[i], 0, 1) * (float)(tw - 1));
		draw_stop(&u->fb, sx, bot_tr.y0 + 1, tr_h - 2, true, color_f(g_ge.work.crgb[i]), g_ge.sel_kind == 0 && g_ge.sel_idx == i);
	}
	if (g_ge.sel_kind == 0 || g_ge.sel_kind == 2) {
		for (int i = 0; i < g_ge.work.nc - 1; i++) {
			float md = g_ge.work.cmid[i] > 0.0f ? fclamp(g_ge.work.cmid[i], 0.13f, 0.87f) : 0.5f;
			int mx = tx0 + (int)lroundf((g_ge.work.cat[i] + (g_ge.work.cat[i + 1] - g_ge.work.cat[i]) * md) * (float)(tw - 1));
			draw_mid(&u->fb, mx, (bot_tr.y0 + bot_tr.y1) / 2, S(u, 4), rgb(210, 210, 210), g_ge.sel_kind == 2 && g_ge.sel_idx == i);
		}
	}
	return ge_handle_strip(a, top_tr, bot_tr);
}

void gui_dlg_gradient(App *a) {
	Ui *u = &a->ui;
	if (g_ge.picking) {
		g_ge.picking = false;
		if (a->dlg_color_dirty && g_ge.pick_idx >= 0 && g_ge.pick_idx < g_ge.work.nc) {
			g_ge.work.ckind[g_ge.pick_idx] = GRAD_STOP_USER;
			ge_apply_live(a, false);
		}
	}
	int w = S(u, 520), h = S(u, g_ge.hide_opacity ? 450 : 480), y = 0;
	Rect c = gui_dialog_begin_nodim(a, "Gradient Editor", w, h, &y);
	int pad = S(u, 16);
	Rect inner = rect_make(c.x0 + pad, y, c.x1 - pad, c.y1 - pad);
	if (!rect_contains(c, u->mx, u->my) && rect_contains(a->canvas_r, u->mx, u->my) && a->s.doc && g_ge.sel_kind == 0) {
		u->cursor = IDC_CROSS;
		if (u->pressed && !u->press_consumed) {
			double dx = 0, dy = 0;
			app_scr_to_doc(a, u->mx + 0.5, u->my + 0.5, &dx, &dy);
			float rgba[4] = { 0 };
			op_sample(a->s.doc, NULL, (int)floor(dx), (int)floor(dy), true, rgba);
			int idx = iclamp(g_ge.sel_idx, 0, g_ge.work.nc - 1);
			memcpy(g_ge.work.crgb[idx], rgba, 12);
			g_ge.work.ckind[idx] = GRAD_STOP_USER;
			ge_apply_live(a, false);
			u->press_consumed = true;
		}
	}
	ge_preset_grid(a, inner, &y);
	int fh = S(u, 24);
	draw_text(&u->fb, rect_xywh(inner.x0, y, S(u, 46), fh), "Name:", FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
	Rect nr = rect_xywh(inner.x0 + S(u, 48), y, rect_w(inner) - S(u, 118), fh);
	if (u->pressed && !u->press_consumed && rect_contains(nr, u->mx, u->my) && u->focus != uid("ge.name", 0)) {
		u->focus = uid("ge.name", 0);
		snprintf(u->edit, sizeof u->edit, "%s", g_ge.name);
		u->edit_fresh = true;
		u->press_consumed = true;
	}
	bool name_comm = false;
	ui_text_field(u, uid("ge.name", 0), nr, g_ge.name, (int)sizeof g_ge.name, &name_comm);
	if (ui_text_button(u, uid("ge.new", 0), rect_xywh(inner.x1 - S(u, 64), y, S(u, 64), fh), "New", false, true)) {
		g_ge.active_preset = grad_presets_add(g_ge.name, &g_ge.work);
	}
	y += fh + S(u, 6);
	bool ch = false;
	static const char *methods[3] = { "Classic", "Perceptual", "Linear" };
	int m = iclamp(g_ge.work.method, 0, 2);
	draw_text(&u->fb, rect_xywh(inner.x0, y, S(u, 52), fh), "Method:", FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
	if (ui_dropdown(u, uid("ge.meth", 0), rect_xywh(inner.x0 + S(u, 54), y, S(u, 100), fh), methods, 3, &m, NULL) && m != g_ge.work.method) {
		g_ge.work.method = m; ch = true;
	}
	float sm = fclamp(g_ge.work.smoothness, 0, 1) * 100.0f;
	draw_text(&u->fb, rect_xywh(inner.x0 + S(u, 168), y, S(u, 78), fh), "Smoothness:", FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
	if (ui_number(u, uid("ge.sm", 0), rect_xywh(inner.x0 + S(u, 248), y, S(u, 58), fh), &sm, 0, 100, 1, "%", 0)) {
		g_ge.work.smoothness = fclamp(sm * 0.01f, 0, 1); ch = true;
	}
	y += fh + S(u, 8);
	ch |= ge_draw_ramp_section(a, inner, &y);
	ch |= ge_stops_section(a, inner, &y);
	if (ch) ge_apply_live(a, false);

	int btn = gui_dialog_buttons(a, c, uid("ge.btn", 0));
	if (btn == 1) {
		ge_apply_live(a, true);
		a->dialog = g_ge.return_dialog;
	} else if (btn == -1) {
		ge_restore(a);
		a->dialog = g_ge.return_dialog;
	} else if (btn == 2) {
		g_ge.work = g_ge.saved;
		ge_apply_live(a, false);
	}
}
