#define PC_MEM_TAG MEM_TILE
#include "raster.h"
#include "plat.h"
#include <immintrin.h>
#include <string.h>

void raster_unpack_rgba8_avx2(float *o, const uint8_t *p, int n) {
	const __m256 inv8 = _mm256_set1_ps(1.0f / 255.0f);
	int x = 0;
	for (; x + 8 <= n; x += 8, o += 32, p += 32) {
		_mm256_storeu_ps(o, _mm256_mul_ps(_mm256_cvtepi32_ps(_mm256_cvtepu8_epi32(_mm_loadl_epi64((const __m128i *)p))), inv8));
		_mm256_storeu_ps(o + 8, _mm256_mul_ps(_mm256_cvtepi32_ps(_mm256_cvtepu8_epi32(_mm_loadl_epi64((const __m128i *)(p + 8)))), inv8));
		_mm256_storeu_ps(o + 16, _mm256_mul_ps(_mm256_cvtepi32_ps(_mm256_cvtepu8_epi32(_mm_loadl_epi64((const __m128i *)(p + 16)))), inv8));
		_mm256_storeu_ps(o + 24, _mm256_mul_ps(_mm256_cvtepi32_ps(_mm256_cvtepu8_epi32(_mm_loadl_epi64((const __m128i *)(p + 24)))), inv8));
	}
	for (; x < n; x++, o += 4, p += 4) {
		o[0] = p[0] * (1.0f / 255.0f); o[1] = p[1] * (1.0f / 255.0f);
		o[2] = p[2] * (1.0f / 255.0f); o[3] = p[3] * (1.0f / 255.0f);
	}
}

struct SurfacePyr {
	volatile long refs;
	Surface lvl[2]; /* [0] = 1/4 res (shift 2), [1] = 1/16 res (shift 4), RGBA8 */
	int *dirty_tx, *dirty_ty;
	int ndirty, capdirty;
	bool built;
};

SurfacePyr *surface_pyr_retain(SurfacePyr *p) {
	if (p) plat_inc(&p->refs);
	return p;
}

void surface_pyr_release(SurfacePyr *p) {
	if (!p || plat_dec(&p->refs) > 0) return;
	surface_free(&p->lvl[0]);
	surface_free(&p->lvl[1]);
	xfree(p->dirty_tx);
	xfree(p->dirty_ty);
	xfree(p);
}

void surface_pyr_inval_tile(Surface *s, int tx, int ty) {
	if (!s || !s->pyr || !s->pyr->built) return;
	SurfacePyr *p = s->pyr;
	if (p->refs > 1) {
		SurfacePyr *np = xcalloc(1, sizeof *np);
		np->refs = 1;
		surface_clone(&np->lvl[0], &p->lvl[0]);
		surface_clone(&np->lvl[1], &p->lvl[1]);
		np->built = p->built;
		if (p->ndirty > 0) {
			np->capdirty = p->ndirty + 8;
			np->dirty_tx = xmalloc((size_t)np->capdirty * sizeof(int));
			np->dirty_ty = xmalloc((size_t)np->capdirty * sizeof(int));
			memcpy(np->dirty_tx, p->dirty_tx, (size_t)p->ndirty * sizeof(int));
			memcpy(np->dirty_ty, p->dirty_ty, (size_t)p->ndirty * sizeof(int));
			np->ndirty = p->ndirty;
		}
		surface_pyr_release(p);
		s->pyr = np;
		p = np;
	}
	for (int i = p->ndirty - 1; i >= 0 && i >= p->ndirty - 8; i--) {
		if (p->dirty_tx[i] == tx && p->dirty_ty[i] == ty) return;
	}
	if (p->ndirty >= 256) {
		p->built = false;
		p->ndirty = 0;
		return;
	}
	if (p->ndirty == p->capdirty) {
		p->capdirty = p->capdirty ? p->capdirty * 2 : 16;
		p->dirty_tx = xrealloc(p->dirty_tx, (size_t)p->capdirty * sizeof(int));
		p->dirty_ty = xrealloc(p->dirty_ty, (size_t)p->capdirty * sizeof(int));
	}
	p->dirty_tx[p->ndirty] = tx;
	p->dirty_ty[p->ndirty] = ty;
	p->ndirty++;
}

static inline int floor_shr(int v, int s) {
	int mask = (1 << s) - 1;
	return v >= 0 ? (v >> s) : -((-v + mask) >> s);
}

