#define PC_MEM_TAG MEM_SCRATCH
#include "compose.h"
#include "ops.h"
#include "trace/trace.h"

/* Per-worker scratch (docs/RULES.md 4.3: no allocation per item in a parallel loop). Slot 0 is
 * handed to callers through compose_scratch for compose_region's output; slots 1-2 are
 * compose_region's own. Buffers grow and are kept. */
typedef struct { float *buf[24]; size_t cap[24]; } Scratch;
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

static float blend_if_ramp(float v, uint8_t b0, uint8_t b1, uint8_t w0, uint8_t w1) {
	if (v < (float)b0 || v > (float)w1) return 0.0f;
	float w = 1.0f;
	if (b1 > b0 && v < (float)b1) w *= (v - (float)b0) / (float)(b1 - b0);
	if (w1 > w0 && v > (float)w0) w *= ((float)w1 - v) / (float)(w1 - w0);
	return fclamp(w, 0.0f, 1.0f);
}

static void apply_blend_if(const Layer *l, const float *dst, float *src, size_t n) {
	if (layer_blend_if_is_default(l) || !cphoto_env_on("CPHOTO_BLEND_OPTIONS")) return;
	for (size_t i = 0; i < n; i++) {
		float *s = src + i * 4;
		if (s[3] <= 0.0f) continue;
		const float *d = dst + i * 4;
		float w = 1.0f;
		for (int c = 0; c < 4 && w > 0.0f; c++) {
			float sv = (c == 0) ? (s[0] * 0.30f + s[1] * 0.59f + s[2] * 0.11f) * 255.0f : s[c - 1] * 255.0f;
			float dv = (c == 0) ? (d[0] * 0.30f + d[1] * 0.59f + d[2] * 0.11f) * 255.0f : d[c - 1] * 255.0f;
			const uint8_t *r = l->blend_if[c];
			if (r[0] || r[1] || r[2] < 255 || r[3] < 255) w *= blend_if_ramp(sv, r[0], r[1], r[2], r[3]);
			if (r[4] || r[5] || r[6] < 255 || r[7] < 255) w *= blend_if_ramp(dv, r[4], r[5], r[6], r[7]);
		}
		s[3] *= w;
	}
}

