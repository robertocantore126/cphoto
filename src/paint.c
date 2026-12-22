#define PC_MEM_TAG MEM_STROKE
#include "paint_int.h"
#include "paint_simd.h"
#include "job.h"
#include "trace/trace.h"
#include <emmintrin.h>

void brush_default(BrushSettings *b) {
	memset(b, 0, sizeof *b);
	b->size = 20.0f; b->hardness = 1.0f; b->spacing = 0.1f;
	b->opacity = 1.0f; b->flow = 1.0f; b->color[3] = 1.0f;
	b->mode = BLEND_NORMAL; b->roundness = 1.0f;
	b->blend_softness = 40.0f;
}

float *paint_cov_tile(StrokeRenderer *s, int tx, int ty, bool create) {
	int i = ty * s->ctw + tx;
	if (!s->cov[i] && create) {
		CovSlab *sl = xcalloc(1, sizeof *sl + COV_TILE * COV_TILE * sizeof(float));
		sl->next = s->slabs; s->slabs = sl; s->cov[i] = sl->v;
	}
	return s->cov[i];
}

static inline float cov_get(StrokeRenderer *s, int x, int y) {
	float *t = s->cov[(y / COV_TILE) * s->ctw + x / COV_TILE];
	return t ? t[(y % COV_TILE) * COV_TILE + (x % COV_TILE)] : 0.0f;
}

bool paint_cov_any(const StrokeRenderer *s, Rect r) {
	if (rect_is_empty(r)) return false;
	int tx0 = (r.x0 - s->clip.x0) / COV_TILE, ty0 = (r.y0 - s->clip.y0) / COV_TILE;
	int tx1 = (r.x1 - 1 - s->clip.x0) / COV_TILE, ty1 = (r.y1 - 1 - s->clip.y0) / COV_TILE;
	for (int ty = ty0; ty <= ty1; ty++)
		for (int tx = tx0; tx <= tx1; tx++)
			if (s->cov[ty * s->ctw + tx]) return true;
	return false;
}

void stroke_begin(StrokeRenderer *s, const BrushSettings *b, const Surface *layer, const Surface *sel, Rect clip, bool lock_alpha) {
	memset(s, 0, sizeof *s);
	s->b = *b;
	surface_clone(&s->pre, layer);
	s->sel = sel; s->lock_alpha = lock_alpha; s->clip = clip;
	s->ctw = (rect_w(clip) + COV_TILE - 1) / COV_TILE;
	s->cth = (rect_h(clip) + COV_TILE - 1) / COV_TILE;
	s->cov = xcalloc((size_t)s->ctw * s->cth, sizeof(float *));
}

void stroke_begin_mask(StrokeRenderer *s, const BrushSettings *b, const Surface *mask, const Surface *sel, Rect clip) {
	stroke_begin(s, b, mask, sel, clip, false);
	s->mask_mode = true;
}

void stroke_end(StrokeRenderer *s) {
	paint_late_end(s);
	paint_slabs_free(s->slabs);
	xfree(s->cov);
	surface_free(&s->pre);
	memset(s, 0, sizeof *s);
}

static float dab_diameter(const StrokeRenderer *s, float pressure) {
	float d = s->b.size;
	if (s->b.pressure_size) d *= fclamp(pressure, 0.0f, 1.0f);
	return fmax2(d, s->b.aliased ? 1.0f : 0.5f);
}

static double dab_interval(const StrokeRenderer *s, float pressure) {
	if (s->b.aliased && s->b.size * fmax2(s->b.spacing, 0.01f) <= 1.0f) return 1.0;
	return fmax((double)dab_diameter(s, pressure) * fmax2(s->b.spacing, 0.01f), 0.5);
}

static uint64_t splitmix64(uint64_t x) {
	x += 0x9e3779b97f4a7c15ULL;
	x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
	x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
	return x ^ (x >> 31);
}
static float rand01(uint64_t s) { return (float)((splitmix64(s) >> 40) * (1.0 / 16777216.0)); }
static float rand_signed(uint64_t s) { return rand01(s) * 2.0f - 1.0f; }

