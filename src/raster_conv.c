/* babl-style row-conversion dispatch (GEGL babl_fish) and single-tile zero-copy read
 * (GEGL gegl_buffer_linear_open). Dispatches one specialized row kernel per PixelFormat
 * instead of per-pixel pf_to_rgba/pf_from_rgba switches. */
#define PC_MEM_TAG MEM_TILE
#include "raster.h"
#include <emmintrin.h>
#include <string.h>

static void row_rgba16_to_f32(float *o, const uint8_t *src, int count) {
	const uint16_t *p = (const uint16_t *)src;
	const __m128 inv = _mm_set1_ps(1.0f / 65535.0f);
	const __m128i z = _mm_setzero_si128();
	int x = 0;
	for (; x + 2 <= count; x += 2, o += 8, p += 8) {
		__m128i raw = _mm_loadu_si128((const __m128i *)p);
		_mm_storeu_ps(o, _mm_mul_ps(_mm_cvtepi32_ps(_mm_unpacklo_epi16(raw, z)), inv));
		_mm_storeu_ps(o + 4, _mm_mul_ps(_mm_cvtepi32_ps(_mm_unpackhi_epi16(raw, z)), inv));
	}
	for (; x < count; x++, o += 4, p += 4) {
		o[0] = (float)p[0] * (1.0f / 65535.0f);
		o[1] = (float)p[1] * (1.0f / 65535.0f);
		o[2] = (float)p[2] * (1.0f / 65535.0f);
		o[3] = (float)p[3] * (1.0f / 65535.0f);
	}
}

static void row_rgba32f_to_f32(float *o, const uint8_t *src, int count) {
	memcpy(o, src, (size_t)count * 4 * sizeof(float));
}

static void row_gray8_to_f32(float *o, const uint8_t *src, int count) {
	const float inv = 1.0f / 255.0f;
	for (int x = 0; x < count; x++, o += 4) {
		float v = (float)src[x] * inv;
		o[0] = o[1] = o[2] = v;
		o[3] = 1.0f;
	}
}

static void row_graya8_to_f32(float *o, const uint8_t *src, int count) {
	const float inv = 1.0f / 255.0f;
	for (int x = 0; x < count; x++, o += 4, src += 2) {
		float v = (float)src[0] * inv;
		o[0] = o[1] = o[2] = v;
		o[3] = (float)src[1] * inv;
	}
}

RasterRowToRgbaFn raster_row_to_rgba_fn(PixelFormat f) {
	if (f.mode == MODE_RGB && f.alpha) {
		if (f.sample == SAMPLE_U16) return row_rgba16_to_f32;
		if (f.sample == SAMPLE_F32) return row_rgba32f_to_f32;
	}
	if (f.mode == MODE_GRAYSCALE && f.sample == SAMPLE_U8)
		return f.alpha ? row_graya8_to_f32 : row_gray8_to_f32;
	return NULL;
}

static void row_rgba16_from_f32(uint8_t *dst, const float *in, int count) {
	uint16_t *p = (uint16_t *)dst;
	for (int x = 0; x < count * 4; x++) {
		float v = fclamp(in[x], 0.0f, 1.0f);
		p[x] = (uint16_t)(v * 65535.0f + 0.5f);
	}
}

static void row_rgba32f_from_f32(uint8_t *dst, const float *in, int count) {
	memcpy(dst, in, (size_t)count * 4 * sizeof(float));
}

static void row_gray8_from_f32(uint8_t *dst, const float *in, int count) {
	for (int x = 0; x < count; x++, in += 4) {
		float lum = fclamp(0.299f * in[0] + 0.587f * in[1] + 0.114f * in[2], 0.0f, 1.0f); /* Rec.601, as pf_from_rgba */
		dst[x] = (uint8_t)(lum * 255.0f + 0.5f);
	}
}

RasterRowFromRgbaFn raster_row_from_rgba_fn(PixelFormat f) {
	if (f.mode == MODE_RGB && f.alpha) {
		if (f.sample == SAMPLE_U16) return row_rgba16_from_f32;
		if (f.sample == SAMPLE_F32) return row_rgba32f_from_f32;
	}
	if (f.mode == MODE_GRAYSCALE && f.sample == SAMPLE_U8 && !f.alpha)
		return row_gray8_from_f32;
	return NULL;
}

