#define PC_MEM_TAG MEM_SCRATCH
#include "ops.h"
#include "trace/trace.h"
#include "compose.h"

/* ---------------- selection ---------------- */

Rect sel_bounds(const Document *d) {
	if (!d->has_selection) return rect_make(0, 0, 0, 0);
	static __declspec(thread) uint64_t c_id, c_ver;
	static __declspec(thread) int c_cnt, c_w, c_h;
	static __declspec(thread) Rect c_r;
	if (c_id == d->id && c_ver == d->selection.ver && c_cnt == d->selection.count && c_w == d->w && c_h == d->h)
		return c_r;
	c_r = rect_isect(surface_content_bounds(&d->selection), doc_bounds(d));
	c_id = d->id; c_ver = d->selection.ver; c_cnt = d->selection.count; c_w = d->w; c_h = d->h;
	return c_r;
}

void sel_normalize(Document *d) {
	surface_prune(&d->selection);
	if (d->selection.count == 0) d->has_selection = false;
}

static void rect_shape(void *ctx, Rect r, float *m);

static Rect sel_apply_shape_impl(Document *d, Rect sb, ShapeFn fn, void *ctx, SelOp op) {
	Rect db = doc_bounds(d);
	Rect old = d->has_selection ? rect_isect(surface_tile_bounds(&d->selection), db) : rect_make(0, 0, 0, 0);
	sb = rect_isect(sb, db);
	if (!d->has_selection && op == SEL_ADD) op = SEL_NEW;
	if (!d->has_selection && (op == SEL_SUB || op == SEL_INTERSECT)) return rect_make(0, 0, 0, 0);
	if (op == SEL_NEW && fn == rect_shape) {
		surface_clear(&d->selection);
		if (!rect_is_empty(sb)) {
			float one = 1.0f;
			surface_fill_rect(&d->selection, sb, &one);
			d->has_selection = true;
		} else {
			d->has_selection = false;
		}
		return rect_union(old, sb);
	}
	if (op == SEL_NEW) {
		surface_clear(&d->selection);
		d->has_selection = false;
	}
	Rect work = op == SEL_INTERSECT ? old : sb;
	if (!rect_is_empty(work)) {
		size_t n = (size_t)rect_w(work) * rect_h(work);
		float *shape = xcalloc(n, sizeof(float));
		float *cur = xmalloc(n * sizeof(float));
		Rect sw = rect_isect(work, sb);
		if (!rect_is_empty(sw)) {
			float *tmp = xcalloc((size_t)rect_w(sw) * rect_h(sw), sizeof(float));
			fn(ctx, sw, tmp);
			for (int y = sw.y0; y < sw.y1; y++)
				memcpy(shape + (size_t)(y - work.y0) * rect_w(work) + (sw.x0 - work.x0), tmp + (size_t)(y - sw.y0) * rect_w(sw), sizeof(float) * rect_w(sw));
			xfree(tmp);
		}
		surface_read_mask_region(&d->selection, work, cur);
		for (size_t i = 0; i < n; i++) {
			float s = shape[i], c = cur[i];
			switch (op) {
			case SEL_NEW: c = s; break;
			case SEL_ADD: c = fmax2(c, s); break;
			case SEL_SUB: c = c * (1.0f - s); break;
			case SEL_INTERSECT: c = c * s; break;
			}
			cur[i] = c;
		}
		surface_write_mask_region(&d->selection, work, cur);
		xfree(shape);
		xfree(cur);
	}
	d->has_selection = true;
	sel_normalize(d);
	return rect_union(old, sb);
}

static void rect_shape(void *ctx, Rect r, float *m) {
	(void)ctx;
	for (size_t i = 0; i < (size_t)rect_w(r) * rect_h(r); i++) m[i] = 1.0f;
}

Rect sel_rect(Document *d, Rect r, SelOp op) { return sel_apply_shape(d, r, rect_shape, NULL, op); }

typedef struct { float cx, cy, rx, ry; bool aa; } EllipseCtx;

static void ellipse_shape(void *ctx, Rect r, float *m) {
	EllipseCtx *e = ctx;
	int w = rect_w(r);
	for (int y = r.y0; y < r.y1; y++) {
		for (int x = r.x0; x < r.x1; x++) {
			float v = 0;
			if (e->aa) {
				for (int sy = 0; sy < 4; sy++)
					for (int sx = 0; sx < 4; sx++) {
						float px = (x + (sx + 0.5f) / 4 - e->cx) / e->rx, py = (y + (sy + 0.5f) / 4 - e->cy) / e->ry;
						if (px * px + py * py <= 1.0f) v += 1.0f / 16;
					}
			} else {
				float px = (x + 0.5f - e->cx) / e->rx, py = (y + 0.5f - e->cy) / e->ry;
				v = px * px + py * py <= 1.0f ? 1.0f : 0.0f;
			}
			m[(size_t)(y - r.y0) * w + (x - r.x0)] = v;
		}
	}
}