static Rect place_dab_one(StrokeRenderer *s, double x, double y, float pressure, float tilt_x, float tilt_y, float pen_rot) {
	float diameter = dab_diameter(s, pressure);
	float ceil_ = s->b.pressure_opacity ? fclamp(pressure, 0.0f, 1.0f) : 1.0f, flow = fclamp(s->b.flow, 0.0f, 1.0f);
	float roundness = s->b.roundness > 0.0f ? fclamp(s->b.roundness, 0.01f, 1.0f) : 1.0f, angle = s->b.angle;
	uint64_t seed = (uint64_t)(s->ndabs + 1) * 0x9e3779b97f4a7c15ULL;
	if (s->b.size_jitter > 0.0f) diameter = fmax2(0.5f, diameter * (1.0f - fclamp(s->b.size_jitter, 0.0f, 1.0f) * rand01(seed ^ 1)));
	if (s->b.angle_jitter > 0.0f) angle += fclamp(s->b.angle_jitter, 0.0f, 1.0f) * 180.0f * rand_signed(seed ^ 2);
	if (s->b.opacity_jitter > 0.0f) ceil_ *= (1.0f - fclamp(s->b.opacity_jitter, 0.0f, 1.0f) * rand01(seed ^ 5));
	if (s->b.pressure_flow) flow *= fclamp(pressure, 0.0f, 1.0f);
	if (s->b.flow_jitter > 0.0f) flow *= (1.0f - fclamp(s->b.flow_jitter, 0.0f, 1.0f) * rand01(seed ^ 6));
	if (s->b.tilt_angle && (fabsf(tilt_x) > 0.01f || fabsf(tilt_y) > 0.01f)) {
		float tmag = fclamp(sqrtf(tilt_x * tilt_x + tilt_y * tilt_y), 0.0f, 1.0f);
		angle = atan2f(tilt_y, tilt_x) * (180.0f / 3.14159265f);
		roundness = fclamp(roundness * (1.0f - 0.65f * tmag), 0.1f, 1.0f);
	}
	if (s->b.rot_angle) angle += pen_rot;
	if (s->b.scatter > 0.0f) {
		float rad_s = fclamp(s->b.scatter, 0.0f, 10.0f) * diameter * 0.5f;
		x += rand_signed(seed ^ 3) * rad_s; y += rand_signed(seed ^ 4) * rad_s;
	}
	bool ellip = (roundness < 0.999f || fabsf(angle) > 0.01f);
	PaintDab d = { { 0 }, 0, 0, diameter * 0.5f, ceil_, flow, 1.0f, 0.0f, 1.0f / roundness, ellip };
	if (ellip) { float rad = -angle * 0.0174532925f; d.ca = cosf(rad); d.sa = sinf(rad); }
	paint_dab_place(&d, &s->b, x, y);
	Rect r = rect_isect(d.r, s->clip);
	if (rect_is_empty(r)) return r;
	paint_late_push(s, &d);
	s->ndabs++;
	PC_COUNT(C_DABS, 1);
	return r;
}

static Rect place_dab(StrokeRenderer *s, double x, double y, float pressure, float tilt_x, float tilt_y, float pen_rot) {
	if (s->sym.mode == SYM_NONE) return place_dab_one(s, x, y, pressure, tilt_x, tilt_y, pen_rot);
	double sx[32], sy[32]; float sr[32];
	int n = paint_symmetry_points(&s->sym, x, y, pen_rot, sx, sy, sr, 32);
	Rect dmg = { 0, 0, 0, 0 };
	for (int i = 0; i < n; i++)
		dmg = rect_union(dmg, place_dab_one(s, sx[i], sy[i], pressure, tilt_x, tilt_y, sr[i]));
	return dmg;
}

static void sel_block(const StrokeRenderer *s, Rect r, float *out) {
	if (s->mini) surface_read_mask_step(s->sel, r.x0 * MINI_STEP, r.y0 * MINI_STEP, rect_w(r), rect_h(r), MINI_STEP, out);
	else surface_read_mask_region(s->sel, r, out);
}

