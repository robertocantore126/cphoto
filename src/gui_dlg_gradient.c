/* PhotoCraft-style compact Gradient Editor dialog (DLG_GRADIENT_EDITOR). */
#define PC_MEM_TAG MEM_UI
#include "gui_dlg_gradient.h"
#include "gui_dialog.h"
#include "gui_grad_presets.h"
#include "gui_grad_stops.h"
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
	GradStops gs; /* the shared stop editor's selection and gesture */
	int active_preset, group_idx, page;
} g_ge = { .fx_idx = -1, .active_preset = -1 };

static FxGradient ge_preview_grad(void) {
	return grad_stops_shown(&g_ge.gs, &g_ge.work);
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
	} else if (g_ge.target_kind == GRAD_TARGET_SHAPE && d && g_ge.layer_idx >= 0 && g_ge.layer_idx < d->nlayers && d->layers[g_ge.layer_idx]->shape) {
		ShapeData next = *d->layers[g_ge.layer_idx]->shape;
		next.fill_kind = 2;
		next.fill_grad = val;
		layer_shape_set(&a->s, g_ge.layer_idx, &next, commit);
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
	g_ge.gs.dragging = false;
	g_ge.gs.drag_off = false;
	if (g_ge.target_kind == GRAD_TARGET_TOOL) {
		a->s.grad.type = (GradientType)g_ge.saved_tool_type;
		a->s.grad.reverse = g_ge.saved_tool_rev;
		a->s.grad.dither = g_ge.saved_tool_dith;
	}
	ge_apply_grad(a, &g_ge.saved, false);
}

void gui_gradient_editor_sync_live(App *a) {
	grad_stops_pick_poll(a, &g_ge.gs, &g_ge.work);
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
	grad_stops_reset(&g_ge.gs);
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
	} else if (target_kind == GRAD_TARGET_SHAPE && d && layer_idx >= 0 && layer_idx < d->nlayers && d->layers[layer_idx]->shape) {
		g_ge.work = d->layers[layer_idx]->shape->fill_grad;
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
			g_ge.gs.sel_kind = 0; g_ge.gs.sel_idx = 0;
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

static bool ge_draw_ramp_section(App *a, Rect inner, int *y) {
	Ui *u = &a->ui;
	int inset = S(u, 6), h = grad_stops_bar_h(u, g_ge.hide_opacity);
	Rect bar = rect_make(inner.x0 + inset, *y, inner.x1 - inset, *y + h);
	*y += h + S(u, 8);
	return grad_stops_bar(a, &g_ge.gs, uid("ge.bar", 0), bar, &g_ge.work, g_ge.hide_opacity, true) != 0;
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
	bool ch = false, has_style = g_ge.target_kind <= GRAD_TARGET_FX || g_ge.target_kind == GRAD_TARGET_SHAPE;
	bool has_geom = g_ge.target_kind == GRAD_TARGET_FILL || g_ge.target_kind == GRAD_TARGET_FX || g_ge.target_kind == GRAD_TARGET_SHAPE;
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
		if (ui_number(u, uid("ge.ang", 0), rect_xywh(rx, *y, S(u, 72), fh), &g->angle, -180, 180, 1, "\xC2\xB0", 0)) {
			g->has_vec = false; ch = true;
		}
		float sc = fclamp(g->scale > 0.0f ? g->scale : 1.0f, 0.1f, 4.0f) * 100.0f;
		draw_text(&u->fb, rect_xywh(rx + S(u, 84), *y, S(u, 44), fh), "Scale", FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
		if (ui_number(u, uid("ge.sc", 0), rect_xywh(rx + S(u, 130), *y, S(u, 72), fh), &sc, 10, 400, 1, "%", 0)) {
			g->scale = fclamp(sc * 0.01f, 0.1f, 4.0f); g->has_vec = false; ch = true;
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
	/* a fill layer always lays out over the canvas (compose_fill_layer_step): only a style aligns */
	if (g_ge.target_kind == GRAD_TARGET_FX) ch |= ui_checkbox(u, uid("ge.alg", 0), rect_xywh(inner.x0 + S(u, 158), *y, S(u, 128), S(u, 22)), "Align with layer", &g->align);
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
	h += 22 + (g_ge.hide_opacity ? 47 : 62) + ((g_ge.gs.sel_kind == 2 || (g_ge.gs.sel_kind == 3 && !g_ge.hide_opacity)) ? 30 : 60);
	h += 22 + 30 + 28;
	if (g_ge.target_kind <= GRAD_TARGET_FX || g_ge.target_kind == GRAD_TARGET_SHAPE) h += 31;
	if (g_ge.target_kind == GRAD_TARGET_FILL || g_ge.target_kind == GRAD_TARGET_FX || g_ge.target_kind == GRAD_TARGET_SHAPE) h += 30;
	if (g_ge.target_kind == GRAD_TARGET_FILL && g_ge.work.has_vec) h += 30;
	return S(u, (float)(h + 56));
}

void gui_dlg_gradient(App *a) {
	Ui *u = &a->ui;
	if (grad_stops_pick_poll(a, &g_ge.gs, &g_ge.work)) ge_apply_live(a, false);
	int w = S(u, 376), h = ge_dialog_height(u), y = 0;
	Rect c = gui_dialog_begin_nodim(a, "Gradient Editor", w, h, &y);
	int pad = S(u, 16);
	Rect inner = rect_make(c.x0 + pad, y, c.x1 - pad, c.y1 - pad);
	if (!rect_contains(c, u->mx, u->my) && rect_contains(a->canvas_r, u->mx, u->my) && a->s.doc && g_ge.gs.sel_kind == 0) {
		u->cursor = IDC_CROSS;
		if (u->pressed && !u->press_consumed) {
			double dx = 0, dy = 0;
			app_scr_to_doc(a, u->mx + 0.5, u->my + 0.5, &dx, &dy);
			float rgba[4] = { 0 };
			op_sample(a->s.doc, NULL, (int)floor(dx), (int)floor(dy), true, rgba);
			int idx = iclamp(g_ge.gs.sel_idx, 0, g_ge.work.nc - 1);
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
	ch |= grad_stops_fields(a, &g_ge.gs, uid("ge.stop", 0), inner, &y, &g_ge.work, g_ge.hide_opacity, DLG_GRADIENT_EDITOR) != 0;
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
