/* The Layers panel body: blend mode, opacity, locks and fill, the list (top layer first) with its
 * thumbnails, effects sub-rows and drag-to-reorder, and the footer's buttons. */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include "trace/trace.h"
#include <stdio.h>

static void draw_thumb(App *a, Rect r, const Layer *l) {
	PC_ZONE_BEGIN("ui.thumbnail", CAT_UI);
	Ui *u = &a->ui;
	Document *d = a->s.doc;
	if (l->kind == LAYER_GROUP) {
		fill_rect(&u->fb, r, u->t.field);
		stroke_rrect(&u->fb, rect_make(r.x0 - 1, r.y0 - 1, r.x1 + 1, r.y1 + 1), 0, 1, u->t.field_border);
		ui_icon(u, l->expanded ? "folder-open" : "folder", (r.x0 + r.x1) / 2, (r.y0 + r.y1) / 2, imin(rect_w(r), rect_h(r)) * 2 / 3, u->t.text_dim);
		PC_ZONE_END();
		return;
	}
	if (l->kind == LAYER_FILL) {
		if (l->fill_kind == FILL_SOLID) fill_rect(&u->fb, r, color_f(l->fill_rgb));
		else if (l->fill_kind == FILL_GRADIENT) {
			for (int x = r.x0; x < r.x1; x++) {
				float c[4]; op_gradient_sample(&l->fill_grad, (float)(x - r.x0) / (float)imax(rect_w(r) - 1, 1), c);
				fill_rect(&u->fb, rect_make(x, r.y0, x + 1, r.y1), color_f(c));
			}
		} else {
			fill_rect(&u->fb, r, u->t.field);
			ui_icon(u, "pattern", (r.x0 + r.x1) / 2, (r.y0 + r.y1) / 2, imin(rect_w(r), rect_h(r)) * 2 / 3, u->t.text_dim);
		}
		stroke_rrect(&u->fb, rect_make(r.x0 - 1, r.y0 - 1, r.x1 + 1, r.y1 + 1), 0, 1, u->t.field_border);
		PC_ZONE_END();
		return;
	}
	if (l->kind == LAYER_TEXT) {
		if (!rect_is_empty(surface_content_bounds(&l->pixels))) {
			Rect t = gui_thumb_rect(d, r);
			if (!gui_thumb_draw(a, r, l, 0)) fill_rect(&u->fb, t, u->t.field);
			stroke_rrect(&u->fb, rect_make(t.x0 - 1, t.y0 - 1, t.x1 + 1, t.y1 + 1), 0, 1, u->t.field_border);
			int bs = imax(10, imin(rect_w(t), rect_h(t)) / 3);
			Rect tb = rect_make(t.x1 - bs, t.y1 - bs, t.x1, t.y1);
			fill_rect(&u->fb, tb, u->t.card);
			stroke_rrect(&u->fb, tb, 0, 1, u->t.field_border);
			draw_text(&u->fb, tb, "T", FONT_SMALL, u->t.text, ALIGN_CENTER);
		} else {
			fill_rect(&u->fb, r, u->t.field);
			stroke_rrect(&u->fb, rect_make(r.x0 - 1, r.y0 - 1, r.x1 + 1, r.y1 + 1), 0, 1, u->t.field_border);
			ui_icon(u, "type", (r.x0 + r.x1) / 2, (r.y0 + r.y1) / 2, imin(rect_w(r), rect_h(r)) * 2 / 3, u->t.text);
		}
		PC_ZONE_END();
		return;
	}
	bool is_smart = l->kind == LAYER_SMART;
	bool is_shape = l->kind == LAYER_SHAPE;
	if (l->kind != LAYER_RASTER && !is_smart && !is_shape) { /* an adjustment layer has no pixels to show, only its kind */
		fill_rect(&u->fb, r, u->t.field);
		stroke_rrect(&u->fb, rect_make(r.x0 - 1, r.y0 - 1, r.x1 + 1, r.y1 + 1), 0, 1, u->t.field_border);
		ui_icon(u, "adjustment-layer", (r.x0 + r.x1) / 2, (r.y0 + r.y1) / 2, imin(rect_w(r), rect_h(r)) * 2 / 3, u->t.text_dim);
		PC_ZONE_END();
		return;
	}
	Rect t = gui_thumb_rect(d, r);
	if (!gui_thumb_draw(a, r, l, 0)) fill_rect(&u->fb, t, u->t.field); /* cached: gui_thumbs.c */
	stroke_rrect(&u->fb, rect_make(t.x0 - 1, t.y0 - 1, t.x1 + 1, t.y1 + 1), 0, 1, u->t.field_border);
	if (is_smart) {
		int bs = imax(6, imin(rect_w(t), rect_h(t)) / 3);
		Rect sb = rect_make(t.x1 - bs, t.y1 - bs, t.x1, t.y1);
		fill_rect(&u->fb, sb, u->t.card);
		stroke_rrect(&u->fb, sb, 0, 1, u->t.accent);
	}
	PC_ZONE_END();
}

