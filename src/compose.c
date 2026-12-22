#define PC_MEM_TAG MEM_SCRATCH
#include "compose.h"
#include "ops.h"
#include "ops_recipe.h"
#include "trace/trace.h"
#include <intrin.h>
/* Per-worker scratch (docs/RULES.md 4.3: no allocation per item in a parallel loop). Slot 0 is
 * handed to callers through compose_scratch for compose_region's output; slots 1-2 are
 * compose_region's own. Buffers grow and are kept. */
typedef struct { float *buf[28]; size_t cap[28]; } Scratch;
enum { NEST_MAX = 16 };
static Scratch g_scratch[NEST_MAX][PAR_MAX_THREADS];
static __declspec(thread) int t_nest; /* a compose inside another has scratch of its own */

static float *scratch_get(int slot, size_t nfloats) {
	Scratch *s = &g_scratch[t_nest][par_worker_index()];
	if (s->cap[slot] < nfloats) {
		xfree(s->buf[slot]);
		s->buf[slot] = pc_alloc(nfloats * sizeof(float), MEM_SCRATCH);
		s->cap[slot] = nfloats;
	}
	return s->buf[slot];
}

float *compose_scratch(size_t nfloats) { return scratch_get(0, nfloats); }
float *compose_scratch_slot(int slot, size_t nfloats) { return scratch_get(slot, nfloats); }

/* Composing at pyramid level t_shift (a drag preview, compose_tile): the rect r handed down is in
 * that level's pixels, and each one samples the document pixel at (x << t_shift, y << t_shift),
 * nearest, through the stepped reads. 0 everywhere else: every read is the plain region read. */
static __declspec(thread) int t_shift, t_tx = -1, t_ty = -1, t_band_x0, t_band_y0;
static __declspec(thread) CompCache *t_cache;
static __declspec(thread) bool t_in_split, t_in_chunk, t_in_run, t_band_ro;
/* composing what a BELOW or ABOVE split tile will hold: the group tiles met on the way are not kept
 * (that tile covers them; on 7900 layers they filled the 256 MB tree cache every frame and evicted
 * the BELOW tiles themselves: 3 hits in a 30-frame drag, each frame the whole stack again) */
static __declspec(thread) bool t_split_fill;
static __declspec(thread) bool t_in_refine;
static __declspec(thread) Interrupt t_interrupt;
static __declspec(thread) uint64_t t_kind_sub;
void compose_set_in_refine(bool on) { t_in_refine = on; }
void compose_set_interrupt(Interrupt it) { t_interrupt = it; }
void compose_set_band_ctx(CompCache *c, int tx, int ty, int shift, int band_y0, bool band_ro) { compose_set_subrect_ctx(c, tx, ty, shift, 0, band_y0, band_ro); }
void compose_set_subrect_ctx(CompCache *c, int tx, int ty, int shift, int x0, int y0, bool ro) { t_cache = c; t_tx = tx; t_ty = ty; t_shift = shift; t_band_x0 = x0; t_band_y0 = y0; t_band_ro = ro; }

int compose_shift(void) { return t_shift; }
bool compose_nest_room(void) { return t_nest + 1 < NEST_MAX; }
void compose_nest_begin(ComposeNest *s) {
	*s = (ComposeNest){ t_cache, t_tx, t_ty, t_band_x0, t_band_y0, t_in_split, t_in_chunk, t_in_run, t_band_ro, t_split_fill };
	t_nest++; compose_set_subrect_ctx(NULL, -1, -1, t_shift, 0, 0, false); t_in_split = t_in_chunk = t_in_run = t_split_fill = false;
}
void compose_nest_end(const ComposeNest *s) {
	t_nest--; compose_set_subrect_ctx(s->c, s->tx, s->ty, t_shift, s->x0, s->y0, s->ro);
	t_in_split = s->split; t_in_chunk = s->chunk; t_in_run = s->run; t_split_fill = s->fill;
}
void compose_alone_begin(ComposeAlone *s, bool exact) {
	s->shift = t_shift; s->refine = t_in_refine; s->it = t_interrupt; s->kind_sub = t_kind_sub;
	compose_nest_begin(&s->nest); compose_side_begin(&s->side, exact);
	t_shift = 0; t_in_refine = false; t_interrupt = INTERRUPT_NONE;
}
void compose_alone_end(const ComposeAlone *s) {
	compose_side_end(&s->side); compose_nest_end(&s->nest);
	t_shift = s->shift; t_in_refine = s->refine; t_interrupt = s->it; t_kind_sub = s->kind_sub;
}

static CounterId kind_tick_counter(LayerKind k) {
	static const CounterId map[] = {
		C_KIND_RASTER_TICKS, C_KIND_GROUP_TICKS, C_KIND_ADJ_TICKS,
		C_KIND_FILL_TICKS, C_KIND_TEXT_TICKS, C_KIND_SHAPE_TICKS, C_KIND_SMART_TICKS
	};
	return (unsigned)k < 7 ? map[k] : C_KIND_RASTER_TICKS;
}

/* The document rect r covers, in l's own pixel space. */
static Rect layer_rect(Rect r, const Layer *l) {
	int s = t_shift;
	return rect_make((r.x0 << s) - l->ox, (r.y0 << s) - l->oy, (r.x1 << s) - l->ox, (r.y1 << s) - l->oy);
}

/* lr from layer_rect, into rect_w(r) * rect_h(r) samples. */
static void read_rgba(const Surface *s, Rect lr, int w, int h, float *out) {
	if (!t_shift) surface_read_rgba_region(s, lr, out);
	else if (!CPHOTO_SW(CPHOTO_CPU_PYR) || !surface_pyr_read_step(s, lr.x0, lr.y0, w, h, 1 << t_shift, out)) surface_read_rgba_step(s, lr.x0, lr.y0, w, h, 1 << t_shift, out);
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
	if (layer_blend_if_is_default(l)) return;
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
	return l->recipe ? !rect_is_empty(rect_isect(layer_tile_bounds(l), r)) : surface_touches(&l->pixels, r);
}

