/* What a layer's last commands were, for the graphics card (doc_recipe.h). */
#define PC_MEM_TAG MEM_DOC
#include "doc.h"
#include "doc_recipe.h"
#include "plat.h"
#include <string.h>

/* A layer is shared by the document, its history and what draws it: the pointer changes under this lock. */
static PlatRw g_ptr;
static volatile int64_t g_events;

static uint64_t fnv(uint64_t h, const void *p, size_t n) {
	const uint8_t *b = p;
	for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 0x100000001b3ULL;
	return h;
}

static uint64_t node_hash(uint64_t h, const RecipeNode *n) {
	h = fnv(h, &n->kind, sizeof n->kind);
	h = fnv(h, &n->area, sizeof n->area);
	switch (n->kind) {
	case RECIPE_INVERT: break;
	case RECIPE_ADJUST: { uint64_t a = adjust_fingerprint(&n->adj); h = fnv(h, &a, sizeof a); break; }
	case RECIPE_CAMERA_RAW:
		h = fnv(h, n->raw, sizeof n->raw);
		break;
	case RECIPE_LIQUIFY:
		h = fnv(h, &n->disp_gw, sizeof n->disp_gw);
		h = fnv(h, &n->disp_gh, sizeof n->disp_gh);
		h = fnv(h, &n->disp_cell, sizeof n->disp_cell);
		h = fnv(h, &n->dom, sizeof n->dom);
		if (n->disp && n->disp_gw > 0 && n->disp_gh > 0)
			h = fnv(h, n->disp, (size_t)n->disp_gw * (size_t)n->disp_gh * 2u * sizeof(float));
		break;
	case RECIPE_DISTORT:
		h = fnv(h, &n->sub_kind, sizeof n->sub_kind);
		h = fnv(h, &n->amount, sizeof n->amount);
		h = fnv(h, &n->angle, sizeof n->angle);
		h = fnv(h, &n->mode, sizeof n->mode);
		h = fnv(h, &n->quality, sizeof n->quality);
		h = fnv(h, &n->waves, sizeof n->waves);
		h = fnv(h, &n->edge, sizeof n->edge);
		h = fnv(h, &n->seed, sizeof n->seed);
		h = fnv(h, &n->wl_min, sizeof n->wl_min);
		h = fnv(h, &n->wl_max, sizeof n->wl_max);
		h = fnv(h, &n->amp_min, sizeof n->amp_min);
		h = fnv(h, &n->amp_max, sizeof n->amp_max);
		h = fnv(h, &n->dx, sizeof n->dx);
		h = fnv(h, &n->dy, sizeof n->dy);
		h = fnv(h, &n->stretch, sizeof n->stretch);
		h = fnv(h, n->shear_y, sizeof n->shear_y);
		h = fnv(h, &n->dom, sizeof n->dom);
		break;
	case RECIPE_RADIAL_BLUR:
		h = fnv(h, &n->amount, sizeof n->amount);
		h = fnv(h, &n->cx, sizeof n->cx);
		h = fnv(h, &n->cy, sizeof n->cy);
		h = fnv(h, &n->mode, sizeof n->mode);
		h = fnv(h, &n->quality, sizeof n->quality);
		h = fnv(h, &n->dom, sizeof n->dom);
		break;
	case RECIPE_SURFACE_BLUR:
		h = fnv(h, &n->radius, sizeof n->radius);
		h = fnv(h, &n->threshold, sizeof n->threshold);
		h = fnv(h, &n->dom, sizeof n->dom);
		break;
	case RECIPE_UNSHARP_MASK:
		h = fnv(h, &n->radius, sizeof n->radius);
		h = fnv(h, &n->amount, sizeof n->amount);
		h = fnv(h, &n->threshold, sizeof n->threshold);
		h = fnv(h, &n->dom, sizeof n->dom);
		break;
	case RECIPE_MOTION_BLUR:
		h = fnv(h, &n->angle, sizeof n->angle);
		h = fnv(h, &n->distance, sizeof n->distance);
		h = fnv(h, &n->dom, sizeof n->dom);
		break;
	case RECIPE_GAUSSIAN_BLUR:
	case RECIPE_BOX_BLUR:
		h = fnv(h, &n->radius, sizeof n->radius);
		h = fnv(h, &n->dom, sizeof n->dom);
		break;
	case RECIPE_TRANSFORM:
		h = fnv(h, n->inv, sizeof n->inv);
		h = fnv(h, &n->front, sizeof n->front);
		h = fnv(h, &n->interp, sizeof n->interp);
		h = fnv(h, &n->src_bb, sizeof n->src_bb);
		break;
	case RECIPE_FILL:
		h = fnv(h, n->fill_rgba, sizeof n->fill_rgba);
		h = fnv(h, &n->fill_opacity, sizeof n->fill_opacity);
		h = fnv(h, &n->fill_blend, sizeof n->fill_blend);
		h = fnv(h, &n->preserve_alpha, sizeof n->preserve_alpha);
		break;
	}
	return h ? h : 1ULL;
}

