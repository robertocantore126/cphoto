#define PC_MEM_TAG MEM_SCRATCH
#include "ops.h"
#include "job.h"
#include "trace/trace.h"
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

static void wand_push_neighbor_tile(TileSeeds *seeds, int *tq, int *tq_tail, int tw, int nt, int gx, int gy, int w, int h) {
	if (gx < 0 || gy < 0 || gx >= w || gy >= h) return;
	int ntx = tile_of(gx), nty = tile_of(gy), nti = nty * tw + ntx;
	tseed_push(&seeds[nti], gx - ntx * TILE_SIZE, gy - nty * TILE_SIZE);
	if (!seeds[nti].queued) { seeds[nti].queued = true; tq[(*tq_tail)++ % nt] = nti; }
}

static bool wand_eval_px(const uint8_t *src, int rw, int lx, int ly, const uint8_t target[4],
                         float tol, bool aa, uint8_t *vp, uint8_t *mp, Rect tr, Rect *touched) {
	int idx = ly * TILE_SIZE + lx;
	if (vp[idx]) return false;
	vp[idx] = 1;
	if (mp[idx] >= 128) return true;
	float dist = color_dist_max4(src + ((size_t)ly * rw + lx) * 4, target);
	float a = wand_alpha(dist, tol, aa);
	if (a <= 0.0f) return false;
	uint8_t u = (uint8_t)(fclamp(a, 0.0f, 1.0f) * 255.0f + 0.5f);
	if (u > mp[idx]) mp[idx] = u;
	*touched = rect_union(*touched, rect_make(tr.x0 + lx, tr.y0 + ly, tr.x0 + lx + 1, tr.y0 + ly + 1));
	return dist <= tol;
}

typedef struct { uint16_t y, x0, x1; } WandSpan;

static int wand_expand_span(const uint8_t *src, int rw, int sx, int y, const uint8_t target[4],
                            float tol, bool aa, uint8_t *vp, uint8_t *mp, Rect tr, Rect *touched,
                            WandSpan *lq, int ltail, int *out_x1) {
	int x0 = sx, x1 = sx;
	while (x0 > 0 && wand_eval_px(src, rw, x0 - 1, y, target, tol, aa, vp, mp, tr, touched)) x0--;
	while (x1 + 1 < rw && wand_eval_px(src, rw, x1 + 1, y, target, tol, aa, vp, mp, tr, touched)) x1++;
	lq[ltail++] = (WandSpan){ (uint16_t)y, (uint16_t)x0, (uint16_t)x1 };
	if (out_x1) *out_x1 = x1;
	return ltail;
}

static Rect tiled_flood_fill(const Document *d, const Layer *l, bool all_layers, const uint8_t target[4],
	float tol, bool aa, Surface *out_mask, TileSeeds *seeds, int tw, int th, int *tq, int *tq_tail) {
	int w = d->w, h = d->h, tq_head = 0, nt = tw * th;
	Surface vis; float zero[1] = { 0.0f }; surface_init(&vis, pf_make(MODE_GRAYSCALE, SAMPLE_U8, false), zero);
	uint8_t *src = xmalloc((size_t)TILE_SIZE * TILE_SIZE * 4);
	WandSpan *lq = xmalloc((size_t)TILE_SIZE * TILE_SIZE * sizeof(WandSpan));
	Rect touched = rect_make(0, 0, 0, 0);
	while (tq_head < *tq_tail) {
		int ti = tq[tq_head++ % nt], tx = ti % tw, ty = ti / tw;
		TileSeeds *ts = &seeds[ti]; ts->queued = false;
		if (ts->n == 0) continue;
		Rect tr = rect_isect(tile_rect(tx, ty), doc_bounds(d));
		int rw = rect_w(tr), rh = rect_h(tr);
		op_read_source_region_u8(d, l, tr, all_layers, src);
		Tile *vt = surface_tile_mut(&vis, tx, ty), *mt = surface_tile_mut(out_mask, tx, ty);
		uint8_t *vp = tile_pin_mut(vt), *mp = tile_pin_mut(mt);
		int lhead = 0, ltail = 0;
		for (int s = 0; s < ts->n; s++) {
			int code = ts->pts[s], sx = code & 255, sy = code >> 8;
			if (wand_eval_px(src, rw, sx, sy, target, tol, aa, vp, mp, tr, &touched))
				ltail = wand_expand_span(src, rw, sx, sy, target, tol, aa, vp, mp, tr, &touched, lq, ltail, NULL);
		}
		ts->n = 0;
		while (lhead < ltail) {
			WandSpan sp = lq[lhead++]; int y = sp.y, x0 = sp.x0, x1 = sp.x1;
			if (x0 == 0) wand_push_neighbor_tile(seeds, tq, tq_tail, tw, nt, tr.x0 - 1, tr.y0 + y, w, h);
			if (x1 == rw - 1) wand_push_neighbor_tile(seeds, tq, tq_tail, tw, nt, tr.x0 + rw, tr.y0 + y, w, h);
			for (int dy = -1; dy <= 1; dy += 2) {
				int ny = y + dy;
				if (ny < 0 || ny >= rh) { for (int x = x0; x <= x1; x++) wand_push_neighbor_tile(seeds, tq, tq_tail, tw, nt, tr.x0 + x, tr.y0 + ny, w, h); continue; }
				for (int x = x0; x <= x1; x++) if (wand_eval_px(src, rw, x, ny, target, tol, aa, vp, mp, tr, &touched)) { int nx1 = x; ltail = wand_expand_span(src, rw, x, ny, target, tol, aa, vp, mp, tr, &touched, lq, ltail, &nx1); x = nx1; }
			}
		}
		tile_unpin_mut(mt); tile_unpin_mut(vt);
	}
	xfree(lq); xfree(src); surface_free(&vis);
	return touched;
}