static void blend_src(float *out, const float *src, int w, int h, Rect r, BlendMode mode, float opacity) {
	PC_COUNT(C_PIXELS_BLENDED, (int64_t)w * h);
	if (mode == BLEND_PASS_THROUGH) mode = BLEND_NORMAL;
	if (mode == BLEND_NORMAL) { compose_blend_normal_sse(out, src, w, h, opacity); return; } else if (compose_blend_simd(mode, out, src, w, h, opacity)) return;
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
	uint64_t ft0 = g_trace_on ? plat_ticks() : 0;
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
	if (ft0) PC_COUNT(C_KIND_FX_TICKS, (int64_t)(plat_ticks() - ft0));
}

static bool g_cover_skip = true; void compose_set_cover_skip(bool on) { g_cover_skip = on; }
static bool g_layer_subrect = true; void compose_set_layer_subrect(bool on) { g_layer_subrect = on; }
static bool g_fast_normal = true; void compose_set_fast_normal(bool on) { g_fast_normal = on; }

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
	PC_ZONE_BEGIN("compose.first_layer", CAT_CPU);
	int scanned = 0, res = 0;
	for (int li = prev_bit(bits, d->nlayers - 1); li > 0; li = prev_bit(bits, li - 1)) {
		scanned++;
		const Layer *l = d->layers[li];
		if (l->kind == LAYER_ADJUSTMENT || l->kind == LAYER_GROUP || l->parent_id != 0) continue;
		if (!layer_blend_if_is_default(l) || l->knockout != 0) continue;
		if (!l->visible || l->clipped || (l->has_mask && l->mask_enabled) || compose_gpu_tf_is_hidden(l->id)) continue;
		if (l->blend != BLEND_NORMAL && l->blend != BLEND_PASS_THROUGH) continue;
		if (l->opacity * l->fill_opacity < 1.0f) continue;
		if (l->kind == LAYER_FILL) {
			if (l->fill_kind == FILL_SOLID && l->fill_rgb[3] >= 1.0f) {
				PC_COUNT(C_LAYERS_COVERED, li); res = li; break;
			}
			continue;
		}
		layer_ensure_loaded(l);
		Rect lr = layer_rect(r, l);
		if (surface_step_opaque(&l->pixels, lr, 1 << t_shift)) {
			PC_COUNT(C_LAYERS_COVERED, li);
			res = li;
			break;
		}
	}
	PC_ZONE_NOTE("scanned %d, first %d", scanned, res);
	PC_ZONE_END();
	return res;
}

static int first_layer(const Document *d, Rect r) { return compose_first_layer_bits(d, r, NULL, 0); }

static void compose_list(const Document *d, uint64_t parent_id, int start_li, Rect r,
	float *out, const float *knock_shallow, const float *knock_deep, float *base_alpha, int depth);

