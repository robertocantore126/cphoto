#define PC_MEM_TAG MEM_SCRATCH
#include "compose.h"
#include "trace/trace.h"

/* Per-worker scratch (docs/RULES.md 4.3: no allocation per item in a parallel loop). Slot 0 is
 * handed to callers through compose_scratch for compose_region's output; slots 1-2 are
 * compose_region's own. Buffers grow and are kept. */
typedef struct { float *buf[4]; size_t cap[4]; } Scratch;
static Scratch g_scratch[PAR_MAX_THREADS];

static float *scratch_get(int slot, size_t nfloats) {
	Scratch *s = &g_scratch[par_worker_index()];
	if (s->cap[slot] < nfloats) {
		xfree(s->buf[slot]);
		s->buf[slot] = pc_alloc(nfloats * sizeof(float), MEM_SCRATCH);
		s->cap[slot] = nfloats;
	}
	return s->buf[slot];
}

float *compose_scratch(size_t nfloats) { return scratch_get(0, nfloats); }

static bool surface_touches(const Surface *s, Rect r) {
	if (s->def[pf_channels(s->fmt) - 1] > 0) return true; /* non-transparent default */
	for (int ty = tile_of(r.y0); ty <= tile_of(r.y1 - 1); ty++)
		for (int tx = tile_of(r.x0); tx <= tile_of(r.x1 - 1); tx++)
			if (surface_has_tile(s, tx, ty)) return true;
	return false;
}

static bool layer_touches(const Layer *l, Rect r) {
	return surface_touches(&l->pixels, r);
}

static void blend_src(float *out, const float *src, int w, int h, Rect r, BlendMode mode, float opacity) {
	if (mode == BLEND_PASS_THROUGH) mode = BLEND_NORMAL;
	for (int y = 0; y < h; y++) {
		float *o = out + (size_t)y * w * 4;
		const float *s = src + (size_t)y * w * 4;
		for (int x = 0; x < w; x++, o += 4, s += 4) {
			if (s[3] <= 0.0f) continue;
			if (mode == BLEND_DISSOLVE) {
				/* per-pixel coverage decision from document coordinates (deterministic) */
				float a = s[3] * opacity;
				float keep = dither_noise(r.x0 + x, r.y0 + y) < a ? 1.0f : 0.0f;
				float s2[4] = { s[0], s[1], s[2], keep };
				composite(BLEND_NORMAL, o, s2, 1.0f, o);
			} else if (mode == BLEND_NORMAL && s[3] >= 1.0f && opacity >= 1.0f) {
				o[0] = s[0]; o[1] = s[1]; o[2] = s[2]; o[3] = 1.0f;
			} else {
				composite(mode, o, s, opacity, o);
			}
		}
	}
}

static void compose_fx_planes(const FxPlane *planes, int nplanes, Rect lr, Rect r, int w, int h,
	float layer_op, bool clipped, const float *base_alpha, float *src, float *out) {
	size_t n = (size_t)w * h;
	for (int k = 0; k < nplanes; k++) {
		const FxPlane *p = &planes[k];
		float op = fclamp(p->opacity * layer_op, 0.0f, 1.0f);
		if (op <= 0.0f || !surface_touches(&p->pixels, lr)) continue;
		surface_read_rgba_region(&p->pixels, lr, src);
		if (clipped) for (size_t i = 0; i < n; i++) src[i * 4 + 3] *= base_alpha[i];
		blend_src(out, src, w, h, r, p->blend, op);
	}
}

static bool g_cover_skip = true;
void compose_set_cover_skip(bool on) { g_cover_skip = on; }

/* The lowest layer that matters in r: the topmost one that replaces everything below it there (a
 * pixel layer, visible, unclipped, unmasked, Normal at full opacity and fill, opaque over all of r).
 * Its pixels are copied as they are (compose's fast path), so starting there gives the same bytes.
 * Clipped layers above it clip to it or to a layer above it, never to one below. */
