#define PC_MEM_TAG MEM_DOC
#include "engine.h"
#include "engine_smart.h"
#include "engine_fx_later.h"
#include "engine_move_commit.h"
#include "engine_defer.h"
#include "raster_defer.h"
#include "doc_recipe.h"
#include "ops_vector.h"
#include "io.h"
#include <stdio.h>
#include <wchar.h>
#include "plat.h"
#include "trace/trace.h"

static inline void status(Session *s, const char *fmt, const char *arg) { session_status(s, fmt, arg); }
void engine_mask_drop(Layer *l);
#define edit_begin session_edit_begin
#define edit_end session_edit_end
#define can_edit_pixels session_can_edit_pixels
static inline bool can_edit_pixels_ex(Session *s, const char *tool, bool new_ok) {
	return new_ok ? session_can_edit_pixels(s, tool) : session_can_edit_existing_pixels(s, tool);
}

/* ---------------- commands ---------------- */

static bool has_doc(Session *s) { return s->doc != NULL && !s->dragging; }
static bool has_sel(Session *s) { return has_doc(s) && s->doc->has_selection; }
static bool can_undo(Session *s) { return has_doc(s) && s->hist_pos > 0; }
static bool can_redo(Session *s) { return has_doc(s) && s->hist_pos < s->nhist - 1; }
static bool layer_editable(Session *s) {
	if (!has_doc(s)) return false;
	const Layer *l = doc_active(s->doc);
	if (!l || !l->visible || !doc_layer_ancestors_visible(s->doc, s->doc->active)) return false;
	return doc_layer_can(s->doc, s->doc->active, LOCK_ACT_PAINT, session_paints_mask(s, l)) || session_can_auto_rasterize(s);
}
static bool not_bottom(Session *s) { return has_doc(s) && s->doc->active > 0 && doc_layer_can(s->doc, s->doc->active, LOCK_ACT_DELETE, false); }
static bool not_top(Session *s) { return has_doc(s) && s->doc->active < s->doc->nlayers - 1 && doc_layer_can(s->doc, s->doc->active, LOCK_ACT_DELETE, false); }
static bool many_layers(Session *s) { return has_doc(s) && s->doc->nlayers > 1 && doc_layer_can(s->doc, s->doc->active, LOCK_ACT_STYLE, false); }
static bool active_is_bg(Session *s) { return has_doc(s) && doc_active(s->doc)->is_background; }

static void c_new(Session *s) { if (s->sv.new_document_dialog) s->sv.new_document_dialog(s->sv.app); }
static void c_open(Session *s) {
	wchar_t p[520];
	if (s->sv.pick_open_path && s->sv.pick_open_path(s->sv.app, p, 520)) session_open_path(s, p);
}
static void c_save_as(Session *s) {
	wchar_t p[520];
	char name[260];
	snprintf(name, sizeof name, "%s", s->doc->name);
	char *dot = strrchr(name, '.');
	if (dot) *dot = 0;
	if (s->sv.pick_save_path && s->sv.pick_save_path(s->sv.app, p, 520, name, false)) session_save_start(s, p, false);
}
static void c_save(Session *s) {
	wchar_t p[520] = L"";
	const wchar_t *to = session_save_target(s);
	if (!to) { c_save_as(s); return; }
	plat_wfmt(p, 520, L"%s", to);
	session_save_start(s, p, false);
}
static void c_export(Session *s) {
	wchar_t p[520];
	char name[260];
	snprintf(name, sizeof name, "%s", s->doc->name);
	char *dot = strrchr(name, '.');
	if (dot) *dot = 0;
	if (s->sv.pick_save_path && s->sv.pick_save_path(s->sv.app, p, 520, name, true)) session_save_start(s, p, false);
}
/* File > Save a Copy: writes the file and keeps the document's own path, name and dirty flag. */
static void c_save_a_copy(Session *s) {
	wchar_t p[520];
	char name[260];
	snprintf(name, sizeof name, "%s", s->doc->name);
	char *dot = strrchr(name, '.');
	if (dot) *dot = 0;
	if (!s->sv.pick_save_path || !s->sv.pick_save_path(s->sv.app, p, 520, name, false)) return;
	session_save_start(s, p, true);
}

/* File > Revert: reads the file again, so the edits are gone (the shell asks first). */
static void c_revert(Session *s) {
	if (!s->doc->path[0] || !io_is_native(s->doc->path)) { status(s, "%s", "Revert needs a document saved to a file"); return; }
	if (!session_open_path(s, s->doc->path)) status(s, "%s", "Could not reopen the file");
}

