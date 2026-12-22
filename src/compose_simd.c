/* SIMD non-Normal blend & composite engine (L3, inspired by GIMP's
 * gimpoperationlayermode-composite-sse2.c). Vectorizes the W3C/PDF straight-alpha
 * Porter-Duff composite formula and 15 separable blend modes in AVX2 (2 px/iter)
 * and pure SSE2 (1 px/iter). */
#define PC_MEM_TAG MEM_SCRATCH
#include "compose.h"
#include "trace/trace.h"
#include <immintrin.h>

static bool g_simd_blend = true;
void compose_set_simd_blend(bool on) { g_simd_blend = on; }
bool compose_simd_blend_enabled(void) { return g_simd_blend && !CPHOTO_SW(CPHOTO_NO_SIMD); }

bool compose_blend_simd_supported(BlendMode m) {
	switch (m) {
	case BLEND_MULTIPLY:
	case BLEND_SCREEN:
	case BLEND_DARKEN:
	case BLEND_LIGHTEN:
	case BLEND_LINEAR_DODGE:
	case BLEND_LINEAR_BURN:
	case BLEND_OVERLAY:
	case BLEND_HARD_LIGHT:
	case BLEND_LINEAR_LIGHT:
	case BLEND_PIN_LIGHT:
	case BLEND_DIFFERENCE:
	case BLEND_EXCLUSION:
	case BLEND_SUBTRACT:
	case BLEND_GRAIN_EXTRACT:
	case BLEND_GRAIN_MERGE:
		return true;
	default:
		return false;
	}
}

/* ---- SSE2 helpers (pure SSE2, no SSE4.1) ---- */

static inline __m128 sse_sel(__m128 a, __m128 b, __m128 mask) {
	return _mm_or_ps(_mm_and_ps(mask, b), _mm_andnot_ps(mask, a));
}

static inline __m128 sse_hard_light(__m128 cb, __m128 cs) {
	__m128 half = _mm_set1_ps(0.5f), one = _mm_set1_ps(1.0f), two = _mm_set1_ps(2.0f);
	__m128 lo = _mm_mul_ps(_mm_mul_ps(cb, two), cs);
	__m128 s = _mm_sub_ps(_mm_mul_ps(two, cs), one);
	__m128 hi = _mm_sub_ps(_mm_add_ps(cb, s), _mm_mul_ps(cb, s));
	return sse_sel(hi, lo, _mm_cmple_ps(cs, half));
}

static inline __m128 sse_blend(BlendMode m, __m128 cb, __m128 cs) {
	__m128 zero = _mm_setzero_ps(), one = _mm_set1_ps(1.0f);
	__m128 half = _mm_set1_ps(0.5f), two = _mm_set1_ps(2.0f);
	switch (m) {
	case BLEND_MULTIPLY: return _mm_mul_ps(cb, cs);
	case BLEND_SCREEN: return _mm_sub_ps(_mm_add_ps(cb, cs), _mm_mul_ps(cb, cs));
	case BLEND_DARKEN: return _mm_min_ps(cb, cs);
	case BLEND_LIGHTEN: return _mm_max_ps(cb, cs);
	case BLEND_LINEAR_DODGE: return _mm_min_ps(_mm_add_ps(cb, cs), one);
	case BLEND_LINEAR_BURN: return _mm_max_ps(_mm_sub_ps(_mm_add_ps(cb, cs), one), zero);
	case BLEND_OVERLAY: return sse_hard_light(cs, cb);
	case BLEND_HARD_LIGHT: return sse_hard_light(cb, cs);
	case BLEND_LINEAR_LIGHT:
		return _mm_min_ps(_mm_max_ps(_mm_sub_ps(_mm_add_ps(cb, _mm_mul_ps(two, cs)), one), zero), one);
	case BLEND_PIN_LIGHT: {
		__m128 t = _mm_mul_ps(two, cs);
		__m128 lo = _mm_min_ps(cb, t);
		__m128 hi = _mm_max_ps(cb, _mm_sub_ps(t, one));
		return sse_sel(hi, lo, _mm_cmple_ps(cs, half));
	}
	case BLEND_DIFFERENCE:
		return _mm_andnot_ps(_mm_set1_ps(-0.0f), _mm_sub_ps(cb, cs));
	case BLEND_EXCLUSION:
		return _mm_sub_ps(_mm_add_ps(cb, cs), _mm_mul_ps(two, _mm_mul_ps(cb, cs)));
	case BLEND_SUBTRACT: return _mm_max_ps(_mm_sub_ps(cb, cs), zero);
	case BLEND_GRAIN_EXTRACT:
		return _mm_min_ps(_mm_max_ps(_mm_add_ps(_mm_sub_ps(cb, cs), half), zero), one);
	case BLEND_GRAIN_MERGE:
		return _mm_min_ps(_mm_max_ps(_mm_sub_ps(_mm_add_ps(cb, cs), half), zero), one);
	default: return cs;
	}
}