static void downsample_tile(const Surface *src, Tile *t, int tx, int ty, Surface *p0, Surface *p1) {
	const uint8_t *d = tile_pin(t);
	int n = pf_channels(src->fmt);
	bool rgba8 = src->fmt.mode == MODE_RGB && src->fmt.sample == SAMPLE_U8 && src->fmt.alpha;

	int t0x = floor_shr(tx, 2), t0y = floor_shr(ty, 2);
	int ox0 = (tx & 3) * 64, oy0 = (ty & 3) * 64;
	Tile *dst0 = surface_tile_mut(p0, t0x, t0y);
	uint8_t *b0 = tile_pin_mut(dst0);
	for (int sy = 0; sy < 64; sy++) {
		uint8_t *out = b0 + ((size_t)(oy0 + sy) * TILE_SIZE + ox0) * 4;
		int y = sy * 4;
		for (int sx = 0; sx < 64; sx++, out += 4) {
			int x = sx * 4;
			size_t idx = ((size_t)y * TILE_SIZE + x) * n;
			if (rgba8) {
				memcpy(out, d + idx, 4);
			} else {
				float px[MAX_CHANNELS] = { 0 }, rgba[4];
				for (int c = 0; c < n; c++) px[c] = read_sample(d, src->fmt.sample, idx + c);
				pf_to_rgba(src->fmt, px, rgba);
				for (int c = 0; c < 4; c++) out[c] = (uint8_t)(fclamp(rgba[c], 0, 1) * 255.0f + 0.5f);
			}
		}
	}
	tile_unpin_mut(dst0);

	int t1x = floor_shr(tx, 4), t1y = floor_shr(ty, 4);
	int ox1 = (tx & 15) * 16, oy1 = (ty & 15) * 16;
	Tile *dst1 = surface_tile_mut(p1, t1x, t1y);
	uint8_t *b1 = tile_pin_mut(dst1);
	for (int sy = 0; sy < 16; sy++) {
		uint8_t *out = b1 + ((size_t)(oy1 + sy) * TILE_SIZE + ox1) * 4;
		int y = sy * 16;
		for (int sx = 0; sx < 16; sx++, out += 4) {
			int x = sx * 16;
			size_t idx = ((size_t)y * TILE_SIZE + x) * n;
			if (rgba8) {
				memcpy(out, d + idx, 4);
			} else {
				float px[MAX_CHANNELS] = { 0 }, rgba[4];
				for (int c = 0; c < n; c++) px[c] = read_sample(d, src->fmt.sample, idx + c);
				pf_to_rgba(src->fmt, px, rgba);
				for (int c = 0; c < 4; c++) out[c] = (uint8_t)(fclamp(rgba[c], 0, 1) * 255.0f + 0.5f);
			}
		}
	}
	tile_unpin_mut(dst1);
	tile_unpin(t);
}

void surface_pyr_ensure(const Surface *s) {
	if (!cphoto_env_opt_in("CPHOTO_LAYER_PYRAMID") || !s || s->count <= 0) return;
	static PlatRw g_pyr_lock;
	plat_rw_exclusive(&g_pyr_lock);
	if (s->pyr && s->pyr->built) {
		SurfacePyr *p = s->pyr;
		if (p->ndirty == 0) { plat_rw_exclusive_done(&g_pyr_lock); return; }
		if (p->refs > 1) {
			SurfacePyr *np = xcalloc(1, sizeof *np);
			np->refs = 1;
			surface_clone(&np->lvl[0], &p->lvl[0]);
			surface_clone(&np->lvl[1], &p->lvl[1]);
			np->ndirty = p->ndirty;
			memcpy(np->dirty_tx, p->dirty_tx, (size_t)p->ndirty * sizeof(int32_t));
			memcpy(np->dirty_ty, p->dirty_ty, (size_t)p->ndirty * sizeof(int32_t));
			np->built = true;
			surface_pyr_release(p);
			((Surface *)s)->pyr = np;
			p = np;
		}
		for (int i = 0; i < p->ndirty; i++) {
			int tx = p->dirty_tx[i], ty = p->dirty_ty[i];
			Tile *t = surface_tile_get(s, tx, ty);
			if (t) downsample_tile(s, t, tx, ty, &p->lvl[0], &p->lvl[1]);
		}
		p->ndirty = 0;
		plat_rw_exclusive_done(&g_pyr_lock);
		return;
	}
	SurfacePyr *p = xcalloc(1, sizeof *p);
	p->refs = 1;
	float def_rgba[4];
	pf_to_rgba(s->fmt, s->def, def_rgba);
	PixelFormat fmt = pf_make(MODE_RGB, SAMPLE_U8, true);
	surface_init(&p->lvl[0], fmt, def_rgba);
	surface_init(&p->lvl[1], fmt, def_rgba);
	for (int i = 0; i < s->cap; i++) {
		if (!s->slots[i].t) continue;
		downsample_tile(s, s->slots[i].t, s->slots[i].x, s->slots[i].y, &p->lvl[0], &p->lvl[1]);
	}
	p->built = true;
	surface_pyr_release(s->pyr);
	((Surface *)s)->pyr = p;
	plat_rw_exclusive_done(&g_pyr_lock);
}

bool surface_pyr_read_step(const Surface *s, int x0, int y0, int w, int h, int step, float *out) {
	if (!cphoto_env_opt_in("CPHOTO_LAYER_PYRAMID") || step < 4 || !s || !s->pyr || !s->pyr->built || s->pyr->ndirty > 0) return false;
	/* the pyramid keeps every 4th / 16th pixel of the layer's own grid: it answers a stepped read
	 * exactly only when the read starts on that grid and steps by its multiple; anything else
	 * (a layer dragged by an odd offset) takes the full-resolution read, so a preview never shifts
	 * pixels against their mask */
	if (step >= 16 && (step & 15) == 0 && (x0 & 15) == 0 && (y0 & 15) == 0) {
		surface_read_rgba_step(&s->pyr->lvl[1], floor_shr(x0, 4), floor_shr(y0, 4), w, h, step >> 4, out);
		return true;
	}
	if ((step & 3) || (x0 & 3) || (y0 & 3)) return false;
	surface_read_rgba_step(&s->pyr->lvl[0], floor_shr(x0, 2), floor_shr(y0, 2), w, h, step >> 2, out);
	return true;
}
