/* Refcounted CoW Layer Edit Recipe chain (L1). */
#define PC_MEM_TAG MEM_DOC
#include "doc.h"
#include "doc_recipe.h"
#include "plat.h"
#include <math.h>
#include <string.h>

static uint64_t fnv_bytes(uint64_t h, const void *p, size_t n) {
	const uint8_t *b = (const uint8_t *)p;
	for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 0x100000001b3ULL;
	return h;
}

static void recipe_recompute(LayerRecipe *r) {
	uint64_t h = 0xCBF29CE484222325ULL ^ (r->base.ver * 0x9E3779B97F4A7C15ULL);
	Rect bb = surface_tile_bounds(&r->base);
	for (int i = 0; i < r->count; i++) {
		const RecipeNode *n = &r->nodes[i];
		h = fnv_bytes(h, &n->kind, sizeof n->kind);
		h = fnv_bytes(h, &n->enabled, sizeof n->enabled);
		if (!n->enabled) continue;
		h = fnv_bytes(h, &n->area, sizeof n->area);
		switch (n->kind) {
		case RECIPE_INVERT:
			break;
		case RECIPE_ADJUST: {
			uint64_t af = adjust_fingerprint(&n->adj);
			h = fnv_bytes(h, &af, sizeof af);
			break;
		}
		case RECIPE_GAUSSIAN_BLUR: {
			h = fnv_bytes(h, &n->radius, sizeof n->radius);
			h = fnv_bytes(h, &n->dom, sizeof n->dom);
			int pad = (int)ceilf(fmaxf(n->radius, 0.0f) * 3.0f);
			if (!rect_is_empty(bb)) {
				Rect ex = rect_make(bb.x0 - pad, bb.y0 - pad, bb.x1 + pad, bb.y1 + pad);
				bb = rect_is_empty(n->dom) ? ex : rect_isect(ex, n->dom);
			}
			break;
		}
		case RECIPE_TRANSFORM:
			h = fnv_bytes(h, n->inv, sizeof n->inv);
			h = fnv_bytes(h, &n->front, sizeof n->front);
			h = fnv_bytes(h, &n->interp, sizeof n->interp);
			h = fnv_bytes(h, &n->src_bb, sizeof n->src_bb);
			bb = n->area;
			break;
		case RECIPE_FILL:
			h = fnv_bytes(h, n->fill_rgba, sizeof n->fill_rgba);
			h = fnv_bytes(h, &n->fill_opacity, sizeof n->fill_opacity);
			h = fnv_bytes(h, &n->fill_blend, sizeof n->fill_blend);
			h = fnv_bytes(h, &n->preserve_alpha, sizeof n->preserve_alpha);
			if (!n->preserve_alpha && n->fill_rgba[3] * n->fill_opacity > 0.0f)
				bb = rect_is_empty(bb) ? n->area : rect_union(bb, n->area);
			break;
		}
	}
	r->hash = h ? h : 1ULL;
	r->bounds = bb;
}

LayerRecipe *layer_recipe_retain(LayerRecipe *r) {
	if (r) plat_inc(&r->refs);
	return r;
}

void layer_recipe_release(LayerRecipe *r) {
	if (!r || plat_dec(&r->refs) > 0) return;
	surface_free(&r->base);
	xfree(r);
}

static LayerRecipe *recipe_mut(Layer *l) {
	if (!l->recipe) {
		LayerRecipe *r = (LayerRecipe *)xcalloc(1, sizeof *r);
		r->refs = 1;
		surface_clone(&r->base, &l->pixels);
		r->bounds = surface_tile_bounds(&r->base);
		l->recipe = r;
		return r;
	}
	if (l->recipe->refs <= 1) return l->recipe;
	LayerRecipe *n = (LayerRecipe *)xcalloc(1, sizeof *n);
	n->refs = 1;
	surface_clone(&n->base, &l->recipe->base);
	n->count = l->recipe->count;
	memcpy(n->nodes, l->recipe->nodes, (size_t)n->count * sizeof(RecipeNode));
	n->hash = l->recipe->hash;
	n->bounds = l->recipe->bounds;
	layer_recipe_release(l->recipe);
	l->recipe = n;
	return n;
}

bool layer_recipe_eligible(const Layer *l) {
	if (!l || l->kind != LAYER_RASTER || l->ox != 0 || l->oy != 0 || l->xf.active) return false;
	return l->pixels.fmt.mode == MODE_RGB && l->pixels.fmt.sample == SAMPLE_U8 && l->pixels.fmt.alpha;
}

int layer_recipe_append(Layer *l, const RecipeNode *node) {
	if (!l || !node || !layer_recipe_eligible(l)) return -1;
	if (l->recipe && l->recipe->count >= RECIPE_MAX_NODES) return -1;
	LayerRecipe *r = recipe_mut(l);
	int idx = r->count++;
	r->nodes[idx] = *node;
	if (r->nodes[idx].kind == RECIPE_ADJUST) adj_lut_prepare(&r->nodes[idx].adj);
	recipe_recompute(r);
	l->gen++;
	return idx;
}

bool layer_recipe_update(Layer *l, int idx, const RecipeNode *node) {
	if (!l || !l->recipe || !node || idx < 0 || idx >= l->recipe->count) return false;
	LayerRecipe *r = recipe_mut(l);
	r->nodes[idx] = *node;
	if (r->nodes[idx].kind == RECIPE_ADJUST) adj_lut_prepare(&r->nodes[idx].adj);
	recipe_recompute(r);
	l->gen++;
	return true;
}

bool layer_recipe_set_enabled(Layer *l, int idx, bool enabled) {
	if (!l || !l->recipe || idx < 0 || idx >= l->recipe->count) return false;
	LayerRecipe *r = recipe_mut(l);
	r->nodes[idx].enabled = enabled;
	recipe_recompute(r);
	l->gen++;
	return true;
}

void layer_recipe_clear(Layer *l) {
	if (!l || !l->recipe) return;
	layer_recipe_release(l->recipe);
	l->recipe = NULL;
	l->gen++;
}

uint64_t layer_recipe_hash(const Layer *l) {
	return (l && l->recipe) ? l->recipe->hash : 0ULL;
}

int layer_recipe_count(const Layer *l) {
	return (l && l->recipe) ? l->recipe->count : 0;
}

Rect layer_recipe_bounds(const LayerRecipe *r) {
	return r ? r->bounds : rect_make(0, 0, 0, 0);
}