Rect sel_ellipse(Document *d, Rect r, SelOp op, bool aa) {
	if (rect_is_empty(r)) return sel_apply_shape(d, r, rect_shape, NULL, op);
	EllipseCtx e = { (r.x0 + r.x1) * 0.5f, (r.y0 + r.y1) * 0.5f, rect_w(r) * 0.5f, rect_h(r) * 0.5f, aa };
	return sel_apply_shape(d, r, ellipse_shape, &e, op);
}

typedef struct { const float *xy; int n; bool aa; } PolyCtx;

static int cmp_float(const void *a, const void *b) {
	float x = *(const float *)a, y = *(const float *)b;
	return (x > y) - (x < y);
}

/* Even-odd scanline fill with 4 sub-scanlines and exact horizontal span coverage. */
static void polygon_shape(void *ctx, Rect r, float *m) {
	PolyCtx *p = ctx;
	int w = rect_w(r);
	float *xs = xmalloc(sizeof(float) * (p->n + 1));
	int subs = p->aa ? 4 : 1;
	for (int y = r.y0; y < r.y1; y++) {
		float *row = m + (size_t)(y - r.y0) * w;
		for (int s = 0; s < subs; s++) {
			float sy = y + (s + 0.5f) / subs;
			int k = 0;
			for (int i = 0; i < p->n; i++) {
				float x0 = p->xy[2 * i], y0 = p->xy[2 * i + 1];
				float x1 = p->xy[2 * ((i + 1) % p->n)], y1 = p->xy[2 * ((i + 1) % p->n) + 1];
				if ((y0 <= sy && y1 > sy) || (y1 <= sy && y0 > sy)) xs[k++] = x0 + (sy - y0) / (y1 - y0) * (x1 - x0);
			}
			qsort(xs, k, sizeof(float), cmp_float);
			for (int i = 0; i + 1 < k; i += 2) {
				float a = fmax2(xs[i], (float)r.x0), b = fmin2(xs[i + 1], (float)r.x1);
				if (b <= a) continue;
				if (!p->aa) {
					for (int x = (int)ceilf(a - 0.5f); x < (int)ceilf(b - 0.5f); x++)
						if (x >= r.x0 && x < r.x1) row[x - r.x0] = 1.0f;
					continue;
				}
				int xa = (int)floorf(a), xb = (int)floorf(b);
				float wgt = 1.0f / subs;
				if (xa == xb) { if (xa >= r.x0 && xa < r.x1) row[xa - r.x0] += (b - a) * wgt; continue; }
				if (xa >= r.x0) row[xa - r.x0] += (xa + 1 - a) * wgt;
				for (int x = xa + 1; x < xb; x++) row[x - r.x0] += wgt;
				if (xb < r.x1) row[xb - r.x0] += (b - xb) * wgt;
			}
		}
		for (int x = 0; x < w; x++) row[x] = fclamp(row[x], 0, 1);
	}
	xfree(xs);
}

Rect sel_polygon(Document *d, const float *xy, int n, SelOp op, bool aa) {
	if (n < 3) return rect_make(0, 0, 0, 0);
	float x0 = xy[0], y0 = xy[1], x1 = xy[0], y1 = xy[1];
	for (int i = 1; i < n; i++) {
		x0 = fmin2(x0, xy[2 * i]); x1 = fmax2(x1, xy[2 * i]);
		y0 = fmin2(y0, xy[2 * i + 1]); y1 = fmax2(y1, xy[2 * i + 1]);
	}
	PolyCtx p = { xy, n, aa };
	Rect b = rect_make((int)floorf(x0), (int)floorf(y0), (int)ceilf(x1) + 1, (int)ceilf(y1) + 1);
	return sel_apply_shape(d, b, polygon_shape, &p, op);
}

Rect sel_all(Document *d) {
	float one = 1.0f;
	surface_clear(&d->selection);
	surface_fill_rect(&d->selection, doc_bounds(d), &one);
	d->has_selection = true;
	return doc_bounds(d);
}

Rect sel_none(Document *d) {
	Rect b = d->has_selection ? surface_tile_bounds(&d->selection) : rect_make(0, 0, 0, 0);
	surface_clear(&d->selection);
	d->has_selection = false;
	return b;
}

Rect sel_invert(Document *d) {
	Rect db = doc_bounds(d);
	size_t n = (size_t)d->w * d->h;
	if (!d->has_selection) return sel_all(d);
	/* a band of tile rows at a time: the whole document in floats could end the process */
	(void)n;
	float *m = xmalloc((size_t)d->w * TILE_SIZE * sizeof(float));
	for (int y0 = 0; y0 < d->h; y0 += TILE_SIZE) {
		Rect band = rect_make(0, y0, d->w, imin(d->h, y0 + TILE_SIZE));
		size_t bn = (size_t)rect_w(band) * rect_h(band);
		surface_read_mask_region(&d->selection, band, m);
		for (size_t i = 0; i < bn; i++) m[i] = 1.0f - m[i];
		surface_write_mask_region(&d->selection, band, m);
	}
	xfree(m);
	sel_normalize(d);
	return db;
}

/* ---------------- fills ---------------- */

/* Applies f(row, coverage) over r, where coverage is the selection (or NULL for 1). */
/* RowFn is declared in ops.h. */