static void draw_mask_thumb(App *a, Rect r, const Layer *l) {
	Ui *u = &a->ui;
	Document *d = a->s.doc;
	PC_ZONE_BEGIN("ui.mask_thumbnail", CAT_UI);
	r = gui_thumb_rect(d, r); /* the document's shape, as the pixels beside it */
	fill_rect(&u->fb, r, u->t.field);
	gui_thumb_draw(a, r, l, 1); /* cached: gui_thumbs.c */
	bool editing = a->s.mask_edit && d->nlayers && d->layers[d->active] == l;
	stroke_rrect(&u->fb, rect_make(r.x0 - 1, r.y0 - 1, r.x1 + 1, r.y1 + 1), 0, fmax2(1, u->sc),
		editing ? u->t.accent : u->t.field_border);
	if (!l->mask_enabled) ui_icon(u, "ban", (r.x0 + r.x1) / 2, (r.y0 + r.y1) / 2, imin(rect_w(r), rect_h(r)) * 2 / 3, u->t.text_dim);
	PC_ZONE_END();
}

/* One row of the layer list: visibility, thumbnail, mask thumbnail, name and locks. */
/* Which rows the list shows: every layer's group chain is expanded and it passes the filter.
 * Computed once per frame for all layers (it was a linear id lookup per parent, per layer, three
 * times a frame: quadratic in the layer count). g_vis_valid = false recomputes it. */
static bool *g_vis;
static bool *g_anc_vis;        /* true when every ancestor group is visible */
static uint8_t *g_anc_lock;    /* ancestor locks bitmask: 0 transparent, 1 pixels, 2 position, 3 all */
static uint8_t *g_depth;       /* U1: cached nesting depth per layer (avoids O(N) doc_layer_depth per row) */
static int *g_hidx;            /* open-addressed id -> layer index, capacity g_hcap */
static int *g_vis_rows, *g_vis_y, g_vis_nrows; /* C11: top-to-bottom visible rows + cumulative Y */
static int g_vis_cap, g_hcap;
static bool g_vis_valid;
static uint64_t g_vis_doc_id;
static int g_vis_nlayers, g_vis_filter, g_vis_rh, g_vis_srh, g_vis_total;
static uint32_t g_vis_serial;

/* A row's height at 100%: as tall as the previews are, so a wide document's rows are lower. */
static int row_height(const App *a, const Document *d) {
	int px = gui_preview_px(a->layer_previews);
	return imax(gui_preview_px(PREVIEW_SMALL), imin(px, (int)((int64_t)px * d->h / imax(1, d->w)) + 1)) + PREVIEW_PAD;
}

static int hash_find(const Document *d, uint64_t id) {
	for (uint32_t h = (uint32_t)(id * 0x9E3779B97F4A7C15ull >> 32) & (g_hcap - 1);; h = (h + 1) & (g_hcap - 1)) {
		int i = g_hidx[h];
		if (i < 0 || d->layers[i]->id == id) return i;
	}
}

static bool row_passes_filter(const App *a, const Layer *l) {
	if (a->layer_filter == 0) return true;
	bool is_px = l->kind == LAYER_RASTER || (l->kind == LAYER_SMART);
	if (a->layer_filter == 1 && !is_px) return false;
	if (a->layer_filter == 2 && l->kind != LAYER_ADJUSTMENT) return false;
	if (a->layer_filter == 3 && l->kind != LAYER_GROUP) return false;
	return true;
}

static void vis_compute(const App *a, const Document *d, int rh, int srh) {
	int n = d->nlayers;
	if (n > g_vis_cap) {
		g_vis_cap = n * 2;
		g_vis = xrealloc(g_vis, (size_t)g_vis_cap);
		g_anc_vis = xrealloc(g_anc_vis, (size_t)g_vis_cap);
		g_anc_lock = xrealloc(g_anc_lock, (size_t)g_vis_cap);
		g_depth = xrealloc(g_depth, (size_t)g_vis_cap);
		g_vis_rows = xrealloc(g_vis_rows, sizeof(int) * (size_t)g_vis_cap);
		g_vis_y = xrealloc(g_vis_y, sizeof(int) * ((size_t)g_vis_cap + 1));
	}
	int cap = 16;
	while (cap < n * 2) cap <<= 1;
	if (cap != g_hcap) { g_hcap = cap; g_hidx = xrealloc(g_hidx, sizeof(int) * (size_t)cap); }
	for (int h = 0; h < g_hcap; h++) g_hidx[h] = -1;
	for (int i = 0; i < n; i++) {
		uint32_t h = (uint32_t)(d->layers[i]->id * 0x9E3779B97F4A7C15ull >> 32) & (g_hcap - 1);
		while (g_hidx[h] >= 0) h = (h + 1) & (g_hcap - 1);
		g_hidx[h] = i;
	}
	bool groups = true;
	int total = 0;
	for (int i = 0; i < n; i++) {
		bool v = row_passes_filter(a, d->layers[i]);
		bool avis = true;
		uint8_t alock = 0;
		uint64_t pid = d->layers[i]->parent_id;
		int depth = 0;
		for (int guard = 0; groups && pid != 0 && guard < 32; guard++) {
			int g = hash_find(d, pid);
			if (g < 0) break;
			const Layer *gl = d->layers[g];
			depth++;
			if (!gl->expanded) v = false;
			if (!gl->visible) avis = false;
			alock |= (uint8_t)((gl->locks.transparent ? 1 : 0) | (gl->locks.pixels ? 2 : 0) |
				(gl->locks.position ? 4 : 0) | (gl->locks.all ? 8 : 0));
			pid = gl->parent_id;
		}
		g_vis[i] = v;
		g_anc_vis[i] = avis;
		g_anc_lock[i] = alock;
		g_depth[i] = (uint8_t)depth;
		if (v) total += rh + (app_layer_fx_subrows(d->layers[i]) + app_smart_filter_subrows(d->layers[i])) * srh;
	}
	g_vis_nrows = 0;
	int cy = 0;
	for (int i = n - 1; i >= 0; i--) if (g_vis[i]) {
		g_vis_rows[g_vis_nrows] = i;
		g_vis_y[g_vis_nrows++] = cy;
		cy += rh + (app_layer_fx_subrows(d->layers[i]) + app_smart_filter_subrows(d->layers[i])) * srh;
	}
	g_vis_y[g_vis_nrows] = cy;
	g_vis_doc_id = d->id;
	g_vis_nlayers = n;
	g_vis_filter = a->layer_filter;
	g_vis_serial = a->s.edit_serial;
	g_vis_rh = rh;
	g_vis_srh = srh;
	g_vis_total = total;
	g_vis_valid = true;
}