typedef struct {
	const Document *d; const Layer *l; bool all_layers, aa;
	uint8_t seed[4]; float tol; int tw, th;
	Tile **out_tiles;
} WandGlobalCtx;

static void wand_global_tile_fn(void *p, int ti) {
	WandGlobalCtx *c = (WandGlobalCtx *)p;
	int tx = ti % c->tw, ty = ti / c->tw;
	Rect tr = rect_isect(tile_rect(tx, ty), doc_bounds(c->d));
	int rw = rect_w(tr), rh = rect_h(tr);
	size_t mark = job_arena_mark();
	uint8_t *src = (uint8_t *)job_arena_alloc((size_t)TILE_SIZE * TILE_SIZE * 4);
	bool heap = false;
	if (!src) { src = xmalloc((size_t)TILE_SIZE * TILE_SIZE * 4); heap = true; }
	op_read_source_region_u8(c->d, c->l, tr, c->all_layers, src);
	Tile *mt = NULL; uint8_t *mp = NULL;
	for (int y = 0; y < rh; y++)
		for (int x = 0; x < rw; x++) {
			float a = wand_alpha(color_dist_max4(src + ((size_t)y * rw + x) * 4, c->seed), c->tol, c->aa);
			if (a <= 0.0f) continue;
			if (!mt) { mt = tile_new((size_t)TILE_SIZE * TILE_SIZE); mp = tile_pin_mut_discard(mt); memset(mp, 0, (size_t)TILE_SIZE * TILE_SIZE); }
			mp[y * TILE_SIZE + x] = (uint8_t)(fclamp(a, 0.0f, 1.0f) * 255.0f + 0.5f);
		}
	if (mt) tile_unpin_mut(mt);
	c->out_tiles[ti] = mt;
	if (heap) xfree(src); else job_arena_reset(mark);
}

typedef struct { const Surface *s; } SurfShapeCtx;
static void surf_shape_fn(void *ctx, Rect r, float *out) {
	surface_read_mask_region(((const SurfShapeCtx *)ctx)->s, r, out);
}

