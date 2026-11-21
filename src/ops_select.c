#define PC_MEM_TAG MEM_SCRATCH
#include "ops.h"
#include "job.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

static float color_dist_max4(const uint8_t a[4], const uint8_t b[4]) {
	int d0 = abs((int)a[0] - (int)b[0]), d1 = abs((int)a[1] - (int)b[1]);
	int d2 = abs((int)a[2] - (int)b[2]), d3 = abs((int)a[3] - (int)b[3]);
	return (float)imax(imax(d0, d1), imax(d2, d3));
}

static float wand_alpha(float dist, float tol, bool aa) {
	if (dist <= tol) return 1.0f;
	if (!aa) return 0.0f;
	float fringe = fmax2(1.0f, tol * 0.25f);
	if (dist < tol + fringe) return 1.0f - (dist - tol) / fringe;
	return 0.0f;
}

/* ---- H3: tiled scanline/BFS flood fill (no document-sized buffers) ---- */

typedef struct { int *pts; int n, cap; bool queued; } TileSeeds;

static void tseed_push(TileSeeds *ts, int lx, int ly) {
	if (ts->n == ts->cap) { ts->cap = ts->cap ? ts->cap * 2 : 64; ts->pts = xrealloc(ts->pts, (size_t)ts->cap * sizeof(int)); }
	ts->pts[ts->n++] = (ly << 8) | lx;
}

static Rect tiled_flood_fill(const Document *d, const Layer *l, bool all_layers, const uint8_t target[4],
	float tol, bool aa, Surface *out_mask, TileSeeds *seeds, int tw, int th, int *tq, int *tq_tail) {
	/* tq is a ring of tw * th entries: a tile is queued at most once at a time (TileSeeds.queued),
	 * but it can come back any number of times (a region winding across a tile edge), so the
	 * head and tail only grow and index the ring modulo its size */
	int w = d->w, h = d->h, tq_head = 0, nt = tw * th;
	Surface vis;
	float zero[1] = { 0.0f };
	surface_init(&vis, pf_make(MODE_GRAYSCALE, SAMPLE_U8, false), zero);
	uint8_t *src = xmalloc((size_t)TILE_SIZE * TILE_SIZE * 4);
	int *lq = xmalloc((size_t)TILE_SIZE * TILE_SIZE * sizeof(int));
	Rect touched = rect_make(0, 0, 0, 0);
	static const int dx[4] = { 1, -1, 0, 0 }, dy[4] = { 0, 0, 1, -1 };

	while (tq_head < *tq_tail) {
		int ti = tq[tq_head++ % nt];
		int tx = ti % tw, ty = ti / tw;
		TileSeeds *ts = &seeds[ti];
		ts->queued = false;
		if (ts->n == 0) continue;
		Rect tr = rect_isect(tile_rect(tx, ty), doc_bounds(d));
		int rw = rect_w(tr), rh = rect_h(tr);
		op_read_source_region_u8(d, l, tr, all_layers, src);
		Tile *vt = surface_tile_mut(&vis, tx, ty);
		uint8_t *vp = tile_pin_mut(vt);
		Tile *mt = surface_tile_mut(out_mask, tx, ty);
		uint8_t *mp = tile_pin_mut(mt);
		int lhead = 0, ltail = 0;
		for (int s = 0; s < ts->n; s++) {
			int code = ts->pts[s], lx = code & 255, ly = code >> 8;
			int idx = ly * TILE_SIZE + lx;
			if (vp[idx]) continue;
			vp[idx] = 1;
			if (mp[idx] >= 128) { lq[ltail++] = code; continue; }
			float dist = color_dist_max4(src + ((size_t)ly * rw + lx) * 4, target);
			float a = wand_alpha(dist, tol, aa);
			if (a > 0.0f) {
				uint8_t u = (uint8_t)(fclamp(a, 0.0f, 1.0f) * 255.0f + 0.5f);
				if (u > mp[idx]) mp[idx] = u;
				touched = rect_union(touched, rect_make(tr.x0 + lx, tr.y0 + ly, tr.x0 + lx + 1, tr.y0 + ly + 1));
				if (dist <= tol) lq[ltail++] = code;
			}
		}
		ts->n = 0;
		while (lhead < ltail) {
			int code = lq[lhead++], lx = code & 255, ly = code >> 8;
			for (int k = 0; k < 4; k++) {
				int nx = lx + dx[k], ny = ly + dy[k];
				if (nx < 0 || ny < 0 || nx >= rw || ny >= rh) {
					int gx = tr.x0 + nx, gy = tr.y0 + ny;
					if (gx < 0 || gy < 0 || gx >= w || gy >= h) continue;
					int ntx = tile_of(gx), nty = tile_of(gy), nti = nty * tw + ntx;
					tseed_push(&seeds[nti], gx - ntx * TILE_SIZE, gy - nty * TILE_SIZE);
					if (!seeds[nti].queued) { seeds[nti].queued = true; tq[(*tq_tail)++ % nt] = nti; }
					continue;
				}
				int nidx = ny * TILE_SIZE + nx;
				if (vp[nidx]) continue;
				vp[nidx] = 1;
				float dist = color_dist_max4(src + ((size_t)ny * rw + nx) * 4, target);
				float a = wand_alpha(dist, tol, aa);
				if (a > 0.0f) {
					uint8_t u = (uint8_t)(fclamp(a, 0.0f, 1.0f) * 255.0f + 0.5f);
					if (u > mp[nidx]) mp[nidx] = u;
					touched = rect_union(touched, rect_make(tr.x0 + nx, tr.y0 + ny, tr.x0 + nx + 1, tr.y0 + ny + 1));
					if (dist <= tol) lq[ltail++] = (ny << 8) | nx;
				}
			}
		}
		tile_unpin_mut(mt);
		tile_unpin_mut(vt);
	}
	xfree(lq); xfree(src);
	surface_free(&vis);
	return touched;
}