static bool layer_row_visible(const App *a, const Document *d, int idx) {
	if (!g_vis_valid) vis_compute(a, d, g_vis_rh > 0 ? g_vis_rh : row_height(a, d), g_vis_srh > 0 ? g_vis_srh : LAYER_SUBROW_H);
	return g_vis[idx];
}

static void toggle_eye_or_solo(App *a, int i) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	Document *d = s->doc;
	if ((u->mods & KMOD_ALT)) {
		bool *keep = xcalloc((size_t)d->nlayers, 1);
		keep[i] = true;
		uint64_t pid = d->layers[i]->parent_id;
		for (int guard = 0; pid != 0 && guard < 32; guard++) {
			int pg = doc_find_layer_by_id(d, pid);
			if (pg < 0) break;
			keep[pg] = true;
			pid = d->layers[pg]->parent_id;
		}
		if (d->layers[i]->kind == LAYER_GROUP) {
			for (int k = i - 1; k >= 0 && doc_is_descendant(d, k, d->layers[i]->id); k--)
				keep[k] = true;
		}
		bool other_vis = false;
		for (int k = 0; k < d->nlayers; k++)
			if (!keep[k] && d->layers[k]->visible) { other_vis = true; break; }
		for (int k = 0; k < d->nlayers; k++) {
			bool vis = other_vis ? ((k == i || (keep[k] && k > i)) ? true : (keep[k] ? d->layers[k]->visible : false)) : true;
			if (d->layers[k]->visible != vis) doc_layer_meta_mut(d, k)->visible = vis;
		}
		xfree(keep);
		g_vis_valid = false;
		session_invalidate(s, doc_bounds(d));
		history_push(s, "Toggle Solo Layer");
	} else {
		layer_set_visible(s, i, !d->layers[i]->visible);
		g_vis_valid = false;
	}
}

static void handle_fx_badge_drop(App *a, int dst) {
	Document *d = a->s.doc;
	int src = a->fx_drag_src;
	a->fx_drag_src = -1;
	if (!d || src < 0 || src >= d->nlayers || dst < 0 || dst >= d->nlayers || src == dst) return;
	if (!doc_layer_can(d, dst, LOCK_ACT_STYLE, false)) return;
	bool copy = (a->ui.mods & KMOD_ALT) != 0;
	if (!copy && !doc_layer_can(d, src, LOCK_ACT_STYLE, false)) return;
	if (!layer_supports_fx(d->layers[dst]) || !d->layers[src]->fx || d->layers[src]->fx->n <= 0) return;
	Layer *dl = doc_layer_mut(d, dst);
	layer_fx_assign(dl, d->layers[src]->fx);
	dl->fx_expanded = true;
	if (!copy) {
		Layer *sl = doc_layer_mut(d, src);
		layer_fx_drop(sl);
		sl->fx_expanded = false;
		session_invalidate_layer(&a->s, sl);
	}
	session_refresh_layer_fx(&a->s, dl);
	history_push(&a->s, copy ? "Copy Layer Style" : "Move Layer Style");
}

static bool draw_row_lock(App *a, Rect row, int i, int rh, const Layer *l, int *right_x) {
	Ui *u = &a->ui;
	bool own_full = l->locks.all || l->is_background;
	bool own_part = !own_full && (l->locks.pixels || l->locks.position || l->locks.transparent);
	bool anc_any = (g_anc_lock && g_anc_lock[i] != 0);
	if (!own_full && !own_part && !anc_any) return false;
	Rect lr = rect_xywh(row.x1 - S(u, 24), row.y0 + (rh - S(u, 22)) / 2, S(u, 22), S(u, 22));
	*right_x = lr.x0 - S(u, 2);
	bool hov = ui_hover(u, lr);
	if (own_full || own_part) {
		const char *tip = l->is_background ? "Click to unlock Background layer" : "Click to unlock layer";
		if (hov) {
			fill_rrect(&u->fb, lr, u->t.radius, u->t.hover);
			snprintf(a->s.status, sizeof a->s.status, "%s", tip);
			ui_tip(u, true, uid("lp.lockr", (int)l->id), lr, tip);
		}
		if (ui_clicked(u, uid("lp.lockr", (int)l->id), lr)) {
			layer_unlock_all(&a->s, i);
			return true;
		}
		ui_icon(u, "lock", (lr.x0 + lr.x1) / 2, (lr.y0 + lr.y1) / 2, S(u, 13), own_full ? u->t.text : u->t.accent);
		return hov;
	}
	if (hov) {
		snprintf(a->s.status, sizeof a->s.status, "Locked by parent group");
		ui_tip(u, true, uid("lp.lockr", (int)l->id), lr, "Locked by parent group");
	}
	ui_icon(u, "lock", (lr.x0 + lr.x1) / 2, (lr.y0 + lr.y1) / 2, S(u, 13), u->t.text_faint);
	return false;
}

