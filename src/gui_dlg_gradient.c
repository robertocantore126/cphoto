/* PhotoCraft-style compact Gradient Editor dialog (DLG_GRADIENT_EDITOR). */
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
	int saved_tool_type;
	bool saved_tool_rev, saved_tool_dith;
	int sel_kind, sel_idx; /* 0=color, 1=alpha, 2=cmid, 3=amid */
	bool dragging, drag_off;
	int drag_kind, drag_idx;
	int last_kind, last_idx;
	double last_ms;
	bool picking;
	int pick_idx;
	int active_preset, group_idx, page;
} g_ge = { .fx_idx = -1, .last_idx = -1, .active_preset = -1 };

static FxGradient ge_preview_grad(void) {
	FxGradient g = g_ge.work;
	if (g_ge.dragging && g_ge.drag_off) {
		if (g_ge.drag_kind == 0 && g.nc > 2) op_gradient_del_color_stop(&g, g_ge.drag_idx);
		else if (g_ge.drag_kind == 1 && g.na > 2) op_gradient_del_alpha_stop(&g, g_ge.drag_idx);
	}
	return g;
}

static void ge_apply_grad(App *a, const FxGradient *src, bool commit) {
	FxGradient val = *src;
	op_gradient_resolve_fg_bg(&val, a->s.fg, a->s.bg);
	Document *d = a->s.doc;
	if (g_ge.target_kind == GRAD_TARGET_MAP && d && g_ge.layer_idx >= 0 && g_ge.layer_idx < d->nlayers) {
		Adjust next = d->layers[g_ge.layer_idx]->adjust;
		grad_to_adjust(&val, &next);
		layer_adjust_set(&a->s, g_ge.layer_idx, &next, commit);
	} else if (g_ge.target_kind == GRAD_TARGET_FILL && d && g_ge.layer_idx >= 0 && g_ge.layer_idx < d->nlayers) {
		Layer next = *d->layers[g_ge.layer_idx];
		next.fill_grad = val;
		layer_fill_set(&a->s, g_ge.layer_idx, &next, commit);
		a->s.grad.custom = val;
		a->s.grad.has_custom = true;
	} else if (g_ge.target_kind == GRAD_TARGET_FX && d && g_ge.layer_idx >= 0 && g_ge.layer_idx < d->nlayers) {
		Layer *l = doc_layer_mut(d, g_ge.layer_idx);
		Fx *fx = layer_fx_mut(l);
		if (g_ge.fx_idx >= 0 && g_ge.fx_idx < fx->n) {
			fx->e[g_ge.fx_idx].grad = val;
			fx->e[g_ge.fx_idx].has_grad = true;
			fx->e[g_ge.fx_idx].enabled = true;
			g_ge.fx_ptr = &fx->e[g_ge.fx_idx].grad;
		} else if (g_ge.fx_ptr) {
			*g_ge.fx_ptr = val;
		}
		fx->on = true;
		if (a->fx_preview) session_refresh_layer_fx(&a->s, l);
	} else if (g_ge.target_kind == GRAD_TARGET_PRESET) {
		if (commit && g_ge.preset_idx >= 0) grad_presets_update(g_ge.preset_idx, &val);
	} else {
		a->s.grad.custom = val;
		a->s.grad.has_custom = true;
		a->s.grad.type = (GradientType)iclamp(val.style, GRAD_LINEAR, GRAD_DIAMOND);
		a->s.grad.reverse = val.reverse;
		a->s.grad.dither = val.dither;
	}
}

static void ge_apply_live(App *a, bool commit) {
	FxGradient g = ge_preview_grad();
	ge_apply_grad(a, &g, commit);
}

static void ge_restore(App *a) {
	g_ge.work = g_ge.saved;
	g_ge.dragging = false;
	g_ge.drag_off = false;
	if (g_ge.target_kind == GRAD_TARGET_TOOL) {
		a->s.grad.type = (GradientType)g_ge.saved_tool_type;
		a->s.grad.reverse = g_ge.saved_tool_rev;
		a->s.grad.dither = g_ge.saved_tool_dith;
	}
	ge_apply_grad(a, &g_ge.saved, false);
}

void gui_gradient_editor_sync_live(App *a) {
	if (g_ge.picking && g_ge.pick_idx >= 0 && g_ge.pick_idx < g_ge.work.nc)
		g_ge.work.ckind[g_ge.pick_idx] = GRAD_STOP_USER;
	ge_apply_live(a, false);
}

