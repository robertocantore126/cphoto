#define PC_MEM_TAG MEM_TILE
#include "raster.h"
#include "job.h"
#include "plat.h"
#include "trace/trace.h"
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
void raster_pack_rgba8_simd(uint8_t *p, const float *in, int n) {
	int x = 0;
	if (cpu_has_avx2() && n >= 4) {
		const __m256 vz = _mm256_setzero_ps(), v1 = _mm256_set1_ps(1.0f);
		const __m256 v255 = _mm256_set1_ps(255.0f), vh = _mm256_set1_ps(0.5f);
		for (; x + 4 <= n; x += 4, p += 16, in += 16) {
			__m256 a = _mm256_add_ps(_mm256_mul_ps(_mm256_min_ps(_mm256_max_ps(_mm256_loadu_ps(in), vz), v1), v255), vh);
			__m256 b = _mm256_add_ps(_mm256_mul_ps(_mm256_min_ps(_mm256_max_ps(_mm256_loadu_ps(in + 8), vz), v1), v255), vh);
			__m256i ia = _mm256_cvttps_epi32(a), ib = _mm256_cvttps_epi32(b);
			__m128i p16a = _mm_packs_epi32(_mm256_castsi256_si128(ia), _mm256_extracti128_si256(ia, 1));
			__m128i p16b = _mm_packs_epi32(_mm256_castsi256_si128(ib), _mm256_extracti128_si256(ib, 1));
			_mm_storeu_si128((__m128i *)p, _mm_packus_epi16(p16a, p16b));
		}
	}
	const __m128 sz = _mm_setzero_ps(), s1 = _mm_set1_ps(1.0f);
	const __m128 s255 = _mm_set1_ps(255.0f), sh = _mm_set1_ps(0.5f);
	for (; x < n; x++, p += 4, in += 4) {
		__m128 v = _mm_add_ps(_mm_mul_ps(_mm_min_ps(_mm_max_ps(_mm_loadu_ps(in), sz), s1), s255), sh);
		__m128i vi = _mm_cvttps_epi32(v);
		vi = _mm_packus_epi16(_mm_packs_epi32(vi, vi), _mm_packs_epi32(vi, vi));
		*(uint32_t *)p = (uint32_t)_mm_cvtsi128_si32(vi);
	}
}
struct SurfacePyr {
	volatile long refs;
	Surface lvl[2]; /* [0] = 1/4 res (shift 2), [1] = 1/16 res (shift 4), RGBA8 */
	int *dirty_tx, *dirty_ty;
	int ndirty, capdirty;
	bool built;
	bool has_lvl1;  /* M2: true when lvl[1] (1/16 embedded preview) is valid */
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
	if (!s || !s->pyr) return;
	SurfacePyr *p = s->pyr;
	if (!p->built) {
		if (p->has_lvl1) { surface_pyr_release(p); s->pyr = NULL; }
		return;
	}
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

/* Z5: lazy per-tile RGBA8 mip cache (levels 1..4: 128, 64, 32, 16) keyed by immutable Tile->seq. */
#define PYR_MIP_SHARDS 8
#define PYR_MIP_SLOTS  32
#define PYR_MIP_BYTES  ((128 * 128 + 64 * 64 + 32 * 32 + 16 * 16) * 4)
static const uint32_t g_pyr_mip_off[5] = { 0, 0, 128 * 128 * 4, (128 * 128 + 64 * 64) * 4, (128 * 128 + 64 * 64 + 32 * 32) * 4 };
typedef struct { uint64_t seq; uint8_t *px; } PyrMipSlot;
typedef struct { PlatRw lock; uint32_t hand; PyrMipSlot s[PYR_MIP_SLOTS]; } PyrMipShard;
static PyrMipShard g_pyr_mip[PYR_MIP_SHARDS];

static void pyr_mip_box2(const uint8_t *src, int sw, uint8_t *dst) {
	int dw = sw >> 1;
	for (int y = 0; y < dw; y++) {
		const uint8_t *r0 = src + (size_t)(y * 2) * sw * 4, *r1 = r0 + (size_t)sw * 4;
		uint8_t *o = dst + (size_t)y * dw * 4;
		for (int x = 0; x < dw; x++, r0 += 8, r1 += 8, o += 4) { /* straight alpha: weight colour by alpha, or clear pixels darken edges */
			uint32_t a = (uint32_t)r0[3] + r0[7] + r1[3] + r1[7];
			for (int c = 0; c < 3; c++) o[c] = a ? (uint8_t)(((uint32_t)r0[c] * r0[3] + r0[c + 4] * r0[7] + r1[c] * r1[3] + r1[c + 4] * r1[7] + (a >> 1)) / a) : 0;
			o[3] = (uint8_t)((a + 2) >> 2); }
	}
}

static void pyr_mip_build(Tile *t, uint8_t *buf) {
	const uint8_t *src = tile_pin(t);
	pyr_mip_box2(src, 256, buf + g_pyr_mip_off[1]);
	tile_unpin(t);
	pyr_mip_box2(buf + g_pyr_mip_off[1], 128, buf + g_pyr_mip_off[2]);
	pyr_mip_box2(buf + g_pyr_mip_off[2], 64, buf + g_pyr_mip_off[3]);
	pyr_mip_box2(buf + g_pyr_mip_off[3], 32, buf + g_pyr_mip_off[4]);
}

static void pyr_mip_sample_tile(Tile *t, int lvl, int x0, int y0, int step, int w, int i0, int i1, int j0, int j1, float *out) {
	uint64_t seq = t->seq;
	PyrMipShard *sh = &g_pyr_mip[(seq * 0x9e3779b97f4a7c15ULL >> 56) & (PYR_MIP_SHARDS - 1)];
	int mw = TILE_SIZE >> lvl;
	uint32_t off = g_pyr_mip_off[lvl];
	plat_rw_shared(&sh->lock);
	const uint8_t *mip = NULL;
	for (int k = 0; k < PYR_MIP_SLOTS; k++) if (sh->s[k].seq == seq && sh->s[k].px) { mip = sh->s[k].px + off; break; }
	if (!mip) {
		plat_rw_shared_done(&sh->lock);
		uint8_t *tmp = xmalloc(PYR_MIP_BYTES);
		pyr_mip_build(t, tmp);
		if (t->failed) { xfree(tmp); goto direct; } plat_rw_exclusive(&sh->lock); /* failed spill read: placeholder bytes, not cached */
		int hit = -1;
		for (int k = 0; k < PYR_MIP_SLOTS; k++) if (sh->s[k].seq == seq && sh->s[k].px) { hit = k; break; }
		if (hit >= 0) xfree(tmp);
		else { int vic = (int)(sh->hand++ & (PYR_MIP_SLOTS - 1)); xfree(sh->s[vic].px); sh->s[vic].seq = seq; sh->s[vic].px = tmp; }
		plat_rw_exclusive_done(&sh->lock);
		plat_rw_shared(&sh->lock);
		for (int k = 0; k < PYR_MIP_SLOTS; k++) if (sh->s[k].seq == seq && sh->s[k].px) { mip = sh->s[k].px + off; break; }
		if (!mip) {
			plat_rw_shared_done(&sh->lock);
		direct:; const uint8_t *p0 = tile_pin(t);
			for (int j = j0; j < j1; j++) {
				int ly = (y0 + j * step) & (TILE_SIZE - 1);
				float *o = out + ((size_t)j * w + i0) * 4;
				for (int i = i0; i < i1; i++, o += 4) {
					const uint8_t *p = p0 + ((size_t)ly * TILE_SIZE + ((x0 + i * step) & (TILE_SIZE - 1))) * 4;
					o[0] = p[0] * (1.0f / 255.0f); o[1] = p[1] * (1.0f / 255.0f); o[2] = p[2] * (1.0f / 255.0f); o[3] = p[3] * (1.0f / 255.0f);
				}
			}
			tile_unpin(t);
			return;
		}
	}
	for (int j = j0; j < j1; j++) {
		int my = ((y0 + j * step) & (TILE_SIZE - 1)) >> lvl;
		const uint8_t *row = mip + (size_t)my * mw * 4;
		float *o = out + ((size_t)j * w + i0) * 4;
		for (int i = i0; i < i1; i++, o += 4) {
			const uint8_t *p = row + (((x0 + i * step) & (TILE_SIZE - 1)) >> lvl) * 4;
			o[0] = p[0] * (1.0f / 255.0f); o[1] = p[1] * (1.0f / 255.0f); o[2] = p[2] * (1.0f / 255.0f); o[3] = p[3] * (1.0f / 255.0f);
		}
	}
	plat_rw_shared_done(&sh->lock);
}

static int pyr_ceil_div(int a, int b) { return a >= 0 ? (a + b - 1) / b : -((-a) / b); }
static int pyr_tile_of(int x) { return x >= 0 ? x / TILE_SIZE : -((-x + TILE_SIZE - 1) / TILE_SIZE); }

void surface_pyr_ensure(const Surface *s) { (void)s; }

bool surface_pyr_read_step(const Surface *s, int x0, int y0, int w, int h, int step, float *out) {
	if (!s || step < 2 || w <= 0 || h <= 0) return false;
	/* M2: embedded 1/16 preview answers step >= 16 reads with zero full-res tile unpacks. */
	if (step >= 16 && s->pyr && s->pyr->ndirty == 0 && (step & 15) == 0 && (x0 & 15) == 0 && (y0 & 15) == 0 && s->pyr->has_lvl1) {
		surface_read_rgba_step(&s->pyr->lvl[1], floor_shr(x0, 4), floor_shr(y0, 4), w, h, step >> 4, out);
		return true;
	}
	if (!cphoto_env_opt_in("CPHOTO_CPU_PYR") || (step & (step - 1)) != 0 || s->fmt.mode != MODE_RGB || s->fmt.sample != SAMPLE_U8 || !s->fmt.alpha) return false;
	int lvl = 0;
	for (int v = step; v > 1 && lvl < 4; v >>= 1) lvl++;
	float defv[4];
	pf_to_rgba(s->fmt, s->def, defv);
	int xl = x0 + (w - 1) * step, yl = y0 + (h - 1) * step;
	for (int ty = pyr_tile_of(y0); ty <= pyr_tile_of(yl); ty++) {
		int j0 = imax(0, pyr_ceil_div(ty * TILE_SIZE - y0, step)), j1 = imin(h, pyr_ceil_div((ty + 1) * TILE_SIZE - y0, step));
		if (j0 >= j1) continue;
		for (int tx = pyr_tile_of(x0); tx <= pyr_tile_of(xl); tx++) {
			int i0 = imax(0, pyr_ceil_div(tx * TILE_SIZE - x0, step)), i1 = imin(w, pyr_ceil_div((tx + 1) * TILE_SIZE - x0, step));
			if (i0 >= i1) continue;
			Tile *t = surface_tile_get(s, tx, ty);
			if (!t) {
				for (int j = j0; j < j1; j++) {
					float *o = out + ((size_t)j * w + i0) * 4;
					for (int i = i0; i < i1; i++, o += 4) memcpy(o, defv, 16);
				}
			} else pyr_mip_sample_tile(t, lvl, x0, y0, step, w, i0, i1, j0, j1, out);
		}
	}
	return true;
}

static void downsample_tile_lvl1_only(const Surface *src, Tile *t, int tx, int ty, Surface *p1) {
	const uint8_t *d = tile_pin(t);
	int n = pf_channels(src->fmt);
	bool rgba8 = src->fmt.mode == MODE_RGB && src->fmt.sample == SAMPLE_U8 && src->fmt.alpha;
	int p1_tx = floor_shr(tx, 4), p1_ty = floor_shr(ty, 4);
	int p1_ox = (tx & 15) * 16, p1_oy = (ty & 15) * 16;
	Tile *dst1 = surface_tile_mut(p1, p1_tx, p1_ty);
	uint8_t *o1 = tile_pin_mut(dst1);
	for (int y = 0; y < 16; y++) {
		uint8_t *dr = o1 + ((size_t)(p1_oy + y) * TILE_SIZE + p1_ox) * 4;
		for (int x = 0; x < 16; x++) {
			size_t idx = ((size_t)(y * 16) * TILE_SIZE + (size_t)(x * 16)) * (size_t)n;
			if (rgba8) {
				memcpy(dr + x * 4, d + idx, 4);
			} else {
				float px[MAX_CHANNELS] = { 0 }, c[4];
				for (int ch = 0; ch < n; ch++) px[ch] = read_sample(d, src->fmt.sample, idx + (size_t)ch);
				pf_to_rgba(src->fmt, px, c);
				for (int k = 0; k < 4; k++) dr[x * 4 + k] = (uint8_t)(fclamp(c[k], 0.0f, 1.0f) * 255.0f + 0.5f);
			}
		}
	}
	tile_unpin_mut(dst1);
	tile_unpin(t);
}

void surface_pyr_build_lvl1(const Surface *s, Surface *out_lvl1) {
	float def_rgba[4];
	pf_to_rgba(s->fmt, s->def, def_rgba);
	PixelFormat fmt = pf_make(MODE_RGB, SAMPLE_U8, true);
	if (s->pyr && s->pyr->has_lvl1 && s->pyr->ndirty == 0) {
		surface_clone(out_lvl1, &s->pyr->lvl[1]);
		return;
	}
	surface_init(out_lvl1, fmt, def_rgba);
	for (int i = 0; i < s->cap; i++) {
		if (!s->slots[i].t) continue;
		downsample_tile_lvl1_only(s, s->slots[i].t, s->slots[i].x, s->slots[i].y, out_lvl1);
	}
}

void surface_pyr_set_lvl1(Surface *s, Surface *lvl1_take) {
	if (!s || !lvl1_take) return;
	SurfacePyr *p = xcalloc(1, sizeof *p);
	p->refs = 1;
	float def_rgba[4];
	pf_to_rgba(s->fmt, s->def, def_rgba);
	surface_init(&p->lvl[0], pf_make(MODE_RGB, SAMPLE_U8, true), def_rgba);
	p->lvl[1] = *lvl1_take;
	memset(lvl1_take, 0, sizeof *lvl1_take);
	p->built = false;
	p->has_lvl1 = true;
	surface_pyr_release(s->pyr);
	s->pyr = p;
}

Surface *surface_pyr_alloc_lvl1(Surface *s) {
	if (!s) return NULL;
	SurfacePyr *p = xcalloc(1, sizeof *p);
	p->refs = 1;
	float def_rgba[4];
	pf_to_rgba(s->fmt, s->def, def_rgba);
	PixelFormat fmt = pf_make(MODE_RGB, SAMPLE_U8, true);
	surface_init(&p->lvl[0], fmt, def_rgba);
	surface_init(&p->lvl[1], fmt, def_rgba);
	p->built = false;
	p->has_lvl1 = true;
	surface_pyr_release(s->pyr);
	s->pyr = p;
	return &p->lvl[1];
}

bool surface_pyr_has_lvl1(const Surface *s) {
	return s && s->pyr && s->pyr->has_lvl1 && s->pyr->ndirty == 0;
}

/* ---- per-tile metadata cache keyed by Tile->seq (PhotoCraft bounds.rs / K1 / K3 / K6) ---- */

#define META_SHARDS 16
#define META_SETS   1024
#define META_WAYS   4

typedef struct {
	uint64_t seq;       /* 0 = empty */
	uint32_t tag;       /* packed fmt + def hash */
	uint8_t def[4];     /* first 4 bytes of defbytes */
	TileMeta meta;
} MetaEntry;

typedef struct {
	PlatRw lock;
	uint32_t hand;
} MetaShard;

static MetaShard g_meta_shards[META_SHARDS];
static MetaEntry g_meta_entries[META_SHARDS][META_SETS * META_WAYS];

static uint32_t meta_fmt_tag(PixelFormat fmt, const uint8_t defbytes[20]) {
	uint32_t h = (uint32_t)fmt.mode | ((uint32_t)fmt.sample << 4) | ((uint32_t)fmt.alpha << 7);
	int bpp = pf_bpp(fmt);
	for (int i = 0; i < bpp && i < 16; i++) h = h * 33u ^ defbytes[i];
	return h;
}

static void compute_tile_meta_rgba8(const uint8_t *px, const uint8_t defbytes[4], TileMeta *m) {
	const uint32_t *p = (const uint32_t *)px;
	uint32_t def_v;
	memcpy(&def_v, defbytes, 4);
	uint32_t first = p[0];
	int nx0 = TILE_SIZE, ny0 = TILE_SIZE, nx1 = -1, ny1 = -1;
	int dx0 = TILE_SIZE, dy0 = TILE_SIZE, dx1 = -1, dy1 = -1;
	bool opaque = true, uniform = true;
	uint64_t cell_nz = 0ULL, cell_op = ~0ULL;
	if (cpu_has_avx2()) {
		__m256i v_first = _mm256_set1_epi32((int)first);
		__m256i v_def = _mm256_set1_epi32((int)def_v);
		__m256i v_amask = _mm256_set1_epi32((int)0xFF000000u);
		__m256i v_zero = _mm256_setzero_si256();
		for (int y = 0; y < TILE_SIZE; y++) {
			const uint32_t *row = p + (size_t)y * TILE_SIZE;
			bool row_nz = false, row_nd = false;
			int cy8 = (y >> 5) << 3;
			for (int x = 0; x < TILE_SIZE; x += 8) {
				__m256i v = _mm256_loadu_si256((const __m256i *)(row + x));
				if (uniform && _mm256_movemask_ps(_mm256_castsi256_ps(_mm256_cmpeq_epi32(v, v_first))) != 0xFF)
					uniform = false;
				__m256i va = _mm256_and_si256(v, v_amask);
				uint64_t cbit = 1ULL << (cy8 | (x >> 5));
				if (_mm256_movemask_ps(_mm256_castsi256_ps(_mm256_cmpeq_epi32(va, v_amask))) != 0xFF) {
					opaque = false;
					cell_op &= ~cbit;
				}
				int nz = (~_mm256_movemask_ps(_mm256_castsi256_ps(_mm256_cmpeq_epi32(va, v_zero)))) & 0xFF;
				if (nz) {
					cell_nz |= cbit;
					unsigned long lo, hi;
					_BitScanForward(&lo, (unsigned long)nz);
					_BitScanReverse(&hi, (unsigned long)nz);
					if (x + (int)lo < nx0) nx0 = x + (int)lo;
					if (x + (int)hi > nx1) nx1 = x + (int)hi;
					row_nz = true;
				}
				int nd = (~_mm256_movemask_ps(_mm256_castsi256_ps(_mm256_cmpeq_epi32(v, v_def)))) & 0xFF;
				if (nd) {
					unsigned long lo, hi;
					_BitScanForward(&lo, (unsigned long)nd);
					_BitScanReverse(&hi, (unsigned long)nd);
					if (x + (int)lo < dx0) dx0 = x + (int)lo;
					if (x + (int)hi > dx1) dx1 = x + (int)hi;
					row_nd = true;
				}
			}
			if (row_nz) { if (y < ny0) ny0 = y; ny1 = y; }
			if (row_nd) { if (y < dy0) dy0 = y; dy1 = y; }
		}
	} else {
		for (int y = 0; y < TILE_SIZE; y++) {
			const uint32_t *row = p + (size_t)y * TILE_SIZE;
			int cy8 = (y >> 5) << 3;
			for (int x = 0; x < TILE_SIZE; x++) {
				uint32_t v = row[x];
				uint64_t cbit = 1ULL << (cy8 | (x >> 5));
				if (v != first) uniform = false;
				if ((v & 0xFF000000u) != 0xFF000000u) { opaque = false; cell_op &= ~cbit; }
				if ((v & 0xFF000000u) != 0u) {
					cell_nz |= cbit;
					if (x < nx0) nx0 = x;
					if (x > nx1) nx1 = x;
					if (y < ny0) ny0 = y;
					if (y > ny1) ny1 = y;
				}
				if (v != def_v) {
					if (x < dx0) dx0 = x;
					if (x > dx1) dx1 = x;
					if (y < dy0) dy0 = y;
					if (y > dy1) dy1 = y;
				}
			}
		}
	}
	m->nz_x0 = nx1 >= nx0 ? (uint16_t)nx0 : 0; m->nz_x1 = nx1 >= nx0 ? (uint16_t)(nx1 + 1) : 0;
	m->nz_y0 = ny1 >= ny0 ? (uint16_t)ny0 : 0; m->nz_y1 = ny1 >= ny0 ? (uint16_t)(ny1 + 1) : 0;
	m->nd_x0 = dx1 >= dx0 ? (uint16_t)dx0 : 0; m->nd_x1 = dx1 >= dx0 ? (uint16_t)(dx1 + 1) : 0;
	m->nd_y0 = dy1 >= dy0 ? (uint16_t)dy0 : 0; m->nd_y1 = dy1 >= dy0 ? (uint16_t)(dy1 + 1) : 0;
	m->opaque = opaque;
	m->uniform = uniform;
	m->cell_nonempty = cell_nz;
	m->cell_opaque = cell_op;
	if (uniform) memcpy(m->uniform_px, &first, 4);
}

static void compute_tile_meta_gray8(const uint8_t *px, uint8_t def0, TileMeta *m) {
	uint8_t first = px[0];
	int nx0 = TILE_SIZE, ny0 = TILE_SIZE, nx1 = -1, ny1 = -1;
	int dx0 = TILE_SIZE, dy0 = TILE_SIZE, dx1 = -1, dy1 = -1;
	bool opaque = true, uniform = true;
	for (int y = 0; y < TILE_SIZE; y++) {
		const uint8_t *row = px + (size_t)y * TILE_SIZE;
		for (int x = 0; x < TILE_SIZE; x++) {
			uint8_t v = row[x];
			if (v != first) uniform = false;
			if (v != 255) opaque = false;
			if (v != 0) {
				if (x < nx0) nx0 = x;
				if (x > nx1) nx1 = x;
				if (y < ny0) ny0 = y;
				if (y > ny1) ny1 = y;
			}
			if (v != def0) {
				if (x < dx0) dx0 = x;
				if (x > dx1) dx1 = x;
				if (y < dy0) dy0 = y;
				if (y > dy1) dy1 = y;
			}
		}
	}
	m->nz_x0 = nx1 >= nx0 ? (uint16_t)nx0 : 0; m->nz_x1 = nx1 >= nx0 ? (uint16_t)(nx1 + 1) : 0;
	m->nz_y0 = ny1 >= ny0 ? (uint16_t)ny0 : 0; m->nz_y1 = ny1 >= ny0 ? (uint16_t)(ny1 + 1) : 0;
	m->nd_x0 = dx1 >= dx0 ? (uint16_t)dx0 : 0; m->nd_x1 = dx1 >= dx0 ? (uint16_t)(dx1 + 1) : 0;
	m->nd_y0 = dy1 >= dy0 ? (uint16_t)dy0 : 0; m->nd_y1 = dy1 >= dy0 ? (uint16_t)(dy1 + 1) : 0;
	m->opaque = opaque;
	m->uniform = uniform;
	m->cell_nonempty = (nx1 >= nx0) ? ~0ULL : 0ULL;
	m->cell_opaque = opaque ? ~0ULL : 0ULL;
	if (uniform) m->uniform_px[0] = first;
}

static void compute_tile_meta_generic(const Surface *s, const uint8_t *px, TileMeta *m) {
	int bpp = pf_bpp(s->fmt);
	bool uniform = true;
	int dx0 = TILE_SIZE, dy0 = TILE_SIZE, dx1 = -1, dy1 = -1;
	int zx0 = TILE_SIZE, zy0 = TILE_SIZE, zx1 = -1, zy1 = -1;
	/* With a transparent default, covered means alpha > 0: a clear pixel that stores a colour
	 * differs from the default bytes but covers nothing (resample bounds, #10639). */
	int ac = pf_channels(s->fmt) - 1;
	bool def_trans = s->fmt.alpha && s->def[ac] <= 0.0f;
	for (int y = 0; y < TILE_SIZE; y++) {
		const uint8_t *row = px + (size_t)y * TILE_SIZE * bpp;
		for (int x = 0; x < TILE_SIZE; x++) {
			const uint8_t *p = row + (size_t)x * bpp;
			if (memcmp(p, px, (size_t)bpp) != 0) uniform = false;
			if (memcmp(p, s->defbytes, (size_t)bpp) != 0) {
				if (x < dx0) dx0 = x;
				if (x > dx1) dx1 = x;
				if (y < dy0) dy0 = y;
				if (y > dy1) dy1 = y;
				if (def_trans && read_sample(p, s->fmt.sample, (size_t)ac) > 0.0f) {
					if (x < zx0) zx0 = x;
					if (x > zx1) zx1 = x;
					if (y < zy0) zy0 = y;
					if (y > zy1) zy1 = y;
				}
			}
		}
	}
	m->nd_x0 = dx1 >= dx0 ? (uint16_t)dx0 : 0; m->nd_x1 = dx1 >= dx0 ? (uint16_t)(dx1 + 1) : 0;
	m->nd_y0 = dy1 >= dy0 ? (uint16_t)dy0 : 0; m->nd_y1 = dy1 >= dy0 ? (uint16_t)(dy1 + 1) : 0;
	if (def_trans) {
		m->nz_x0 = zx1 >= zx0 ? (uint16_t)zx0 : 0; m->nz_x1 = zx1 >= zx0 ? (uint16_t)(zx1 + 1) : 0;
		m->nz_y0 = zy1 >= zy0 ? (uint16_t)zy0 : 0; m->nz_y1 = zy1 >= zy0 ? (uint16_t)(zy1 + 1) : 0;
	} else {
		m->nz_x0 = 0; m->nz_y0 = 0; m->nz_x1 = TILE_SIZE; m->nz_y1 = TILE_SIZE;
	}
	m->opaque = false;
	m->uniform = uniform;
	m->cell_nonempty = (m->nz_x1 > m->nz_x0) ? ~0ULL : 0ULL;
	m->cell_opaque = 0ULL;
	if (uniform && bpp <= 16) memcpy(m->uniform_px, px, (size_t)bpp);
}

void tile_meta_get(const Surface *s, Tile *t, TileMeta *out) {
	uint64_t seq = t->seq;
	uint32_t tag = meta_fmt_tag(s->fmt, s->defbytes);
	uint64_t h = (seq ^ (seq >> 30)) * 0xbf58476d1ce4e5b9ULL;
	int shard_idx = (int)(h & (META_SHARDS - 1));
	MetaShard *sh = &g_meta_shards[shard_idx];
	MetaEntry *entries = g_meta_entries[shard_idx];
	int set_base = (int)((h >> 4) & (META_SETS - 1)) * META_WAYS;

	plat_rw_shared(&sh->lock);
	for (int w = 0; w < META_WAYS; w++) {
		const MetaEntry *e = &entries[set_base + w];
		if (e->seq == seq && e->tag == tag && memcmp(e->def, s->defbytes, 4) == 0) {
			*out = e->meta;
			plat_rw_shared_done(&sh->lock);
			return;
		}
	}
	plat_rw_shared_done(&sh->lock);

	TileMeta m;
	memset(&m, 0, sizeof m);
	uint8_t uni = *(volatile uint8_t *)&t->is_uniform; plat_barrier(); /* the evictor sets the value, then the flag */
	if (uni) { uint32_t v = *(volatile uint32_t *)&t->uniform_px; /* R4.2: uniform tiles have no bytes to pin or expand */
		if (s->fmt.mode == MODE_RGB && s->fmt.sample == SAMPLE_U8 && s->fmt.alpha) {
			uint32_t def_v; memcpy(&def_v, s->defbytes, 4);
			bool a = (v >> 24) != 0u, opaque = (v >> 24) == 255u, nd = v != def_v;
			m.uniform = true; memcpy(m.uniform_px, &v, 4);
			m.opaque = opaque;
			m.cell_nonempty = a ? ~0ULL : 0ULL; m.cell_opaque = opaque ? ~0ULL : 0ULL;
			if (a) { m.nz_x0 = 0; m.nz_y0 = 0; m.nz_x1 = TILE_SIZE; m.nz_y1 = TILE_SIZE; }
			if (nd) { m.nd_x0 = 0; m.nd_y0 = 0; m.nd_x1 = TILE_SIZE; m.nd_y1 = TILE_SIZE; }
		} else {
			const uint8_t *px = tile_pin(t);
			if (s->fmt.mode == MODE_GRAYSCALE && s->fmt.sample == SAMPLE_U8 && !s->fmt.alpha)
				compute_tile_meta_gray8(px, s->defbytes[0], &m);
			else compute_tile_meta_generic(s, px, &m);
			tile_unpin(t);
		}
		*out = m;
		return;
	}
	const uint8_t *px = tile_pin(t);
	if (s->fmt.mode == MODE_RGB && s->fmt.sample == SAMPLE_U8 && s->fmt.alpha)
		compute_tile_meta_rgba8(px, s->defbytes, &m);
	else if (s->fmt.mode == MODE_GRAYSCALE && s->fmt.sample == SAMPLE_U8 && !s->fmt.alpha)
		compute_tile_meta_gray8(px, s->defbytes[0], &m);
	else
		compute_tile_meta_generic(s, px, &m);
	tile_unpin(t);
	*out = m;

	if (t->failed) return;
	plat_rw_exclusive(&sh->lock);
	int slot = -1;
	for (int w = 0; w < META_WAYS; w++) {
		if (entries[set_base + w].seq == 0 || entries[set_base + w].seq == seq) { slot = w; break; }
	}
	if (slot < 0) slot = (int)(sh->hand++ & (META_WAYS - 1));
	MetaEntry *e = &entries[set_base + slot];
	e->seq = seq;
	e->tag = tag;
	memcpy(e->def, s->defbytes, 4);
	e->meta = m;
	plat_rw_exclusive_done(&sh->lock);
}

Rect surface_nonzero_bounds_in(const Surface *s, Rect lr) {
	if (rect_is_empty(lr)) return rect_make(0, 0, 0, 0);
	bool def_nz = s->fmt.alpha ? (s->def[pf_channels(s->fmt) - 1] > 0.0f) : (s->def[0] > 0.0f);
	if (s->count == 0) return def_nz ? lr : rect_make(0, 0, 0, 0);
	Rect out = rect_make(0, 0, 0, 0);
	int tx0 = tile_of(lr.x0), tx1 = tile_of(lr.x1 - 1);
	int ty0 = tile_of(lr.y0), ty1 = tile_of(lr.y1 - 1);
	for (int ty = ty0; ty <= ty1; ty++) {
		for (int tx = tx0; tx <= tx1; tx++) {
			Tile *t = surface_tile_get(s, tx, ty);
			Rect tr;
			if (!t) {
				if (!def_nz) continue;
				tr = tile_rect(tx, ty);
			} else {
				TileMeta m;
				tile_meta_get(s, t, &m);
				if (m.nz_x1 <= m.nz_x0 || m.nz_y1 <= m.nz_y0) continue;
				tr = rect_make(tx * TILE_SIZE + m.nz_x0, ty * TILE_SIZE + m.nz_y0,
					tx * TILE_SIZE + m.nz_x1, ty * TILE_SIZE + m.nz_y1);
			}
			tr = rect_isect(tr, lr);
			if (!rect_is_empty(tr)) out = rect_is_empty(out) ? tr : rect_union(out, tr);
		}
	}
	return out;
}

/* ---- H4 (PhotoCraft shift.rs): tile-parallel Surface::translated with uniform tile sharing ---- */

typedef struct {
	const Surface *src;
	int dx, dy, bpp;
	size_t tile_bytes;
	int *dtx, *dty;
	Tile **out;
	uint8_t def_row[TILE_SIZE * MAX_CHANNELS * 4];
	bool def_zero;
} ShiftParJob;

static void shift_tile_worker(void *ctx, int i) {
	ShiftParJob *j = ctx;
	int tx = j->dtx[i], ty = j->dty[i], dx = j->dx, dy = j->dy, bpp = j->bpp;
	Rect dr = tile_rect(tx, ty);
	Rect sr = rect_make(dr.x0 - dx, dr.y0 - dy, dr.x1 - dx, dr.y1 - dy);
	int stx0 = tile_of(sr.x0), stx1 = tile_of(sr.x1 - 1);
	int sty0 = tile_of(sr.y0), sty1 = tile_of(sr.y1 - 1);

	/* Fast path (PhotoCraft shift.rs): if all 1..4 source tiles under sr exist and share one
	 * uniform RGBA8 value, retain one source tile directly without allocating or copying! */
	if (j->src->fmt.sample == SAMPLE_U8 && j->src->fmt.mode == MODE_RGB && j->src->fmt.alpha) {
		Tile *first_t = NULL;
		uint8_t uval[4] = { 0 };
		bool all_same = true;
		for (int sy = sty0; sy <= sty1 && all_same; sy++) {
			for (int sx = stx0; sx <= stx1 && all_same; sx++) {
				Tile *st = surface_tile_get(j->src, sx, sy);
				if (!st) { all_same = false; break; }
				TileMeta m;
				tile_meta_get(j->src, st, &m);
				if (!m.uniform) { all_same = false; break; }
				if (!first_t) { first_t = st; memcpy(uval, m.uniform_px, 4); }
				else if (memcmp(uval, m.uniform_px, 4) != 0) all_same = false;
			}
		}
		if (all_same && first_t) {
			if (memcmp(uval, j->src->defbytes, 4) == 0) { j->out[i] = NULL; return; }
			tile_retain(first_t);
			j->out[i] = first_t;
			return;
		}
	}

	Tile *dt = tile_new(j->tile_bytes);
	uint8_t *d = tile_pin_mut(dt);
	if (j->def_zero) memset(d, 0, j->tile_bytes);
	else {
		size_t row_b = (size_t)TILE_SIZE * bpp;
		for (int y = 0; y < TILE_SIZE; y++) memcpy(d + (size_t)y * row_b, j->def_row, row_b);
	}
	for (int sy = sty0; sy <= sty1; sy++) {
		for (int sx = stx0; sx <= stx1; sx++) {
			Tile *st = surface_tile_get(j->src, sx, sy);
			if (!st) continue;
			Rect sdr = rect_make(sx * TILE_SIZE + dx, sy * TILE_SIZE + dy, (sx + 1) * TILE_SIZE + dx, (sy + 1) * TILE_SIZE + dy);
			Rect part = rect_isect(dr, sdr);
			if (rect_is_empty(part)) continue;
			const uint8_t *td = tile_pin(st);
			int w = rect_w(part);
			for (int y = part.y0; y < part.y1; y++) {
				const uint8_t *sp = td + ((size_t)((y - dy) & (TILE_SIZE - 1)) * TILE_SIZE + ((part.x0 - dx) & (TILE_SIZE - 1))) * bpp;
				uint8_t *dp = d + ((size_t)(y & (TILE_SIZE - 1)) * TILE_SIZE + (part.x0 & (TILE_SIZE - 1))) * bpp;
				memcpy(dp, sp, (size_t)w * bpp);
			}
			tile_unpin(st);
		}
	}
	tile_unpin_mut(dt);
	j->out[i] = dt;
}

void surface_translated_par(Surface *dst, const Surface *src, int dx, int dy) {
	surface_init(dst, src->fmt, src->def);
	if (src->count == 0) return;
	/* Collect unique target tile coords using an open-addressed hash set */
	int cap = 64;
	while (cap < src->count * 8) cap *= 2;
	uint64_t *set = xmalloc((size_t)cap * sizeof(uint64_t));
	uint8_t *used = xcalloc((size_t)cap, 1);
	int *dtx = xmalloc((size_t)src->count * 4 * sizeof(int));
	int *dty = xmalloc((size_t)src->count * 4 * sizeof(int));
	int nt = 0, mask = cap - 1;
	for (int i = 0; i < src->cap; i++) {
		if (!src->slots[i].t) continue;
		Rect sr = tile_rect(src->slots[i].x, src->slots[i].y);
		Rect dr = rect_make(sr.x0 + dx, sr.y0 + dy, sr.x1 + dx, sr.y1 + dy);
		for (int ty = tile_of(dr.y0); ty <= tile_of(dr.y1 - 1); ty++) {
			for (int tx = tile_of(dr.x0); tx <= tile_of(dr.x1 - 1); tx++) {
				uint64_t key = ((uint64_t)(uint32_t)tx << 32) | (uint32_t)ty;
				uint32_t h = (uint32_t)((key ^ (key >> 33)) * 0x9E3779B1u) & (uint32_t)mask;
				while (used[h] && set[h] != key) h = (h + 1) & (uint32_t)mask;
				if (!used[h]) { used[h] = 1; set[h] = key; dtx[nt] = tx; dty[nt] = ty; nt++; }
			}
		}
	}
	xfree(used);
	xfree(set);
	Tile **out = xcalloc((size_t)nt, sizeof(Tile *));
	ShiftParJob job;
	memset(&job, 0, sizeof job);
	job.src = src; job.dx = dx; job.dy = dy; job.bpp = pf_bpp(src->fmt);
	job.tile_bytes = (size_t)TILE_SIZE * TILE_SIZE * job.bpp;
	job.dtx = dtx; job.dty = dty; job.out = out;
	job.def_zero = true;
	for (int k = 0; k < job.bpp; k++) if (src->defbytes[k]) job.def_zero = false;
	for (int x = 0; x < TILE_SIZE; x++) memcpy(job.def_row + (size_t)x * job.bpp, src->defbytes, job.bpp);
	par_for(nt, shift_tile_worker, &job);
	for (int i = 0; i < nt; i++) if (out[i]) surface_insert_tile_raw(dst, dtx[i], dty[i], out[i]);
	xfree(out); xfree(dtx); xfree(dty);
}

static bool row_has_diff(const uint8_t *row, int bpp, const uint8_t *def, uint32_t def32) {
	if (bpp == 4) { const uint32_t *p = (const uint32_t *)row; for (int x = 0; x < TILE_SIZE; x++) if (p[x] != def32) return true; return false; }
	if (bpp == 1) { uint8_t d0 = def[0]; for (int x = 0; x < TILE_SIZE; x++) if (row[x] != d0) return true; return false; }
	for (int x = 0; x < TILE_SIZE; x++) if (memcmp(row + (size_t)x * bpp, def, bpp) != 0) return true;
	return false;
}

static void scan_tile_bounds(Tile *t, int ox, int oy, int bpp, const uint8_t *def, uint32_t def32, Rect *b) {
	if (!rect_is_empty(*b) && ox >= b->x0 && ox + TILE_SIZE <= b->x1 && oy >= b->y0 && oy + TILE_SIZE <= b->y1) return;
	const uint8_t *d = tile_pin(t);
	int y0 = 0, y1 = TILE_SIZE - 1;
	size_t stride = (size_t)TILE_SIZE * bpp;
	while (y0 <= y1 && !row_has_diff(d + (size_t)y0 * stride, bpp, def, def32)) y0++;
	if (y0 > y1) { tile_unpin(t); return; }
	while (y1 > y0 && !row_has_diff(d + (size_t)y1 * stride, bpp, def, def32)) y1--;
	int x0 = TILE_SIZE, x1 = -1;
	for (int y = y0; y <= y1; y++) {
		const uint8_t *row = d + (size_t)y * stride;
		if (bpp == 4) {
			const uint32_t *p = (const uint32_t *)row;
			for (int x = 0; x < x0; x++) if (p[x] != def32) { x0 = x; break; }
			for (int x = TILE_SIZE - 1; x > x1; x--) if (p[x] != def32) { x1 = x; break; }
		} else if (bpp == 1) {
			uint8_t d0 = def[0];
			for (int x = 0; x < x0; x++) if (row[x] != d0) { x0 = x; break; }
			for (int x = TILE_SIZE - 1; x > x1; x--) if (row[x] != d0) { x1 = x; break; }
		} else {
			for (int x = 0; x < x0; x++) if (memcmp(row + (size_t)x * bpp, def, bpp) != 0) { x0 = x; break; }
			for (int x = TILE_SIZE - 1; x > x1; x--) if (memcmp(row + (size_t)x * bpp, def, bpp) != 0) { x1 = x; break; }
		}
		if (x0 == 0 && x1 == TILE_SIZE - 1) break;
	}
	tile_unpin(t);
	if (x1 >= 0) *b = rect_union(*b, rect_make(ox + x0, oy + y0, ox + x1 + 1, oy + y1 + 1));
}

/* Content bounds already scanned, by surface version: the transform box asks for every selected
 * layer's after each edit, and an unchanged (or only moved) layer must not be read again. */
#define BOUNDS_SLOTS 65536
static struct { uint64_t ver; int count; uint8_t def[4]; Rect b; } g_bounds[BOUNDS_SLOTS];
static PlatRw g_bounds_lock;

static bool bounds_known(const Surface *s, Rect *b) {
	bool hit = false;
	plat_rw_shared(&g_bounds_lock);
	int i = (int)(s->ver & (BOUNDS_SLOTS - 1));
	/* only surface_prune (fewer tiles, same pixels) and raw inserts (more tiles) keep the version */
	if (g_bounds[i].ver == s->ver && s->count <= g_bounds[i].count && !memcmp(g_bounds[i].def, s->defbytes, 4)) {
		*b = g_bounds[i].b;
		hit = true;
	}
	plat_rw_shared_done(&g_bounds_lock);
	return hit;
}

static void bounds_keep(const Surface *s, Rect b) {
	plat_rw_exclusive(&g_bounds_lock);
	int i = (int)(s->ver & (BOUNDS_SLOTS - 1));
	g_bounds[i].ver = s->ver;
	g_bounds[i].count = s->count;
	memcpy(g_bounds[i].def, s->defbytes, 4);
	g_bounds[i].b = b;
	plat_rw_exclusive_done(&g_bounds_lock);
}

void surface_bounds_moved(const Surface *dst, const Surface *src, int dx, int dy) {
	Rect b;
	if (dst->count == 0 || src->count == 0 || !bounds_known(src, &b)) return;
	if (!rect_is_empty(b)) b = rect_make(b.x0 + dx, b.y0 + dy, b.x1 + dx, b.y1 + dy);
	bounds_keep(dst, b);
}

void surface_bounds_set(const Surface *s, Rect b) {
	if (!s || s->count == 0) return;
	bounds_keep(s, b);
}

Rect surface_content_bounds(const Surface *s) {
	Rect b = { 0, 0, 0, 0 };
	if (!s || s->count == 0 || bounds_known(s, &b)) return b;
	PC_COUNT(C_BOUNDS_SCAN, 1);
	int bpp = pf_bpp(s->fmt), ext[4] = { -1, -1, -1, -1 };
	uint32_t def32 = 0;
	if (bpp == 4) memcpy(&def32, s->defbytes, 4);
	for (int i = 0; i < s->cap; i++) {
		if (!s->slots[i].t) continue;
		if (ext[0] < 0 || s->slots[i].x < s->slots[ext[0]].x) ext[0] = i;
		if (ext[1] < 0 || s->slots[i].x > s->slots[ext[1]].x) ext[1] = i;
		if (ext[2] < 0 || s->slots[i].y < s->slots[ext[2]].y) ext[2] = i;
		if (ext[3] < 0 || s->slots[i].y > s->slots[ext[3]].y) ext[3] = i;
	}
	for (int k = 0; k < 4; k++) if (ext[k] >= 0)
		scan_tile_bounds(s->slots[ext[k]].t, s->slots[ext[k]].x * TILE_SIZE, s->slots[ext[k]].y * TILE_SIZE, bpp, s->defbytes, def32, &b);
	for (int i = 0; i < s->cap; i++) if (s->slots[i].t)
		scan_tile_bounds(s->slots[i].t, s->slots[i].x * TILE_SIZE, s->slots[i].y * TILE_SIZE, bpp, s->defbytes, def32, &b);
	bounds_keep(s, b);
	return b;
}