static Color mix_color(Color a, Color b, int t) { /* t/256 of the way from a to b */
	int r = (int)((a >> 16) & 255) + ((((int)((b >> 16) & 255) - (int)((a >> 16) & 255)) * t) >> 8);
	int g = (int)((a >> 8) & 255) + ((((int)((b >> 8) & 255) - (int)((a >> 8) & 255)) * t) >> 8);
	int bl = (int)(a & 255) + ((((int)(b & 255) - (int)(a & 255)) * t) >> 8);
	return rgb(r, g, bl);
}

static Color layer_tag_color(uint8_t tag) {
	static const Color C[LCOLOR_COUNT] = {
		0,
		0xFFE5484Du, /* Red */
		0xFFF76B15u, /* Orange */
		0xFFE5C100u, /* Yellow */
		0xFF30A46Cu, /* Green */
		0xFF0090FFu, /* Blue */
		0xFF8E4EC6u, /* Violet */
		0xFF8D929Bu, /* Gray */
	};
	return tag < LCOLOR_COUNT ? C[tag] : 0;
}

int gui_layer_thumb_x(App *a, int x0, int i) {
	Ui *u = &a->ui;
	const Document *d = a->s.doc;
	if (!d || i < 0 || i >= d->nlayers) return x0;
	const Layer *l = d->layers[i];
	int depth = (g_vis_valid && i < g_vis_nlayers) ? (int)g_depth[i] : doc_layer_depth(d, i);
	int x = x0 + S(u, 6) + S(u, 24) + S(u, 6) + depth * S(u, 14) + (l->clipped ? S(u, 14) : 0);
	return x + (l->kind == LAYER_GROUP ? S(u, 20) : S(u, 2)); /* draw_layer_row: the group's chevron */
}

