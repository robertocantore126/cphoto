/* Whole surfaces through a homography: on the GPU, on every core, or tile by tile when something reads them. */
#define PC_MEM_TAG MEM_SCRATCH
#include "ops_warp.h"
#include "job.h"
#include "plat.h"
#include "raster_defer.h"
#include "trace/trace.h"
#include <math.h>
#include <string.h>

static bool warp_try_gpu(Surface *dst, const Surface *cur, Rect src_rect, Rect target,
	const Homography *inv, InterpMode interp, bool has_front, double front) {
	if (!CPHOTO_SW(CPHOTO_GPU_FILTERS) || cur->fmt.mode != MODE_RGB || !cur->fmt.alpha) return false;
	uint64_t sn = (uint64_t)rect_w(src_rect) * (uint64_t)rect_h(src_rect);
	uint64_t dn = (uint64_t)rect_w(target) * (uint64_t)rect_h(target);
	if (dn < (256u << 10) || sn > (32u << 20) || dn > (32u << 20)) return false;
	if (!surface_has_tiles_in(cur, src_rect)) return true;
	PlatGpu *g = plat_gpu_shared();
	if (!g) return false;
	float *in_rgba = xmalloc_try((size_t)sn * 4 * sizeof(float));
	float *out_rgba = xmalloc_try((size_t)dn * 4 * sizeof(float));
	if (!in_rgba || !out_rgba) { xfree(in_rgba); xfree(out_rgba); return false; }
	surface_read_rgba_region(cur, src_rect, in_rgba);
	double mx = (target.x0 + target.x1) * 0.5, my = (target.y0 + target.y1) * 0.5, ox, oy, dx0, dx1, dy0, dy1;
	homography_apply(inv, mx, my, &ox, &oy);
	homography_apply(inv, mx + 1.0, my, &dx0, &dx1);
	homography_apply(inv, mx, my + 1.0, &dy0, &dy1);
	double fu = fabs(dx0 - ox) + fabs(dy0 - ox), fv = fabs(dx1 - oy) + fabs(dy1 - oy);
	PlatGpuWarpParams wp = {
		src_rect.x0, src_rect.y0, rect_w(src_rect), rect_h(src_rect),
		target.x0, target.y0, rect_w(target), rect_h(target),
		{ (float)inv->m[0], (float)inv->m[1], (float)inv->m[2], (float)inv->m[3], (float)inv->m[4],
		  (float)inv->m[5], (float)inv->m[6], (float)inv->m[7], (float)inv->m[8] },
		(float)((isfinite(fu) && fu > 1e-12) ? fu : 1.0),
		(float)((isfinite(fv) && fv > 1e-12) ? fv : 1.0),
		has_front ? (float)front : 0.0f, (int)interp
	};
	PC_ZONE_BEGIN("ops.transform.gpu", CAT_CPU);
	bool ok = plat_gpu_warp(g, &wp, in_rgba, out_rgba);
	PC_ZONE_END();
	if (ok) {
		surface_write_rgba_region(dst, target, out_rgba);
		surface_prune(dst);
	}
	xfree(out_rgba);
	xfree(in_rgba);
	return ok;
}

/* ---- where it goes ---- */