static inline void sse_composite_px(BlendMode m, float *o, const float *s, float opacity) {
	float as = s[3] * opacity;
	if (as <= 0.0f) return;
	float ab = o[3];
	float ao = as + ab * (1.0f - as);
	if (ao <= 0.0f) { o[0] = o[1] = o[2] = o[3] = 0.0f; return; }
	if (ab <= 0.0f) { o[0] = s[0]; o[1] = s[1]; o[2] = s[2]; o[3] = ao; return; }
	__m128 vo = _mm_loadu_ps(o), vs = _mm_loadu_ps(s);
	__m128 vb = sse_blend(m, vo, vs);
	__m128 w0 = _mm_set1_ps((1.0f - as) * ab);
	__m128 w1 = _mm_set1_ps((1.0f - ab) * as);
	__m128 w2 = _mm_set1_ps(as * ab);
	__m128 premul = _mm_add_ps(_mm_add_ps(_mm_mul_ps(w0, vo), _mm_mul_ps(w1, vs)), _mm_mul_ps(w2, vb));
	_mm_storeu_ps(o, _mm_mul_ps(premul, _mm_set1_ps(1.0f / ao)));
	o[3] = ao;
}

static void compose_blend_sse2(BlendMode m, float *out, const float *src, int w, int h, float opacity) {
	for (int y = 0; y < h; y++) {
		float *o = out + (size_t)y * w * 4;
		const float *s = src + (size_t)y * w * 4;
		for (int x = 0; x < w; x++, o += 4, s += 4)
			sse_composite_px(m, o, s, opacity);
	}
}

/* ---- AVX2 path (2 pixels = 8 floats per iteration) ---- */

static inline __m256 avx_hard_light(__m256 cb, __m256 cs) {
	__m256 half = _mm256_set1_ps(0.5f), one = _mm256_set1_ps(1.0f), two = _mm256_set1_ps(2.0f);
	__m256 lo = _mm256_mul_ps(_mm256_mul_ps(cb, two), cs);
	__m256 s = _mm256_sub_ps(_mm256_mul_ps(two, cs), one);
	__m256 hi = _mm256_sub_ps(_mm256_add_ps(cb, s), _mm256_mul_ps(cb, s));
	return _mm256_blendv_ps(hi, lo, _mm256_cmp_ps(cs, half, _CMP_LE_OQ));
}

#define AVX_LOOP_BODY(BLEND_EXPR) do { \
	__m256 v_zero = _mm256_setzero_ps(), v_one = _mm256_set1_ps(1.0f); \
	__m256 v_half = _mm256_set1_ps(0.5f), v_two = _mm256_set1_ps(2.0f); \
	__m256 v_op = _mm256_set1_ps(opacity), v_eps = _mm256_set1_ps(1e-30f); \
	__m256 v_sign = _mm256_set1_ps(-0.0f); \
	(void)v_half; (void)v_two; (void)v_sign; \
	for (int y = 0; y < h; y++) { \
		float *o = out + (size_t)y * w * 4; \
		const float *s = src + (size_t)y * w * 4; \
		int x = 0; \
		for (; x + 1 < w; x += 2, o += 8, s += 8) { \
			__m256 vs = _mm256_loadu_ps(s); \
			__m256 v_as = _mm256_mul_ps(_mm256_shuffle_ps(vs, vs, _MM_SHUFFLE(3, 3, 3, 3)), v_op); \
			__m256 m_as = _mm256_cmp_ps(v_as, v_zero, _CMP_GT_OQ); \
			if (_mm256_movemask_ps(m_as) == 0) continue; \
			__m256 vo = _mm256_loadu_ps(o); \
			__m256 v_ab = _mm256_shuffle_ps(vo, vo, _MM_SHUFFLE(3, 3, 3, 3)); \
			__m256 v_1mas = _mm256_sub_ps(v_one, v_as); \
			__m256 v_1mab = _mm256_sub_ps(v_one, v_ab); \
			__m256 v_ao = _mm256_add_ps(v_as, _mm256_mul_ps(v_ab, v_1mas)); \
			__m256 vb = (BLEND_EXPR); \
			__m256 w0 = _mm256_mul_ps(v_1mas, v_ab); \
			__m256 w1 = _mm256_mul_ps(v_1mab, v_as); \
			__m256 w2 = _mm256_mul_ps(v_as, v_ab); \
			__m256 premul = _mm256_add_ps(_mm256_add_ps(_mm256_mul_ps(w0, vo), _mm256_mul_ps(w1, vs)), _mm256_mul_ps(w2, vb)); \
			__m256 v_comp = _mm256_div_ps(premul, _mm256_max_ps(v_ao, v_eps)); \
			__m256 m_ab = _mm256_cmp_ps(v_ab, v_zero, _CMP_GT_OQ); \
			__m256 v_rgb = _mm256_blendv_ps(vs, v_comp, m_ab); \
			__m256 v_res = _mm256_blend_ps(v_rgb, v_ao, 0x88); \
			v_res = _mm256_and_ps(v_res, _mm256_cmp_ps(v_ao, v_zero, _CMP_GT_OQ)); \
			_mm256_storeu_ps(o, _mm256_blendv_ps(vo, v_res, m_as)); \
		} \
		if (x < w) sse_composite_px(m, o, s, opacity); \
	} \
} while (0)

