/* Bounded-memory multiresolution GPU recipe view-tile cache (L3). */
#define PC_MEM_TAG MEM_CACHE
#include "compose_gpu_recipe.h"
#include "compose_view_tiles.h"
#include "doc_recipe.h"
#include "ops_recipe.h"
#include "raster.h"
#include "spill.h"
#include "plat.h"
#include "trace/trace.h"
#include <math.h>
#include <string.h>

#define REC_HASH_CAP 1024
#define REC_MAX_GRID 512

typedef struct {
	uint64_t layer_id;
	uint64_t recipe_hash;
	int shift, vx, vy;
	int ox, oy;
	uint32_t buf, slot;
	uint64_t stamp;
	bool used;
} RecipeSlot;

struct GpuRecipeCache {
	PlatGpuRecipe *gpu;
	RecipeSlot *slots;
	int max_slots, used;
	uint64_t clock;
	uint8_t *rgba_scratch;
	size_t rgba_cap;
};

GpuRecipeCache *gpu_recipe_cache_create(int max_slots) {
	if (max_slots <= 0) max_slots = GPU_RECIPE_MAX_SLOTS;
	GpuRecipeCache *rc = (GpuRecipeCache *)pc_calloc(1, sizeof *rc, MEM_CACHE);
	rc->max_slots = max_slots;
	rc->slots = (RecipeSlot *)pc_calloc((size_t)max_slots, sizeof(RecipeSlot), MEM_CACHE);
	return rc;
}

void gpu_recipe_cache_clear(GpuRecipeCache *rc, struct PlatGpuRes *res) {
	if (!rc) return;
	for (int i = 0; i < rc->max_slots; i++) {
		if (rc->slots[i].used && res) plat_gpu_res_free_slot(res, rc->slots[i].buf, rc->slots[i].slot);
		rc->slots[i].used = false;
	}
	rc->used = 0;
}

void gpu_recipe_cache_destroy(GpuRecipeCache *rc, struct PlatGpuRes *res) {
	if (!rc) return;
	gpu_recipe_cache_clear(rc, res);
	if (rc->gpu) plat_gpu_recipe_destroy(rc->gpu);
	pc_free(rc->rgba_scratch);
	pc_free(rc->slots);
	pc_free(rc);
}

int gpu_recipe_cache_used(const GpuRecipeCache *rc) { return rc ? rc->used : 0; }

static uint8_t *ensure_scratch(GpuRecipeCache *rc, size_t bytes) {
	if (rc->rgba_cap < bytes) {
		pc_free(rc->rgba_scratch);
		rc->rgba_scratch = (uint8_t *)pc_alloc(bytes, MEM_SCRATCH);
		rc->rgba_cap = bytes;
	}
	return rc->rgba_scratch;
}

static void assemble_base_grid(GpuRecipeCache *rc, const Surface *s, int ox_l, int oy_l, int w, int h, float step, uint8_t *out) {
	memset(out, 0, (size_t)w * (size_t)h * 4u);
	if (!s || s->count == 0) return;
	Rect sb = surface_tile_bounds(s);
	if (rect_is_empty(sb)) return;
	int last_tx = INT32_MIN, last_ty = INT32_MIN;
	const uint8_t *mini = NULL;
	(void)rc;
	for (int py = 0; py < h; py++) {
		int ly = oy_l + (int)floorf((float)py * step);
		if (ly < sb.y0 || ly >= sb.y1) continue;
		int ty = tile_of(ly), my = (ly & 255) / MINI_STEP;
		uint8_t *row = out + (size_t)py * (size_t)w * 4u;
		for (int px = 0; px < w; px++) {
			int lx = ox_l + (int)floorf((float)px * step);
			if (lx < sb.x0 || lx >= sb.x1) continue;
			int tx = tile_of(lx);
			if (tx != last_tx || ty != last_ty) {
				last_tx = tx; last_ty = ty;
				Tile *t = surface_tile_get(s, tx, ty);
				mini = t ? tile_mini(t) : NULL;
			}
			if (!mini) continue;
			const uint8_t *p = mini + ((size_t)my * MINI + (size_t)((lx & 255) / MINI_STEP)) * 4u;
			memcpy(row + (size_t)px * 4u, p, 4u);
		}
	}
}

static int node_blur_r_view(const RecipeNode *n, float step) {
	if (!n || !n->enabled || n->kind != RECIPE_GAUSSIAN_BLUR) return 0;
	float sv = n->radius / (step > 0.0f ? step : 1.0f);
	if (sv < 0.25f) return 0;
	int r = (int)ceilf(sv * 3.0f);
	return iclamp(r, 1, 64);
}

