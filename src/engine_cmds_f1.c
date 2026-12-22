/* F1: Quick wins on the existing engine — Layer Mask, Arrange, Align/Distribute,
 * Merge/Flatten, Auto Tone/Contrast/Color, Image > Adjustments, Scripts, Select. */
#define PC_MEM_TAG MEM_DOC
#include "engine.h"
#include "engine_defer.h"
#include "ops_recipe.h"
#include "adjust.h"
#include "ops.h"
#include "ops_vector.h"
#include "raster.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static bool f1_has_doc(Session *s) { return s && s->doc != NULL; }
static bool f1_has_sel(Session *s) { return s && s->doc && s->doc->has_selection; }
static bool f1_has_mask(Session *s) {
	const Layer *l = f1_has_doc(s) ? doc_active(s->doc) : NULL;
	return l && l->has_mask;
}
static bool f1_can_edit(Session *s) {
	return f1_has_doc(s) && doc_layer_can(s->doc, s->doc->active, LOCK_ACT_PAINT, false);
}

/* ---- Layer Mask submenu ---- */
static void c_lm_reveal_all(Session *s) { layer_add_mask(s, false); }
static void c_lm_hide_all(Session *s) { layer_add_mask(s, true); }

static void init_layer_mask_single_undo(Session *s, Layer *l, bool fill_black) {
	l->has_mask = true;
	l->mask_enabled = true;
	float def[1] = { fill_black ? 0.0f : 1.0f };
	surface_free(&l->mask);
	surface_init(&l->mask, pf_make(MODE_GRAYSCALE, SAMPLE_U8, false), def);
	s->mask_edit = true;
}

/* The active layer when it can take a new mask, its pending move baked in: the mask is written in
 * document coordinates. */
static Layer *new_mask_target(Session *s) {
	const Layer *a = doc_active(s->doc);
	if (!a || a->has_mask || !doc_layer_can(s->doc, s->doc->active, LOCK_ACT_STYLE, false)) return NULL;
	Layer *l = doc_active_mut(s->doc);
	engine_bake_offset(s->doc, l);
	return l;
}

static void c_lm_reveal_sel(Session *s) {
	if (!f1_has_sel(s)) { layer_add_mask(s, false); return; }
	Layer *l = new_mask_target(s);
	if (!l) return;
	init_layer_mask_single_undo(s, l, true);
	engine_mask_from(&l->mask, &s->doc->selection, sel_bounds(s->doc), MASK_FROM_GRAY);
	session_refresh_layer_fx(s, l);
	session_invalidate_layer(s, l);
	history_push(s, "Reveal Selection");
}

static void c_lm_hide_sel(Session *s) {
	if (!f1_has_sel(s)) { layer_add_mask(s, true); return; }
	Layer *l = new_mask_target(s);
	if (!l) return;
	init_layer_mask_single_undo(s, l, false);
	engine_mask_from(&l->mask, &s->doc->selection, sel_bounds(s->doc), MASK_FROM_GRAY_INVERTED);
	session_refresh_layer_fx(s, l);
	session_invalidate_layer(s, l);
	history_push(s, "Hide Selection");
}

static void c_lm_from_trans(Session *s) {
	if (!f1_has_doc(s)) return;
	Layer *l = new_mask_target(s);
	if (!l) return;
	Rect b = surface_content_bounds(&l->pixels);
	init_layer_mask_single_undo(s, l, true);
	engine_mask_from(&l->mask, &l->pixels, b, MASK_FROM_ALPHA);
	session_refresh_layer_fx(s, l);
	session_invalidate_layer(s, l);
	history_push(s, "Mask From Transparency");
}

static void c_lm_delete(Session *s) { layer_delete_mask(s); }
static void c_lm_apply(Session *s) { layer_apply_mask(s); }
static void c_lm_enabled(Session *s) { layer_toggle_mask(s); }

/* ---- Arrange ---- */
static void c_arr_front(Session *s) { if (f1_has_doc(s)) layer_reorder(s, s->doc->active, s->doc->nlayers - 1); }
static void c_arr_fwd(Session *s) { if (f1_has_doc(s) && s->doc->active + 1 < s->doc->nlayers) layer_reorder(s, s->doc->active, s->doc->active + 1); }
static void c_arr_back1(Session *s) { if (f1_has_doc(s) && s->doc->active > 0) layer_reorder(s, s->doc->active, s->doc->active - 1); }
static void c_arr_back(Session *s) { if (f1_has_doc(s)) layer_reorder(s, s->doc->active, s->doc->layers[0]->is_background ? 1 : 0); }