static int first_layer(const Document *d, Rect r) {
	if (!g_cover_skip) return 0;
	for (int li = d->nlayers - 1; li > 0; li--) {
		const Layer *l = &d->layers[li];
		if (l->kind == LAYER_ADJUSTMENT || !l->visible || l->clipped || (l->has_mask && l->mask_enabled)) continue;
		if (l->blend != BLEND_NORMAL && l->blend != BLEND_PASS_THROUGH) continue;
		if (l->opacity * l->fill_opacity < 1.0f) continue;
		Rect lr = rect_make(r.x0 - l->ox, r.y0 - l->oy, r.x1 - l->ox, r.y1 - l->oy);
		if (surface_region_opaque(&l->pixels, lr)) {
			PC_COUNT(C_LAYERS_COVERED, li);
			return li;
		}
	}
	return 0;
}

void compose_region(const Document *d, Rect r, float *out) {
	int w = rect_w(r), h = rect_h(r);
	size_t n = (size_t)w * h;
	memset(out, 0, n * 4 * sizeof(float));
	float *src = scratch_get(1, n * 4);
	float *base_alpha = scratch_get(2, n); /* content alpha of the current clipping base */
	float *cov = scratch_get(3, n);        /* the current layer's mask coverage */
	PC_COUNT(C_PIXELS_COMPOSED, (int64_t)n);
	bool base_visible = false, base_loaded = false;
	int quantum = d->depth == SAMPLE_U16 ? 65535 : d->depth == SAMPLE_F32 ? 0 : 255;

	for (int li = first_layer(d, r); li < d->nlayers; li++) {
		const Layer *l = &d->layers[li];
		Rect lr = rect_make(r.x0 - l->ox, r.y0 - l->oy, r.x1 - l->ox, r.y1 - l->oy); /* r in the layer's pixels */
		if (!l->clipped) {
			base_visible = l->visible;
			base_loaded = false;
		}
		if (!l->visible || (l->clipped && !base_visible)) continue;
		bool masked = l->has_mask && l->mask_enabled;
		if (masked) {
			surface_read_mask_region(&l->mask, lr, cov);
			PC_COUNT(C_MASKED_PIXELS, (int64_t)n);
		}
		if (l->kind == LAYER_ADJUSTMENT) { /* edits the stack below it, has no pixels of its own */
			float opacity = l->opacity * l->fill_opacity;
			bool clipped = l->clipped && base_loaded;
			const float *cover = NULL;
			if (masked || clipped) {
				for (size_t i = 0; i < n; i++) {
					float c = masked ? cov[i] : 1.0f;
					if (clipped) c *= base_alpha[i];
					cov[i] = c;
				}
				cover = cov;
			}
			adjust_apply(out, (int)n, &l->adjust, opacity, cover, quantum);
			continue;
		}
		bool has_fx = l->fx && l->fx->on && l->opacity > 0.0f && l->fx_stack && (l->fx_stack->next > 0 || l->fx_stack->nover > 0);
		if (has_fx && l->fx_stack->next > 0)
			compose_fx_planes(l->fx_stack->ext, l->fx_stack->next, lr, r, w, h, l->opacity, l->clipped && base_loaded, base_alpha, src, out);
		float opacity = l->opacity * l->fill_opacity;
		if (opacity <= 0.0f) {
			if (!l->clipped) { /* still the base of its clipping group */
				surface_read_rgba_region(&l->pixels, lr, src);
				if (masked) for (size_t i = 0; i < n; i++) src[i * 4 + 3] *= cov[i];
				for (size_t i = 0; i < n; i++) base_alpha[i] = src[i * 4 + 3];
				base_loaded = true;
			}
		} else if (!layer_touches(l, lr)) {
			if (!l->clipped) { memset(base_alpha, 0, n * sizeof(float)); base_loaded = true; }
		} else {
			surface_read_rgba_region(&l->pixels, lr, src);
			if (masked) for (size_t i = 0; i < n; i++) src[i * 4 + 3] *= cov[i];
			if (!l->clipped) {
				for (size_t i = 0; i < n; i++) base_alpha[i] = src[i * 4 + 3];
				base_loaded = true;
			} else if (base_loaded) {
				for (size_t i = 0; i < n; i++) src[i * 4 + 3] *= base_alpha[i];
			}
			blend_src(out, src, w, h, r, l->blend, opacity);
		}
		if (has_fx && l->fx_stack->nover > 0)
			compose_fx_planes(l->fx_stack->over, l->fx_stack->nover, lr, r, w, h, l->opacity, l->clipped && base_loaded, base_alpha, src, out);
	}
}

