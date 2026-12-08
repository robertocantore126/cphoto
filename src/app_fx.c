/* Layer Styles (Effects) UI: the Layers footer `fx` menu button, layer row `fx` badge and
 * expandable effect sub-rows, and the modal Layer Style dialog (port of PhotoCraft's
 * crates/ui-egui/src/dialogs/layer_style.rs and crates/engine/src/layer_style.rs). */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include "psd_fx.h"
#include "gui_dialog.h"
#include "gui_dlg_gradient.h"
#include <stdio.h>
#include <string.h>

static const FxKind MENU_KINDS[] = {
	FX_BEVEL, FX_STROKE, FX_INNER_SHADOW, FX_INNER_GLOW, FX_SATIN,
	FX_COLOR_OVERLAY, FX_GRADIENT_OVERLAY, FX_PATTERN_OVERLAY, FX_OUTER_GLOW, FX_DROP_SHADOW,
};
#define N_MENU_KINDS (int)(sizeof MENU_KINDS / sizeof MENU_KINDS[0])

static void fx_save_state(App *a, const Layer *l) {
	a->fx_saved = l->fx ? *l->fx : (Fx){ 0 };
	a->fx_saved_blend = l->blend;
	a->fx_saved_op = l->opacity;
	a->fx_saved_fill = l->fill_opacity;
	a->fx_saved_ko = l->knockout;
	a->fx_saved_bi = l->blend_interior;
	a->fx_saved_bc = l->blend_clipped;
	a->fx_saved_ts = l->trans_shapes;
	a->fx_saved_mh = l->mask_hides_fx;
	memcpy(a->fx_saved_b_if, l->blend_if, sizeof l->blend_if);
}

static void fx_restore_state(const App *a, Layer *l) {
	l->blend = a->fx_saved_blend;
	l->opacity = a->fx_saved_op;
	l->fill_opacity = a->fx_saved_fill;
	l->knockout = a->fx_saved_ko;
	l->blend_interior = a->fx_saved_bi;
	l->blend_clipped = a->fx_saved_bc;
	l->trans_shapes = a->fx_saved_ts;
	l->mask_hides_fx = a->fx_saved_mh;
	memcpy(l->blend_if, a->fx_saved_b_if, sizeof l->blend_if);
}

static bool app_fx_layer_has_styles(const Layer *l) {
	return layer_supports_fx(l);
}

static void open_fx_internal(App *a, int layer_index, int page, int sel_idx) {
	Document *d = a->s.doc;
	if (!d || layer_index < 0 || layer_index >= d->nlayers) return;
	Layer *l = doc_layer_mut(d, layer_index);
	bool ok_px = app_fx_layer_has_styles(l);
	if (!ok_px) return;
	layer_select(&a->s, layer_index);
	a->fx_layer = layer_index;
	a->fx_page = page;
	a->fx_preview = true;
	fx_save_state(a, l);
	if (page >= 0 && page < FX_KIND_COUNT && ok_px) {
		Fx *fx = layer_fx_mut(l);
		if (sel_idx >= 0 && sel_idx < fx->n && fx->e[sel_idx].kind == (FxKind)page) {
			fx->on = true;
			fx->e[sel_idx].enabled = true;
			a->fx_sel_idx = sel_idx;
		} else if (app_fx_ensure_kind(d, fx, (FxKind)page)) {
			a->fx_sel_idx = fx_find_kind(fx, (FxKind)page);
		} else {
			a->fx_sel_idx = -1;
		}
		l->fx_expanded = true;
		session_refresh_layer_fx(&a->s, l);
	} else {
		a->fx_sel_idx = -1;
	}
	a->dialog = 3;
	a->ui.focus = 0;
	ui_close_popup(&a->ui);
	a->ui.popup_done = false;
}

void app_open_fx_dialog(App *a, int layer_index, int page) {
	open_fx_internal(a, layer_index, page, -1);
}

void app_fx_open_instance(App *a, int layer_index, int fx_idx) {
	Document *d = a->s.doc;
	if (!d || layer_index < 0 || layer_index >= d->nlayers) return;
	const Layer *l = d->layers[layer_index];
	int pg = (l->fx && fx_idx >= 0 && fx_idx < l->fx->n) ? (int)l->fx->e[fx_idx].kind : -1;
	open_fx_internal(a, layer_index, pg, fx_idx);
}

bool app_fx_can_style(const Session *s) {
	const Layer *l = s && s->doc ? doc_active((Document *)s->doc) : NULL;
	return app_fx_layer_has_styles(l) || (l && l->kind == LAYER_GROUP);
}

/* Handles thumbnail, mask, and row double-click in the Layers panel so app.c stays concise. */
static SelOp thumb_sel_op(int mods) {
	if ((mods & KMOD_SHIFT) && (mods & KMOD_ALT)) return SEL_INTERSECT;
	if (mods & KMOD_SHIFT) return SEL_ADD;
	if (mods & KMOD_ALT) return SEL_SUB;
	return SEL_NEW;
}

void app_layer_row_clicks(App *a, int i, Layer *l, Rect th, Rect mth, Rect nr) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	if (u->pressed && !u->press_consumed && (u->mods & KMOD_CTRL) &&
		((l->has_mask && ui_hover(u, mth)) || ui_hover(u, th))) {
		int saved = s->doc->active;
		s->doc->active = i;
		engine_load_selection(s, (l->has_mask && ui_hover(u, mth)) ? -2 : -1, false, thumb_sel_op(u->mods));
		s->doc->active = saved;
		u->press_consumed = true;
		return;
	}
	if (l->has_mask && u->pressed && !u->press_consumed && ui_hover(u, mth)) {
		layer_select(s, i);
		if (u->mods & KMOD_SHIFT) layer_toggle_mask(s);
		else s->mask_edit = !s->mask_edit;
		u->press_consumed = true;
	} else if (u->pressed && !u->press_consumed && ui_hover(u, th)) {
		layer_select(s, i);
		s->mask_edit = false;
		u->press_consumed = true;
	}
	if (!(a->rename_index == i && u->focus == uid("lp.rename", 0)) &&
		u->dbl && !u->press_consumed && (ui_hover(u, nr) || ui_hover(u, th)) && !l->is_background && doc_layer_can(s->doc, i, LOCK_ACT_STYLE, false)) {
		if (l->kind == LAYER_ADJUSTMENT && ui_hover(u, th)) {
			layer_select(s, i);
			a->show_props = true;
			a->props_tab = 0;
		} else if (l->kind == LAYER_SMART && ui_hover(u, th)) {
			layer_select(s, i);
			app_smart_edit_contents(a, i); /* Photoshop: the thumbnail opens the contents */
		} else if (layer_supports_fx(l) && ui_hover(u, th)) {
			app_open_fx_dialog(a, i, (l->fx && l->fx->n > 0) ? (int)l->fx->e[0].kind : -1);
		} else {
			a->rename_index = i;
			snprintf(a->rename_buf, sizeof a->rename_buf, "%s", l->name);
			u->focus = uid("lp.rename", 0);
			snprintf(u->edit, sizeof u->edit, "%s", l->name);
			u->edit_fresh = true;
			u->edit_commit = u->edit_cancel = false;
		}
	}
}