Rect op_magic_wand(Document *d, const Layer *l, int sx, int sy, const WandOptions *o, SelOp op) {
	if (!d || !o || sx < 0 || sy < 0 || sx >= d->w || sy >= d->h) return rect_make(0, 0, 0, 0);
	PC_ZONE_BEGIN("ops.magic_wand", CAT_CPU);
	uint8_t seed[4] = { 0 };
	op_read_source_region_u8(d, l, rect_make(sx, sy, sx + 1, sy + 1), o->all_layers, seed);
	float tol = fclamp(o->tolerance, 0.0f, 255.0f);
	Surface mask; float zero[1] = { 0.0f };
	surface_init(&mask, pf_make(MODE_GRAYSCALE, SAMPLE_U8, false), zero);
	int tw = (d->w + TILE_SIZE - 1) / TILE_SIZE, th = (d->h + TILE_SIZE - 1) / TILE_SIZE, nt = tw * th;
	if (o->contiguous) {
		TileSeeds *seeds = xcalloc((size_t)nt, sizeof(TileSeeds));
		int *tq = xmalloc((size_t)nt * sizeof(int));
		int tq_tail = 0, stx = tile_of(sx), sty = tile_of(sy), sti = sty * tw + stx;
		tseed_push(&seeds[sti], sx - stx * TILE_SIZE, sy - sty * TILE_SIZE);
		seeds[sti].queued = true; tq[tq_tail++] = sti;
		tiled_flood_fill(d, l, o->all_layers, seed, tol, o->anti_aliased, &mask, seeds, tw, th, tq, &tq_tail);
		for (int i = 0; i < nt; i++) xfree(seeds[i].pts);
		xfree(seeds); xfree(tq);
	} else {
		Tile **tiles = xcalloc((size_t)nt, sizeof(Tile *));
		WandGlobalCtx wc = { d, l, o->all_layers, o->anti_aliased, { seed[0], seed[1], seed[2], seed[3] }, tol, tw, th, tiles };
		par_for(nt, wand_global_tile_fn, &wc);
		for (int ti = 0; ti < nt; ti++) if (tiles[ti]) surface_put_tile(&mask, ti % tw, ti / tw, tiles[ti]);
		xfree(tiles);
	}
	SurfShapeCtx ctx = { &mask };
	Rect r = sel_apply_shape(d, doc_bounds(d), surf_shape_fn, &ctx, op);
	surface_free(&mask);
	PC_ZONE_END();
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
static _Thread_local float *t_edt_f;
static _Thread_local int *t_edt_v;
static _Thread_local size_t t_edt_cap;

static bool edt_scratch(size_t n, float **fbuf, int **vbuf) {
	if (n > 65536) { *fbuf = xmalloc((n * 3 + 1) * sizeof(float)); *vbuf = xmalloc(n * sizeof(int)); return true; }
	if (n > t_edt_cap) {
		t_edt_f = xrealloc(t_edt_f, (n * 3 + 1) * sizeof(float));
		t_edt_v = xrealloc(t_edt_v, n * sizeof(int));
		t_edt_cap = n;
	}
	*fbuf = t_edt_f; *vbuf = t_edt_v; return false;
}

static void edt_cols_worker(void *ctx, int b) {
	EdtJob *j = ctx;
	int x0 = b * 64, x1 = imin(j->w, x0 + 64), h = j->h, w = j->w;
	float *fb; int *v;
	bool own = edt_scratch((size_t)h, &fb, &v);
	float *f = fb, *out = fb + h, *z = fb + (size_t)h * 2;
	for (int x = x0; x < x1; x++) {
		for (int y = 0; y < h; y++) f[y] = j->d[(size_t)y * w + x];
		edt_1d(f, h, out, v, z);
		for (int y = 0; y < h; y++) j->d[(size_t)y * w + x] = out[y];
	}
	if (own) { xfree(fb); xfree(v); }
}

static void edt_rows_worker(void *ctx, int b) {
	EdtJob *j = ctx;
	int y0 = b * 64, y1 = imin(j->h, y0 + 64), w = j->w;
	float *fb; int *v;
	bool own = edt_scratch((size_t)w, &fb, &v);
	float *out = fb, *z = fb + w;
	for (int y = y0; y < y1; y++) {
		edt_1d(j->d + (size_t)y * w, w, out, v, z);
		for (int x = 0; x < w; x++) j->d[(size_t)y * w + x] = sqrtf(fmax2(0.0f, out[x]));
	}
	if (own) { xfree(fb); xfree(v); }
}

void edt_2d(float *d, int w, int h) {
	if (!d || w <= 0 || h <= 0) return;
	EdtJob j = { d, w, h };
	par_for((w + 63) / 64, edt_cols_worker, &j);
	par_for((h + 63) / 64, edt_rows_worker, &j);
}

Rect sel_work_rect(const Document *d, int pad) {
	Rect b = rect_isect(surface_tile_bounds(&d->selection), doc_bounds(d));
	b.x0 -= pad; b.y0 -= pad; b.x1 += pad; b.y1 += pad;
	return rect_isect(b, doc_bounds(d));
}

enum { SEL_MOD_EXPAND, SEL_MOD_CONTRACT, SEL_MOD_BORDER, SEL_MOD_SMOOTH, SEL_MOD_FEATHER };
typedef struct { int kind, pad, dw, dh; float val; bool canvas_bounds; } SelModParams;

static bool blur_mask_buf(float *buf, int w, int h, float radius, bool zero_pad);

static void sel_mod_run_buf(float *mask, int w, int h, Rect sr, const SelModParams *p) {
	size_t n = (size_t)w * (size_t)h;
	if (p->kind == SEL_MOD_EXPAND) {
		float *dt = xmalloc(n * sizeof(float));
		for (size_t i = 0; i < n; i++) dt[i] = mask[i] >= 0.5f ? 0.0f : 1e20f;
		edt_2d(dt, w, h);
		for (size_t i = 0; i < n; i++) {
			float dist = dt[i], nv = dist <= p->val - 0.5f ? 1.0f : (dist < p->val + 0.5f ? p->val + 0.5f - dist : 0.0f);
			if (nv > mask[i]) mask[i] = nv;
		}
		xfree(dt);
	} else if (p->kind == SEL_MOD_CONTRACT) {
		int pw = w + 2, ph = h + 2;
		float *dt = xmalloc((size_t)pw * ph * sizeof(float));
		for (size_t i = 0; i < (size_t)pw * ph; i++) dt[i] = 1e20f;
		for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) if (mask[(size_t)y * w + x] < 0.5f) dt[(size_t)(y + 1) * pw + (x + 1)] = 0.0f;
		if (p->canvas_bounds) {
			if (sr.y0 == 0) for (int x = 0; x < pw; x++) dt[x] = 0.0f;
			if (sr.y1 == p->dh) for (int x = 0; x < pw; x++) dt[(size_t)(ph - 1) * pw + x] = 0.0f;
			if (sr.x0 == 0) for (int y = 0; y < ph; y++) dt[(size_t)y * pw] = 0.0f;
			if (sr.x1 == p->dw) for (int y = 0; y < ph; y++) dt[(size_t)y * pw + (pw - 1)] = 0.0f;
		}
		edt_2d(dt, pw, ph);
		for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
			float dist = dt[(size_t)(y + 1) * pw + (x + 1)];
			float keep = dist >= p->val + 0.5f ? 1.0f : (dist > p->val - 0.5f ? dist - (p->val - 0.5f) : 0.0f);
			mask[(size_t)y * w + x] = fmin2(mask[(size_t)y * w + x], keep);
		}
		xfree(dt);
	} else if (p->kind == SEL_MOD_BORDER) {
		float *d_in = xmalloc(n * sizeof(float)), *d_out = xmalloc(n * sizeof(float)), hw = p->val * 0.5f;
		for (size_t i = 0; i < n; i++) { d_in[i] = mask[i] < 0.5f ? 0.0f : 1e20f; d_out[i] = mask[i] >= 0.5f ? 0.0f : 1e20f; }
		edt_2d(d_in, w, h); edt_2d(d_out, w, h);
		for (size_t i = 0; i < n; i++) { float sd = d_in[i] > 0.0f ? d_in[i] - 0.5f : 0.5f - d_out[i]; mask[i] = fclamp(hw + 0.5f - fabsf(sd), 0.0f, 1.0f); }
		xfree(d_in); xfree(d_out);
	} else {
		blur_mask_buf(mask, w, h, p->val, p->kind == SEL_MOD_SMOOTH ? true : p->canvas_bounds);
		if (p->kind == SEL_MOD_SMOOTH) for (size_t i = 0; i < n; i++) mask[i] = fclamp((mask[i] - 0.5f) * 8.0f + 0.5f, 0.0f, 1.0f);
	}
}