/* ---- display cache ---- */

void cache_init(CompCache *c, int w, int h) {
	memset(c, 0, sizeof *c);
	c->w = w;
	c->h = h;
	int lw = w, lh = h;
	for (int k = 0; k < MIP_MAX; k++) {
		c->lw[k] = lw;
		c->lh[k] = lh;
		c->lvl[k] = pc_calloc((size_t)lw * lh, 4, MEM_CACHE);
		c->levels = k + 1;
		if (lw <= 1 && lh <= 1) break;
		lw = imax(1, (lw + 1) / 2);
		lh = imax(1, (lh + 1) / 2);
	}
	c->tw = (w + TILE_SIZE - 1) / TILE_SIZE;
	c->th = (h + TILE_SIZE - 1) / TILE_SIZE;
	c->dirty = pc_alloc((size_t)c->tw * c->th, MEM_CACHE);
	c->list = pc_alloc(sizeof(int) * (size_t)c->tw * c->th, MEM_CACHE);
	cache_invalidate_all(c);
}

void cache_free(CompCache *c) {
	for (int k = 0; k < c->levels; k++) xfree(c->lvl[k]);
	xfree(c->dirty);
	xfree(c->list);
	memset(c, 0, sizeof *c);
}

void cache_invalidate(CompCache *c, Rect r) {
	r = rect_isect(r, rect_make(0, 0, c->w, c->h));
	if (rect_is_empty(r)) return;
	for (int ty = tile_of(r.y0); ty <= tile_of(r.y1 - 1); ty++)
		for (int tx = tile_of(r.x0); tx <= tile_of(r.x1 - 1); tx++)
			c->dirty[ty * c->tw + tx] = 1;
}

void cache_invalidate_all(CompCache *c) {
	memset(c->dirty, 1, (size_t)c->tw * c->th);
}

typedef struct {
	CompCache *c;
	const Document *d;
	int *list;
} ComposeJob;

static void compose_tile(void *ctx, int i) {
	ComposeJob *j = ctx;
	CompCache *c = j->c;
	int t = j->list[i];
	int tx = t % c->tw, ty = t / c->tw;
	Rect r = rect_isect(tile_rect(tx, ty), rect_make(0, 0, c->w, c->h));
	int w = rect_w(r), h = rect_h(r);
	PC_ZONE_BEGIN("compose.tile", CAT_WORKER);
	float *buf = compose_scratch((size_t)w * h * 4);
	compose_region(j->d, r, buf);
	for (int y = 0; y < h; y++) {
		uint8_t *o = c->lvl[0] + ((size_t)(r.y0 + y) * c->w + r.x0) * 4;
		const float *s = buf + (size_t)y * w * 4;
		for (int x = 0; x < w; x++, o += 4, s += 4) {
			float a = fclamp(s[3], 0, 1);
			o[0] = (uint8_t)(fclamp(s[0], 0, 1) * a * 255.0f + 0.5f);
			o[1] = (uint8_t)(fclamp(s[1], 0, 1) * a * 255.0f + 0.5f);
			o[2] = (uint8_t)(fclamp(s[2], 0, 1) * a * 255.0f + 0.5f);
			o[3] = (uint8_t)(a * 255.0f + 0.5f);
		}
	}
	PC_COUNT(C_TILES_COMPOSED, 1);
	PC_ZONE_END();
}

