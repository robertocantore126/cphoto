/* Fast-path compose kernels (L3): K5 multi-layer register-batched blending, K6 one-colour uniform
 * areas (PhotoCraft uniform.rs), and L5 area-averaged reduced views. */
#define PC_MEM_TAG MEM_SCRATCH
#include "compose.h"
#include "trace/trace.h"
#include <stdlib.h>
#include <string.h>

static bool g_layer_batch = true;
void compose_set_layer_batch(bool on) { g_layer_batch = on; }
bool compose_layer_batch_enabled(void) { return g_layer_batch; }

static bool g_uniform_areas = true;
void compose_set_uniform_areas(bool on) { g_uniform_areas = on; }

static bool g_tile_bands = true;
void compose_set_tile_bands(bool on) { g_tile_bands = on; }
bool compose_tile_bands_enabled(void) { return g_tile_bands; }

/* L1: compose a horizontal band [band_y0, band_y0 + band_h) of tile (tx, ty) at level L,
 * reading cached tree/checkpoint tiles read-only by row offset and never putting partial tiles. */
void cache_compose_level_band(CompCache *c, const Document *d, int tx, int ty, int L, int band_y0, int band_h) {
	int m = (1 << L) - 1;
	Rect tr0 = rect_isect(tile_rect(tx, ty), rect_make(0, 0, c->w, c->h));
	Rect tr = rect_make(tr0.x0 >> L, tr0.y0 >> L, (tr0.x1 + m) >> L, (tr0.y1 + m) >> L);
	Rect r = rect_isect(rect_make(tr.x0, tr.y0 + band_y0, tr.x1, tr.y0 + band_y0 + band_h), tr);
	int w = rect_w(r), h = rect_h(r);
	if (w <= 0 || h <= 0) return;
	PC_ZONE_BEGIN("compose.band", CAT_WORKER);
	float *buf = compose_scratch((size_t)w * h * 4);
	uint64_t tmp_bits[256];
	const uint64_t *bits = cache_tile_bits(c, d, tx, ty, 0, tmp_bits, 256);
	compose_set_band_ctx(c, tx, ty, L, band_y0, true);
	compose_region_bits(d, r, buf, bits, c->idx_words);
	compose_set_band_ctx(NULL, -1, -1, 0, 0, false);
	compose_store_premul_rgba8(c->lvl[L], c->lw[L], r.x0, r.y0, w, h, buf);
	PC_ZONE_END();
}

/* L2: band-granular foreground slicing (CPHOTO_SLICE_BANDS). Processes tiles in `list` (in-view
 * first) as SLICE_BANDS horizontal bands, checking `budget` after each band batch. Incomplete
 * tiles stay dirty with their band_done progress preserved for the next frame. Returns how many
 * leading tiles in `list` finished completely. */
#define SLICE_BANDS 8
typedef struct {
	CompCache *c;
	const Document *d;
	int tile_idx[16];
	int band_idx[16];
} SliceBandJob;

static void slice_band_fn(void *ctx, int i) {
	SliceBandJob *j = ctx;
	CompCache *c = j->c;
	int t = j->tile_idx[i], b = j->band_idx[i];
	int bh = TILE_SIZE / SLICE_BANDS;
	cache_compose_level_band(c, j->d, t % c->tw, t / c->tw, 0, b * bh, bh);
}

int cache_slice_bands_run(CompCache *c, const Document *d, const int *list, int count, uint64_t t0, uint64_t budget) {
	int done = 0;
	/* one band per thread: the bands run in parallel, so a smaller batch saves no time, only threads */
	int max_batch = iclamp(par_threads(), 1, 16);
	while (done < count) {
		SliceBandJob job;
		job.c = c;
		job.d = d;
		int nb = 0;
		int cur = done;
		while (cur < count && nb < max_batch) {
			int t = list[cur];
			int b0 = c->band_done[t];
			while (b0 < SLICE_BANDS && nb < max_batch) {
				job.tile_idx[nb] = t;
				job.band_idx[nb] = b0++;
				nb++;
			}
			c->band_done[t] = (uint8_t)b0;
			if (b0 >= SLICE_BANDS) {
				c->band_done[t] = 0;
				done++;
				cur = done;
			} else {
				break;
			}
		}
		if (nb <= 0) break;
		par_for(nb, slice_band_fn, &job);
		if (done < count && (plat_ticks() - t0) >= budget) break;
	}
	if (done > 0) PC_COUNT(C_TILES_COMPOSED, done);
	for (int j = done; j < count; j++) c->dirty[list[j]] = 1;
	return done;
}

typedef struct { CompCache *c; int k; Rect r; } MipJob;

static void mip_rows(void *ctx, int i) {
	MipJob *j = ctx; CompCache *c = j->c; int k = j->k;
	int y = j->r.y0 + i, sw = c->lw[k - 1], sh = c->lh[k - 1];
	const uint8_t *src = c->lvl[k - 1];
	uint8_t *o = c->lvl[k] + ((size_t)y * c->lw[k] + j->r.x0) * 4;
	const uint8_t *r0 = src + (size_t)imin(2 * y, sh - 1) * sw * 4;
	const uint8_t *r1 = src + (size_t)imin(2 * y + 1, sh - 1) * sw * 4;
	int x_fast = imin(j->r.x1, sw / 2);
	int x = j->r.x0;
	const uint8_t *p0 = r0 + (size_t)x * 8, *p1 = r1 + (size_t)x * 8;
	if (x_fast > x) {
		int cnt = x_fast - x;
		compose_mip_row_simd(o, p0, p1, cnt);
		x = x_fast;
		o += (size_t)cnt * 4;
	}
	for (; x < j->r.x1; x++, o += 4) {
		int x0 = imin(2 * x, sw - 1), x1 = imin(2 * x + 1, sw - 1);
		const uint8_t *a = r0 + (size_t)x0 * 4, *b = r0 + (size_t)x1 * 4;
		const uint8_t *cc = r1 + (size_t)x0 * 4, *d = r1 + (size_t)x1 * 4;
		for (int ch = 0; ch < 4; ch++) o[ch] = (uint8_t)((a[ch] + b[ch] + cc[ch] + d[ch] + 2) >> 2);
	}
}