static void apply_knockout(float *out, const float *kb, const float *src, size_t n, float layer_op) {
	for (size_t i = 0; i < n; i++) {
		float ka = fclamp(src[i * 4 + 3] * layer_op, 0.0f, 1.0f);
		if (ka <= 0.0f) continue;
		float *o = out + i * 4;
		float oa = o[3];
		float ba = kb ? kb[i * 4 + 3] : 0.0f;
		float pa0 = o[0] * oa, pa1 = o[1] * oa, pa2 = o[2] * oa;
		float pb0 = kb ? kb[i * 4 + 0] * ba : 0.0f;
		float pb1 = kb ? kb[i * 4 + 1] * ba : 0.0f;
		float pb2 = kb ? kb[i * 4 + 2] * ba : 0.0f;
		float na = oa * (1.0f - ka) + ba * ka;
		if (na <= 1e-6f) {
			o[0] = o[1] = o[2] = o[3] = 0.0f;
		} else {
			float inv = 1.0f / na;
			o[0] = (pa0 * (1.0f - ka) + pb0 * ka) * inv;
			o[1] = (pa1 * (1.0f - ka) + pb1 * ka) * inv;
			o[2] = (pa2 * (1.0f - ka) + pb2 * ka) * inv;
			o[3] = na;
		}
	}
}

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
	float layer_op, bool clipped, const float *base_alpha, bool mask_fx, const float *cov, float *src, float *out) {
	size_t n = (size_t)w * h;
	for (int k = 0; k < nplanes; k++) {
		const FxPlane *p = &planes[k];
		float op = fclamp(p->opacity * layer_op, 0.0f, 1.0f);
		if (op <= 0.0f || !surface_touches(&p->pixels, lr)) continue;
		surface_read_rgba_region(&p->pixels, lr, src);
		if (mask_fx && cov) for (size_t i = 0; i < n; i++) src[i * 4 + 3] *= cov[i];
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
		if (l->kind == LAYER_ADJUSTMENT || l->kind == LAYER_GROUP || l->kind == LAYER_FILL || l->parent_id != 0) continue;
		if (!layer_blend_if_is_default(l) || l->knockout != 0) continue;
		if (!l->visible || l->clipped || (l->has_mask && l->mask_enabled)) continue;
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

static void compose_list(const Document *d, uint64_t parent_id, int start_li, Rect r,
	float *out, const float *knock_shallow, const float *knock_deep, float *base_alpha, int depth);

/* Whether the next layer above l in its own list is clipped onto it. */
static bool next_sibling_clipped(const Document *d, const Layer *l) {
	for (const Layer *x = l + 1; x < d->layers + d->nlayers; x++)
		if (x->parent_id == l->parent_id) return x->clipped;
	return false;
}

/* A pass-through group as a clipping base: its children's own coverage, composed apart (in
 * Photoshop a clipping mask clips to the group's content, never to everything below it). The
 * mask and the group's opacity shape it, as they shape an isolated group's alpha. */
static void pass_group_base(const Document *d, const Layer *l, Rect r, bool masked, const float *cov,
	float *base_alpha, bool *base_loaded, int depth) {
	size_t n = (size_t)rect_w(r) * rect_h(r);
	/* weird-1 vs Photoshop (2026-11-15): this isolated composite's alpha gives mean 9.53, the union
	 * of the children's content alpha 9.78 (69.2 % exact against 68.9 %): Photoshop's own rule for a
	 * clip onto a pass-through group is not settled yet; a base of 1 everywhere gave 23.9. */
	float *iso = scratch_get(4 + depth * 2, n * 4), *child_base = scratch_get(4 + depth * 2 + 1, n);
	memset(iso, 0, n * 4 * sizeof(float));
	compose_list(d, l->id, 0, r, iso, NULL, NULL, child_base, depth + 1);
	for (size_t i = 0; i < n; i++) base_alpha[i] = iso[i * 4 + 3] * (masked ? cov[i] : 1.0f);
	*base_loaded = true;
}

static void compose_group_layer(const Document *d, const Layer *l, Rect r, float *out,
	const float *knock_shallow, const float *knock_deep, bool masked, float *cov,
	bool clipped, float *base_alpha, bool *base_loaded, int depth) {
	int w = rect_w(r), h = rect_h(r);
	size_t n = (size_t)w * h;
	bool has_fx = l->fx && l->fx->on && l->opacity > 0.0f && l->fx_stack && (l->fx_stack->next + l->fx_stack->nover > 0);
	bool pass = (l->blend == BLEND_PASS_THROUGH) && !has_fx;
	bool base_needed = !l->clipped && depth < 9 && next_sibling_clipped(d, l);
	if (pass && l->opacity >= 1.0f && l->fill_opacity >= 1.0f && !masked && !clipped &&
		layer_blend_if_is_default(l) && l->knockout == 0) {
		float *child_base = (depth < 9) ? scratch_get(4 + depth * 2 + 1, n) : base_alpha;
		compose_list(d, l->id, 0, r, out, knock_shallow, knock_deep, child_base, depth + 1);
		if (base_needed) pass_group_base(d, l, r, false, cov, base_alpha, base_loaded, depth);
		return;
	}
	if (depth >= 9) return;
	float *grp = scratch_get(4 + depth * 2, n * 4);
	float *child_base = scratch_get(4 + depth * 2 + 1, n);
	if (pass) memcpy(grp, out, n * 4 * sizeof(float));
	else memset(grp, 0, n * 4 * sizeof(float));
	compose_list(d, l->id, 0, r, grp, pass ? knock_shallow : out, knock_deep, child_base, depth + 1);
	if (pass) {
		float op = l->opacity * l->fill_opacity;
		for (size_t i = 0; i < n; i++) {
			float m = op * (masked ? cov[i] : 1.0f) * (clipped ? base_alpha[i] : 1.0f);
			if (m <= 0.0f) continue;
			float *o = out + i * 4, *g = grp + i * 4;
			for (int c = 0; c < 4; c++) o[c] += (g[c] - o[c]) * m;
		}
		/* grp (scratch 4 + depth * 2) is spent: the base may reuse it */
		if (base_needed) pass_group_base(d, l, r, masked, cov, base_alpha, base_loaded, depth);
		return;
	}
	if (masked) for (size_t i = 0; i < n; i++) grp[i * 4 + 3] *= cov[i];
	if (!l->clipped) {
		for (size_t i = 0; i < n; i++) base_alpha[i] = grp[i * 4 + 3];
		*base_loaded = true;
	} else if (clipped) {
		for (size_t i = 0; i < n; i++) grp[i * 4 + 3] *= base_alpha[i];
	}
	if (l->knockout != 0 && cphoto_env_on("CPHOTO_BLEND_OPTIONS"))
		apply_knockout(out, l->knockout == 1 ? knock_shallow : knock_deep, grp, n, l->opacity);
	apply_blend_if(l, out, grp, n);
	blend_src(out, grp, w, h, r, l->blend, l->opacity * l->fill_opacity);
}

static void compose_source_finish(const Layer *l, int w, int h, Rect r, float *out, float *src,
	const float *knock_shallow, const float *knock_deep, bool masked, float *cov,
	bool clipped, float *base_alpha, bool *base_loaded) {
	size_t n = (size_t)w * h;
	float opacity = l->opacity * l->fill_opacity;
	if (masked) for (size_t i = 0; i < n; i++) src[i * 4 + 3] *= cov[i];
	if (!l->clipped) {
		for (size_t i = 0; i < n; i++) base_alpha[i] = src[i * 4 + 3];
		*base_loaded = true;
	} else if (clipped) {
		for (size_t i = 0; i < n; i++) src[i * 4 + 3] *= base_alpha[i];
	}
	if (l->knockout != 0 && cphoto_env_on("CPHOTO_BLEND_OPTIONS"))
		apply_knockout(out, l->knockout == 1 ? knock_shallow : knock_deep, src, n, l->opacity);
	if (opacity > 0.0f) {
		apply_blend_if(l, out, src, n);
		blend_src(out, src, w, h, r, l->blend, opacity);
	}
}

void compose_fill_layer(const Layer *l, const Document *d, Rect lr, float *src) {
	int w = rect_w(lr), h = rect_h(lr);
	size_t n = (size_t)w * h;
	if (l->fill_kind == FILL_SOLID) {
		float c[4] = { l->fill_rgb[0], l->fill_rgb[1], l->fill_rgb[2], fclamp(l->fill_rgb[3], 0.0f, 1.0f) };
		for (size_t i = 0; i < n; i++) memcpy(src + i * 4, c, 4 * sizeof(float));
		return;
	}
	if (l->fill_kind == FILL_GRADIENT) {
		Rect b = doc_bounds(d);
		for (int y = 0; y < h; y++)
			for (int x = 0; x < w; x++) {
				float t = op_gradient_t(&l->fill_grad, (float)(lr.x0 + x) + 0.5f, (float)(lr.y0 + y) + 0.5f, b);
				op_gradient_sample(&l->fill_grad, t, src + ((size_t)y * w + x) * 4);
			}
		return;
	}
	uint8_t pbuf[32 * 16 * 4];
	PatternTile pat = { 0, 0, pbuf };
	op_pattern_builtin_tile((PatternKind)l->fill_pat_kind, l->fill_pat_fg, l->fill_pat_bg, pbuf, &pat.w, &pat.h);
	float inv_s = 1.0f / fmax2(l->fill_pat_scale, 0.05f);
	float rad = -l->fill_pat_angle * 0.0174532925f, cs = cosf(rad), sn = sinf(rad);
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++) {
			float sx = (float)(lr.x0 + x), sy = (float)(lr.y0 + y);
			op_pattern_sample(&pat, (sx * cs - sy * sn) * inv_s, (sx * sn + sy * cs) * inv_s, src + ((size_t)y * w + x) * 4);
		}
}

static void compose_raster_layer(const Layer *l, const Document *d, Rect lr, Rect r, float *out,
	const float *knock_shallow, const float *knock_deep, bool masked, float *cov,
	bool clipped, float *base_alpha, bool *base_loaded) {
	int w = rect_w(r), h = rect_h(r);
	size_t n = (size_t)w * h;
	float *src = scratch_get(1, n * 4);
	bool mask_fx = l->mask_hides_fx && cphoto_env_on("CPHOTO_BLEND_OPTIONS");
	bool has_fx = l->fx && l->fx->on && l->opacity > 0.0f && l->fx_stack && (l->fx_stack->next > 0 || l->fx_stack->nover > 0);
	if (has_fx && l->fx_stack->next > 0)
		compose_fx_planes(l->fx_stack->ext, l->fx_stack->next, lr, r, w, h, l->opacity, clipped, base_alpha, mask_fx, masked ? cov : NULL, src, out);
	if (l->kind == LAYER_FILL) {
		compose_fill_layer(l, d, lr, src);
		compose_source_finish(l, w, h, r, out, src, knock_shallow, knock_deep, masked, cov, clipped, base_alpha, base_loaded);
	} else if (!layer_touches(l, lr)) {
		if (!l->clipped) { memset(base_alpha, 0, n * sizeof(float)); *base_loaded = true; }
	} else {
		surface_read_rgba_region(&l->pixels, lr, src);
		compose_source_finish(l, w, h, r, out, src, knock_shallow, knock_deep, masked, cov, clipped, base_alpha, base_loaded);
	}
	if (has_fx && l->fx_stack->nover > 0)
		compose_fx_planes(l->fx_stack->over, l->fx_stack->nover, lr, r, w, h, l->opacity, clipped, base_alpha, mask_fx, masked ? cov : NULL, src, out);
}

static void compose_list(const Document *d, uint64_t parent_id, int start_li, Rect r,
	float *out, const float *knock_shallow, const float *knock_deep, float *base_alpha, int depth) {
	int w = rect_w(r), h = rect_h(r);
	size_t n = (size_t)w * h;
	float *cov = scratch_get(3, n);
	bool base_visible = false, base_loaded = false;
	int quantum = d->depth == SAMPLE_U16 ? 65535 : d->depth == SAMPLE_F32 ? 0 : 255;

	for (int li = start_li; li < d->nlayers; li++) {
		const Layer *l = &d->layers[li];
		if (l->parent_id != parent_id) continue;
		Rect lr = rect_make(r.x0 - l->ox, r.y0 - l->oy, r.x1 - l->ox, r.y1 - l->oy);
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
		if (l->kind == LAYER_ADJUSTMENT) {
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
		if (l->kind == LAYER_GROUP && cphoto_env_on("CPHOTO_GROUPS")) {
			compose_group_layer(d, l, r, out, knock_shallow, knock_deep, masked, cov, l->clipped && base_loaded, base_alpha, &base_loaded, depth);
			continue;
		}
		if (l->kind == LAYER_FILL && !cphoto_env_on("CPHOTO_FILL_LAYERS")) continue;
		compose_raster_layer(l, d, lr, r, out, knock_shallow, knock_deep, masked, cov, l->clipped && base_loaded, base_alpha, &base_loaded);
	}
}

void compose_region(const Document *d, Rect r, float *out) {
	int w = rect_w(r), h = rect_h(r);
	size_t n = (size_t)w * h;
	memset(out, 0, n * 4 * sizeof(float));
	float *base_alpha = scratch_get(2, n);
	PC_COUNT(C_PIXELS_COMPOSED, (int64_t)n);
	compose_list(d, 0, first_layer(d, r), r, out, NULL, NULL, base_alpha, 0);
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