static inline __m256 avx_pin_light(__m256 cb, __m256 cs, __m256 half, __m256 one, __m256 two) {
	__m256 t = _mm256_mul_ps(two, cs);
	return _mm256_blendv_ps(_mm256_max_ps(cb, _mm256_sub_ps(t, one)), _mm256_min_ps(cb, t), _mm256_cmp_ps(cs, half, _CMP_LE_OQ));
}

static void compose_blend_avx2(BlendMode m, float *out, const float *src, int w, int h, float opacity) {
	switch (m) {
	case BLEND_MULTIPLY: AVX_LOOP_BODY(_mm256_mul_ps(vo, vs)); break;
	case BLEND_SCREEN: AVX_LOOP_BODY(_mm256_sub_ps(_mm256_add_ps(vo, vs), _mm256_mul_ps(vo, vs))); break;
	case BLEND_DARKEN: AVX_LOOP_BODY(_mm256_min_ps(vo, vs)); break;
	case BLEND_LIGHTEN: AVX_LOOP_BODY(_mm256_max_ps(vo, vs)); break;
	case BLEND_LINEAR_DODGE: AVX_LOOP_BODY(_mm256_min_ps(_mm256_add_ps(vo, vs), v_one)); break;
	case BLEND_LINEAR_BURN: AVX_LOOP_BODY(_mm256_max_ps(_mm256_sub_ps(_mm256_add_ps(vo, vs), v_one), v_zero)); break;
	case BLEND_OVERLAY: AVX_LOOP_BODY(avx_hard_light(vs, vo)); break;
	case BLEND_HARD_LIGHT: AVX_LOOP_BODY(avx_hard_light(vo, vs)); break;
	case BLEND_LINEAR_LIGHT:
		AVX_LOOP_BODY(_mm256_min_ps(_mm256_max_ps(_mm256_sub_ps(_mm256_add_ps(vo, _mm256_mul_ps(v_two, vs)), v_one), v_zero), v_one)); break;
	case BLEND_PIN_LIGHT: AVX_LOOP_BODY(avx_pin_light(vo, vs, v_half, v_one, v_two)); break;
	case BLEND_DIFFERENCE: AVX_LOOP_BODY(_mm256_andnot_ps(v_sign, _mm256_sub_ps(vo, vs))); break;
	case BLEND_EXCLUSION: AVX_LOOP_BODY(_mm256_sub_ps(_mm256_add_ps(vo, vs), _mm256_mul_ps(v_two, _mm256_mul_ps(vo, vs)))); break;
	case BLEND_SUBTRACT: AVX_LOOP_BODY(_mm256_max_ps(_mm256_sub_ps(vo, vs), v_zero)); break;
	case BLEND_GRAIN_EXTRACT: AVX_LOOP_BODY(_mm256_min_ps(_mm256_max_ps(_mm256_add_ps(_mm256_sub_ps(vo, vs), v_half), v_zero), v_one)); break;
	case BLEND_GRAIN_MERGE: AVX_LOOP_BODY(_mm256_min_ps(_mm256_max_ps(_mm256_sub_ps(_mm256_add_ps(vo, vs), v_half), v_zero), v_one)); break;
	default: break;
	}
}