static void draw_layer_row(App *a, Rect list, Rect row, int i, int rh) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	Document *d = s->doc;
	const Layer *l = d->layers[i];
	bool hov = ui_hover(u, row) && rect_contains(list, u->mx, u->my);
	bool anc_vis = g_anc_vis ? g_anc_vis[i] : true;
	bool sel = layer_is_selected(d, i);
	/* Rob: the selected layer must stand out more than the theme's list highlight; the active one
	 * also gets the accent edge, so among several selected it is clear which one tools act on */
	Color tag_c = layer_tag_color(l->color_tag);
	if (sel) fill_rect(&u->fb, row, mix_color(u->t.row_selected, u->t.text, 40));
	else if (hov) fill_rect(&u->fb, row, u->t.hover);
	else if (tag_c) fill_rect(&u->fb, row, mix_color(u->t.card, tag_c, 26));
	if (tag_c) {
		Rect eye_band = rect_make(row.x0, row.y0, row.x0 + S(u, 34), row.y1);
		fill_rect(&u->fb, eye_band, mix_color(u->t.card, tag_c, 96));
		fill_rect(&u->fb, rect_make(row.x0, row.y0, row.x0 + S(u, 4), row.y1), tag_c);
	}
	if (i == d->active) fill_rect(&u->fb, rect_make(row.x0, row.y0, row.x0 + S(u, 3), row.y1), u->t.accent);
	if (a->fx_drag_src >= 0 && hov && i != a->fx_drag_src &&
		layer_supports_fx(l) && doc_layer_can(d, i, LOCK_ACT_STYLE, false)) {
		stroke_rrect(&u->fb, row, 0, 1.5f, u->t.accent);
		if (u->released) handle_fx_badge_drop(a, i);
	}
	Rect eye = rect_xywh(row.x0 + S(u, 6), row.y0 + (rh - S(u, 24)) / 2, S(u, 24), S(u, 24));
	uint32_t eye_id = uid("lp.eye", (int)l->id);
	if (ui_clicked(u, eye_id, eye)) toggle_eye_or_solo(a, i);
	if (ui_hover(u, eye)) fill_rrect(&u->fb, eye, u->t.radius, u->active == eye_id ? u->t.pressed : u->t.hover);
	ui_icon(u, l->visible ? "eye" : "eye-off", (eye.x0 + eye.x1) / 2, (eye.y0 + eye.y1) / 2, S(u, 16),
		(l->visible && anc_vis) ? u->t.icon : u->t.text_faint);
	int depth_off = (g_vis_valid ? (int)g_depth[i] : doc_layer_depth(d, i)) * S(u, 14);
	int indent = depth_off + (l->clipped ? S(u, 14) : 0);
	int xcur = eye.x1 + S(u, 6) + indent;
	if (l->clipped) ui_icon(u, "clip-below", eye.x1 + S(u, 10) + depth_off, (row.y0 + row.y1) / 2, S(u, 12), u->t.text_dim);
	Rect chev = rect_xywh(xcur, row.y0 + (rh - S(u, 20)) / 2, S(u, 18), S(u, 20));
	bool over_chev = false;
	if (l->kind == LAYER_GROUP) {
		over_chev = ui_hover(u, chev);
		if (ui_icon_button(u, uid("lp.exp", (int)l->id), chev, l->expanded ? "chevron-down" : "chevron-right", false, true))
			{ Layer *ml = doc_layer_meta_mut(d, i); ml->expanded = !ml->expanded; l = ml; g_vis_valid = false; }
		xcur = chev.x1 + S(u, 2);
	} else {
		xcur += S(u, 2);
	}
	/* a narrow panel makes them smaller rather than leaving no room for the name */
	int tall = rh - S(u, PREVIEW_PAD), room = (row.x1 - xcur - S(u, 90)) / (l->has_mask ? 2 : 1);
	int wide = imin(S(u, gui_preview_px(a->layer_previews)), imax(S(u, 40), room)), icon = imin(tall, S(u, 40));
	wide = imax(S(u, 24), rect_w(gui_thumb_rect(d, rect_xywh(0, 0, wide, tall)))); /* the document's shape */
	bool only_icon = l->kind == LAYER_GROUP || l->kind == LAYER_ADJUSTMENT;
	Rect th = only_icon ? rect_xywh(xcur, row.y0 + (rh - icon) / 2, icon, icon) : rect_xywh(xcur, row.y0 + (rh - tall) / 2, wide, tall);
	draw_thumb(a, th, l);
	Rect mth = th;
	if (l->has_mask) { /* the mask sits next to the pixels; a click switches what the brush paints */
		mth = rect_xywh(th.x1 + S(u, 4), row.y0 + (rh - tall) / 2, wide, tall);
		draw_mask_thumb(a, mth, l);
	}
	int right_x = row.x1 - S(u, 6);
	bool over_lock = draw_row_lock(a, row, i, rh, l, &right_x);
	l = d->layers[i];
	app_draw_layer_fx_badge(a, row, i, l, &right_x);
	Rect nr = rect_make(mth.x1 + S(u, 10), row.y0, right_x, row.y1);
	if (a->rename_index == i && u->focus == uid("lp.rename", 0)) {
		bool done;
		Rect er = rect_make(nr.x0, row.y0 + (rh - S(u, 32)) / 2, nr.x1, row.y0 + (rh + S(u, 32)) / 2);
		ui_text_field(u, uid("lp.rename", 0), er, a->rename_buf, sizeof a->rename_buf, &done);
		if (done) layer_rename(s, i, a->rename_buf);
	} else {
		draw_text(&u->fb, nr, l->name, sel ? FONT_MEDIUM : FONT_BODY, (l->visible && anc_vis) ? u->t.text : u->t.text_dim, ALIGN_LEFT);
	}
	app_layer_row_clicks(a, i, (Layer *)l, th, mth, nr);
	if (u->rpressed && !u->press_consumed && hov) {
		layer_select_keep(s, i); /* a right-click inside several selected keeps them for the menu */
		app_layer_context_menu(a, i);
	}
	if (u->pressed && !u->press_consumed && hov && !ui_hover(u, eye) && !over_chev && !over_lock && a->fx_drag_src < 0) {
		/* PhotoCraft/Photoshop: Ctrl-click adds or removes a layer, Shift-click selects the run from
		 * the active one; a plain press on one of several keeps them (to drag), and selects it alone
		 * when released without a drag (layers_drag) */
		if (u->mods & KMOD_CTRL) { layer_select_toggle(s, i); u->press_consumed = true; return; }
		if (u->mods & KMOD_SHIFT) { layer_select_range(s, i); u->press_consumed = true; return; }
		layer_select_keep(s, i);
		a->drag_layer = i;
		a->drag_into_group = -1;
		a->layer_dragging = false;
		u->active = uid("lp.row", 0);
	}
}