/* Whether the next layer above l (at index li) in its own list is clipped onto it. */
static bool next_sibling_clipped(const Document *d, int li, uint64_t parent_id) {
	for (int i = li + 1; i < d->nlayers; i++)
		if (d->layers[i]->parent_id == parent_id) return d->layers[i]->clipped;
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
	if (l->xf.active && CPHOTO_SW(CPHOTO_LIVE_XF) &&
		compose_group_xf_cpu(d, l, r, out, knock_shallow, knock_deep, masked, cov, clipped, base_alpha, base_loaded)) return;
	bool has_fx = l->fx && l->fx->on && l->opacity > 0.0f && l->fx_stack && (l->fx_stack->next + l->fx_stack->nover > 0);
	bool pass = (l->blend == BLEND_PASS_THROUGH) && !has_fx;
	bool base_needed = !l->clipped && depth < 9 && next_sibling_clipped(d, li, l->parent_id);
	if (pass && l->opacity >= 1.0f && l->fill_opacity >= 1.0f && !masked && !clipped &&
		layer_blend_if_is_default(l) && l->knockout == 0) {
		uint64_t pfp = 0; float *pg = (depth < 9 && t_tx >= 0 && t_band_x0 == 0 && t_band_y0 == 0 && CPHOTO_SW(CPHOTO_GRAPH)) ? scratch_get(4 + depth * 2, n * 4) : NULL;
		if (pg && compose_graph_cpu_group_get(d, l, t_tx, t_ty, t_shift, w, h, pg, &pfp)) { compose_source_finish_buf(l, w, h, r, out, pg, knock_shallow, knock_deep, false, cov, false, base_alpha, base_loaded, 1.0f, NULL); return; }
		if (pg && pfp) { memset(pg, 0, n * 4 * sizeof(float)); compose_list(d, l->id, 0, r, pg, out, knock_deep, scratch_get(4 + depth * 2 + 1, n), depth + 1); if (!t_band_ro && !interrupt_cancelled(t_interrupt)) compose_graph_cpu_group_put(d, l, t_tx, t_ty, t_shift, w, h, pfp, pg); compose_source_finish_buf(l, w, h, r, out, pg, knock_shallow, knock_deep, false, cov, false, base_alpha, base_loaded, 1.0f, NULL); return; }
		float *child_base = (depth < 9) ? scratch_get(4 + depth * 2 + 1, n) : base_alpha;
		compose_list(d, l->id, 0, r, out, knock_shallow, knock_deep, child_base, depth + 1);
		if (base_needed) pass_group_base(d, l, r, false, cov, base_alpha, base_loaded, depth);
		return;
	}
	if (depth >= 9) return;
	float *grp = scratch_get(4 + depth * 2, n * 4), *child_base = scratch_get(4 + depth * 2 + 1, n);
	bool can_tree = !pass && t_cache && t_tx >= 0 && l->knockout == 0 && !CPHOTO_SW(CPHOTO_GRAPH) && (!t_cache->edit_active || (!group_is_ancestor(d, l->id, t_cache->edit_group) && !edit_touches_group(t_cache, l, li)));
	uint64_t gfp = 0; TreeTile *cached = (!pass && t_tx >= 0 && t_band_x0 == 0 && t_band_y0 == 0 && compose_graph_cpu_group_get(d, l, t_tx, t_ty, t_shift, w, h, grp, &gfp)) ? (TreeTile *)(uintptr_t)1 : (can_tree ? tree_cache_get(&t_cache->tree, l->id, t_tx, t_ty, t_shift, TREE_TILE_FULL) : NULL);
	if (cached == (TreeTile *)(uintptr_t)1) { /* served from lazy per-group CPU projection cache */ }
	else if (cached && t_band_x0 + w <= cached->w && t_band_y0 + h <= cached->h) { tree_unpack_subrect(grp, cached, t_band_x0, t_band_y0, w, h); tree_tile_release(cached); }
	else {
		if (cached) tree_tile_release(cached);
		if (pass) memcpy(grp, out, n * 4 * sizeof(float)); else memset(grp, 0, n * 4 * sizeof(float));
		uint64_t gt0 = plat_ticks();
		compose_list(d, l->id, 0, r, grp, pass ? knock_shallow : out, knock_deep, child_base, depth + 1);
		if (gfp && !t_band_ro && !interrupt_cancelled(t_interrupt)) compose_graph_cpu_group_put(d, l, t_tx, t_ty, t_shift, w, h, gfp, grp);
		if (can_tree && !t_split_fill && !t_band_ro && !interrupt_cancelled(t_interrupt)) tree_cache_put_cost(&t_cache->tree, l->id, t_tx, t_ty, t_shift, TREE_TILE_FULL, w, h, grp, (uint32_t)imax(1, (int)(trace_ticks_ms(plat_ticks() - gt0) * 1000.0)), 1);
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
	if (has_fx) compose_group_apply_fx(l, r, w, h, t_shift, out, grp, knock_shallow, knock_deep, masked, cov, clipped, base_alpha, base_loaded);
	else compose_source_finish_buf(l, w, h, r, out, grp, knock_shallow, knock_deep, masked, cov, clipped, base_alpha, base_loaded, l->opacity * l->fill_opacity, NULL);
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
	if (l->knockout != 0)
		apply_knockout(out, l->knockout == 1 ? knock_shallow : knock_deep, src, n, l->opacity);
	if (opacity > 0.0f) {
		apply_blend_if(l, out, src, n);
		blend_src(out, src, w, h, r, l->blend, opacity);
	}
}

/* fill_layer_at / compose_fill_layer live in compose_async.c */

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
	bool grp_fill = l->blend_interior && fill < 1.0f;
	if (l->xf.active && CPHOTO_SW(CPHOTO_LIVE_XF)) compose_sample_xf_rgba(l, r, t_shift, src); else if (l->recipe) ops_recipe_read_rgba(l->recipe, lr, w, h, t_shift, src); else read_rgba(&l->pixels, lr, w, h, src);
	for (size_t i = 0; i < n; i++) {
		shape[i] = src[i * 4 + 3];
		src[i * 4 + 3] = shape[i] > 0.5f / 255.0f ? (grp_fill ? 1.0f : fill) : 0.0f;
	}
	const FxStack *st = l->fx_stack;
	uint64_t ft0 = g_trace_on ? plat_ticks() : 0;
	if (grp_fill) {
		compose_fx_iso_pass(st, lr, w, h, r, src, pl, shape, true, true);
		for (size_t i = 0; i < n; i++) src[i * 4 + 3] *= fill;
		compose_fx_iso_pass(st, lr, w, h, r, src, pl, shape, false, true);
	} else {
		compose_fx_iso_pass(st, lr, w, h, r, src, pl, shape, false, false);
	}
	if (ft0) PC_COUNT(C_KIND_FX_TICKS, (int64_t)(plat_ticks() - ft0));
	for (size_t i = 0; i < n; i++) src[i * 4 + 3] *= fminf(shape[i], 1.0f);
	compose_source_finish(l, w, h, r, out, src, knock_shallow, knock_deep, masked, cov, clipped, base_alpha, base_loaded,
		l->opacity, shape);
	for (int k = 0; k < st->nover; k++) /* Emboss shades the composited layer, inside and out */
		if (st->over[k].shades_composite)
			compose_fx_planes(&st->over[k], 1, lr, r, w, h, l->opacity, clipped, base_alpha, false, masked ? cov : NULL, pl, out);
}

static Rect project_to_r(Rect lb, const Layer *l, int shift) {
	if (rect_is_empty(lb)) return rect_make(0, 0, 0, 0);
	int dx0 = lb.x0 + l->ox, dy0 = lb.y0 + l->oy;
	int dx1 = lb.x1 + l->ox, dy1 = lb.y1 + l->oy;
	if (!shift) return rect_make(dx0, dy0, dx1, dy1);
	return rect_make(dx0 >> shift, dy0 >> shift, ((dx1 - 1) >> shift) + 1, ((dy1 - 1) >> shift) + 1);
}

static Rect layer_subrect(const Layer *l, Rect r, Rect lr, bool masked) {
	Rect sr = r;
	if (l->kind != LAYER_FILL) {
		sr = rect_isect(sr, (l->xf.active && CPHOTO_SW(CPHOTO_LIVE_XF)) ? rect_make(l->xf.dst_bb.x0 >> t_shift, l->xf.dst_bb.y0 >> t_shift, (l->xf.dst_bb.x1 + (1 << t_shift) - 1) >> t_shift, (l->xf.dst_bb.y1 + (1 << t_shift) - 1) >> t_shift) : l->recipe ? project_to_r(rect_isect(layer_tile_bounds(l), lr), l, t_shift) : project_to_r(surface_step_nonzero_bounds(&l->pixels, lr, 1 << t_shift), l, t_shift));
		if (rect_is_empty(sr)) return sr;
	}
	if (masked) sr = rect_isect(sr, project_to_r(surface_step_nonzero_bounds(&l->mask, lr, 1 << t_shift), l, t_shift));
	return sr;
}