static void blend_g8(const StrokeRenderer *s, const uint8_t *pre, uint8_t *dst, Rect tr) {
	uint8_t def_g = s->pre.defbytes[0];
	float op = fclamp(s->b.opacity, 0.0f, 1.0f);
	float ink = 0.299f * s->b.color[0] + 0.587f * s->b.color[1] + 0.114f * s->b.color[2];
	float to = s->b.erase ? 1.0f : ink;
	int ctx0 = (tr.x0 - s->clip.x0) / COV_TILE, cty0 = (tr.y0 - s->clip.y0) / COV_TILE;
	int ctx1 = (tr.x1 - 1 - s->clip.x0) / COV_TILE, cty1 = (tr.y1 - 1 - s->clip.y0) / COV_TILE;
	for (int cty = cty0; cty <= cty1; cty++) for (int ctx = ctx0; ctx <= ctx1; ctx++) {
		const float *cov = s->cov[cty * s->ctw + ctx];
		if (!cov) continue;
		Rect sr = rect_isect(tr, rect_xywh(s->clip.x0 + ctx * COV_TILE, s->clip.y0 + cty * COV_TILE, COV_TILE, COV_TILE));
		float sel_blk[COV_TILE * COV_TILE];
		if (s->sel) sel_block(s, sr, sel_blk);
		int rw = rect_w(sr);
		for (int py = sr.y0; py < sr.y1; py++) {
			int cy = py - s->clip.y0 - cty * COV_TILE, cx0 = sr.x0 - s->clip.x0 - ctx * COV_TILE;
			size_t toff = (size_t)(py & 255) * TILE_SIZE + (sr.x0 & 255);
			const float *crow = cov + cy * COV_TILE + cx0, *srow = s->sel ? sel_blk + (size_t)(py - sr.y0) * rw : NULL;
			for (int x = 0; x < rw; x++) {
				float c = crow[x]; if (srow) c *= srow[x];
				if (c <= 0.0f) continue;
				float p = (pre ? pre[toff + x] : def_g) * (1.0f / 255.0f);
				float a = s->b.erase ? paint_eraser_eval(&s->b, c * op, NULL, p, true, sr.x0 + x, py) : (c * op);
				dst[toff + x] = (uint8_t)iclamp((int)((p + (to - p) * a) * 255.0f + 0.5f), 0, 255);
			}
		}
	}
}

static inline void norm_px_write(uint8_t *out, const uint8_t *p8, float a, const float src[4],
                                 uint8_t sr8, uint8_t sg8, uint8_t sb8, uint32_t solid_px, bool lock_alpha) {
	if (lock_alpha) {
		if (p8[3] == 0) return;
		out[0] = (uint8_t)iclamp((int)(p8[0] + (src[0] * 255.0f - p8[0]) * a + 0.5f), 0, 255);
		out[1] = (uint8_t)iclamp((int)(p8[1] + (src[1] * 255.0f - p8[1]) * a + 0.5f), 0, 255);
		out[2] = (uint8_t)iclamp((int)(p8[2] + (src[2] * 255.0f - p8[2]) * a + 0.5f), 0, 255);
		out[3] = p8[3];
		return;
	}
	if (a >= 1.0f) { memcpy(out, &solid_px, 4); return; }
	float ab = p8[3] * (1.0f / 255.0f), ao = a + ab * (1.0f - a);
	if (ab <= 0.0f) { out[0] = sr8; out[1] = sg8; out[2] = sb8; out[3] = (uint8_t)(ao * 255.0f + 0.5f); return; }
	float w = a / ao;
	out[0] = (uint8_t)iclamp((int)(p8[0] + (src[0] * 255.0f - p8[0]) * w + 0.5f), 0, 255);
	out[1] = (uint8_t)iclamp((int)(p8[1] + (src[1] * 255.0f - p8[1]) * w + 0.5f), 0, 255);
	out[2] = (uint8_t)iclamp((int)(p8[2] + (src[2] * 255.0f - p8[2]) * w + 0.5f), 0, 255);
	out[3] = (uint8_t)(ao * 255.0f + 0.5f);
}