/* One band = one row of tiles (tile-aligned: a band starting mid-tile would put two tile rows in
 * one band, and each worker only did its first). Each worker reads, maps and keeps one tile of the
 * band in its slice of the band's buffers; the writes stay serial (surface tables are not
 * thread-safe to grow or detach). */
typedef struct {
	const Document *d;
	const Layer *l;
	Rect band;
	int tx0;
	RowFn fn;
	void *ctx;
	float *px, *sel; /* TILE_SIZE^2 x 4 (and x 1) floats per tile of the band (only when direct_tiles == NULL) */
	Tile **direct_tiles;
	bool has_sel;
} MapBandCtx;

static Rect map_tile_rect(const MapBandCtx *mc, int i) {
	return rect_isect(tile_rect(mc->tx0 + i, tile_of(mc->band.y0)), mc->band);
}

static void map_tile_worker(void *p, int i) {
	MapBandCtx *mc = p;
	Rect tb = map_tile_rect(mc, i);
	if (rect_is_empty(tb)) return;
	int rw = rect_w(tb), rh = rect_h(tb);
	size_t n = (size_t)rw * (size_t)rh;
	float *buf = mc->direct_tiles ? compose_scratch_slot(25, n * 4) : (mc->px + (size_t)i * TILE_SIZE * TILE_SIZE * 4);
	float *sel = mc->direct_tiles ? (mc->has_sel ? compose_scratch_slot(26, n) : NULL)
		: (mc->sel ? mc->sel + (size_t)i * TILE_SIZE * TILE_SIZE : NULL);
	Rect ltb = rect_make(tb.x0 - mc->l->ox, tb.y0 - mc->l->oy, tb.x1 - mc->l->ox, tb.y1 - mc->l->oy);
	surface_read_rgba_region(&mc->l->pixels, ltb, buf);
	if (sel) surface_read_mask_region(&mc->d->selection, tb, sel);
	for (int y = tb.y0; y < tb.y1; y++) {
		size_t row_off = (size_t)(y - tb.y0) * (size_t)rw;
		mc->fn(mc->ctx, tb.x0, y, rw, buf + row_off * 4, sel ? sel + row_off : NULL);
	}
	if (mc->direct_tiles) {
		Tile *dt = mc->direct_tiles[i];
		uint8_t *t = tile_pin_mut(dt);
		PixelFormat fmt = mc->l->pixels.fmt;
		int ch = pf_channels(fmt);
		bool rgba8 = fmt.mode == MODE_RGB && fmt.sample == SAMPLE_U8 && fmt.alpha;
		for (int y = ltb.y0; y < ltb.y1; y++) {
			const float *row = buf + (size_t)(y - ltb.y0) * (size_t)rw * 4;
			size_t base = ((size_t)(y & (TILE_SIZE - 1)) * TILE_SIZE + (ltb.x0 & (TILE_SIZE - 1))) * (size_t)ch;
			if (rgba8) raster_pack_rgba8_simd(t + base, row, rw);
			else {
				float px[MAX_CHANNELS];
				for (int x = 0; x < rw; x++, row += 4, base += (size_t)ch) {
					pf_from_rgba(fmt, row, px);
					for (int c = 0; c < ch; c++) write_sample(t, fmt.sample, base + (size_t)c, px[c]);
				}
			}
		}
		tile_unpin_mut(dt);
	}
}

static void map_pixels(Document *d, Layer *l, Rect r, RowFn fn, void *ctx) {
	r = rect_isect(r, doc_bounds(d));
	if (rect_is_empty(r)) return;
	int tx0 = tile_of(r.x0), tx1 = tile_of(r.x1 - 1), ntx = tx1 - tx0 + 1;
	bool direct = (l->ox == 0 && l->oy == 0);
	if (direct) {
		Tile *stk[64];
		Tile **dtiles = ntx <= 64 ? stk : xmalloc((size_t)ntx * sizeof(Tile *));
		for (int ty = tile_of(r.y0); ty <= tile_of(r.y1 - 1); ty++) {
			Rect band = rect_isect(rect_make(r.x0, ty * TILE_SIZE, r.x1, (ty + 1) * TILE_SIZE), r);
			for (int i = 0; i < ntx; i++) {
				Rect tb = rect_isect(tile_rect(tx0 + i, ty), band);
				dtiles[i] = rect_is_empty(tb) ? NULL : surface_tile_mut(&l->pixels, tx0 + i, ty);
			}
			MapBandCtx mc = { d, l, band, tx0, fn, ctx, NULL, NULL, dtiles, d->has_selection };
			if (ntx == 1) map_tile_worker(&mc, 0);
			else par_for(ntx, map_tile_worker, &mc);
		}
		if (dtiles != stk) xfree(dtiles);
		return;
	}
	size_t per = (size_t)TILE_SIZE * TILE_SIZE;
	float *px = xmalloc((size_t)ntx * per * 4 * sizeof(float));
	float *sel = d->has_selection ? xmalloc((size_t)ntx * per * sizeof(float)) : NULL;
	for (int ty = tile_of(r.y0); ty <= tile_of(r.y1 - 1); ty++) {
		Rect band = rect_isect(rect_make(r.x0, ty * TILE_SIZE, r.x1, (ty + 1) * TILE_SIZE), r);
		MapBandCtx mc = { d, l, band, tx0, fn, ctx, px, sel, NULL, d->has_selection };
		if (ntx == 1) map_tile_worker(&mc, 0);
		else par_for(ntx, map_tile_worker, &mc);
		for (int i = 0; i < ntx; i++) {
			Rect tb = map_tile_rect(&mc, i);
			if (!rect_is_empty(tb)) {
				Rect ltb = rect_make(tb.x0 - l->ox, tb.y0 - l->oy, tb.x1 - l->ox, tb.y1 - l->oy);
				surface_write_rgba_region(&l->pixels, ltb, px + (size_t)i * per * 4);
			}
		}
	}
	xfree(px);
	xfree(sel);
}