static PlatGpu *g_mip_gpu = NULL;
void compose_set_mip_gpu(PlatGpu *g) { g_mip_gpu = g; }

void cache_refresh_mips_to(CompCache *c, int L, Rect changed, int top) {
	PC_ZONE_BEGIN_ID(mip, "compose.mip", CAT_CPU);
	int m = (1 << L) - 1;
	Rect r = rect_isect(rect_make(changed.x0 >> L, changed.y0 >> L, (changed.x1 + m) >> L, (changed.y1 + m) >> L),
		rect_make(0, 0, c->lw[L], c->lh[L]));
	for (int k = L + 1; k < top && k < c->levels; k++) {
		r = rect_make(r.x0 >> 1, r.y0 >> 1, (r.x1 + 1) >> 1, (r.y1 + 1) >> 1);
		r = rect_isect(r, rect_make(0, 0, c->lw[k], c->lh[k]));
		if (rect_is_empty(r)) break;
		PlatGpu *gpu = CPHOTO_SW(CPHOTO_GPU_MIPS) ? g_mip_gpu : NULL;
		if (gpu && r.x0 == 0 && r.y0 == 0 && rect_w(r) == c->lw[k] && rect_h(r) == c->lh[k] &&
			(size_t)c->lw[k] * c->lh[k] >= 65536u &&
			plat_gpu_mip_downsample(gpu, c->lvl[k - 1], c->lw[k - 1], c->lh[k - 1], c->lvl[k], c->lw[k], c->lh[k])) {
			PC_COUNT(C_MIP_TILES, ((int64_t)rect_w(r) * rect_h(r) + TILE_SIZE * TILE_SIZE - 1) / (TILE_SIZE * TILE_SIZE));
			continue;
		}
		MipJob mj = { c, k, r };
		int rh = rect_h(r);
		if (rh < 32 || (int64_t)rect_w(r) * rh < 16384) { for (int y = 0; y < rh; y++) mip_rows(&mj, y); }
		else par_for(rh, mip_rows, &mj);
		PC_COUNT(C_MIP_TILES, ((int64_t)rect_w(r) * rect_h(r) + TILE_SIZE * TILE_SIZE - 1) / (TILE_SIZE * TILE_SIZE));
	}
	PC_ZONE_END_ID(mip);
}

int cache_prefetch_pan_ring(CompCache *c, int max_n) {
	if (!c->bg_dirty || rect_is_empty(c->view_rect)) return 0;
	int n = 0, total = c->tw * c->th;
	Rect ring = rect_make(c->view_rect.x0 - TILE_SIZE, c->view_rect.y0 - TILE_SIZE,
	                      c->view_rect.x1 + TILE_SIZE, c->view_rect.y1 + TILE_SIZE);
	for (int t = 0; t < total && n < max_n; t++) {
		if (!c->bg_dirty[t] || c->dirty[t]) continue;
		Rect tr = tile_rect(t % c->tw, t / c->tw);
		if (!rect_is_empty(rect_isect(tr, ring))) {
			c->bg_dirty[t] = 0;
			c->pending[t] = 1;
			c->list[n++] = t;
		}
	}
	return n;
}

void cache_refresh_mips(CompCache *c, int L, Rect changed) { cache_refresh_mips_to(c, L, changed, c->levels); }

static bool surface_uniform_over(const Surface *s, Rect lr, int shift) {
	int bpp = pf_bpp(s->fmt);
	if (bpp <= 0 || bpp > 16) return false;
	if (s->count == 0) return true;
	bool have = false;
	uint8_t val[16] = { 0 };
	for (int ty = tile_of(lr.y0); ty <= tile_of(lr.y1 - 1); ty++) {
		for (int tx = tile_of(lr.x0); tx <= tile_of(lr.x1 - 1); tx++) {
			Tile *t = surface_tile_get(s, tx, ty);
			const uint8_t *px;
			TileMeta m;
			if (!t) {
				px = s->defbytes;
			} else {
				if ((1 << shift) < MINI_STEP) tile_meta_get(s, t, &m);
				else if (!tile_meta_known(s, t, &m)) return false; /* zoomed out: do not read it all to find out */
				if (!m.uniform) return false;
				px = m.uniform_px;
			}
			if (!have) { memcpy(val, px, (size_t)bpp); have = true; }
			else if (memcmp(val, px, (size_t)bpp) != 0) return false;
		}
	}
	return true;
}

/* K6 (PhotoCraft uniform.rs): returns true if every visible layer affecting r is strictly
 * per-pixel and holds a single constant colour/mask over r, so compositing 1 pixel suffices. */