typedef struct { int lo, hi; bool clipped; } LayerRun;

/* Reverses the order of the top-level layers. A group travels with its contents and a layer with the
 * ones clipped to it, each keeping its own order inside. */
static void c_arr_rev(Session *s) {
	if (!f1_has_doc(s) || s->doc->nlayers < 2) return;
	Document *d = s->doc;
	int n = d->nlayers, lo = d->layers[0]->is_background ? 1 : 0, nu = 0;
	LayerRun *u = xmalloc((size_t)n * sizeof *u);
	for (int i = n - 1; i >= lo;) { /* from the top */
		int at = doc_group_span(d, i);
		bool clipped = d->layers[i]->clipped;
		if (nu > 0 && u[nu - 1].clipped) { u[nu - 1].lo = at; u[nu - 1].clipped = clipped; }
		else u[nu++] = (LayerRun){ at, i, clipped };
		i = at - 1;
	}
	/* a run still looking for its base is clipped to the Background: it stays on it */
	int nmove = nu > 0 && u[nu - 1].clipped ? nu - 1 : nu;
	if (nmove < 2) { xfree(u); return; }
	uint64_t active_id = d->layers[d->active]->id;
	const Layer **src = xmalloc(sizeof(const Layer *) * (size_t)n);
	memcpy(src, d->layers, sizeof(const Layer *) * (size_t)n);
	int o = nmove < nu ? u[nmove].hi + 1 : lo;
	doc_layers_detach(d);
	for (int k = 0; k < nmove; k++)
		for (int i = u[k].lo; i <= u[k].hi; i++) d->layers[o++] = src[i];
	xfree(src);
	xfree(u);
	doc_struct_changed(d);
	d->active = imax(0, doc_find_layer_by_id(d, active_id));
	session_invalidate(s, doc_bounds(d));
	history_push(s, "Reverse Layers");
}

/* ---- Align (6) & Distribute (8) ---- */
static void translate_layer_all(Session *s, Layer *l, int dx, int dy) {
	if (!dx && !dy) return;
	Surface dst;
	surface_translated(&dst, &l->pixels, dx, dy);
	surface_free(&l->pixels);
	l->pixels = dst;
	if (l->has_mask) {
		Surface mdst;
		surface_translated(&mdst, &l->mask, dx, dy);
		surface_free(&l->mask);
		l->mask = mdst;
	}
	if (l->kind == LAYER_SMART) {
		layer_smart_offset(l, dx, dy);
		layer_smart_after_move(s->doc, l);
	}
	if (l->kind == LAYER_TEXT && l->text) text_translate(layer_text_mut(l), (double)dx, (double)dy);
	if (l->kind == LAYER_SHAPE && l->shape) {
		shape_translate(layer_shape_mut(l), (float)dx, (float)dy);
		layer_shape_after_move(s->doc, l, dx, dy);
	}
	if (l->fx && l->fx->has_ref) {
		Fx *fx = layer_fx_mut(l);
		fx->ref[0] += dx;
		fx->ref[1] += dy;
	}
	l->gen++;
	session_refresh_layer_fx(s, l);
}

static void align_layers(Session *s, int mode) {
	if (!f1_has_doc(s)) return;
	Document *d = s->doc;
	for (int i = 0; i < d->nlayers; i++)
		if (layer_is_selected(d, i) && (d->layers[i]->ox || d->layers[i]->oy)) engine_bake_offset(d, doc_layer_mut(d, i));
	Rect ref = d->has_selection ? sel_bounds(d) : doc_bounds(d);
	int nsel = layer_selected_count(d);
	if (nsel > 1) {
		int first = 1;
		for (int i = 0; i < d->nlayers; i++) {
			if (!layer_is_selected(d, i)) continue;
			Rect b = surface_content_bounds(&d->layers[i]->pixels);
			if (rect_is_empty(b)) continue;
			ref = first ? b : rect_union(ref, b);
			first = 0;
		}
	}
	bool moved = false;
	for (int i = 0; i < d->nlayers; i++) {
		if (!layer_is_selected(d, i)) continue;
		if (!doc_layer_can(d, i, LOCK_ACT_MOVE, false)) continue; /* a locked layer is only a reference */
		Rect b = surface_content_bounds(&d->layers[i]->pixels);
		if (rect_is_empty(b)) continue;
		int dx = 0, dy = 0;
		if (mode == 0) dy = ref.y0 - b.y0;
		else if (mode == 1) dy = (ref.y0 + ref.y1) / 2 - (b.y0 + b.y1) / 2;
		else if (mode == 2) dy = ref.y1 - b.y1;
		else if (mode == 3) dx = ref.x0 - b.x0;
		else if (mode == 4) dx = (ref.x0 + ref.x1) / 2 - (b.x0 + b.x1) / 2;
		else if (mode == 5) dx = ref.x1 - b.x1;
		if (dx || dy) {
			translate_layer_all(s, doc_layer_mut(d, i), dx, dy);
			moved = true;
		}
	}
	if (moved) { session_invalidate(s, doc_bounds(d)); history_push(s, "Align Layers"); }
}