void ops_map_pixels(Document *d, Layer *l, Rect r, RowFn fn, void *ctx) {
	map_pixels(d, l, r, fn, ctx);
}

typedef struct { float rgba[4]; BlendMode mode; float opacity; bool atop; } FillCtx;

static void fill_row(void *ctx, int x0, int y, int n, float *px, const float *cov) {
	const FillCtx *f = ctx;
	BlendMode m = f->mode == BLEND_DISSOLVE ? BLEND_NORMAL : f->mode;
	for (int i = 0; i < n; i++, px += 4) {
		float c = cov ? cov[i] : 1.0f;
		if (c <= 0.0f) continue;
		float a = c * f->opacity;
		if (f->atop && m == BLEND_NORMAL && f->mode != BLEND_DISSOLVE && a * f->rgba[3] == 1.0f) { memcpy(px, f->rgba, 3 * sizeof(float)); continue; }
		if (f->mode == BLEND_DISSOLVE) a = dither_noise(x0 + i, y) < a ? 1.0f : 0.0f;
		if (f->atop) composite_atop(m, px, f->rgba, a, px);
		else composite(m, px, f->rgba, a, px);
	}
}

static Rect op_fill_impl(Document *d, Layer *l, const float rgba[4], BlendMode mode, float opacity, bool preserve_alpha) {
	Rect r = d->has_selection ? sel_bounds(d) : doc_bounds(d);
	bool atop = preserve_alpha || doc_ptr_alpha_locked(d, l);
	if (!d->has_selection && !atop && (mode == BLEND_NORMAL || mode == BLEND_PASS_THROUGH) &&
		opacity >= 1.0f && rgba[3] >= 1.0f) {
		float c1[4] = { rgba[0], rgba[1], rgba[2], 1.0f }, px[MAX_CHANNELS] = { 0 };
		pf_from_rgba(l->pixels.fmt, c1, px);
		surface_fill_rect(&l->pixels, rect_make(r.x0 - l->ox, r.y0 - l->oy, r.x1 - l->ox, r.y1 - l->oy), px);
		return r;
	}
	FillCtx f = { { rgba[0], rgba[1], rgba[2], rgba[3] }, mode, opacity, atop };
	ops_map_pixels_later(d, l, r, fill_row, &f, sizeof f, NULL, atop);
	if (l->pixels.may_defer) return r;
	TileInterner in = { 0 }; /* a solid fill costs one tile per value (E2) */
	surface_share_uniform_in(&l->pixels, rect_make(r.x0 - l->ox, r.y0 - l->oy, r.x1 - l->ox, r.y1 - l->oy), &in);
	interner_free(&in);
	return r;
}

typedef struct { float bg[4]; bool to_bg; bool atop; } ClearCtx;

static void clear_row(void *ctx, int x0, int y, int n, float *px, const float *cov) {
	const ClearCtx *k = ctx;
	(void)x0; (void)y;
	for (int i = 0; i < n; i++, px += 4) {
		float c = cov ? cov[i] : 1.0f;
		if (c <= 0.0f) continue;
		if (k->to_bg) {
			if (k->atop) composite_atop(BLEND_NORMAL, px, k->bg, c, px);
			else composite(BLEND_NORMAL, px, k->bg, c, px);
		} else px[3] *= 1.0f - c;
	}
}

typedef struct {
	const Document *d;
	const Surface *sel;
	Rect r;
	int tx0, ty0, ntx;
	Tile **tiles;
} ClearTilesJob;