static void compose_raster_subrect(const Layer *l, const Document *d, Rect sr, Rect r, float *out,
	bool masked, bool clipped, float *base_alpha, bool *base_loaded, float *src) {
	int w = rect_w(r), h = rect_h(r), sw = rect_w(sr), sh = rect_h(sr), ox = sr.x0 - r.x0, oy = sr.y0 - r.y0;
	size_t n = (size_t)w * h, sn = (size_t)sw * sh;
	Rect sub_lr = layer_rect(sr, l);
	float *sub_cov = masked ? scratch_get(24, sn) : NULL;
	if (masked) { read_mask(&l->mask, sub_lr, sw, sh, sub_cov); PC_COUNT(C_MASKED_PIXELS, (int64_t)sn); }
	if (l->kind == LAYER_FILL) compose_fill_layer_step(l, d, sr.x0, sr.y0, sw, sh, 1 << t_shift, src);
	else if (l->xf.active && CPHOTO_SW(CPHOTO_LIVE_XF)) compose_sample_xf_rgba(l, sr, t_shift, src); else if (l->recipe) ops_recipe_read_rgba(l->recipe, sub_lr, sw, sh, t_shift, src); else read_rgba(&l->pixels, sub_lr, sw, sh, src);
	bool full_w = (ox == 0 && sw == w);
	if (!full_w && layer_blend_if_is_default(l) &&
		(l->blend == BLEND_NORMAL || l->blend == BLEND_PASS_THROUGH || (compose_simd_blend_enabled() && compose_blend_simd_supported(l->blend)))) {
		if (masked) for (size_t i = 0; i < sn; i++) src[i * 4 + 3] *= sub_cov[i];
		if (clipped) for (int y = 0; y < sh; y++) for (int x = 0; x < sw; x++) src[((size_t)y * sw + x) * 4 + 3] *= base_alpha[(size_t)(oy + y) * w + ox + x];
		compose_blend_subrect_inplace(l->blend, out, w, ox, oy, src, sw, sh, l->opacity * l->fill_opacity);
		if (!l->clipped) { memset(base_alpha, 0, n * sizeof(float)); for (int y = 0; y < sh; y++) for (int x = 0; x < sw; x++) base_alpha[(size_t)(oy + y) * w + ox + x] = src[((size_t)y * sw + x) * 4 + 3]; *base_loaded = true; }
		return;
	}
	float *sub_out = scratch_get(22, sn * 4), *sub_base = scratch_get(23, sn);
	float *dst_sub = full_w ? (out + (size_t)oy * w * 4) : sub_out;
	if (!full_w) { PC_COUNT(C_SUBRECT_COPY_BYTES, (int64_t)sn * 4 * sizeof(float) * 2); for (int y = 0; y < sh; y++) memcpy(sub_out + (size_t)y * sw * 4, out + ((size_t)(oy + y) * w + ox) * 4, (size_t)sw * 4 * sizeof(float)); }
	if (clipped) for (int y = 0; y < sh; y++) memcpy(sub_base + (size_t)y * sw, base_alpha + (size_t)(oy + y) * w + ox, (size_t)sw * sizeof(float));
	bool sb_loaded = clipped;
	compose_source_finish(l, sw, sh, sr, dst_sub, src, NULL, NULL, masked, sub_cov, clipped, sub_base, &sb_loaded, l->opacity * l->fill_opacity, NULL);
	if (!full_w) for (int y = 0; y < sh; y++) memcpy(out + ((size_t)(oy + y) * w + ox) * 4, sub_out + (size_t)y * sw * 4, (size_t)sw * 4 * sizeof(float));
	if (!l->clipped) { memset(base_alpha, 0, n * sizeof(float)); for (int y = 0; y < sh; y++) memcpy(base_alpha + (size_t)(oy + y) * w + ox, sub_base + (size_t)y * sw, (size_t)sw * sizeof(float)); *base_loaded = true; }
}

/* compose_fast_normal_tiles lives in compose_async.c */