typedef struct { const Surface *s; } SurfShapeCtx;
static void surf_shape_fn(void *ctx, Rect r, float *out) {
	surface_read_mask_region(((const SurfShapeCtx *)ctx)->s, r, out);
}

Rect op_magic_wand(Document *d, const Layer *l, int sx, int sy, const WandOptions *o, SelOp op) {
	if (!d || !o || sx < 0 || sy < 0 || sx >= d->w || sy >= d->h) return rect_make(0, 0, 0, 0);
	if (!cphoto_env_on("CPHOTO_WAND")) return rect_make(0, 0, 0, 0);
	uint8_t seed[4] = { 0 };
	op_read_source_region_u8(d, l, rect_make(sx, sy, sx + 1, sy + 1), o->all_layers, seed);
	float tol = fclamp(o->tolerance, 0.0f, 255.0f);
	Surface mask; float zero[1] = { 0.0f };
	surface_init(&mask, pf_make(MODE_GRAYSCALE, SAMPLE_U8, false), zero);
	int tw = (d->w + TILE_SIZE - 1) / TILE_SIZE, th = (d->h + TILE_SIZE - 1) / TILE_SIZE;
	if (o->contiguous) {
		int nt = tw * th;
		TileSeeds *seeds = xcalloc((size_t)nt, sizeof(TileSeeds));
		int *tq = xmalloc((size_t)nt * sizeof(int));
		int tq_tail = 0, stx = tile_of(sx), sty = tile_of(sy), sti = sty * tw + stx;
		tseed_push(&seeds[sti], sx - stx * TILE_SIZE, sy - sty * TILE_SIZE);
		seeds[sti].queued = true; tq[tq_tail++] = sti;
		tiled_flood_fill(d, l, o->all_layers, seed, tol, o->anti_aliased, &mask, seeds, tw, th, tq, &tq_tail);
		for (int i = 0; i < nt; i++) xfree(seeds[i].pts);
		xfree(seeds); xfree(tq);
	} else {
		uint8_t *src = xmalloc((size_t)TILE_SIZE * TILE_SIZE * 4);
		for (int ty = 0; ty < th; ty++)
			for (int tx = 0; tx < tw; tx++) {
				Rect tr = rect_isect(tile_rect(tx, ty), doc_bounds(d));
				int rw = rect_w(tr), rh = rect_h(tr);
				op_read_source_region_u8(d, l, tr, o->all_layers, src);
				Tile *mt = NULL; uint8_t *mp = NULL;
				for (int y = 0; y < rh; y++)
					for (int x = 0; x < rw; x++) {
						float a = wand_alpha(color_dist_max4(src + ((size_t)y * rw + x) * 4, seed), tol, o->anti_aliased);
						if (a <= 0.0f) continue;
						if (!mt) { mt = surface_tile_mut(&mask, tx, ty); mp = tile_pin_mut(mt); }
						mp[y * TILE_SIZE + x] = (uint8_t)(fclamp(a, 0.0f, 1.0f) * 255.0f + 0.5f);
					}
				if (mt) tile_unpin_mut(mt);
			}
		xfree(src);
	}
	SurfShapeCtx ctx = { &mask };
	Rect r = sel_apply_shape(d, doc_bounds(d), surf_shape_fn, &ctx, op);
	surface_free(&mask);
	return r;
}

static void edt_1d(const float *f, int n, float *d, int *v, float *z) {
	int k = 0;
	v[0] = 0;
	z[0] = -1e30f;
	z[1] = 1e30f;
	for (int q = 1; q < n; q++) {
		float s;
		for (;;) {
			int r = v[k];
			s = ((f[q] + (float)q * q) - (f[r] + (float)r * r)) / (2.0f * (q - r));
			if (s > z[k]) break;
			k--;
		}
		k++;
		v[k] = q;
		z[k] = s;
		z[k + 1] = 1e30f;
	}
	k = 0;
	for (int q = 0; q < n; q++) {
		while (z[k + 1] < (float)q) k++;
		float diff = (float)(q - v[k]);
		d[q] = diff * diff + f[v[k]];
	}
}

