/* 16-bit premultiplied RGBA CPU compositing kernels (L3, Engine Plan P5.1).
 * Half the memory bandwidth of float32 RGBA (8 B/px vs 16 B/px) with exact
 * 0..65535 fixed-point Porter-Duff math for 8- and 16-bit documents. */
#define PC_MEM_TAG MEM_SCRATCH
#include "compose.h"
#include "trace/trace.h"
#include <emmintrin.h>

static inline uint32_t mul16(uint32_t a, uint32_t b) {
	/* Exact rounded (a * b) / 65535 for a, b in [0, 65535] */
	uint32_t t = a * b + 32768u;
	return (t + (t >> 16)) >> 16;
}

static inline uint32_t div16(uint32_t num, uint32_t den) {
	if (den == 0u) return 0u;
	uint32_t v = (num * 65535u + (den >> 1)) / den;
	return v > 65535u ? 65535u : v;
}

void compose_u16_pack_rgba8_premul(uint16_t *dst, const uint8_t *rgba8, size_t n) {
	for (size_t i = 0; i < n; i++) {
		const uint8_t *s = rgba8 + i * 4;
		uint16_t *d = dst + i * 4;
		uint32_t a = (uint32_t)s[3] * 257u;
		if (a == 0u) { d[0] = d[1] = d[2] = d[3] = 0; continue; }
		if (a == 65535u) {
			d[0] = (uint16_t)((uint32_t)s[0] * 257u);
			d[1] = (uint16_t)((uint32_t)s[1] * 257u);
			d[2] = (uint16_t)((uint32_t)s[2] * 257u);
			d[3] = 65535u;
			continue;
		}
		d[0] = (uint16_t)mul16((uint32_t)s[0] * 257u, a);
		d[1] = (uint16_t)mul16((uint32_t)s[1] * 257u, a);
		d[2] = (uint16_t)mul16((uint32_t)s[2] * 257u, a);
		d[3] = (uint16_t)a;
	}
}

void compose_u16_unpack_rgba8(uint8_t *dst_rgba8, const uint16_t *src, size_t n) {
	for (size_t i = 0; i < n; i++) {
		const uint16_t *s = src + i * 4;
		uint8_t *d = dst_rgba8 + i * 4;
		uint32_t a = s[3];
		if (a == 0u) { d[0] = d[1] = d[2] = d[3] = 0; continue; }
		if (a == 65535u) {
			d[0] = (uint8_t)((s[0] * 255u + 32768u) / 65535u);
			d[1] = (uint8_t)((s[1] * 255u + 32768u) / 65535u);
			d[2] = (uint8_t)((s[2] * 255u + 32768u) / 65535u);
			d[3] = 255u;
			continue;
		}
		d[0] = (uint8_t)imin(255, (int)((s[0] * 255u + (a >> 1)) / a));
		d[1] = (uint8_t)imin(255, (int)((s[1] * 255u + (a >> 1)) / a));
		d[2] = (uint8_t)imin(255, (int)((s[2] * 255u + (a >> 1)) / a));
		d[3] = (uint8_t)((a * 255u + 32768u) / 65535u);
	}
}

/* SSE2 helper: rounded (v * s) / 65535 for 4 lanes in uint16_t (packed in low 64 bits). */
static inline __m128i sse_mul16_lo(__m128i v, __m128i s) {
	__m128i z = _mm_setzero_si128(), half = _mm_set1_epi32(32768);
	__m128i v32 = _mm_unpacklo_epi16(v, z);
	__m128i s32 = _mm_unpacklo_epi16(s, z);
	/* Pure SSE2 16x16->32 multiply via mullo + mulhi + unpack */
	__m128i lo = _mm_mullo_epi16(v, s);
	__m128i hi = _mm_mulhi_epu16(v, s);
	__m128i p32 = _mm_unpacklo_epi16(lo, hi);
	(void)v32; (void)s32;
	__m128i t = _mm_add_epi32(p32, half);
	__m128i res = _mm_srli_epi32(_mm_add_epi32(t, _mm_srli_epi32(t, 16)), 16);
	/* Pack 4 unsigned 16-bit lanes back into low 64 bits */
	__m128i sh = _mm_shufflelo_epi16(res, _MM_SHUFFLE(2, 0, 2, 0));
	__m128i sh_hi = _mm_shufflehi_epi16(res, _MM_SHUFFLE(2, 0, 2, 0));
	return _mm_unpacklo_epi32(sh, _mm_srli_si128(sh_hi, 8));
}