/* Single-tile zero-copy read (GEGL gegl_buffer_linear_open): when r falls inside one resident
 * tile, returns a direct strided pointer into the pinned tile with zero allocation or copy. */
bool surface_linear_pin_ro(const Surface *s, Rect r, SurfaceLinearPin *out) {
	if (!s || !out || rect_is_empty(r)) return false;
	int tx0 = tile_of(r.x0), ty0 = tile_of(r.y0);
	if (tx0 != tile_of(r.x1 - 1) || ty0 != tile_of(r.y1 - 1)) return false;
	Tile *t = surface_tile_get(s, tx0, ty0);
	if (!t) return false;
	const uint8_t *base = tile_pin(t);
	int bpp = pf_bpp(s->fmt);
	int lx = r.x0 & (TILE_SIZE - 1), ly = r.y0 & (TILE_SIZE - 1);
	out->tile = t;
	out->px = base + ((size_t)ly * TILE_SIZE + (size_t)lx) * (size_t)bpp;
	out->stride_bytes = TILE_SIZE * bpp;
	out->bpp = bpp;
	return true;
}

void surface_linear_unpin_ro(SurfaceLinearPin *pin) {
	if (pin && pin->tile) {
		tile_unpin(pin->tile);
		pin->tile = NULL;
		pin->px = NULL;
	}
}

static bool tile_is_all_zero(const uint8_t *p, size_t n) {
	const uint64_t *q = (const uint64_t *)p;
	for (size_t i = 0, m = n / 8; i < m; i++) if (q[i]) return false;
	return true;
}

Tile *raster_pack_rgba8_tile(const float *in, Rect tr) {
	int tw = rect_w(tr), th = rect_h(tr);
	Tile *t = tile_new((size_t)TILE_SIZE * TILE_SIZE * 4);
	uint8_t *dst = tile_pin_mut_discard(t);
	if (tw < TILE_SIZE || th < TILE_SIZE) memset(dst, 0, (size_t)TILE_SIZE * TILE_SIZE * 4);
	int lx = tr.x0 & (TILE_SIZE - 1), ly = tr.y0 & (TILE_SIZE - 1);
	for (int y = 0; y < th; y++) {
		size_t off = ((size_t)(ly + y) * TILE_SIZE + (size_t)lx) * 4;
		raster_pack_rgba8_simd(dst + off, in + (size_t)y * (size_t)tw * 4, tw);
	}
	bool empty = tile_is_all_zero(dst, (size_t)TILE_SIZE * TILE_SIZE * 4);
	tile_unpin_mut(t);
	if (empty) { tile_release(t); return NULL; }
	return t;
}

Tile *raster_pack_ga8_tile(const float *in, Rect tr) {
	int tw = rect_w(tr), th = rect_h(tr);
	Tile *t = tile_new((size_t)TILE_SIZE * TILE_SIZE * 2);
	uint8_t *dst = tile_pin_mut_discard(t);
	if (tw < TILE_SIZE || th < TILE_SIZE) memset(dst, 0, (size_t)TILE_SIZE * TILE_SIZE * 2);
	int lx = tr.x0 & (TILE_SIZE - 1), ly = tr.y0 & (TILE_SIZE - 1);
	for (int y = 0; y < th; y++) {
		uint8_t *d = dst + ((size_t)(ly + y) * TILE_SIZE + (size_t)lx) * 2;
		const float *s = in + (size_t)y * (size_t)tw * 2;
		for (int x = 0; x < tw * 2; x++) {
			float v = s[x]; v = v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v;
			d[x] = (uint8_t)(v * 255.0f + 0.5f);
		}
	}
	bool empty = tile_is_all_zero(dst, (size_t)TILE_SIZE * TILE_SIZE * 2);
	tile_unpin_mut(t);
	if (empty) { tile_release(t); return NULL; }
	return t;
}

void surface_mark_cold(const Surface *s) {
	if (!s || !s->slots) return;
	for (int i = 0; i < s->cap; i++)
		if (s->slots[i].t) tile_mark_cold(s->slots[i].t);
}
