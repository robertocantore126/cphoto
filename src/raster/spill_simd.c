/* AVX2 + SSE2 planar RGBA8 shuffle/unshuffle for spill RAM-tier compression (L0). */
#define PC_MEM_TAG MEM_TILE
#include "spill.h"
#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_AMD64))
#include <immintrin.h>
#endif

void spill_shuffle_rgba8(const uint8_t *src, uint8_t *dst) {
	uint8_t *r = dst, *g = dst + 65536, *b = dst + 131072, *a = dst + 196608;
#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_AMD64))
	if (cpu_has_avx2()) {
		__m256i sh = _mm256_setr_epi8(
			0, 4, 8, 12, 1, 5, 9, 13, 2, 6, 10, 14, 3, 7, 11, 15,
			0, 4, 8, 12, 1, 5, 9, 13, 2, 6, 10, 14, 3, 7, 11, 15);
		for (size_t i = 0; i < 65536; i += 16) {
			__m256i s0 = _mm256_shuffle_epi8(_mm256_loadu_si256((const __m256i *)(src + i * 4)), sh);
			__m256i s1 = _mm256_shuffle_epi8(_mm256_loadu_si256((const __m256i *)(src + i * 4 + 32)), sh);
			__m128i p0 = _mm256_castsi256_si128(s0), p1 = _mm256_extracti128_si256(s0, 1);
			__m128i p2 = _mm256_castsi256_si128(s1), p3 = _mm256_extracti128_si256(s1, 1);
			__m128i a0 = _mm_unpacklo_epi32(p0, p1), a1 = _mm_unpacklo_epi32(p2, p3);
			__m128i b0 = _mm_unpackhi_epi32(p0, p1), b1 = _mm_unpackhi_epi32(p2, p3);
			_mm_storeu_si128((__m128i *)(r + i), _mm_unpacklo_epi64(a0, a1));
			_mm_storeu_si128((__m128i *)(g + i), _mm_unpackhi_epi64(a0, a1));
			_mm_storeu_si128((__m128i *)(b + i), _mm_unpacklo_epi64(b0, b1));
			_mm_storeu_si128((__m128i *)(a + i), _mm_unpackhi_epi64(b0, b1));
		}
		return;
	}
#endif
	for (size_t i = 0; i < 65536; i++) {
		const uint8_t *p = src + i * 4;
		r[i] = p[0]; g[i] = p[1]; b[i] = p[2]; a[i] = p[3];
	}
}

void spill_unshuffle_rgba8(const uint8_t *src, uint8_t *dst) {
	const uint8_t *r = src, *g = src + 65536, *b = src + 131072, *a = src + 196608;
#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_AMD64))
	if (cpu_has_avx2()) {
		for (size_t i = 0; i < 65536; i += 32) {
			__m256i vr = _mm256_loadu_si256((const __m256i *)(r + i)), vg = _mm256_loadu_si256((const __m256i *)(g + i));
			__m256i vb = _mm256_loadu_si256((const __m256i *)(b + i)), va = _mm256_loadu_si256((const __m256i *)(a + i));
			__m256i rg0 = _mm256_unpacklo_epi8(vr, vg), rg1 = _mm256_unpackhi_epi8(vr, vg);
			__m256i ba0 = _mm256_unpacklo_epi8(vb, va), ba1 = _mm256_unpackhi_epi8(vb, va);
			__m256i p0 = _mm256_unpacklo_epi16(rg0, ba0), p1 = _mm256_unpackhi_epi16(rg0, ba0);
			__m256i p2 = _mm256_unpacklo_epi16(rg1, ba1), p3 = _mm256_unpackhi_epi16(rg1, ba1);
			_mm256_storeu_si256((__m256i *)(dst + i * 4),      _mm256_permute2x128_si256(p0, p1, 0x20));
			_mm256_storeu_si256((__m256i *)(dst + i * 4 + 32), _mm256_permute2x128_si256(p2, p3, 0x20));
			_mm256_storeu_si256((__m256i *)(dst + i * 4 + 64), _mm256_permute2x128_si256(p0, p1, 0x31));
			_mm256_storeu_si256((__m256i *)(dst + i * 4 + 96), _mm256_permute2x128_si256(p2, p3, 0x31));
		}
		return;
	}
	for (size_t i = 0; i < 65536; i += 16) {
		__m128i vr = _mm_loadu_si128((const __m128i *)(r + i)), vg = _mm_loadu_si128((const __m128i *)(g + i));
		__m128i vb = _mm_loadu_si128((const __m128i *)(b + i)), va = _mm_loadu_si128((const __m128i *)(a + i));
		__m128i rg0 = _mm_unpacklo_epi8(vr, vg), rg1 = _mm_unpackhi_epi8(vr, vg);
		__m128i ba0 = _mm_unpacklo_epi8(vb, va), ba1 = _mm_unpackhi_epi8(vb, va);
		_mm_storeu_si128((__m128i *)(dst + i * 4),      _mm_unpacklo_epi16(rg0, ba0));
		_mm_storeu_si128((__m128i *)(dst + i * 4 + 16), _mm_unpackhi_epi16(rg0, ba0));
		_mm_storeu_si128((__m128i *)(dst + i * 4 + 32), _mm_unpacklo_epi16(rg1, ba1));
		_mm_storeu_si128((__m128i *)(dst + i * 4 + 48), _mm_unpackhi_epi16(rg1, ba1));
	}
#else
	for (size_t i = 0; i < 65536; i++) {
		uint8_t *p = dst + i * 4;
		p[0] = r[i]; p[1] = g[i]; p[2] = b[i]; p[3] = a[i];
	}
#endif
}