typedef struct { int idx; Rect b; int key; } DistItem;

static int dist_key(Rect b, int mode) {
	if (mode == 0) return b.y0;
	if (mode == 1 || mode == 7) return (b.y0 + b.y1) / 2;
	if (mode == 2) return b.y1;
	if (mode == 3) return b.x0;
	if (mode == 4 || mode == 6) return (b.x0 + b.x1) / 2;
	return b.x1;
}

static void distribute_layers(Session *s, int mode) {
	if (!f1_has_doc(s)) return;
	Document *d = s->doc;
	for (int i = 0; i < d->nlayers; i++)
		if (layer_is_selected(d, i) && (d->layers[i]->ox || d->layers[i]->oy)) engine_bake_offset(d, doc_layer_mut(d, i));
	DistItem *items = xmalloc((size_t)d->nlayers * sizeof(DistItem));
	int n = 0;
	for (int i = 0; i < d->nlayers; i++) {
		if (!layer_is_selected(d, i)) continue; /* the flags alone outlive the selection */
		Rect b = surface_content_bounds(&d->layers[i]->pixels);
		if (rect_is_empty(b)) continue;
		items[n].idx = i; items[n].b = b; items[n].key = dist_key(b, mode);
		n++;
	}
	if (n < 3) { xfree(items); return; }
	for (int i = 1; i < n; i++) {
		DistItem cur = items[i];
		int j = i - 1;
		while (j >= 0 && items[j].key > cur.key) { items[j + 1] = items[j]; j--; }
		items[j + 1] = cur;
	}
	bool horiz = (mode >= 3 && mode <= 6);
	bool moved = false;
	if (mode == 6 || mode == 7) {
		int span = horiz ? (items[n - 1].b.x1 - items[0].b.x0) : (items[n - 1].b.y1 - items[0].b.y0);
		int sum = 0;
		for (int i = 0; i < n; i++) sum += horiz ? rect_w(items[i].b) : rect_h(items[i].b);
		double gap = (double)(span - sum) / (double)(n - 1);
		double cur_pos = (double)(horiz ? items[0].b.x1 : items[0].b.y1) + gap;
		for (int i = 1; i < n - 1; i++) {
			int target = (int)floor(cur_pos + 0.5);
			int delta = target - (horiz ? items[i].b.x0 : items[i].b.y0);
			if (delta && doc_layer_can(d, items[i].idx, LOCK_ACT_MOVE, false)) {
				translate_layer_all(s, doc_layer_mut(d, items[i].idx), horiz ? delta : 0, horiz ? 0 : delta);
				moved = true;
			}
			cur_pos += (double)(horiz ? rect_w(items[i].b) : rect_h(items[i].b)) + gap;
		}
	} else {
		int k0 = items[0].key, k1 = items[n - 1].key;
		for (int i = 1; i < n - 1; i++) {
			int target = k0 + (int)floor((double)(k1 - k0) * i / (double)(n - 1) + 0.5);
			int delta = target - items[i].key;
			if (delta && doc_layer_can(d, items[i].idx, LOCK_ACT_MOVE, false)) {
				translate_layer_all(s, doc_layer_mut(d, items[i].idx), horiz ? delta : 0, horiz ? 0 : delta);
				moved = true;
			}
		}
	}
	xfree(items);
	if (moved) { session_invalidate(s, doc_bounds(d)); history_push(s, "Distribute Layers"); }
}