static void sel_mod_tile_fn(Surface *dst, const Surface *src, Rect r, const void *vp) {
	const SelModParams *p = (const SelModParams *)vp;
	Rect sr = rect_isect(rect_make(r.x0 - p->pad, r.y0 - p->pad, r.x1 + p->pad, r.y1 + p->pad), rect_make(0, 0, p->dw, p->dh));
	int sw = rect_w(sr), sh = rect_h(sr), rw = rect_w(r), rh = rect_h(r);
	if (sw <= 0 || sh <= 0 || rw <= 0 || rh <= 0) return;
	float *mask = xmalloc((size_t)sw * sh * sizeof(float));
	surface_read_mask_region(src, sr, mask);
	sel_mod_run_buf(mask, sw, sh, sr, p);
	float *out = xmalloc((size_t)rw * rh * sizeof(float));
	int ox = r.x0 - sr.x0, oy = r.y0 - sr.y0;
	for (int y = 0; y < rh; y++) memcpy(out + (size_t)y * rw, mask + (size_t)(oy + y) * sw + ox, (size_t)rw * sizeof(float));
	surface_write_mask_region(dst, r, out);
	xfree(out); xfree(mask);
}

typedef struct { Tile **t; uint8_t def; volatile long found; } SelAny;

static void sel_any_worker(void *ctx, int i) {
	SelAny *a = ctx;
	const uint8_t *p = tile_pin(a->t[i]);
	size_t n = (size_t)TILE_SIZE * TILE_SIZE, k = 0;
	while (k < n && p[k] == a->def) k++;
	tile_unpin(a->t[i]);
	if (k < n) plat_inc(&a->found);
}

/* sel_normalize for a selection whose tiles are not computed yet: a few of them, spread over the picture, until one has
 * a selected pixel. Without this a selection with nothing in it stays on and every tool does nothing inside it. */