typedef struct { float *d; int w, h; } EdtJob;

static void edt_cols_worker(void *ctx, int b) {
	EdtJob *j = ctx;
	int x0 = b * 64, x1 = imin(j->w, x0 + 64), h = j->h, w = j->w;
	float *f = xmalloc((size_t)h * sizeof(float)), *out = xmalloc((size_t)h * sizeof(float));
	int *v = xmalloc((size_t)h * sizeof(int));
	float *z = xmalloc((size_t)(h + 1) * sizeof(float));
	for (int x = x0; x < x1; x++) {
		for (int y = 0; y < h; y++) f[y] = j->d[(size_t)y * w + x];
		edt_1d(f, h, out, v, z);
		for (int y = 0; y < h; y++) j->d[(size_t)y * w + x] = out[y];
	}
	xfree(f); xfree(out); xfree(v); xfree(z);
}

static void edt_rows_worker(void *ctx, int b) {
	EdtJob *j = ctx;
	int y0 = b * 64, y1 = imin(j->h, y0 + 64), w = j->w;
	float *out = xmalloc((size_t)w * sizeof(float));
	int *v = xmalloc((size_t)w * sizeof(int));
	float *z = xmalloc((size_t)(w + 1) * sizeof(float));
	for (int y = y0; y < y1; y++) {
		edt_1d(j->d + (size_t)y * w, w, out, v, z);
		for (int x = 0; x < w; x++) j->d[(size_t)y * w + x] = sqrtf(fmax2(0.0f, out[x]));
	}
	xfree(out); xfree(v); xfree(z);
}

void edt_2d(float *d, int w, int h) {
	if (!d || w <= 0 || h <= 0) return;
	EdtJob j = { d, w, h };
	par_for((w + 63) / 64, edt_cols_worker, &j);
	par_for((h + 63) / 64, edt_rows_worker, &j);
}

static Rect sel_work_rect(const Document *d, int pad) {
	Rect b = rect_isect(surface_tile_bounds(&d->selection), doc_bounds(d));
	b.x0 -= pad; b.y0 -= pad; b.x1 += pad; b.y1 += pad;
	return rect_isect(b, doc_bounds(d));
}

Rect op_select_expand(Document *d, float radius) {
	if (!d || !d->has_selection || radius <= 0.0f) return rect_make(0, 0, 0, 0);
	if (!cphoto_env_on("CPHOTO_SELECT_OPS")) return rect_make(0, 0, 0, 0);
	int pad = (int)ceilf(radius) + 3;
	Rect r = sel_work_rect(d, pad);
	if (rect_is_empty(r)) return rect_make(0, 0, 0, 0);
	int w = rect_w(r), h = rect_h(r);
	float *mask = xmalloc_try((size_t)w * h * sizeof(float));
	if (!mask) return rect_make(0, 0, 0, 0);
	float *dt = xmalloc((size_t)w * h * sizeof(float));
	surface_read_mask_region(&d->selection, r, mask);
	for (int i = 0; i < w * h; i++) dt[i] = mask[i] >= 0.5f ? 0.0f : 1e20f;
	edt_2d(dt, w, h);
	for (int i = 0; i < w * h; i++) {
		float dist = dt[i];
		float nv = dist <= radius - 0.5f ? 1.0f : (dist < radius + 0.5f ? radius + 0.5f - dist : 0.0f);
		if (nv > mask[i]) mask[i] = nv;
	}
	surface_write_mask_region(&d->selection, r, mask);
	sel_normalize(d);
	xfree(mask); xfree(dt);
	return r;
}