/* Type > Update All Text Layers: rebuilds every text layer's pixels from its runs. */
static void c_update_all_text(Session *s) {
	int n = 0;
	for (int i = 0; i < s->doc->nlayers; i++) {
		Layer *l = doc_layer_mut(s->doc, i);
		if (l->kind == LAYER_TEXT && l->text) { layer_text_rebuild(s, l); n++; }
	}
	if (!n) { status(s, "%s", "No text layers to update"); return; }
	session_invalidate(s, doc_bounds(s->doc));
	session_refresh_layer_fx(s, doc_active_mut(s->doc));
	history_push(s, "Update All Text Layers");
}

static void c_type_paragraph(Session *s) { text_set_box(s, true); }
static void c_type_point(Session *s) { text_set_box(s, false); }
static void c_type_vertical(Session *s) { text_set_orientation(s, true); }
static void c_type_horizontal(Session *s) { text_set_orientation(s, false); }
static void c_type_work_path(Session *s) { text_to_work_path(s); }
static void c_type_to_shape(Session *s) { text_to_shape(s); }

static void c_close(Session *s) { session_close_document(s); }
static void c_undo(Session *s) { history_undo(s); }
static void c_redo(Session *s) { history_redo(s); }

static void fill_with(Session *s, const float rgba[4]) {
	Layer stand, *t = edit_begin(s, &stand);
	Rect r = op_fill(s->doc, t, rgba, BLEND_NORMAL, 1.0f, false);
	edit_end(s, t);
	session_invalidate(s, r);
	session_refresh_layer_fx(s, doc_active_mut(s->doc));
	history_push(s, "Fill");
}
static void c_fill_fg(Session *s) { fill_with(s, s->fg); }
static void c_fill_bg(Session *s) { fill_with(s, s->bg); }
static void c_clear(Session *s) {
	Layer stand, *t = edit_begin(s, &stand);
	Rect r = op_clear(s->doc, t, s->bg);
	edit_end(s, t);
	session_invalidate(s, r);
	session_refresh_layer_fx(s, doc_active_mut(s->doc));
	history_push(s, "Clear");
}

static void c_sel_all(Session *s) { sel_all(s->doc); s->sel_changed = true; history_push(s, "Select All"); }
static void c_deselect(Session *s) { sel_none(s->doc); s->sel_changed = true; history_push(s, "Deselect"); }
static void c_inverse(Session *s) { sel_invert(s->doc); s->sel_changed = true; history_push(s, "Select Inverse"); }

static void c_layer_new(Session *s) {
	Document *d = s->doc;
	Layer l;
	char name[96];
	doc_unique_layer_name(d, "Layer", name, sizeof name);
	layer_init(&l, d, name);
	d->active = doc_insert_above_active(d, &l);
	cache_invalidate(&s->cache, rect_make(0, 0, 0, 0));
	history_push(s, "New Layer");
}
static void c_layer_dup(Session *s) {
	Document *d = s->doc;
	if (layer_selected_count(d) > 1) {
		layer_duplicate_selected(s);
		return;
	}
	const Layer *src = doc_active(d);
	if (!src) return;
	if (src->kind == LAYER_GROUP) {
		layer_group_duplicate(s, d->active);
		return;
	}
	Layer l;
	layer_clone(&l, src);
	l.id = next_id();
	l.is_background = false;
	memset(&l.locks, 0, sizeof l.locks);
	snprintf(l.name, sizeof l.name, "%.85s copy", src->name);
	d->active = doc_insert_above_active(d, &l);
	session_invalidate_layer(s, &l);
	session_refresh_ancestor_group_fx(s, d->layers[d->active]->parent_id);
	history_push(s, "Duplicate Layer");
}
static void c_layer_delete(Session *s) {
	Document *d = s->doc;
	if (d->nlayers <= 1) return;
	if (layer_selected_count(d) > 1) { layer_delete_selected(s); return; }
	const Layer *act = doc_active(d);
	if (!act || !doc_layer_can(d, d->active, LOCK_ACT_DELETE, false)) {
		session_lock_warn(s, "Layer is locked: it cannot be deleted");
		return;
	}
	if (act->kind == LAYER_GROUP) {
		layer_group_delete(s, d->active);
		return;
	}
	uint64_t pid = act->parent_id;
	session_invalidate_layer(s, act);
	for (int k = d->active + 1; k < d->nlayers && d->layers[k]->clipped; k++)
		session_invalidate_layer(s, d->layers[k]);
	doc_remove_layer(d, d->active);
	session_refresh_ancestor_group_fx(s, pid);
	history_push(s, "Delete Layer");
}
static void c_layer_up(Session *s) { layer_reorder(s, s->doc->active, s->doc->active + 1); }
static void c_layer_down(Session *s) {
	Document *d = s->doc;
	int from = d->active;
	int target = (d->layers[from]->kind == LAYER_GROUP) ? doc_group_span(d, from) - 1 : from - 1;
	if (target < 0 || d->layers[target]->is_background) return;
	layer_reorder(s, from, target);
}
static void c_layer_clip(Session *s) {
	Document *d = s->doc;
	if (d->active == 0 || d->layers[d->active]->is_background) return;
	if (!doc_layer_can(d, d->active, LOCK_ACT_STYLE, false)) {
		session_lock_warn(s, "Layer is locked: cannot change clipping mask");
		return;
	}
	Layer *l = doc_active_mut(d);
	l->clipped = !l->clipped;
	session_invalidate_layer(s, l);
	session_refresh_ancestor_group_fx(s, l->parent_id);
	history_push(s, l->clipped ? "Create Clipping Mask" : "Release Clipping Mask");
}
static void c_from_bg(Session *s) {
	/* The same conversion the Layers panel's unlock takes. A Background has no alpha channel, and
	 * a layer that keeps that format can never hold a transparent pixel. */
	layer_unlock_all(s, s->doc->active);
}