/* job: everything but src and the tiles, for the content box src_rect; target: the pixels it can reach. False: none. */
static bool warp_plan(WarpJob *job, Rect *target, const Homography *h, Rect src_rect, InterpMode interp, const Rect *clip, int n) {
	*job = (WarpJob){ .src_rect = src_rect, .interp = interp, .side = 1.0, .front = 1.0, .n = n, .a = n - 1 };
	if (rect_is_empty(src_rect) || !homography_inverse(h, &job->inv)) return false;
	double corners[4][2];
	int sxs[4] = { src_rect.x0, src_rect.x1, src_rect.x1, src_rect.x0 };
	int sys[4] = { src_rect.y0, src_rect.y0, src_rect.y1, src_rect.y1 };
	for (int i = 0; i < 4; i++) homography_apply(h, (double)sxs[i], (double)sys[i], &corners[i][0], &corners[i][1]);
	double pxs[4] = { src_rect.x0 - 1.0, src_rect.x1 + 1.0, src_rect.x1 + 1.0, src_rect.x0 - 1.0 };
	double pys[4] = { src_rect.y0 - 1.0, src_rect.y0 - 1.0, src_rect.y1 + 1.0, src_rect.y1 + 1.0 };
	double max_fw = 0.0;
	bool all_pos = true, all_neg = true;
	for (int i = 0; i < 4; i++) {
		double fw = homography_w(h, pxs[i], pys[i]);
		if (fw <= 0.0) all_pos = false;
		if (fw >= 0.0) all_neg = false;
		if (fabs(fw) > max_fw) max_fw = fabs(fw);
	}
	job->has_side = all_pos || all_neg;
	job->has_front = !job->has_side;
	job->side = all_pos ? 1.0 : -1.0;
	job->w_lo = max_fw > 0.0 ? 1.0 / max_fw : 0.0;
	if (job->has_front) {
		bool cp = clip != NULL, cn = cp;
		if (clip) {
			int cxs[4] = { clip->x0, clip->x1, clip->x1, clip->x0 }, cys[4] = { clip->y0, clip->y0, clip->y1, clip->y1 };
			for (int i = 0; i < 4; i++) {
				double w = homography_w(&job->inv, cxs[i], cys[i]);
				if (w <= 0.0) cp = false; if (w >= 0.0) cn = false;
			}
		}
		job->front = cp ? 1.0 : cn ? -1.0 : ops_front_side(h, src_rect.x0, src_rect.y0, src_rect.x1, src_rect.y1);
	}
	Rect bounds;
	bool has_b = ops_corner_bounds(corners, &bounds);
	if (clip && has_b && job->has_side) *target = rect_isect(bounds, *clip);
	else if (clip) *target = *clip;
	else if (has_b) *target = bounds;
	else return false;
	return !rect_is_empty(*target);
}

/* ---- tile by tile, when something reads it (raster_defer.h) ---- */

/* j and target: for the box the content of src is known to lie in. The exact one, box, is worked out only for the
 * tiles near its edge: the others come out the same either way. src: the content made smaller by f (1: as it was). */
typedef struct { Surface src; SurfaceBox *box; double f; Homography h; WarpJob j; Rect target; PixelFormat fmt; } WarpCtx;

static void warp_ctx_free(void *p) { WarpCtx *c = p; surface_box_release(c->box); surface_free(&c->src); xfree(c); }

static bool warp_job_for(const WarpCtx *c, Rect r, WarpJob *j, Rect *target) {
	*j = c->j; *target = c->target;
	Rect q = rect_isect(r, c->target), s;
	if (rect_is_empty(q) || rect_is_empty(s = ops_warp_tile_footprint(&c->j, q))) return false;
	int k = 4 + 2 * imax(rect_w(s), rect_h(s)) / imax(rect_w(q), rect_h(q));
	Rect need = rect_make((int)floor((s.x0 - k) / c->f), (int)floor((s.y0 - k) / c->f), (int)ceil((s.x1 + k) / c->f), (int)ceil((s.y1 + k) / c->f));
	if (surface_box_holds(c->box, need)) return true;
	Rect e = surface_box_exact(c->box);
	return warp_plan(j, target, &c->h, c->f != 1.0 ? op_scaled_rect(e, c->f, c->f) : e, c->j.interp, NULL, c->j.n);
}