bool compose_blend_simd(BlendMode m, float *out, const float *src, int w, int h, float opacity) {
	if (!g_simd_blend || !compose_blend_simd_supported(m)) return false;
	if (opacity <= 0.0f || w <= 0 || h <= 0) return true;
	if (cpu_has_avx2()) compose_blend_avx2(m, out, src, w, h, opacity);
	else compose_blend_sse2(m, out, src, w, h, opacity);
	return true;
}

bool compose_blend_subrect_inplace(BlendMode mode, float *out, int out_w, int ox, int oy,
                                   const float *src, int sw, int sh, float opacity) {
	if (mode == BLEND_NORMAL || mode == BLEND_PASS_THROUGH) {
		if (opacity <= 0.0f) return true;
		for (int y = 0; y < sh; y++) {
			float *d = out + ((size_t)(oy + y) * (size_t)out_w + (size_t)ox) * 4;
			const float *s = src + (size_t)y * (size_t)sw * 4;
			for (int x = 0; x < sw; x++, d += 4, s += 4) {
				float sa = s[3] * opacity;
				if (sa <= 0.0f) continue;
				if (sa >= 1.0f) { d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = 1.0f; continue; }
				float da = d[3], oa = sa + da * (1.0f - sa);
				if (oa <= 0.0f) { d[0] = d[1] = d[2] = d[3] = 0.0f; continue; }
				float w = sa / oa;
				d[0] += (s[0] - d[0]) * w; d[1] += (s[1] - d[1]) * w; d[2] += (s[2] - d[2]) * w;
				d[3] = oa;
			}
		}
		return true;
	}
	if (!compose_simd_blend_enabled() || !compose_blend_simd_supported(mode)) return false;
	if (opacity <= 0.0f) return true;
	for (int y = 0; y < sh; y++) {
		float *d = out + ((size_t)(oy + y) * (size_t)out_w + (size_t)ox) * 4;
		const float *s = src + (size_t)y * (size_t)sw * 4;
		compose_blend_simd(mode, d, s, sw, 1, opacity);
	}
	return true;
}

void compose_mip_row_simd(uint8_t *o, const uint8_t *p0, const uint8_t *p1, int count) {
	int x = 0;
	if (cpu_has_avx2() && count >= 4) {
		const __m256i z = _mm256_setzero_si256(), two = _mm256_set1_epi16(2);
		for (; x + 4 <= count; x += 4, o += 16, p0 += 32, p1 += 32) {
			__m256i r0 = _mm256_loadu_si256((const __m256i *)p0);
			__m256i r1 = _mm256_loadu_si256((const __m256i *)p1);
			__m256i lo = _mm256_add_epi16(_mm256_unpacklo_epi8(r0, z), _mm256_unpacklo_epi8(r1, z));
			__m256i hi = _mm256_add_epi16(_mm256_unpackhi_epi8(r0, z), _mm256_unpackhi_epi8(r1, z));
			__m256i a = _mm256_unpacklo_epi64(lo, hi);
			__m256i b = _mm256_unpackhi_epi64(lo, hi);
			__m256i sum = _mm256_srli_epi16(_mm256_add_epi16(_mm256_add_epi16(a, b), two), 2);
			__m128i p_lo = _mm256_castsi256_si128(sum), p_hi = _mm256_extracti128_si256(sum, 1);
			_mm_storeu_si128((__m128i *)o, _mm_packus_epi16(p_lo, p_hi));
		}
	}
	const __m128i z128 = _mm_setzero_si128(), two128 = _mm_set1_epi16(2);
	for (; x + 2 <= count; x += 2, o += 8, p0 += 16, p1 += 16) {
		__m128i r0 = _mm_loadu_si128((const __m128i *)p0);
		__m128i r1 = _mm_loadu_si128((const __m128i *)p1);
		__m128i lo = _mm_add_epi16(_mm_unpacklo_epi8(r0, z128), _mm_unpacklo_epi8(r1, z128));
		__m128i hi = _mm_add_epi16(_mm_unpackhi_epi8(r0, z128), _mm_unpackhi_epi8(r1, z128));
		__m128i sum = _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(_mm_unpacklo_epi64(lo, hi), _mm_unpackhi_epi64(lo, hi)), two128), 2);
		_mm_storel_epi64((__m128i *)o, _mm_packus_epi16(sum, sum));
	}
	for (; x < count; x++, o += 4, p0 += 8, p1 += 8) {
		o[0] = (uint8_t)((p0[0] + p0[4] + p1[0] + p1[4] + 2) >> 2);
		o[1] = (uint8_t)((p0[1] + p0[5] + p1[1] + p1[5] + 2) >> 2);
		o[2] = (uint8_t)((p0[2] + p0[6] + p1[2] + p1[6] + 2) >> 2);
		o[3] = (uint8_t)((p0[3] + p0[7] + p1[3] + p1[7] + 2) >> 2);
	}
}