/* Composite the active layer into the one below (Merge Down). */
static void c_merge_down(Session *s) {
	Document *d = s->doc;
	int i = d->active;
	if (i >= 0 && i < d->nlayers && d->layers[i]->kind == LAYER_GROUP) {
		layer_merge_group(s, i);
		return;
	}
	if (i <= 0) return;
	session_fx_settle_range(s, i - 1, i); /* only the two layers being merged */
	const Layer *up = d->layers[i];
	const Layer *lo_c = d->layers[i - 1];
	if (!doc_layer_can(d, i, LOCK_ACT_DELETE, false) || !doc_layer_can(d, i - 1, LOCK_ACT_PAINT, false)) {
		snprintf(s->status, sizeof s->status, "Layer or lower layer is locked or not raster");
		return;
	}
	Layer *lo = doc_layer_mut(d, i - 1);
	engine_bake_offset(d, lo); /* the composite is written in document coordinates */
	if (up->visible) {
		Rect r = (up->kind == LAYER_ADJUSTMENT || up->kind == LAYER_FILL) ? doc_bounds(d) : rect_isect(layer_tile_bounds(up), doc_bounds(d));
		if (lo->has_mask) r = rect_isect(rect_union(r, layer_tile_bounds(lo)), doc_bounds(d));
		if (!rect_is_empty(r)) {
			/* a two-layer document with the lower layer as is, to reuse the compositor */
			Document *two = doc_clone(d);
			doc_keep_layers(two, i - 1, i);
			Layer *p0 = doc_layer_mut(two, 0);
			doc_layer_meta_mut(two, 1)->parent_id = 0;
			p0->parent_id = 0;
			p0->blend = BLEND_NORMAL; p0->opacity = 1; p0->fill_opacity = 1; p0->clipped = false; p0->visible = true;
			layer_fx_drop(p0);
			engine_defer_composite(two, &lo->pixels, r, false, true);
			if (lo->has_mask) engine_mask_drop(lo); /* the composite already has both masks */
			session_invalidate(s, r);
			session_refresh_layer_fx(s, lo);
		} else {
			cache_invalidate(&s->cache, rect_make(0, 0, 0, 0));
		}
	} else {
		cache_invalidate(&s->cache, rect_make(0, 0, 0, 0));
	}
	uint64_t pid = lo_c->parent_id, left = up->parent_id;
	for (int k = i + 1; k < d->nlayers && d->layers[k]->clipped; k++)
		session_invalidate_layer(s, d->layers[k]);
	doc_remove_layer(d, i); d->active = i - 1;
	session_refresh_ancestor_group_fx(s, pid);
	if (left != pid) session_refresh_ancestor_group_fx(s, left); /* the group it was in no longer shows it */
	history_push(s, "Merge Down");
}