static void clear_tile_worker(void *ctx, int i) {
	ClearTilesJob *j = ctx;
	Tile *dt = j->tiles[i];
	if (!dt) return;
	int tx = j->tx0 + (i % j->ntx), ty = j->ty0 + (i / j->ntx);
	Rect tr = rect_isect(tile_rect(tx, ty), j->r);
	Tile *st = surface_tile_get(j->sel, tx, ty);
	if (!st) return;
	const uint8_t *sp = tile_pin(st);
	uint8_t *dp = tile_pin_mut(dt);
	for (int y = tr.y0; y < tr.y1; y++) {
		int ly = y & (TILE_SIZE - 1), lx0 = tr.x0 & (TILE_SIZE - 1), w = rect_w(tr);
		const uint8_t *srow = sp + (size_t)ly * TILE_SIZE + lx0;
		uint8_t *drow = dp + ((size_t)ly * TILE_SIZE + lx0) * 4;
		for (int x = 0; x < w; x++) {
			uint8_t m = srow[x];
			if (m == 255) drow[x * 4 + 3] = 0;
			else if (m > 0) drow[x * 4 + 3] = (uint8_t)(((uint32_t)drow[x * 4 + 3] * (255u - m) + 127u) / 255u);
		}
	}
	tile_unpin_mut(dt);
	tile_unpin(st);
}

Rect op_clear(Document *d, Layer *l, const float bg[4]) {
	Rect r = d->has_selection ? sel_bounds(d) : doc_bounds(d);
	bool alpha_locked = doc_ptr_alpha_locked(d, l);
	ClearCtx k = { { bg[0], bg[1], bg[2], bg[3] }, l->is_background || alpha_locked, alpha_locked && !l->is_background };
	if (!d->has_selection && !l->is_background && !alpha_locked) {
		surface_clear(&l->pixels);
		return r;
	}
	if (d->has_selection && !l->is_background && !alpha_locked && l->ox == 0 && l->oy == 0 &&
		l->pixels.fmt.mode == MODE_RGB && l->pixels.fmt.sample == SAMPLE_U8 && l->pixels.fmt.alpha &&
		l->pixels.def[3] == 0.0f && d->selection.fmt.mode == MODE_GRAYSCALE &&
		d->selection.fmt.sample == SAMPLE_U8 && !d->selection.fmt.alpha && !rect_is_empty(r)) {
		int tx0 = tile_of(r.x0), ty0 = tile_of(r.y0), tx1 = tile_of(r.x1 - 1), ty1 = tile_of(r.y1 - 1);
		int ntx = tx1 - tx0 + 1, nty = ty1 - ty0 + 1, nt = ntx * nty;
		Tile *stk[128];
		Tile **tiles = nt <= 128 ? stk : xcalloc((size_t)nt, sizeof(Tile *));
		if (nt <= 128) memset(tiles, 0, (size_t)nt * sizeof(Tile *));
		int work = 0;
		for (int ty = ty0; ty <= ty1; ty++) {
			for (int tx = tx0; tx <= tx1; tx++) {
				if (!surface_tile_get(&l->pixels, tx, ty)) continue;
				Tile *st = surface_tile_get(&d->selection, tx, ty);
				if (!st) continue;
				Rect tr = rect_isect(tile_rect(tx, ty), r);
				TileMeta sm;
				tile_meta_get(&d->selection, st, &sm);
				if (sm.opaque && rect_w(tr) == TILE_SIZE && rect_h(tr) == TILE_SIZE) {
					surface_drop_tile(&l->pixels, tx, ty);
					continue;
				}
				if (sm.nz_x1 <= sm.nz_x0) continue;
				tiles[(ty - ty0) * ntx + (tx - tx0)] = surface_tile_mut(&l->pixels, tx, ty);
				work++;
			}
		}
		if (work > 0) {
			ClearTilesJob job = { d, &d->selection, r, tx0, ty0, ntx, tiles };
			if (nt == 1) clear_tile_worker(&job, 0);
			else par_for(nt, clear_tile_worker, &job);
		}
		if (tiles != stk) xfree(tiles);
		surface_prune(&l->pixels);
		return r;
	}
	ops_map_pixels_later(d, l, r, clear_row, &k, sizeof k, NULL, !l->is_background);
	if (!l->is_background && !alpha_locked && !l->pixels.may_defer) surface_prune(&l->pixels);
	return r;
}

/* ---------------- sampling ---------------- */

void op_sample(const Document *d, const Layer *l, int x, int y, bool all_layers, float rgba[4]) {
	x = iclamp(x, 0, d->w - 1);
	y = iclamp(y, 0, d->h - 1);
	if (all_layers || !l) compose_region(d, rect_make(x, y, x + 1, y + 1), rgba);
	else surface_read_rgba(&l->pixels, x - l->ox, y - l->oy, rgba);
}

/* ---------------- paint bucket ---------------- */

typedef struct { const Document *d; const Layer *l; Rect r; bool all; uint8_t *out; } SrcJob;

static void read_band(void *ctx, int i) {
	SrcJob *j = ctx;
	int y0 = j->r.y0 + i * TILE_SIZE, y1 = imin(y0 + TILE_SIZE, j->r.y1);
	Rect b = rect_make(j->r.x0, y0, j->r.x1, y1);
	size_t n = (size_t)rect_w(b) * rect_h(b);
	float *buf = xmalloc(n * 4 * sizeof(float));
	if (j->all || !j->l) compose_region(j->d, b, buf);
	else surface_read_rgba_region(&j->l->pixels, rect_make(b.x0 - j->l->ox, b.y0 - j->l->oy, b.x1 - j->l->ox, b.y1 - j->l->oy), buf);
	uint8_t *o = j->out + (size_t)(y0 - j->r.y0) * rect_w(j->r) * 4;
	for (size_t k = 0; k < n * 4; k++) o[k] = (uint8_t)(fclamp(buf[k], 0, 1) * 255.0f + 0.5f);
	xfree(buf);
}