/* The `fx` ("Add a layer style") button in the Layers panel footer. */
void app_fx_menu_button(App *a, Rect r) {
	Ui *u = &a->ui;
	Document *d = a->s.doc;
	const Layer *al = d ? doc_active(d) : NULL;
	bool en = layer_supports_fx(al) && doc_layer_can(d, d->active, LOCK_ACT_STYLE, false);
	uint32_t id = uid("lp.fx", 0);
	bool open = u->popup.kind == POPUP_MENU && u->popup.owner == id;
	bool hov = en && ui_hover(u, r);
	if (open) fill_rrect(&u->fb, r, u->t.radius, u->t.accent_soft);
	else if (hov) fill_rrect(&u->fb, r, u->t.radius, u->active == id ? u->t.pressed : u->t.hover);
	Color tc = en ? u->t.icon : u->t.text_faint;
	draw_text(&u->fb, rect_make(r.x0, r.y0, r.x1 - S(u, 4), r.y1), "fx", FONT_MEDIUM, tc, ALIGN_CENTER);
	ui_icon(u, "chevron-down", r.x1 - S(u, 6), r.y1 - S(u, 7), S(u, 9), tc);
	if (hov) snprintf(a->s.status, sizeof a->s.status, "Add a layer style");
	if (en && ui_clicked(u, id, r)) {
		ui_open_popup(u, POPUP_MENU, id, r);
		ui_popup_item(u, "Blending Options...", NULL, true, false, false);
		for (int i = 0; i < N_MENU_KINDS; i++) {
			FxKind k = MENU_KINDS[i];
			int idx = fx_find_kind(al->fx, k);
			bool chk = idx >= 0 && al->fx->e[idx].enabled;
			ui_popup_item(u, fx_kind_label(k), NULL, true, i == 0, chk);
		}
		ui_popup_item(u, "Clear Layer Style", NULL, al->fx && al->fx->n > 0, true, false);
	}
	int pick;
	if (d && ui_popup_result(u, id, &pick)) {
		if (pick == 0) app_open_fx_dialog(a, d->active, -1);
		else if (pick >= 1 && pick <= N_MENU_KINDS) app_open_fx_dialog(a, d->active, MENU_KINDS[pick - 1]);
		else if (pick == N_MENU_KINDS + 1) layer_fx_clear(&a->s, d->active);
	}
}

int app_layer_fx_subrows(const Layer *l) {
	return (l->fx && l->fx->n > 0 && l->fx_expanded) ? (1 + l->fx->n) : 0;
}

void app_draw_layer_fx_badge(App *a, Rect row, int layer_index, Layer *l, int *right_x) {
	if (!l->fx || l->fx->n <= 0) return;
	Ui *u = &a->ui;
	int cy = (row.y0 + row.y1) / 2;
	Rect chev = rect_xywh(*right_x - S(u, 20), cy - S(u, 10), S(u, 20), S(u, 20));
	if (ui_icon_button(u, uid("lp.fxexp", (int)l->id), chev, l->fx_expanded ? "chevron-up" : "chevron-down", false, true)) {
		Layer *ml = doc_layer_mut(a->s.doc, layer_index);
		if (ml) ml->fx_expanded = !ml->fx_expanded;
	}
	Rect badge = rect_xywh(chev.x0 - S(u, 22), cy - S(u, 9), S(u, 22), S(u, 18));
	bool bhov = ui_hover(u, badge);
	if (bhov) { /* Photoshop/Photopea: a bare "fx" mark, boxed only under the pointer */
		fill_rrect(&u->fb, badge, u->t.radius_sm, u->t.hover);
		stroke_rrect(&u->fb, badge, u->t.radius_sm, 1.0f, u->t.field_border);
	}
	draw_text(&u->fb, badge, "fx", FONT_MEDIUM, l->fx->on ? u->t.text : u->t.text_faint, ALIGN_CENTER);
	if (u->pressed && !u->press_consumed && bhov) {
		a->fx_drag_src = layer_index;
		u->active = uid("lp.fxbdg", (int)l->id);
		u->press_consumed = true;
	}
	if (ui_clicked(u, uid("lp.fxbdg", (int)l->id), badge) || (u->dbl && bhov)) {
		a->fx_drag_src = -1;
		u->press_consumed = true;
		app_open_fx_dialog(a, layer_index, l->fx->e[0].kind);
	}
	*right_x = badge.x0 - S(u, 4);
}

int app_draw_layer_fx_rows(App *a, Rect list, int x0, int y, int w, int layer_index, const Layer *l) {
	if (!l->fx || l->fx->n <= 0 || !l->fx_expanded) return 0;
	Ui *u = &a->ui;
	Session *s = &a->s;
	int sh = S(u, LAYER_SUBROW_H), total_h = 0;
	int tx = gui_layer_thumb_x(a, x0, layer_index);
	for (int r = -1; r < l->fx->n; r++) {
		Rect sr = rect_xywh(x0, y + total_h, w, sh);
		total_h += sh;
		if (sr.y1 < list.y0 || sr.y0 > list.y1) continue;
		bool hov = ui_hover(u, sr) && rect_contains(list, u->mx, u->my);
		/* Photoshop: the effects sit under their layer on the panel's own background, their eyes in
		 * the layers' eye column and their names indented from the thumbnail, so they read as part
		 * of the layer above and not as layers of their own; Rob: on a darker band than the layers */
		fill_rect(&u->fb, sr, hov ? u->t.hover : u->t.tab_strip);
		Rect eye = rect_xywh(sr.x0 + S(u, 8), sr.y0 + (sh - S(u, 20)) / 2, S(u, 20), S(u, 20));
		bool on = r < 0 ? l->fx->on : (l->fx->on && l->fx->e[r].enabled);
		uint32_t eid = uid(r < 0 ? "lp.fxe.all" : "lp.fxe.one", (int)l->id * 32 + (r + 1));
		if (ui_icon_button(u, eid, eye, on ? "eye" : "eye-off", false, true)) {
			if (r < 0) layer_fx_toggle_all(s, layer_index);
			else layer_fx_toggle_one(s, layer_index, r);
		}
		const char *txt = r < 0 ? "Effects" : fx_kind_label(l->fx->e[r].kind);
		Color tc = on ? u->t.text_dim : u->t.text_faint;
		Rect tr = rect_make(r < 0 ? tx : tx + S(u, 16), sr.y0, sr.x1 - S(u, 8), sr.y1);
		draw_text(&u->fb, tr, txt, FONT_SMALL, tc, ALIGN_LEFT);
		uint32_t rid = uid("lp.fxrow", (int)l->id * 32 + (r + 1));
		if ((ui_clicked(u, rid, tr) || (u->dbl && hov && !ui_hover(u, eye))) && !l->is_background) {
			u->press_consumed = true;
			if (r < 0) app_open_fx_dialog(a, layer_index, -1);
			else app_fx_open_instance(a, layer_index, r);
		}
	}
	return total_h;
}