static void c_al_top(Session *s) { align_layers(s, 0); }
static void c_al_vc(Session *s) { align_layers(s, 1); }
static void c_al_bot(Session *s) { align_layers(s, 2); }
static void c_al_left(Session *s) { align_layers(s, 3); }
static void c_al_hc(Session *s) { align_layers(s, 4); }
static void c_al_right(Session *s) { align_layers(s, 5); }
static void c_dist_top(Session *s) { distribute_layers(s, 0); }
static void c_dist_vc(Session *s) { distribute_layers(s, 1); }
static void c_dist_bot(Session *s) { distribute_layers(s, 2); }
static void c_dist_left(Session *s) { distribute_layers(s, 3); }
static void c_dist_hc(Session *s) { distribute_layers(s, 4); }
static void c_dist_right(Session *s) { distribute_layers(s, 5); }
static void c_dist_h(Session *s) { distribute_layers(s, 6); }
static void c_dist_v(Session *s) { distribute_layers(s, 7); }

/* ---- Layer stack & scripts ---- */
static void c_merge_vis(Session *s) {
	if (!f1_has_doc(s) || s->doc->nlayers < 2) return;
	cmd_run(s, "layer.flatten");
}
/* Deletes every layer `want` picks that its locks let go, a group with its contents, as one history
 * step. One layer always stays. The active layer stays active when it survives. */
static void delete_layers(Session *s, bool (*want)(const Layer *l), const char *label) {
	if (!f1_has_doc(s)) return;
	Document *d = s->doc;
	uint64_t active_id = d->layers[d->active]->id, parent = 0;
	int del = 0;
	for (int i = d->nlayers - 1; i >= 0; i--) { /* a group before its contents */
		const Layer *l = d->layers[i];
		if (l->is_background || !want(l) || !doc_layer_can(d, i, LOCK_ACT_DELETE, false)) continue;
		int lo = doc_group_span(d, i);
		if (d->nlayers - (i - lo + 1) < 1) continue;
		if (parent && parent != l->parent_id) session_refresh_ancestor_group_fx(s, parent);
		parent = l->parent_id;
		for (int k = i; k >= lo; k--) { doc_remove_layer(d, k); del++; }
		i = lo;
	}
	if (!del) return;
	int at = doc_find_layer_by_id(d, active_id);
	if (at >= 0) d->active = at;
	else s->mask_edit = false;
	if (parent) session_refresh_ancestor_group_fx(s, parent);
	session_invalidate(s, doc_bounds(d));
	history_push(s, label);
}
static bool layer_hidden(const Layer *l) { return !l->visible; }
static bool layer_empty(const Layer *l) {
	if (l->kind != LAYER_RASTER) return false;
	layer_ensure_loaded(l); /* a layer not read from the file yet has no tiles either */
	return l->pixels.count == 0;
}
static void c_del_hidden(Session *s) { delete_layers(s, layer_hidden, "Delete Hidden Layers"); }
static void c_del_empty(Session *s) { delete_layers(s, layer_empty, "Delete Empty Layers"); }
static void c_bg_from_layer(Session *s) {
	if (!f1_has_doc(s)) return;
	Layer *l = doc_layer_mut(s->doc, 0);
	if (l) {
		l->is_background = true;
		l->locks.position = l->locks.transparent = true;
		snprintf(l->name, sizeof l->name, "Background");
		history_push(s, "Background from Layer");
	}
}
static void c_hide_layers(Session *s) {
	if (!f1_has_doc(s)) return;
	Layer *l = doc_active_mut(s->doc);
	if (l) layer_set_visible(s, s->doc->active, !l->visible);
}
static void c_layer_via_cut(Session *s) {
	if (!f1_has_sel(s)) return;
	cmd_run(s, "edit.cut");
	cmd_run(s, "edit.paste");
}
static void c_flat_fx(Session *s) {
	if (!f1_has_doc(s)) return;
	for (int i = 0; i < s->doc->nlayers; i++) {
		if (s->doc->layers[i]->fx && s->doc->layers[i]->fx->n > 0) layer_rasterize_style(s, i);
	}
}
static void c_flat_masks(Session *s) {
	if (!f1_has_doc(s)) return;
	for (int i = 0; i < s->doc->nlayers; i++) {
		if (s->doc->layers[i]->has_mask) { s->doc->active = i; layer_apply_mask(s); }
	}
}