LayerRecipe *layer_recipe_retain(LayerRecipe *r) { if (r) plat_inc(&r->refs); return r; }

void layer_recipe_release(LayerRecipe *r) {
	if (!r || plat_dec(&r->refs) > 0) return;
	for (int i = 0; i < r->count; i++) xfree(r->nodes[i].disp);
	surface_free(&r->base);
	xfree(r);
}

LayerRecipe *layer_recipe_share(const Layer *l) {
	if (!l->recipe) return NULL;
	plat_rw_shared(&g_ptr);
	LayerRecipe *r = layer_recipe_retain(l->recipe);
	plat_rw_shared_done(&g_ptr);
	return r;
}

static void set_recipe(Layer *l, LayerRecipe *r) {
	plat_rw_exclusive(&g_ptr);
	LayerRecipe *old = l->recipe;
	l->recipe = r;
	plat_rw_exclusive_done(&g_ptr);
	layer_recipe_release(old);
}

/* A cheap tile stays deferred for good: reading it costs about what reading a stored one does. */
static bool surface_waits(const Surface *s) {
	if (!s->may_defer) return false;
	for (int i = 0; i < s->cap; i++) {
		Tile *t = s->slots[i].t;
		if (t && tile_is_deferred(t) && !tile_recipe_is_cheap(t)) return true;
	}
	return false;
}

bool layer_pixels_wait(const Layer *l) { return surface_waits(&l->pixels); }

LayerRecipe *layer_recipe_hold(const Layer *l) {
	LayerRecipe *r = layer_recipe_share(l);
	if (!r) return NULL;
	if (r->out_ver == l->pixels.ver && !r->done) {
		if (r->brief || surface_waits(&l->pixels)) return r;
		plat_xchg(&r->done, 1);
	}
	layer_recipe_release(r);
	return NULL;
}

LayerRecipe *layer_recipe_draft(const Layer *l) {
	if (l->kind != LAYER_RASTER || l->ox != 0 || l->oy != 0 || l->xf.active || l->pixels.count < RECIPE_MIN_TILES) return NULL;
	PixelFormat f = l->pixels.fmt;
	if (f.mode != MODE_RGB || f.sample != SAMPLE_U8 || !f.alpha || l->pixels.def[3] != 0.0f) return NULL;
	LayerRecipe *was = layer_recipe_hold(l);
	if (!was && surface_waits(&l->pixels)) return NULL; /* the card would have to wait for them itself */
	if (was && was->count >= RECIPE_MAX_NODES) { layer_recipe_release(was); return NULL; }
	LayerRecipe *r = xcalloc(1, sizeof *r);
	r->refs = 1;
	surface_clone(&r->base, was ? &was->base : &l->pixels);
	if (was) {
		r->count = was->count;
		r->brief = was->brief;
		r->hash = was->hash;
		memcpy(r->nodes, was->nodes, sizeof r->nodes[0] * (size_t)was->count);
		for (int i = 0; i < r->count; i++) {
			if (r->nodes[i].disp && r->nodes[i].disp_gw > 0 && r->nodes[i].disp_gh > 0) {
				size_t nb = (size_t)r->nodes[i].disp_gw * (size_t)r->nodes[i].disp_gh * 2u * sizeof(float);
				float *cp = xmalloc(nb); memcpy(cp, r->nodes[i].disp, nb); r->nodes[i].disp = cp;
			}
		}
		layer_recipe_release(was);
	} else r->hash = 0xCBF29CE484222325ULL ^ (r->base.ver * 0x9E3779B97F4A7C15ULL);
	return r;
}