/* Dragging a row reorders the layer: the insertion line follows the pointer, or drops inside a group. */
static void layers_drag(App *a, Rect list, int rh, int srh) {
	(void)srh;
	Ui *u = &a->ui;
	Session *s = &a->s;
	Document *d = s->doc;
	if (u->active == uid("lp.row", 0) && u->down) {
		if (abs(u->my - u->press_y) > S(u, 6)) a->layer_dragging = true;
		if (a->layer_dragging) {
			a->drag_into_group = -1;
			int base_y = list.y0 - a->layer_scroll, target_y = u->my - base_y;
			int best_y = base_y, best_to = d->nlayers;
			bool multi = layer_selected_count(d) > 1;
			/* Binary-search g_vis_y for the row at u->my so dragging is O(log N) even at 8k+ layers. */
			int lo = 0, hi = g_vis_nrows;
			while (lo < hi) {
				int mid = (lo + hi) >> 1;
				if (g_vis_y[mid + 1] <= target_y) lo = mid + 1;
				else hi = mid;
			}
			int r0 = imax(0, lo - 1), r1 = imin(g_vis_nrows, lo + 2);
			best_y = base_y + (r0 < g_vis_nrows ? g_vis_y[r0] : g_vis_total);
			best_to = r0 < g_vis_nrows ? g_vis_rows[r0] + 1 : 0;
			for (int r = r0; r < r1; r++) {
				int i = g_vis_rows[r], ry = base_y + g_vis_y[r];
				if (d->layers[i]->kind == LAYER_GROUP && u->my >= ry + rh / 4 && u->my <= ry + (rh * 3) / 4) {
					bool ok = i != a->drag_layer && doc_layer_can(d, i, LOCK_ACT_STYLE, false) &&
						!doc_is_descendant(d, i, d->layers[a->drag_layer]->id) && (!multi || !layer_in_move_set(d, i));
					if (ok) {
						a->drag_into_group = i;
						stroke_rrect(&u->fb, rect_xywh(list.x0 + S(u, 2), ry + 1, rect_w(list) - S(u, 4), rh - 2),
							u->t.radius, 2.0f, u->t.accent);
					}
				}
				if (abs(u->my - ry) < abs(u->my - best_y)) { best_y = ry; best_to = i + 1; }
				int next_y = base_y + g_vis_y[r + 1];
				int next_to = (r + 1 < g_vis_nrows) ? (g_vis_rows[r + 1] + 1) : 0;
				if (abs(u->my - next_y) < abs(u->my - best_y)) { best_y = next_y; best_to = next_to; }
			}
			if (a->drag_into_group < 0)
				fill_rect(&u->fb, rect_make(list.x0, best_y - S(u, 1), list.x1, best_y + S(u, 1)), u->t.accent);
			a->drag_target = best_to;
		}
	}
	if (u->released && u->active == uid("lp.row", 0) && !a->layer_dragging && layer_selected_count(d) > 1)
		layer_select(s, a->drag_layer); /* a click, not a drag, on one of several: that one alone */
	if (u->released && u->active == uid("lp.row", 0) && a->layer_dragging) {
		if (a->drag_into_group >= 0) {
			if (layer_selected_count(d) > 1) layer_move_selected_into_group(s, a->drag_into_group);
			else layer_move_into_group(s, a->drag_layer, a->drag_into_group);
		} else if (layer_selected_count(d) > 1) {
			layer_reorder_selected(s, a->drag_target);
		} else {
			int from = a->drag_layer, to = a->drag_target;
			if (to > from) to--;
			layer_reorder(s, from, to);
		}
		a->layer_dragging = false;
		a->drag_into_group = -1;
	}
}

static void layers_reveal_active(App *a, Document *d, int list_h, int rh, int srh) {
	if (!d || d->nlayers <= 0) return;
	uint64_t aid = (d->active >= 0 && d->active < d->nlayers) ? d->layers[d->active]->id : 0;
	if (d->id == a->last_reveal_doc_id && aid == a->last_reveal_layer_id) return;
	a->last_reveal_doc_id = d->id;
	a->last_reveal_layer_id = aid;
	if (aid == 0) return;
	{
		uint64_t pid = d->layers[d->active]->parent_id;
		for (int guard = 0; pid != 0 && guard < 32; guard++) {
			int g = doc_find_layer_by_id(d, pid);
			if (g < 0) break;
			if (!d->layers[g]->expanded) doc_layer_meta_mut(d, g)->expanded = true;
			g_vis_valid = false;
			pid = d->layers[g]->parent_id;
		}
	}
	if (!g_vis_valid) vis_compute(a, d, rh, srh);
	int ry = 0;
	for (int k = 0; k < d->nlayers; k++) {
		int i = d->nlayers - 1 - k;
		if (!layer_row_visible(a, d, i)) continue;
		if (i == d->active) {
			/* out of view (picked on the canvas, Alt+[ ], a new document): jump straight to it and
			 * centre it, as Photoshop does; a row already in view does not move */
			if (ry < a->layer_scroll || ry + rh > a->layer_scroll + list_h)
				a->layer_scroll = imax(0, ry - (list_h - rh) / 2);
			break;
		}
		ry += rh + (app_layer_fx_subrows(d->layers[i]) + app_smart_filter_subrows(d->layers[i])) * srh;
	}
}