/* ---- Auto Tone / Contrast / Color (PhotoCraft auto_levels.rs) ---- */
static void apply_auto_levels(Session *s, int kind /* 0=Tone, 1=Contrast, 2=Color */, const char *label) {
	if (!f1_can_edit(s)) return;
	Document *d = s->doc;
	Layer *l = doc_layer_mut(d, d->active);
	engine_bake_offset(d, l);
	if (l->recipe) ops_recipe_commit_deferred(l);
	Rect b = rect_isect(surface_tile_bounds(&l->pixels), doc_bounds(d));
	if (rect_is_empty(b)) return;
	int w = rect_w(b), h = rect_h(b);
	uint64_t hist[3][256] = { 0 };
	int step = imax(1, (int)sqrt((double)w * h / 1000000.0));
	float *row = xmalloc((size_t)w * 4 * sizeof(float));
	for (int y = b.y0; y < b.y1; y += step) {
		surface_read_rgba_region(&l->pixels, rect_make(b.x0, y, b.x1, y + 1), row);
		for (int x = 0; x < w; x += step) {
			if (row[x * 4 + 3] <= 0.002f) continue;
			for (int c = 0; c < 3; c++)
				hist[c][iclamp((int)(row[x * 4 + c] * 255.0f + 0.5f), 0, 255)]++;
		}
	}
	xfree(row);
	Adjust adj = adjust_default(ADJ_LEVELS);
	if (kind == 1) {
		uint64_t comb[256] = { 0 }, tot = 0;
		for (int i = 0; i < 256; i++) { comb[i] = hist[0][i] + hist[1][i] + hist[2][i]; tot += comb[i]; }
		uint64_t lim = (uint64_t)(tot * 0.001), acc = 0;
		int lo = 0, hi = 255;
		while (lo < 255 && acc + comb[lo] <= lim) acc += comb[lo++];
		acc = 0;
		while (hi > 0 && acc + comb[hi] <= lim) acc += comb[hi--];
		float bl = lo < hi ? lo / 255.0f : 0.0f, wh = lo < hi ? hi / 255.0f : 1.0f;
		for (int c = 1; c <= 3; c++) { adj.levels[c].in_black = bl; adj.levels[c].in_white = wh; }
	} else {
		for (int c = 0; c < 3; c++) {
			uint64_t tot = 0; for (int i = 0; i < 256; i++) tot += hist[c][i];
			uint64_t lim = (uint64_t)(tot * 0.001), acc = 0;
			int lo = 0, hi = 255;
			while (lo < 255 && acc + hist[c][lo] <= lim) acc += hist[c][lo++];
			acc = 0;
			while (hi > 0 && acc + hist[c][hi] <= lim) acc += hist[c][hi--];
			adj.levels[c + 1].in_black = lo < hi ? lo / 255.0f : 0.0f;
			adj.levels[c + 1].in_white = lo < hi ? hi / 255.0f : 1.0f;
		}
	}
	if (!d->has_selection && layer_recipe_eligible(l)) {
		RecipeNode n = { .kind = RECIPE_ADJUST, .enabled = true, .area = b, .adj = adj };
		session_record_fade(s, l, &l->pixels, false);
		ops_recipe_append(l, &n);
	} else {
		(void)engine_defer_adjust(d, &l->pixels, &adj, b, false); /* Levels is always deferrable */
	}
	session_invalidate_layer(s, l);
	history_push(s, label);
}
static void c_auto_tone(Session *s) { apply_auto_levels(s, 0, "Auto Tone"); }
static void c_auto_contrast(Session *s) { apply_auto_levels(s, 1, "Auto Contrast"); }
static void c_auto_color(Session *s) { apply_auto_levels(s, 2, "Auto Color"); }

/* Image > Adjustments: a's adjustment baked into the active pixel layer, inside the selection
 * when there is one, as one history step. */
