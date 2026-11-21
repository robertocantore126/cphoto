#define PC_MEM_TAG MEM_SCRATCH
#include "compose.h"
#include "ops.h"
#include "trace/trace.h"
#include <intrin.h>

/* Per-worker scratch (docs/RULES.md 4.3: no allocation per item in a parallel loop). Slot 0 is
 * handed to callers through compose_scratch for compose_region's output; slots 1-2 are
 * compose_region's own. Buffers grow and are kept. */
typedef struct { float *buf[26]; size_t cap[26]; } Scratch;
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

/* Composing at pyramid level t_shift (a drag preview, compose_tile): the rect r handed down is in
 * that level's pixels, and each one samples the document pixel at (x << t_shift, y << t_shift),
 * nearest, through the stepped reads. 0 everywhere else: every read is the plain region read. */
static __declspec(thread) int t_shift;
static __declspec(thread) CompCache *t_cache;
static __declspec(thread) int t_tx = -1, t_ty = -1;
static __declspec(thread) bool t_in_split, t_in_chunk;
/* composing what a BELOW or ABOVE split tile will hold: the group tiles met on the way are not kept
 * (that tile covers them; on 7900 layers they filled the 256 MB tree cache every frame and evicted
 * the BELOW tiles themselves: 3 hits in a 30-frame drag, each frame the whole stack again) */
static __declspec(thread) bool t_split_fill;

/* The document rect r covers, in l's own pixel space. */
static Rect layer_rect(Rect r, const Layer *l) {
	int s = t_shift;
	return rect_make((r.x0 << s) - l->ox, (r.y0 << s) - l->oy, (r.x1 << s) - l->ox, (r.y1 << s) - l->oy);
}

/* lr from layer_rect, into rect_w(r) * rect_h(r) samples. */
static void read_rgba(const Surface *s, Rect lr, int w, int h, float *out) {
	if (!t_shift) surface_read_rgba_region(s, lr, out);
	else surface_read_rgba_step(s, lr.x0, lr.y0, w, h, 1 << t_shift, out);
}

static void read_mask(const Surface *s, Rect lr, int w, int h, float *out) {
	if (!t_shift) surface_read_mask_region(s, lr, out);
	else surface_read_mask_step(s, lr.x0, lr.y0, w, h, 1 << t_shift, out);
}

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
		float *o = out + i * 4, oa = o[3], ba = kb ? kb[i * 4 + 3] : 0.0f;
		float pa0 = o[0] * oa, pa1 = o[1] * oa, pa2 = o[2] * oa;
		float pb0 = kb ? kb[i * 4] * ba : 0.0f, pb1 = kb ? kb[i * 4 + 1] * ba : 0.0f, pb2 = kb ? kb[i * 4 + 2] * ba : 0.0f;
		float na = oa * (1.0f - ka) + ba * ka;
		if (na <= 1e-6f) { o[0] = o[1] = o[2] = o[3] = 0.0f; }
		else {
			float inv = 1.0f / na;
			o[0] = (pa0 * (1.0f - ka) + pb0 * ka) * inv; o[1] = (pa1 * (1.0f - ka) + pb1 * ka) * inv;
			o[2] = (pa2 * (1.0f - ka) + pb2 * ka) * inv; o[3] = na;
		}
	}
}

static bool surface_touches(const Surface *s, Rect r) {
	if (s->def[pf_channels(s->fmt) - 1] > 0) return true; /* non-transparent default */
	if (s->count == 0) return false;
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
	if (mode == BLEND_NORMAL) { compose_blend_normal_sse(out, src, w, h, opacity); return; }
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
			} else {
				composite(mode, o, s, opacity, o);
			}
		}
	}
}

static void read_fx_plane(const FxPlane *p, Rect lr, int w, int h, float *dst) {
	if (!p->is_solid) { read_rgba(&p->pixels, lr, w, h, dst); return; }
	size_t n = (size_t)w * h;
	float *m = scratch_get(24, n);
	read_mask(&p->pixels, lr, w, h, m);
	for (size_t i = 0; i < n; i++) {
		dst[i * 4] = p->solid_rgb[0]; dst[i * 4 + 1] = p->solid_rgb[1];
		dst[i * 4 + 2] = p->solid_rgb[2]; dst[i * 4 + 3] = m[i];
	}
}