static void compose_raster_layer(const Layer *l, int li, const Document *d, Rect lr, Rect r, float *out,
	const float *knock_shallow, const float *knock_deep, bool masked, float *cov, bool cov_ready,
	bool clipped, float *base_alpha, bool *base_loaded) {
	int w = rect_w(r), h = rect_h(r);
	size_t n = (size_t)w * h;
	float *src = scratch_get(1, n * 4);
	bool mask_fx = l->mask_hides_fx;
	bool has_fx = l->fx && l->fx->on && l->opacity > 0.0f && l->fx_stack && (l->fx_stack->next > 0 || l->fx_stack->nover > 0);
	bool use_sub = !has_fx && l->knockout == 0 && g_layer_subrect;
	Rect sr = use_sub ? layer_subrect(l, r, lr, masked) : r;
	if (use_sub && rect_is_empty(sr)) {
		if (!l->clipped) { memset(base_alpha, 0, n * sizeof(float)); *base_loaded = true; }
		return;
	}
	if (!has_fx && !t_shift && d->depth == SAMPLE_U8 && l->knockout == 0 && !clipped && !l->clipped && !l->xf.active && !l->recipe &&
		l->kind != LAYER_FILL && (l->blend == BLEND_NORMAL || l->blend == BLEND_PASS_THROUGH) &&
		l->pixels.fmt.mode == MODE_RGB && l->pixels.fmt.sample == SAMPLE_U8 && l->pixels.fmt.alpha && l->pixels.def[3] <= 0.0f &&
		(!masked || (l->mask.fmt.mode == MODE_GRAYSCALE && l->mask.fmt.sample == SAMPLE_U8 && !l->mask.fmt.alpha)) &&
		layer_blend_if_is_default(l) && g_fast_normal && !next_sibling_clipped(d, li, l->parent_id)) {
		compose_fast_normal_tiles(l, sr, r, out, masked);
		return;
	}
	if (use_sub && (rect_w(sr) < w || rect_h(sr) < h)) {
		compose_raster_subrect(l, d, sr, r, out, masked, clipped, base_alpha, base_loaded, src);
		return;
	}
	if (masked && !cov_ready) { read_mask(&l->mask, lr, w, h, cov); PC_COUNT(C_MASKED_PIXELS, (int64_t)n); }
	if (has_fx && l->fx_stack->next > 0)
		compose_fx_planes(l->fx_stack->ext, l->fx_stack->next, lr, r, w, h, l->opacity, clipped, base_alpha, mask_fx, masked ? cov : NULL, src, out);
	if (l->kind == LAYER_FILL) {
		compose_fill_layer_step(l, d, r.x0, r.y0, w, h, 1 << t_shift, src);
		compose_source_finish(l, w, h, r, out, src, knock_shallow, knock_deep, masked, cov, clipped, base_alpha, base_loaded,
			l->opacity * l->fill_opacity, NULL);
	} else if (!layer_touches(l, lr)) {
		if (!l->clipped) { memset(base_alpha, 0, n * sizeof(float)); *base_loaded = true; }
	} else if (has_fx && compose_fx_use_isolated(l)) {
		compose_isolated(l, lr, r, out, knock_shallow, knock_deep, masked, cov, clipped, base_alpha, base_loaded, src);
		return; /* the interior planes are in it */
	} else {
		if (l->xf.active && CPHOTO_SW(CPHOTO_LIVE_XF)) compose_sample_xf_rgba(l, r, t_shift, src); else if (l->recipe) ops_recipe_read_rgba(l->recipe, lr, w, h, t_shift, src); else read_rgba(&l->pixels, lr, w, h, src);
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
	float *out, const float *knock_shallow, const float *knock_deep, float *base_alpha, int depth, const uint64_t *bits);

static bool compose_apply_run(const Document *d, const CompRun *run, Rect r, int w, int h, float *out, float *base_alpha, const uint64_t *bits) {
	if (!run || (t_cache->edit_active && !t_split_fill && run->lo <= t_cache->edit_hi && run->hi > t_cache->edit_lo)) return false;
	TreeTile *rt = tree_cache_get(&t_cache->tree, run->node_id, t_tx, t_ty, t_shift, TREE_TILE_RUN);
	if (rt && t_band_x0 + w <= rt->w && t_band_y0 + h <= rt->h) {
		compose_u16_over_f32_straight(out, rt->px, rt->w, t_band_x0, t_band_y0, w, h);
		tree_tile_release(rt);
		return true;
	}
	if (rt) tree_tile_release(rt);
	float *rbuf = scratch_get(21, (size_t)w * h * 4);
	memset(rbuf, 0, (size_t)w * h * 4 * sizeof(float));
	uint64_t rt0 = plat_ticks(); t_in_run = true;
	compose_range_impl(d, 0, run->lo, run->hi, r, rbuf, NULL, NULL, base_alpha, 0, bits);
	t_in_run = false;
	if (!t_band_ro && !interrupt_cancelled(t_interrupt)) tree_cache_put_cost(&t_cache->tree, run->node_id, t_tx, t_ty, t_shift, TREE_TILE_RUN, w, h, rbuf, (uint32_t)imax(1, (int)(trace_ticks_ms(plat_ticks() - rt0) * 1000.0)), (uint32_t)(run->hi - run->lo));
	blend_src(out, rbuf, w, h, r, BLEND_NORMAL, 1.0f);
	return true;
}

static void compose_range_impl(const Document *d, uint64_t parent_id, int start_li, int end_li, Rect r,
	float *out, const float *knock_shallow, const float *knock_deep, float *base_alpha, int depth, const uint64_t *bits) {
	int w = rect_w(r), h = rect_h(r); size_t n = (size_t)w * h;
	float *cov = scratch_get(3, n);
	bool base_visible = false, base_loaded = false, base_zero = false;
	int quantum = d->depth == SAMPLE_U16 ? 65535 : d->depth == SAMPLE_F32 ? 0 : 255;
	const uint64_t *use_bits = (parent_id == 0) ? bits : NULL;
	if (depth == 0) compose_kids_ensure(d);

	if (!t_in_split && t_cache && t_cache->edit_active && parent_id == t_cache->edit_group &&
		t_tx >= 0 && start_li < t_cache->edit_lo && !d->layers[t_cache->edit_lo]->clipped) {
		int lo = t_cache->edit_lo;
		int ab = (t_cache->edit_ab_from > t_cache->edit_hi && t_cache->edit_ab_from < end_li) ? t_cache->edit_ab_from : end_li;
		if (t_cache->lowres) t_cache->lowres[t_ty * t_cache->tw + t_tx] = 1;
		t_in_split = true;
		TreeTile *bt = tree_cache_get(&t_cache->tree, parent_id, t_tx, t_ty, t_shift, TREE_TILE_BELOW);
		if (bt && t_band_x0 + w <= bt->w && t_band_y0 + h <= bt->h) {
			tree_unpack_subrect(out, bt, t_band_x0, t_band_y0, w, h);
			tree_tile_release(bt);
		} else {
			if (bt) tree_tile_release(bt);
			uint64_t bt0 = plat_ticks(); t_split_fill = true;
			compose_range_impl(d, parent_id, start_li, lo, r, out, knock_shallow, knock_deep, base_alpha, depth, bits);
			t_split_fill = false;
			if (!t_band_ro && !interrupt_cancelled(t_interrupt)) tree_cache_put_cost(&t_cache->tree, parent_id, t_tx, t_ty, t_shift, TREE_TILE_BELOW, w, h, out, (uint32_t)imax(1, (int)(trace_ticks_ms(plat_ticks() - bt0) * 1000.0)), (uint32_t)(lo - start_li));
		}
		if (lo < ab)
			compose_range_impl(d, parent_id, lo, ab, r, out, knock_shallow, knock_deep, base_alpha, depth, bits);
		if (ab < end_li) {
			TreeTile *at = tree_cache_get(&t_cache->tree, parent_id, t_tx, t_ty, t_shift, TREE_TILE_ABOVE);
			if (at && t_band_x0 + w <= at->w && t_band_y0 + h <= at->h) {
				compose_u16_over_f32_straight(out, at->px, at->w, t_band_x0, t_band_y0, w, h);
				tree_tile_release(at);
			} else {
				if (at) tree_tile_release(at);
				float *abuf = scratch_get(20, n * 4);
				memset(abuf, 0, n * 4 * sizeof(float));
				uint64_t at0 = plat_ticks(); t_split_fill = true;
				compose_range_impl(d, parent_id, ab, end_li, r, abuf, NULL, NULL, base_alpha, depth, bits);
				t_split_fill = false;
				if (!t_band_ro && !interrupt_cancelled(t_interrupt)) tree_cache_put_cost(&t_cache->tree, parent_id, t_tx, t_ty, t_shift, TREE_TILE_ABOVE, w, h, abuf, (uint32_t)imax(1, (int)(trace_ticks_ms(plat_ticks() - at0) * 1000.0)), (uint32_t)(end_li - ab));
				blend_src(out, abuf, w, h, r, BLEND_NORMAL, 1.0f);
			}
		}
		t_in_split = false;
		return;
	}
	if (!t_in_chunk && parent_id == 0 && start_li == 0 && t_cache && t_cache->nchunks > 0 && t_tx >= 0 && (!t_cache->edit_active || t_split_fill)) {
		PC_ZONE_BEGIN("compose.chunk", CAT_CPU);
		int cur = 0, start_k = 0, used_cp = -1;
		bool had_cand = false;
		for (int k = t_cache->nchunks - 1; k >= 0; k--) {
			if (t_cache->chunks[k].hi > end_li) continue;
			had_cand = true;
			TreeTile *ct = tree_cache_get(&t_cache->tree, t_cache->chunks[k].node_id, t_tx, t_ty, t_shift, TREE_TILE_CHUNK);
			if (ct && t_band_x0 + w <= ct->w && t_band_y0 + h <= ct->h) {
				tree_unpack_subrect(out, ct, t_band_x0, t_band_y0, w, h);
				tree_tile_release(ct);
				cur = t_cache->chunks[k].hi;
				start_k = k + 1;
				used_cp = cur;
				PC_COUNT(C_CHUNK_HIT, 1);
				break;
			}
			if (ct) tree_tile_release(ct);
		}
		if (had_cand && used_cp < 0) PC_COUNT(C_CHUNK_MISS, 1);
		int after_cp = end_li - cur;
		t_in_chunk = true;
		uint64_t ct0 = plat_ticks();
		for (int k = start_k; k < t_cache->nchunks && t_cache->chunks[k].hi <= end_li; k++) {
			int cp = t_cache->chunks[k].hi;
			if (cp > cur) { compose_range_impl(d, 0, cur, cp, r, out, NULL, NULL, base_alpha, 0, bits); cur = cp; }
			if (!t_band_ro && !interrupt_cancelled(t_interrupt)) {
				tree_cache_put_cost(&t_cache->tree, t_cache->chunks[k].node_id, t_tx, t_ty, t_shift, TREE_TILE_CHUNK, w, h, out, (uint32_t)imax(1, (int)(trace_ticks_ms(plat_ticks() - ct0) * 1000.0)), (uint32_t)cp);
				PC_COUNT(C_CHUNK_PUT, 1);
			}
		}
		if (cur < end_li) compose_range_impl(d, 0, cur, end_li, r, out, NULL, NULL, base_alpha, 0, bits);
		t_in_chunk = false;
		PC_ZONE_NOTE("cp %d, layers %d", used_cp, after_cp);
		PC_ZONE_END();
		return;
	}
	const int *kl = NULL; int k0 = 0, k1 = 0, ki = 0; const DocKidTree *kk = NULL; bool use_kids = !use_bits && compose_kids_ref(d, parent_id, &kk, &kl, &k0, &k1);
	if (use_kids) { ki = k0; while (ki < k1 && kl[ki] < start_li) ki++; }
	for (int li = use_kids ? (ki < k1 ? kl[ki] : end_li) : next_bit(use_bits, start_li, end_li);
	     li < end_li;
	     li = use_kids ? (++ki < k1 ? kl[ki] : end_li) : next_bit(use_bits, li + 1, end_li)) {
		if ((li & 63) == 0 && interrupt_cancelled(t_interrupt)) { compose_kids_unref(kk); return; }
		const Layer *l = d->layers[li];
		if (!use_kids && l->parent_id != parent_id) continue;
		bool vis = l->visible && !compose_gpu_tf_is_hidden(l->id);
		if (!l->clipped) { base_visible = vis; base_loaded = false; base_zero = false; }
		if (!vis || (l->clipped && !base_visible)) continue;
		if (parent_id == 0 && t_cache && t_cache->nruns > 0 && t_tx >= 0 && !t_in_run && !l->clipped) {
			const CompRun *run = cache_find_run(t_cache, li, start_li, end_li);
			if (run && compose_apply_run(d, run, r, w, h, out, base_alpha, bits)) { li = run->hi - 1; if (use_kids) while (ki + 1 < k1 && kl[ki + 1] < run->hi) ki++; base_visible = true; base_loaded = false; base_zero = false; continue; }
		}
		if (!t_shift && !l->clipped) {
			int batch_end = compose_try_batch_run(d, parent_id, li, end_li, r, out, t_in_refine);
			if (batch_end >= li) { li = batch_end; if (use_kids) while (ki + 1 < k1 && kl[ki + 1] <= batch_end) ki++; base_visible = true; base_loaded = false; base_zero = false; continue; }
		}
		PC_COUNT(C_LAYER_TILE_VISITS, 1);
		if (t_in_refine) PC_COUNT(C_REFINE_LAYERS, 1);
		uint64_t kt0 = g_trace_on ? plat_ticks() : 0;
		layer_ensure_loaded(l);
		Rect lr = layer_rect(r, l);
		if (l->kind == LAYER_RASTER && !layer_has_fx(l) && ((l->clipped && base_zero) || !layer_touches(l, lr))) { if (!l->clipped) { base_zero = true; base_loaded = false; } continue; }
		if (l->kind == LAYER_GROUP && !layer_has_fx(l) && !(l->xf.active && CPHOTO_SW(CPHOTO_LIVE_XF)) && ((l->clipped && base_zero) || !compose_group_touches(d, li, r, t_shift))) { if (!l->clipped) { base_zero = true; base_loaded = false; } continue; }
		if (l->kind == LAYER_ADJUSTMENT && l->clipped && base_zero) continue;
		if (l->clipped && base_zero) {
			memset(base_alpha, 0, n * sizeof(float));
			base_loaded = true;
			base_zero = false;
		}
		bool masked = l->has_mask && l->mask_enabled;
		bool cov_ready = false;
		if (masked && (l->kind == LAYER_ADJUSTMENT || l->kind == LAYER_GROUP || layer_has_fx(l))) {
			read_mask(&l->mask, lr, w, h, cov);
			PC_COUNT(C_MASKED_PIXELS, (int64_t)n);
			cov_ready = true;
		}
		if (l->kind == LAYER_ADJUSTMENT) {
			if (masked && g_layer_subrect &&
				rect_is_empty(surface_step_nonzero_bounds(&l->mask, lr, 1 << t_shift))) {
				if (kt0) PC_COUNT(C_KIND_ADJ_TICKS, (int64_t)(plat_ticks() - kt0));
				continue;
			}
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
			PC_COUNT(C_PIXELS_BLENDED, (int64_t)n);
			bool look = compose_look_is_spatial(l);
			if (l->blend == BLEND_NORMAL || l->blend == BLEND_PASS_THROUGH) {
				if (look) compose_look_layer(d, parent_id, li, r, out, opacity, cover);
				else adjust_apply(out, (int)n, &l->adjust, opacity, cover, quantum);
			} else {
				float *adj = scratch_get(1, n * 4);
				memcpy(adj, out, n * 4 * sizeof(float));
				if (look) compose_look_layer(d, parent_id, li, r, adj, 1.0f, NULL);
				else adjust_apply(adj, (int)n, &l->adjust, 1.0f, NULL, quantum);
				for (size_t i = 0; i < n; i++) {
					float a = opacity * (cover ? cover[i] : 1.0f);
					if (a > 0.0f) {
						adj[i * 4 + 3] = 1.0f;
						composite_atop(l->blend, out + i * 4, adj + i * 4, a, out + i * 4);
					}
				}
			}
			if (kt0) { uint64_t dt = plat_ticks() - kt0; PC_COUNT(C_KIND_ADJ_TICKS, (int64_t)dt); t_kind_sub += dt; }
			continue;
		}
		if (l->kind == LAYER_GROUP) {
			uint64_t sub0 = t_kind_sub;
			compose_group_layer(d, l, li, r, out, knock_shallow, knock_deep, masked, cov, l->clipped && base_loaded, base_alpha, &base_loaded, depth);
			if (kt0) { uint64_t dt = plat_ticks() - kt0, ch = t_kind_sub - sub0; PC_COUNT(C_KIND_GROUP_TICKS, (int64_t)(dt > ch ? dt - ch : 0)); t_kind_sub = sub0 + dt; }
			continue;
		}
		compose_raster_layer(l, li, d, lr, r, out, knock_shallow, knock_deep, masked, cov, cov_ready, l->clipped && base_loaded, base_alpha, &base_loaded);
		if (kt0) { uint64_t dt = plat_ticks() - kt0; PC_COUNT(kind_tick_counter(l->kind), (int64_t)dt); t_kind_sub += dt; }
	}
	compose_kids_unref(kk);
}

static void compose_range(const Document *d, uint64_t parent_id, int start_li, int end_li, Rect r, float *out, const float *ks, const float *kd, float *ba, int depth) { compose_range_impl(d, parent_id, start_li, end_li, r, out, ks, kd, ba, depth, NULL); }
void compose_children(const Document *d, uint64_t pid, int lo, int hi, Rect r, float *out, float *ba) { compose_range(d, pid, lo, hi, r, out, NULL, NULL, ba, 0); }
void compose_range_bits(const Document *d, int lo, int hi, Rect r, float *out, float *ba, const uint64_t *bits, int words) { (void)words; compose_range_impl(d, 0, lo, hi, r, out, NULL, NULL, ba, 0, bits); }
static void compose_list(const Document *d, uint64_t pid, int lo, Rect r, float *out, const float *ks, const float *kd, float *ba, int depth) { compose_range(d, pid, lo, d->nlayers, r, out, ks, kd, ba, depth); }

void compose_region_bits(const Document *d, Rect r, float *out, const uint64_t *bits, int words) {
	if (compose_try_uniform_fill(d, r, t_shift, bits, words, out)) return;
	size_t n = (size_t)rect_w(r) * (size_t)rect_h(r);
	memset(out, 0, n * 4 * sizeof(float));
	float *base_alpha = scratch_get(2, n);
	PC_COUNT(C_PIXELS_COMPOSED, (int64_t)n);
	compose_range_bits(d, compose_first_layer_bits(d, r, bits, words), d->nlayers, r, out, base_alpha, bits, words);
}

void compose_region(const Document *d, Rect r, float *out) { compose_region_bits(d, r, out, NULL, 0); }

static Rect rect_at_level(Rect r, int L) { int m = (1 << L) - 1; return rect_make(r.x0 >> L, r.y0 >> L, (r.x1 + m) >> L, (r.y1 + m) >> L); }

static void compose_supersampled(const Document *d, Rect r, int L, float *out) {
	int w = rect_w(r), h = rect_h(r), w2 = w * 2, h2 = h * 2;
	Rect r2 = rect_make(r.x0 * 2, r.y0 * 2, r.x0 * 2 + w2, r.y0 * 2 + h2);
	size_t n2 = (size_t)w2 * h2;
	float *fine = scratch_get(21, n2 * 4), *base_alpha = scratch_get(2, n2);
	memset(fine, 0, n2 * 4 * sizeof(float)); PC_COUNT(C_PIXELS_COMPOSED, (int64_t)n2);
	t_shift = L - 1; compose_list(d, 0, first_layer(d, r2), r2, fine, NULL, NULL, base_alpha, 0); t_shift = 0;
	for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
		float acc[4] = { 0, 0, 0, 0 };
		for (int k = 0; k < 4; k++) {
			const float *p = fine + ((size_t)(y * 2 + (k >> 1)) * w2 + (x * 2 + (k & 1))) * 4;
			float a = fclamp(p[3], 0, 1);
			acc[0] += fclamp(p[0], 0, 1) * a; acc[1] += fclamp(p[1], 0, 1) * a; acc[2] += fclamp(p[2], 0, 1) * a; acc[3] += a;
		}
		float *o = out + ((size_t)y * w + x) * 4, a = acc[3] * 0.25f;
		o[3] = a; for (int ch = 0; ch < 3; ch++) o[ch] = a > 0.0f ? acc[ch] * 0.25f / a : 0.0f;
	}
}