void op_read_source_region_u8(const Document *d, const Layer *l, Rect r, bool all_layers, uint8_t *out) {
	if (!d || !out || rect_is_empty(r)) return;
	SrcJob job = { d, l, r, all_layers || !l, out };
	par_for((rect_h(r) + TILE_SIZE - 1) / TILE_SIZE, read_band, &job);
}

static Rect op_bucket_impl(Document *d, Layer *l, int sx, int sy, const float rgba[4], const BucketOptions *o) {
	if (sx < 0 || sy < 0 || sx >= d->w || sy >= d->h) return rect_make(0, 0, 0, 0);
	int w = d->w, h = d->h;
	uint8_t *src = xmalloc_try((size_t)w * h * 4); /* document-sized: out of memory does nothing */
	if (!src) return rect_make(0, 0, 0, 0);
	op_read_source_region_u8(d, l, doc_bounds(d), o->all_layers, src);
	uint8_t *mask = xmalloc_try((size_t)w * h);
	if (!mask) { xfree(src); return rect_make(0, 0, 0, 0); }
	memset(mask, 0, (size_t)w * h);
	const uint8_t *seed = src + ((size_t)sy * w + sx) * 4;
	int tol = (int)(o->tolerance + 0.5f);
	uint8_t s0 = seed[0], s1 = seed[1], s2 = seed[2], s3 = seed[3];
#define MATCH(p) (abs((p)[0] - s0) <= tol && abs((p)[1] - s1) <= tol && abs((p)[2] - s2) <= tol && abs((p)[3] - s3) <= tol)
	int bx0 = w, by0 = h, bx1 = -1, by1 = -1;
	if (o->contiguous) {
		/* scanline flood fill with an explicit stack of seeds */
		int cap = 4096, top = 0;
		int *stack = xmalloc(sizeof(int) * 2 * cap);
		stack[top++] = sx; stack[top++] = sy;
		while (top) {
			int y = stack[--top], x = stack[--top];
			const uint8_t *row = src + (size_t)y * w * 4;
			uint8_t *mrow = mask + (size_t)y * w;
			if (mrow[x] || !MATCH(row + x * 4)) continue;
			int xl = x, xr = x;
			while (xl > 0 && !mrow[xl - 1] && MATCH(row + (xl - 1) * 4)) xl--;
			while (xr < w - 1 && !mrow[xr + 1] && MATCH(row + (xr + 1) * 4)) xr++;
			memset(mrow + xl, 1, xr - xl + 1);
			if (xl < bx0) bx0 = xl;
			if (xr > bx1) bx1 = xr;
			if (y < by0) by0 = y;
			if (y > by1) by1 = y;
			for (int dy = -1; dy <= 1; dy += 2) {
				int ny = y + dy;
				if (ny < 0 || ny >= h) continue;
				const uint8_t *nrow = src + (size_t)ny * w * 4;
				const uint8_t *nm = mask + (size_t)ny * w;
				bool in = false;
				for (int nx = xl; nx <= xr; nx++) {
					bool ok = !nm[nx] && MATCH(nrow + nx * 4);
					if (ok && !in) {
						if (top + 2 > cap * 2) { cap *= 2; stack = xrealloc(stack, sizeof(int) * 2 * cap); }
						stack[top++] = nx; stack[top++] = ny;
					}
					in = ok;
				}
			}
		}
		xfree(stack);
	} else {
		for (int y = 0; y < h; y++)
			for (int x = 0; x < w; x++)
				if (MATCH(src + ((size_t)y * w + x) * 4)) {
					mask[(size_t)y * w + x] = 1;
					if (x < bx0) bx0 = x;
					if (x > bx1) bx1 = x;
					if (y < by0) by0 = y;
					if (y > by1) by1 = y;
				}
	}
#undef MATCH
	xfree(src);
	Rect r = { 0, 0, 0, 0 };
	if (bx1 >= 0) {
		r = rect_make(imax(bx0 - 1, 0), imax(by0 - 1, 0), imin(bx1 + 2, w), imin(by1 + 2, h));
		size_t n = (size_t)rect_w(r) * rect_h(r);
		float *buf = xmalloc(n * 4 * sizeof(float));
		float *sel = NULL;
		Rect lr = rect_make(r.x0 - l->ox, r.y0 - l->oy, r.x1 - l->ox, r.y1 - l->oy);
		surface_read_rgba_region(&l->pixels, lr, buf);
		if (d->has_selection) { sel = xmalloc(n * sizeof(float)); surface_read_mask_region(&d->selection, r, sel); }
		bool atop = doc_ptr_alpha_locked(d, l);
		for (int y = r.y0; y < r.y1; y++) {
			for (int x = r.x0; x < r.x1; x++) {
				float c = mask[(size_t)y * w + x];
				if (o->antialias && c == 0.0f) {
					/* a soft one-pixel rim where the fill meets a matching neighbour */
					int k = 0;
					if (x > 0 && mask[(size_t)y * w + x - 1]) k++;
					if (x < w - 1 && mask[(size_t)y * w + x + 1]) k++;
					if (y > 0 && mask[(size_t)(y - 1) * w + x]) k++;
					if (y < h - 1 && mask[(size_t)(y + 1) * w + x]) k++;
					c = k ? 0.125f * k : 0.0f;
					c = fmin2(c, 0.5f);
				}
				size_t i = (size_t)(y - r.y0) * rect_w(r) + (x - r.x0);
				if (sel) c *= sel[i];
				if (c <= 0) continue;
				float a = c * o->opacity;
				float *px = buf + i * 4;
				BlendMode m = o->mode;
				if (m == BLEND_DISSOLVE) { a = dither_noise(x, y) < a ? 1.0f : 0.0f; m = BLEND_NORMAL; }
				if (atop) composite_atop(m, px, rgba, a, px);
				else composite(m, px, rgba, a, px);
			}
		}
		surface_write_rgba_region(&l->pixels, lr, buf);
		xfree(buf);
		xfree(sel);
	}
	xfree(mask);
	return r;
}