static void warp_tile(void *p, int tx, int ty, uint8_t *out) {
	const WarpCtx *c = p;
	size_t bytes = (size_t)TILE_SIZE * TILE_SIZE * (size_t)pf_bpp(c->fmt);
	memset(out, 0, bytes);
	Rect r = tile_rect(tx, ty), target;
	WarpJob j;
	if (!warp_job_for(c, r, &j, &target)) return;
	r = rect_isect(r, target);
	if (rect_is_empty(r)) return;
	WarpTileOut o;
	j.src = &c->src; j.tiles = &r; j.out = &o;
	ops_warp_tile_worker(&j, 0);
	Tile *t = o.tile;
	Surface one;
	float def[MAX_CHANNELS] = { 0 };
	surface_init(&one, c->fmt, def);
	if (!t && o.buf) { surface_write_region(&one, r, o.buf); xfree(o.buf); t = surface_tile_get(&one, tx, ty); }
	if (t) { memcpy(out, tile_pin(t), bytes); tile_unpin(t); }
	if (o.tile) tile_release(o.tile);
	surface_free(&one);
}

static bool warp_from(const void *p, double x, double y, double *sx, double *sy) {
	const WarpCtx *c = p;
	if (x < c->target.x0 || y < c->target.y0 || x >= c->target.x1 || y >= c->target.y1 || homography_w(&c->j.inv, x, y) * c->j.side <= 0.0) return false;
	homography_apply(&c->j.inv, x, y, sx, sy);
	return *sx >= c->j.src_rect.x0 && *sy >= c->j.src_rect.y0 && *sx < c->j.src_rect.x1 && *sy < c->j.src_rect.y1;
}
static bool warp_mini(void *p, int tx, int ty, uint8_t *out) { mini_sample(&((WarpCtx *)p)->src, warp_from, p, tx, ty, out); return true; }

/* How long a pixel's side at the corners of r becomes: at most and at least. */
void ops_warp_stretch(const Homography *h, Rect r, double *most, double *least) {
	*most = 0.0; *least = 1e30;
	for (int i = 0; i < 4; i++) {
		double x = i & 1 ? r.x1 : r.x0, y = i & 2 ? r.y1 : r.y0, a[2], b[2], c[2];
		homography_apply(h, x, y, &a[0], &a[1]);
		homography_apply(h, x + 1.0, y, &b[0], &b[1]);
		homography_apply(h, x, y + 1.0, &c[0], &c[1]);
		double u = hypot(b[0] - a[0], b[1] - a[1]), v = hypot(c[0] - a[0], c[1] - a[1]);
		*most = fmax(*most, u + v); *least = fmin(*least, fmin(u, v));
	}
}

/* False: the picture crosses the horizon, and dst is not made. */
static bool warp_defer(Surface *dst, const Surface *src, SurfaceBox *box, const Homography *h_in, InterpMode interp) {
	float def[MAX_CHANNELS] = { 0 };
	Rect out = surface_box_outer(box), target;
	int n = pf_channels(src->fmt);
	Homography h = *h_in;
	WarpJob job;
	bool flat = fabs(h.m[6]) * (abs(out.x0) + abs(out.x1)) + fabs(h.m[7]) * (abs(out.y0) + abs(out.y1)) < 1e-6 * fabs(h.m[8]);
	if (!warp_plan(&job, &target, &h, out, interp, NULL, n)) { surface_init(dst, src->fmt, def); return true; }
	if (!job.has_side || (!flat && interp == INTERP_BICUBIC && ops_warp_reduction(&h, out, interp) < 0.75)) { /* where the edge is decides how */
		out = surface_box_exact(box);
		if (!warp_plan(&job, &target, &h, out, interp, NULL, n)) { surface_init(dst, src->fmt, def); return true; }
		if (!job.has_side) return false;
	}
	surface_init(dst, src->fmt, def);
	WarpCtx *c = xcalloc(1, sizeof *c);
	surface_clone(&c->src, src);
	c->box = surface_box_retain(box); c->f = ops_warp_reduction(&h, out, interp); c->fmt = src->fmt;
	if (c->f >= 0.5) c->f = 1.0;
	else {
		op_resize_surface_deferred(&c->src, c->f, c->f, RESAMPLE_BICUBIC, NULL);
		h = homography_mul(&h, &(Homography){{ 1.0 / c->f, 0, 0, 0, 1.0 / c->f, 0, 0, 0, 1.0 }});
		out = op_scaled_rect(out, c->f, c->f);
		if (!warp_plan(&job, &target, &h, out, interp, NULL, n)) { warp_ctx_free(c); return true; }
	}
	c->h = h; c->j = job; c->target = target;
	TileRecipe *r = tile_recipe_new(warp_tile, warp_ctx_free, c, false);
	r->mini = warp_mini; r->rough = ROUGH_COUNTED;
	for (int ty = tile_of(target.y0); ty <= tile_of(target.y1 - 1); ty++)
		for (int tx = tile_of(target.x0); tx <= tile_of(target.x1 - 1); tx++) {
			Rect foot = ops_warp_tile_footprint(&job, rect_isect(tile_rect(tx, ty), target));
			if (rect_is_empty(foot) || !surface_has_tiles_in(&c->src, foot)) continue;
			surface_put_tile(dst, tx, ty, tile_new_deferred(surface_tile_bytes(dst), r, tx, ty));
		}
	double most, least;
	ops_warp_stretch(&h, out, &most, &least);
	surface_defer_from(dst, &c->src, most, least);
	tile_recipe_release(r);
	surface_bounds_outer_set(dst, target);
	return true;
}