bool compose_area_is_uniform(const Document *d, Rect r, int shift, const uint64_t *bits) {
	if (!g_uniform_areas) return false;
	if (rect_w(r) * rect_h(r) <= 1) return false;
	for (int li = 0; li < d->nlayers; li++) {
		if (bits && d->layers[li]->parent_id == 0 && !(bits[li >> 6] & (1ULL << (li & 63)))) continue;
		const Layer *l = d->layers[li];
		if (!l->visible) continue;
		if (l->blend == BLEND_DISSOLVE || compose_look_is_spatial(l) || l->xf.active) return false;
		if (l->fx && l->fx->on && l->opacity > 0.0f && l->fx_stack && (l->fx_stack->next + l->fx_stack->nover > 0)) return false;
		if (l->kind == LAYER_FILL && l->fill_kind != FILL_SOLID) return false;
		Rect lr = rect_make((r.x0 << shift) - l->ox, (r.y0 << shift) - l->oy, (r.x1 << shift) - l->ox, (r.y1 << shift) - l->oy);
		if (l->has_mask && l->mask_enabled && !surface_uniform_over(&l->mask, lr, shift)) return false;
		if (l->kind == LAYER_GROUP || l->kind == LAYER_ADJUSTMENT || l->kind == LAYER_FILL) continue;
		layer_ensure_loaded(l);
		if (!surface_uniform_over(&l->pixels, lr, shift)) return false;
	}
	return true;
}

bool compose_try_uniform_fill(const Document *d, Rect r, int shift, const uint64_t *bits, int words, float *out) {
	size_t n = (size_t)rect_w(r) * (size_t)rect_h(r);
	if (n <= 1 || !compose_area_is_uniform(d, r, shift, bits)) return false;
	float px[4] = { 0, 0, 0, 0 }, ba = 0.0f;
	Rect p1 = rect_make(r.x0, r.y0, r.x0 + 1, r.y0 + 1);
	compose_range_bits(d, compose_first_layer_bits(d, p1, bits, words), d->nlayers, p1, px, &ba, bits, words);
	for (size_t i = 0; i < n; i++) memcpy(out + i * 4, px, 4 * sizeof(float));
	PC_COUNT(C_UNIFORM_TILES, 1);
	return true;
}

/* Blend up to 4 plain RGBA8 layers into straight-float RGBA `out` in one pass, keeping each pixel
 * of the accumulator in registers across all layers of the run (K5, PhotoCraft batch.rs). */
void compose_blend_batch_rgba8_over_f32(float *out, int out_stride, Rect r,
	const BatchLayer *layers, int nlayers) {
	if (nlayers <= 0) return;
	Rect ur = layers[0].sr;
	for (int k = 1; k < nlayers; k++) ur = rect_union(ur, layers[k].sr);
	ur = rect_isect(ur, r);
	if (rect_is_empty(ur)) return;
	const float inv255 = 1.0f / 255.0f;
	int64_t px_blended = 0;
	for (int y = ur.y0; y < ur.y1; y++) {
		/* Collect which layers cover this row */
		int active[4], na = 0;
		int rx0 = ur.x1, rx1 = ur.x0;
		for (int k = 0; k < nlayers; k++) {
			if (y >= layers[k].sr.y0 && y < layers[k].sr.y1) {
				active[na++] = k;
				if (layers[k].sr.x0 < rx0) rx0 = layers[k].sr.x0;
				if (layers[k].sr.x1 > rx1) rx1 = layers[k].sr.x1;
			}
		}
		if (na == 0 || rx1 <= rx0) continue;
		px_blended += (int64_t)(rx1 - rx0) * na;
		float *orow = out + (size_t)(y - r.y0) * out_stride * 4;
		for (int x = rx0; x < rx1; x++) {
			float *ox = orow + (size_t)(x - r.x0) * 4;
			float dr = ox[0], dg = ox[1], db = ox[2], da = ox[3];
			bool dirty = false;
			for (int a = 0; a < na; a++) {
				const BatchLayer *bl = &layers[active[a]];
				if (x < bl->sr.x0 || x >= bl->sr.x1) continue;
				const uint8_t *sp = bl->px + ((size_t)(y - bl->tile_y0) * bl->stride + (x - bl->tile_x0)) * 4;
				uint8_t sa = sp[3];
				if (!sa) continue;
				float as = (float)sa * bl->op_inv255;
				if (as <= 0.0f) continue;
				float sr = sp[0] * inv255, sg = sp[1] * inv255, sb = sp[2] * inv255;
				if (as >= 1.0f) { dr = sr; dg = sg; db = sb; da = 1.0f; dirty = true; continue; }
				if (da <= 0.0f) { dr = sr; dg = sg; db = sb; da = as; dirty = true; continue; }
				float ao = as + da * (1.0f - as);
				float inv = 1.0f / ao, f0 = (1.0f - as) * da * inv, f1 = as * inv;
				dr = dr * f0 + sr * f1;
				dg = dg * f0 + sg * f1;
				db = db * f0 + sb * f1;
				da = ao;
				dirty = true;
			}
			if (dirty) { ox[0] = dr; ox[1] = dg; ox[2] = db; ox[3] = da; }
		}
	}
	PC_COUNT(C_PIXELS_BLENDED, px_blended);
}

static bool layer_batch_ok(const Document *d, const Layer *l, int li, uint64_t parent_id) {
	if (l->parent_id != parent_id || !l->visible || l->clipped || compose_gpu_tf_is_hidden(l->id)) return false;
	if (l->kind == LAYER_ADJUSTMENT || l->kind == LAYER_GROUP || l->kind == LAYER_FILL) return false;
	if (l->blend != BLEND_NORMAL && l->blend != BLEND_PASS_THROUGH) return false;
	if ((l->has_mask && l->mask_enabled) || l->knockout != 0 || l->ox != 0 || l->oy != 0 || l->xf.active) return false;
	if (l->fx && l->fx->on && l->opacity > 0.0f && l->fx_stack && (l->fx_stack->next + l->fx_stack->nover > 0)) return false;
	if (!layer_blend_if_is_default(l)) return false;
	if (l->pixels.fmt.mode != MODE_RGB || l->pixels.fmt.sample != SAMPLE_U8 || !l->pixels.fmt.alpha || l->pixels.def[3] > 0.0f) return false;
	/* Must not be clipped into by the next sibling in the same list */
	for (int j = li + 1; j < d->nlayers; j++) {
		if (d->layers[j]->parent_id == parent_id) return !d->layers[j]->clipped;
	}
	return true;
}