typedef struct { CompCache *c; int k; Rect r; } MipJob;

static void mip_rows(void *ctx, int i) {
	MipJob *j = ctx;
	CompCache *c = j->c;
	int k = j->k;
	int y = j->r.y0 + i;
	const uint8_t *src = c->lvl[k - 1];
	int sw = c->lw[k - 1], sh = c->lh[k - 1];
	uint8_t *o = c->lvl[k] + ((size_t)y * c->lw[k] + j->r.x0) * 4;
	int y0 = imin(2 * y, sh - 1), y1 = imin(2 * y + 1, sh - 1);
	for (int x = j->r.x0; x < j->r.x1; x++, o += 4) {
		int x0 = imin(2 * x, sw - 1), x1 = imin(2 * x + 1, sw - 1);
		const uint8_t *a = src + ((size_t)y0 * sw + x0) * 4, *b = src + ((size_t)y0 * sw + x1) * 4;
		const uint8_t *cc = src + ((size_t)y1 * sw + x0) * 4, *d = src + ((size_t)y1 * sw + x1) * 4;
		for (int ch = 0; ch < 4; ch++) o[ch] = (uint8_t)((a[ch] + b[ch] + cc[ch] + d[ch] + 2) >> 2);
	}
}

Rect cache_update(CompCache *c, const Document *d) {
	int count = 0;
	for (int i = 0; i < c->tw * c->th; i++) if (c->dirty[i]) count++;
	if (!count) return rect_make(0, 0, 0, 0);
	PC_ZONE_BEGIN("compose.update", CAT_CPU);
	int *list = c->list; /* kept from cache_init: an update allocates nothing */
	Rect changed = { 0, 0, 0, 0 };
	count = 0;
	for (int i = 0; i < c->tw * c->th; i++) {
		if (!c->dirty[i]) continue;
		list[count++] = i;
		c->dirty[i] = 0;
		changed = rect_union(changed, tile_rect(i % c->tw, i / c->tw));
	}
	ComposeJob job = { c, d, list };
	par_for(count, compose_tile, &job);
	changed = rect_isect(changed, rect_make(0, 0, c->w, c->h));
	/* refresh mips over the changed region, level by level */
	PC_ZONE_BEGIN_ID(mip, "compose.mip", CAT_CPU);
	Rect r = changed;
	for (int k = 1; k < c->levels; k++) {
		r = rect_make(r.x0 >> 1, r.y0 >> 1, (r.x1 + 1) >> 1, (r.y1 + 1) >> 1);
		r = rect_isect(r, rect_make(0, 0, c->lw[k], c->lh[k]));
		if (rect_is_empty(r)) break;
		MipJob mj = { c, k, r };
		par_for(rect_h(r), mip_rows, &mj);
		PC_COUNT(C_MIP_TILES, ((int64_t)rect_w(r) * rect_h(r) + TILE_SIZE * TILE_SIZE - 1) / (TILE_SIZE * TILE_SIZE));
	}
	PC_ZONE_END_ID(mip);
	c->generation++;
	PC_ZONE_END();
	return changed;
}

void cache_count_visible(const CompCache *c, Rect r) {
	r = rect_isect(r, rect_make(0, 0, c->w, c->h));
	if (rect_is_empty(r)) return;
	int64_t hit = 0, miss = 0;
	for (int ty = tile_of(r.y0); ty <= tile_of(r.y1 - 1); ty++)
		for (int tx = tile_of(r.x0); tx <= tile_of(r.x1 - 1); tx++) {
			if (c->dirty[ty * c->tw + tx]) miss++;
			else hit++;
		}
	PC_COUNT(C_COMP_CACHE_HIT, hit);
	PC_COUNT(C_COMP_CACHE_MISS, miss);
}