static void sel_fill_or_drop(Document *d) {
	Surface *s = &d->selection;
	Tile **t = xmalloc(sizeof(Tile *) * (size_t)imax(1, s->count));
	int n = 0, k = 0, nb = imin(par_threads(), 64);
	for (int i = 0; i < s->cap && n < s->count; i++) if (s->slots[i].t) t[n++] = s->slots[i].t;
	int groups = (n + nb - 1) / nb;
	SelAny a = { NULL, s->defbytes[0], 0 };
	for (int g = 0; g < groups && !a.found; g++) {
		Tile *some[64];
		for (k = 0; k < nb && g + k * groups < n; k++) some[k] = t[g + k * groups];
		a.t = some;
		par_for(k, sel_any_worker, &a);
	}
	xfree(t);
	if (a.found) { defer_fill(s); return; }
	surface_clear(s);
	d->has_selection = false;
}

static Rect sel_mod_apply(Document *d, int kind, int pad, float val, bool canvas_bounds) {
	if (!d || !d->has_selection || val <= 0.0f) return rect_make(0, 0, 0, 0);
	Rect r = sel_work_rect(d, kind == SEL_MOD_CONTRACT ? 2 : pad);
	if (rect_is_empty(r)) return rect_make(0, 0, 0, 0);
	SelModParams mp = { kind, pad, d->w, d->h, val, canvas_bounds };
	if ((int64_t)rect_w(r) * rect_h(r) > 512LL * 512LL && pad <= 128) {
		DeferOp op = { .fn = sel_mod_tile_fn, .params = &mp, .psize = sizeof mp, .all_tiles = true };
		surface_defer_op(&d->selection, r, &op);
		sel_fill_or_drop(d);
		return r;
	}
	int w = rect_w(r), h = rect_h(r);
	float *mask = xmalloc_try((size_t)w * h * sizeof(float));
	if (!mask) return rect_make(0, 0, 0, 0);
	surface_read_mask_region(&d->selection, r, mask);
	sel_mod_run_buf(mask, w, h, r, &mp);
	surface_write_mask_region(&d->selection, r, mask);
	sel_normalize(d);
	xfree(mask);
	return r;
}

Rect op_select_expand(Document *d, float radius) { return sel_mod_apply(d, SEL_MOD_EXPAND, (int)ceilf(radius) + 3, radius, false); }
Rect op_select_contract(Document *d, float radius, bool canvas_bounds) { return sel_mod_apply(d, SEL_MOD_CONTRACT, (int)ceilf(radius) + 3, radius, canvas_bounds); }
Rect op_select_border(Document *d, float width) { return sel_mod_apply(d, SEL_MOD_BORDER, (int)ceilf(width * 0.5f) + 3, width, false); }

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

/* False, with buf untouched, when there is no memory for the second buffer. */
static bool blur_mask_buf(float *buf, int w, int h, float radius, bool zero_pad) {
	int rad = iclamp((int)(radius + 0.5f), 1, 250);
	float *tmp = xmalloc_try((size_t)w * h * sizeof(float));
	if (!tmp) return false;
	for (int pass = 0; pass < 3; pass++) {
		BoxBlurJob jh = { buf, tmp, w, h, rad, zero_pad };
		par_for((h + 63) / 64, box_blur_h_worker, &jh);
		BoxBlurJob jv = { tmp, buf, w, h, rad, zero_pad };
		par_for((w + 63) / 64, box_blur_v_worker, &jv);
	}
	xfree(tmp);
	return true;
}

Rect op_select_smooth(Document *d, float radius) { return sel_mod_apply(d, SEL_MOD_SMOOTH, 3 * iclamp((int)(radius + 0.5f), 1, 250) + 2, radius, true); }

Rect op_select_feather(Document *d, float radius, bool canvas_bounds) { return sel_mod_apply(d, SEL_MOD_FEATHER, 3 * iclamp((int)(radius + 0.5f), 1, 250) + 2, radius, canvas_bounds); }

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

/* Color Range, ported from PhotoCraft (crates/algo/src/selection.rs, storytold/photocraft
 * d185a08b5, MIT/Apache-2.0), which reconstructed Photoshop's by observation: on an 8-bit sRGB
 * photo its Sampled Colors mask matches Photoshop 2024 to about half a level on average.
 * Lab is CIE D50 (the ICC connection space): L 0..100, a and b about -128..127. */
static float g_cr_lin[256];
static volatile bool g_cr_lin_ready;

static float cr_srgb_lin(float c) { return c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f); }
static float cr_lab_f(float t) { return t > 216.0f / 24389.0f ? cbrtf(t) : (24389.0f / 27.0f * t + 16.0f) / 116.0f; }

static void cr_lab_from_lin(const float lin[3], float lab[3]) { /* sRGB, Bradford-adapted to D50 */
	float x = (0.4360747f * lin[0] + 0.3850649f * lin[1] + 0.1430804f * lin[2]) / 0.9642f;
	float y = 0.2225045f * lin[0] + 0.7168786f * lin[1] + 0.0606169f * lin[2];
	float z = (0.0139322f * lin[0] + 0.0971045f * lin[1] + 0.7141733f * lin[2]) / 0.8249f;
	float fx = cr_lab_f(x), fy = cr_lab_f(y), fz = cr_lab_f(z);
	lab[0] = 116.0f * fy - 16.0f;
	lab[1] = 500.0f * (fx - fy);
	lab[2] = 200.0f * (fy - fz);
}