/* Attempts to blend a run of 2..4 consecutive plain layers starting at `li` (up to `end_li`) in
 * one register-resident pass. Returns the last layer index consumed if >= 2 layers were batched,
 * or -1 if the caller should compose `li` normally. */
int compose_try_batch_run(const Document *d, uint64_t parent_id, int li, int end_li, Rect r, float *out, bool in_refine) {
	if (!compose_layer_batch_enabled() || d->depth != SAMPLE_U8) return -1;
	int tx = tile_of(r.x0), ty = tile_of(r.y0);
	/* Fast single-tile alignment check (standard 256x256 tile or band inside one tile) */
	if (tile_of(r.x1 - 1) != tx || tile_of(r.y1 - 1) != ty) return -1;

	int idxs[4], nrun = 0;
	for (int k = li; k < end_li && nrun < 4; k++) {
		const Layer *l = d->layers[k];
		if (l->parent_id != parent_id) continue;
		if (!layer_batch_ok(d, l, k, parent_id)) break;
		idxs[nrun++] = k;
	}
	if (nrun < 2) return -1;

	/* X2: front-to-back 32x32 cell occlusion culling before pinning tiles */
	bool cull = !CPHOTO_SW(CPHOTO_NO_CELL_CULL);
	Tile *tiles[4] = { 0 };
	TileMeta metas[4];
	bool keep[4] = { 0 };
	uint64_t occluded = 0ULL;
	for (int k = nrun - 1; k >= 0; k--) {
		const Layer *l = d->layers[idxs[k]];
		PC_COUNT(C_LAYER_TILE_VISITS, 1);
		if (in_refine) PC_COUNT(C_REFINE_LAYERS, 1);
		if (cull && occluded == ~0ULL) continue;
		float op = l->opacity * l->fill_opacity;
		if (op <= 0.0f) continue;
		layer_ensure_loaded(l);
		Tile *t = surface_tile_get(&l->pixels, tx, ty);
		if (!t) continue;
		tile_meta_get(&l->pixels, t, &metas[k]);
		if (metas[k].nz_x1 <= metas[k].nz_x0 || metas[k].nz_y1 <= metas[k].nz_y0) continue;
		if (cull && (metas[k].cell_nonempty & ~occluded) == 0ULL) continue;
		tiles[k] = t;
		keep[k] = true;
		if (cull && op >= 1.0f) occluded |= metas[k].cell_opaque;
	}

	BatchLayer bl[4];
	Tile *pinned[4]; /* NULL: a copy */
	int nb = 0;
	for (int k = 0; k < nrun; k++) {
		if (!keep[k]) continue;
		const Layer *l = d->layers[idxs[k]];
		Rect sr = rect_isect(r, rect_make(tx * TILE_SIZE + metas[k].nz_x0, ty * TILE_SIZE + metas[k].nz_y0,
			tx * TILE_SIZE + metas[k].nz_x1, ty * TILE_SIZE + metas[k].nz_y1));
		if (rect_is_empty(sr)) continue;
		bool pin;
		bl[nb].px = tile_look(tiles[k], nb + 1, &pin);
		pinned[nb] = pin ? tiles[k] : NULL;
		bl[nb].stride = TILE_SIZE;
		bl[nb].tile_x0 = tx * TILE_SIZE;
		bl[nb].tile_y0 = ty * TILE_SIZE;
		bl[nb].sr = sr;
		bl[nb].op_inv255 = (l->opacity * l->fill_opacity) * (1.0f / 255.0f);
		nb++;
	}
	if (nb > 0) {
		uint64_t kt0 = g_trace_on ? plat_ticks() : 0;
		compose_blend_batch_rgba8_over_f32(out, rect_w(r), r, bl, nb);
		if (kt0) PC_COUNT(C_KIND_RASTER_TICKS, (int64_t)(plat_ticks() - kt0));
		for (int k = 0; k < nb; k++) if (pinned[k]) tile_unpin(pinned[k]);
	}
	return idxs[nrun - 1];
}

/* ---- C0: input-identity cache validation ---- */

static bool g_skip_manual_inval = false;
void cache_set_skip_manual_inval(bool on) { g_skip_manual_inval = on; }
bool cache_skip_manual_inval(void) { return g_skip_manual_inval; }

static inline uint64_t fnv_bytes(uint64_t h, const void *p, size_t n) {
	const uint8_t *b = (const uint8_t *)p;
	for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 1099511628211ULL; }
	return h;
}