Tile *compose_find_direct_rgba8_tile(const Document *d, Rect r, const uint64_t *bits, int words) {
	if (!d || d->nlayers <= 0) return NULL;
	int w = rect_w(r), h = rect_h(r);
	if (w <= 0 || h <= 0) return NULL;
	int first = compose_first_layer_bits(d, r, bits, words);
	if (first < 0 || first >= d->nlayers) return NULL;
	for (int li = first + 1; li < d->nlayers; li++) {
		const Layer *l = d->layers[li];
		if (l->parent_id != 0 || !l->visible) continue;
		Rect lr = rect_make(r.x0 - l->ox, r.y0 - l->oy, r.x1 - l->ox, r.y1 - l->oy);
		if (l->kind == LAYER_ADJUSTMENT) {
			if ((l->blend == BLEND_NORMAL || l->blend == BLEND_PASS_THROUGH) && adjust_is_identity(&l->adjust)) continue;
			if (l->has_mask && l->mask_enabled) {
				layer_ensure_loaded(l);
				if (rect_is_empty(surface_nonzero_bounds_in(&l->mask, lr))) continue;
			}
		} else if (l->kind == LAYER_RASTER) {
			bool has_fx = l->fx && l->fx->on && l->opacity > 0.0f && l->fx_stack && (l->fx_stack->next + l->fx_stack->nover > 0);
			if (!has_fx && !l->recipe) {
				layer_ensure_loaded(l);
				if (!compose_surface_touches_rect(&l->pixels, lr)) continue;
			}
		}
		return NULL;
	}
	const Layer *top = d->layers[first];
	if (top->kind != LAYER_RASTER || !top->visible || top->clipped || top->parent_id != 0 || top->recipe) return NULL;
	if ((top->has_mask && top->mask_enabled) || top->knockout != 0 || top->ox != 0 || top->oy != 0) return NULL;
	if ((top->blend != BLEND_NORMAL && top->blend != BLEND_PASS_THROUGH) || top->opacity * top->fill_opacity < 1.0f) return NULL;
	if (!layer_blend_if_is_default(top)) return NULL;
	if (top->fx && top->fx->on && top->fx_stack && (top->fx_stack->next + top->fx_stack->nover > 0)) return NULL;
	if (top->pixels.fmt.mode != MODE_RGB || top->pixels.fmt.sample != SAMPLE_U8 || !top->pixels.fmt.alpha) return NULL;
	int tx = tile_of(r.x0), ty = tile_of(r.y0);
	if (tile_of(r.x1 - 1) != tx || tile_of(r.y1 - 1) != ty) return NULL;
	layer_ensure_loaded(top);
	Tile *pt = surface_tile_get(&top->pixels, tx, ty);
	if (!pt) return NULL;
	TileMeta tm;
	tile_meta_get(&top->pixels, pt, &tm);
	return tm.opaque ? pt : NULL;
}

bool compose_try_direct_rgba8_tile(const Document *d, Rect r, const uint64_t *bits, int words,
	uint8_t *dst_base, int dst_stride, int dst_ox, int dst_oy) {
	if (!dst_base) return false;
	Tile *pt = compose_find_direct_rgba8_tile(d, r, bits, words);
	if (!pt) return false;
	int w = rect_w(r), h = rect_h(r);
	const uint8_t *src = tile_pin(pt);
	int lx = r.x0 & (TILE_SIZE - 1), ly = r.y0 & (TILE_SIZE - 1);
	for (int y = 0; y < h; y++)
		memcpy(dst_base + ((size_t)(dst_oy + y) * dst_stride + dst_ox) * 4,
			src + ((size_t)(ly + y) * TILE_SIZE + lx) * 4, (size_t)w * 4);
	tile_unpin(pt);
	PC_COUNT(C_PIXELS_COMPOSED, (int64_t)w * h);
	return true;
}