static void apply_row_norm_sse2(uint8_t *dst, const uint8_t *pre, const uint8_t def_b[4],
	const float *crow, const float *srow, int rw, float op, const float src[4], uint32_t solid_px, bool lock_alpha) {
	__m128 vz = _mm_setzero_ps(), vop = _mm_set1_ps(op), vone = _mm_set1_ps(1.0f);
	__m128i vsolid = _mm_set1_epi32((int)solid_px);
	uint8_t sr8 = (uint8_t)solid_px, sg8 = (uint8_t)(solid_px >> 8), sb8 = (uint8_t)(solid_px >> 16);
	int x = 0;
	if (rw >= 8 && cpu_has_avx2()) { uint32_t dp; memcpy(&dp, def_b, 4); x = paint_simd_row_normal(dst, pre, dp, crow, srow, rw, op, src, solid_px, lock_alpha); }
	for (; x + 4 <= rw; x += 4) {
		__m128 vc = _mm_loadu_ps(crow + x);
		if (srow) vc = _mm_mul_ps(vc, _mm_loadu_ps(srow + x));
		int nz = _mm_movemask_ps(_mm_cmpgt_ps(vc, vz));
		if (!nz) continue;
		__m128 va = _mm_mul_ps(vc, vop);
		if (!lock_alpha && _mm_movemask_ps(_mm_cmpge_ps(va, vone)) == 0xF) {
			_mm_storeu_si128((__m128i *)(dst + (size_t)x * 4u), vsolid);
			continue;
		}
		float af[4]; _mm_storeu_ps(af, va);
		for (int k = 0; k < 4; k++) {
			if (!(nz & (1 << k))) continue;
			const uint8_t *p8 = pre ? (pre + (size_t)(x + k) * 4u) : def_b;
			norm_px_write(dst + (size_t)(x + k) * 4u, p8, af[k], src, sr8, sg8, sb8, solid_px, lock_alpha);
		}
	}
	for (; x < rw; x++) {
		float c = crow[x]; if (srow) c *= srow[x];
		if (c <= 0.0f) continue;
		const uint8_t *p8 = pre ? (pre + (size_t)x * 4u) : def_b;
		norm_px_write(dst + (size_t)x * 4u, p8, c * op, src, sr8, sg8, sb8, solid_px, lock_alpha);
	}
}

static void apply_row_erase_classic(uint8_t *dst, const uint8_t *pre, uint8_t def_a,
	const float *crow, const float *srow, int rw, float op) {
	__m128 vz = _mm_setzero_ps();
	int x = 0;
	for (; x + 4 <= rw; x += 4) {
		__m128 vc = _mm_loadu_ps(crow + x);
		if (srow) vc = _mm_mul_ps(vc, _mm_loadu_ps(srow + x));
		int nz = _mm_movemask_ps(_mm_cmpgt_ps(vc, vz));
		if (!nz) continue;
		float cf[4]; _mm_storeu_ps(cf, vc);
		for (int k = 0; k < 4; k++) {
			if (!(nz & (1 << k))) continue;
			size_t o = (size_t)(x + k) * 4u;
			uint8_t pa = pre ? pre[o + 3] : def_a;
			if (!pa) continue;
			float a = cf[k] * op;
			dst[o + 3] = a >= 1.0f ? 0 : (uint8_t)(pa * (1.0f - a) + 0.5f);
		}
	}
	for (; x < rw; x++) {
		float c = crow[x]; if (srow) c *= srow[x];
		if (c <= 0.0f) continue;
		size_t o = (size_t)x * 4u;
		uint8_t pa = pre ? pre[o + 3] : def_a;
		if (!pa) continue;
		float a = c * op;
		dst[o + 3] = a >= 1.0f ? 0 : (uint8_t)(pa * (1.0f - a) + 0.5f);
	}
}