static LayerIdent layer_ident_of(const Layer *l) {
	LayerIdent id;
	id.ptr = l;
	id.id = l->id;
	id.gen = l->gen;
	id.px_ver = l->pixels.ver;
	id.mask_ver = l->mask.ver;
	id.parent_id = l->parent_id;
	id.ox = l->ox;
	id.oy = l->oy;
	uint64_t h = 14695981039346656037ULL;
	uint32_t flags = (uint32_t)l->visible | ((uint32_t)l->clipped << 1) | ((uint32_t)l->has_mask << 2) |
		((uint32_t)l->mask_enabled << 3) | ((uint32_t)l->blend_interior << 4) | ((uint32_t)l->blend_clipped << 5) |
		((uint32_t)l->trans_shapes << 6) | ((uint32_t)l->mask_hides_fx << 7) | ((uint32_t)l->kind << 8) |
		((uint32_t)l->blend << 16) | ((uint32_t)l->knockout << 24);
	h = fnv_bytes(h, &flags, sizeof flags);
	h = fnv_bytes(h, &l->opacity, sizeof l->opacity);
	h = fnv_bytes(h, &l->fill_opacity, sizeof l->fill_opacity);
	h = fnv_bytes(h, &l->adjust, sizeof l->adjust);
	h = fnv_bytes(h, &l->fill_kind, sizeof l->fill_kind);
	h = fnv_bytes(h, l->fill_rgb, sizeof l->fill_rgb);
	if (l->kind == LAYER_FILL) {
		h = fnv_bytes(h, &l->fill_grad, sizeof l->fill_grad);
		h = fnv_bytes(h, &l->fill_pat_kind, sizeof l->fill_pat_kind);
		h = fnv_bytes(h, &l->fill_pat_scale, sizeof l->fill_pat_scale);
		h = fnv_bytes(h, &l->fill_pat_angle, sizeof l->fill_pat_angle);
		h = fnv_bytes(h, l->fill_pat_fg, sizeof l->fill_pat_fg);
		h = fnv_bytes(h, l->fill_pat_bg, sizeof l->fill_pat_bg);
		h = fnv_bytes(h, &l->fill_pat_link, sizeof l->fill_pat_link);
		h = fnv_bytes(h, l->fill_inv, sizeof l->fill_inv);
	}
	h = fnv_bytes(h, l->pixels.defbytes, sizeof l->pixels.defbytes);
	h = fnv_bytes(h, l->mask.defbytes, sizeof l->mask.defbytes);
	h = fnv_bytes(h, l->blend_if, sizeof l->blend_if);
	uintptr_t fx_ptrs[2] = { (uintptr_t)l->fx, (uintptr_t)l->fx_stack };
	h = fnv_bytes(h, fx_ptrs, sizeof fx_ptrs);
	if (l->fx) h = fnv_bytes(h, l->fx, sizeof *l->fx);
	id.meta_hash = h;
	return id;
}

static void cache_mark_all_display_dirty(CompCache *c) {
	size_t n = (size_t)c->tw * c->th;
	if (!n) return;
	if (c->dirty) memset(c->dirty, 1, n);
	if (c->gpu_dirty) { memset(c->gpu_dirty, 1, n); c->gpu_dirty_gen++; }
	if (c->cell_dirty) memset(c->cell_dirty, 0xFF, n * sizeof(uint16_t));
	if (c->band_done) memset(c->band_done, 0, n);
	if (c->pending) memset(c->pending, 0, n);
	if (c->bg_dirty) memset(c->bg_dirty, 1, n);
	c->coarse_kept = false;
}

void cache_validate_identity(CompCache *c, const Document *d) {
	if (!c || !d) return;
	bool manual_ran = (c->id_inval_calls != c->id_last_inval_calls);
	bool struct_changed = (!c->id_snap || c->id_doc_id != d->id || c->id_w != d->w || c->id_h != d->h ||
		c->id_mode != (int)d->mode || c->id_depth != (int)d->depth || c->id_nlayers != d->nlayers);
	if (!struct_changed) {
		for (int i = 0; i < d->nlayers; i++) {
			const Layer *l = d->layers[i];
			if (c->id_snap[i].id != l->id || c->id_snap[i].parent_id != l->parent_id) {
				struct_changed = true;
				break;
			}
		}
	}
	if (struct_changed) {
		bool first = (c->id_snap == NULL);
		bool idx_ok = false;
		if (!first) { cache_async_wait(c); idx_ok = cache_idx_try_struct(c, d); }
		if (d->nlayers > c->id_cap) {
			xfree(c->id_snap);
			c->id_cap = imax(d->nlayers, 64);
			c->id_snap = pc_alloc((size_t)c->id_cap * sizeof(LayerIdent), MEM_CACHE);
		}
		for (int i = 0; i < d->nlayers; i++) c->id_snap[i] = layer_ident_of(d->layers[i]);
		c->id_doc_id = d->id; c->id_w = d->w; c->id_h = d->h;
		c->id_mode = (int)d->mode; c->id_depth = (int)d->depth; c->id_nlayers = d->nlayers;
		if (!first) {
			if (!idx_ok) c->idx_dirty = true;
			c->idx_edit_dirty = false; c->idx_edit_lo = c->idx_edit_hi = -1;
			tree_cache_inval_all(&c->tree);
			comp_tile_cache_inval_all(c);
			c->chunks_fp = 0; c->runs_fp = 0;
			c->edit_active = false;
			c->split_valid = false;
			if (!manual_ran || g_skip_manual_inval) cache_mark_all_display_dirty(c);
		}
		c->id_last_inval_calls = c->id_inval_calls;
		return;
	}
	Rect full = rect_make(0, 0, c->w, c->h);
	bool any_changed = false;
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		LayerIdent *old = &c->id_snap[i];
		if (l == old->ptr && l->gen == old->gen && l->pixels.ver == old->px_ver &&
			l->mask.ver == old->mask_ver && l->ox == old->ox && l->oy == old->oy) continue;
		LayerIdent cur = layer_ident_of(l);
		if (cur.px_ver == old->px_ver && cur.mask_ver == old->mask_ver &&
			cur.ox == old->ox && cur.oy == old->oy && cur.meta_hash == old->meta_hash) {
			old->ptr = cur.ptr; old->gen = cur.gen;
			continue;
		}
		if (!any_changed) cache_async_wait(c);
		any_changed = true;
		*old = cur;
		if (!manual_ran || g_skip_manual_inval) {
			uint64_t pid = (l->kind == LAYER_GROUP) ? l->id : l->parent_id;
			for (int guard = 0; pid != 0 && guard < 32; guard++) {
				tree_cache_inval_node_kind(&c->tree, pid, TREE_TILE_FULL);
				int g = doc_find_layer_by_id(d, pid);
				if (g < 0) break;
				pid = d->layers[g]->parent_id;
			}
			tree_cache_inval_node_kind(&c->tree, 0, TREE_TILE_FULL);
			cache_chunks_inval_layer(c, d, l, full);
		}
		if (c->nruns > 0) cache_runs_inval_layer(c, d, l, full);
		if (c->edit_active) {
			if (i < c->edit_lo) { tree_cache_inval_kind(&c->tree, TREE_TILE_BELOW); c->idx_dirty = true; }
			else if (i > c->edit_hi) { tree_cache_inval_kind(&c->tree, TREE_TILE_ABOVE); c->idx_dirty = true; }
			else if (c->idx_tiles && !c->idx_dirty) c->idx_edit_dirty = true;
		} else {
			if (c->split_valid) cache_split_inval_layer(c, d, l, full);
			if (c->idx_tiles && !c->idx_dirty && l->parent_id == 0 && !l->clipped && l->kind == LAYER_RASTER) {
				if (!c->idx_edit_dirty) { c->idx_edit_dirty = true; c->idx_edit_lo = c->idx_edit_hi = i; }
				else { if (i < c->idx_edit_lo) c->idx_edit_lo = i; if (i > c->idx_edit_hi) c->idx_edit_hi = i; }
			} else c->idx_dirty = true;
		}
	}
	if (any_changed && (!manual_ran || g_skip_manual_inval)) {
		comp_tile_cache_inval_all(c);
		cache_mark_all_display_dirty(c);
	}
	c->id_last_inval_calls = c->id_inval_calls;
}