/* ---------------- gradient ---------------- */

typedef struct {
	float x0, y0, dx, dy, len2, len;
	float fg[4], bg[4];
	GradientOptions o;
	bool has_lut;
	FxGradLut lut;
	bool atop;
} GradCtx;

void op_gradient_eval_preset(int preset, bool transparency, bool reverse, float t, const float fg[4], const float bg[4], float out[4]) {
	t = fclamp(t, 0, 1);
	if (reverse) t = 1.0f - t;
	if (preset == 1) { /* FG to Transparent */
		out[0] = fg[0]; out[1] = fg[1]; out[2] = fg[2];
		out[3] = fg[3] * (1.0f - t);
	} else if (preset == 2) { /* Black to White */
		out[0] = out[1] = out[2] = t;
		out[3] = 1.0f;
	} else if (preset == 3) { /* Spectrum */
		float h = t * 6.0f;
		int hi = (int)floorf(h) % 6;
		float f = h - floorf(h);
		float q = 1.0f - f;
		switch (hi) {
		case 0: out[0] = 1; out[1] = f; out[2] = 0; break;
		case 1: out[0] = q; out[1] = 1; out[2] = 0; break;
		case 2: out[0] = 0; out[1] = 1; out[2] = f; break;
		case 3: out[0] = 0; out[1] = q; out[2] = 1; break;
		case 4: out[0] = f; out[1] = 0; out[2] = 1; break;
		default: out[0] = 1; out[1] = 0; out[2] = q; break;
		}
		out[3] = 1.0f;
	} else { /* FG to BG */
		for (int i = 0; i < 4; i++) out[i] = fg[i] + (bg[i] - fg[i]) * t;
	}
	if (!transparency) out[3] = 1.0f;
}

static void grad_row(void *ctx, int x0, int y, int n, float *px, const float *cov) {
	const GradCtx *g = ctx;
	float vy = (float)y + 0.5f - g->y0;
	float inv_l2 = g->len2 > 0.0f ? 1.0f / g->len2 : 0.0f;
	float dir_ang = g->o.type == GRAD_ANGLE ? atan2f(g->dy, g->dx) : 0.0f;
	for (int i = 0; i < n; i++, px += 4) {
		float c = cov ? cov[i] : 1.0f;
		if (c <= 0.0f) continue;
		float vx = (float)(x0 + i) + 0.5f - g->x0;
		float t_lin = g->len2 > 0.0f ? (vx * g->dx + vy * g->dy) * inv_l2 : 1.0f;
		float u_y = g->len2 > 0.0f ? (-vx * g->dy + vy * g->dx) * inv_l2 : 1.0f;
		float t;
		switch (g->o.type) {
		case GRAD_RADIAL: t = g->len > 0.0f ? sqrtf(vx * vx + vy * vy) / g->len : 1.0f; break;
		case GRAD_ANGLE: {
			float a = atan2f(vy, vx) - dir_ang;
			t = a * (1.0f / (2.0f * 3.14159265f));
			t -= floorf(t);
			break;
		}
		case GRAD_REFLECTED: t = g->len2 > 0.0f ? fabsf(t_lin) : 1.0f; break;
		case GRAD_DIAMOND: t = g->len2 > 0.0f ? fabsf(t_lin) + fabsf(u_y) : 1.0f; break;
		default: t = t_lin; break;
		}
		float col[4];
		if (g->has_lut) {
			float gt = fclamp(t, 0.0f, 1.0f);
			if (g->o.reverse) gt = 1.0f - gt;
			op_gradient_lut_sample(&g->lut, gt, col);
			if (!g->o.transparency) col[3] = 1.0f;
		} else {
			op_gradient_eval_preset(g->o.preset, g->o.transparency, g->o.reverse, t, g->fg, g->bg, col);
		}
		if (g->o.dither) {
			float dn = (dither_noise(x0 + i, y) - 0.5f) / 255.0f;
			for (int k = 0; k < 3; k++) col[k] = fclamp(col[k] + dn, 0.0f, 1.0f);
		}
		float a = c * g->o.opacity;
		BlendMode m = g->o.mode;
		if (m == BLEND_DISSOLVE) { a = dither_noise(x0 + i, y) < a ? 1.0f : 0.0f; m = BLEND_NORMAL; }
		if (g->atop) composite_atop(m, px, col, a, px);
		else composite(m, px, col, a, px);
	}
}