bool engine_adjust_pixels(Session *s, const Adjust *a, const char *label, char *err, size_t cap) {
	if (!f1_can_edit(s)) { if (err) snprintf(err, cap, "the active layer cannot be edited (locked, hidden or no document)"); return false; }
	Layer *l = doc_active_mut(s->doc);
	if (l->kind != LAYER_RASTER) { if (err) snprintf(err, cap, "image adjustments apply to a pixel layer; the active layer is not one (use layer.adjustment.* for an adjustment layer)"); return false; }
	engine_bake_offset(s->doc, l);
	Rect b = rect_isect(layer_tile_bounds(l), doc_bounds(s->doc));
	if (s->doc->has_selection) b = rect_isect(b, sel_bounds(s->doc));
	if (rect_is_empty(b)) { if (err) snprintf(err, cap, "nothing to adjust: the layer is empty%s", s->doc->has_selection ? " inside the selection" : ""); return false; }
	Adjust adj = *a;
	adj_lut_prepare(&adj);
	if (!s->doc->has_selection && layer_recipe_eligible(l) && adj.kind != ADJ_PHOTO_LOOK && adj.kind != ADJ_COLOR_LOOKUP) {
		RecipeNode n = { .kind = (adj.kind == ADJ_INVERT) ? RECIPE_INVERT : RECIPE_ADJUST, .enabled = true, .area = b, .adj = adj };
		session_record_fade(s, l, &l->pixels, false);
		ops_recipe_append(l, &n);
		session_invalidate_layer(s, l);
		session_refresh_layer_fx(s, l);
		history_push(s, label);
		return true;
	}
	if (l->recipe) ops_recipe_commit_deferred(l);
	if (!engine_defer_adjust(s->doc, &l->pixels, &adj, b, true)) {
		size_t np = (size_t)rect_w(b) * rect_h(b);
		float *px = xmalloc_try(np * 4 * sizeof(float));
		float *cov = s->doc->has_selection ? xmalloc_try(np * sizeof(float)) : NULL;
		if (!px || (s->doc->has_selection && !cov)) {
			xfree(px); xfree(cov);
			if (err) snprintf(err, cap, "not enough memory to adjust an area this large");
			return false;
		}
		surface_read_rgba_region(&l->pixels, b, px);
		if (cov) surface_read_mask_region(&s->doc->selection, b, cov);
		adjust_apply(px, (int)np, &adj, 1.0f, cov, 8);
		surface_write_rgba_region(&l->pixels, b, px);
		xfree(px); xfree(cov);
	}
	session_invalidate_layer(s, l);
	history_push(s, label);
	return true;
}

static void apply_img_adj(Session *s, AdjustKind k, const char *label) {
	Adjust adj = adjust_default(k);
	engine_adjust_pixels(s, &adj, label, NULL, 0);
}
static void c_ia_bc(Session *s) { apply_img_adj(s, ADJ_BRIGHTNESS_CONTRAST, "Brightness/Contrast"); }
static void c_ia_lvl(Session *s) { apply_img_adj(s, ADJ_LEVELS, "Levels"); }
static void c_ia_crv(Session *s) { apply_img_adj(s, ADJ_CURVES, "Curves"); }
static void c_ia_exp(Session *s) { apply_img_adj(s, ADJ_EXPOSURE, "Exposure"); }
static void c_ia_vib(Session *s) { apply_img_adj(s, ADJ_VIBRANCE, "Vibrance"); }
static void c_ia_hs(Session *s) { apply_img_adj(s, ADJ_HUE_SATURATION, "Hue/Saturation"); }
static void c_ia_cb(Session *s) { apply_img_adj(s, ADJ_COLOR_BALANCE, "Color Balance"); }
static void c_ia_bw(Session *s) { apply_img_adj(s, ADJ_BLACK_WHITE, "Black & White"); }
static void c_ia_pf(Session *s) { apply_img_adj(s, ADJ_PHOTO_FILTER, "Photo Filter"); }
static void c_ia_cm(Session *s) { apply_img_adj(s, ADJ_CHANNEL_MIXER, "Channel Mixer"); }
static void c_ia_lut(Session *s) { apply_img_adj(s, ADJ_COLOR_LOOKUP, "Color Lookup"); }
static void c_ia_post(Session *s) { apply_img_adj(s, ADJ_POSTERIZE, "Posterize"); }
static void c_ia_thr(Session *s) { apply_img_adj(s, ADJ_THRESHOLD, "Threshold"); }
static void c_ia_gm(Session *s) { apply_img_adj(s, ADJ_GRADIENT_MAP, "Gradient Map"); }
static void c_ia_sc(Session *s) { apply_img_adj(s, ADJ_SELECTIVE_COLOR, "Selective Color"); }