/* b after a, both transforms, as one: how often a layer is transformed must not make its picture dearer. False: two
 * perspectives, whose horizons one matrix cannot tell apart. */
static bool join_transforms(const RecipeNode *a, const RecipeNode *b, RecipeNode *out) {
	if (a->kind != RECIPE_TRANSFORM || b->kind != RECIPE_TRANSFORM) return false;
	if ((a->inv[6] != 0.0 || a->inv[7] != 0.0) && (b->inv[6] != 0.0 || b->inv[7] != 0.0)) return false;
	*out = *b;
	for (int i = 0; i < 9; i++) { /* from b's result to its source, which is a's result, to a's source */
		out->inv[i] = 0.0;
		for (int k = 0; k < 3; k++) out->inv[i] += a->inv[i / 3 * 3 + k] * b->inv[k * 3 + i % 3];
	}
	out->src_bb = a->src_bb;
	out->front = a->front * b->front;
	return true;
}

/* The card has room for the pictures between two of these (plat_gpu_recipe_win32.c). */
static bool fits_card(const LayerRecipe *r) {
	int n = 0;
	for (int i = 0; i < r->count; i++) {
		RecipeKind k = r->nodes[i].kind;
		n += k == RECIPE_TRANSFORM || k == RECIPE_RADIAL_BLUR || k == RECIPE_DISTORT || k == RECIPE_LIQUIFY;
	}
	return n <= 2;
}

void layer_recipe_note(Layer *l, LayerRecipe *r, const RecipeNode *node) {
	if (!r) return;
	bool waits = node && l->pixels.ver != r->base.ver && surface_waits(&l->pixels);
	if (!waits && !(node && node->kind == RECIPE_FILL && l->pixels.may_defer)) { layer_recipe_release(r); return; }
	r->brief = node->kind == RECIPE_FILL && (r->count == 0 || r->brief);
	RecipeNode one;
	RecipeNode *n = &r->nodes[r->count++];
	if (r->count > 1 && join_transforms(n - 1, node, &one)) { r->count--; *--n = one; }
	else *n = *node;
	if (n->disp && n->disp_gw > 0 && n->disp_gh > 0) {
		size_t nb = (size_t)n->disp_gw * (size_t)n->disp_gh * 2u * sizeof(float);
		float *cp = xmalloc(nb); memcpy(cp, n->disp, nb); n->disp = cp;
	}
	if (n->kind == RECIPE_ADJUST) adj_lut_prepare(&n->adj);
	r->hash = node_hash(r->hash, n);
	if (!fits_card(r)) { layer_recipe_release(r); return; } /* drawn from its small copies */
	r->out_ver = l->pixels.ver;
	set_recipe(l, r);
	plat_add64(&g_events, 1);
}

int64_t layer_recipe_events(void) { return g_events; }

void layer_recipe_shown(const Layer *l) {
	if (plat_xchg(&((Layer *)l)->approx_shown, 1) == 0) plat_add64(&g_events, 1);
}

bool layer_recipe_settle(const Layer *cl) {
	Layer *l = (Layer *)cl; /* neither field is content: every holder of the layer means the same pixels */
	if (!l->recipe && !l->approx_shown) return false;
	if (l->recipe && l->recipe->brief && l->recipe->out_ver == l->pixels.ver && !l->approx_shown) return false; /* for the first view of it */
	if (surface_waits(&l->pixels) || (l->has_mask && surface_waits(&l->mask))) return false;
	if (l->recipe) set_recipe(l, NULL);
	return plat_xchg(&l->approx_shown, 0) != 0;
}