/* ---- C2: two-level coarse + active-block fine checkpoints ---- */

static int active_root_unclipped(const Document *d) {
	if (!d || d->active < 0 || d->active >= d->nlayers) return -1;
	int ri = d->active;
	for (int guard = 0; ri >= 0 && d->layers[ri]->parent_id != 0 && guard < 32; guard++)
		ri = doc_find_layer_by_id(d, d->layers[ri]->parent_id);
	while (ri > 0 && (d->layers[ri]->parent_id != 0 || d->layers[ri]->clipped)) ri--;
	return (ri > 0 && d->layers[ri]->parent_id == 0 && !d->layers[ri]->clipped) ? ri : 0;
}

static void chunk_push(CompChunk **arr, int *nc, int *cap, int hi) {
	if (hi <= 0) return;
	if (*nc > 0 && (*arr)[*nc - 1].hi >= hi) return;
	if (*nc == *cap) { *cap = *cap ? *cap * 2 : 16; *arr = xrealloc(*arr, (size_t)*cap * sizeof(CompChunk)); }
	(*arr)[*nc].lo = 0;
	(*arr)[*nc].hi = hi;
	(*arr)[*nc].node_id = 0xC400000000000000ULL | (uint64_t)hi;
	(*arr)[*nc].cacheable = true;
	(*nc)++;
}

void cache_chunks_build(CompCache *c, const Document *d) {
	if (!c || !d || d->nlayers < 128) {
		if (c && c->nchunks > 0) {
			tree_cache_inval_kind(&c->tree, TREE_TILE_CHUNK);
			xfree(c->chunks); c->chunks = NULL; c->nchunks = 0; c->chunks_fp = 0; c->chunks_active_root = -1;
		}
		cache_runs_build(c, d);
		return;
	}
	uint64_t fp = 0xcbf29ce484222325ULL ^ (uint64_t)d->nlayers;
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		uint64_t v = l->id ^ (l->parent_id * 0x9E3779B97F4A7C15ULL) ^ ((uint64_t)l->clipped << 60);
		fp = (fp ^ v) * 0x100000001b3ULL;
	}
	int step0 = d->nlayers >= 1024 ? 512 : 64;
	bool use_fine =
		cache_checkpoints_fit(c, d->nlayers / step0 + 1 + step0 / 32);
	int aroot = use_fine ? active_root_unclipped(d) : -1;
	if (c->chunks && c->nchunks > 0 && c->chunks_fp == fp && c->chunks_active_root == aroot) { cache_runs_build(c, d); return; }
	if (c->chunks_fp != fp) tree_cache_inval_kind(&c->tree, TREE_TILE_CHUNK);

	int step = d->nlayers >= 1024 ? 512 : 64;
	int fine_step = 32;
	int blk_lo = 0, blk_hi = d->nlayers;
	if (use_fine && aroot > 0) {
		int next_c = step;
		for (int i = 1; i < d->nlayers; i++) {
			if (i < next_c) continue;
			if (d->layers[i]->parent_id != 0 || d->layers[i]->clipped) continue;
			if (i <= aroot) blk_lo = i;
			else { blk_hi = i; break; }
			next_c = i + step;
		}
	}
	int cap = d->nlayers / step + 32, nc = 0;
	CompChunk *arr = xmalloc((size_t)cap * sizeof(CompChunk));
	int next_coarse = step, next_fine = blk_lo + fine_step;
	for (int i = 1; i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		if (l->parent_id != 0 || l->clipped) continue;
		bool is_coarse = (i >= next_coarse);
		bool in_blk = use_fine && aroot > 0 && i > blk_lo && i < blk_hi;
		bool is_fine = in_blk && (i >= next_fine);
		bool is_exact = use_fine && (i == aroot);
		if (is_coarse || is_fine || is_exact) {
			chunk_push(&arr, &nc, &cap, i);
			if (is_coarse) next_coarse = i + step;
			if (is_fine) next_fine = i + fine_step;
		}
	}
	xfree(c->chunks);
	c->chunks = arr;
	c->nchunks = nc;
	c->chunks_fp = fp;
	c->chunks_active_root = aroot;
	cache_runs_build(c, d);
}