static void c_sel_all_layers(Session *s) {
	if (!f1_has_doc(s)) return;
	Document *d = s->doc; /* every layer but the Background, as Photoshop */
	if (d->layers[d->active]->is_background && d->nlayers > 1) layer_select(s, d->nlayers - 1);
	for (int i = 0; i < d->nlayers; i++) doc_layer_meta_mut(d, i)->selected = !d->layers[i]->is_background || i == d->active;
	d->multi_owner = d->layers[d->active]->id; /* without it the flags do not count (layer_is_selected) */
}
static void c_sel_desel_layers(Session *s) {
	if (!f1_has_doc(s)) return;
	for (int i = 0; i < s->doc->nlayers; i++) doc_layer_meta_mut(s->doc, i)->selected = false;
	s->doc->multi_owner = 0;
}
static void c_matting_decontam(Session *s) {
	if (!f1_can_edit(s)) return;
	Layer *l = doc_active_mut(s->doc);
	engine_bake_offset(s->doc, l);
	Rect b = rect_isect(surface_tile_bounds(&l->pixels), doc_bounds(s->doc));
	if (rect_is_empty(b) || !l->has_mask) return;
	int w = rect_w(b), h = rect_h(b);
	size_t np = (size_t)w * h;
	float *px = xmalloc(np * 4 * sizeof(float)), *mk = xmalloc(np * sizeof(float));
	uint8_t *u = xmalloc(np * 4);
	surface_read_rgba_region(&l->pixels, b, px);
	surface_read_mask_region(&l->mask, b, mk);
	for (size_t i = 0; i < np * 4; i++) u[i] = (uint8_t)iclamp((int)(px[i] * 255.0f + 0.5f), 0, 255);
	ops_decontaminate_rgba(u, mk, w, h, 100.0f);
	for (size_t i = 0; i < np * 4; i++) px[i] = u[i] * (1.0f / 255.0f);
	surface_write_rgba_region(&l->pixels, b, px);
	xfree(u); xfree(mk); xfree(px);
	session_invalidate_layer(s, l);
	history_push(s, "Color Decontaminate");
}

