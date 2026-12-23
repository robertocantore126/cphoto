/* A tile made smaller by averaging: what a zoomed-out view draws. */
#define PC_MEM_TAG MEM_TILE
#include "raster.h"
#include <string.h>
#if defined(_MSC_VER) && defined(_M_X64)
#include <intrin.h>
#include <immintrin.h>
#endif

#if defined(_MSC_VER) && defined(_M_X64)
static void downsample_tile_rgba8_avx2(const uint8_t *src, uint8_t *dst, int level) {
	int step = 1 << level, dim = TILE_SIZE >> level, area = step * step, half = area >> 1, sh = 2 * level;
	__m256i zero = _mm256_setzero_si256();
	__m256i mask_rgb = _mm256_setr_epi16(-1, -1, -1, 0, -1, -1, -1, 0, -1, -1, -1, 0, -1, -1, -1, 0);
	__m256i one_a = _mm256_setr_epi16(0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1);
	for (int y = 0; y < dim; y++) {
		uint8_t *o = dst + (size_t)y * dim * 4u;
		int sy0 = y << level;
		for (int x = 0; x < dim; x++, o += 4) {
			__m256i sum = zero;
			int sx0 = x << level;
			if (step == 4) {
				for (int dy = 0; dy < 4; dy += 2) {
					const uint8_t *r0 = src + ((size_t)(sy0 + dy) * TILE_SIZE + sx0) * 4u;
					__m256i raw = _mm256_set_m128i(_mm_loadu_si128((const __m128i *)(r0 + TILE_SIZE * 4u)), _mm_loadu_si128((const __m128i *)r0));
					__m256i lo = _mm256_unpacklo_epi8(raw, zero), hi = _mm256_unpackhi_epi8(raw, zero);
					__m256i alo = _mm256_or_si256(_mm256_and_si256(_mm256_shufflehi_epi16(_mm256_shufflelo_epi16(lo, 0xFF), 0xFF), mask_rgb), one_a);
					__m256i ahi = _mm256_or_si256(_mm256_and_si256(_mm256_shufflehi_epi16(_mm256_shufflelo_epi16(hi, 0xFF), 0xFF), mask_rgb), one_a);
					__m256i plo = _mm256_mullo_epi16(lo, alo), phi = _mm256_mullo_epi16(hi, ahi);
					sum = _mm256_add_epi32(sum, _mm256_add_epi32(_mm256_unpacklo_epi16(plo, zero), _mm256_unpackhi_epi16(plo, zero)));
					sum = _mm256_add_epi32(sum, _mm256_add_epi32(_mm256_unpacklo_epi16(phi, zero), _mm256_unpackhi_epi16(phi, zero)));
				}
			} else {
				for (int dy = 0; dy < step; dy++) {
					const uint8_t *sr = src + ((size_t)(sy0 + dy) * TILE_SIZE + sx0) * 4u;
					for (int dx = 0; dx < step; dx += 8, sr += 32) {
						__m256i raw = _mm256_loadu_si256((const __m256i *)sr);
						__m256i lo = _mm256_unpacklo_epi8(raw, zero), hi = _mm256_unpackhi_epi8(raw, zero);
						__m256i alo = _mm256_or_si256(_mm256_and_si256(_mm256_shufflehi_epi16(_mm256_shufflelo_epi16(lo, 0xFF), 0xFF), mask_rgb), one_a);
						__m256i ahi = _mm256_or_si256(_mm256_and_si256(_mm256_shufflehi_epi16(_mm256_shufflelo_epi16(hi, 0xFF), 0xFF), mask_rgb), one_a);
						__m256i plo = _mm256_mullo_epi16(lo, alo), phi = _mm256_mullo_epi16(hi, ahi);
						sum = _mm256_add_epi32(sum, _mm256_add_epi32(_mm256_unpacklo_epi16(plo, zero), _mm256_unpackhi_epi16(plo, zero)));
						sum = _mm256_add_epi32(sum, _mm256_add_epi32(_mm256_unpacklo_epi16(phi, zero), _mm256_unpackhi_epi16(phi, zero)));
					}
				}
			}
			uint32_t v[4];
			_mm_storeu_si128((__m128i *)v, _mm_add_epi32(_mm256_castsi256_si128(sum), _mm256_extracti128_si256(sum, 1)));
			uint32_t a = v[3], ao = (a + (uint32_t)half) >> sh;
			if (a == 0u || ao == 0u) { o[0] = o[1] = o[2] = o[3] = 0u; }
			else if (a == (uint32_t)area * 255u) {
				o[0] = (uint8_t)(((v[0] / 255u) + (uint32_t)half) >> sh);
				o[1] = (uint8_t)(((v[1] / 255u) + (uint32_t)half) >> sh);
				o[2] = (uint8_t)(((v[2] / 255u) + (uint32_t)half) >> sh);
				o[3] = 255u;
			} else {
				float inv = 1.0f / (float)a;
				o[0] = (uint8_t)((float)v[0] * inv + 0.5f);
				o[1] = (uint8_t)((float)v[1] * inv + 0.5f);
				o[2] = (uint8_t)((float)v[2] * inv + 0.5f);
				o[3] = (uint8_t)ao;
			}
		}
	}
}
#endif