/* Photoshop compares 8-bit documents on the 8-bit Lab grid: L in 1/2.55 steps, a and b whole units. */
static void cr_quantize_lab8(float lab[3]) {
	lab[0] = roundf(lab[0] * 2.55f) / 2.55f;
	lab[1] = roundf(lab[1]);
	lab[2] = roundf(lab[2]);
}

void op_color_range_lab(const float rgb[3], float lab[3]) {
	float lin[3] = { cr_srgb_lin(fclamp(rgb[0], 0, 1)), cr_srgb_lin(fclamp(rgb[1], 0, 1)), cr_srgb_lin(fclamp(rgb[2], 0, 1)) };
	cr_lab_from_lin(lin, lab);
	cr_quantize_lab8(lab); /* cphoto's Color Range reads 8-bit pixels (op_read_source_region_u8) */
}

static void cr_lin_init(void) {
	if (!g_cr_lin_ready) {
		for (int i = 0; i < 256; i++) g_cr_lin[i] = cr_srgb_lin(i / 255.0f);
		g_cr_lin_ready = true;
	}
}

static void cr_lab8(const uint8_t p[4], float lab[3]) {
	cr_lin_init();
	float lin[3] = { g_cr_lin[p[0]], g_cr_lin[p[1]], g_cr_lin[p[2]] };
	cr_lab_from_lin(lin, lab);
	cr_quantize_lab8(lab);
}

void op_color_range_prepare(ColorRangeOptions *o) {
	int n = imin(o->nsamples, CR_MAX_SAMPLES);
	for (int i = 0; i < n; i++) op_color_range_lab(o->samples[i].rgb, o->sample_lab[i]);
	if (!o->has_box) { /* the box the samples span ("Add to Sample" grows it) */
		float lab[3];
		if (n <= 0) op_color_range_lab(o->sampled_rgb, lab);
		for (int c = 0; c < 3; c++) {
			o->box_lo[c] = o->box_hi[c] = n > 0 ? o->sample_lab[0][c] : lab[c];
			for (int i = 1; i < n; i++) {
				o->box_lo[c] = fminf(o->box_lo[c], o->sample_lab[i][c]);
				o->box_hi[c] = fmaxf(o->box_hi[c], o->sample_lab[i][c]);
			}
		}
	}
	o->prepared = true;
}

/* "Subtract from Sample" as Photoshop does it: each Lab axis on its own, w the axis's width at
 * this Fuzziness (L: fuzz/2.55, a and b: a third of fuzz*256/255) and q = w/5. Inside the box the
 * nearer edge moves onto the value (the upper one on a tie); on an edge or within w outside it,
 * that edge moves in to the first of m+q .. m+5q beyond it; further out nothing changes. */
void op_color_range_subtract(float lo[3], float hi[3], const float lab[3], float fuzziness) {
	float fz = fmaxf(fuzziness, 0.0f);
	for (int k = 0; k < 3; k++) {
		float m = lab[k], w = k == 0 ? fz / 2.55f : fz * 256.0f / 255.0f / 3.0f;
		if (m > lo[k] && m < hi[k]) {
			if (m - lo[k] < hi[k] - m) lo[k] = m;
			else hi[k] = m;
			continue;
		}
		float q = w / 5.0f;
		if (q <= 0.0f) continue;
		float d = m <= lo[k] ? lo[k] - m : m - hi[k];
		float n = floorf(d / q) + 1.0f;
		if (n > 5.0f) continue;
		if (m <= lo[k]) lo[k] = fminf(m + n * q, hi[k]);
		else hi[k] = fmaxf(m - n * q, lo[k]);
	}
}

static float cr_outside(float v, float lo, float hi) { return fmaxf(fmaxf(lo - v, v - hi), 0.0f); }

/* On the 8-bit grid a and b steps are uneven: above the range half a unit more, below it half less. */
static float cr_ab8(float v, float lo, float hi) { return v > hi ? v - hi + 0.5f : v < lo ? fmaxf(lo - v - 0.5f, 0.0f) : 0.0f; }

/* How much a Lab colour belongs to the box: per axis the distance outside it in 8-bit Lab units
 * (L*2.55, a and b weighted x3), the largest of the three through a quadratic B-spline of width
 * fuzz*256/255 (full at the box, half at half the width), quantised to 256 levels. */