const Command F1_COMMANDS[] = {
	{ "layer.layerMask.revealAll", "Reveal All", "", c_lm_reveal_all, f1_has_doc },
	{ "layer.layerMask.hideAll", "Hide All", "", c_lm_hide_all, f1_has_doc },
	{ "layer.layerMask.revealSelection", "Reveal Selection", "", c_lm_reveal_sel, f1_has_sel },
	{ "layer.layerMask.hideSelection", "Hide Selection", "", c_lm_hide_sel, f1_has_sel },
	{ "layer.layerMask.fromTransparency", "From Transparency", "", c_lm_from_trans, f1_has_doc },
	{ "layer.layerMask.delete", "Delete", "", c_lm_delete, f1_has_mask },
	{ "layer.layerMask.apply", "Apply", "", c_lm_apply, f1_has_mask },
	{ "layer.layerMask.enabled", "Enable", "", c_lm_enabled, f1_has_mask },
	{ "layer.arrange.bringToFront", "Bring to Front", "Shift+Ctrl+]", c_arr_front, f1_has_doc },
	{ "layer.arrange.bringForward", "Bring Forward", "Ctrl+]", c_arr_fwd, f1_has_doc },
	{ "layer.arrange.sendBackward", "Send Backward", "Ctrl+[", c_arr_back1, f1_has_doc },
	{ "layer.arrange.sendToBack", "Send to Back", "Shift+Ctrl+[", c_arr_back, f1_has_doc },
	{ "layer.arrange.reverse", "Reverse", "", c_arr_rev, f1_has_doc },
	{ "layer.align.topEdges", "Top Edges", "", c_al_top, f1_has_doc },
	{ "layer.align.verticalCenters", "Vertical Centers", "", c_al_vc, f1_has_doc },
	{ "layer.align.bottomEdges", "Bottom Edges", "", c_al_bot, f1_has_doc },
	{ "layer.align.leftEdges", "Left Edges", "", c_al_left, f1_has_doc },
	{ "layer.align.horizontalCenters", "Horizontal Centers", "", c_al_hc, f1_has_doc },
	{ "layer.align.rightEdges", "Right Edges", "", c_al_right, f1_has_doc },
	{ "layer.distribute.topEdges", "Top Edges", "", c_dist_top, f1_has_doc },
	{ "layer.distribute.verticalCenters", "Vertical Centers", "", c_dist_vc, f1_has_doc },
	{ "layer.distribute.bottomEdges", "Bottom Edges", "", c_dist_bot, f1_has_doc },
	{ "layer.distribute.leftEdges", "Left Edges", "", c_dist_left, f1_has_doc },
	{ "layer.distribute.horizontalCenters", "Horizontal Centers", "", c_dist_hc, f1_has_doc },
	{ "layer.distribute.rightEdges", "Right Edges", "", c_dist_right, f1_has_doc },
	{ "layer.distribute.horizontally", "Distribute Horizontally", "", c_dist_h, f1_has_doc },
	{ "layer.distribute.vertically", "Distribute Vertically", "", c_dist_v, f1_has_doc },
	{ "layer.mergeVisible", "Merge Visible", "Shift+Ctrl+E", c_merge_vis, f1_has_doc },
	{ "layer.flattenImage", "Flatten Image", "", c_merge_vis, f1_has_doc },
	{ "layer.delete.hiddenLayers", "Hidden Layers", "", c_del_hidden, f1_has_doc },
	{ "layer.new.layerViaCut", "Layer Via Cut", "Shift+Ctrl+J", c_layer_via_cut, f1_has_sel },
	{ "layer.new.backgroundFromLayer", "Background from Layer", "", c_bg_from_layer, f1_has_doc },
	{ "layer.hideLayers", "Hide Layers", "Ctrl+,", c_hide_layers, f1_has_doc },
	{ "image.autoTone", "Auto Tone", "Shift+Ctrl+L", c_auto_tone, f1_can_edit },
	{ "image.autoContrast", "Auto Contrast", "Alt+Shift+Ctrl+L", c_auto_contrast, f1_can_edit },
	{ "image.autoColor", "Auto Color", "Shift+Ctrl+B", c_auto_color, f1_can_edit },
	{ "image.adjustments.brightnessContrast", "Brightness/Contrast...", "", c_ia_bc, f1_can_edit },
	{ "image.adjustments.levels", "Levels...", "Ctrl+L", c_ia_lvl, f1_can_edit },
	{ "image.adjustments.curves", "Curves...", "Ctrl+M", c_ia_crv, f1_can_edit },
	{ "image.adjustments.exposure", "Exposure...", "", c_ia_exp, f1_can_edit },
	{ "image.adjustments.vibrance", "Vibrance...", "", c_ia_vib, f1_can_edit },
	{ "image.adjustments.hueSaturation", "Hue/Saturation...", "Ctrl+U", c_ia_hs, f1_can_edit },
	{ "image.adjustments.colorBalance", "Color Balance...", "Ctrl+B", c_ia_cb, f1_can_edit },
	{ "image.adjustments.blackWhite", "Black & White...", "Alt+Shift+Ctrl+B", c_ia_bw, f1_can_edit },
	{ "image.adjustments.photoFilter", "Photo Filter...", "", c_ia_pf, f1_can_edit },
	{ "image.adjustments.channelMixer", "Channel Mixer...", "", c_ia_cm, f1_can_edit },
	{ "image.adjustments.colorLookup", "Color Lookup...", "", c_ia_lut, f1_can_edit },
	{ "image.adjustments.posterize", "Posterize...", "", c_ia_post, f1_can_edit },
	{ "image.adjustments.threshold", "Threshold...", "", c_ia_thr, f1_can_edit },
	{ "image.adjustments.gradientMap", "Gradient Map...", "", c_ia_gm, f1_can_edit },
	{ "image.adjustments.selectiveColor", "Selective Color...", "", c_ia_sc, f1_can_edit },
	{ "file.scripts.deleteAllEmptyLayers", "Delete All Empty Layers", "", c_del_empty, f1_has_doc },
	{ "file.scripts.flattenAllLayerEffects", "Flatten All Layer Effects", "", c_flat_fx, f1_has_doc },
	{ "file.scripts.flattenAllMasks", "Flatten All Masks", "", c_flat_masks, f1_has_doc },
	{ "select.allLayers", "All Layers", "Alt+Ctrl+A", c_sel_all_layers, f1_has_doc },
	{ "select.deselectLayers", "Deselect Layers", "", c_sel_desel_layers, f1_has_doc },
	{ "layer.matting.colorDecontaminate", "Color Decontaminate", "", c_matting_decontam, f1_can_edit },
};
const int F1_COMMAND_COUNT = (int)(sizeof F1_COMMANDS / sizeof F1_COMMANDS[0]);