Rect op_select_contract(Document *d, float radius, bool canvas_bounds) {
	if (!d || !d->has_selection || radius <= 0.0f) return rect_make(0, 0, 0, 0);
	if (!cphoto_env_on("CPHOTO_SELECT_OPS")) return rect_make(0, 0, 0, 0);
	Rect r = sel_work_rect(d, 2);
	if (rect_is_empty(r)) return rect_make(0, 0, 0, 0);
	int w = rect_w(r), h = rect_h(r);
	int pw = w + 2, ph = h + 2;
	float *mask = xmalloc_try((size_t)w * h * sizeof(float));
	if (!mask) return rect_make(0, 0, 0, 0);
	float *dt = xmalloc((size_t)pw * ph * sizeof(float));
	surface_read_mask_region(&d->selection, r, mask);
	for (int i = 0; i < pw * ph; i++) dt[i] = 1e20f;
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++)
			if (mask[(size_t)y * w + x] < 0.5f) dt[(size_t)(y + 1) * pw + (x + 1)] = 0.0f;
	for (int x = 0; x < pw; x++) {
		bool top_zero = canvas_bounds ? (r.y0 == 0) : false;
		bool bot_zero = canvas_bounds ? (r.y1 == d->h) : false;
		if (top_zero) dt[x] = 0.0f;
		if (bot_zero) dt[(size_t)(ph - 1) * pw + x] = 0.0f;
	}
	for (int y = 0; y < ph; y++) {
		if (canvas_bounds && r.x0 == 0) dt[(size_t)y * pw] = 0.0f;
		if (canvas_bounds && r.x1 == d->w) dt[(size_t)y * pw + (pw - 1)] = 0.0f;
	}
	edt_2d(dt, pw, ph);
	for (int y = 0; y < h; y++) {
		for (int x = 0; x < w; x++) {
			float dist = dt[(size_t)(y + 1) * pw + (x + 1)];
			float keep = dist >= radius + 0.5f ? 1.0f : (dist > radius - 0.5f ? dist - (radius - 0.5f) : 0.0f);
			mask[(size_t)y * w + x] = fmin2(mask[(size_t)y * w + x], keep);
		}
	}
	surface_write_mask_region(&d->selection, r, mask);
	sel_normalize(d);
	xfree(mask); xfree(dt);
	return r;
}

Rect op_select_border(Document *d, float width) {
	if (!d || !d->has_selection || width <= 0.0f) return rect_make(0, 0, 0, 0);
	if (!cphoto_env_on("CPHOTO_SELECT_OPS")) return rect_make(0, 0, 0, 0);
	int pad = (int)ceilf(width * 0.5f) + 3;
	Rect r = sel_work_rect(d, pad);
	if (rect_is_empty(r)) return rect_make(0, 0, 0, 0);
	int w = rect_w(r), h = rect_h(r);
	float *mask = xmalloc_try((size_t)w * h * sizeof(float));
	if (!mask) return rect_make(0, 0, 0, 0);
	float *d_in = xmalloc((size_t)w * h * sizeof(float));
	float *d_out = xmalloc((size_t)w * h * sizeof(float));
	surface_read_mask_region(&d->selection, r, mask);
	for (int i = 0; i < w * h; i++) {
		d_in[i] = mask[i] < 0.5f ? 0.0f : 1e20f;
		d_out[i] = mask[i] >= 0.5f ? 0.0f : 1e20f;
	}
	edt_2d(d_in, w, h);
	edt_2d(d_out, w, h);
	float hw = width * 0.5f;
	for (int i = 0; i < w * h; i++) {
		float sd = d_in[i] > 0.0f ? d_in[i] - 0.5f : 0.5f - d_out[i];
		mask[i] = fclamp(hw + 0.5f - fabsf(sd), 0.0f, 1.0f);
	}
	surface_write_mask_region(&d->selection, r, mask);
	sel_normalize(d);
	xfree(mask); xfree(d_in); xfree(d_out);
	return r;
}

typedef struct { const float *src; float *dst; int w, h, rad; bool zero_pad; } BoxBlurJob;

static void box_blur_h_worker(void *ctx, int b) {
	BoxBlurJob *j = ctx;
	int y0 = b * 64, y1 = imin(j->h, y0 + 64), w = j->w, rad = j->rad;
	float inv = 1.0f / (float)(2 * rad + 1);
	for (int y = y0; y < y1; y++) {
		const float *row = j->src + (size_t)y * w;
		float *out = j->dst + (size_t)y * w, acc = 0.0f;
		for (int i = -rad; i <= rad; i++) {
			int ix = j->zero_pad ? i : iclamp(i, 0, w - 1);
			if (ix >= 0 && ix < w) acc += row[ix];
		}
		out[0] = acc * inv;
		for (int x = 1; x < w; x++) {
			int add = x + rad, rem = x - rad - 1;
			if (j->zero_pad) { if (add < w) acc += row[add]; if (rem >= 0) acc -= row[rem]; }
			else acc += row[iclamp(add, 0, w - 1)] - row[iclamp(rem, 0, w - 1)];
			out[x] = acc * inv;
		}
	}
}

static void box_blur_v_worker(void *ctx, int b) {
	BoxBlurJob *j = ctx;
	int x0 = b * 64, x1 = imin(j->w, x0 + 64), w = j->w, h = j->h, rad = j->rad;
	float inv = 1.0f / (float)(2 * rad + 1);
	for (int x = x0; x < x1; x++) {
		float acc = 0.0f;
		for (int i = -rad; i <= rad; i++) {
			int iy = j->zero_pad ? i : iclamp(i, 0, h - 1);
			if (iy >= 0 && iy < h) acc += j->src[(size_t)iy * w + x];
		}
		j->dst[x] = acc * inv;
		for (int y = 1; y < h; y++) {
			int add = y + rad, rem = y - rad - 1;
			if (j->zero_pad) {
				if (add < h) acc += j->src[(size_t)add * w + x];
				if (rem >= 0) acc -= j->src[(size_t)rem * w + x];
			} else {
				acc += j->src[(size_t)iclamp(add, 0, h - 1) * w + x] - j->src[(size_t)iclamp(rem, 0, h - 1) * w + x];
			}
			j->dst[(size_t)y * w + x] = acc * inv;
		}
	}
}