static bool run_non_xform_node(GpuRecipeCache *rc, struct PlatGpuRes *res, GpuLutSlot *luts, uint64_t gen,
                               const RecipeNode *n, int buf_idx, int ox_l, int oy_l, int w, int h, float step) {
	if (!n->enabled) return true;
	GpuRecipeStep st = { 0 };
	switch (n->kind) {
	case RECIPE_INVERT:
		st.kind = GPU_RECIPE_INVERT;
		st.ax0 = n->area.x0; st.ay0 = n->area.y0;
		st.ax1 = n->area.x1; st.ay1 = n->area.y1;
		return plat_gpu_recipe_run_step(rc->gpu, buf_idx, w, h, ox_l, oy_l, step, &st);
	case RECIPE_ADJUST:
		st.ax0 = n->area.x0; st.ay0 = n->area.y0;
		st.ax1 = n->area.x1; st.ay1 = n->area.y1;
		if (n->adj.kind == ADJ_THRESHOLD) {
			st.kind = GPU_RECIPE_THRESHOLD;
			st.p[0] = n->adj.threshold / 255.0f;
		} else {
			Layer tmp = { 0 }; tmp.adjust = n->adj;
			bool is_3d = false, miss = false;
			uint32_t idx = compose_gpu_ensure_lut(res, luts, gen, &tmp, &is_3d, &miss);
			if (miss) return false;
			st.kind = is_3d ? GPU_RECIPE_LUT3D : GPU_RECIPE_LUT1D;
			st.lut_idx = idx;
		}
		return plat_gpu_recipe_run_step(rc->gpu, buf_idx, w, h, ox_l, oy_l, step, &st);
	case RECIPE_FILL:
		st.kind = GPU_RECIPE_FILL;
		st.ax0 = n->area.x0; st.ay0 = n->area.y0;
		st.ax1 = n->area.x1; st.ay1 = n->area.y1;
		memcpy(st.p, n->fill_rgba, 16);
		st.opacity = n->fill_opacity;
		st.blend = (int)n->fill_blend;
		st.flags = n->preserve_alpha ? 1 : 0;
		return plat_gpu_recipe_run_step(rc->gpu, buf_idx, w, h, ox_l, oy_l, step, &st);
	case RECIPE_GAUSSIAN_BLUR: {
		int r = node_blur_r_view(n, step);
		if (r <= 0) return true;
		st.kind = GPU_RECIPE_BLUR;
		st.blur_r = r;
		st.p[0] = n->radius / (step > 0.0f ? step : 1.0f);
		return plat_gpu_recipe_run_step(rc->gpu, buf_idx, w, h, ox_l, oy_l, step, &st);
	}
	default:
		return true;
	}
}

static Rect backproject_grid(const RecipeNode *xn, int ox_l, int oy_l, int w, int h, float step) {
	const double *im = xn->inv;
	double front = (double)xn->front;
	double u0 = 1e30, v0 = 1e30, u1 = -1e30, v1 = -1e30;
	for (int gy = 0; gy <= 4; gy++) for (int gx = 0; gx <= 4; gx++) {
		double dx = (double)ox_l + (double)(gx * w) * 0.25 * (double)step + 0.5;
		double dy = (double)oy_l + (double)(gy * h) * 0.25 * (double)step + 0.5;
		double hw = im[6] * dx + im[7] * dy + im[8];
		if (front * hw <= 1e-9) continue;
		double u = (im[0] * dx + im[1] * dy + im[2]) / hw;
		double v = (im[3] * dx + im[4] * dy + im[5]) / hw;
		if (u < u0) u0 = u; if (u > u1) u1 = u;
		if (v < v0) v0 = v; if (v > v1) v1 = v;
	}
	if (u0 > u1 || v0 > v1) return (Rect){ 0, 0, 0, 0 };
	int pad = (int)ceilf(step);
	Rect sr = { (int)floor(u0) - pad, (int)floor(v0) - pad,
	            (int)ceil(u1) + pad + 1, (int)ceil(v1) + pad + 1 };
	return rect_isect(sr, xn->src_bb);
}