void compose_u16_over_premul(uint16_t *dst, const uint16_t *src, size_t n, uint16_t opacity) {
	if (opacity == 0u || n == 0) return;
	bool simd = compose_simd_blend_enabled();
	__m128i vop = _mm_set1_epi16((short)opacity);
	for (size_t i = 0; i < n; i++) {
		const uint16_t *s = src + i * 4;
		uint16_t *d = dst + i * 4;
		uint32_t sa = opacity == 65535u ? s[3] : mul16(s[3], opacity);
		if (sa == 0u) continue;
		if (sa == 65535u) {
			d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = 65535u;
			continue;
		}
		if (simd) {
			__m128i vs = _mm_loadl_epi64((const __m128i *)s);
			if (opacity != 65535u) vs = sse_mul16_lo(vs, vop);
			__m128i vd = _mm_loadl_epi64((const __m128i *)d);
			__m128i vinv = _mm_set1_epi16((short)(65535u - sa));
			__m128i vo = _mm_adds_epu16(vs, sse_mul16_lo(vd, vinv));
			_mm_storel_epi64((__m128i *)d, vo);
		} else {
			uint32_t inv = 65535u - sa;
			uint32_t sr = opacity == 65535u ? s[0] : mul16(s[0], opacity);
			uint32_t sg = opacity == 65535u ? s[1] : mul16(s[1], opacity);
			uint32_t sb = opacity == 65535u ? s[2] : mul16(s[2], opacity);
			d[0] = (uint16_t)imin(65535, (int)(sr + mul16(d[0], inv)));
			d[1] = (uint16_t)imin(65535, (int)(sg + mul16(d[1], inv)));
			d[2] = (uint16_t)imin(65535, (int)(sb + mul16(d[2], inv)));
			d[3] = (uint16_t)imin(65535, (int)(sa + mul16(d[3], inv)));
		}
	}
}

bool compose_u16_blend(BlendMode m, uint16_t *dst, const uint16_t *src, size_t n, uint16_t opacity) {
	if (m == BLEND_NORMAL || m == BLEND_PASS_THROUGH) {
		compose_u16_over_premul(dst, src, n, opacity);
		return true;
	}
	if (m != BLEND_MULTIPLY && m != BLEND_SCREEN && m != BLEND_DARKEN && m != BLEND_LIGHTEN)
		return false;
	if (opacity == 0u || n == 0) return true;
	for (size_t i = 0; i < n; i++) {
		const uint16_t *s = src + i * 4;
		uint16_t *d = dst + i * 4;
		uint32_t sa = opacity == 65535u ? s[3] : mul16(s[3], opacity);
		if (sa == 0u) continue;
		uint32_t sr = opacity == 65535u ? s[0] : mul16(s[0], opacity);
		uint32_t sg = opacity == 65535u ? s[1] : mul16(s[1], opacity);
		uint32_t sb = opacity == 65535u ? s[2] : mul16(s[2], opacity);
		uint32_t da = d[3];
		if (da == 0u) {
			d[0] = (uint16_t)sr; d[1] = (uint16_t)sg; d[2] = (uint16_t)sb; d[3] = (uint16_t)sa;
			continue;
		}
		uint32_t inv_sa = 65535u - sa, inv_da = 65535u - da;
		uint32_t sc[3] = { sr, sg, sb };
		for (int c = 0; c < 3; c++) {
			uint32_t dc = d[c], b = 0;
			if (m == BLEND_MULTIPLY) {
				b = mul16(sc[c], dc);
			} else if (m == BLEND_SCREEN) {
				uint32_t s_da = mul16(sc[c], da), d_sa = mul16(dc, sa);
				b = s_da + d_sa - mul16(sc[c], dc);
			} else if (m == BLEND_DARKEN) {
				uint32_t s_da = mul16(sc[c], da), d_sa = mul16(dc, sa);
				b = s_da < d_sa ? s_da : d_sa;
			} else { /* BLEND_LIGHTEN */
				uint32_t s_da = mul16(sc[c], da), d_sa = mul16(dc, sa);
				b = s_da > d_sa ? s_da : d_sa;
			}
			uint32_t out = mul16(sc[c], inv_da) + mul16(dc, inv_sa) + b;
			d[c] = (uint16_t)(out > 65535u ? 65535u : out);
		}
		uint32_t oa = sa + mul16(da, inv_sa);
		d[3] = (uint16_t)(oa > 65535u ? 65535u : oa);
	}
	return true;
}

void compose_u16_over_f32_straight(float *out, const uint16_t *premul_u16, int tile_w, int x0, int y0, int w, int h) {
	const float inv65 = 1.0f / 65535.0f;
	for (int y = 0; y < h; y++) {
		const uint16_t *s = premul_u16 + ((size_t)(y0 + y) * (size_t)tile_w + (size_t)x0) * 4;
		float *d = out + (size_t)y * (size_t)w * 4;
		for (int x = 0; x < w; x++, s += 4, d += 4) {
			uint16_t sau = s[3];
			if (sau == 0u) continue;
			if (sau == 65535u) {
				d[0] = (float)s[0] * inv65;
				d[1] = (float)s[1] * inv65;
				d[2] = (float)s[2] * inv65;
				d[3] = 1.0f;
				continue;
			}
			float sa = (float)sau * inv65, da = d[3];
			float oa = sa + da * (1.0f - sa);
			if (oa <= 0.0f) { d[0] = d[1] = d[2] = d[3] = 0.0f; continue; }
			float inv_oa = 1.0f / oa, k = da * (1.0f - sa);
			d[0] = ((float)s[0] * inv65 + d[0] * k) * inv_oa;
			d[1] = ((float)s[1] * inv65 + d[1] * k) * inv_oa;
			d[2] = ((float)s[2] * inv65 + d[2] * k) * inv_oa;
			d[3] = oa;
		}
	}
}
