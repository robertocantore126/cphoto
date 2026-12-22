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

/* ---- tile by tile, when something reads it (raster_defer.h) ---- */

#define DEFER_MIN_PX (1 << 20) /* below it is done at once, on the GPU when there is one */

typedef struct { Surface src; WarpJob j; Rect target; PixelFormat fmt; } WarpCtx;

static void warp_ctx_free(void *p) { WarpCtx *c = p; surface_free(&c->src); xfree(c); }

static void warp_tile(void *p, int tx, int ty, uint8_t *out) {
	const WarpCtx *c = p;
	size_t bytes = (size_t)TILE_SIZE * TILE_SIZE * (size_t)pf_bpp(c->fmt);
	memset(out, 0, bytes);
	Rect r = rect_isect(tile_rect(tx, ty), c->target);
	if (rect_is_empty(r)) return;
	WarpTileOut o;
	WarpJob j = c->j;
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

static void warp_defer(Surface *dst, const WarpJob *job, Rect target) {
	WarpCtx *c = xcalloc(1, sizeof *c);
	surface_clone(&c->src, job->src);
	c->j = *job; c->target = target; c->fmt = dst->fmt;
	TileRecipe *r = tile_recipe_new(warp_tile, warp_ctx_free, c, false);
	r->mini = warp_mini; r->rough = ROUGH_COUNTED;
	for (int ty = tile_of(target.y0); ty <= tile_of(target.y1 - 1); ty++)
		for (int tx = tile_of(target.x0); tx <= tile_of(target.x1 - 1); tx++) {
			Rect foot = ops_warp_tile_footprint(job, rect_isect(tile_rect(tx, ty), target));
			if (rect_is_empty(foot) || !surface_has_tiles_in(job->src, foot)) continue;
			surface_put_tile(dst, tx, ty, tile_new_deferred(surface_tile_bytes(dst), r, tx, ty));
		}
	tile_recipe_release(r);
	dst->may_defer = true;
	defer_fill(dst);
}

static void warp_impl(Surface *dst, const Surface *src, Rect src_rect, const Homography *h_in, InterpMode interp,
	const Rect *clip, bool crop_bilinear, const Rect *canvas, int64_t defer_min) {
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
	Homography inv;
	if (!homography_inverse(&h, &inv)) goto done;
	double corners[4][2];
	int sxs[4] = { src_rect.x0, src_rect.x1, src_rect.x1, src_rect.x0 };
	int sys[4] = { src_rect.y0, src_rect.y0, src_rect.y1, src_rect.y1 };
	for (int i = 0; i < 4; i++) homography_apply(&h, (double)sxs[i], (double)sys[i], &corners[i][0], &corners[i][1]);
	double pxs[4] = { src_rect.x0 - 1.0, src_rect.x1 + 1.0, src_rect.x1 + 1.0, src_rect.x0 - 1.0 };
	double pys[4] = { src_rect.y0 - 1.0, src_rect.y0 - 1.0, src_rect.y1 + 1.0, src_rect.y1 + 1.0 };
	double max_fw = 0.0;
	bool all_pos = true, all_neg = true;
	for (int i = 0; i < 4; i++) {
		double fw = homography_w(&h, pxs[i], pys[i]);
		if (fw <= 0.0) all_pos = false;
		if (fw >= 0.0) all_neg = false;
		if (fabs(fw) > max_fw) max_fw = fabs(fw);
	}
	bool has_side = all_pos || all_neg;
	double side = all_pos ? 1.0 : -1.0, w_lo = max_fw > 0.0 ? 1.0 / max_fw : 0.0;
	bool has_front = !has_side;
	double front = 1.0;
	if (has_front) {
		if (clip) {
			bool cp = true, cn = true;
			int cxs[4] = { clip->x0, clip->x1, clip->x1, clip->x0 }, cys[4] = { clip->y0, clip->y0, clip->y1, clip->y1 };
			for (int i = 0; i < 4; i++) {
				double w = homography_w(&inv, cxs[i], cys[i]);
				if (w <= 0.0) cp = false; if (w >= 0.0) cn = false;
			}
			front = cp ? 1.0 : cn ? -1.0 : ops_front_side(&h, src_rect.x0, src_rect.y0, src_rect.x1, src_rect.y1);
		} else {
			front = ops_front_side(&h, src_rect.x0, src_rect.y0, src_rect.x1, src_rect.y1);
		}
	}
	Rect bounds, target;
	bool has_b = ops_corner_bounds(corners, &bounds);
	if (clip && has_b && has_side) target = rect_isect(bounds, *clip);
	else if (clip) target = *clip;
	else if (has_b) target = bounds;
	else goto done;
	if (rect_is_empty(target)) goto done;
	if (defer_min >= 0 && has_side && (int64_t)rect_w(target) * rect_h(target) >= defer_min) {
		WarpJob job = { cur, src_rect, inv, interp, has_side, has_front, false, side, w_lo, front, pf_channels(fmt), pf_channels(fmt) - 1, 0, NULL, NULL, { 0 } };
		warp_defer(dst, &job, target);
		goto done;
	}
	if (!crop_bilinear && !interrupt_cancelled(ops_get_interrupt()) &&
		warp_try_gpu(dst, cur, src_rect, target, &inv, interp, has_front, front))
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
	int n = pf_channels(fmt), a = n - 1;
	int group = imax(par_threads() * 2, 1);
	WarpTileOut *chunk = xmalloc((size_t)group * sizeof(WarpTileOut));
	Interrupt intr = ops_get_interrupt();
	for (int b0 = 0; b0 < nt; b0 += group) {
		if (interrupt_cancelled(intr)) break;
		int cnt = imin(group, nt - b0);
		WarpJob job = { cur, src_rect, inv, interp, has_side, has_front, crop_bilinear, side, w_lo, front, n, a, b0, tiles, chunk, intr };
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
	if (!dst->may_defer && !(fmt.sample == SAMPLE_U8 && fmt.alpha && (fmt.mode == MODE_RGB || fmt.mode == MODE_GRAYSCALE) && dst->def[0] == 0.0f && dst->def[pf_channels(fmt) - 1] == 0.0f)) surface_prune(dst);
	if (!rect_is_empty(warp_cb) && !interrupt_cancelled(ops_get_interrupt())) surface_bounds_set(dst, warp_cb);
	PC_ZONE_END();
}

void op_warp_surface(Surface *dst, const Surface *src, Rect src_rect, const Homography *h, InterpMode interp) {
	warp_impl(dst, src, src_rect, h, interp, NULL, false, NULL, -1);
}

void op_warp_surface_clipped(Surface *dst, const Surface *src, Rect src_rect, const Homography *h, InterpMode interp, Rect clip) {
	warp_impl(dst, src, src_rect, h, interp, &clip, false, NULL, -1);
}

void op_warp_surface_clipped_for_crop(Surface *dst, const Surface *src, Rect src_rect, const Homography *h, InterpMode interp, Rect clip) {
	warp_impl(dst, src, src_rect, h, interp, &clip, true, NULL, -1);
}

void op_warp_surface_clipped_for_crop_in_canvas(Surface *dst, const Surface *src, Rect src_rect, const Homography *h, InterpMode interp, Rect clip, Rect canvas) {
	warp_impl(dst, src, src_rect, h, interp, &clip, true, &canvas, -1);
}

void op_warp_surface_deferred(Surface *dst, const Surface *src, Rect src_rect, const Homography *h, InterpMode interp, bool small_too) {
	warp_impl(dst, src, src_rect, h, interp, NULL, false, NULL, small_too ? 0 : DEFER_MIN_PX);
}