static void blend_rgba8(const StrokeRenderer *s, const uint8_t *pre, uint8_t *dst, Rect tr) {
	int side = s->mini ? MINI : TILE_SIZE;
	const uint8_t *def_b = s->pre.defbytes;
	float op = fclamp(s->b.opacity, 0.0f, 1.0f);
	float src[4] = { s->b.color[0], s->b.color[1], s->b.color[2], 1.0f };
	uint8_t sr8 = (uint8_t)iclamp((int)(src[0] * 255.0f + 0.5f), 0, 255);
	uint8_t sg8 = (uint8_t)iclamp((int)(src[1] * 255.0f + 0.5f), 0, 255);
	uint8_t sb8 = (uint8_t)iclamp((int)(src[2] * 255.0f + 0.5f), 0, 255);
	uint32_t solid_px = (uint32_t)sr8 | ((uint32_t)sg8 << 8) | ((uint32_t)sb8 << 16) | 0xFF000000u;
	bool fast_norm = s->b.mode == BLEND_NORMAL && !s->b.erase;
	bool fast_erase = s->b.erase && s->b.eraser_kind == ERASE_CLASSIC && !s->erase_to_color;
	int ctx0 = (tr.x0 - s->clip.x0) / COV_TILE, cty0 = (tr.y0 - s->clip.y0) / COV_TILE;
	int ctx1 = (tr.x1 - 1 - s->clip.x0) / COV_TILE, cty1 = (tr.y1 - 1 - s->clip.y0) / COV_TILE;
	for (int cty = cty0; cty <= cty1; cty++) for (int ctx = ctx0; ctx <= ctx1; ctx++) {
		const float *cov = s->cov[cty * s->ctw + ctx];
		if (!cov) continue;
		Rect sr = rect_isect(tr, rect_xywh(s->clip.x0 + ctx * COV_TILE, s->clip.y0 + cty * COV_TILE, COV_TILE, COV_TILE));
		float sel_blk[COV_TILE * COV_TILE];
		if (s->sel) sel_block(s, sr, sel_blk);
		int rw = rect_w(sr);
		for (int py = sr.y0; py < sr.y1; py++) {
			int cy = py - s->clip.y0 - cty * COV_TILE, cx0 = sr.x0 - s->clip.x0 - ctx * COV_TILE;
			size_t toff = ((size_t)(py & (side - 1)) * (size_t)side + (size_t)(sr.x0 & (side - 1))) * 4u;
			const float *crow = cov + cy * COV_TILE + cx0;
			const float *srow = s->sel ? sel_blk + (size_t)(py - sr.y0) * rw : NULL;
			if (fast_norm) { apply_row_norm_sse2(dst + toff, pre ? pre + toff : NULL, def_b, crow, srow, rw, op, src, solid_px, s->lock_alpha); continue; }
			if (fast_erase) { apply_row_erase_classic(dst + toff, pre ? pre + toff : NULL, def_b[3], crow, srow, rw, op); continue; }
			for (int x = 0; x < rw; x++) {
				float c = crow[x]; if (srow) c *= srow[x];
				if (c <= 0.0f) continue;
				float a = c * op;
				uint8_t *out = dst + toff + (size_t)x * 4u;
				const uint8_t *p8 = pre ? (pre + toff + (size_t)x * 4u) : def_b;
				if (s->b.erase && !s->erase_to_color && p8[3] == 0) continue;
				float px[4] = { p8[0] * (1.0f / 255.0f), p8[1] * (1.0f / 255.0f), p8[2] * (1.0f / 255.0f), p8[3] * (1.0f / 255.0f) };
				if (s->b.erase) {
					float e = paint_eraser_eval(&s->b, a, px, 0.0f, false, sr.x0 + x, py);
					if (s->erase_to_color) {
						if (s->lock_alpha) composite_atop(BLEND_NORMAL, px, s->erase_color, e, px);
						else composite(BLEND_NORMAL, px, s->erase_color, e, px);
					} else px[3] *= 1.0f - e;
				}
				else if (s->lock_alpha) composite_atop(s->b.mode, px, src, a, px);
				else if (s->b.mode == BLEND_DISSOLVE) composite(BLEND_NORMAL, px, src, dither_noise(sr.x0 + x, py) < a ? 1.0f : 0.0f, px);
				else composite(s->b.mode, px, src, a, px);
				for (int ch = 0; ch < 4; ch++) out[ch] = (uint8_t)iclamp((int)(px[ch] * 255.0f + 0.5f), 0, 255);
			}
		}
	}
}

void paint_blend_tile(const StrokeRenderer *s, const uint8_t *pre, uint8_t *dst, Rect tr) {
	if (s->mask_mode) blend_g8(s, pre, dst, tr); else blend_rgba8(s, pre, dst, tr);
}

bool paint_tiles_direct(const StrokeRenderer *s, const Surface *t) {
	PixelFormat f = s->pre.fmt;
	if (f.sample != SAMPLE_U8 || t->fmt.sample != SAMPLE_U8 || t->fmt.mode != f.mode || t->fmt.alpha != f.alpha) return false;
	return s->mask_mode ? f.mode == MODE_GRAYSCALE && !f.alpha : f.mode == MODE_RGB && f.alpha;
}