float op_color_range_coverage(const float lab[3], const float lo[3], const float hi[3], float fuzz) {
	if (fuzz <= 0.0f) {
		float d = fmaxf(cr_outside(lab[0], lo[0], hi[0]) * 2.55f, fmaxf(cr_outside(lab[1], lo[1], hi[1]), cr_outside(lab[2], lo[2], hi[2])));
		return d < 0.5f ? 1.0f : 0.0f;
	}
	float dl = cr_outside(lab[0], lo[0], hi[0]) * 2.55f;
	float da = 3.0f * cr_ab8(lab[1], lo[1], hi[1]), db = 3.0f * cr_ab8(lab[2], lo[2], hi[2]);
	float t = fmaxf(dl, fmaxf(da, db)) / (fuzz * 256.0f / 255.0f);
	float v = t <= 0.5f ? 1.0f - 2.0f * t * t : t < 1.0f ? 2.0f * (1.0f - t) * (1.0f - t) : 0.0f;
	return fclamp(floorf(v * 256.0f), 0.0f, 255.0f) / 255.0f;
}

float op_color_range_pixel(const uint8_t p[4], float px, float py, int w, int h, const ColorRangeOptions *o) {
	float score = 0.0f;
	if (p[3] == 0) return o->invert ? 1.0f : 0.0f;
	float rgb[3] = { p[0] / 255.0f, p[1] / 255.0f, p[2] / 255.0f };
	float fuzz = fclamp(o->fuzziness, 0.0f, 200.0f);
	if (o->kind == CR_SAMPLED) {
		float lab[3];
		cr_lab8(p, lab);
		score = op_color_range_coverage(lab, o->box_lo, o->box_hi, fuzz);
		if (o->localized && o->nsamples > 0 && score > 0.0f) { /* Range: % of the longer side, to the nearest sample */
			float radius = fmaxf(1.0f, fclamp(o->range, 0.0f, 100.0f) / 100.0f * (float)imax(w, h)), near = 0.0f;
			for (int i = 0; i < imin(o->nsamples, CR_MAX_SAMPLES); i++)
				near = fmaxf(near, fclamp(1.0f - hypotf(px - o->samples[i].x, py - o->samples[i].y) / radius, 0.0f, 1.0f));
			score *= near;
		}
	} else if (o->kind >= CR_REDS && o->kind <= CR_MAGENTAS) {
		/* full at the family's hue, none 60 degrees away, times chroma, darker weighing more by
		 * 2 - max: within one level of Photoshop 2025 on 126 colours each (PhotoCraft #5243) */
		float mx = fmaxf(rgb[0], fmaxf(rgb[1], rgb[2])), mn = fminf(rgb[0], fminf(rgb[1], rgb[2])), c = mx - mn;
		if (c > 0.0f) {
			float hh = mx == rgb[0] ? fmodf((rgb[1] - rgb[2]) / c + 6.0f, 6.0f) : mx == rgb[1] ? (rgb[2] - rgb[0]) / c + 2.0f : (rgb[0] - rgb[1]) / c + 4.0f;
			float dh = fmodf(hh * 60.0f - 60.0f * (float)(o->kind - CR_REDS) + 720.0f, 360.0f);
			dh = fminf(dh, 360.0f - dh);
			score = fclamp(fclamp(1.0f - dh / 60.0f, 0.0f, 1.0f) * c * (2.0f - mx), 0.0f, 1.0f);
		}
	} else if (o->kind == CR_SKIN_TONES) { /* an ellipse in the YCbCr chroma plane (Chai & Ngan 1999) */
		float r = rgb[0] * 255.0f, g = rgb[1] * 255.0f, b = rgb[2] * 255.0f;
		float y = 0.299f * r + 0.587f * g + 0.114f * b;
		float cb = 128.0f - 0.168736f * r - 0.331264f * g + 0.5f * b - 104.0f;
		float cr = 128.0f + 0.5f * r - 0.418688f * g - 0.081312f * b - 158.0f;
		float sn = -0.6427876f, cs = 0.7660444f; /* -40 degrees */
		float d = hypotf((cs * cb + sn * cr) / 22.0f, (cs * cr - sn * cb) / 14.0f);
		score = fclamp(1.0f - (d - 1.0f) / fmaxf(fuzz / 100.0f, 1e-3f), 0.0f, 1.0f) *
			fclamp((y - 25.0f) / 30.0f, 0.0f, 1.0f) * fclamp((250.0f - y) / 20.0f, 0.0f, 1.0f);
	} else if (o->kind == CR_HIGHLIGHTS || o->kind == CR_MIDTONES || o->kind == CR_SHADOWS) {
		/* Rec. 601 luma levels: shadows 0..65, midtones 105..150, highlights 190..255, falling off
		 * over Fuzziness read as a percentage (Photoshop's tone Fuzziness is 0..100 %, default 20) */
		float lo = o->kind == CR_SHADOWS ? 0.0f : o->kind == CR_MIDTONES ? 105.0f : 190.0f;
		float hi = o->kind == CR_SHADOWS ? 65.0f : o->kind == CR_MIDTONES ? 150.0f : 255.0f;
		float l = fclamp(0.299f * rgb[0] + 0.587f * rgb[1] + 0.114f * rgb[2], 0.0f, 1.0f) * 255.0f;
		float out = l < lo ? lo - l : l > hi ? l - hi : 0.0f;
		score = fclamp(1.0f - out / fmaxf(fminf(fuzz, 100.0f) / 100.0f * 255.0f, 1e-3f), 0.0f, 1.0f);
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

typedef struct { Surface src_px; int ox, oy, dw, dh; ColorRangeOptions o; SelOp op; } ColorRangeDefer;

static void cr_defer_free(void *vp) { surface_free(&((ColorRangeDefer *)vp)->src_px); }

static void cr_defer_tile_fn(Surface *dst, const Surface *old_sel, Rect r, const void *vp) {
	const ColorRangeDefer *c = (const ColorRangeDefer *)vp;
	int rw = rect_w(r), rh = rect_h(r);
	if (rw <= 0 || rh <= 0) return;
	size_t n = (size_t)rw * rh;
	float *fb = xmalloc(n * 4u * sizeof(float)), *cur = xmalloc(n * sizeof(float));
	surface_read_rgba_region(&c->src_px, rect_make(r.x0 - c->ox, r.y0 - c->oy, r.x1 - c->ox, r.y1 - c->oy), fb);
	if (c->op != SEL_NEW) surface_read_mask_region(old_sel, r, cur);
	for (int y = 0; y < rh; y++) for (int x = 0; x < rw; x++) {
		size_t i = (size_t)y * rw + x;
		uint8_t p[4] = {
			(uint8_t)iclamp((int)(fb[i * 4] * 255.0f + 0.5f), 0, 255),
			(uint8_t)iclamp((int)(fb[i * 4 + 1] * 255.0f + 0.5f), 0, 255),
			(uint8_t)iclamp((int)(fb[i * 4 + 2] * 255.0f + 0.5f), 0, 255),
			(uint8_t)iclamp((int)(fb[i * 4 + 3] * 255.0f + 0.5f), 0, 255),
		};
		float s = op_color_range_pixel(p, (float)(r.x0 + x), (float)(r.y0 + y), c->dw, c->dh, &c->o);
		if (c->op == SEL_NEW) cur[i] = s;
		else if (c->op == SEL_ADD) cur[i] = fmax2(cur[i], s);
		else if (c->op == SEL_SUB) cur[i] = cur[i] * (1.0f - s);
		else cur[i] = cur[i] * s;
	}
	surface_write_mask_region(dst, r, cur);
	xfree(cur); xfree(fb);
}

Rect op_color_range(Document *d, const Layer *l, const ColorRangeOptions *o, SelOp op) {
	if (!d || !o) return rect_make(0, 0, 0, 0);
	const Layer *src_l = (l && l->kind == LAYER_RASTER) ? l : NULL;
	ColorRangeOptions oc = *o;
	if (!oc.prepared) op_color_range_prepare(&oc);
	cr_lin_init();
	if (src_l && (int64_t)d->w * d->h > 512LL * 512LL) {
		if (!d->has_selection && op == SEL_ADD) op = SEL_NEW;
		if (!d->has_selection && (op == SEL_SUB || op == SEL_INTERSECT)) return rect_make(0, 0, 0, 0);
		Rect db = doc_bounds(d), old = d->has_selection ? rect_isect(surface_tile_bounds(&d->selection), db) : rect_make(0, 0, 0, 0);
		Rect work = op == SEL_INTERSECT ? old : db;
		if (op == SEL_NEW) surface_clear(&d->selection);
		if (!rect_is_empty(work)) {
			ColorRangeDefer cd = { .ox = src_l->ox, .oy = src_l->oy, .dw = d->w, .dh = d->h, .o = oc, .op = op };
			surface_clone(&cd.src_px, &src_l->pixels);
			DeferOp dop = { .fn = cr_defer_tile_fn, .params = &cd, .psize = sizeof cd, .free_params = cr_defer_free, .all_tiles = true };
			surface_defer_op(&d->selection, work, &dop);
			d->has_selection = true;
			sel_fill_or_drop(d);
		}
		return rect_union(old, work);
	}
	int tw = (d->w + TILE_SIZE - 1) / TILE_SIZE, th = (d->h + TILE_SIZE - 1) / TILE_SIZE, nt = tw * th;
	uint8_t **tile_out = xcalloc((size_t)nt, sizeof(uint8_t *));
	ColorRangeJob job = { d, src_l, &oc, tw, th, tile_out };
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