static void blur_mask_buf(float *buf, int w, int h, float radius, bool zero_pad) {
	int rad = iclamp((int)(radius + 0.5f), 1, 250);
	float *tmp = xmalloc((size_t)w * h * sizeof(float));
	for (int pass = 0; pass < 3; pass++) {
		BoxBlurJob jh = { buf, tmp, w, h, rad, zero_pad };
		par_for((h + 63) / 64, box_blur_h_worker, &jh);
		BoxBlurJob jv = { tmp, buf, w, h, rad, zero_pad };
		par_for((w + 63) / 64, box_blur_v_worker, &jv);
	}
	xfree(tmp);
}

Rect op_select_smooth(Document *d, float radius) {
	if (!d || !d->has_selection || radius <= 0.0f) return rect_make(0, 0, 0, 0);
	if (!cphoto_env_on("CPHOTO_SELECT_OPS")) return rect_make(0, 0, 0, 0);
	int pad = (int)ceilf(radius * 3.0f) + 2;
	Rect r = sel_work_rect(d, pad);
	if (rect_is_empty(r)) return rect_make(0, 0, 0, 0);
	int w = rect_w(r), h = rect_h(r);
	float *mask = xmalloc_try((size_t)w * h * sizeof(float));
	if (!mask) return rect_make(0, 0, 0, 0);
	surface_read_mask_region(&d->selection, r, mask);
	blur_mask_buf(mask, w, h, radius, true);
	for (int i = 0; i < w * h; i++) mask[i] = fclamp((mask[i] - 0.5f) * 8.0f + 0.5f, 0.0f, 1.0f);
	surface_write_mask_region(&d->selection, r, mask);
	sel_normalize(d);
	xfree(mask);
	return r;
}

Rect op_select_feather(Document *d, float radius, bool canvas_bounds) {
	if (!d || !d->has_selection || radius <= 0.0f) return rect_make(0, 0, 0, 0);
	if (!cphoto_env_on("CPHOTO_SELECT_OPS")) return rect_make(0, 0, 0, 0);
	int pad = (int)ceilf(radius * 3.0f) + 2;
	Rect r = sel_work_rect(d, pad);
	if (rect_is_empty(r)) return rect_make(0, 0, 0, 0);
	int w = rect_w(r), h = rect_h(r);
	float *mask = xmalloc_try((size_t)w * h * sizeof(float));
	if (!mask) return rect_make(0, 0, 0, 0);
	surface_read_mask_region(&d->selection, r, mask);
	blur_mask_buf(mask, w, h, radius, canvas_bounds);
	surface_write_mask_region(&d->selection, r, mask);
	sel_normalize(d);
	xfree(mask);
	return r;
}

static bool sel_mean_color_tiled(const Document *d, const Layer *l, bool all_layers, uint8_t mean[4]) {
	Rect sb = rect_isect(surface_tile_bounds(&d->selection), doc_bounds(d));
	if (rect_is_empty(sb)) return false;
	double s[4] = { 0, 0, 0, 0 }, wt = 0;
	uint8_t *src = xmalloc((size_t)TILE_SIZE * TILE_SIZE * 4);
	for (int ty = tile_of(sb.y0); ty <= tile_of(sb.y1 - 1); ty++) {
		for (int tx = tile_of(sb.x0); tx <= tile_of(sb.x1 - 1); tx++) {
			Tile *mt = surface_tile_get(&d->selection, tx, ty);
			if (!mt) continue;
			Rect tr = rect_isect(tile_rect(tx, ty), doc_bounds(d));
			int rw = rect_w(tr), rh = rect_h(tr);
			op_read_source_region_u8(d, l, tr, all_layers, src);
			const uint8_t *mp = tile_pin(mt);
			for (int y = 0; y < rh; y++)
				for (int x = 0; x < rw; x++)
					if (mp[y * TILE_SIZE + x] >= 128) {
						const uint8_t *p = src + ((size_t)y * rw + x) * 4;
						for (int c = 0; c < 4; c++) s[c] += p[c];
						wt += 1.0;
					}
			tile_unpin(mt);
		}
	}
	xfree(src);
	if (wt <= 0.0) return false;
	for (int c = 0; c < 4; c++) mean[c] = (uint8_t)(s[c] / wt + 0.5);
	return true;
}