static bool eval_chain_gpu(GpuRecipeCache *rc, struct PlatGpuRes *res, GpuLutSlot *luts, uint64_t gen,
                           const LayerRecipe *r, int n_nodes, int buf_idx, int ox_l, int oy_l, int w, int h, float step) {
	if (buf_idx >= 3) return false;
	int xf = -1;
	for (int i = n_nodes - 1; i >= 0; i--) {
		if (r->nodes[i].enabled && r->nodes[i].kind == RECIPE_TRANSFORM) { xf = i; break; }
	}
	if (xf < 0) {
		uint8_t *tmp = ensure_scratch(rc, (size_t)w * (size_t)h * 4u);
		assemble_base_grid(rc, &r->base, ox_l, oy_l, w, h, step, tmp);
		if (!plat_gpu_recipe_upload(rc->gpu, buf_idx, tmp, w, h)) return false;
		for (int i = 0; i < n_nodes; i++) {
			if (!run_non_xform_node(rc, res, luts, gen, &r->nodes[i], buf_idx, ox_l, oy_l, w, h, step)) return false;
		}
		return true;
	}
	const RecipeNode *xn = &r->nodes[xf];
	Rect sb = backproject_grid(xn, ox_l, oy_l, w, h, step);
	if (rect_is_empty(sb)) {
		uint8_t *tmp = ensure_scratch(rc, (size_t)w * (size_t)h * 4u);
		memset(tmp, 0, (size_t)w * (size_t)h * 4u);
		if (!plat_gpu_recipe_upload(rc->gpu, buf_idx, tmp, w, h)) return false;
	} else {
		int pad_src = 0;
		for (int i = 0; i < xf; i++) {
			if (r->nodes[i].enabled && r->nodes[i].kind == RECIPE_GAUSSIAN_BLUR)
				pad_src += (int)ceilf(r->nodes[i].radius * 3.0f);
		}
		sb.x0 -= pad_src; sb.y0 -= pad_src; sb.x1 += pad_src; sb.y1 += pad_src;
		int sspan = imax(rect_w(sb), rect_h(sb));
		float sstep = step;
		if ((float)sspan / sstep > (float)REC_MAX_GRID) sstep = (float)sspan / (float)REC_MAX_GRID;
		if (sstep < 1.0f) sstep = 1.0f;
		int sw = iclamp((int)ceilf((float)rect_w(sb) / sstep) + 1, 1, REC_MAX_GRID);
		int sh = iclamp((int)ceilf((float)rect_h(sb) / sstep) + 1, 1, REC_MAX_GRID);
		if (!eval_chain_gpu(rc, res, luts, gen, r, xf, buf_idx + 1, sb.x0, sb.y0, sw, sh, sstep)) return false;
		GpuRecipeStep st = { 0 };
		st.kind = GPU_RECIPE_TRANSFORM;
		for (int k = 0; k < 9; k++) st.inv_m[k] = (float)xn->inv[k];
		st.front = xn->front;
		st.flags = xn->interp;
		st.sx0 = xn->src_bb.x0; st.sy0 = xn->src_bb.y0;
		st.sx1 = xn->src_bb.x1; st.sy1 = xn->src_bb.y1;
		if (!plat_gpu_recipe_run_transform(rc->gpu, buf_idx + 1, sw, sh, sb.x0, sb.y0, sstep,
		                                   buf_idx, w, h, ox_l, oy_l, step, &st)) return false;
	}
	for (int i = xf + 1; i < n_nodes; i++) {
		if (!run_non_xform_node(rc, res, luts, gen, &r->nodes[i], buf_idx, ox_l, oy_l, w, h, step)) return false;
	}
	return true;
}

static int find_or_evict_slot(GpuRecipeCache *rc, struct PlatGpuRes *res,
                              uint64_t layer_id, uint64_t rhash, int sh, int vx, int vy, int ox, int oy, bool *hit) {
	int free_i = -1, lru_i = 0;
	uint64_t lru_s = UINT64_MAX;
	for (int i = 0; i < rc->max_slots; i++) {
		RecipeSlot *s = &rc->slots[i];
		if (!s->used) { if (free_i < 0) free_i = i; continue; }
		if (s->layer_id == layer_id && s->recipe_hash == rhash && s->shift == sh &&
		    s->vx == vx && s->vy == vy && s->ox == ox && s->oy == oy) {
			s->stamp = ++rc->clock;
			*hit = true;
			return i;
		}
		if (s->stamp < lru_s) { lru_s = s->stamp; lru_i = i; }
	}
	*hit = false;
	if (free_i >= 0) return free_i;
	if (res && rc->slots[lru_i].used) {
		plat_gpu_res_free_slot(res, rc->slots[lru_i].buf, rc->slots[lru_i].slot);
		rc->slots[lru_i].used = false;
		rc->used--;
		trace_count(C_RECIPE_EVICT, 1);
	}
	return lru_i;
}