static int find_group_idx(const char *grp) {
	int ng = grad_presets_group_count();
	for (int i = 0; i < ng; i++)
		if (grp && strcmp(grad_presets_group_name(i), grp) == 0) return i;
	return 0;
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
	g_ge.saved_tool_type = (int)a->s.grad.type;
	g_ge.saved_tool_rev = a->s.grad.reverse;
	g_ge.saved_tool_dith = a->s.grad.dither;

	Document *d = a->s.doc;
	if (target_kind == GRAD_TARGET_MAP && d && layer_idx >= 0 && layer_idx < d->nlayers) {
		grad_from_adjust(&d->layers[layer_idx]->adjust, &g_ge.work);
	} else if (target_kind == GRAD_TARGET_FILL && d && layer_idx >= 0 && layer_idx < d->nlayers) {
		g_ge.work = d->layers[layer_idx]->fill_grad;
	} else if (target_kind == GRAD_TARGET_FX && fx_grad) {
		g_ge.work = *fx_grad;
		if (d && layer_idx >= 0 && layer_idx < d->nlayers && d->layers[layer_idx]->fx) {
			const Fx *fx = d->layers[layer_idx]->fx;
			for (int i = 0; i < fx->n; i++)
				if (&fx->e[i].grad == fx_grad) { g_ge.fx_idx = i; break; }
			if (g_ge.fx_idx < 0 && a->fx_sel_idx >= 0 && a->fx_sel_idx < fx->n)
				g_ge.fx_idx = a->fx_sel_idx;
		}
	} else if (target_kind == GRAD_TARGET_PRESET) {
		const GradPreset *p = grad_presets_get(preset_idx);
		if (p) {
			grad_presets_resolve(a, preset_idx, &g_ge.work);
			g_ge.group_idx = find_group_idx(p->group);
		}
	} else {
		if (!a->s.grad.has_custom || a->s.grad.custom.nc < 2)
			op_gradient_init_preset(&a->s.grad.custom, a->s.grad.preset, a->s.fg, a->s.bg);
		g_ge.work = a->s.grad.custom;
		g_ge.work.style = (int)a->s.grad.type;
		g_ge.work.reverse = a->s.grad.reverse;
		g_ge.work.dither = a->s.grad.dither;
	}
	if (g_ge.work.nc < 2) op_gradient_init_preset(&g_ge.work, 0, a->s.fg, a->s.bg);
	op_gradient_resolve_fg_bg(&g_ge.work, a->s.fg, a->s.bg);
	g_ge.saved = g_ge.work;
	a->dialog = DLG_GRADIENT_EDITOR;
	a->dlg_readonly = false;
	a->ui.focus = 0;
}

static void ge_section_hdr(Ui *u, Rect inner, int *y, const char *title) {
	int hh = S(u, 18);
	draw_text(&u->fb, rect_xywh(inner.x0, *y, rect_w(inner), hh), title, FONT_SEMIBOLD, u->t.text_dim, ALIGN_LEFT);
	int tw = text_width(FONT_SEMIBOLD, title) + S(u, 8);
	if (tw < rect_w(inner))
		fill_rect(&u->fb, rect_make(inner.x0 + tw, *y + hh / 2, inner.x1, *y + hh / 2 + 1), u->t.separator);
	*y += hh + S(u, 4);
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
	stroke_rrect(&u->fb, body, 1.0f, 1.0f, bd);
}

static void draw_mid(Ui *u, int cx, int cy, int r, bool sel) {
	Color fill = sel ? u->t.accent : u->t.text_faint;
	for (int dy = -r; dy <= r; dy++) {
		int w = r - abs(dy);
		fill_rect(&u->fb, rect_make(cx - w, cy + dy, cx + w + 1, cy + dy + 1), fill);
	}
}

static int collect_group_indices(int gi, int *out, int cap) {
	const char *gname = grad_presets_group_name(gi);
	int n = grad_presets_count(), cnt = 0;
	for (int i = 0; i < n && cnt < cap; i++) {
		const GradPreset *p = grad_presets_get(i);
		if (p && strcmp(p->group, gname) == 0) out[cnt++] = i;
	}
	return cnt;
}