void cache_compose_level_tile(CompCache *c, const Document *d, int tx, int ty, int L, uint8_t *dst, int dst_stride) {
	int t = ty * c->tw + tx;
	Rect r = dst ? rect_isect(tile_rect(tx, ty), rect_make(0, 0, c->lw[L], c->lh[L]))
		: rect_at_level(rect_isect(tile_rect(tx, ty), rect_make(0, 0, c->w, c->h)), L);
	int w = rect_w(r), h = rect_h(r);
	if (w <= 0 || h <= 0) return;
	PC_ZONE_BEGIN("compose.tile", CAT_WORKER);
	uint8_t *ob = dst ? dst : c->lvl[L];
	int os = dst ? dst_stride : c->lw[L], ox = dst ? 0 : r.x0, oy = dst ? 0 : r.y0;
	if (L > 0 && !c->edit_active && (c->dense_from > 0 || dst)) {
		float *buf = compose_scratch((size_t)w * h * 4);
		compose_supersampled(d, r, L, buf);
		if (!dst && c->lowres) c->lowres[t] = 1;
		compose_store_premul_rgba8(ob, os, ox, oy, w, h, buf);
		PC_COUNT(C_TILES_COMPOSED, 1); PC_ZONE_END(); return;
	}
	uint64_t tmp_bits[256];
	const uint64_t *bits = cache_tile_bits(c, d, tx, ty, dst ? L : 0, tmp_bits, 256);
	if (L == 0 && !c->edit_active && !CPHOTO_SW(CPHOTO_GPU_COMPOSE) && compose_try_direct_rgba8_tile(d, r, bits, c->idx_words, ob, os, ox, oy)) { PC_COUNT(C_TILES_COMPOSED, 1); PC_ZONE_END(); return; }
	float *buf = compose_scratch((size_t)w * h * 4);
	t_shift = L; t_cache = dst ? NULL : c; t_tx = tx; t_ty = ty;
	int64_t n = (int64_t)w * h; CompCache *saved_c = t_cache;
	if (!c->edit_active && (t_cache = NULL, compose_try_uniform_fill(d, r, L, bits, c->idx_words, buf))) { t_cache = saved_c; }
	else {
		t_cache = saved_c; memset(buf, 0, (size_t)n * 4 * sizeof(float));
		float *base_alpha = scratch_get(2, (size_t)n); PC_COUNT(C_PIXELS_COMPOSED, n);
		if (L == 0 && CPHOTO_SW(CPHOTO_GPU_COMPOSE)) compose_region_gpu(d, r, buf);
		else compose_range_bits(d, compose_first_layer_bits(d, r, bits, c->idx_words), d->nlayers, r, buf, base_alpha, bits, c->idx_words);
	}
	t_cache = NULL; t_tx = t_ty = -1; t_shift = 0;
	if (!dst && L > 0 && c->lowres) c->lowres[t] = 1;
	compose_store_premul_rgba8(ob, os, ox, oy, w, h, buf);
	PC_COUNT(C_TILES_COMPOSED, 1); PC_ZONE_END();
}