static void c_flatten(Session *s) {
	session_fx_settle_visible(s);
	Document *d = s->doc;
	Rect db = doc_bounds(d);
	Layer bg;
	layer_init(&bg, d, "Background");
	bg.is_background = true;
	bg.locks.position = bg.locks.transparent = true;
	uint8_t *same = engine_opaque_tiles(d); /* white behind them changes nothing: the canvas already shows the result */
	engine_defer_composite(doc_clone(d), &bg.pixels, db, true, true);
	while (d->nlayers) doc_remove_layer(d, d->nlayers - 1);
	doc_insert_layer(d, 0, &bg);
	d->active = 0;
	int tw = tile_of(d->w - 1) + 1, nt = tw * (tile_of(d->h - 1) + 1);
	cache_invalidate(&s->cache, rect_make(0, 0, 0, 0));
	for (int i = 0; i < nt; i++) if (!same[i]) session_invalidate(s, rect_isect(tile_rect(i % tw, i / tw), db));
	xfree(same);
	history_push(s, "Flatten Image");
}

typedef struct { int kind; } AdjCtx;

static void adjust_rect(Surface *sf, const Surface *sel_sf, Rect r, int kind) {
	if (rect_is_empty(r)) return;
	size_t n = (size_t)rect_w(r) * rect_h(r);
	float *buf = xmalloc(n * 4 * sizeof(float));
	float *sel = sel_sf ? xmalloc(n * sizeof(float)) : NULL;
	surface_read_rgba_region(sf, r, buf);
	if (sel_sf) surface_read_mask_region(sel_sf, r, sel);
	for (size_t i = 0; i < n; i++) {
		float *p = buf + i * 4, o[3];
		if (kind == 0) { o[0] = 1 - p[0]; o[1] = 1 - p[1]; o[2] = 1 - p[2]; }
		else { float g = 0.299f * p[0] + 0.587f * p[1] + 0.114f * p[2]; o[0] = o[1] = o[2] = g; }
		float c = sel ? sel[i] : 1.0f;
		for (int k = 0; k < 3; k++) p[k] += (o[k] - p[k]) * c;
	}
	surface_write_rgba_region(sf, r, buf);
	xfree(buf);
	xfree(sel);
}

typedef struct { int kind; bool has_sel; Surface sel; } AdjustOp;
static void adjust_op(Surface *dst, const Surface *src, Rect r, const void *vp) { const AdjustOp *a = vp; (void)src; adjust_rect(dst, a->has_sel ? &a->sel : NULL, r, a->kind); }
static void adjust_op_free(void *vp) { AdjustOp *a = vp; if (a->has_sel) surface_free(&a->sel); }

static void adjust_layer(Session *s, int kind, const char *label) {
	Document *d = s->doc;
	Layer stand, *l = edit_begin(s, &stand);
	/* a mask has no tiles where it is untouched white, so on a mask the whole canvas counts */
	Rect extent = l == &stand ? doc_bounds(d) : surface_tile_bounds(&l->pixels);
	Rect r = d->has_selection ? rect_isect(sel_bounds(d), doc_bounds(d)) : rect_isect(extent, doc_bounds(d));
	if (rect_is_empty(r)) { edit_end(s, l); return; }
	AdjustOp a = { kind, d->has_selection, { 0 } };
	if (a.has_sel) surface_clone(&a.sel, &d->selection);
	bool clear = l != &stand && l->pixels.def[3] == 0.0f; /* nothing to change where the layer has no tile */
	LayerRecipe *draft = l != &stand && !a.has_sel ? layer_recipe_draft(l) : NULL;
	surface_defer_op(&l->pixels, r, &(DeferOp){ .fn = adjust_op, .sampled = true, .params = &a, .psize = sizeof a, .free_params = adjust_op_free,
		.all_tiles = !clear, .pointwise = !a.has_sel, .cheap = true });
	layer_recipe_note(l, draft, &(RecipeNode){ .kind = kind == 0 ? RECIPE_INVERT : RECIPE_ADJUST, .area = r, .adj = adjust_default(ADJ_DESATURATE) });
	edit_end(s, l);
	if (clear && !a.has_sel) session_invalidate_layer(s, doc_active(d)); else session_invalidate(s, r);
	defer_fill(session_paints_mask(s, doc_active(d)) ? &doc_active(d)->mask : &doc_active(d)->pixels);
	session_refresh_layer_fx(s, doc_active_mut(d));
	history_push(s, label);
}
static void c_invert(Session *s) { adjust_layer(s, 0, "Invert"); }
static void c_desaturate(Session *s) { adjust_layer(s, 1, "Desaturate"); }