/* ---- C3: persistent split invalidation ---- */

void cache_split_inval_layer(CompCache *c, const Document *d, const Layer *l, Rect r) {
	if (!c || !d || !c->split_valid) return;
	if (!l) {
		tree_cache_inval_rect(&c->tree, r, TREE_TILE_BELOW);
		tree_cache_inval_rect(&c->tree, r, TREE_TILE_ABOVE);
		return;
	}
	int ri = doc_find_layer_by_id(d, l->id);
	if (ri < 0) {
		tree_cache_inval_rect(&c->tree, r, TREE_TILE_BELOW);
		tree_cache_inval_rect(&c->tree, r, TREE_TILE_ABOVE);
		c->split_valid = false;
		return;
	}
	for (int guard = 0; ri >= 0 && d->layers[ri]->parent_id != c->split_group && d->layers[ri]->parent_id != 0 && guard < 32; guard++)
		ri = doc_find_layer_by_id(d, d->layers[ri]->parent_id);
	if (ri < 0 || d->layers[ri]->parent_id != c->split_group) {
		/* Layer outside split_group: if split_group != 0, it doesn't affect inside split_group;
		 * unless it's an ancestor, which is conservative to ignore or drop. Drop safely if uncertain. */
		if (c->split_group == 0) {
			tree_cache_inval_rect(&c->tree, r, TREE_TILE_BELOW);
			tree_cache_inval_rect(&c->tree, r, TREE_TILE_ABOVE);
		}
		return;
	}
	if (ri < c->split_lo) tree_cache_inval_rect(&c->tree, r, TREE_TILE_BELOW);
	else if (ri > c->split_hi) tree_cache_inval_rect(&c->tree, r, TREE_TILE_ABOVE);
}

/* ---- C7: 64x64 sub-tile damage for painting ---- */

void cache_mark_cell_dirty(CompCache *c, Rect r) {
	if (!c || !c->cell_dirty || rect_is_empty(r)) return;
	for (int ty = tile_of(r.y0); ty <= tile_of(r.y1 - 1); ty++) {
		for (int tx = tile_of(r.x0); tx <= tile_of(r.x1 - 1); tx++) {
			Rect tr = tile_rect(tx, ty);
			Rect ir = rect_isect(r, tr);
			if (rect_is_empty(ir)) continue;
			int cx0 = (ir.x0 - tr.x0) >> 6, cx1 = (ir.x1 - 1 - tr.x0) >> 6;
			int cy0 = (ir.y0 - tr.y0) >> 6, cy1 = (ir.y1 - 1 - tr.y0) >> 6;
			uint16_t mask = 0;
			for (int cy = cy0; cy <= cy1; cy++)
				for (int cx = cx0; cx <= cx1; cx++) mask |= (uint16_t)(1u << (cy * 4 + cx));
			c->cell_dirty[ty * c->tw + tx] |= mask;
		}
	}
}

bool cache_compose_tile_cells(CompCache *c, const Document *d, int tx, int ty, uint16_t mask) {
	if (!c || !d || !c->lvl[0] || mask == 0 || mask == 0xFFFFu) return false;
	if (c->edit_active && c->edit_lo > 0) {
		TreeTile *bt = tree_cache_get(&c->tree, c->edit_group, tx, ty, 0, TREE_TILE_BELOW);
		if (!bt) return false; /* populate BELOW on first dab */
		tree_tile_release(bt);
	} else if (c->nchunks > 0 && c->tree.count == 0) {
		return false; /* warm checkpoints first */
	}
	Rect tr = rect_isect(tile_rect(tx, ty), rect_make(0, 0, c->w, c->h));
	if (rect_is_empty(tr)) return true;
	const uint64_t *bits = (c->idx_tiles && c->idx_nlayers == d->nlayers && c->idx_tw == c->tw && c->idx_th == c->th)
		? c->idx_tiles + (size_t)(ty * c->tw + tx) * c->idx_words : NULL;
	int cx0 = 4, cx1 = -1, cy0 = 4, cy1 = -1;
	for (int cy = 0; cy < 4; cy++) {
		for (int cx = 0; cx < 4; cx++) {
			if (!(mask & (1u << (cy * 4 + cx)))) continue;
			if (cx < cx0) cx0 = cx;
			if (cx > cx1) cx1 = cx;
			if (cy < cy0) cy0 = cy;
			if (cy > cy1) cy1 = cy;
		}
	}
	if (cx1 < cx0 || cy1 < cy0) return true;
	if (cx0 == 0 && cx1 == 3 && cy0 == 0 && cy1 == 3) return false;
	Rect cr = rect_isect(rect_make(tx * TILE_SIZE + cx0 * 64, ty * TILE_SIZE + cy0 * 64,
		tx * TILE_SIZE + (cx1 + 1) * 64, ty * TILE_SIZE + (cy1 + 1) * 64), tr);
	if (rect_is_empty(cr)) return true;
	int cw = rect_w(cr), ch = rect_h(cr);
	float *buf = compose_scratch((size_t)cw * ch * 4);
	compose_set_subrect_ctx(c, tx, ty, 0, cr.x0 - tx * TILE_SIZE, cr.y0 - ty * TILE_SIZE, true);
	compose_region_bits(d, cr, buf, bits, c->idx_words);
	compose_set_subrect_ctx(NULL, -1, -1, 0, 0, 0, false);
	compose_store_premul_rgba8(c->lvl[0], c->lw[0], cr.x0, cr.y0, cw, ch, buf);
	PC_COUNT(C_TILES_COMPOSED, 1);
	return true;
}

/* ---- C4: cached maximal root Normal runs (>= 8 layers) ---- */

