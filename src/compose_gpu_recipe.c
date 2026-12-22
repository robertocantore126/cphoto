/* A layer drawn from its recipe by the graphics card (compose_gpu_recipe.h). */
#define PC_MEM_TAG MEM_CACHE
#include "compose_gpu_recipe.h"
#include "compose_view_tiles.h"
#include "raster.h"
#include "raster_defer.h"
#include "job.h"
#include "spill.h"
#include "plat.h"
#include "trace/trace.h"
#include <math.h>
#include <string.h>

#define REC_MAX_GRID 1024
#define REC_MAX_BLUR 96 /* samples a blur reaches to one side; a wider one works on a coarser grid */

typedef struct {
	uint64_t recipe, stamp;
	int step, vx, vy, ox, oy;
	uint32_t buf, slot;
	bool blocks, used;
} RecipeSlot;

struct GpuRecipeCache {
	PlatGpuRecipe *gpu;
	RecipeSlot *slots;
	int max_slots, used, last;
	uint64_t batch;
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

static void slot_free(GpuRecipeCache *rc, struct PlatGpuRes *res, RecipeSlot *s) {
	if (!s->used) return;
	if (res) plat_gpu_res_free_slot(res, s->buf, s->slot);
	s->used = false;
	rc->used--;
}

void gpu_recipe_cache_clear(GpuRecipeCache *rc, struct PlatGpuRes *res) {
	if (rc) for (int i = 0; i < rc->max_slots; i++) slot_free(rc, res, &rc->slots[i]);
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
void gpu_recipe_batch(GpuRecipeCache *rc) { if (rc) rc->batch++; }

static void mini_one(void *vp, int i) { (void)tile_mini(((Tile **)vp)[i]); }

void surface_minis_make(const Surface *s, Rect r) {
	r = rect_isect(r, surface_tile_bounds(s));
	if (s->count == 0 || rect_is_empty(r)) return;
	int tx0 = tile_of(r.x0), ty0 = tile_of(r.y0), tx1 = tile_of(r.x1 - 1), ty1 = tile_of(r.y1 - 1), n = 0;
	Tile **v = (Tile **)pc_alloc(sizeof(Tile *) * (size_t)(tx1 - tx0 + 1) * (size_t)(ty1 - ty0 + 1), MEM_SCRATCH);
	for (int ty = ty0; ty <= ty1; ty++) for (int tx = tx0; tx <= tx1; tx++) {
		Tile *t = surface_tile_get(s, tx, ty);
		if (t && !t->mini) v[n++] = t;
	}
	if (n > 0) par_for(n, mini_one, v);
	pc_free(v);
}

static uint8_t *ensure_scratch(GpuRecipeCache *rc, size_t bytes) {
	if (rc->rgba_cap < bytes) {
		pc_free(rc->rgba_scratch);
		rc->rgba_scratch = (uint8_t *)pc_alloc(bytes, MEM_SCRATCH);
		rc->rgba_cap = bytes;
	}
	return rc->rgba_scratch;
}

typedef struct { const Surface *s; Rect sb; int ox, oy, w, h; float step; uint8_t *out; } BaseGrid;

/* 32 rows: sample (x, y) is the pixel at (ox + x * step, oy + y * step). */
static void base_rows(void *vp, int band) {
	const BaseGrid *g = (const BaseGrid *)vp;
	int ltx = INT32_MIN, lty = 0;
	const uint8_t *mini = NULL;
	for (int py = band * 32; py < imin(g->h, band * 32 + 32); py++) {
		int ly = g->oy + (int)floorf((float)py * g->step);
		if (ly < g->sb.y0 || ly >= g->sb.y1) continue;
		int ty = tile_of(ly), my = (ly & 255) / MINI_STEP;
		uint8_t *row = g->out + (size_t)py * (size_t)g->w * 4u;
		for (int px = 0; px < g->w; px++) {
			int lx = g->ox + (int)floorf((float)px * g->step);
			if (lx < g->sb.x0 || lx >= g->sb.x1) continue;
			int tx = tile_of(lx);
			if (tx != ltx || ty != lty) {
				ltx = tx; lty = ty;
				Tile *t = surface_tile_get(g->s, tx, ty);
				mini = t ? tile_mini(t) : NULL;
			}
			if (mini) memcpy(row + (size_t)px * 4u, mini + ((size_t)my * MINI + (size_t)((lx & 255) / MINI_STEP)) * 4u, 4u);
		}
	}
}

static uint8_t *base_grid(GpuRecipeCache *rc, const Surface *s, int ox, int oy, int w, int h, float step) {
	size_t bytes = (size_t)w * (size_t)h * 4u;
	uint8_t *out = ensure_scratch(rc, bytes);
	memset(out, 0, bytes);
	if (s->count == 0) return out;
	surface_minis_make(s, rect_make(ox, oy, ox + (int)ceilf((float)w * step), oy + (int)ceilf((float)h * step)));
	BaseGrid g = { s, surface_tile_bounds(s), ox, oy, w, h, step, out };
	par_for((h + 31) / 32, base_rows, &g);
	return out;
}

static int blur_reach(const RecipeNode *n, float step) {
	if (n->kind == RECIPE_SURFACE_BLUR) return n->radius / step < 0.5f ? 0 : iclamp((int)lroundf(n->radius / step), 1, 24);
	if (n->kind == RECIPE_MOTION_BLUR) return n->distance / step < 0.5f ? 0 : imax(1, (int)ceilf(n->distance * 0.5f / step) + 1);
	if (n->kind == RECIPE_BOX_BLUR) return n->radius / step < 0.5f ? 0 : imax(1, (int)lroundf(n->radius / step));
	if (n->kind != RECIPE_GAUSSIAN_BLUR && n->kind != RECIPE_UNSHARP_MASK) return 0;
	if (n->radius / step < 0.25f) return 0;
	return imax(1, (int)ceilf(n->radius * 3.0f / step));
}

/* The samples the blurs after the last transform reach beyond what is asked for. */
static int chain_pad(const LayerRecipe *r, float step) {
	int pad = 0;
	for (int i = r->count - 1; i >= 0 && r->nodes[i].kind != RECIPE_TRANSFORM; i--) pad += blur_reach(&r->nodes[i], step);
	return pad;
}

static bool run_non_xform_node(GpuRecipeCache *rc, struct PlatGpuRes *res, GpuLutSlot *luts, uint64_t gen,
                               const RecipeNode *n, int buf_idx, int ox_l, int oy_l, int w, int h, float step) {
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
	case RECIPE_CAMERA_RAW:
		return plat_gpu_recipe_run_camera_raw(rc->gpu, buf_idx, w, h, n->raw);
	case RECIPE_SURFACE_BLUR: {
		if (n->radius / step < 0.5f) return true;
		st.kind = GPU_RECIPE_SURFACE_BLUR;
		st.p[0] = n->radius / step; st.p[1] = n->threshold;
		st.ax0 = (int)ceilf((float)(n->dom.x0 - ox_l) / step); st.ay0 = (int)ceilf((float)(n->dom.y0 - oy_l) / step);
		st.ax1 = (int)floorf((float)(n->dom.x1 - 1 - ox_l) / step); st.ay1 = (int)floorf((float)(n->dom.y1 - 1 - oy_l) / step);
		return plat_gpu_recipe_run_step(rc->gpu, buf_idx, w, h, ox_l, oy_l, step, &st);
	}
	case RECIPE_MOTION_BLUR: {
		if (n->distance / step < 0.5f) return true;
		st.kind = GPU_RECIPE_MOTION_BLUR;
		st.p[0] = n->angle; st.p[1] = n->distance / step;
		st.ax0 = (int)ceilf((float)(n->dom.x0 - ox_l) / step); st.ay0 = (int)ceilf((float)(n->dom.y0 - oy_l) / step);
		st.ax1 = (int)floorf((float)(n->dom.x1 - 1 - ox_l) / step); st.ay1 = (int)floorf((float)(n->dom.y1 - 1 - oy_l) / step);
		return plat_gpu_recipe_run_step(rc->gpu, buf_idx, w, h, ox_l, oy_l, step, &st);
	}
	case RECIPE_GAUSSIAN_BLUR:
	case RECIPE_BOX_BLUR:
	case RECIPE_UNSHARP_MASK: {
		int r = blur_reach(n, step);
		if (r <= 0) return true;
		st.kind = n->kind == RECIPE_BOX_BLUR ? GPU_RECIPE_BOX_BLUR : n->kind == RECIPE_UNSHARP_MASK ? GPU_RECIPE_UNSHARP_MASK : GPU_RECIPE_BLUR;
		st.blur_r = r;
		st.p[0] = n->radius / step;
		st.p[1] = n->amount / 100.0f;
		st.p[2] = n->threshold / 255.0f;
		/* the samples that lie on dom: beyond them the edge is repeated, as the filter does */
		st.ax0 = (int)ceilf((float)(n->dom.x0 - ox_l) / step); st.ay0 = (int)ceilf((float)(n->dom.y0 - oy_l) / step);
		st.ax1 = (int)floorf((float)(n->dom.x1 - 1 - ox_l) / step); st.ay1 = (int)floorf((float)(n->dom.y1 - 1 - oy_l) / step);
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
		RecipeKind rk = r->nodes[i].kind;
		if (rk == RECIPE_TRANSFORM || rk == RECIPE_RADIAL_BLUR || rk == RECIPE_DISTORT || rk == RECIPE_LIQUIFY) { xf = i; break; }
	}
	if (xf < 0) {
		if (!plat_gpu_recipe_upload(rc->gpu, buf_idx, base_grid(rc, &r->base, ox_l, oy_l, w, h, step), w, h)) return false;
		for (int i = 0; i < n_nodes; i++) {
			if (!run_non_xform_node(rc, res, luts, gen, &r->nodes[i], buf_idx, ox_l, oy_l, w, h, step)) return false;
		}
		return true;
	}
	const RecipeNode *xn = &r->nodes[xf];
	if (xn->kind == RECIPE_LIQUIFY) {
		Rect sb = xn->dom;
		float sstep = fmaxf((float)MINI_STEP, (float)imax(rect_w(sb), rect_h(sb)) / 512.0f);
		int sw = imax(1, (int)ceilf((float)rect_w(sb) / sstep)), sh = imax(1, (int)ceilf((float)rect_h(sb) / sstep));
		if (!eval_chain_gpu(rc, res, luts, gen, r, xf, buf_idx + 1, sb.x0, sb.y0, sw, sh, sstep)) return false;
		if (!plat_gpu_recipe_run_liquify(rc->gpu, buf_idx + 1, sw, sh, sb.x0, sb.y0, sstep, buf_idx, w, h, ox_l, oy_l, step,
		                                 sb.x0, sb.y0, xn->disp, xn->disp_gw, xn->disp_gh, xn->disp_cell)) return false;
		for (int i = xf + 1; i < n_nodes; i++)
			if (!run_non_xform_node(rc, res, luts, gen, &r->nodes[i], buf_idx, ox_l, oy_l, w, h, step)) return false;
		return true;
	}
	if (xn->kind == RECIPE_DISTORT) {
		Rect sb = xn->dom;
		float sstep = fmaxf((float)MINI_STEP, (float)imax(rect_w(sb), rect_h(sb)) / 512.0f);
		int sw = imax(1, (int)ceilf((float)rect_w(sb) / sstep)), sh = imax(1, (int)ceilf((float)rect_h(sb) / sstep));
		if (!eval_chain_gpu(rc, res, luts, gen, r, xf, buf_idx, ox_l, oy_l, w, h, step)) return false; /* its transparency stays */
		if (!eval_chain_gpu(rc, res, luts, gen, r, xf, buf_idx + 1, sb.x0, sb.y0, sw, sh, sstep)) return false;
		GpuRecipeStep st = { .kind = GPU_RECIPE_DISTORT, .flags = xn->sub_kind, .blend = xn->mode, .blur_r = xn->quality,
			.sx0 = sb.x0, .sy0 = sb.y0, .sx1 = sb.x1, .sy1 = sb.y1, .lut_idx = (uint32_t)xn->seed,
			.p = { xn->sub_kind == 0 ? xn->angle : xn->amount, 0, 0, 0 },
			.ex = { 0, 0, (float)xn->edge, 0 } };
		if (xn->sub_kind == 5) {
			st.p[1] = xn->shear_y[0]; st.p[2] = xn->shear_y[1]; st.p[3] = xn->shear_y[2];
			st.ex[0] = xn->shear_y[3]; st.ex[1] = xn->shear_y[4];
		} else if (xn->sub_kind == 6) {
			st.p[1] = (float)xn->waves; st.p[2] = xn->wl_min; st.p[3] = xn->wl_max;
			st.ex[0] = xn->amp_min; st.ex[1] = xn->amp_max;
		} else if (xn->sub_kind == 7) {
			st.p[1] = (float)xn->waves;
		} else if (xn->sub_kind == 8) {
			st.p[1] = xn->dx; st.p[2] = xn->dy; st.p[3] = xn->stretch ? 1.0f : 0.0f;
		}
		if (!plat_gpu_recipe_run_transform(rc->gpu, buf_idx + 1, sw, sh, sb.x0, sb.y0, sstep, buf_idx, w, h, ox_l, oy_l, step, &st)) return false;
		for (int i = xf + 1; i < n_nodes; i++)
			if (!run_non_xform_node(rc, res, luts, gen, &r->nodes[i], buf_idx, ox_l, oy_l, w, h, step)) return false;
		return true;
	}
	if (xn->kind == RECIPE_RADIAL_BLUR) {
		Rect sb = xn->dom;
		float sstep = fmaxf((float)MINI_STEP, (float)imax(rect_w(sb), rect_h(sb)) / 512.0f);
		int sw = imax(1, (int)ceilf((float)rect_w(sb) / sstep)), sh = imax(1, (int)ceilf((float)rect_h(sb) / sstep));
		if (!eval_chain_gpu(rc, res, luts, gen, r, xf, buf_idx, ox_l, oy_l, w, h, step)) return false; /* its transparency stays */
		if (!eval_chain_gpu(rc, res, luts, gen, r, xf, buf_idx + 1, sb.x0, sb.y0, sw, sh, sstep)) return false;
		GpuRecipeStep st = { .kind = GPU_RECIPE_RADIAL_BLUR, .blend = xn->mode,
			.flags = xn->quality == 0 ? 16 : xn->quality == 2 ? 96 : 40,
			.p = { (float)sb.x0 + (float)rect_w(sb) * xn->cx, (float)sb.y0 + (float)rect_h(sb) * xn->cy, fclamp(xn->amount, 0.0f, 100.0f), 0 } };
		if (!plat_gpu_recipe_run_transform(rc->gpu, buf_idx + 1, sw, sh, sb.x0, sb.y0, sstep, buf_idx, w, h, ox_l, oy_l, step, &st)) return false;
		for (int i = xf + 1; i < n_nodes; i++)
			if (!run_non_xform_node(rc, res, luts, gen, &r->nodes[i], buf_idx, ox_l, oy_l, w, h, step)) return false;
		return true;
	}
	Rect sb = backproject_grid(xn, ox_l, oy_l, w, h, step);
	if (rect_is_empty(sb)) {
		uint8_t *tmp = ensure_scratch(rc, (size_t)w * (size_t)h * 4u);
		memset(tmp, 0, (size_t)w * (size_t)h * 4u);
		if (!plat_gpu_recipe_upload(rc->gpu, buf_idx, tmp, w, h)) return false;
	} else {
		int pad_src = 0;
		for (int i = xf - 1; i >= 0 && r->nodes[i].kind != RECIPE_TRANSFORM; i--) {
			if (r->nodes[i].kind == RECIPE_GAUSSIAN_BLUR || r->nodes[i].kind == RECIPE_UNSHARP_MASK) pad_src += (int)ceilf(r->nodes[i].radius * 3.0f);
			else if (r->nodes[i].kind == RECIPE_BOX_BLUR || r->nodes[i].kind == RECIPE_SURFACE_BLUR) pad_src += (int)ceilf(r->nodes[i].radius);
			else if (r->nodes[i].kind == RECIPE_MOTION_BLUR) pad_src += (int)ceilf(r->nodes[i].distance * 0.5f) + 1;
		}
		/* as many source samples as the result can show, no finer than the small copies */
		float sstep = fmaxf((float)MINI_STEP, (float)imax(rect_w(sb), rect_h(sb)) / (1.5f * (float)imax(w, h)));
		sstep = fmaxf(sstep, (float)pad_src / (float)REC_MAX_BLUR);
		sb.x0 -= pad_src; sb.y0 -= pad_src; sb.x1 += pad_src; sb.y1 += pad_src;
		sstep = fmaxf(sstep, (float)imax(rect_w(sb), rect_h(sb)) / (float)(REC_MAX_GRID - 2));
		int sw = (int)ceilf((float)rect_w(sb) / sstep) + 1, sh = (int)ceilf((float)rect_h(sb) / sstep) + 1;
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

/* The slot that holds this tile (hit), or one to fill; -1: every slot is in the batch being planned. */
static int find_slot(GpuRecipeCache *rc, struct PlatGpuRes *res, const RecipeSlot *k, bool *hit) {
	int lru = -1;
	*hit = false;
	for (int n = 0; n < rc->max_slots; n++) {
		int i = (rc->last + n) % rc->max_slots; /* the canvas tiles of one view tile ask one after the other */
		RecipeSlot *s = &rc->slots[i];
		if (!s->used) { if (lru < 0 || rc->slots[lru].used) lru = i; continue; }
		if (s->recipe == k->recipe && s->vx == k->vx && s->vy == k->vy && s->step == k->step && s->ox == k->ox && s->oy == k->oy && s->blocks == k->blocks) {
			s->stamp = rc->batch;
			rc->last = i;
			*hit = true;
			return i;
		}
		if (s->stamp < rc->batch && (lru < 0 || (rc->slots[lru].used && s->stamp < rc->slots[lru].stamp))) lru = i;
	}
	if (lru >= 0 && rc->slots[lru].used) { slot_free(rc, res, &rc->slots[lru]); PC_COUNT(C_RECIPE_EVICT, 1); }
	return lru;
}

static bool eval_tile(GpuRecipeCache *rc, struct PlatGpuRes *res, GpuLutSlot *luts, uint64_t gen, const LayerRecipe *r, const RecipeSlot *k) {
	float step = (float)k->step;
	int mid = k->step < 16 ? k->step / 2 : 0; /* the real picture: the mean of each step x step pixels, further out the first of them */
	int pad = chain_pad(r, step), x0 = k->vx * TILE_SIZE * k->step - k->ox + mid, y0 = k->vy * TILE_SIZE * k->step - k->oy + mid, blk = k->blocks ? TILE_SIZE / k->step : TILE_SIZE;
	if (pad <= REC_MAX_BLUR) {
		int w = TILE_SIZE + 2 * pad;
		return eval_chain_gpu(rc, res, luts, gen, r, r->count, 0, x0 - pad * k->step, y0 - pad * k->step, w, w, step) &&
			plat_gpu_recipe_store_slot(rc->gpu, 0, w, w, pad, pad, blk, k->buf, k->slot);
	}
	/* a wide blur has nothing fine in it: on a coarser grid, then spread out again */
	int m = 2;
	while (chain_pad(r, step * (float)m) > REC_MAX_BLUR) m *= 2;
	float cs = step * (float)m;
	int cp = chain_pad(r, cs) + 1, w = TILE_SIZE / m + 2 * cp + 1, cx = x0 - cp * k->step * m, cy = y0 - cp * k->step * m;
	if (w > REC_MAX_GRID) return false;
	GpuRecipeStep st = { .kind = GPU_RECIPE_TRANSFORM, .inv_m = { 1, 0, 0, 0, 1, 0, 0, 0, 1 }, .front = 1.0f, .flags = 1,
		.sx0 = -(1 << 24), .sy0 = -(1 << 24), .sx1 = 1 << 24, .sy1 = 1 << 24 };
	return eval_chain_gpu(rc, res, luts, gen, r, r->count, 1, cx, cy, w, w, cs) &&
		plat_gpu_recipe_run_transform(rc->gpu, 1, w, w, cx, cy, cs, 0, TILE_SIZE, TILE_SIZE, x0, y0, step, &st) &&
		plat_gpu_recipe_store_slot(rc->gpu, 0, TILE_SIZE, TILE_SIZE, 0, 0, blk, k->buf, k->slot);
}

bool gpu_recipe_view_tile(GpuRecipeCache *rc, struct PlatGpuRes *res, GpuLutSlot *luts, uint64_t gen,
                          const LayerRecipe *r, int ox, int oy, int vx, int vy, int step, bool blocks,
                          uint32_t *out_buf, uint32_t *out_slot) {
	if (!rc || !res || !luts || !r || r->count == 0 || step < GPU_RECIPE_MIN_STEP) return false;
	RecipeSlot k = { .recipe = r->hash, .stamp = rc->batch, .step = step, .vx = vx, .vy = vy, .ox = ox, .oy = oy, .blocks = blocks, .used = true };
	bool hit;
	int i = find_slot(rc, res, &k, &hit);
	if (hit) { PC_COUNT(C_RECIPE_HIT, 1); *out_buf = rc->slots[i].buf; *out_slot = rc->slots[i].slot; return true; }
	PC_COUNT(C_RECIPE_MISS, 1);
	if (i < 0 || (!rc->gpu && !(rc->gpu = plat_gpu_recipe_create(res)))) return false;
	if (!plat_gpu_res_alloc_slot(res, &k.buf, &k.slot)) return false;
	PC_ZONE_BEGIN("gpu.recipe_eval", CAT_GPU);
	bool ok = eval_tile(rc, res, luts, gen, r, &k);
	PC_ZONE_END();
	if (!ok) { plat_gpu_res_free_slot(res, k.buf, k.slot); return false; }
	rc->slots[i] = k;
	rc->used++;
	rc->last = i;
	*out_buf = k.buf; *out_slot = k.slot;
	return true;
}

bool gpu_recipe_entry(GpuRecipeCache *rc, GpuMipCache *mc, struct PlatGpuRes *res, GpuLutSlot *luts, uint32_t pool_id, uint64_t gen,
                      const Layer *l, int tx, int ty, int step, GpuResEntry *e) {
	if (!compose_layer_approx_ok(l, step) || !compose_layer_tile_waits(l, tx, ty)) return false;
	int sh = view_step_to_shift(step);
	LayerRecipe *r = layer_recipe_hold(l);
	uint32_t buf = 0, slot = 0;
	bool ok = gpu_recipe_view_tile(rc, res, luts, gen, r, l->ox, l->oy, tx >> sh, ty >> sh, step, true, &buf, &slot);
	layer_recipe_release(r);
	if (ok) {
		e->op = GPU_OP_RASTER; e->buf = buf; e->slot = slot;
		e->pad[0] = (uint32_t)(((ty & (step - 1)) * step + (tx & (step - 1))) << 8 | sh);
	} else if (((l->ox | l->oy) & (TILE_SIZE - 1)) == 0) ok = gpu_mip_ensure(mc, res, pool_id, gen, &l->pixels, tx - (l->ox >> 8), ty - (l->oy >> 8), step, e);
	if (!ok) return false;
	e->flags |= CG_FLAG_MIP;
	layer_recipe_shown(l);
	return true;
}