static PixMap flip_map(Rect db, bool horizontal) {
	return horizontal ? (PixMap){ -1, 0, db.x0 + db.x1 - 1, 0, 1, 0 } : (PixMap){ 1, 0, 0, 0, -1, db.y0 + db.y1 - 1 };
}

static void flip_surface(Surface *sf, Rect db, bool horizontal) {
	surface_defer_map(sf, flip_map(db, horizontal), &db);
	defer_fill(sf);
}

static void c_flip(Session *s, bool horizontal) {
	Document *d = s->doc;
	Rect db = doc_bounds(d);
	engine_bake_all_offsets(d); /* flip_surface mirrors stored pixels: a kept Move offset first */
	Homography fh = horizontal
		? (Homography){{ -1.0, 0.0, (double)d->w, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0 }}
		: (Homography){{ 1.0, 0.0, 0.0, 0.0, -1.0, (double)d->h, 0.0, 0.0, 1.0 }};
	for (int i = 0; i < d->nlayers; i++) {
		if (d->layers[i]->kind == LAYER_RASTER && layer_is_pending(d->layers[i]) &&
			layer_lazy_map(doc_layer_meta_mut(d, i), flip_map(db, horizontal), &db)) continue;
		const Layer *ro = d->layers[i];
		if (layer_is_pending(ro)) layer_ensure_loaded((Layer *)ro);
		bool has_px = ro->kind == LAYER_RASTER && ro->pixels.count > 0;
		bool has_smart = ro->kind == LAYER_SMART && ro->smart;
		bool has_text = ro->kind == LAYER_TEXT && ro->text;
		bool has_shape = ro->kind == LAYER_SHAPE && ro->shape;
		if (!has_px && !has_smart && !has_text && !has_shape && !ro->has_mask) continue;
		Layer *l = doc_layer_mut(d, i);
		if (has_px) flip_surface(&l->pixels, db, horizontal);
		else if (has_smart) {
			SmartData *sd = layer_smart_mut(l);
			for (int k = 0; k < 4; k++) {
				if (horizontal) sd->quad[k][0] = (double)d->w - sd->quad[k][0];
				else sd->quad[k][1] = (double)d->h - sd->quad[k][1];
			}
			if (sd->has_filter_mask) flip_surface(&sd->filter_mask, db, horizontal);
			smart_rebuild_layer(d, l);
		} else if (has_text) {
			text_apply_homography(layer_text_mut(l), &fh);
			layer_text_rebuild(s, l);
		} else if (has_shape) {
			shape_transform(layer_shape_mut(l), &fh, false);
			layer_shape_rebuild(d, l);
		}
		if (l->has_mask) flip_surface(&l->mask, db, horizontal); /* the mask follows its layer */
	}
	sel_none(d);
	session_invalidate(s, db);
	session_fx_carry_map(s, flip_map(db, horizontal), &db);
	session_refresh_all_fx(s);
	history_push(s, horizontal ? "Flip Canvas Horizontal" : "Flip Canvas Vertical");
}
static bool active_has_fx(Session *s) { const Layer *l = has_doc(s) ? doc_active(s->doc) : NULL; return l && l->fx && l->fx->n > 0 && doc_layer_can(s->doc, s->doc->active, LOCK_ACT_STYLE, false); }
static void c_fx_clear(Session *s) { if (s->doc) layer_fx_clear(s, s->doc->active); }
static bool active_has_mask(Session *s) { return has_doc(s) && doc_active(s->doc)->has_mask && doc_layer_can(s->doc, s->doc->active, LOCK_ACT_STYLE, false); }
/* Photoshop: the Background takes no mask, and a layer has one layer mask at most. */
static bool can_add_mask(Session *s) {
	if (!has_doc(s)) return false;
	const Layer *l = doc_active(s->doc);
	return !l->has_mask && !l->is_background && doc_layer_can(s->doc, s->doc->active, LOCK_ACT_STYLE, false);
}
/* Apply bakes the mask into pixels; an adjustment layer has none to bake into. */
static bool can_apply_mask(Session *s) { return active_has_mask(s) && doc_layer_can(s->doc, s->doc->active, LOCK_ACT_PAINT, false); }
static void c_mask_reveal(Session *s) { layer_add_mask(s, false); }
static void c_mask_hide(Session *s) { layer_add_mask(s, true); }
static void c_mask_delete(Session *s) { layer_delete_mask(s); }
static void c_mask_apply(Session *s) { layer_apply_mask(s); }
static void c_mask_toggle(Session *s) { layer_toggle_mask(s); }