static bool run_layer_safe(const Document *d, int i) {
	const Layer *l = d->layers[i];
	if (l->parent_id != 0 || !l->visible || l->clipped || l->knockout != 0 || l->xf.active) return false;
	if (l->kind == LAYER_ADJUSTMENT || l->kind == LAYER_GROUP || l->blend != BLEND_NORMAL) return false;
	if (!layer_blend_if_is_default(l)) return false;
	if (l->fx && l->fx->on && l->fx_stack && (l->fx_stack->next + l->fx_stack->nover > 0)) return false;
	for (int j = i + 1; j < d->nlayers; j++)
		if (d->layers[j]->parent_id == 0) return !d->layers[j]->clipped;
	return true;
}

bool cache_checkpoints_fit(const CompCache *c, int per_tile) {
	if (!CPHOTO_SW(CPHOTO_CACHE_FIT)) return true;
	if (per_tile <= 0) return true;
	uint64_t tile = (uint64_t)TILE_SIZE * TILE_SIZE * 4 * sizeof(uint16_t);
	uint64_t need = (uint64_t)per_tile * (uint64_t)(c->tw * c->th) * tile * 4 / 3;
	return need <= (uint64_t)tree_cache_limit(&c->tree) / 4 * 3;
}

static int run_len_desc(const void *a, const void *b) {
	return (((const CompRun *)b)->hi - ((const CompRun *)b)->lo) - (((const CompRun *)a)->hi - ((const CompRun *)a)->lo);
}
static int run_lo_asc(const void *a, const void *b) { return ((const CompRun *)a)->lo - ((const CompRun *)b)->lo; }

void cache_runs_build(CompCache *c, const Document *d) {
	int min_run = CPHOTO_SW(CPHOTO_OLD_RUN_MIN) ? 8 : 4;
	if (!c || !d || d->nlayers < min_run) {
		if (c && c->nruns > 0) {
			tree_cache_inval_kind(&c->tree, TREE_TILE_RUN);
			xfree(c->runs); c->runs = NULL; c->nruns = 0; c->runs_fp = 0;
		}
		return;
	}
	uint64_t fp = 0x52554E5F46500001ULL ^ (uint64_t)d->nlayers;
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		bool fx = l->fx && l->fx->on && l->fx_stack && (l->fx_stack->next + l->fx_stack->nover > 0);
		uint64_t v = l->id ^ (l->parent_id * 0x9E3779B97F4A7C15ULL) ^
			((uint64_t)l->visible << 56) ^ ((uint64_t)l->clipped << 57) ^ ((uint64_t)fx << 58) ^
			((uint64_t)layer_blend_if_is_default(l) << 59) ^
			((uint64_t)(l->blend & 63) << 50) ^ ((uint64_t)(l->kind & 7) << 47) ^ ((uint64_t)(l->knockout & 3) << 45) ^
			((uint64_t)l->xf.active << 44);
		fp = (fp ^ v) * 0x100000001b3ULL;
	}
	if (c->runs_fp == fp) return;
	tree_cache_inval_kind(&c->tree, TREE_TILE_RUN);
	int cap = 0, nr = 0;
	CompRun *arr = NULL;
	for (int i = 0; i < d->nlayers; ) {
		if (!run_layer_safe(d, i)) { i++; continue; }
		int lo = i;
		while (i < d->nlayers && run_layer_safe(d, i)) i++;
		if (i - lo >= min_run) {
			if (nr == cap) { cap = cap ? cap * 2 : 16; arr = xrealloc(arr, (size_t)cap * sizeof(CompRun)); }
			arr[nr].lo = lo; arr[nr].hi = i;
			arr[nr].node_id = 0x52554E0000000000ULL ^ ((d->layers[lo]->id & 0xFFFFFULL) << 20) ^ (d->layers[i - 1]->id & 0xFFFFFULL);
			nr++;
		}
	}
	/* keep the longest runs whose cached tiles fit (each saves (length - 1) blends per tile) */
	if (nr > 0 && !cache_checkpoints_fit(c, nr + c->nchunks)) {
		qsort(arr, (size_t)nr, sizeof *arr, run_len_desc);
		int keep = 0;
		while (keep < nr && cache_checkpoints_fit(c, keep + 1 + c->nchunks)) keep++;
		nr = keep;
		if (nr > 1) qsort(arr, (size_t)nr, sizeof *arr, run_lo_asc);
	}
	xfree(c->runs);
	c->runs = nr > 0 ? arr : NULL;
	if (nr == 0) xfree(arr);
	c->nruns = nr; c->runs_fp = fp;
}

void cache_runs_inval_layer(CompCache *c, const Document *d, const Layer *l, Rect r) {
	if (!c || !d || !l || c->nruns <= 0) return;
	int ri = doc_find_layer_by_id(d, l->id);
	if (ri < 0) { tree_cache_inval_rect(&c->tree, r, TREE_TILE_RUN); return; }
	for (int k = 0; k < c->nruns; k++)
		if (ri >= c->runs[k].lo && ri < c->runs[k].hi)
			tree_cache_inval_node_rect_kind(&c->tree, c->runs[k].node_id, r, TREE_TILE_RUN);
}

const CompRun *cache_find_run(const CompCache *c, int li, int start_li, int end_li) {
	if (!c || c->nruns <= 0) return NULL;
	int lo = 0, hi = c->nruns - 1;
	while (lo <= hi) {
		int mid = (lo + hi) >> 1;
		if (li < c->runs[mid].lo) hi = mid - 1;
		else if (li >= c->runs[mid].hi) lo = mid + 1;
		else {
			const CompRun *run = &c->runs[mid];
			if (run->lo >= start_li && run->hi <= end_li) return run;
			return NULL;
		}
	}
	return NULL;
}