static void apply_mask(StrokeRenderer *s, Rect r, Surface *target) {
	int w = rect_w(r), h = rect_h(r);
	size_t n = (size_t)w * h;
	PC_ZONE_BEGIN("paint.apply_mask", CAT_CPU);
	PC_COUNT(C_STROKE_PIXELS, (int64_t)n);
	float *buf = xmalloc(n * sizeof(float)), *sel = NULL;
	surface_read_mask_region(&s->pre, r, buf);
	if (s->sel) { sel = xmalloc(n * sizeof(float)); surface_read_mask_region(s->sel, r, sel); }
	float op = fclamp(s->b.opacity, 0.0f, 1.0f), to = s->b.erase ? 1.0f : (0.299f * s->b.color[0] + 0.587f * s->b.color[1] + 0.114f * s->b.color[2]);
	for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
		size_t i = (size_t)y * w + x;
		float c = cov_get(s, r.x0 + x - s->clip.x0, r.y0 + y - s->clip.y0);
		if (sel) c *= sel[i];
		if (c > 0.0f) {
			float a = s->b.erase ? paint_eraser_eval(&s->b, c * op, NULL, buf[i], true, r.x0 + x, r.y0 + y) : (c * op);
			buf[i] += (to - buf[i]) * a;
		}
	}
	surface_write_mask_region(target, r, buf);
	xfree(buf); xfree(sel);
	PC_ZONE_END();
}

static void apply(StrokeRenderer *s, Rect r, Surface *target) {
	if (s->mask_mode) { apply_mask(s, r, target); return; }
	int w = rect_w(r), h = rect_h(r);
	size_t n = (size_t)w * h;
	PC_ZONE_BEGIN("paint.apply", CAT_CPU);
	PC_COUNT(C_STROKE_PIXELS, (int64_t)n);
	float *buf = xmalloc(n * 4 * sizeof(float)), *sel = NULL;
	surface_read_rgba_region(&s->pre, r, buf);
	if (s->sel) { sel = xmalloc(n * sizeof(float)); surface_read_mask_region(s->sel, r, sel); }
	float op = fclamp(s->b.opacity, 0.0f, 1.0f), src[4] = { s->b.color[0], s->b.color[1], s->b.color[2], 1.0f };
	for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
		size_t i = (size_t)y * w + x;
		float c = cov_get(s, r.x0 + x - s->clip.x0, r.y0 + y - s->clip.y0);
		if (sel) c *= sel[i];
		if (c <= 0.0f) continue;
		float a = c * op, *px = buf + i * 4;
		if (s->b.erase) {
			float e = paint_eraser_eval(&s->b, a, px, 0.0f, false, r.x0 + x, r.y0 + y);
			if (s->erase_to_color) {
				if (s->lock_alpha) composite_atop(BLEND_NORMAL, px, s->erase_color, e, px);
				else composite(BLEND_NORMAL, px, s->erase_color, e, px);
			} else px[3] *= 1.0f - e;
		}
		else if (s->lock_alpha) composite_atop(s->b.mode, px, src, a, px);
		else if (s->b.mode == BLEND_DISSOLVE) composite(BLEND_NORMAL, px, src, dither_noise(r.x0 + x, r.y0 + y) < a ? 1.0f : 0.0f, px);
		else composite(s->b.mode, px, src, a, px);
	}
	surface_write_rgba_region(target, r, buf);
	xfree(buf); xfree(sel);
	PC_ZONE_END();
}

static Rect stroke_place_seg(StrokeRenderer *s, StrokePoint a, StrokePoint b) {
	Rect dmg = { 0, 0, 0, 0 };
	double dx = b.x - a.x, dy = b.y - a.y, len = sqrt(dx * dx + dy * dy);
	if (len <= 0.0) return dmg;
	double pos = s->carry;
	int guard = 0;
	while (pos <= len && guard++ < 100000) {
		double t = pos / len;
		float pr = a.pressure + (float)t * (b.pressure - a.pressure);
		float tx = a.tilt_x + (float)t * (b.tilt_x - a.tilt_x);
		float ty = a.tilt_y + (float)t * (b.tilt_y - a.tilt_y);
		float dr = fmodf(b.rotation - a.rotation + 540.0f, 360.0f) - 180.0f;
		dmg = rect_union(dmg, place_dab(s, a.x + dx * t, a.y + dy * t, pr, tx, ty, a.rotation + (float)t * dr));
		pos += dab_interval(s, pr);
	}
	s->carry = pos - len;
	return dmg;
}

static StrokePoint sp_mid(StrokePoint a, StrokePoint b) {
	StrokePoint m = a;
	m.x = 0.5 * (a.x + b.x); m.y = 0.5 * (a.y + b.y);
	m.pressure = 0.5f * (a.pressure + b.pressure);
	m.tilt_x = 0.5f * (a.tilt_x + b.tilt_x); m.tilt_y = 0.5f * (a.tilt_y + b.tilt_y);
	float dr = fmodf(b.rotation - a.rotation + 540.0f, 360.0f) - 180.0f;
	m.rotation = a.rotation + 0.5f * dr;
	return m;
}