static void c_adj_levels(Session *s) { layer_new_adjustment(s, ADJ_LEVELS); }
static void c_adj_curves(Session *s) { layer_new_adjustment(s, ADJ_CURVES); }
static void c_adj_photo_filter(Session *s) { layer_new_adjustment(s, ADJ_PHOTO_FILTER); }
static void c_adj_channel_mixer(Session *s) { layer_new_adjustment(s, ADJ_CHANNEL_MIXER); }
static void c_adj_selective_color(Session *s) { layer_new_adjustment(s, ADJ_SELECTIVE_COLOR); }

/* Gradient Map starts from the current foreground and background colours, as Photoshop's does, so
 * the layer is built here rather than by layer_new_adjustment: one history entry, the colours in
 * it. */
static void c_adj_gradient_map(Session *s) {
	Document *d = s->doc;
	if (!d) return;
	Layer l;
	layer_init(&l, d, adjust_name(ADJ_GRADIENT_MAP));
	l.kind = LAYER_ADJUSTMENT;
	l.adjust = adjust_default(ADJ_GRADIENT_MAP);
	memcpy(l.adjust.grad_stop[0], s->fg, 3 * sizeof(float));
	memcpy(l.adjust.grad_stop[1], s->bg, 3 * sizeof(float));
	d->active = doc_insert_above_active(d, &l);
	session_invalidate(s, doc_bounds(d));
	history_push(s, "New Adjustment Layer");
}
static void c_adj_bright_contrast(Session *s) { layer_new_adjustment(s, ADJ_BRIGHTNESS_CONTRAST); }
static void c_adj_hue_sat(Session *s) { layer_new_adjustment(s, ADJ_HUE_SATURATION); }
static void c_adj_invert(Session *s) { layer_new_adjustment(s, ADJ_INVERT); }
static void c_adj_desaturate(Session *s) { layer_new_adjustment(s, ADJ_DESATURATE); }
static void c_adj_exposure(Session *s) { layer_new_adjustment(s, ADJ_EXPOSURE); }
static void c_adj_vibrance(Session *s) { layer_new_adjustment(s, ADJ_VIBRANCE); }
static void c_adj_color_balance(Session *s) { layer_new_adjustment(s, ADJ_COLOR_BALANCE); }
static void c_adj_black_white(Session *s) { layer_new_adjustment(s, ADJ_BLACK_WHITE); }
static void c_adj_posterize(Session *s) { layer_new_adjustment(s, ADJ_POSTERIZE); }
static void c_adj_threshold(Session *s) { layer_new_adjustment(s, ADJ_THRESHOLD); }
static void c_flip_h(Session *s) { c_flip(s, true); }
static void c_flip_v(Session *s) { c_flip(s, false); }
static void c_swap(Session *s) { swap_colors(s); }
static void c_default_colors(Session *s) { default_colors(s); }
static bool always(Session *s) { (void)s; return true; }