void tile_downsample_rgba8(const uint8_t *src, uint8_t *dst, int level) {
	int step = 1 << level, dim = TILE_SIZE >> level, area = step * step, half = area >> 1, sh = 2 * level;
#if defined(_MSC_VER) && defined(_M_X64)
	if (step >= 4 && cpu_has_avx2()) { downsample_tile_rgba8_avx2(src, dst, level); return; }
	if (step >= 4) {
		__m128i zero = _mm_setzero_si128();
		__m128i mask_rgb = _mm_setr_epi16(-1, -1, -1, 0, -1, -1, -1, 0);
		__m128i one_a = _mm_setr_epi16(0, 0, 0, 1, 0, 0, 0, 1);
		for (int y = 0; y < dim; y++) {
			uint8_t *o = dst + (size_t)y * dim * 4u;
			int sy0 = y << level;
			for (int x = 0; x < dim; x++, o += 4) {
				__m128i sum = zero;
				int sx0 = x << level;
				for (int dy = 0; dy < step; dy++) {
					const uint8_t *sr = src + ((size_t)(sy0 + dy) * TILE_SIZE + sx0) * 4u;
					for (int dx = 0; dx < step; dx += 4, sr += 16) {
						__m128i raw = _mm_loadu_si128((const __m128i *)sr);
						__m128i lo = _mm_unpacklo_epi8(raw, zero), hi = _mm_unpackhi_epi8(raw, zero);
						__m128i alo = _mm_or_si128(_mm_and_si128(_mm_shufflehi_epi16(_mm_shufflelo_epi16(lo, 0xFF), 0xFF), mask_rgb), one_a);
						__m128i ahi = _mm_or_si128(_mm_and_si128(_mm_shufflehi_epi16(_mm_shufflelo_epi16(hi, 0xFF), 0xFF), mask_rgb), one_a);
						__m128i plo = _mm_mullo_epi16(lo, alo), phi = _mm_mullo_epi16(hi, ahi);
						sum = _mm_add_epi32(sum, _mm_add_epi32(_mm_unpacklo_epi16(plo, zero), _mm_unpackhi_epi16(plo, zero)));
						sum = _mm_add_epi32(sum, _mm_add_epi32(_mm_unpacklo_epi16(phi, zero), _mm_unpackhi_epi16(phi, zero)));
					}
				}
				uint32_t v[4];
				_mm_storeu_si128((__m128i *)v, sum);
				uint32_t a = v[3], ao = (a + (uint32_t)half) >> sh;
				if (a == 0u || ao == 0u) { o[0] = o[1] = o[2] = o[3] = 0u; }
				else if (a == (uint32_t)area * 255u) {
					o[0] = (uint8_t)(((v[0] / 255u) + (uint32_t)half) >> sh);
					o[1] = (uint8_t)(((v[1] / 255u) + (uint32_t)half) >> sh);
					o[2] = (uint8_t)(((v[2] / 255u) + (uint32_t)half) >> sh);
					o[3] = 255u;
				} else {
					float inv = 1.0f / (float)a;
					o[0] = (uint8_t)((float)v[0] * inv + 0.5f);
					o[1] = (uint8_t)((float)v[1] * inv + 0.5f);
					o[2] = (uint8_t)((float)v[2] * inv + 0.5f);
					o[3] = (uint8_t)ao;
				}
			}
		}
		return;
	}
#endif
	for (int y = 0; y < dim; y++) {
		uint8_t *o = dst + (size_t)y * dim * 4u;
		for (int x = 0; x < dim; x++, o += 4) {
			uint32_t r = 0, g = 0, b = 0, a = 0;
			int sy0 = y << level, sx0 = x << level;
			for (int dy = 0; dy < step; dy++) {
				const uint8_t *sr = src + ((size_t)(sy0 + dy) * TILE_SIZE + sx0) * 4u;
				for (int dx = 0; dx < step; dx++, sr += 4) {
					uint32_t sa = sr[3];
					r += sr[0] * sa; g += sr[1] * sa; b += sr[2] * sa; a += sa;
				}
			}
			uint32_t ao = (a + (uint32_t)half) >> sh;
			if (a == 0u || ao == 0u) { o[0] = o[1] = o[2] = o[3] = 0u; }
			else {
				float inv = 1.0f / (float)a;
				o[0] = (uint8_t)((float)r * inv + 0.5f);
				o[1] = (uint8_t)((float)g * inv + 0.5f);
				o[2] = (uint8_t)((float)b * inv + 0.5f);
				o[3] = (uint8_t)ao;
			}
		}
	}
}