Rect op_select_grow(Document *d, const Layer *l, float tolerance, bool all_layers) {
	if (!d || !d->has_selection) return rect_make(0, 0, 0, 0);
	if (!cphoto_env_on("CPHOTO_SELECT_OPS")) return rect_make(0, 0, 0, 0);
	uint8_t mean[4];
	if (!sel_mean_color_tiled(d, l, all_layers, mean)) return rect_make(0, 0, 0, 0);
	int tw = (d->w + TILE_SIZE - 1) / TILE_SIZE, th = (d->h + TILE_SIZE - 1) / TILE_SIZE, nt = tw * th;
	TileSeeds *seeds = xcalloc((size_t)nt, sizeof(TileSeeds));
	int *tq = xmalloc((size_t)nt * sizeof(int));
	int tq_tail = 0;
	Rect sb = rect_isect(surface_tile_bounds(&d->selection), doc_bounds(d));
	for (int ty = tile_of(sb.y0); ty <= tile_of(sb.y1 - 1); ty++) {
		for (int tx = tile_of(sb.x0); tx <= tile_of(sb.x1 - 1); tx++) {
			Tile *mt = surface_tile_get(&d->selection, tx, ty);
			if (!mt) continue;
			Rect tr = rect_isect(tile_rect(tx, ty), doc_bounds(d));
			int rw = rect_w(tr), rh = rect_h(tr), ti = ty * tw + tx;
			const uint8_t *mp = tile_pin(mt);
			for (int y = 0; y < rh; y++)
				for (int x = 0; x < rw; x++)
					if (mp[y * TILE_SIZE + x] >= 128) tseed_push(&seeds[ti], x, y);
			tile_unpin(mt);
			if (seeds[ti].n > 0) { seeds[ti].queued = true; tq[tq_tail++] = ti; }
		}
	}
	float tol = fclamp(tolerance, 0.0f, 255.0f);
	Rect touched = tiled_flood_fill(d, l, all_layers, mean, tol, true, &d->selection, seeds, tw, th, tq, &tq_tail);
	for (int i = 0; i < nt; i++) xfree(seeds[i].pts);
	xfree(seeds); xfree(tq);
	sel_normalize(d);
	return rect_is_empty(touched) ? sb : rect_union(sb, touched);
}

typedef struct {
	const Document *d; const Layer *l; bool all_layers;
	uint8_t mean[4]; float tol;
	int tw, th;
	uint8_t **tile_out;
} SimilarJob;

static void similar_tile_worker(void *ctx, int ti) {
	SimilarJob *j = ctx;
	int tx = ti % j->tw, ty = ti / j->tw;
	Rect tr = rect_isect(tile_rect(tx, ty), doc_bounds(j->d));
	int rw = rect_w(tr), rh = rect_h(tr);
	uint8_t *src = xmalloc((size_t)rw * rh * 4), *out = NULL;
	op_read_source_region_u8(j->d, j->l, tr, j->all_layers, src);
	for (int y = 0; y < rh; y++)
		for (int x = 0; x < rw; x++) {
			float a = wand_alpha(color_dist_max4(src + ((size_t)y * rw + x) * 4, j->mean), j->tol, true);
			if (a <= 0.0f) continue;
			if (!out) out = xcalloc((size_t)TILE_SIZE * TILE_SIZE, 1);
			out[y * TILE_SIZE + x] = (uint8_t)(fclamp(a, 0.0f, 1.0f) * 255.0f + 0.5f);
		}
	xfree(src);
	j->tile_out[ti] = out;
}

Rect op_select_similar(Document *d, const Layer *l, float tolerance, bool all_layers) {
	if (!d || !d->has_selection) return rect_make(0, 0, 0, 0);
	if (!cphoto_env_on("CPHOTO_SELECT_OPS")) return rect_make(0, 0, 0, 0);
	uint8_t mean[4];
	if (!sel_mean_color_tiled(d, l, all_layers, mean)) return rect_make(0, 0, 0, 0);
	int tw = (d->w + TILE_SIZE - 1) / TILE_SIZE, th = (d->h + TILE_SIZE - 1) / TILE_SIZE, nt = tw * th;
	uint8_t **tile_out = xcalloc((size_t)nt, sizeof(uint8_t *));
	SimilarJob job = { d, l, all_layers, { mean[0], mean[1], mean[2], mean[3] }, fclamp(tolerance, 0.0f, 255.0f), tw, th, tile_out };
	par_for(nt, similar_tile_worker, &job);
	for (int ti = 0; ti < nt; ti++) {
		if (!tile_out[ti]) continue;
		Tile *mt = surface_tile_mut(&d->selection, ti % tw, ti / tw);
		uint8_t *mp = tile_pin_mut(mt);
		for (int i = 0; i < TILE_SIZE * TILE_SIZE; i++) if (tile_out[ti][i] > mp[i]) mp[i] = tile_out[ti][i];
		tile_unpin_mut(mt);
		xfree(tile_out[ti]);
	}
	xfree(tile_out);
	sel_normalize(d);
	return doc_bounds(d);
}