static Rect op_gradient_impl(Document *d, Layer *l, float x0, float y0, float x1, float y1, const float fg[4], const float bg[4], const GradientOptions *o) {
	GradCtx g;
	g.x0 = x0; g.y0 = y0; g.dx = x1 - x0; g.dy = y1 - y0;
	g.len2 = g.dx * g.dx + g.dy * g.dy;
	g.len = sqrtf(g.len2);
	memcpy(g.fg, fg, sizeof g.fg);
	memcpy(g.bg, bg, sizeof g.bg);
	g.o = *o;
	g.has_lut = o->custom.nc >= 1;
	if (g.has_lut) op_gradient_lut_build(&o->custom, &g.lut);
	g.atop = doc_ptr_alpha_locked(d, l);
	Rect r = d->has_selection ? sel_bounds(d) : doc_bounds(d);
	ops_map_pixels_later(d, l, r, grad_row, &g, sizeof g, NULL, g.atop);
	return r;
}

/* ---------------- move ---------------- */

static Rect op_move_impl(Surface *target, const Surface *pre, const Surface *sel_pre, int dx, int dy, Rect doc) {
	if (!sel_pre) {
		Rect old = surface_tile_bounds(target);
		Surface moved;
		surface_translated(&moved, pre, dx, dy);
		surface_free(target);
		*target = moved;
		return rect_union(old, surface_tile_bounds(target));
	}
	Rect sb = rect_isect(surface_content_bounds(sel_pre), doc);
	if (rect_is_empty(sb)) return sb;
	Rect moved = rect_make(sb.x0 + dx, sb.y0 + dy, sb.x1 + dx, sb.y1 + dy);
	Rect r = rect_union(sb, rect_isect(moved, doc));
	Rect oldr = surface_tile_bounds(target);
	surface_assign(target, pre);
	size_t n = (size_t)rect_w(r) * rect_h(r);
	float *base = xmalloc(n * 4 * sizeof(float));
	float *lift = xmalloc(n * 4 * sizeof(float));
	float *sel = xmalloc(n * sizeof(float));
	float *lsel = xmalloc(n * sizeof(float));
	Rect src = rect_make(r.x0 - dx, r.y0 - dy, r.x1 - dx, r.y1 - dy);
	surface_read_rgba_region(pre, r, base);
	surface_read_mask_region(sel_pre, r, sel);
	surface_read_rgba_region(pre, src, lift);
	surface_read_mask_region(sel_pre, src, lsel);
	for (size_t i = 0; i < n; i++) {
		float *b = base + i * 4, *s = lift + i * 4;
		b[3] *= 1.0f - sel[i];
		s[3] *= lsel[i];
		composite(BLEND_NORMAL, b, s, 1.0f, b);
	}
	surface_write_rgba_region(target, r, base);
	xfree(base); xfree(lift); xfree(sel); xfree(lsel);
	(void)oldr;
	return r;
}

Rect sel_apply_shape(Document *d, Rect sb, ShapeFn fn, void *ctx, SelOp op) {
	PC_ZONE_BEGIN("ops.selection", CAT_CPU);
	Rect r = sel_apply_shape_impl(d, sb, fn, ctx, op);
	PC_ZONE_END();
	return r;
}

Rect op_fill(Document *d, Layer *l, const float rgba[4], BlendMode mode, float opacity, bool preserve_alpha) {
	PC_ZONE_BEGIN("ops.fill", CAT_CPU);
	Rect r = op_fill_impl(d, l, rgba, mode, opacity, preserve_alpha);
	PC_ZONE_END();
	return r;
}

Rect op_bucket(Document *d, Layer *l, int sx, int sy, const float rgba[4], const BucketOptions *o) {
	PC_ZONE_BEGIN("ops.bucket", CAT_CPU);
	Rect r = op_bucket_impl(d, l, sx, sy, rgba, o);
	PC_ZONE_END();
	return r;
}

Rect op_gradient(Document *d, Layer *l, float x0, float y0, float x1, float y1, const float fg[4], const float bg[4], const GradientOptions *o) {
	PC_ZONE_BEGIN("ops.gradient", CAT_CPU);
	Rect r = op_gradient_impl(d, l, x0, y0, x1, y1, fg, bg, o);
	PC_ZONE_END();
	return r;
}

Rect op_move(Surface *target, const Surface *pre, const Surface *sel_pre, int dx, int dy, Rect doc) {
	PC_ZONE_BEGIN("ops.move", CAT_CPU);
	Rect r = op_move_impl(target, pre, sel_pre, dx, dy, doc);
	PC_ZONE_END();
	return r;
}