static void ge_presets_section(App *a, Rect inner, int *y) {
	Ui *u = &a->ui;
	ge_section_hdr(u, inner, y, "Presets");
	int fh = S(u, 24), gap = S(u, 5);
	int ng = grad_presets_group_count();
	const char *gnames[16];
	for (int i = 0; i < ng && i < 16; i++) gnames[i] = grad_presets_group_name(i);
	int gw = S(u, 148), bw = S(u, 118);
	if (ui_dropdown(u, uid("ge.grp", 0), rect_xywh(inner.x0, *y, gw, fh), gnames, ng, &g_ge.group_idx, NULL))
		g_ge.page = 0;
	if (ui_text_button(u, uid("ge.save", 0), rect_xywh(inner.x1 - bw, *y, bw, fh), "Save As Preset", false, true)) {
		char nm[48];
		snprintf(nm, sizeof nm, "Preset %d", grad_presets_count() + 1);
		g_ge.active_preset = grad_presets_add(nm, &g_ge.work);
		g_ge.group_idx = ng - 1;
		int tmp[GRAD_PRESET_MAX];
		int cnt = collect_group_indices(g_ge.group_idx, tmp, GRAD_PRESET_MAX);
		g_ge.page = imax(0, (cnt - 1) / 12);
	}
	*y += fh + S(u, 6);

	int idx[GRAD_PRESET_MAX];
	int cnt = collect_group_indices(g_ge.group_idx, idx, GRAD_PRESET_MAX);
	if (cnt == 0) {
		draw_text(&u->fb, rect_xywh(inner.x0, *y, rect_w(inner), fh), "No custom presets yet", FONT_SMALL, u->t.text_faint, ALIGN_LEFT);
		*y += fh + S(u, 6);
		return;
	}
	int cols = 6, cw = (rect_w(inner) - gap * (cols - 1)) / cols, ch = S(u, 22);
	int start = g_ge.page * 12;
	if (start >= cnt) { g_ge.page = 0; start = 0; }
	int shown = imin(12, cnt - start);
	int rows = (shown + cols - 1) / cols;
	for (int k = 0; k < shown; k++) {
		int pi = idx[start + k];
		const GradPreset *p = grad_presets_get(pi);
		Rect cell = rect_xywh(inner.x0 + (k % cols) * (cw + gap), *y + (k / cols) * (ch + gap), cw, ch);
		FxGradient pg;
		grad_presets_resolve(a, pi, &pg);
		grad_draw_ramp_rect(u, cell, &pg, g_ge.active_preset == pi);
		if (p) ui_tip(u, ui_hover(u, cell), uid("ge.ptip", k), cell, p->name);
		if (ui_clicked(u, uid("ge.pre", k), cell)) {
			g_ge.active_preset = pi;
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
			g_ge.sel_kind = 0; g_ge.sel_idx = 0;
			ge_apply_live(a, false);
		}
	}
	*y += rows * (ch + gap) + S(u, 4);
	int pages = (cnt + 11) / 12;
	if (pages > 1) { /* more than one page of 12: step through them */
		int bs = S(u, 22);
		if (ui_icon_button(u, uid("ge.pgp", 0), rect_xywh(inner.x0, *y, bs, bs), "chevron-left", false, g_ge.page > 0)) g_ge.page--;
		if (ui_icon_button(u, uid("ge.pgn", 0), rect_xywh(inner.x0 + bs + S(u, 4), *y, bs, bs), "chevron-right", false, g_ge.page + 1 < pages)) g_ge.page++;
		char pl[32];
		snprintf(pl, sizeof pl, "Page %d of %d", g_ge.page + 1, pages);
		draw_text(&u->fb, rect_xywh(inner.x0 + 2 * bs + S(u, 12), *y, S(u, 120), bs), pl, FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
		*y += bs + S(u, 4);
	}
}

static bool ge_handle_strip(App *a, Rect top_tr, Rect ramp, Rect bot_tr) {
	Ui *u = &a->ui;
	FxGradient *g = &g_ge.work;
	bool ch = false;
	int hit_r = S(u, 7), tx0 = ramp.x0, tw = imax(rect_w(ramp), 24);
	Rect all_strip = rect_make(ramp.x0, g_ge.hide_opacity ? ramp.y0 : top_tr.y0, ramp.x1, bot_tr.y1);
	if (u->pressed && !u->press_consumed && rect_contains(all_strip, u->mx, u->my)) {
		u->press_consumed = true;
		u->active = uid("ge.strip", 0);
		g_ge.dragging = false;
		g_ge.drag_off = false;
		bool in_top = !g_ge.hide_opacity && u->my < (ramp.y0 + ramp.y1) / 2;
		bool in_bot = !in_top;
		int hit = -1, hk = in_top ? 1 : 0;
		if (in_top && u->my < ramp.y0 && (g_ge.sel_kind == 1 || g_ge.sel_kind == 3)) {
			for (int i = 0; i < g->na - 1; i++) {
				float m = g->amid[i] > 0.0f ? fclamp(g->amid[i], 0.05f, 0.95f) : 0.5f;
				int mx = tx0 + (int)lroundf((g->aat[i] + (g->aat[i + 1] - g->aat[i]) * m) * (float)(tw - 1));
				if (abs(u->mx - mx) <= S(u, 5)) { hit = i; hk = 3; break; }
			}
		} else if (in_bot && u->my > ramp.y1 && (g_ge.sel_kind == 0 || g_ge.sel_kind == 2)) {
			for (int i = 0; i < g->nc - 1; i++) {
				float m = g->cmid[i] > 0.0f ? fclamp(g->cmid[i], 0.05f, 0.95f) : 0.5f;
				int mx = tx0 + (int)lroundf((g->cat[i] + (g->cat[i + 1] - g->cat[i]) * m) * (float)(tw - 1));
				if (abs(u->mx - mx) <= S(u, 5)) { hit = i; hk = 2; break; }
			}
		}
		if (hit < 0 && ((in_top && u->my < ramp.y0) || (in_bot && u->my > ramp.y1))) {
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
				g_ge.picking = true; g_ge.pick_idx = hit;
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
	if (u->active == uid("ge.strip", 0) && g_ge.dragging) {
		float t = fclamp((float)(u->mx - tx0) / (float)imax(1, tw - 1), 0, 1);
		bool off = u->my < ramp.y0 - S(u, 26) || u->my > ramp.y1 + S(u, 26);
		if (u->down) {
			if (g_ge.drag_kind == 0) {
				bool now_off = g->nc > 2 && off;
				if (now_off != g_ge.drag_off) { g_ge.drag_off = now_off; ch = true; }
				if (!now_off && fabsf(t - g->cat[g_ge.drag_idx]) > 1e-4f) {
					g->cat[g_ge.drag_idx] = t;
					g_ge.sel_idx = g_ge.drag_idx = op_gradient_sort_color_stops(g, g_ge.drag_idx);
					ch = true;
				}
			} else if (g_ge.drag_kind == 1) {
				bool now_off = g->na > 2 && off;
				if (now_off != g_ge.drag_off) { g_ge.drag_off = now_off; ch = true; }
				if (!now_off && fabsf(t - g->aat[g_ge.drag_idx]) > 1e-4f) {
					g->aat[g_ge.drag_idx] = t;
					g_ge.sel_idx = g_ge.drag_idx = op_gradient_sort_alpha_stops(g, g_ge.drag_idx);
					ch = true;
				}
			} else if (g_ge.drag_kind == 2 && g_ge.drag_idx + 1 < g->nc) {
				float span = g->cat[g_ge.drag_idx + 1] - g->cat[g_ge.drag_idx];
				if (span > 1e-4f) { g->cmid[g_ge.drag_idx] = fclamp((t - g->cat[g_ge.drag_idx]) / span, 0.05f, 0.95f); ch = true; }
			} else if (g_ge.drag_kind == 3 && g_ge.drag_idx + 1 < g->na) {
				float span = g->aat[g_ge.drag_idx + 1] - g->aat[g_ge.drag_idx];
				if (span > 1e-4f) { g->amid[g_ge.drag_idx] = fclamp((t - g->aat[g_ge.drag_idx]) / span, 0.05f, 0.95f); ch = true; }
			}
		} else {
			if (g_ge.drag_off) {
				if (g_ge.drag_kind == 0 && g->nc > 2) g_ge.sel_idx = op_gradient_del_color_stop(g, g_ge.drag_idx);
				else if (g_ge.drag_kind == 1 && g->na > 2) g_ge.sel_idx = op_gradient_del_alpha_stop(g, g_ge.drag_idx);
				ch = true;
			}
			g_ge.dragging = false;
			g_ge.drag_off = false;
			u->active = 0;
		}
	}
	return ch;
}

static bool ge_strip_keys(Ui *u) {
	if (u->focus != 0) return false;
	FxGradient *g = &g_ge.work;
	/* the gradient can be replaced (restore, reopen) under a selected stop: keep it in range */
	int lim = g_ge.sel_kind == 0 ? g->nc : g_ge.sel_kind == 1 ? g->na : g_ge.sel_kind == 2 ? g->nc - 1 : g->na - 1;
	if (g_ge.sel_idx >= lim) g_ge.sel_idx = imax(0, lim - 1);
	if (g_ge.sel_idx < 0) g_ge.sel_idx = 0;
	if ((ui_key(u, VK_DELETE) || ui_key(u, VK_BACK)) && (g_ge.sel_kind == 0 || g_ge.sel_kind == 1)) {
		if (g_ge.sel_kind == 0 && g->nc > 2) { g_ge.sel_idx = op_gradient_del_color_stop(g, g_ge.sel_idx); return true; }
		if (g_ge.sel_kind == 1 && g->na > 2) { g_ge.sel_idx = op_gradient_del_alpha_stop(g, g_ge.sel_idx); return true; }
	}
	if (ui_key(u, VK_INSERT)) {
		float col[4];
		op_gradient_sample(g, 0.5f, col);
		int ni = (g_ge.sel_kind == 1 || g_ge.sel_kind == 3)
			? op_gradient_add_alpha_stop(g, 0.5f, col[3])
			: op_gradient_add_color_stop(g, 0.5f, col);
		if (ni >= 0) {
			g_ge.sel_kind = (g_ge.sel_kind == 1 || g_ge.sel_kind == 3) ? 1 : 0;
			g_ge.sel_idx = ni;
			return true;
		}
	}
	int dir = ui_key(u, VK_RIGHT) ? 1 : (ui_key(u, VK_LEFT) ? -1 : 0);
	if (dir != 0) {
		float step = (u->mods & KMOD_SHIFT) ? 0.05f : 0.01f;
		if (g_ge.sel_kind == 0) {
			g->cat[g_ge.sel_idx] = fclamp(g->cat[g_ge.sel_idx] + (float)dir * step, 0.0f, 1.0f);
			g_ge.sel_idx = op_gradient_sort_color_stops(g, g_ge.sel_idx);
			return true;
		}
		if (g_ge.sel_kind == 1) {
			g->aat[g_ge.sel_idx] = fclamp(g->aat[g_ge.sel_idx] + (float)dir * step, 0.0f, 1.0f);
			g_ge.sel_idx = op_gradient_sort_alpha_stops(g, g_ge.sel_idx);
			return true;
		}
	}
	return false;
}

static bool ge_draw_ramp_section(App *a, Rect inner, int *y) {
	Ui *u = &a->ui;
	int tr_h = S(u, 15), ramp_h = S(u, 24), sq = S(u, 10);
	int inset = S(u, 6);
	int x0 = inner.x0 + inset, rw = imax(24, rect_w(inner) - inset * 2);
	Rect top_tr = rect_xywh(x0, *y, rw, g_ge.hide_opacity ? 0 : tr_h);
	if (!g_ge.hide_opacity) *y += tr_h;
	Rect ramp = rect_xywh(x0, *y, rw, ramp_h);
	*y += ramp_h;
	Rect bot_tr = rect_xywh(x0, *y, rw, tr_h);
	*y += tr_h + S(u, 8);
	FxGradient preview = ge_preview_grad();
	grad_draw_ramp_rect_ex(u, ramp, &preview, false, false);
	int tx0 = ramp.x0 + 1, tw = imax(rect_w(ramp) - 2, 20);
	if (!g_ge.hide_opacity) {
		for (int i = 0; i < g_ge.work.na; i++) {
			if (g_ge.dragging && g_ge.drag_off && g_ge.drag_kind == 1 && g_ge.drag_idx == i) continue;
			int sx = tx0 + (int)lroundf(fclamp(g_ge.work.aat[i], 0, 1) * (float)(tw - 1));
			uint8_t gv = (uint8_t)lroundf(fclamp(g_ge.work.aalpha[i], 0, 1) * 255.0f);
			draw_stop(u, sx, ramp.y0, sq, false, rgb(gv, gv, gv), g_ge.sel_kind == 1 && g_ge.sel_idx == i);
		}
		if (g_ge.sel_kind == 1 || g_ge.sel_kind == 3) {
			for (int i = 0; i < g_ge.work.na - 1; i++) {
				float md = g_ge.work.amid[i] > 0.0f ? fclamp(g_ge.work.amid[i], 0.05f, 0.95f) : 0.5f;
				int mx = tx0 + (int)lroundf((g_ge.work.aat[i] + (g_ge.work.aat[i + 1] - g_ge.work.aat[i]) * md) * (float)(tw - 1));
				draw_mid(u, mx, ramp.y0 - S(u, 5), S(u, 3), g_ge.sel_kind == 3 && g_ge.sel_idx == i);
			}
		}
	}
	for (int i = 0; i < g_ge.work.nc; i++) {
		if (g_ge.dragging && g_ge.drag_off && g_ge.drag_kind == 0 && g_ge.drag_idx == i) continue;
		int sx = tx0 + (int)lroundf(fclamp(g_ge.work.cat[i], 0, 1) * (float)(tw - 1));
		draw_stop(u, sx, ramp.y1, sq, true, color_f(g_ge.work.crgb[i]), g_ge.sel_kind == 0 && g_ge.sel_idx == i);
	}
	if (g_ge.sel_kind == 0 || g_ge.sel_kind == 2) {
		for (int i = 0; i < g_ge.work.nc - 1; i++) {
			float md = g_ge.work.cmid[i] > 0.0f ? fclamp(g_ge.work.cmid[i], 0.05f, 0.95f) : 0.5f;
			int mx = tx0 + (int)lroundf((g_ge.work.cat[i] + (g_ge.work.cat[i + 1] - g_ge.work.cat[i]) * md) * (float)(tw - 1));
			draw_mid(u, mx, ramp.y1 + S(u, 5), S(u, 3), g_ge.sel_kind == 2 && g_ge.sel_idx == i);
		}
	}
	bool ch = ge_handle_strip(a, top_tr, ramp, bot_tr);
	ch |= ge_strip_keys(u);
	return ch;
}

static bool ge_stop_fields(App *a, Rect inner, int *y) {
	Ui *u = &a->ui;
	FxGradient *g = &g_ge.work;
	int fh = S(u, 24), lw = S(u, 74), gap = S(u, 6), rx = inner.x0 + lw;
	bool ch = false;
	if (g_ge.sel_kind == 2 || g_ge.sel_kind == 3) {
		bool op_m = g_ge.sel_kind == 3 && !g_ge.hide_opacity;
		int cnt = op_m ? g->na : g->nc;
		int idx = iclamp(g_ge.sel_idx, 0, imax(0, cnt - 2));
		float *arr = op_m ? g->amid : g->cmid;
		float mid = (arr[idx] > 0.0f ? fclamp(arr[idx], 0.05f, 0.95f) : 0.5f) * 100.0f;
		draw_text(&u->fb, rect_xywh(inner.x0, *y, lw, fh), "Midpoint", FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
		int nw = S(u, 72);
		ch |= ui_number(u, uid("ge.mid", 0), rect_xywh(rx, *y, nw, fh), &mid, 5, 95, 1, "%", 0) != 0;
		ch |= ui_slider(u, uid("ge.midsl", 0), rect_xywh(rx + nw + gap, *y, inner.x1 - (rx + nw + gap), fh), &mid, 5, 95, 50, 0) != 0;
		if (ch) arr[idx] = fclamp(mid * 0.01f, 0.05f, 0.95f);
		*y += fh + gap;
		return ch;
	}
	if (g_ge.sel_kind == 1 && !g_ge.hide_opacity) {
		int idx = iclamp(g_ge.sel_idx, 0, g->na - 1);
		float op = fclamp(g->aalpha[idx], 0, 1) * 100.0f, loc = fclamp(g->aat[idx], 0, 1) * 100.0f;
		draw_text(&u->fb, rect_xywh(inner.x0, *y, lw, fh), "Opacity", FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
		int nw = S(u, 72);
		if (ui_number(u, uid("ge.op", 0), rect_xywh(rx, *y, nw, fh), &op, 0, 100, 1, "%", 0) ||
			ui_slider(u, uid("ge.opsl", 0), rect_xywh(rx + nw + gap, *y, inner.x1 - (rx + nw + gap), fh), &op, 0, 100, 100, 0)) {
			g->aalpha[idx] = fclamp(op * 0.01f, 0, 1); ch = true;
		}
		*y += fh + gap;
		draw_text(&u->fb, rect_xywh(inner.x0, *y, lw, fh), "Location", FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
		if (ui_number(u, uid("ge.loc", 0), rect_xywh(rx, *y, nw, fh), &loc, 0, 100, 1, "%", 0)) {
			g->aat[idx] = fclamp(loc * 0.01f, 0, 1);
			g_ge.sel_idx = op_gradient_sort_alpha_stops(g, idx);
			ch = true;
		}
		Rect del_r = rect_xywh(rx + nw + gap, *y, fh, fh);
		ui_tip(u, ui_hover(u, del_r), uid("ge.deltip", 0), del_r, "Delete Stop");
		if (ui_icon_button(u, uid("ge.del", 0), del_r, "trash", false, g->na > 2)) {
			g_ge.sel_idx = op_gradient_del_alpha_stop(g, idx); ch = true;
		}
		*y += fh + gap;
		return ch;
	}
	int idx = iclamp(g_ge.sel_idx, 0, g->nc - 1);
	draw_text(&u->fb, rect_xywh(inner.x0, *y, lw, fh), "Color", FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
	Rect sw = rect_xywh(rx, *y, S(u, 88), fh);
	fill_rrect(&u->fb, rect_make(sw.x0 + 2, sw.y0 + 2, sw.x1 - 2, sw.y1 - 2), u->t.radius_sm, color_f(g->crgb[idx]));
	stroke_rrect(&u->fb, sw, u->t.radius_sm, 1.0f, u->t.field_border);
	if (ui_clicked(u, uid("ge.sw", 0), sw)) {
		g_ge.picking = true; g_ge.pick_idx = idx;
		app_open_color_for(a, g->crgb[idx], DLG_GRADIENT_EDITOR);
	}
	static const char *ck_lbls[3] = { "User Color", "Foreground", "Background" };
	int ck = iclamp(g->ckind[idx], 0, 2);
	if (ui_dropdown(u, uid("ge.ck", 0), rect_xywh(sw.x1 + gap, *y, inner.x1 - (sw.x1 + gap), fh), ck_lbls, 3, &ck, NULL) && ck != g->ckind[idx]) {
		g->ckind[idx] = (uint8_t)ck;
		op_gradient_resolve_fg_bg(g, a->s.fg, a->s.bg);
		ch = true;
	}
	*y += fh + gap;
	float loc = fclamp(g->cat[idx], 0, 1) * 100.0f;
	int nw = S(u, 72);
	draw_text(&u->fb, rect_xywh(inner.x0, *y, lw, fh), "Location", FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
	if (ui_number(u, uid("ge.loc", 0), rect_xywh(rx, *y, nw, fh), &loc, 0, 100, 1, "%", 0)) {
		g->cat[idx] = fclamp(loc * 0.01f, 0, 1);
		g_ge.sel_idx = op_gradient_sort_color_stops(g, idx);
		ch = true;
	}
	Rect del_r = rect_xywh(rx + nw + gap, *y, fh, fh);
	ui_tip(u, ui_hover(u, del_r), uid("ge.deltip", 0), del_r, "Delete Stop");
	if (ui_icon_button(u, uid("ge.del", 0), del_r, "trash", false, g->nc > 2)) {
		g_ge.sel_idx = op_gradient_del_color_stop(g, idx); ch = true;
	}
	*y += fh + gap;
	return ch;
}

static bool draw_style_btn(Ui *u, uint32_t id, Rect r, int style, bool sel, const char *tip) {
	bool hov = ui_hover(u, r), click = ui_clicked(u, id, r);
	fill_rrect(&u->fb, r, u->t.radius_sm, sel ? u->t.accent_soft : (hov ? u->t.hover : u->t.field));
	stroke_rrect(&u->fb, r, u->t.radius_sm, 1.0f, sel ? u->t.accent : u->t.field_border);
	int pad = S(u, 5);
	Rect pv = rect_make(r.x0 + pad, r.y0 + pad, r.x1 - pad, r.y1 - pad);
	int pw = imax(1, rect_w(pv)), ph = imax(1, rect_h(pv));
	Color c0 = u->t.field, c1 = u->t.text;
	int r0 = (c0 >> 16) & 255, g0 = (c0 >> 8) & 255, b0 = c0 & 255;
	int r1 = (c1 >> 16) & 255, g1 = (c1 >> 8) & 255, b1 = c1 & 255;
	for (int py = pv.y0; py < pv.y1; py++) {
		float vy = ((float)(py - pv.y0) + 0.5f) / (float)ph, dy = (vy - 0.5f) * 2.0f;
		uint32_t *row = u->fb.px + (size_t)py * u->fb.w;
		for (int px = pv.x0; px < pv.x1; px++) {
			float ux = ((float)(px - pv.x0) + 0.5f) / (float)pw, dx = (ux - 0.5f) * 2.0f;
			float amt = ux;
			if (style == FX_GRAD_RADIAL) amt = fminf(sqrtf(dx * dx + dy * dy), 1.0f);
			else if (style == FX_GRAD_ANGLE) { amt = atan2f(dy, dx) / 6.2831853f + 1.0f; amt -= floorf(amt); }
			else if (style == FX_GRAD_REFLECTED) amt = fabsf(dx);
			else if (style == FX_GRAD_DIAMOND) amt = fminf(fabsf(dx) + fabsf(dy), 1.0f);
			else if (style == FX_GRAD_SHAPE_BURST) amt = fmaxf(fabsf(dx), fabsf(dy));
			row[px] = rgb(r0 + (int)((float)(r1 - r0) * amt), g0 + (int)((float)(g1 - g0) * amt), b0 + (int)((float)(b1 - b0) * amt));
		}
	}
	stroke_rrect(&u->fb, pv, 0.0f, 1.0f, u->t.text_dim);
	ui_tip(u, hov, id, r, tip);
	return click;
}

static bool ge_options_section(App *a, Rect inner, int *y) {
	Ui *u = &a->ui;
	FxGradient *g = &g_ge.work;
	bool ch = false, has_style = g_ge.target_kind <= GRAD_TARGET_FX;
	bool has_geom = g_ge.target_kind == GRAD_TARGET_FILL || g_ge.target_kind == GRAD_TARGET_FX;
	int fh = S(u, 24), lw = S(u, 74), gap = S(u, 6), rx = inner.x0 + lw;
	ge_section_hdr(u, inner, y, "Gradient Options");
	if (has_style) {
		static const char *SN[6] = { "Linear", "Radial", "Angle", "Reflected", "Diamond", "Shape Burst" };
		int nst = g->style == FX_GRAD_SHAPE_BURST ? 6 : 5, bs = S(u, 25);
		draw_text(&u->fb, rect_xywh(inner.x0, *y, lw, bs), "Style", FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
		for (int i = 0; i < nst; i++) {
			if (draw_style_btn(u, uid("ge.st", i), rect_xywh(rx + i * (bs + S(u, 4)), *y, bs, bs), i, g->style == i, SN[i])) {
				g->style = i; ch = true;
			}
		}
		*y += bs + gap;
	}
	if (has_geom) {
		draw_text(&u->fb, rect_xywh(inner.x0, *y, lw, fh), "Angle", FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
		ch |= ui_number(u, uid("ge.ang", 0), rect_xywh(rx, *y, S(u, 72), fh), &g->angle, -180, 180, 1, "\xC2\xB0", 0) != 0;
		float sc = fclamp(g->scale > 0.0f ? g->scale : 1.0f, 0.1f, 4.0f) * 100.0f;
		draw_text(&u->fb, rect_xywh(rx + S(u, 84), *y, S(u, 44), fh), "Scale", FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
		if (ui_number(u, uid("ge.sc", 0), rect_xywh(rx + S(u, 130), *y, S(u, 72), fh), &sc, 10, 400, 1, "%", 0)) {
			g->scale = fclamp(sc * 0.01f, 0.1f, 4.0f); ch = true;
		}
		*y += fh + gap;
	}
	static const char *methods[3] = { "Classic", "Perceptual", "Linear" };
	int m = iclamp(g->method, 0, 2);
	draw_text(&u->fb, rect_xywh(inner.x0, *y, lw, fh), "Method", FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
	if (ui_dropdown(u, uid("ge.meth", 0), rect_xywh(rx, *y, S(u, 96), fh), methods, 3, &m, NULL) && m != g->method) {
		g->method = m; ch = true;
	}
	float sm = fclamp(g->smoothness, 0, 1) * 100.0f;
	draw_text(&u->fb, rect_xywh(rx + S(u, 104), *y, S(u, 74), fh), "Smoothness", FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
	if (ui_number(u, uid("ge.sm", 0), rect_xywh(inner.x1 - S(u, 64), *y, S(u, 64), fh), &sm, 0, 100, 1, "%", 0)) {
		g->smoothness = fclamp(sm * 0.01f, 0, 1); ch = true;
	}
	*y += fh + gap;
	ch |= ui_checkbox(u, uid("ge.rev", 0), rect_xywh(inner.x0, *y, S(u, 76), S(u, 22)), "Reverse", &g->reverse);
	ch |= ui_checkbox(u, uid("ge.dit", 0), rect_xywh(inner.x0 + S(u, 82), *y, S(u, 70), S(u, 22)), "Dither", &g->dither);
	if (has_geom) ch |= ui_checkbox(u, uid("ge.alg", 0), rect_xywh(inner.x0 + S(u, 158), *y, S(u, 128), S(u, 22)), "Align with layer", &g->align);
	*y += S(u, 22) + gap;
	if (g_ge.target_kind == GRAD_TARGET_FILL && g->has_vec) {
		if (ui_text_button(u, uid("ge.rst", 0), rect_xywh(inner.x0, *y, rect_w(inner), fh), "Reset Alignment", false, true)) {
			g->has_vec = false; g->angle = 90.0f; g->scale = 1.0f; ch = true;
		}
		*y += fh + gap;
	}
	return ch;
}

static int ge_dialog_height(Ui *u) {
	int tmp[GRAD_PRESET_MAX];
	int cnt = collect_group_indices(g_ge.group_idx, tmp, GRAD_PRESET_MAX);
	int rows = cnt == 0 ? 1 : imin(2, (cnt + 5) / 6);
	int h = 52 + 22 + 30 + (cnt == 0 ? 30 : rows * 27 + 4);
	if (g_ge.target_kind == GRAD_TARGET_TOOL) h += 18;
	h += 22 + (g_ge.hide_opacity ? 47 : 62) + ((g_ge.sel_kind == 2 || g_ge.sel_kind == 3) ? 30 : 60);
	h += 22 + 30 + 28;
	if (g_ge.target_kind <= GRAD_TARGET_FX) h += 31;
	if (g_ge.target_kind == GRAD_TARGET_FILL || g_ge.target_kind == GRAD_TARGET_FX) h += 30;
	if (g_ge.target_kind == GRAD_TARGET_FILL && g_ge.work.has_vec) h += 30;
	return S(u, (float)(h + 56));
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
	int w = S(u, 376), h = ge_dialog_height(u), y = 0;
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
	if (g_ge.target_kind == GRAD_TARGET_TOOL) {
		draw_text(&u->fb, rect_xywh(inner.x0, y, rect_w(inner), S(u, 16)), "The gradient the Gradient tool paints with", FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
		y += S(u, 18);
	}
	ge_presets_section(a, inner, &y);
	ge_section_hdr(u, inner, &y, "Gradient");
	bool ch = ge_draw_ramp_section(a, inner, &y);
	ch |= ge_stop_fields(a, inner, &y);
	ch |= ge_options_section(a, inner, &y);
	if (ch) ge_apply_live(a, false);

	if (g_ge.return_dialog == DLG_NONE) {
		Rect gb = rect_xywh(c.x0 + S(u, 18), c.y1 - S(u, 18) - S(u, 30), S(u, 90), S(u, 30));
		if (ui_text_button(u, uid("ge.pan", 0), gb, "Gradients", false, true))
			gui_dock_command(a, "window.gradients");
	}
	int btn = gui_dialog_buttons(a, c, uid("ge.btn", 0));
	if (btn == 1) { ge_apply_live(a, true); a->dialog = g_ge.return_dialog; }
	else if (btn == -1) { ge_restore(a); a->dialog = g_ge.return_dialog; }
	else if (btn == 2) { ge_restore(a); }
}
