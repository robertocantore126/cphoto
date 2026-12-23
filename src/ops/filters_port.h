/* Helpers shared by the filters ported from PhotoCraft crates/algo (filters_oil.c,
 * filters_stylize.c, filters_blur_gallery.c, filters_relight.c, filters_inpaint*.c). */
#ifndef PC_FILTERS_PORT_H
#define PC_FILTERS_PORT_H

#include "base.h"
#include <math.h>
#include <stdint.h>
#include <stddef.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static inline float fp_clampf(float v, float lo, float hi) { return v != v ? lo : v < lo ? lo : v > hi ? hi : v; }
static inline int fp_clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

/* noise.rs hash01: a hash of (x, y, channel, seed) in [0, 1) */
static inline float fp_hash01(int x, int y, uint32_t c, uint32_t seed) {
	uint32_t h = ((uint32_t)x * 0x8da6b343u) ^ ((uint32_t)y * 0xd8163841u) ^ (c * 0xcb1ab31fu) ^ (seed * 0x9e3779b9u);
	h ^= h >> 16;
	h *= 0x7feb352du;
	h ^= h >> 15;
	h *= 0x846ca68bu;
	h ^= h >> 16;
	return (float)(h >> 8) / (float)(1u << 24);
}

/* fxutil.rs smoothstep */
static inline float fp_smoothstep(float e0, float e1, float x) {
	if (e1 <= e0) return x >= e1 ? 1.0f : 0.0f;
	float t = fp_clampf((x - e0) / (e1 - e0), 0.0f, 1.0f);
	return t * t * (3.0f - 2.0f * t);
}

/* fxutil.rs gauss_blur_n (three box passes, Kovesi's radii): filters_gallery_util.c */
void fg_gauss_blur_n(float *buf, size_t w, size_t h, size_t n, float sigma);
static inline void fp_gauss_blur_n(float *buf, size_t w, size_t h, size_t n, float sigma) { fg_gauss_blur_n(buf, w, h, n, sigma); }

#endif