/* Blend mode, locks, opacity slider and fill slider, above the list. */
static void layers_header(App *a, Rect body, int pad, int fh) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	Document *d = s->doc;
	const Layer *al = doc_active(d);
	bool locked_all = !doc_layer_can(d, d->active, LOCK_ACT_STYLE, false);
	int y = body.y0 + pad;
	int lock_w = 4 * fh + 3 * S(u, 2);
	int bm_w = imax(S(u, 90), rect_w(body) - pad * 2 - lock_w - S(u, 10));
	ui_disabled_push(u, locked_all);
	Rect bm = rect_xywh(body.x0 + pad, y, bm_w, fh);
	BlendMode nb = al->blend;
	bool bch = (al->kind == LAYER_GROUP)
		? gui_blend_dropdown_group(a, uid("lp.blend", 0), bm, &nb)
		: gui_blend_dropdown(a, uid("lp.blend", 0), bm, &nb);
	if (bch) layer_set_blend(s, d->active, nb);
	ui_disabled_pop(u);
	const char *lock_icons[4] = { "grid-2x2", "brush", "move", "lock" };
	static const char *const lock_tips[4] = { "Lock transparent pixels", "Lock image pixels", "Lock position", "Lock all" };
	bool lock_state[4] = { al->locks.transparent, al->locks.pixels, al->locks.position, al->locks.all };
	bool anc_all = locked_all && !al->locks.all;
	int lx = body.x1 - pad - lock_w;
	for (int i = 0; i < 4; i++) {
		Rect lr = rect_xywh(lx, y, fh, fh);
		bool en = !al->is_background && !anc_all &&
			!(al->kind == LAYER_GROUP && (i == 0 || i == 1)) &&
			!(al->locks.all && i != 3);
		if (ui_hover(u, lr)) {
			snprintf(s->status, sizeof s->status, "%s", lock_tips[i]);
			ui_tip(u, true, uid("lp.lock", i), lr, lock_tips[i]);
		}
		if (ui_icon_button(u, uid("lp.lock", i), lr, lock_icons[i], lock_state[i], en)) layer_toggle_lock(s, d->active, i);
		lx += fh + S(u, 2);
	}
	int lbl_w = S(u, 54), num_w = S(u, 54);
	int sx0 = body.x0 + pad + lbl_w, sx1 = body.x1 - pad - num_w - S(u, 6);
	y += fh + S(u, 6);
	ui_disabled_push(u, locked_all);
	draw_text(&u->fb, rect_make(body.x0 + pad, y, sx0, y + fh), "Opacity:", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	float op = al->opacity * 100.0f;
	int rs = ui_slider(u, uid("lp.opsl", 0), rect_make(sx0, y, sx1, y + fh), &op, 0, 100, 100, 0);
	int rn = ui_number(u, uid("lp.op", 0), rect_make(body.x1 - pad - num_w, y, body.x1 - pad, y + fh), &op, 0, 100, 0.5f, "%", 0);
	if (rs || rn) layer_set_opacity(s, d->active, op / 100.0f, rs == 2 || rn == 2 || !u->down);
	y += fh + S(u, 6);
	draw_text(&u->fb, rect_make(body.x0 + pad, y, sx0, y + fh), "Fill:", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	float fl = al->fill_opacity * 100.0f;
	rs = ui_slider(u, uid("lp.fillsl", 0), rect_make(sx0, y, sx1, y + fh), &fl, 0, 100, 100, 0);
	rn = ui_number(u, uid("lp.fill", 0), rect_make(body.x1 - pad - num_w, y, body.x1 - pad, y + fh), &fl, 0, 100, 0.5f, "%", 0);
	if (rs || rn) layer_set_fill(s, d->active, fl / 100.0f, rs == 2 || rn == 2 || !u->down);
	ui_disabled_pop(u);
	y += fh + S(u, 8);
	fill_rect(&u->fb, rect_make(body.x0, y - 1, body.x1, y), u->t.separator);
}

/* The footer: fx, Add a mask, the adjustment menu, and clip / group / duplicate / new / delete. */
static void layers_footer(App *a, Rect ft, int footer_h) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	fill_rect(&u->fb, rect_make(ft.x0, ft.y0, ft.x1, ft.y0 + 1), u->t.separator);
	struct { const char *icon, *cmd, *tip; } btns[] = {
		{ "clip-below", "layer.clippingMask", "Clipping Mask" },
		{ "folder-plus", "layer.new.group", "New Group" },
		{ "square-plus", "layer.new", "New Layer (Shift+Ctrl+N)" },
		{ "trash", "layer.delete", "Delete Layer" },
	};
	bool has_grp = true;
	int step = has_grp ? S(u, 27) : S(u, 30);
	int bx = ft.x1 - S(u, 6);
	for (int i = (int)(sizeof btns / sizeof btns[0]) - 1; i >= 0; i--) {
		if (i == 1 && !has_grp) continue;
		Rect br = rect_xywh(bx - S(u, 24), ft.y0 + (footer_h - S(u, 24)) / 2, S(u, 24), S(u, 24));
		bool en = (i == 1) ? (s->doc != NULL) : cmd_enabled(s, btns[i].cmd);
		const char *tip = (i == 1 && s->doc && layer_selected_count(s->doc) > 1) ? "Group Selected Layers" : btns[i].tip;
		ui_tip(u, ui_hover(u, br), uid("lp.foot", i), br, tip);
		if (ui_icon_button(u, uid("lp.foot", i), br, btns[i].icon, false, en)) app_command(a, btns[i].cmd);
		bx -= step;
	}
	int by = ft.y0 + (footer_h - S(u, 24)) / 2;
	Rect adj_r = rect_xywh(bx - S(u, 24), by, S(u, 24), S(u, 24));
	ui_tip(u, ui_hover(u, adj_r), uid("lp.adjbtn", 0), adj_r, "New Adjustment or Fill Layer");
	app_adjustment_menu_button(a, adj_r);
	bx -= step;
	Rect mr = rect_xywh(bx - S(u, 24), by, S(u, 24), S(u, 24));
	ui_tip(u, ui_hover(u, mr), uid("lp.mask", 0), mr, "Add Layer Mask");
	if (ui_icon_button(u, uid("lp.mask", 0), mr, "layer-mask", false, cmd_enabled(s, "layer.mask.revealAll")))
		app_command(a, "layer.mask.revealAll");
	bx -= step;
	Rect fx_r = rect_xywh(bx - S(u, 24), by, S(u, 24), S(u, 24));
	ui_tip(u, ui_hover(u, fx_r), uid("lp.fxbtn", 0), fx_r, "Add Layer Style");
	app_fx_menu_button(a, fx_r);
}