void compose_blend_src_buf(float *o, const float *s, int w, int h, Rect r, BlendMode m, float op) { blend_src(o, s, w, h, r, m, op); }
void compose_read_fx_plane_buf(const FxPlane *p, Rect lr, int w, int h, float *d) { read_fx_plane(p, lr, w, h, d); }
bool compose_surface_touches_rect(const Surface *s, Rect r) { return surface_touches(s, r); }
void compose_fx_planes_buf(const FxPlane *pl, int np, Rect lr, Rect r, int w, int h, float lo, bool cl, const float *ba, bool mf, const float *cov, float *s, float *o) { compose_fx_planes(pl, np, lr, r, w, h, lo, cl, ba, mf, cov, s, o); }
void compose_source_finish_buf(const Layer *l, int w, int h, Rect r, float *o, float *s, const float *ks, const float *kd, bool m, float *c, bool cl, float *ba, bool *bl, float op, const float *sh) { compose_source_finish(l, w, h, r, o, s, ks, kd, m, c, cl, ba, bl, op, sh); }
void compose_group_tile_isolated(const Document *d, const Layer *g, Rect r, float *o) { size_t n = (size_t)rect_w(r) * (size_t)rect_h(r); memset(o, 0, n * 16); compose_kids_ensure(d); compose_list(d, g->id, 0, r, o, NULL, NULL, scratch_get(2, n), 1); }
void compose_region_shift(const Document *d, Rect r, int shift, float *o) { t_shift = shift; compose_region_bits(d, r, o, NULL, 0); t_shift = 0; }
