/* AVX2 rows of the brush: eight pixels at once, with the operations of the scalar code in paint.c in the same order, so the
 * result is the same to the last bit (test_brush_simd). No fused multiply-add: it rounds once where the scalar code does twice. */
#include "paint_simd.h"
#include <immintrin.h>

int paint_simd_dab_span(float *dst, int n, const float *lut, int lut_n, float px0, float cx, float dy2, float inv, float flow, float ceil_) {
	const __m256 vdy2 = _mm256_set1_ps(dy2), vinv = _mm256_set1_ps(inv), vflow = _mm256_set1_ps(flow), vceil = _mm256_set1_ps(ceil_), vz = _mm256_setzero_ps();
	const __m256 vstep = _mm256_set_ps(7.5f, 6.5f, 5.5f, 4.5f, 3.5f, 2.5f, 1.5f, 0.5f), vcx = _mm256_set1_ps(cx), vn = _mm256_set1_ps((float)lut_n);
	const __m256i last = _mm256_set1_epi32(lut_n - 1);
	int i = 0;
	for (; i + 8 <= n; i += 8) {
		__m256 dx = _mm256_sub_ps(_mm256_add_ps(_mm256_set1_ps(px0 + (float)i), vstep), vcx);
		__m256 t = _mm256_mul_ps(_mm256_add_ps(_mm256_mul_ps(dx, dx), vdy2), vinv);
		__m256 in = _mm256_and_ps(_mm256_cmp_ps(t, vn, _CMP_LT_OQ), _mm256_cmp_ps(t, vz, _CMP_GE_OQ));
		if (!_mm256_movemask_ps(in)) continue;
		__m256i ix = _mm256_min_epi32(_mm256_cvttps_epi32(_mm256_and_ps(t, in)), last);
		__m256 a = _mm256_i32gather_ps(lut, ix, 4), b = _mm256_i32gather_ps(lut + 1, ix, 4);
		__m256 v = _mm256_add_ps(a, _mm256_mul_ps(_mm256_sub_ps(b, a), _mm256_sub_ps(t, _mm256_cvtepi32_ps(ix))));
		v = _mm256_mul_ps(_mm256_and_ps(v, in), vflow);
		__m256 cur = _mm256_loadu_ps(dst + i);
		_mm256_storeu_ps(dst + i, _mm256_add_ps(cur, _mm256_mul_ps(v, _mm256_max_ps(_mm256_sub_ps(vceil, cur), vz))));
	}
	_mm256_zeroupper();
	return i;
}

static inline __m256 channel(__m256i p, int sh) { return _mm256_cvtepi32_ps(_mm256_and_si256(_mm256_srli_epi32(p, sh), _mm256_set1_epi32(255))); }

/* p + (to - p) * w, rounded and kept in 0..255 */
static inline __m256i toward(__m256 p, __m256 to, __m256 w) {
	__m256i v = _mm256_cvttps_epi32(_mm256_add_ps(_mm256_add_ps(p, _mm256_mul_ps(_mm256_sub_ps(to, p), w)), _mm256_set1_ps(0.5f)));
	return _mm256_min_epi32(_mm256_max_epi32(v, _mm256_setzero_si256()), _mm256_set1_epi32(255));
}

int paint_simd_row_normal(uint8_t *dst, const uint8_t *pre, uint32_t def_px, const float *crow, const float *srow, int n,
                          float op, const float src[4], uint32_t solid_px, bool lock_alpha) {
	const __m256 vz = _mm256_setzero_ps(), v1 = _mm256_set1_ps(1.0f), vop = _mm256_set1_ps(op), k255 = _mm256_set1_ps(255.0f), inv = _mm256_set1_ps(1.0f / 255.0f);
	const __m256 to0 = _mm256_set1_ps(src[0] * 255.0f), to1 = _mm256_set1_ps(src[1] * 255.0f), to2 = _mm256_set1_ps(src[2] * 255.0f);
	const __m256i solid = _mm256_set1_epi32((int)solid_px), rgb = _mm256_set1_epi32(0xFFFFFF), def = _mm256_set1_epi32((int)def_px);
	int i = 0;
	for (; i + 8 <= n; i += 8) {
		__m256 c = _mm256_loadu_ps(crow + i);
		if (srow) c = _mm256_mul_ps(c, _mm256_loadu_ps(srow + i));
		__m256 on = _mm256_cmp_ps(c, vz, _CMP_GT_OQ);
		if (!_mm256_movemask_ps(on)) continue;
		__m256 a = _mm256_mul_ps(c, vop), full = _mm256_cmp_ps(a, v1, _CMP_GE_OQ);
		__m256i *o = (__m256i *)(dst + (size_t)i * 4u), out;
		if (!lock_alpha && _mm256_movemask_ps(full) == 0xFF) { _mm256_storeu_si256(o, solid); continue; }
		__m256i p = pre ? _mm256_loadu_si256((const __m256i *)(pre + (size_t)i * 4u)) : def;
		__m256 pa = channel(p, 24), w = a;
		__m256i none = _mm256_cmpeq_epi32(_mm256_srli_epi32(p, 24), _mm256_setzero_si256()), al;
		if (lock_alpha) { on = _mm256_andnot_ps(_mm256_castsi256_ps(none), on); al = _mm256_andnot_si256(rgb, p); }
		else {
			__m256 ao = _mm256_add_ps(a, _mm256_mul_ps(_mm256_mul_ps(pa, inv), _mm256_sub_ps(v1, a)));
			w = _mm256_div_ps(a, ao);
			al = _mm256_slli_epi32(_mm256_cvttps_epi32(_mm256_add_ps(_mm256_mul_ps(ao, k255), _mm256_set1_ps(0.5f))), 24);
		}
		out = _mm256_or_si256(toward(channel(p, 0), to0, w), _mm256_or_si256(_mm256_slli_epi32(toward(channel(p, 8), to1, w), 8), _mm256_slli_epi32(toward(channel(p, 16), to2, w), 16)));
		if (!lock_alpha) out = _mm256_blendv_epi8(out, _mm256_and_si256(solid, rgb), none);
		out = _mm256_or_si256(out, al);
		if (!lock_alpha) out = _mm256_blendv_epi8(out, solid, _mm256_castps_si256(full));
		_mm256_storeu_si256(o, _mm256_blendv_epi8(_mm256_loadu_si256(o), out, _mm256_castps_si256(on)));
	}
	_mm256_zeroupper();
	return i;
}