/* Adaptive cubic Bezier subdivision (de Casteljau, max depth 10, 0.5 px flatness). */
static Rect stroke_place_bezier(StrokeRenderer *s, StrokePoint p0, StrokePoint p1, StrokePoint p2, StrokePoint p3, int depth) {
	double ux = 3.0 * p1.x - 2.0 * p0.x - p3.x, uy = 3.0 * p1.y - 2.0 * p0.y - p3.y;
	double vx = 3.0 * p2.x - 2.0 * p3.x - p0.x, vy = 3.0 * p2.y - 2.0 * p3.y - p0.y;
	double err2 = fmax(ux * ux, vx * vx) + fmax(uy * uy, vy * vy);
	if (depth >= 10 || err2 <= 4.0) return stroke_place_seg(s, p0, p3);
	StrokePoint m01 = sp_mid(p0, p1), m12 = sp_mid(p1, p2), m23 = sp_mid(p2, p3);
	StrokePoint m012 = sp_mid(m01, m12), m123 = sp_mid(m12, m23), mid = sp_mid(m012, m123);
	Rect r1 = stroke_place_bezier(s, p0, m01, m012, mid, depth + 1);
	Rect r2 = stroke_place_bezier(s, mid, m123, m23, p3, depth + 1);
	return rect_union(r1, r2);
}

static Rect stroke_add_impl(StrokeRenderer *s, StrokePoint p, Surface *target) {
	if (s->b.smoothing > 0.0f) {
		if (!s->has_smooth) { s->smooth_x = p.x; s->smooth_y = p.y; s->smooth_pr = p.pressure; s->has_smooth = true; }
		else {
			double a = fclamp((float)(1.0 - s->b.smoothing * 0.85), 0.05f, 1.0f);
			s->smooth_x += (p.x - s->smooth_x) * a; s->smooth_y += (p.y - s->smooth_y) * a;
			s->smooth_pr += (float)a * (p.pressure - s->smooth_pr);
			p.x = s->smooth_x; p.y = s->smooth_y; p.pressure = s->smooth_pr;
		}
	}
	Rect dmg = { 0, 0, 0, 0 };
	paint_late_begin(s, target);
	if (s->b.erase && s->b.eraser_kind == ERASE_FEATHER) {
		StrokePoint prev = s->has_last ? s->last : p;
		dmg = paint_feather_sweep_segment(s, prev, p);
		s->prev_pt = s->last; s->has_prev = s->has_last; s->last = p; s->has_last = true;
	} else if (!s->has_last) {
		dmg = place_dab(s, p.x, p.y, p.pressure, p.tilt_x, p.tilt_y, p.rotation);
		s->last = p; s->has_last = true; s->has_prev = false; s->carry = dab_interval(s, p.pressure);
	} else {
		if (s->b.smoothing > 0.0f && s->has_prev) {
			/* Catmull-Rom tangent at s->last from (prev_pt -> p), subdivided adaptively */
			double k = 0.25 * (double)fclamp(s->b.smoothing, 0.0f, 1.0f);
			StrokePoint c1 = s->last, c2 = p;
			c1.x = s->last.x + (p.x - s->prev_pt.x) * k;
			c1.y = s->last.y + (p.y - s->prev_pt.y) * k;
			c2.x = p.x - (p.x - s->last.x) * k;
			c2.y = p.y - (p.y - s->last.y) * k;
			dmg = stroke_place_bezier(s, s->last, c1, c2, p, 0);
		} else {
			dmg = stroke_place_seg(s, s->last, p);
		}
		s->prev_pt = s->last; s->has_prev = true; s->last = p;
	}
	if (!rect_is_empty(dmg)) { if (!paint_late_flush(s, dmg, target)) apply(s, dmg, target); s->bounds = rect_union(s->bounds, dmg); }
	return dmg;
}

Rect stroke_add(StrokeRenderer *s, StrokePoint p, Surface *target) {
	PC_ZONE_BEGIN("paint.stroke_add", CAT_CPU);
	Rect r = stroke_add_impl(s, p, target);
	PC_ZONE_END();
	return r;
}