/* ---- Layer Style dialog widgets ---- */

/* cphoto's own colour picker (gui_dlg_color.c) on the swatch's colour: it edits the effect live
 * and comes back here, where a->dlg_color_dirty makes the dialog rebuild the effect. */
static bool pick_rgb_modal(App *a, float rgb_io[3]) {
	a->ui.down = false;
	app_open_color_for(a, rgb_io, DLG_FX);
	return false;
}

static bool fx_slider_row(Ui *u, uint32_t id, const char *label, int x, int *y, int w,
	float *v, float lo, float hi, float reset, const char *suffix, int decimals) {
	int fh = S(u, 24), lw = S(u, 105), nw = S(u, 68);
	draw_text(&u->fb, rect_xywh(x, *y, lw, fh), label, FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	Rect sr = rect_xywh(x + lw, *y, w - lw - nw - S(u, 8), fh);
	Rect nr = rect_xywh(x + w - nw, *y, nw, fh);
	int r1 = ui_slider(u, id, sr, v, lo, hi, reset, decimals);
	int r2 = ui_number(u, id ^ 0x5555u, nr, v, lo, hi, (hi - lo) / 200.0f, suffix, decimals);
	*y += fh + S(u, 6);
	return r1 != 0 || r2 != 0;
}

static bool fx_pct_row(Ui *u, uint32_t id, const char *label, int x, int *y, int w, float *v01, float reset_pct) {
	float pct = *v01 * 100.0f;
	if (fx_slider_row(u, id, label, x, y, w, &pct, 0.0f, 100.0f, reset_pct, "%", 0)) {
		*v01 = fclamp(pct / 100.0f, 0.0f, 1.0f);
		return true;
	}
	return false;
}

static bool fx_color_row(App *a, uint32_t id, const char *label, int x, int *y, int w, float rgb_v[3]) {
	Ui *u = &a->ui;
	int fh = S(u, 24), lw = S(u, 105);
	draw_text(&u->fb, rect_xywh(x, *y, lw, fh), label, FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	Rect sw = rect_xywh(x + lw, *y + S(u, 1), S(u, 48), fh - S(u, 2));
	fill_rrect(&u->fb, sw, u->t.radius_sm, rgb((int)(fclamp(rgb_v[0], 0, 1) * 255 + 0.5f),
		(int)(fclamp(rgb_v[1], 0, 1) * 255 + 0.5f), (int)(fclamp(rgb_v[2], 0, 1) * 255 + 0.5f)));
	stroke_rrect(&u->fb, sw, u->t.radius_sm, 1.0f, ui_hover(u, sw) ? u->t.text : u->t.field_border);
	bool ch = false;
	if (ui_clicked(u, id, sw)) ch = pick_rgb_modal(a, rgb_v);
	Rect fgb = rect_xywh(sw.x1 + S(u, 8), *y + S(u, 1), S(u, 68), fh - S(u, 2));
	if (ui_text_button(u, id ^ 0x3333u, fgb, "Use FG", false, true)) {
		memcpy(rgb_v, a->s.fg, 3 * sizeof(float));
		ch = true;
	}
	char hex[16];
	snprintf(hex, sizeof hex, "#%02X%02X%02X", (int)(fclamp(rgb_v[0], 0, 1) * 255 + 0.5f),
		(int)(fclamp(rgb_v[1], 0, 1) * 255 + 0.5f), (int)(fclamp(rgb_v[2], 0, 1) * 255 + 0.5f));
	draw_text(&u->fb, rect_make(fgb.x1 + S(u, 10), *y, x + w, *y + fh), hex, FONT_SMALL, u->t.text_faint, ALIGN_LEFT);
	*y += fh + S(u, 6);
	return ch;
}

static bool fx_blend_row(Ui *u, uint32_t id, const char *label, int x, int *y, int w, int *mode) {
	static const char *items[BLEND_COUNT];
	static bool sep[BLEND_COUNT], init;
	if (!init) {
		for (int m = 0; m < BLEND_COUNT; m++) {
			items[m] = blend_name((BlendMode)m);
			sep[m] = blend_group_start((BlendMode)m) || m == BLEND_DARKEN;
		}
		init = true;
	}
	int fh = S(u, 24), lw = S(u, 105), first = BLEND_NORMAL;
	int sel = iclamp(*mode - first, 0, BLEND_COUNT - 1 - first);
	draw_text(&u->fb, rect_xywh(x, *y, lw, fh), label, FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	bool ch = ui_dropdown(u, id, rect_xywh(x + lw, *y, S(u, 160), fh), items + first, BLEND_COUNT - first, &sel, sep + first);
	if (ch) *mode = sel + first;
	*y += fh + S(u, 6);
	(void)w;
	return ch;
}

static bool fx_drop_row(Ui *u, uint32_t id, const char *label, int x, int *y, const char **items, int n, int *sel) {
	int fh = S(u, 24), lw = S(u, 105);
	draw_text(&u->fb, rect_xywh(x, *y, lw, fh), label, FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	bool ch = ui_dropdown(u, id, rect_xywh(x + lw, *y, S(u, 160), fh), items, n, sel, NULL);
	*y += fh + S(u, 6);
	return ch;
}

static bool draw_fx_shadow_page(App *a, FxEffect *e, int x, int *y, int w, bool inner) {
	Ui *u = &a->ui;
	bool ch = false;
	ch |= fx_blend_row(u, uid("fx.sh.bm", inner), "Blend Mode", x, y, w, &e->blend);
	ch |= fx_color_row(a, uid("fx.sh.col", inner), "Color", x, y, w, e->rgb);
	ch |= fx_pct_row(u, uid("fx.sh.op", inner), "Opacity", x, y, w, &e->opacity, 75.0f);
	ch |= app_fx_draw_global_light_chk(a, e, x, y, w);
	if (e->use_global_light && a->s.doc)
		e->angle = a->s.doc->global_light_angle;
	bool ach = fx_slider_row(u, uid("fx.sh.ang", inner), "Angle", x, y, w, &e->angle, -180.0f, 180.0f, 120.0f, "\xC2\xB0", 0);
	if (ach && e->use_global_light && a->s.doc)
		doc_set_global_light(&a->s, e->angle, a->s.doc->global_light_altitude, false);
	ch |= ach;
	ch |= fx_slider_row(u, uid("fx.sh.dst", inner), "Distance", x, y, w, &e->distance, 0.0f, 250.0f, inner ? 5.0f : 26.0f, "px", 0);
	ch |= fx_pct_row(u, uid("fx.sh.spr", inner), inner ? "Choke" : "Spread", x, y, w, &e->spread, inner ? 0.0f : 14.0f);
	ch |= fx_slider_row(u, uid("fx.sh.sz", inner), "Size", x, y, w, &e->size, 0.0f, 250.0f, inner ? 5.0f : 33.0f, "px", 0);
	ch |= app_fx_contour_row(u, uid("fx.sh.cnt", inner), "Contour", x, y, &e->contour);
	ch |= fx_pct_row(u, uid("fx.sh.ns", inner), "Noise", x, y, w, &e->noise, 0.0f);
	return ch;
}

static bool draw_fx_glow_page(App *a, FxEffect *e, int x, int *y, int w, bool inner) {
	Ui *u = &a->ui;
	bool ch = false;
	static const char *techs[] = { "Softer", "Precise" };
	static const char *srcs[] = { "Edge", "Center" };
	static const char *fills[] = { "Color", "Gradient" };
	ch |= fx_blend_row(u, uid("fx.gl.bm", inner), "Blend Mode", x, y, w, &e->blend);
	ch |= fx_pct_row(u, uid("fx.gl.op", inner), "Opacity", x, y, w, &e->opacity, inner ? 75.0f : 68.0f);
	int ft = e->has_grad ? 1 : 0;
	if (fx_drop_row(u, uid("fx.gl.ft", inner), "Fill Type", x, y, fills, 2, &ft)) {
		e->has_grad = (ft == 1);
		if (e->has_grad && e->grad.nc < 2) e->grad = fx_effect_default(FX_GRADIENT_OVERLAY).grad;
		ch = true;
	}
	if (e->has_grad) ch |= app_fx_gradient_swatch_row(a, uid("fx.gl.gr", inner), "Gradient", x, y, w, &e->grad);
	else ch |= fx_color_row(a, uid("fx.gl.col", inner), "Color", x, y, w, e->rgb);
	int tech = e->precise ? 1 : 0;
	if (fx_drop_row(u, uid("fx.gl.tc", inner), "Technique", x, y, techs, 2, &tech)) { e->precise = tech == 1; ch = true; }
	if (inner) {
		int src = e->from_center ? 1 : 0;
		if (fx_drop_row(u, uid("fx.gl.src", 0), "Source", x, y, srcs, 2, &src)) { e->from_center = src == 1; ch = true; }
	}
	ch |= fx_pct_row(u, uid("fx.gl.spr", inner), inner ? "Choke" : "Spread", x, y, w, &e->spread, inner ? 0.0f : 22.0f);
	ch |= fx_slider_row(u, uid("fx.gl.sz", inner), "Size", x, y, w, &e->size, 0.0f, 250.0f, inner ? 5.0f : 31.0f, "px", 0);
	ch |= app_fx_contour_row(u, uid("fx.gl.cnt", inner), "Contour", x, y, &e->contour);
	float rng = fclamp(e->range * 100.0f, 1.0f, 100.0f);
	if (fx_slider_row(u, uid("fx.gl.rng", inner), "Range", x, y, w, &rng, 1.0f, 100.0f, 50.0f, "%", 0)) {
		e->range = rng / 100.0f;
		ch = true;
	}
	ch |= fx_pct_row(u, uid("fx.gl.ns", inner), "Noise", x, y, w, &e->noise, 0.0f);
	ch |= fx_pct_row(u, uid("fx.gl.jit", inner), "Jitter", x, y, w, &e->jitter, 0.0f);
	return ch;
}

static bool fx_mode_color_row(App *a, uint32_t id, const char *label, int x, int *y, int *mode, float rgb_v[3]) {
	Ui *u = &a->ui;
	int fh = S(u, 24), ny = *y;
	bool ch = fx_blend_row(u, id, label, x, &ny, 0, mode);
	Rect sw = rect_xywh(x + S(u, 272), *y + S(u, 1), S(u, 42), fh - S(u, 2));
	fill_rrect(&u->fb, sw, u->t.radius_sm, rgb((int)(fclamp(rgb_v[0], 0, 1) * 255 + 0.5f),
		(int)(fclamp(rgb_v[1], 0, 1) * 255 + 0.5f), (int)(fclamp(rgb_v[2], 0, 1) * 255 + 0.5f)));
	stroke_rrect(&u->fb, sw, u->t.radius_sm, 1.0f, ui_hover(u, sw) ? u->t.text : u->t.field_border);
	if (ui_clicked(u, id ^ 0x1111u, sw)) ch |= pick_rgb_modal(a, rgb_v);
	Rect fgb = rect_xywh(sw.x1 + S(u, 6), *y + S(u, 1), S(u, 62), fh - S(u, 2));
	if (ui_text_button(u, id ^ 0x2222u, fgb, "Use FG", false, true)) {
		memcpy(rgb_v, a->s.fg, 3 * sizeof(float));
		ch = true;
	}
	*y = ny;
	return ch;
}

static bool draw_fx_bevel_page(App *a, FxEffect *e, int x, int *y, int w) {
	Ui *u = &a->ui;
	bool ch = false;
	static const char *styles[] = { "Inner Bevel", "Outer Bevel", "Emboss", "Pillow Emboss", "Stroke Emboss" };
	static const char *techs[] = { "Smooth", "Chisel Hard", "Chisel Soft" };
	static const char *dirs[] = { "Up", "Down" };
	int fh = S(u, 24), lw = S(u, 105), dir = e->bevel_up ? 0 : 1;
	draw_text(&u->fb, rect_xywh(x, *y, lw, fh), "Style / Dir", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	ch |= ui_dropdown(u, uid("fx.bv.st", 0), rect_xywh(x + lw, *y, S(u, 150), fh), styles, 5, &e->bevel_style, NULL);
	if (ui_dropdown(u, uid("fx.bv.dr", 0), rect_xywh(x + lw + S(u, 158), *y, S(u, 100), fh), dirs, 2, &dir, NULL)) {
		e->bevel_up = dir == 0;
		ch = true;
	}
	*y += fh + S(u, 6);
	ch |= fx_drop_row(u, uid("fx.bv.tc", 0), "Technique", x, y, techs, 3, &e->tech);
	float depth_pct = e->depth * 100.0f;
	if (fx_slider_row(u, uid("fx.bv.dp", 0), "Depth", x, y, w, &depth_pct, 1.0f, 1000.0f, 100.0f, "%", 0)) {
		e->depth = depth_pct / 100.0f;
		ch = true;
	}
	ch |= fx_slider_row(u, uid("fx.bv.sz", 0), "Size", x, y, w, &e->size, 0.0f, 250.0f, 5.0f, "px", 0);
	ch |= fx_slider_row(u, uid("fx.bv.sf", 0), "Soften", x, y, w, &e->soften, 0.0f, 20.0f, 0.0f, "px", 0);
	ch |= app_fx_draw_global_light_chk(a, e, x, y, w);
	if (e->use_global_light && a->s.doc) {
		e->angle = a->s.doc->global_light_angle;
		e->altitude = a->s.doc->global_light_altitude;
	}
	bool lch = fx_slider_row(u, uid("fx.bv.an", 0), "Angle", x, y, w, &e->angle, -180.0f, 180.0f, 120.0f, "\xC2\xB0", 0);
	lch |= fx_slider_row(u, uid("fx.bv.al", 0), "Altitude", x, y, w, &e->altitude, 0.0f, 90.0f, 30.0f, "\xC2\xB0", 0);
	if (lch && e->use_global_light && a->s.doc)
		doc_set_global_light(&a->s, e->angle, e->altitude, false);
	ch |= lch;
	ch |= fx_mode_color_row(a, uid("fx.bv.hbm", 0), "Highlight Mode", x, y, &e->hi_blend, e->hi_rgb);
	ch |= fx_pct_row(u, uid("fx.bv.hop", 0), "Highlight Opacity", x, y, w, &e->hi_opacity, 75.0f);
	ch |= fx_mode_color_row(a, uid("fx.bv.sbm", 0), "Shadow Mode", x, y, &e->sh_blend, e->sh_rgb);
	ch |= fx_pct_row(u, uid("fx.bv.sop", 0), "Shadow Opacity", x, y, w, &e->sh_opacity, 75.0f);
	ch |= app_fx_draw_bevel_extra(a, e, x, y, w);
	return ch;
}

static bool g_fx_grad_open;
static FxGradient *g_fx_grad_target;
static Rect g_fx_grad_anchor;

bool app_fx_gradient_swatch_row(App *a, uint32_t id, const char *label, int x, int *y, int w, FxGradient *g) {
	(void)w;
	Ui *u = &a->ui;
	int fh = S(u, 24);
	draw_text(&u->fb, rect_xywh(x, *y, S(u, 100), fh), label, FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	Rect sw = rect_xywh(x + S(u, 105), *y + S(u, 2), S(u, 160), S(u, 20));
	Rect cl = rect_isect(rect_make(sw.x0 + 1, sw.y0 + 1, sw.x1 - 1, sw.y1 - 1),
		rect_isect(u->fb.clip, rect_make(0, 0, u->fb.w, u->fb.h)));
	for (int px = cl.x0; px < cl.x1; px++) {
		float t = (float)(px - sw.x0 - 1) / (float)imax(1, rect_w(sw) - 3);
		float rgba_f[4];
		op_gradient_sample(g, g->reverse ? 1.0f - t : t, rgba_f);
		float al = rgba_f[3];
		for (int py = cl.y0; py < cl.y1; py++) {
			float bgv = (((px - sw.x0) / imax(1, S(u, 4)) + (py - sw.y0) / imax(1, S(u, 4))) & 1) ? 0.72f : 0.50f;
			Color c = rgb((uint8_t)iclamp((int)((rgba_f[0] * al + bgv * (1.0f - al)) * 255 + 0.5f), 0, 255),
			              (uint8_t)iclamp((int)((rgba_f[1] * al + bgv * (1.0f - al)) * 255 + 0.5f), 0, 255),
			              (uint8_t)iclamp((int)((rgba_f[2] * al + bgv * (1.0f - al)) * 255 + 0.5f), 0, 255));
			u->fb.px[(size_t)py * u->fb.w + px] = c;
		}
	}
	stroke_rrect(&u->fb, sw, u->t.radius_sm, fmax2(1, u->sc), (g_fx_grad_open && g_fx_grad_target == g) ? u->t.accent : u->t.field_border);
	if (ui_clicked(u, id, sw)) {
		g_fx_grad_open = false;
		gui_open_gradient_editor(a, GRAD_TARGET_FX, g, a->fx_layer, -1, DLG_FX, false);
	}
	*y += fh + S(u, 6);
	return false;
}

static bool fx_gradient_overlay_page(App *a, FxEffect *e, int x, int *y, int w) {
	Ui *u = &a->ui;
	int fh = S(u, 24);
	bool ch = false;
	static const char *gstyles[] = { "Linear", "Radial", "Angle", "Reflected", "Diamond" };
	static const char *gmethods[] = { "Classic", "Perceptual", "Linear" };
	if (e->grad.nc < 2) {
		FxEffect def = fx_effect_default(FX_GRADIENT_OVERLAY);
		e->grad = def.grad;
		e->has_grad = true;
	}
	ch |= fx_blend_row(u, uid("fx.go.bm", 0), "Blend Mode", x, y, w, &e->blend);
	ch |= fx_pct_row(u, uid("fx.go.op", 0), "Opacity", x, y, w, &e->opacity, 100.0f);
	ch |= app_fx_gradient_swatch_row(a, uid("fx.go.sw", 0), "Gradient", x, y, w, &e->grad);
	ch |= ui_checkbox(u, uid("fx.go.rv", 0), rect_xywh(x + S(u, 105), *y, S(u, 90), fh), "Reverse", &e->grad.reverse);
	ch |= ui_checkbox(u, uid("fx.go.dt", 0), rect_xywh(x + S(u, 200), *y, S(u, 90), fh), "Dither", &e->grad.dither);
	*y += fh + S(u, 6);
	ch |= fx_drop_row(u, uid("fx.go.st", 0), "Style", x, y, gstyles, 5, &e->grad.style);
	ch |= fx_slider_row(u, uid("fx.go.an", 0), "Angle", x, y, w, &e->grad.angle, -180.0f, 180.0f, 90.0f, "\xC2\xB0", 0);
	float sc_pct = e->grad.scale * 100.0f;
	if (fx_slider_row(u, uid("fx.go.sc", 0), "Scale", x, y, w, &sc_pct, 10.0f, 400.0f, 100.0f, "%", 0)) {
		e->grad.scale = sc_pct / 100.0f;
		ch = true;
	}
	ch |= fx_drop_row(u, uid("fx.go.mt", 0), "Method", x, y, gmethods, 3, &e->grad.method);
	ch |= ui_checkbox(u, uid("fx.go.al", 0), rect_xywh(x + S(u, 105), *y, S(u, 160), fh), "Align with Layer", &e->grad.align);
	*y += fh + S(u, 6);
	if (ch) e->has_grad = true;
	return ch;
}

static bool fx_grad_popover_overlay(App *a, bool *fx_ch) {
	if (!g_fx_grad_open || !g_fx_grad_target) return false;
	Ui *u = &a->ui;
	int pw = S(u, 376), ph = S(u, 248);
	int px = iclamp(g_fx_grad_anchor.x0, S(u, 8), imax(S(u, 8), u->fb.w - pw - S(u, 8)));
	int py = g_fx_grad_anchor.y1 + S(u, 4);
	if (py + ph > u->fb.h - S(u, 8)) py = imax(S(u, 8), g_fx_grad_anchor.y0 - ph - S(u, 4));
	Rect pop = rect_xywh(px, py, pw, ph);
	if (a->dialog != 8 /* DLG_COLOR */ && (ui_key(u, VK_ESCAPE) || (u->pressed && !u->press_consumed && !rect_contains(pop, u->mx, u->my) && !rect_contains(g_fx_grad_anchor, u->mx, u->my)))) {
		g_fx_grad_open = false;
		u->press_consumed = true;
		return true;
	}
	fill_rrect(&u->fb, rect_make(pop.x0 + S(u, 2), pop.y0 + S(u, 4), pop.x1 + S(u, 2), pop.y1 + S(u, 5)), u->t.radius, rgba(0, 0, 0, 96));
	fill_rrect(&u->fb, pop, u->t.radius, u->t.card);
	stroke_rrect(&u->fb, pop, u->t.radius, fmax2(1.0f, u->sc), u->t.field_border);
	bool ed_ch = false, ed_cm = false;
	gui_grad_editor(a, uid("fx.ged", 0), rect_make(pop.x0 + S(u, 8), pop.y0 + S(u, 8), pop.x1 - S(u, 8), pop.y1 - S(u, 8)), g_fx_grad_target, &ed_ch, &ed_cm);
	if (ed_ch || ed_cm) *fx_ch = true;
	if (u->pressed && rect_contains(pop, u->mx, u->my)) u->press_consumed = true;
	return false;
}

static bool draw_fx_other_page(App *a, FxEffect *e, int x, int *y, int w) {
	Ui *u = &a->ui;
	bool ch = false;
	int fh = S(u, 24);
	if (e->kind == FX_STROKE) {
		static const char *pos[] = { "Outside", "Inside", "Center" };
		ch |= fx_slider_row(u, uid("fx.st.sz", 0), "Size", x, y, w, &e->size, 1.0f, 250.0f, 3.0f, "px", 0);
		ch |= fx_drop_row(u, uid("fx.st.ps", 0), "Position", x, y, pos, 3, &e->stroke_pos);
		ch |= fx_blend_row(u, uid("fx.st.bm", 0), "Blend Mode", x, y, w, &e->blend);
		ch |= fx_pct_row(u, uid("fx.st.op", 0), "Opacity", x, y, w, &e->opacity, 100.0f);
		ch |= app_fx_draw_stroke_fill(a, e, x, y, w);
	} else if (e->kind == FX_PATTERN_OVERLAY) {
		ch |= app_fx_draw_pattern_overlay(a, e, x, y, w);
	} else if (e->kind == FX_SATIN) {
		ch |= fx_blend_row(u, uid("fx.sa.bm", 0), "Blend Mode", x, y, w, &e->blend);
		ch |= fx_color_row(a, uid("fx.sa.cl", 0), "Color", x, y, w, e->rgb);
		ch |= fx_pct_row(u, uid("fx.sa.op", 0), "Opacity", x, y, w, &e->opacity, 50.0f);
		ch |= fx_slider_row(u, uid("fx.sa.an", 0), "Angle", x, y, w, &e->angle, -180.0f, 180.0f, 19.0f, "\xC2\xB0", 0);
		ch |= fx_slider_row(u, uid("fx.sa.ds", 0), "Distance", x, y, w, &e->distance, 1.0f, 250.0f, 11.0f, "px", 0);
		ch |= fx_slider_row(u, uid("fx.sa.sz", 0), "Size", x, y, w, &e->size, 0.0f, 250.0f, 14.0f, "px", 0);
		ch |= app_fx_contour_row(u, uid("fx.sa.cnt", 0), "Contour", x, y, &e->contour);
		ch |= ui_checkbox(u, uid("fx.sa.iv", 0), rect_xywh(x, *y, w, fh), "Invert", &e->invert);
		*y += fh + S(u, 6);
	} else if (e->kind == FX_COLOR_OVERLAY) {
		ch |= fx_blend_row(u, uid("fx.co.bm", 0), "Blend Mode", x, y, w, &e->blend);
		if (fx_color_row(a, uid("fx.co.cl", 0), "Color", x, y, w, e->rgb)) { e->has_grad = false; ch = true; }
		ch |= fx_pct_row(u, uid("fx.co.op", 0), "Opacity", x, y, w, &e->opacity, 100.0f);
	} else if (e->kind == FX_GRADIENT_OVERLAY) {
		ch |= fx_gradient_overlay_page(a, e, x, y, w);
	}
	return ch;
}

static bool fx_is_multi_kind(FxKind k) {
	return k == FX_STROKE || k == FX_DROP_SHADOW || k == FX_INNER_SHADOW || k == FX_COLOR_OVERLAY || k == FX_GRADIENT_OVERLAY;
}

static bool draw_fx_sidebar(App *a, Layer *l, Rect side) {
	Ui *u = &a->ui;
	bool ch = false;
	int rh = S(u, 28), y = side.y0 + S(u, 6);
	fill_rrect(&u->fb, side, u->t.radius, u->t.dock);
	stroke_rrect(&u->fb, side, u->t.radius, 1.0f, u->t.field_border);
	/* Blending Options row */
	Rect br = rect_make(side.x0 + S(u, 4), y, side.x1 - S(u, 4), y + rh);
	if (a->fx_page == -1) fill_rrect(&u->fb, br, u->t.radius_sm, u->t.row_selected);
	else if (ui_hover(u, br)) fill_rrect(&u->fb, br, u->t.radius_sm, u->t.hover);
	draw_text(&u->fb, rect_make(br.x0 + S(u, 10), br.y0, br.x1, br.y1), "Blending Options", FONT_MEDIUM, u->t.text, ALIGN_LEFT);
	if (ui_clicked(u, uid("fx.sb.blend", 0), br)) { a->fx_page = -1; a->fx_sel_idx = -1; u->focus = 0; ui_close_popup(u); }
	if (!app_fx_layer_has_styles(l)) return false;
	y += rh + S(u, 4);
	fill_rect(&u->fb, rect_make(side.x0 + S(u, 8), y, side.x1 - S(u, 8), y + 1), u->t.separator);
	y += S(u, 5);
	for (int i = 0; i < N_MENU_KINDS; i++) {
		FxKind k = MENU_KINDS[i];
		int idx = fx_find_kind(l->fx, k);
		bool en = idx >= 0 && l->fx->e[idx].enabled && l->fx->on;
		Rect r = rect_make(side.x0 + S(u, 4), y, side.x1 - S(u, 4), y + rh);
		if (a->fx_page == (int)k) fill_rrect(&u->fb, r, u->t.radius_sm, u->t.row_selected);
		else if (ui_hover(u, r)) fill_rrect(&u->fb, r, u->t.radius_sm, u->t.hover);
		Rect cb = rect_xywh(r.x0 + S(u, 6), r.y0, S(u, 22), rh);
		bool cb_val = en;
		if (ui_checkbox(u, uid("fx.sb.cb", i), cb, NULL, &cb_val)) {
			if (cb_val) {
				if (app_fx_ensure_kind(a->s.doc, layer_fx_mut(l), k)) { a->fx_page = (int)k; a->fx_sel_idx = fx_find_kind(l->fx, k); }
			} else if (idx >= 0) {
				l->fx->e[idx].enabled = false;
			}
			u->focus = 0;
			ui_close_popup(u);
			ch = true;
		}
		bool has_add = fx_is_multi_kind(k) && idx >= 0 && l->fx && l->fx->n < FX_MAX_EFFECTS;
		int right_pad = has_add ? S(u, 26) : S(u, 4);
		Rect lr = rect_make(cb.x1 + S(u, 2), r.y0, r.x1 - right_pad, r.y1);
		draw_text(&u->fb, lr, fx_kind_label(k), FONT_BODY, en ? u->t.text : u->t.text_dim, ALIGN_LEFT);
		if (has_add && ui_icon_button(u, uid("fx.sb.add", i), rect_xywh(r.x1 - S(u, 24), r.y0 + S(u, 3), S(u, 22), rh - S(u, 6)), "plus", false, true)) {
			Fx *fx = layer_fx_mut(l);
			fx->e[fx->n] = app_fx_initial_effect(a->s.doc, k);
			fx->on = true;
			a->fx_sel_idx = fx->n++;
			a->fx_page = (int)k;
			u->focus = 0;
			ch = true;
		}
		if (ui_clicked(u, uid("fx.sb.row", i), lr)) {
			a->fx_page = (int)k;
			u->focus = 0;
			ui_close_popup(u);
			if (idx < 0 || !l->fx->e[idx].enabled) {
				app_fx_ensure_kind(a->s.doc, layer_fx_mut(l), k);
				ch = true;
			}
			a->fx_sel_idx = fx_find_kind(l->fx, k);
		}
		y += rh;
	}
	return ch;
}

static FxEffect *resolve_fx_instance(App *a, Fx *fx, FxKind kind) {
	if (a->fx_sel_idx >= 0 && a->fx_sel_idx < fx->n && fx->e[a->fx_sel_idx].kind == kind)
		return &fx->e[a->fx_sel_idx];
	int idx = fx_find_kind(fx, kind);
	if (idx >= 0) { a->fx_sel_idx = idx; return &fx->e[idx]; }
	FxEffect *e = app_fx_ensure_kind(a->s.doc, fx, kind);
	a->fx_sel_idx = e ? fx_find_kind(fx, kind) : -1;
	return e;
}

static bool draw_fx_instance_tabs(App *a, Fx *fx, FxKind kind, int rx, int *ry, int rw) {
	if (!fx_is_multi_kind(kind)) return false;
	int ids[FX_MAX_EFFECTS], cnt = 0;
	for (int i = 0; i < fx->n; i++)
		if (fx->e[i].kind == kind) ids[cnt++] = i;
	if (cnt <= 1) return false;
	Ui *u = &a->ui;
	bool ch = false;
	int bh = S(u, 22), bw = S(u, 36), x = rx;
	for (int i = 0; i < cnt && x + bw <= rx + rw; i++) {
		char lbl[16];
		snprintf(lbl, sizeof lbl, "#%d", i + 1);
		bool sel = (a->fx_sel_idx == ids[i]);
		if (ui_text_button(u, uid("fx.inst", i), rect_xywh(x, *ry, bw, bh), lbl, sel, true))
			a->fx_sel_idx = ids[i];
		x += bw + S(u, 4);
	}
	if (a->fx_sel_idx >= 0 && a->fx_sel_idx < fx->n && x + bw <= rx + rw) {
		if (ui_text_button(u, uid("fx.inst.rm", 0), rect_xywh(x + S(u, 4), *ry, bw, bh), "Del", false, true)) {
			int rm = a->fx_sel_idx;
			for (int k = rm; k + 1 < fx->n; k++) fx->e[k] = fx->e[k + 1];
			fx->n--;
			a->fx_sel_idx = fx_find_kind(fx, kind);
			ch = true;
		}
	}
	*ry += bh + S(u, 6);
	return ch;
}

void app_draw_fx_dialog(App *a) {
	Ui *u = &a->ui;
	Document *d = a->s.doc;
	if (!d || a->fx_layer < 0 || a->fx_layer >= d->nlayers) { a->dialog = 0; return; }
	Layer *l = doc_layer_mut(d, a->fx_layer);
	/* no dimming: the dialog moves (by its title) so the effect can be watched on the canvas */
	int w = imin(S(u, 640), u->fb.w - S(u, 16)), h = imin(S(u, 590), u->fb.h - S(u, 16)), pad = S(u, 16);
	Rect c = gui_dialog_place(a, w, h, pad + S(u, 30));
	fill_rrect(&u->fb, rect_make(c.x0 + S(u, 3), c.y0 + S(u, 4), c.x1 + S(u, 3), c.y1 + S(u, 4)), u->t.radius * 2, rgba(0, 0, 0, 100));
	fill_rrect(&u->fb, c, u->t.radius * 2, u->t.card);
	stroke_rrect(&u->fb, c, u->t.radius * 2, fmax2(1, u->sc), u->t.field_border);
	char title[160];
	snprintf(title, sizeof title, "Layer Style \xE2\x80\x94 %s", l->name);
	draw_text(&u->fb, rect_make(c.x0 + pad, c.y0 + pad, c.x1 - pad, c.y0 + pad + S(u, 24)), title, FONT_HEADING, u->t.text, ALIGN_LEFT);
	int top = c.y0 + pad + S(u, 34), bot = c.y1 - pad - S(u, 38);
	Rect side = rect_make(c.x0 + pad, top, c.x0 + pad + S(u, 180), bot);
	bool fx_ch = draw_fx_sidebar(a, l, side);
	if (a->dlg_color_dirty) { a->dlg_color_dirty = false; fx_ch = true; } /* back from the colour picker */
	int rx = side.x1 + S(u, 18), rw = c.x1 - pad - rx, ry = top;
	const char *ptitle = a->fx_page < 0 ? "Blending Options: Default" : fx_kind_label((FxKind)a->fx_page);
	draw_text(&u->fb, rect_xywh(rx, ry, rw, S(u, 22)), ptitle, FONT_MEDIUM, u->t.text, ALIGN_LEFT);
	ry += S(u, 28);
	if (a->fx_page < 0) {
		int bm = (int)l->blend;
		bool bch = false;
		if (l->kind == LAYER_GROUP) bch = gui_blend_dropdown_group(a, uid("fx.bo.bmg", 0), rect_xywh(rx + S(u, 105), ry, S(u, 160), S(u, 24)), &l->blend);
		else bch = fx_blend_row(u, uid("fx.bo.bm", 0), "Blend Mode", rx, &ry, rw, &bm);
		if (l->kind == LAYER_GROUP) {
			draw_text(&u->fb, rect_xywh(rx, ry, S(u, 105), S(u, 24)), "Blend Mode", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
			ry += S(u, 30);
		} else if (bch) l->blend = (BlendMode)bm;
		bch |= fx_pct_row(u, uid("fx.bo.op", 0), "Opacity", rx, &ry, rw, &l->opacity, 100.0f);
		bch |= fx_pct_row(u, uid("fx.bo.fl", 0), "Fill Opacity", rx, &ry, rw, &l->fill_opacity, 100.0f);
		if (app_fx_layer_has_styles(l) && l->fx && l->fx->n > 0 &&
			ui_checkbox(u, uid("fx.bo.on", 0), rect_xywh(rx, ry, rw, S(u, 24)), "Enable Layer Effects", &l->fx->on)) fx_ch = true;
		if (app_fx_layer_has_styles(l) && l->fx && l->fx->n > 0) ry += S(u, 26);
		bch |= app_fx_draw_advanced_blending(a, l, rx, &ry, rw);
		if (bch) session_invalidate_layer(&a->s, l);
	} else {
		Fx *fx = layer_fx_mut(l);
		fx_ch |= draw_fx_instance_tabs(a, fx, (FxKind)a->fx_page, rx, &ry, rw);
		FxEffect *e = resolve_fx_instance(a, fx, (FxKind)a->fx_page);
		bool page_ch = false;
		if (!e) draw_text(&u->fb, rect_xywh(rx, ry, rw, S(u, 24)), "Maximum effects reached.", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
		else if (e->kind == FX_DROP_SHADOW || e->kind == FX_INNER_SHADOW) page_ch = draw_fx_shadow_page(a, e, rx, &ry, rw, e->kind == FX_INNER_SHADOW);
		else if (e->kind == FX_OUTER_GLOW || e->kind == FX_INNER_GLOW) page_ch = draw_fx_glow_page(a, e, rx, &ry, rw, e->kind == FX_INNER_GLOW);
		else if (e->kind == FX_BEVEL) page_ch = draw_fx_bevel_page(a, e, rx, &ry, rw);
		else page_ch = draw_fx_other_page(a, e, rx, &ry, rw);
		if (page_ch && e) { e->enabled = true; fx->on = true; fx_ch = true; }
	}
	int fy = c.y1 - pad - S(u, 30), bw = S(u, 96), bh = S(u, 30);
	if (ui_checkbox(u, uid("fx.prev", 0), rect_xywh(c.x0 + pad, fy, S(u, 90), bh), "Preview", &a->fx_preview)) fx_ch = true;
	if (ui_text_button(u, uid("fx.clr", 0), rect_xywh(c.x0 + pad + S(u, 100), fy, S(u, 104), bh), "Clear Style", false, l->fx && l->fx->n > 0)) {
		layer_fx_drop(l);
		a->fx_page = -1;
		fx_ch = true;
	}
	bool pop_esc = fx_grad_popover_overlay(a, &fx_ch);
	if (fx_ch) {
		if (l->fx && l->fx->n > 0) l->fx_expanded = true;
		if (a->fx_preview) session_refresh_layer_fx(&a->s, l);
		else {
			Rect old_b = layer_fx_bounds(l);
			fx_stack_release(l->fx_stack);
			l->fx_stack = NULL;
			if (a->fx_saved.on && a->fx_saved.n > 0) {
				char ferr[64] = "";
				psd_fx_build(l, &a->fx_saved, d, layer_fx_stack_mut(l), NULL, ferr, sizeof ferr);
			}
			session_invalidate(&a->s, rect_union(old_b, layer_fx_bounds(l)));
		}
	}
	Rect ok = rect_xywh(c.x1 - pad - bw, fy, bw, bh);
	Rect cancel = rect_xywh(ok.x0 - S(u, 10) - bw, fy, bw, bh);
	bool go = ui_text_button(u, uid("fx.ok", 0), ok, "OK", true, true) || (!pop_esc && u->focus == 0 && ui_key(u, VK_RETURN));
	bool close = ui_text_button(u, uid("fx.cancel", 0), cancel, "Cancel", false, true) || (!pop_esc && u->focus == 0 && ui_key(u, VK_ESCAPE));
	if (close || go) g_fx_grad_open = false;
	if (close) {
		if (a->fx_saved.on || a->fx_saved.n > 0) layer_fx_assign(l, &a->fx_saved);
		else layer_fx_drop(l);
		fx_restore_state(a, l);
		session_refresh_layer_fx(&a->s, l);
		session_invalidate_layer(&a->s, l);
		a->dialog = 0;
	} else if (go) {
		Fx *fx = l->fx;
		for (int i = fx ? fx->n - 1 : -1; i >= 0; i--)
			if (!fx->e[i].enabled && i >= a->fx_saved.n) {
				for (int k = i; k + 1 < fx->n; k++) fx->e[k] = fx->e[k + 1];
				fx->n--;
			}
		if (!a->fx_preview) session_refresh_layer_fx(&a->s, l);
		bool adv = l->blend != a->fx_saved_blend || l->opacity != a->fx_saved_op || l->fill_opacity != a->fx_saved_fill ||
			l->knockout != a->fx_saved_ko || l->blend_interior != a->fx_saved_bi || l->blend_clipped != a->fx_saved_bc ||
			l->trans_shapes != a->fx_saved_ts || l->mask_hides_fx != a->fx_saved_mh ||
			memcmp(l->blend_if, a->fx_saved_b_if, sizeof l->blend_if) != 0;
		Fx empty = { 0 };
		bool fx_changed = !fx_equal(&a->fx_saved, fx ? fx : &empty);
		if (fx) app_fx_remember_fx(fx);
		layer_fx_set(&a->s, a->fx_layer, fx ? fx : &empty, fx_changed);
		if (!fx_changed && adv) history_push(&a->s, "Blending Options");
		a->dialog = 0;
	}
}

bool app_fx_slider_row(Ui *u, uint32_t id, const char *label, int x, int *y, int w, float *v, float lo, float hi, float reset, const char *suf, int dec) {
	return fx_slider_row(u, id, label, x, y, w, v, lo, hi, reset, suf, dec);
}
bool app_fx_pct_row(Ui *u, uint32_t id, const char *label, int x, int *y, int w, float *v01, float reset_pct) {
	return fx_pct_row(u, id, label, x, y, w, v01, reset_pct);
}
bool app_fx_color_row(App *a, uint32_t id, const char *label, int x, int *y, int w, float rgb_v[3]) {
	return fx_color_row(a, id, label, x, y, w, rgb_v);
}
bool app_fx_blend_row(Ui *u, uint32_t id, const char *label, int x, int *y, int w, int *mode) {
	return fx_blend_row(u, id, label, x, y, w, mode);
}
bool app_fx_drop_row(Ui *u, uint32_t id, const char *label, int x, int *y, const char **items, int n, int *sel) {
	return fx_drop_row(u, id, label, x, y, items, n, sel);
}