const Command COMMANDS[] = {
	{ "file.new", "New...", "Ctrl+N", c_new, always },
	{ "file.open", "Open...", "Ctrl+O", c_open, always },
	{ "file.close", "Close", "Ctrl+W", c_close, has_doc },
	{ "file.closeAll", "Close All", "Ctrl+Alt+W", c_close, has_doc },
	{ "file.saveACopy", "Save a Copy...", "Ctrl+Alt+S", c_save_a_copy, has_doc },
	{ "file.revert", "Revert", "F12", c_revert, has_doc },
	{ "file.save", "Save", "Ctrl+S", c_save, has_doc },
	{ "file.saveAs", "Save As...", "Shift+Ctrl+S", c_save_as, has_doc },
	{ "file.export", "Export As PNG/JPEG...", "Alt+Shift+Ctrl+W", c_export, has_doc },
	{ "edit.undo", "Undo", "Ctrl+Z", c_undo, can_undo },
	{ "edit.redo", "Redo", "Shift+Ctrl+Z", c_redo, can_redo },
	{ "edit.cut", "Cut", "Ctrl+X", cmd_cut, cmd_can_cut },
	{ "edit.copy", "Copy", "Ctrl+C", cmd_copy, cmd_can_copy },
	{ "edit.copyMerged", "Copy Merged", "Shift+Ctrl+C", cmd_copy_merged, cmd_can_copy },
	{ "edit.paste", "Paste", "Ctrl+V", cmd_paste, cmd_can_paste },
	{ "edit.pasteInPlace", "Paste in Place", "Shift+Ctrl+V", cmd_paste_in_place, cmd_can_paste },
	{ "edit.fillForeground", "Fill with Foreground", "Alt+Backspace", c_fill_fg, layer_editable },
	{ "edit.fillBackground", "Fill with Background", "Ctrl+Backspace", c_fill_bg, layer_editable },
	{ "edit.clear", "Clear", "Delete", c_clear, layer_editable },
	{ "image.adjustments.invert", "Invert", "Ctrl+I", c_invert, layer_editable },
	{ "image.adjustments.desaturate", "Desaturate", "Shift+Ctrl+U", c_desaturate, layer_editable },
	{ "image.flipCanvasHorizontal", "Flip Canvas Horizontal", "", c_flip_h, has_doc },
	{ "image.flipCanvasVertical", "Flip Canvas Vertical", "", c_flip_v, has_doc },
	{ "layer.new", "New Layer", "Shift+Ctrl+N", c_layer_new, has_doc },
	{ "type.updateAllTextLayers", "Update All Text Layers", "", c_update_all_text, has_doc },
	{ "type.convertToParagraphText", "Convert to Paragraph Text", "", c_type_paragraph, has_doc },
	{ "type.convertToPointText", "Convert to Point Text", "", c_type_point, has_doc },
	{ "type.orientation.vertical", "Vertical", "", c_type_vertical, has_doc },
	{ "type.orientation.horizontal", "Horizontal", "", c_type_horizontal, has_doc },
	{ "type.createWorkPath", "Create Work Path", "", c_type_work_path, has_doc },
	{ "type.convertToShape", "Convert to Shape", "", c_type_to_shape, has_doc },
	{ "layer.duplicate", "Duplicate Layer", "Ctrl+J", c_layer_dup, has_doc },
	{ "layer.delete", "Delete Layer", "", c_layer_delete, many_layers },
	{ "layer.fromBackground", "Layer from Background", "", c_from_bg, active_is_bg },
	{ "layer.clippingMask", "Create/Release Clipping Mask", "Alt+Ctrl+G", c_layer_clip, not_bottom },
	{ "layer.bringForward", "Bring Forward", "Ctrl+]", c_layer_up, not_top },
	{ "layer.sendBackward", "Send Backward", "Ctrl+[", c_layer_down, not_bottom },
	{ "layer.mergeDown", "Merge Down", "Ctrl+E", c_merge_down, not_bottom },
	{ "layer.flatten", "Flatten Image", "", c_flatten, has_doc },
	{ "layer.adjustment.levels", "New Adjustment Layer: Levels", "", c_adj_levels, has_doc },
	{ "layer.adjustment.curves", "New Adjustment Layer: Curves", "", c_adj_curves, has_doc },
	{ "layer.adjustment.photoFilter", "New Adjustment Layer: Photo Filter", "", c_adj_photo_filter, has_doc },
	{ "layer.adjustment.channelMixer", "New Adjustment Layer: Channel Mixer", "", c_adj_channel_mixer, has_doc },
	{ "layer.adjustment.selectiveColor", "New Adjustment Layer: Selective Color", "", c_adj_selective_color, has_doc },
	{ "layer.adjustment.gradientMap", "New Adjustment Layer: Gradient Map", "", c_adj_gradient_map, has_doc },
	{ "layer.adjustment.brightnessContrast", "New Adjustment Layer: Brightness/Contrast", "", c_adj_bright_contrast, has_doc },
	{ "layer.adjustment.hueSaturation", "New Adjustment Layer: Hue/Saturation", "", c_adj_hue_sat, has_doc },
	{ "layer.adjustment.invert", "New Adjustment Layer: Invert", "", c_adj_invert, has_doc },
	{ "layer.adjustment.desaturate", "New Adjustment Layer: Desaturate", "", c_adj_desaturate, has_doc },
	{ "layer.adjustment.exposure", "New Adjustment Layer: Exposure", "", c_adj_exposure, has_doc },
	{ "layer.adjustment.vibrance", "New Adjustment Layer: Vibrance", "", c_adj_vibrance, has_doc },
	{ "layer.adjustment.colorBalance", "New Adjustment Layer: Color Balance", "", c_adj_color_balance, has_doc },
	{ "layer.adjustment.blackWhite", "New Adjustment Layer: Black & White", "", c_adj_black_white, has_doc },
	{ "layer.adjustment.posterize", "New Adjustment Layer: Posterize", "", c_adj_posterize, has_doc },
	{ "layer.adjustment.threshold", "New Adjustment Layer: Threshold", "", c_adj_threshold, has_doc },
	{ "layer.mask.revealAll", "Layer Mask: Reveal All", "", c_mask_reveal, can_add_mask },
	{ "layer.mask.hideAll", "Layer Mask: Hide All", "", c_mask_hide, can_add_mask },
	{ "layer.mask.delete", "Delete Layer Mask", "", c_mask_delete, active_has_mask },
	{ "layer.mask.apply", "Apply Layer Mask", "", c_mask_apply, can_apply_mask },
	{ "layer.mask.toggle", "Disable/Enable Layer Mask", "", c_mask_toggle, active_has_mask },
	{ "layer.style.clear", "Clear Layer Style", "", c_fx_clear, active_has_fx },
	{ "select.all", "All", "Ctrl+A", c_sel_all, has_doc },
	{ "select.deselect", "Deselect", "Ctrl+D", c_deselect, has_sel },
	{ "select.inverse", "Inverse", "Shift+Ctrl+I", c_inverse, has_doc },
	{ "color.swap", "Switch Foreground and Background Colors", "X", c_swap, always },
	{ "color.default", "Default Foreground and Background Colors", "D", c_default_colors, always },
};
const int COMMAND_COUNT = sizeof COMMANDS / sizeof COMMANDS[0];