bool gpu_recipe_eval_vtile(GpuRecipeCache *rc, struct PlatGpuRes *res, GpuLutSlot *luts, uint64_t gen,
                           const Document *d, const Layer *l, int vx, int vy, int step,
                           uint32_t *out_buf, uint32_t *out_slot) {
	if (!rc || !res || !d || !l || !l->recipe || step < 1) return false;
	const LayerRecipe *r = l->recipe;
	int span = TILE_SIZE * step;
	int x0 = vx * span, y0 = vy * span, x1 = imin(x0 + span, d->w), y1 = imin(y0 + span, d->h);
	Rect bb = { r->bounds.x0 + l->ox, r->bounds.y0 + l->oy, r->bounds.x1 + l->ox, r->bounds.y1 + l->oy };
	if (rect_is_empty(bb) || bb.x1 <= x0 || bb.y1 <= y0 || bb.x0 >= x1 || bb.y0 >= y1) return false;
	int sh = view_step_to_shift(step);
	bool hit = false;
	int si = find_or_evict_slot(rc, res, l->id, r->hash, sh, vx, vy, l->ox, l->oy, &hit);
	if (hit) {
		trace_count(C_RECIPE_HIT, 1);
		*out_buf = rc->slots[si].buf;
		*out_slot = rc->slots[si].slot;
		return true;
	}
	trace_count(C_RECIPE_MISS, 1);
	if (!rc->gpu) {
		rc->gpu = plat_gpu_recipe_create(res);
		if (!rc->gpu) return false;
	}
	PC_ZONE_BEGIN("gpu.recipe_eval", CAT_GPU);
	int pad = 0;
	for (int i = r->count - 1; i >= 0; i--) {
		if (!r->nodes[i].enabled) continue;
		if (r->nodes[i].kind == RECIPE_TRANSFORM) break;
		pad += node_blur_r_view(&r->nodes[i], (float)step);
	}
	if (pad > 64) pad = 64;
	int w = TILE_SIZE + 2 * pad, h = TILE_SIZE + 2 * pad;
	int ox_l = (vx * TILE_SIZE - pad) * step - l->ox;
	int oy_l = (vy * TILE_SIZE - pad) * step - l->oy;
	uint32_t b = 0, s = 0;
	if (!plat_gpu_res_alloc_slot(res, &b, &s)) { PC_ZONE_END(); return false; }
	bool ok = eval_chain_gpu(rc, res, luts, gen, r, r->count, 0, ox_l, oy_l, w, h, (float)step) &&
	          plat_gpu_recipe_store_slot(rc->gpu, 0, w, h, pad, pad, b, s);
	if (!ok) { plat_gpu_res_free_slot(res, b, s); PC_ZONE_END(); return false; }
	rc->slots[si] = (RecipeSlot){ l->id, r->hash, sh, vx, vy, l->ox, l->oy, b, s, ++rc->clock, true };
	rc->used++;
	*out_buf = b; *out_slot = s;
	PC_ZONE_END();
	return true;
}

bool gpu_recipe_eval_doc_tile(GpuRecipeCache *rc, struct PlatGpuRes *res, const Layer *l, int tx, int ty,
                              uint32_t *out_buf, uint32_t *out_slot) {
	if (!rc || !res || !l || !l->recipe) return false;
	const LayerRecipe *r = l->recipe;
	Rect tr = tile_rect(tx, ty);
	if (rect_is_empty(rect_isect(tr, r->bounds))) return false;
	bool hit = false;
	int si = find_or_evict_slot(rc, res, l->id, r->hash, 0, tx, ty, 0, 0, &hit);
	if (hit) {
		trace_count(C_RECIPE_HIT, 1);
		*out_buf = rc->slots[si].buf;
		*out_slot = rc->slots[si].slot;
		return true;
	}
	trace_count(C_RECIPE_MISS, 1);
	uint32_t b = 0, s = 0;
	if (!plat_gpu_res_alloc_slot(res, &b, &s)) return false;
	uint8_t *tmp = ensure_scratch(rc, (size_t)TILE_SIZE * TILE_SIZE * 4u);
	ops_recipe_eval_tile_rgba8(r, tx, ty, tmp);
	plat_gpu_res_upload_tile(res, b, s, tmp);
	rc->slots[si] = (RecipeSlot){ l->id, r->hash, 0, tx, ty, 0, 0, b, s, ++rc->clock, true };
	rc->used++;
	*out_buf = b; *out_slot = s;
	return true;
}