static float cr_sampled_score(const float rgb[3], float px, float py, int w, int h, float fuzz, const ColorRangeOptions *o) {
	float t_full = fuzz;
	float t_edge = fminf(1.0f, fuzz + fmaxf(0.06f, fuzz * 0.25f));
	float span = fmax2(t_edge - t_full, 1e-4f);
	float range_px = o->localized ? fmaxf(1.0f, (fclamp(o->range, 1.0f, 100.0f) / 100.0f) * hypotf((float)w, (float)h) * 0.5f) : 0.0f;
	int n = o->nsamples > 0 ? imin(o->nsamples, CR_MAX_SAMPLES) : 1;
	float best = 0.0f;
	for (int i = 0; i < n; i++) {
		const float *sr = o->nsamples > 0 ? o->samples[i].rgb : o->sampled_rgb;
		float d = fmax2(fabsf(rgb[0] - sr[0]), fmax2(fabsf(rgb[1] - sr[1]), fabsf(rgb[2] - sr[2])));
		float a_col = d <= t_full ? 1.0f : d >= t_edge ? 0.0f : (t_edge - d) / span;
		if (a_col <= 0.0f) continue;
		if (o->localized && o->nsamples > 0) {
			float sd = hypotf(px - o->samples[i].x, py - o->samples[i].y);
			if (sd >= range_px) continue;
			float a_sp = sd <= range_px * 0.5f ? 1.0f : 1.0f - (sd - range_px * 0.5f) / (range_px * 0.5f);
			a_col *= fclamp(a_sp, 0.0f, 1.0f);
		}
		if (a_col > best) best = a_col;
	}
	return best;
}

float op_color_range_pixel(const uint8_t p[4], float px, float py, int w, int h, const ColorRangeOptions *o) {
	float rgb[3] = { p[0] / 255.0f, p[1] / 255.0f, p[2] / 255.0f };
	float a = p[3] / 255.0f;
	float fuzz = fclamp(o->fuzziness, 0.0f, 200.0f) / 200.0f;
	float score = 0.0f;
	if (o->kind == CR_SAMPLED) {
		score = cr_sampled_score(rgb, px, py, w, h, fuzz, o) * a;
	} else if (o->kind >= CR_REDS && o->kind <= CR_MAGENTAS) {
		float hsv[3];
		rgb_to_hsv(rgb, hsv);
		static const float tgt[6] = { 0.0f, 60.0f, 120.0f, 180.0f, 240.0f, 300.0f };
		float diff = fabsf(hsv[0] - tgt[o->kind - CR_REDS]);
		if (diff > 180.0f) diff = 360.0f - diff;
		float rad = 30.0f + fuzz * 60.0f;
		score = fclamp(1.0f - diff / rad, 0.0f, 1.0f) * fclamp(hsv[1] * 2.0f, 0.0f, 1.0f) * a;
	} else if (o->kind == CR_SKIN_TONES) {
		float mx = fmax2(rgb[0], fmax2(rgb[1], rgb[2])), mn = fmin2(rgb[0], fmin2(rgb[1], rgb[2]));
		bool ok = rgb[0] > 0.37f && rgb[1] > 0.15f && rgb[2] > 0.08f && rgb[0] > rgb[1] && rgb[0] > rgb[2] && (mx - mn) > 0.06f && fabsf(rgb[0] - rgb[1]) > 0.06f;
		score = ok ? a : 0.0f;
	} else {
		float lum = 0.2126f * rgb[0] + 0.7152f * rgb[1] + 0.0722f * rgb[2];
		if (o->kind == CR_HIGHLIGHTS) score = fclamp((lum - 0.5f) / fmax2(0.15f, 0.5f - fuzz * 0.3f), 0.0f, 1.0f) * a;
		else if (o->kind == CR_SHADOWS) score = fclamp((0.5f - lum) / fmax2(0.15f, 0.5f - fuzz * 0.3f), 0.0f, 1.0f) * a;
		else if (o->kind == CR_MIDTONES) score = fclamp(1.0f - fabsf(lum - 0.5f) * (2.5f - fuzz), 0.0f, 1.0f) * a;
	}
	return o->invert ? 1.0f - score : score;
}

typedef struct {
	const Document *d; const Layer *src_l; const ColorRangeOptions *o;
	int tw, th;
	uint8_t **tile_out;
} ColorRangeJob;