extern const Command F1_COMMANDS[];
extern const int F1_COMMAND_COUNT;

const Command *cmd_find(const char *id) {
	for (int i = 0; i < COMMAND_COUNT; i++) if (strcmp(COMMANDS[i].id, id) == 0) return &COMMANDS[i];
	for (int i = 0; i < EXTRA_COMMAND_COUNT; i++) if (strcmp(EXTRA_COMMANDS[i].id, id) == 0) return &EXTRA_COMMANDS[i];
	for (int i = 0; i < F1_COMMAND_COUNT; i++) if (strcmp(F1_COMMANDS[i].id, id) == 0) return &F1_COMMANDS[i];
	return NULL;
}

bool cmd_enabled(Session *s, const char *id) {
	const Command *c = cmd_find(id);
	return c && (!c->enabled || c->enabled(s));
}

bool cmd_run(Session *s, const char *id) {
	cache_async_wait(&s->cache);
	if (id && strcmp(id, "edit.undo") != 0 && strcmp(id, "edit.redo") != 0) engine_xf_bake_wait(s);
	const Command *c = cmd_find(id);
	if (!c || (c->enabled && !c->enabled(s))) return false;
	if (s->dragging && s->drag_tool == TOOL_MOVE) return false; /* the moving layer is shown shifted until release */
	static ZoneSite sites[512];
	int idx = (c >= COMMANDS && c < COMMANDS + COMMAND_COUNT)
		? (int)(c - COMMANDS)
		: (c >= EXTRA_COMMANDS && c < EXTRA_COMMANDS + EXTRA_COMMAND_COUNT)
			? COMMAND_COUNT + (int)(c - EXTRA_COMMANDS)
			: COMMAND_COUNT + EXTRA_COMMAND_COUNT + (int)(c - F1_COMMANDS);
	ZoneSite *site = idx < 512 ? &sites[idx] : NULL;
	if (site && !site->name) { site->name = c->id; site->cat = CAT_CPU; }
	uint64_t t0 = site ? trace_zone_begin(site) : 0;
	if (c->enabled == layer_editable) session_auto_rasterize(s); /* Fill, Clear, Invert... on a Smart Object */
	c->run(s);
	session_auto_raster_settle(s, false); /* a command that refused takes the rasterize back */
	if (site) trace_zone_end(site, t0);
	trace_mark("command", CAT_UI, c->id);
	PC_COUNT(C_COMMANDS, 1);
	return true;
}