static void compose_fx_planes(const FxPlane *planes, int nplanes, Rect lr, Rect r, int w, int h,
	float layer_op, bool clipped, const float *base_alpha, bool mask_fx, const float *cov, float *src, float *out) {
	size_t n = (size_t)w * h;
	for (int k = 0; k < nplanes; k++) {
		const FxPlane *p = &planes[k];
		float op = fclamp(p->opacity * layer_op, 0.0f, 1.0f);
		if (op <= 0.0f || p->no_pixels || !surface_touches(&p->pixels, lr)) continue;
		read_fx_plane(p, lr, w, h, src);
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
static inline int next_bit(const uint64_t *bits, int li, int end_li) {
	if (!bits) return li;
	if (li >= end_li) return end_li;
	int w = li >> 6, end_w = (end_li + 63) >> 6;
	uint64_t word = bits[w] & (~0ULL << (li & 63));
	while (!word) {
		if (++w >= end_w) return end_li;
		word = bits[w];
	}
	unsigned long bit;
	_BitScanForward64(&bit, word);
	int res = (w << 6) + (int)bit;
	return res < end_li ? res : end_li;
}

static inline int prev_bit(const uint64_t *bits, int li) {
	if (!bits) return li;
	if (li <= 0) return 0;
	int w = li >> 6;
	uint64_t word = bits[w] & (~0ULL >> (63 - (li & 63)));
	while (!word) {
		if (--w < 0) return 0;
		word = bits[w];
	}
	unsigned long bit;
	_BitScanReverse64(&bit, word);
	return (w << 6) + (int)bit;
}

int compose_first_layer_bits(const Document *d, Rect r, const uint64_t *bits, int words) {
	(void)words;
	if (!g_cover_skip) return 0;
	for (int li = prev_bit(bits, d->nlayers - 1); li > 0; li = prev_bit(bits, li - 1)) {
		const Layer *l = d->layers[li];
		if (l->kind == LAYER_ADJUSTMENT || l->kind == LAYER_GROUP || l->parent_id != 0) continue;
		if (!layer_blend_if_is_default(l) || l->knockout != 0) continue;
		if (!l->visible || l->clipped || (l->has_mask && l->mask_enabled)) continue;
		if (l->blend != BLEND_NORMAL && l->blend != BLEND_PASS_THROUGH) continue;
		if (l->opacity * l->fill_opacity < 1.0f) continue;
		if (l->kind == LAYER_FILL) {
			if (l->fill_kind == FILL_SOLID && l->fill_rgb[3] >= 1.0f && cphoto_env_on("CPHOTO_FILL_LAYERS")) { PC_COUNT(C_LAYERS_COVERED, li); return li; }
			continue;
		}
		layer_ensure_loaded(l);
		Rect lr = layer_rect(r, l);
		if (surface_region_opaque(&l->pixels, lr)) {
			PC_COUNT(C_LAYERS_COVERED, li);
			return li;
		}
	}
	return 0;
}

static int first_layer(const Document *d, Rect r) { return compose_first_layer_bits(d, r, NULL, 0); }

static void compose_list(const Document *d, uint64_t parent_id, int start_li, Rect r,
	float *out, const float *knock_shallow, const float *knock_deep, float *base_alpha, int depth);

/* Whether the next layer above l in its own list is clipped onto it. */
static bool next_sibling_clipped(const Document *d, const Layer *l) {
	int i = 0;
	while (i < d->nlayers && d->layers[i] != l) i++;
	for (i++; i < d->nlayers; i++)
		if (d->layers[i]->parent_id == l->parent_id) return d->layers[i]->clipped;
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

static bool group_is_ancestor(const Document *d, uint64_t anc_id, uint64_t gid) {
	if (anc_id == 0) return true;
	for (int guard = 0; gid != 0 && guard < 32; guard++) {
		if (gid == anc_id) return true;
		int p = doc_find_layer_by_id(d, gid);
		if (p < 0) break;
		gid = d->layers[p]->parent_id;
	}
	return false;
}

/* The group at li holds, or is, something the edit in progress changes (compose.h edit_anc). */
static bool edit_touches_group(const CompCache *c, const Layer *l, int li) {
	if (!c->edit_active) return false;
	if (li >= c->edit_raw_lo && li <= c->edit_raw_hi) return true;
	for (int k = 0; k < c->edit_nanc; k++) if (c->edit_anc[k] == l->id) return true;
	return false;
}

static void compose_group_layer(const Document *d, const Layer *l, int li, Rect r, float *out,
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
	bool can_tree = !pass && t_cache && t_tx >= 0 && l->knockout == 0 &&
		(!t_cache->edit_active || (!group_is_ancestor(d, l->id, t_cache->edit_group) && !edit_touches_group(t_cache, l, li)));
	TreeTile *cached = can_tree ? tree_cache_get(&t_cache->tree, l->id, t_tx, t_ty, t_shift, TREE_TILE_FULL) : NULL;
	if (cached) {
		tree_unpack_premul_u16(grp, cached->px, n);
		tree_tile_release(cached);
	} else {
		if (pass) memcpy(grp, out, n * 4 * sizeof(float));
		else memset(grp, 0, n * 4 * sizeof(float));
		compose_list(d, l->id, 0, r, grp, pass ? knock_shallow : out, knock_deep, child_base, depth + 1);
		if (can_tree && !t_split_fill) tree_cache_put(&t_cache->tree, l->id, t_tx, t_ty, t_shift, TREE_TILE_FULL, w, h, grp);
	}
	if (pass) {
		float op = l->opacity * l->fill_opacity;
		for (size_t i = 0; i < n; i++) {
			float m = op * (masked ? cov[i] : 1.0f) * (clipped ? base_alpha[i] : 1.0f);
			if (m <= 0.0f) continue;
			float *o = out + i * 4, *g = grp + i * 4;
			float oa = o[3], ga = g[3];
			float na = oa + (ga - oa) * m;
			if (na <= 0.0f) { o[0] = o[1] = o[2] = o[3] = 0.0f; continue; }
			float inv_a = 1.0f / na;
			for (int c = 0; c < 3; c++)
				o[c] = fclamp((o[c] * oa + (g[c] * ga - o[c] * oa) * m) * inv_a, 0.0f, 1.0f);
			o[3] = na;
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

/* shape: the layer's own alpha when src already carries its interior effects (compose_isolated),
 * which is what layers clipped to it clip to; NULL: src's alpha. */
static void compose_source_finish(const Layer *l, int w, int h, Rect r, float *out, float *src,
	const float *knock_shallow, const float *knock_deep, bool masked, float *cov,
	bool clipped, float *base_alpha, bool *base_loaded, float opacity, const float *shape) {
	size_t n = (size_t)w * h;
	if (masked) for (size_t i = 0; i < n; i++) src[i * 4 + 3] *= cov[i];
	if (!l->clipped) {
		for (size_t i = 0; i < n; i++) base_alpha[i] = shape ? shape[i] * (masked ? cov[i] : 1.0f) : src[i * 4 + 3];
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

/* w x h samples at (x0 + x*step, y0 + y*step) in layer space. */
static void fill_layer_at(const Layer *l, const Document *d, int x0, int y0, int w, int h, int step, float *src) {
	size_t n = (size_t)w * h;
	if (l->fill_kind == FILL_SOLID) {
		float c[4] = { l->fill_rgb[0], l->fill_rgb[1], l->fill_rgb[2], fclamp(l->fill_rgb[3], 0.0f, 1.0f) };
		for (size_t i = 0; i < n; i++) memcpy(src + i * 4, c, 4 * sizeof(float));
		return;
	}
	if (l->fill_kind == FILL_GRADIENT) {
		Rect b = doc_bounds(d);
		FxGradLut lut;
		op_gradient_lut_build(&l->fill_grad, &lut);
		for (int y = 0; y < h; y++)
			for (int x = 0; x < w; x++) {
				int px = x0 + x * step, py = y0 + y * step;
				float t = op_gradient_t(&l->fill_grad, (float)px + 0.5f, (float)py + 0.5f, b);
				float *dst = src + ((size_t)y * w + x) * 4;
				op_gradient_lut_sample(&lut, t, dst);
				if (l->fill_grad.dither) {
					float n = (dither_noise(px, py) - 0.5f) / 255.0f;
					for (int c = 0; c < 3; c++) dst[c] = fclamp(dst[c] + n, 0.0f, 1.0f);
				}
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
			float sx = (float)(x0 + x * step), sy = (float)(y0 + y * step);
			op_pattern_sample(&pat, (sx * cs - sy * sn) * inv_s, (sx * sn + sy * cs) * inv_s, src + ((size_t)y * w + x) * 4);
		}
}

void compose_fill_layer(const Layer *l, const Document *d, Rect lr, float *src) {
	fill_layer_at(l, d, lr.x0, lr.y0, rect_w(lr), rect_h(lr), 1, src);
}

/* A Normal layer with interior effects (overlays, satin, inner glow and shadow, inner bevel), as
 * PhotoCraft composes it (effects/composite.rs): in a buffer of its own the content keeps its colour
 * at full coverage, Fill as its alpha, the interior planes paint over that, and only then does the
 * layer's alpha apply. A half-transparent pixel under a 100 % overlay keeps its alpha and takes the
 * overlay's colour; painting the planes over the composite instead turned a cut-out's faint fringe
 * into an opaque halo of pattern and bevel (weird-1 Layers 31 and 35, Rob 2026-11-15). */
static void compose_isolated(const Layer *l, Rect lr, Rect r, float *out, const float *knock_shallow,
	const float *knock_deep, bool masked, float *cov, bool clipped, float *base_alpha, bool *base_loaded, float *src) {
	int w = rect_w(r), h = rect_h(r);
	size_t n = (size_t)w * h;
	float *shape = scratch_get(23, n), *pl = scratch_get(22, n * 4);
	float fill = fclamp(l->fill_opacity, 0.0f, 1.0f);
	read_rgba(&l->pixels, lr, w, h, src);
	for (size_t i = 0; i < n; i++) {
		shape[i] = src[i * 4 + 3];
		src[i * 4 + 3] = shape[i] > 0.5f / 255.0f ? fill : 0.0f;
	}
	const FxStack *st = l->fx_stack;
	for (int k = 0; k < st->nover; k++) {
		const FxPlane *p = &st->over[k];
		float op = fclamp(p->opacity, 0.0f, 1.0f);
		if (p->shades_composite || op <= 0.0f) continue;
		if (p->no_pixels) {
			for (size_t i = 0; i < n; i++) {
				pl[i * 4] = p->solid_rgb[0]; pl[i * 4 + 1] = p->solid_rgb[1];
				pl[i * 4 + 2] = p->solid_rgb[2]; pl[i * 4 + 3] = shape[i] > 0.5f / 255.0f ? 1.0f : 0.0f;
			}
			blend_src(src, pl, w, h, r, p->blend, op);
			continue;
		}
		if (!surface_touches(&p->pixels, lr)) continue;
		read_fx_plane(p, lr, w, h, pl);
		blend_src(src, pl, w, h, r, p->blend, op);
	}
	for (size_t i = 0; i < n; i++) src[i * 4 + 3] *= fminf(shape[i], 1.0f);
	compose_source_finish(l, w, h, r, out, src, knock_shallow, knock_deep, masked, cov, clipped, base_alpha, base_loaded,
		l->opacity, shape);
	for (int k = 0; k < st->nover; k++) /* Emboss shades the composited layer, inside and out */
		if (st->over[k].shades_composite)
			compose_fx_planes(&st->over[k], 1, lr, r, w, h, l->opacity, clipped, base_alpha, false, masked ? cov : NULL, pl, out);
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
		fill_layer_at(l, d, lr.x0, lr.y0, w, h, 1 << t_shift, src);
		compose_source_finish(l, w, h, r, out, src, knock_shallow, knock_deep, masked, cov, clipped, base_alpha, base_loaded,
			l->opacity * l->fill_opacity, NULL);
	} else if (!layer_touches(l, lr)) {
		if (!l->clipped) { memset(base_alpha, 0, n * sizeof(float)); *base_loaded = true; }
	} else if (has_fx && l->fx_stack->nover > 0 && !mask_fx && l->knockout == 0 &&
		(l->blend == BLEND_NORMAL || l->blend == BLEND_PASS_THROUGH)) {
		compose_isolated(l, lr, r, out, knock_shallow, knock_deep, masked, cov, clipped, base_alpha, base_loaded, src);
		return; /* the interior planes are in it */
	} else {
		read_rgba(&l->pixels, lr, w, h, src);
		compose_source_finish(l, w, h, r, out, src, knock_shallow, knock_deep, masked, cov, clipped, base_alpha, base_loaded,
			l->opacity * l->fill_opacity, NULL);
	}
	if (has_fx && l->fx_stack->nover > 0)
		compose_fx_planes(l->fx_stack->over, l->fx_stack->nover, lr, r, w, h, l->opacity, clipped, base_alpha, mask_fx, masked ? cov : NULL, src, out);
}

static bool layer_has_fx(const Layer *l) {
	return l->fx && l->fx->on && l->opacity > 0.0f && l->fx_stack && (l->fx_stack->next > 0 || l->fx_stack->nover > 0);
}

static void compose_range_impl(const Document *d, uint64_t parent_id, int start_li, int end_li, Rect r,
	float *out, const float *knock_shallow, const float *knock_deep, float *base_alpha, int depth, const uint64_t *bits) {
	int w = rect_w(r), h = rect_h(r);
	size_t n = (size_t)w * h;
	float *cov = scratch_get(3, n);
	bool base_visible = false, base_loaded = false, base_zero = false;
	int quantum = d->depth == SAMPLE_U16 ? 65535 : d->depth == SAMPLE_F32 ? 0 : 255;
	const uint64_t *use_bits = (parent_id == 0) ? bits : NULL;

	if (!t_in_split && t_cache && t_cache->edit_active && parent_id == t_cache->edit_group &&
		t_tx >= 0 && start_li < t_cache->edit_lo && !d->layers[t_cache->edit_lo]->clipped) {
		int lo = t_cache->edit_lo;
		int ab = (t_cache->edit_ab_from > t_cache->edit_hi && t_cache->edit_ab_from < end_li) ? t_cache->edit_ab_from : end_li;
		if (t_cache->lowres) t_cache->lowres[t_ty * t_cache->tw + t_tx] = 1;
		t_in_split = true;
		TreeTile *bt = tree_cache_get(&t_cache->tree, parent_id, t_tx, t_ty, t_shift, TREE_TILE_BELOW);
		if (bt) {
			tree_unpack_premul_u16(out, bt->px, n);
			tree_tile_release(bt);
		} else {
			t_split_fill = true;
			compose_range_impl(d, parent_id, start_li, lo, r, out, knock_shallow, knock_deep, base_alpha, depth, bits);
			t_split_fill = false;
			tree_cache_put(&t_cache->tree, parent_id, t_tx, t_ty, t_shift, TREE_TILE_BELOW, w, h, out);
		}
		if (lo < ab)
			compose_range_impl(d, parent_id, lo, ab, r, out, knock_shallow, knock_deep, base_alpha, depth, bits);
		if (ab < end_li) {
			float *abuf = scratch_get(20, n * 4);
			TreeTile *at = tree_cache_get(&t_cache->tree, parent_id, t_tx, t_ty, t_shift, TREE_TILE_ABOVE);
			if (at) {
				tree_unpack_premul_u16(abuf, at->px, n);
				tree_tile_release(at);
			} else {
				memset(abuf, 0, n * 4 * sizeof(float));
				t_split_fill = true;
				compose_range_impl(d, parent_id, ab, end_li, r, abuf, NULL, NULL, base_alpha, depth, bits);
				t_split_fill = false;
				tree_cache_put(&t_cache->tree, parent_id, t_tx, t_ty, t_shift, TREE_TILE_ABOVE, w, h, abuf);
			}
			blend_src(out, abuf, w, h, r, BLEND_NORMAL, 1.0f);
		}
		t_in_split = false;
		return;
	}
	if (!t_in_chunk && parent_id == 0 && t_cache && t_cache->nchunks > 0 && t_tx >= 0 && (!t_cache->edit_active || t_split_fill) && end_li - start_li >= 64) {
		float *cbuf = scratch_get(25, n * 4);
		int cur = start_li;
		t_in_chunk = true;
		for (int k = 0; k < t_cache->nchunks && cur < end_li; k++) {
			const CompChunk *ck = &t_cache->chunks[k];
			if (ck->hi <= cur) continue;
			if (ck->lo > cur) { compose_range_impl(d, 0, cur, imin(ck->lo, end_li), r, out, NULL, NULL, base_alpha, 0, bits); cur = imin(ck->lo, end_li); }
			if (cur >= end_li) break;
			if (ck->cacheable && ck->lo == cur && ck->hi <= end_li) {
				if (chunk_has_bits(use_bits, ck->lo, ck->hi)) {
					TreeTile *ct = tree_cache_get(&t_cache->tree, ck->node_id, t_tx, t_ty, t_shift, TREE_TILE_CHUNK);
					if (ct) { tree_unpack_premul_u16(cbuf, ct->px, n); tree_tile_release(ct); }
					else {
						memset(cbuf, 0, n * 4 * sizeof(float));
						compose_range_impl(d, 0, ck->lo, ck->hi, r, cbuf, NULL, NULL, base_alpha, 0, bits);
						if (!t_split_fill) tree_cache_put(&t_cache->tree, ck->node_id, t_tx, t_ty, t_shift, TREE_TILE_CHUNK, w, h, cbuf);
					}
					blend_src(out, cbuf, w, h, r, BLEND_NORMAL, 1.0f);
				}
				cur = ck->hi;
			} else {
				int seg_hi = imin(ck->hi, end_li);
				compose_range_impl(d, 0, cur, seg_hi, r, out, NULL, NULL, base_alpha, 0, bits);
				cur = seg_hi;
			}
		}
		if (cur < end_li) compose_range_impl(d, 0, cur, end_li, r, out, NULL, NULL, base_alpha, 0, bits);
		t_in_chunk = false;
		return;
	}
	for (int li = next_bit(use_bits, start_li, end_li); li < end_li; li = next_bit(use_bits, li + 1, end_li)) {
		const Layer *l = d->layers[li];
		if (l->parent_id != parent_id) continue;
		if (!l->clipped) {
			base_visible = l->visible;
			base_loaded = false;
			base_zero = false;
		}
		if (!l->visible || (l->clipped && !base_visible)) continue;
		layer_ensure_loaded(l);
		Rect lr = layer_rect(r, l);
		if (l->kind == LAYER_RASTER && !layer_has_fx(l) && ((l->clipped && base_zero) || !layer_touches(l, lr))) {
			if (!l->clipped) { base_zero = true; base_loaded = false; }
			continue;
		}
		if (l->kind == LAYER_ADJUSTMENT && l->clipped && base_zero) continue;
		if (l->clipped && base_zero) {
			memset(base_alpha, 0, n * sizeof(float));
			base_loaded = true;
			base_zero = false;
		}
		bool masked = l->has_mask && l->mask_enabled;
		if (masked) {
			read_mask(&l->mask, lr, w, h, cov);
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
			if (l->blend == BLEND_NORMAL || l->blend == BLEND_PASS_THROUGH) {
				adjust_apply(out, (int)n, &l->adjust, opacity, cover, quantum);
			} else {
				float *adj = scratch_get(1, n * 4);
				memcpy(adj, out, n * 4 * sizeof(float));
				adjust_apply(adj, (int)n, &l->adjust, 1.0f, NULL, quantum);
				for (size_t i = 0; i < n; i++) {
					float a = opacity * (cover ? cover[i] : 1.0f);
					if (a > 0.0f) {
						adj[i * 4 + 3] = 1.0f;
						composite_atop(l->blend, out + i * 4, adj + i * 4, a, out + i * 4);
					}
				}
			}
			continue;
		}
		if (l->kind == LAYER_GROUP && cphoto_env_on("CPHOTO_GROUPS")) {
			compose_group_layer(d, l, li, r, out, knock_shallow, knock_deep, masked, cov, l->clipped && base_loaded, base_alpha, &base_loaded, depth);
			continue;
		}
		if (l->kind == LAYER_FILL && !cphoto_env_on("CPHOTO_FILL_LAYERS")) continue;
		compose_raster_layer(l, d, lr, r, out, knock_shallow, knock_deep, masked, cov, l->clipped && base_loaded, base_alpha, &base_loaded);
	}
}

static void compose_range(const Document *d, uint64_t parent_id, int start_li, int end_li, Rect r,
	float *out, const float *knock_shallow, const float *knock_deep, float *base_alpha, int depth) {
	compose_range_impl(d, parent_id, start_li, end_li, r, out, knock_shallow, knock_deep, base_alpha, depth, NULL);
}

void compose_range_bits(const Document *d, int start_li, int end_li, Rect r, float *out, float *base_alpha, const uint64_t *bits, int words) {
	(void)words;
	compose_range_impl(d, 0, start_li, end_li, r, out, NULL, NULL, base_alpha, 0, bits);
}

static void compose_list(const Document *d, uint64_t parent_id, int start_li, Rect r,
	float *out, const float *knock_shallow, const float *knock_deep, float *base_alpha, int depth) {
	compose_range(d, parent_id, start_li, d->nlayers, r, out, knock_shallow, knock_deep, base_alpha, depth);
}

void compose_region_bits(const Document *d, Rect r, float *out, const uint64_t *bits, int words) {
	int w = rect_w(r), h = rect_h(r);
	size_t n = (size_t)w * h;
	memset(out, 0, n * 4 * sizeof(float));
	float *base_alpha = scratch_get(2, n);
	PC_COUNT(C_PIXELS_COMPOSED, (int64_t)n);
	compose_range_bits(d, compose_first_layer_bits(d, r, bits, words), d->nlayers, r, out, base_alpha, bits, words);
}

void compose_region(const Document *d, Rect r, float *out) { compose_region_bits(d, r, out, NULL, 0); }

/* ---- display cache ---- */

/* ---- backdrop of an interactive move ---- */

/* Cached layer tree splitting points for an active edit/drag on layers lo..hi:
 * keeps the composite below lo and the Normal-blended composite above edit_ab_from in premul u16
 * tree tiles, so each frame composes only lo..edit_ab_from-1 inside the enclosing group and one
 * blend per ancestor up to the root. */
static void edit_split_start(CompCache *c, const Document *d, uint64_t gid, int lo, int hi, Rect area) {
	c->edit_level = cache_edit_level(c, area);
	c->edit_group = gid;
	c->edit_lo = lo;
	c->edit_hi = hi;
	c->edit_ab_from = compose_flat_from_in(d, gid, hi);
	c->edit_id = d->layers[lo]->id;
	c->edit_active = true;
	c->idx_edit_dirty = false;
	c->lowres = pc_calloc((size_t)c->tw * c->th, 1, MEM_CACHE);
	int split_tiles = c->tw * c->th * (c->edit_ab_from < d->nlayers ? 2 : 1);
	if (split_tiles > 192) split_tiles = 192;
	size_t tile_px_bytes = ((size_t)TILE_SIZE * TILE_SIZE * 4 * sizeof(uint16_t)) >> (2 * c->edit_level);
	tree_cache_reserve(&c->tree, split_tiles, tile_px_bytes);
	if (c->edit_level >= 2 && cphoto_env_opt_in("CPHOTO_LAYER_PYRAMID")) {
		for (int i = lo; i <= hi && i < d->nlayers; i++)
			surface_pyr_ensure((Surface *)&d->layers[i]->pixels);
	}
}

void cache_backdrop_begin(CompCache *c, const Document *d, int li) { cache_backdrop_begin_range(c, d, li, li); }

void cache_backdrop_begin_range(CompCache *c, const Document *d, int lo, int hi) {
	cache_backdrop_end(c);
	if (lo <= 0 || hi < lo || hi >= d->nlayers) return;
	int raw_lo = lo, raw_hi = hi;
	Rect area = cache_edit_area(d, lo, hi);
	uint64_t gid = d->layers[lo]->parent_id;
	bool same_group = true;
	for (int i = lo + 1; i <= hi; i++)
		if (d->layers[i]->parent_id != gid) { same_group = false; break; }
	if (!same_group) gid = 0;
	if (gid != 0) {
		int gp = doc_find_layer_by_id(d, gid);
		if (gp < 0) return;
		/* Inside a pass-through group, splitting at the root is safe if needed, or at gid if isolated. */
		const Layer *gl = d->layers[gp];
		bool has_fx = gl->fx && gl->fx->on && gl->opacity > 0.0f && gl->fx_stack && (gl->fx_stack->next + gl->fx_stack->nover > 0);
		if (gl->blend == BLEND_PASS_THROUGH && !has_fx) gid = 0;
	}
	if (gid == 0) {
		while (lo < d->nlayers && d->layers[lo]->parent_id != 0) lo++;
		if (lo >= d->nlayers || d->layers[lo]->clipped) return;
		int top = hi;
		for (int guard = 0; d->layers[top]->parent_id != 0 && guard < 32; guard++) {
			int p = doc_find_layer_by_id(d, d->layers[top]->parent_id);
			if (p < 0) return;
			top = p;
		}
		hi = top;
	} else {
		while (lo < d->nlayers && d->layers[lo]->parent_id != gid) lo++;
		if (lo >= d->nlayers || d->layers[lo]->clipped) return;
	}
	edit_split_start(c, d, gid, lo, hi, area);
	cache_edit_mark_groups(c, d, raw_lo, raw_hi);
}

void cache_backdrop_end(CompCache *c) {
	cache_async_wait(c);
	bool defer = cphoto_env_on("CPHOTO_TILED_DISPLAY") && c->bg_dirty && !rect_is_empty(c->view_rect);
	/* A tile the edit composed at its level already shows the final state there (a move commits
	 * offsets the composite already showed): keep it as a preview and let the background refine
	 * bring level 0, as for any zoomed-out edit. Marking it dirty recomposed every such tile on the
	 * UI thread at release, the same picture again: 1.1-1.5 s per release on 7900 layers. */
	bool keep = c->progressive && c->pending && c->dense_from == 0 && c->edit_level > 0 &&
		cphoto_env_on("CPHOTO_KEEP_EDIT_TILES");
	if (keep && c->edit_level > c->preview_level) { c->coarse_kept = true; c->coarse_kept_level = c->preview_level; }
	for (int i = 0; c->edit_active && i < c->tw * c->th; i++) {
		if (c->lowres && c->lowres[i]) {
			if (defer && rect_is_empty(rect_isect(tile_rect(i % c->tw, i / c->tw), c->view_rect)))
				c->bg_dirty[i] = 1;
			else if (keep && !c->dirty[i])
				c->pending[i] = (uint8_t)imax(c->pending[i], c->edit_level);
			else
				c->dirty[i] = 1;
		}
	}
	uint64_t eg = c->edit_group;
	xfree(c->lowres);
	c->lowres = NULL;
	c->edit_level = 0;
	c->edit_active = false;
	c->edit_group = 0;
	c->edit_id = 0;
	c->edit_lo = c->edit_hi = c->edit_ab_from = 0;
	c->edit_raw_lo = 1; c->edit_raw_hi = 0; c->edit_nanc = 0;
	if (eg != 0) tree_cache_inval_node_kind(&c->tree, eg, TREE_TILE_FULL);
	tree_cache_inval_kind(&c->tree, TREE_TILE_BELOW);
	tree_cache_inval_kind(&c->tree, TREE_TILE_ABOVE);
}

/* The document rect r at pyramid level L: the pixels whose samples (x << L, y << L) fall in it. */
static Rect rect_at_level(Rect r, int L) {
	int m = (1 << L) - 1;
	return rect_make(r.x0 >> L, r.y0 >> L, (r.x1 + m) >> L, (r.y1 + m) >> L);
}

/* r at level L, composed at level L - 1 and averaged 2x2 in premultiplied form, written back as
 * straight colour (what the caller expects from compose_list). */
static void compose_supersampled(const Document *d, Rect r, int L, float *out) {
	int w = rect_w(r), h = rect_h(r), w2 = w * 2, h2 = h * 2;
	Rect r2 = rect_make(r.x0 * 2, r.y0 * 2, r.x0 * 2 + w2, r.y0 * 2 + h2);
	size_t n2 = (size_t)w2 * h2;
	float *fine = scratch_get(21, n2 * 4);
	memset(fine, 0, n2 * 4 * sizeof(float));
	float *base_alpha = scratch_get(2, n2);
	PC_COUNT(C_PIXELS_COMPOSED, (int64_t)n2);
	t_shift = L - 1;
	compose_list(d, 0, first_layer(d, r2), r2, fine, NULL, NULL, base_alpha, 0);
	t_shift = 0;
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++) {
			float acc[4] = { 0, 0, 0, 0 };
			for (int k = 0; k < 4; k++) {
				const float *p = fine + ((size_t)(y * 2 + (k >> 1)) * w2 + (x * 2 + (k & 1))) * 4;
				float a = fclamp(p[3], 0, 1);
				acc[0] += fclamp(p[0], 0, 1) * a; acc[1] += fclamp(p[1], 0, 1) * a; acc[2] += fclamp(p[2], 0, 1) * a;
				acc[3] += a;
			}
			float *o = out + ((size_t)y * w + x) * 4, a = acc[3] * 0.25f;
			o[3] = a;
			for (int ch = 0; ch < 3; ch++) o[ch] = a > 0.0f ? acc[ch] * 0.25f / a : 0.0f;
		}
}

void cache_compose_level_tile(CompCache *c, const Document *d, int tx, int ty, int L, uint8_t *dst, int dst_stride) {
	int t = ty * c->tw + tx;
	Rect r = dst
		? rect_isect(tile_rect(tx, ty), rect_make(0, 0, c->lw[L], c->lh[L]))
		: rect_at_level(rect_isect(tile_rect(tx, ty), rect_make(0, 0, c->w, c->h)), L);
	int w = rect_w(r), h = rect_h(r);
	if (w <= 0 || h <= 0) return;
	PC_ZONE_BEGIN("compose.tile", CAT_WORKER);
	float *buf = compose_scratch((size_t)w * h * 4);
	/* outside a drag, a level > 0 is averaged from twice its resolution, not point-sampled (the
	 * dense levels of a giant document have no level 0 to be a mip of) */
	if (L > 0 && !c->edit_active && cphoto_env_on("CPHOTO_TILED_DISPLAY") && (c->dense_from > 0 || dst)) {
		compose_supersampled(d, r, L, buf);
	} else {
	uint64_t tmp_bits[256];
	const uint64_t *bits = cache_tile_bits(c, d, tx, ty, dst ? L : 0, tmp_bits, 256);
	t_shift = L;
	t_cache = dst ? NULL : c;
	t_tx = tx;
	t_ty = ty;
	int64_t n = (int64_t)w * h;
	memset(buf, 0, (size_t)n * 4 * sizeof(float));
	float *base_alpha = scratch_get(2, (size_t)n);
	PC_COUNT(C_PIXELS_COMPOSED, n);
	if (L == 0 && cphoto_env_opt_in("CPHOTO_GPU_COMPOSE")) compose_region_gpu(d, r, buf);
	else compose_range_bits(d, compose_first_layer_bits(d, r, bits, c->idx_words), d->nlayers, r, buf, base_alpha, bits, c->idx_words);
	t_cache = NULL;
	t_tx = t_ty = -1;
	t_shift = 0;
	}
	if (!dst && L > 0 && c->lowres) c->lowres[t] = 1;
	uint8_t *base = dst ? dst : c->lvl[L];
	int stride = dst ? dst_stride : c->lw[L];
	int ox = dst ? 0 : r.x0, oy = dst ? 0 : r.y0;
	compose_store_premul_rgba8(base, stride, ox, oy, w, h, buf);
	PC_COUNT(C_TILES_COMPOSED, 1);
	PC_ZONE_END();
}