/* One wheel notch, in pixels: the lines Windows' mouse settings ask for (3 by default), a row each. */
static int wheel_step(int rh, int list_h) {
	UINT lines = 3;
	if (!SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0)) lines = 3;
	if (lines == WHEEL_PAGESCROLL) return imax(rh, list_h - rh);
	return imin(imax(1, (int)lines) * rh, imax(rh, list_h - rh));
}

/* Wheel and scroll bar. The bar takes its presses before the rows do; a press beside the thumb
 * brings it under the pointer. Returns the width it takes from the rows, 0 when all of them fit. */
static int layers_scroll(App *a, Rect list, int rh) {
	static int grab; /* pointer to thumb top, while dragging */
	Ui *u = &a->ui;
	int vis = rect_h(list), max_sc = imax(0, g_vis_total - vis);
	if (ui_hover(u, list) && u->wheel != 0) { a->layer_scroll -= (int)lroundf(u->wheel * (float)wheel_step(rh, vis)); u->wheel = 0; }
	a->layer_scroll = iclamp(a->layer_scroll, 0, max_sc);
	if (max_sc == 0 || vis <= 0) return 0;
	uint32_t id = uid("lp.scroll", 0);
	int w = S(u, 12), m = S(u, 3), track = vis - 2 * m;
	int th = imin(track, imax(S(u, 28), (int)((int64_t)vis * track / g_vis_total))), run = imax(1, track - th);
	Rect bar = rect_make(list.x1 - w, list.y0, list.x1, list.y1);
	int ty = list.y0 + m + (int)((int64_t)run * a->layer_scroll / max_sc);
	if (u->pressed && !u->press_consumed && ui_hover(u, bar)) {
		u->active = id;
		u->press_consumed = true;
		grab = u->my >= ty && u->my < ty + th ? u->my - ty : th / 2;
	}
	bool drag = u->active == id && u->down;
	if (drag) {
		int top = iclamp(u->my - grab - (list.y0 + m), 0, run);
		a->layer_scroll = (int)((int64_t)top * max_sc / run);
		ty = list.y0 + m + top;
	}
	Color c = drag || ui_hover(u, bar) ? u->t.text_dim : u->t.text_faint;
	fill_rrect(&u->fb, rect_make(bar.x0 + m, ty, bar.x1 - m, ty + th), (float)(w - 2 * m) * 0.5f, c);
	return w;
}

void gui_panel_layers(App *a, Rect body) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	Document *d = s->doc;
	if (!d) return;
	int pad = S(u, 8), fh = S(u, 24);
	a->layer_filter = 0;
	layers_header(a, body, pad, fh);
	int y = body.y0 + pad + 3 * (fh + S(u, 6)) + S(u, 2);
	int footer_h = S(u, 32);
	Rect list = rect_make(body.x0, y, body.x1, body.y1 - footer_h);
	int rh = S(u, row_height(a, d)), srh = S(u, LAYER_SUBROW_H);
	if (!g_vis_valid ||
		g_vis_doc_id != d->id || g_vis_nlayers != d->nlayers || g_vis_filter != a->layer_filter ||
		g_vis_serial != s->edit_serial ||
		g_vis_rh != rh || g_vis_srh != srh) {
		vis_compute(a, d, rh, srh);
	}
	layers_reveal_active(a, d, rect_h(list), rh, srh);
	if (!g_vis_valid) vis_compute(a, d, rh, srh);
	list.x1 -= layers_scroll(a, list, rh);
	fb_set_clip(&u->fb, list);
	int lo = 0, hi = g_vis_nrows;
	while (lo < hi) {
		int mid = (lo + hi) >> 1;
		if (g_vis_y[mid + 1] <= a->layer_scroll) lo = mid + 1;
		else hi = mid;
	}
	int ry = list.y0 - a->layer_scroll + (lo < g_vis_nrows ? g_vis_y[lo] : g_vis_total);
	for (int r = lo; r < g_vis_nrows && ry <= list.y1; r++) {
		int i = g_vis_rows[r];
		if (i < 0 || i >= d->nlayers) break;
		Rect row = rect_xywh(list.x0, ry, rect_w(list), rh);
		ry += rh;
		if (row.y1 >= list.y0 && row.y0 <= list.y1) draw_layer_row(a, list, row, i, rh);
		ry += app_draw_layer_fx_rows(a, list, list.x0, ry, rect_w(list), i, d->layers[i]);
		ry += app_draw_smart_filter_rows(a, list, list.x0, ry, rect_w(list), i, d->layers[i]);
		/* Photoshop: a hairline under each layer (and its effects) separates the blocks */
		if (ry - 1 >= list.y0 && ry - 1 < list.y1)
			fill_rect(&u->fb, rect_make(list.x0, ry - 1, list.x1, ry), mix_color(u->t.card, u->t.separator, 160));
	}
	layers_drag(a, list, rh, srh);
	if (!u->down) a->fx_drag_src = -1;
	fb_reset_clip(&u->fb);
	layers_footer(a, rect_make(body.x0, body.y1 - footer_h, body.x1, body.y1), footer_h);
}