static void color_range_tile_worker(void *ctx, int ti) {
	ColorRangeJob *j = ctx;
	int tx = ti % j->tw, ty = ti / j->tw;
	Rect tr = rect_isect(tile_rect(tx, ty), doc_bounds(j->d));
	int rw = rect_w(tr), rh = rect_h(tr);
	uint8_t *src = xmalloc((size_t)rw * rh * 4), *out = NULL;
	op_read_source_region_u8(j->d, j->src_l, tr, j->src_l == NULL, src);
	for (int y = 0; y < rh; y++)
		for (int x = 0; x < rw; x++) {
			float a = op_color_range_pixel(src + ((size_t)y * rw + x) * 4, (float)(tr.x0 + x), (float)(tr.y0 + y), j->d->w, j->d->h, j->o);
			if (a <= 0.0f) continue;
			if (!out) out = xcalloc((size_t)TILE_SIZE * TILE_SIZE, 1);
			out[y * TILE_SIZE + x] = (uint8_t)(fclamp(a, 0.0f, 1.0f) * 255.0f + 0.5f);
		}
	xfree(src);
	j->tile_out[ti] = out;
}

Rect op_color_range(Document *d, const Layer *l, const ColorRangeOptions *o, SelOp op) {
	if (!d || !o) return rect_make(0, 0, 0, 0);
	if (!cphoto_env_on("CPHOTO_SELECT_OPS")) return rect_make(0, 0, 0, 0);
	const Layer *src_l = (l && l->kind == LAYER_RASTER) ? l : NULL;
	int tw = (d->w + TILE_SIZE - 1) / TILE_SIZE, th = (d->h + TILE_SIZE - 1) / TILE_SIZE, nt = tw * th;
	uint8_t **tile_out = xcalloc((size_t)nt, sizeof(uint8_t *));
	ColorRangeJob job = { d, src_l, o, tw, th, tile_out };
	par_for(nt, color_range_tile_worker, &job);
	Surface mask; float zero[1] = { 0.0f };
	surface_init(&mask, pf_make(MODE_GRAYSCALE, SAMPLE_U8, false), zero);
	for (int ti = 0; ti < nt; ti++) {
		if (!tile_out[ti]) continue;
		Tile *mt = surface_tile_mut(&mask, ti % tw, ti / tw);
		memcpy(tile_pin_mut(mt), tile_out[ti], (size_t)TILE_SIZE * TILE_SIZE);
		tile_unpin_mut(mt);
		xfree(tile_out[ti]);
	}
	xfree(tile_out);
	SurfShapeCtx ctx = { &mask };
	Rect r = sel_apply_shape(d, doc_bounds(d), surf_shape_fn, &ctx, op);
	surface_free(&mask);
	return r;
}

Rect op_stroke_selection(Document *d, Layer *l, float width, int position, const float rgba[4], BlendMode mode, float opacity, bool preserve_alpha) {
	if (!d || !l || !d->has_selection || layer_pixels_locked(l) || width <= 0.0f) return rect_make(0, 0, 0, 0);
	if (!cphoto_env_on("CPHOTO_EDIT_OPS")) return rect_make(0, 0, 0, 0);
	int pad = (int)ceilf(width) + 3;
	Rect r = sel_work_rect(d, pad);
	if (rect_is_empty(r)) return rect_make(0, 0, 0, 0);
	int w = rect_w(r), h = rect_h(r);
	float *mask = xmalloc_try((size_t)w * h * sizeof(float));
	if (!mask) return rect_make(0, 0, 0, 0);
	float *d_in = xmalloc((size_t)w * h * sizeof(float));
	float *d_out = xmalloc((size_t)w * h * sizeof(float));
	float *dst = xmalloc((size_t)w * h * 4 * sizeof(float));
	surface_read_mask_region(&d->selection, r, mask);
	for (int i = 0; i < w * h; i++) {
		d_in[i] = mask[i] < 0.5f ? 0.0f : 1e20f;
		d_out[i] = mask[i] >= 0.5f ? 0.0f : 1e20f;
	}
	edt_2d(d_in, w, h);
	edt_2d(d_out, w, h);
	surface_read_rgba_region(&l->pixels, r, dst);
	bool atop = preserve_alpha || layer_alpha_locked(l);
	float hw = width * 0.5f;
	for (int i = 0; i < w * h; i++) {
		float sd = d_in[i] > 0.0f ? d_in[i] - 0.5f : 0.5f - d_out[i];
		float cov = position == 0 ? fclamp(fmin2(sd + 0.5f, width + 0.5f - sd), 0.0f, 1.0f)
		          : position == 2 ? fclamp(fmin2(-sd + 0.5f, width + 0.5f + sd), 0.0f, 1.0f)
		          : fclamp(hw + 0.5f - fabsf(sd), 0.0f, 1.0f);
		float eff = cov * opacity;
		if (eff <= 0.0f) continue;
		float out[4];
		if (atop) composite_atop(mode, dst + i * 4, rgba, eff, out);
		else composite(mode, dst + i * 4, rgba, eff, out);
		memcpy(dst + i * 4, out, sizeof out);
	}
	surface_write_rgba_region(&l->pixels, r, dst);
	xfree(dst); xfree(d_out); xfree(d_in); xfree(mask);
	return r;
}