void ops_warp_box_deferred(Surface *dst, const Surface *src, SurfaceBox *box, const Homography *h, InterpMode interp) {
	PC_ZONE_BEGIN("ops.transform", CAT_CPU);
	Surface conv = { 0 };
	if (!src->fmt.alpha) {
		surface_clone(&conv, src);
		surface_defer_convert(&conv, pf_make(src->fmt.mode, src->fmt.sample, true));
		src = &conv;
	}
	surface_chain_cut(src);
	if (!warp_defer(dst, src, box, h, interp)) op_warp_surface(dst, src, surface_box_exact(box), h, interp);
	else defer_fill(dst);
	surface_free(&conv);
	PC_ZONE_END();
}

void op_warp_surface_deferred(Surface *dst, const Surface *src, const Homography *h, InterpMode interp) {
	SurfaceBox *box = surface_box_new(src, false);
	ops_warp_box_deferred(dst, src, box, h, interp);
	surface_box_release(box);
}

/* ---- at once ---- */

static void warp_impl(Surface *dst, const Surface *src, Rect src_rect, const Homography *h_in, InterpMode interp,
	const Rect *clip, bool crop_bilinear, const Rect *canvas) {
	PC_ZONE_BEGIN("ops.transform", CAT_CPU);
	{ TraceCaller tc = trace_caller_get(); PC_ZONE_NOTE("caller=%s layer=%lld", tc.caller ? tc.caller : "unknown", (long long)tc.id); }
	PixelFormat fmt = src->fmt;
	Surface converted = { 0 }, reduced = { 0 };
	bool has_conv = false, has_red = false;
	const Surface *cur = src;
	if (!fmt.alpha) {
		fmt = pf_make(fmt.mode, fmt.sample, true);
		surface_convert_format(&converted, src, fmt);
		cur = &converted;
		has_conv = true;
	}
	float def[MAX_CHANNELS] = { 0 };
	surface_init(dst, fmt, def);
	Rect warp_cb = { 0, 0, 0, 0 };
	if (rect_is_empty(src_rect) || (clip && rect_is_empty(*clip))) {
		if (has_conv) surface_free(&converted);
		PC_ZONE_END();
		return;
	}
	Homography h = *h_in;
	has_red = ops_warp_prereduce(&cur, &src_rect, &h, interp, clip, canvas, &reduced);
	WarpJob plan;
	Rect target;
	if (!warp_plan(&plan, &target, &h, src_rect, interp, clip, pf_channels(fmt))) goto done;
	if (!crop_bilinear && !interrupt_cancelled(ops_get_interrupt()) &&
		warp_try_gpu(dst, cur, src_rect, target, &plan.inv, interp, plan.has_front, plan.front))
		goto done;
	int tx0 = tile_of(target.x0), tx1 = tile_of(target.x1 - 1);
	int ty0 = tile_of(target.y0), ty1 = tile_of(target.y1 - 1);
	int ntiles = (tx1 - tx0 + 1) * (ty1 - ty0 + 1), nt = 0;
	Rect *tiles = xmalloc((size_t)ntiles * sizeof(Rect));
	for (int ty = ty0; ty <= ty1; ty++)
		for (int tx = tx0; tx <= tx1; tx++) {
			Rect tr = rect_isect(tile_rect(tx, ty), target);
			if (!rect_is_empty(tr)) tiles[nt++] = tr;
		}
	int group = imax(par_threads() * 2, 1);
	WarpTileOut *chunk = xmalloc((size_t)group * sizeof(WarpTileOut));
	Interrupt intr = ops_get_interrupt();
	for (int b0 = 0; b0 < nt; b0 += group) {
		if (interrupt_cancelled(intr)) break;
		int cnt = imin(group, nt - b0);
		WarpJob job = plan;
		job.src = cur; job.crop_bilinear = crop_bilinear; job.b0 = b0; job.tiles = tiles; job.out = chunk; job.intr = intr;
		{ PC_ZONE_BEGIN("ops.transform_warp", CAT_WORKER); par_for(cnt, ops_warp_tile_worker, &job); PC_ZONE_END(); }
		{ PC_ZONE_BEGIN("ops.transform_write", CAT_WORKER);
		for (int i = 0; i < cnt; i++) {
			if (chunk[i].tile) {
				if (!interrupt_cancelled(intr)) { surface_put_tile(dst, tile_of(chunk[i].r.x0), tile_of(chunk[i].r.y0), chunk[i].tile); warp_cb = rect_union(warp_cb, chunk[i].cb); }
				else tile_release(chunk[i].tile);
			} else if (chunk[i].buf) {
				if (!interrupt_cancelled(intr)) { surface_write_region(dst, chunk[i].r, chunk[i].buf); warp_cb = rect_union(warp_cb, chunk[i].cb); }
				xfree(chunk[i].buf);
			}
		}
		PC_ZONE_END(); }
		interrupt_progress(intr, (float)(b0 + cnt) / (float)nt);
	}
	xfree(chunk);
	xfree(tiles);
done:
	if (has_red) surface_free(&reduced);
	if (has_conv) surface_free(&converted);
	if (!(fmt.sample == SAMPLE_U8 && fmt.alpha && (fmt.mode == MODE_RGB || fmt.mode == MODE_GRAYSCALE) && dst->def[0] == 0.0f && dst->def[pf_channels(fmt) - 1] == 0.0f)) surface_prune(dst);
	if (!rect_is_empty(warp_cb) && !interrupt_cancelled(ops_get_interrupt())) surface_bounds_set(dst, warp_cb);
	PC_ZONE_END();
}

void op_warp_surface(Surface *dst, const Surface *src, Rect src_rect, const Homography *h, InterpMode interp) {
	warp_impl(dst, src, src_rect, h, interp, NULL, false, NULL);
}

void op_warp_surface_clipped(Surface *dst, const Surface *src, Rect src_rect, const Homography *h, InterpMode interp, Rect clip) {
	warp_impl(dst, src, src_rect, h, interp, &clip, false, NULL);
}

void op_warp_surface_clipped_for_crop(Surface *dst, const Surface *src, Rect src_rect, const Homography *h, InterpMode interp, Rect clip) {
	warp_impl(dst, src, src_rect, h, interp, &clip, true, NULL);
}

void op_warp_surface_clipped_for_crop_in_canvas(Surface *dst, const Surface *src, Rect src_rect, const Homography *h, InterpMode interp, Rect clip, Rect canvas) {
	warp_impl(dst, src, src_rect, h, interp, &clip, true, &canvas);
}
