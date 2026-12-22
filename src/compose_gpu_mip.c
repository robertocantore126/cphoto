/* Z1: Layer mip atlas packing into 256^2 GPU pool slots and per-level route budget.
 * At step s > 1 (levels 1..3: 128^2, 64^2, 32^2), 4, 16 or 64 mip tiles pack into one
 * 256^2 pool slot, reducing GPU uploads, VRAM and driver commit by 4x / 16x / 64x. */
#define PC_MEM_TAG MEM_CACHE
#include "compose.h"
#include "compose_view_tiles.h"
#include "plat.h"
#include "raster.h"
#include "raster_defer.h"
#include "doc_recipe.h"
#include "spill.h"
#include "trace/trace.h"
#include <string.h>
#if defined(_MSC_VER) && defined(_M_X64)
#include <intrin.h>
#include <immintrin.h>
static inline int mip_ctz64(uint64_t x) { unsigned long i = 0; _BitScanForward64(&i, x); return (int)i; }
#else
static inline int mip_ctz64(uint64_t x) { int i = 0; while ((x & 1ULL) == 0ULL) { x >>= 1; i++; } return i; }
#endif

enum { MIP_HASH_CAP = 32768u };

typedef struct {
	uint32_t buf, slot;
	uint64_t used_mask; /* bit per sub-slot: 4 (lvl 1), 16 (lvl 2), 64 (lvl 3) */
	uint8_t level;
} MipPage;

typedef struct {
	const Tile *t;
	uint64_t seq, last_gen;
	uint32_t page_idx;
	uint8_t level, sub, used;
} MipEntry;

struct GpuMipCache {
	MipPage *pages;
	int npages, page_cap;
	MipEntry *ht;
	uint32_t count, tombs;
	uint64_t epoch; /* bumped whenever a slot an entry list may name is freed */
	uint8_t scratch[128 * 128 * 4];
};
uint64_t gpu_mip_epoch(const GpuMipCache *mc) { return mc ? mc->epoch : 0; }

static inline uint32_t mip_hash(const Tile *t, uint8_t lvl) {
	uint64_t x = (uint64_t)(uintptr_t)t ^ ((uint64_t)lvl * 0x9E3779B97F4A7C15ULL);
	x ^= x >> 33; x *= 0xff51afd7ed558ccdULL; x ^= x >> 33;
	return (uint32_t)x & (MIP_HASH_CAP - 1u);
}

static inline uint64_t mip_full_mask(uint8_t lvl) {
	int nsub = 1 << (2 * lvl);
	return nsub >= 64 ? ~0ULL : ((1ULL << nsub) - 1ULL);
}

GpuMipCache *gpu_mip_cache_create(void) {
	GpuMipCache *mc = (GpuMipCache *)pc_calloc(1, sizeof *mc, MEM_CACHE);
	mc->ht = (MipEntry *)pc_calloc(MIP_HASH_CAP, sizeof(MipEntry), MEM_CACHE);
	return mc;
}

void gpu_mip_cache_clear(GpuMipCache *mc, PlatGpuRes *res) {
	if (!mc) return;
	if (res) {
		for (int i = 0; i < mc->npages; i++)
			if (mc->pages[i].used_mask) plat_gpu_res_free_slot(res, mc->pages[i].buf, mc->pages[i].slot);
	}
	mc->npages = 0; mc->count = 0; mc->tombs = 0; mc->epoch++;
	if (mc->ht) memset(mc->ht, 0, MIP_HASH_CAP * sizeof(MipEntry));
}

void gpu_mip_cache_destroy(GpuMipCache *mc, PlatGpuRes *res) {
	if (!mc) return;
	gpu_mip_cache_clear(mc, res);
	pc_free(mc->pages);
	pc_free(mc->ht);
	pc_free(mc);
}

static void mip_evict_old(GpuMipCache *mc, PlatGpuRes *res, uint64_t cur_gen) {
	bool any = false;
	for (uint32_t i = 0; i < MIP_HASH_CAP; i++) {
		MipEntry *e = &mc->ht[i];
		if (e->used != 1 || cur_gen < e->last_gen || cur_gen - e->last_gen <= 4ULL) continue;
		MipPage *p = &mc->pages[e->page_idx];
		p->used_mask &= ~(1ULL << e->sub);
		if (p->used_mask == 0ULL && res) plat_gpu_res_free_slot(res, p->buf, p->slot);
		e->used = 2; mc->count--; mc->tombs++; any = true;
	}
	if (any) mc->epoch++; /* cached plans may name the freed sub-slots */
	if (mc->tombs * 2u >= MIP_HASH_CAP) {
		/* rebuild without the tombstones: clearing only when empty left lookups scanning them for good */
		MipEntry *fresh = (MipEntry *)pc_calloc(MIP_HASH_CAP, sizeof(MipEntry), MEM_CACHE);
		for (uint32_t i = 0; i < MIP_HASH_CAP; i++) {
			if (mc->ht[i].used != 1) continue;
			uint32_t h = mip_hash(mc->ht[i].t, mc->ht[i].level);
			while (fresh[h].used) h = (h + 1u) & (MIP_HASH_CAP - 1u);
			fresh[h] = mc->ht[i];
		}
		pc_free(mc->ht); mc->ht = fresh; mc->tombs = 0;
	}
}

static bool mip_alloc_sub(GpuMipCache *mc, PlatGpuRes *res, uint8_t lvl, uint32_t *out_page, uint8_t *out_sub) {
	uint64_t full = mip_full_mask(lvl);
	int nsub = 1 << (2 * lvl);
	for (int i = 0; i < mc->npages; i++) {
		MipPage *p = &mc->pages[i];
		if (p->used_mask == 0ULL || p->level != lvl || p->used_mask == full) continue;
		for (int s = 0; s < nsub; s++) {
			if (!(p->used_mask & (1ULL << s))) {
				p->used_mask |= 1ULL << s;
				*out_page = (uint32_t)i; *out_sub = (uint8_t)s;
				return true;
			}
		}
	}
	uint32_t buf = 0, slot = 0;
	if (!plat_gpu_res_alloc_slot(res, &buf, &slot)) return false;
	int pi = -1;
	for (int i = 0; i < mc->npages; i++) if (mc->pages[i].used_mask == 0ULL) { pi = i; break; }
	if (pi < 0) {
		if (mc->npages >= mc->page_cap) {
			int nc = mc->page_cap < 64 ? 64 : mc->page_cap * 2;
			MipPage *np = (MipPage *)pc_alloc((size_t)nc * sizeof(MipPage), MEM_CACHE);
			if (mc->npages > 0) memcpy(np, mc->pages, (size_t)mc->npages * sizeof(MipPage));
			pc_free(mc->pages); mc->pages = np; mc->page_cap = nc;
		}
		pi = mc->npages++;
	}
	mc->pages[pi] = (MipPage){ buf, slot, 1ULL, lvl };
	*out_page = (uint32_t)pi; *out_sub = 0;
	return true;
}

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

static void downsample_tile_rgba8(const uint8_t *src, uint8_t *dst, int level) {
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

/* A tile still to be computed is drawn from its small copy, every 4th pixel of it; its mip is then marked, and made
 * again from the real pixels when they are there. */
#define MIP_ROUGH (1ULL << 63)
static bool mip_from_mini(Tile *t, int level) { return level >= 2 && tile_is_deferred(t) && !tile_recipe_is_cheap(t) && !tile_mini_waits(t); }

static void downsample_mini(const uint8_t *m, uint8_t *dst, int level) {
	if (level == 2) { memcpy(dst, m, (size_t)MINI * MINI * 4u); return; }
	for (int y = 0; y < MINI; y += 2) for (int x = 0; x < MINI; x += 2, dst += 4) {
		const uint8_t *p[4] = { m + (y * MINI + x) * 4, m + (y * MINI + x + 1) * 4, m + ((y + 1) * MINI + x) * 4, m + ((y + 1) * MINI + x + 1) * 4 };
		uint32_t c[3] = { 0 }, a = 0;
		for (int k = 0; k < 4; k++) { a += p[k][3]; for (int i = 0; i < 3; i++) c[i] += p[k][i] * (uint32_t)p[k][3]; }
		for (int i = 0; i < 3; i++) dst[i] = a ? (uint8_t)((c[i] + a / 2) / a) : 0;
		dst[3] = (uint8_t)((a + 2) / 4);
	}
}

typedef struct { Tile *t; uint32_t page_idx; uint8_t level, sub, ok; bool rough; } MipTask;
typedef struct { MipTask *tasks; uint8_t *buf; int nb; } MipDownCtx;

static void mip_down_worker(void *ctx, int i) {
	MipDownCtx *j = (MipDownCtx *)ctx;
	MipTask *tk = &j->tasks[i];
	bool pinned = false;
	if (tk->rough) { downsample_mini(tile_mini(tk->t), j->buf + (size_t)i * j->nb, tk->level); tk->ok = 1; return; }
	const uint8_t *px = tile_peek_ro(tk->t, &pinned);
	tk->ok = tk->t->failed ? 0 : 1; /* a failed spill read gives a placeholder, not pixels */
	if (tk->ok) downsample_tile_rgba8(px, j->buf + (size_t)i * j->nb, tk->level);
	if (pinned) tile_unpin(tk->t);
}

/* Do not keep a reserved entry whose tile could not be read: seq 0 makes the next sync retry it. */
static void mip_entry_inval(GpuMipCache *mc, Tile *t, uint8_t lvl) {
	uint32_t h = mip_hash(t, lvl);
	for (uint32_t p = 0; p < MIP_HASH_CAP; p++) {
		MipEntry *e = &mc->ht[h];
		if (e->used == 0) return;
		if (e->used == 1 && e->t == t && e->level == lvl) { e->seq = 0; return; }
		h = (h + 1u) & (MIP_HASH_CAP - 1u);
	}
}

typedef struct { const Document *d; const uint64_t *mask; const uint32_t *dirty; int ndirty, tw, from; uint32_t pool; } WarmJob;

/* What the collecting loop and the upload would otherwise do one tile at a time on the UI thread:
 * the tile's statistics. */
static void warm_layer(const WarmJob *j, int li) {
	const Layer *l = j->d->layers[j->from + li];
	const Surface *s = &l->pixels;
	if ((j->mask && j->mask[j->from + li] == 0ULL) || !l->visible || l->kind == LAYER_GROUP || l->kind == LAYER_ADJUSTMENT || l->opacity <= 0.0f) return;
	if (((l->ox | l->oy) & 255) || layer_is_pending(l) || s->count == 0) return;
	for (int k = 0; k < j->ndirty; k++) {
		int tx = (int)(j->dirty[k] % (uint32_t)j->tw) - (l->ox >> 8), ty = (int)(j->dirty[k] / (uint32_t)j->tw) - (l->oy >> 8);
		Tile *t = surface_tile_get(s, tx, ty);
		TileMeta m;
		if (!t || (t->gpu_pool_id == j->pool && t->gpu_tag == 0u && t->gpu_seq == t->seq)) continue;
		if (t->data && !t->is_uniform) tile_meta_get(s, t, &m);
	}
}

enum { WARM_GROUP = 64 }; /* most layers have nothing here: too little work to hand out one by one */
static void warm_group(void *vp, int g) {
	const WarmJob *j = vp;
	int n = j->d->nlayers - j->from;
	for (int li = g * WARM_GROUP; li < imin(n, (g + 1) * WARM_GROUP); li++) warm_layer(j, li);
}

/* R5: collect missing (tile, level) mips for the dirty tiles, build them in parallel and upload
 * them in one batch before planning. Each entry is reserved here with tile->seq so planning hits it. */
void gpu_mip_prepare(GpuMipCache *mc, PlatGpuRes *res, uint32_t pool_id, uint64_t cur_gen,
                     const Document *d, const uint64_t *layer_mask, const uint32_t *dirty_tiles, int ndirty, int tw, int th, int step, int from) {
	if (d && dirty_tiles && ndirty >= 8 && step > 1) {
		WarmJob w = { d, ndirty <= 64 ? layer_mask : NULL, dirty_tiles, ndirty, tw, imax(from, 0), pool_id };
		par_for((d->nlayers - w.from + WARM_GROUP - 1) / WARM_GROUP, warm_group, &w);
	}
	if (!mc || !res || !d || !dirty_tiles || ndirty <= 0 || step <= 1 || !CPHOTO_SW(CPHOTO_GPU_LAYER_MIPS)) return;
	if (from < 0) from = 0;
	uint8_t lvl = step >= 8 ? 3 : step >= 4 ? 2 : 1;
	int dim = TILE_SIZE >> lvl, nb = dim * dim * 4;
	int max_tasks = (d->nlayers - from) * imin(ndirty, 16); if (max_tasks <= 0) return;
	MipTask stack_tasks[256];
	MipTask *tasks = stack_tasks;
	int cap_tasks = 256, nt = 0;
	for (int i = from; i < d->nlayers && nt < max_tasks; i++) {
		uint64_t lm = layer_mask ? layer_mask[i] : ~0ULL;
		if (lm == 0ULL) continue;
		const Layer *l = d->layers[i];
		if (!l->visible || l->kind == LAYER_GROUP || l->kind == LAYER_ADJUSTMENT) continue;
		const Surface *s = &l->pixels;
		if (s->fmt.mode != MODE_RGB || s->fmt.sample != SAMPLE_U8 || !s->fmt.alpha || l->opacity <= 0.0f) continue;
		if ((l->ox & 255) != 0 || (l->oy & 255) != 0) continue; /* shifted fallback */
		layer_ensure_loaded(l);
		LayerRecipe *rec = lvl >= 2 && s->may_defer ? layer_recipe_hold(l) : NULL; /* only asked whether: it draws what waits */
		layer_recipe_release(rec);
		uint64_t bits = ndirty <= 64 ? (lm & (ndirty == 64 ? ~0ULL : ((1ULL << ndirty) - 1ULL))) : 0ULL;
		for (int k = 0; (ndirty <= 64 ? (bits != 0ULL) : (k < ndirty)) && nt < max_tasks; ) {
			if (ndirty <= 64) { k = mip_ctz64(bits); bits &= bits - 1ULL; }
			uint32_t tidx = dirty_tiles[k];
			if (ndirty > 64) k++;
			if ((int)(tidx / (uint32_t)tw) >= th) continue;
			int tx = (int)(tidx % (uint32_t)tw) - (l->ox >> 8), ty = (int)(tidx / (uint32_t)tw) - (l->oy >> 8);
			Tile *t = surface_tile_get(s, tx, ty);
			if (!t) continue;
			if (t->gpu_pool_id == pool_id && t->gpu_tag == 0u && t->gpu_seq == t->seq) continue;
			if ((mc->count + mc->tombs) * 4u >= MIP_HASH_CAP * 3u) mip_evict_old(mc, res, cur_gen);
			if ((mc->count + 1u) * 4u >= MIP_HASH_CAP * 3u) goto collect_done;
			bool served = false;
			for (uint8_t fl = 1; fl < lvl && !served; fl++) {
				uint32_t hf = mip_hash(t, fl);
				for (uint32_t p = 0; p < MIP_HASH_CAP; p++) {
					MipEntry *e = &mc->ht[hf];
					if (e->used == 0) break;
					if (e->used == 1 && e->t == t && e->level == fl && e->seq == t->seq) { e->last_gen = cur_gen; served = true; break; }
					hf = (hf + 1u) & (MIP_HASH_CAP - 1u);
				}
			}
			if (served) continue;
			uint32_t h = mip_hash(t, lvl), ins = MIP_HASH_CAP; MipEntry *hit = NULL;
			for (uint32_t p = 0; p < MIP_HASH_CAP; p++) {
				MipEntry *e = &mc->ht[h];
				if (e->used == 0) { if (ins == MIP_HASH_CAP) ins = h; break; }
				if (e->used == 2 && ins == MIP_HASH_CAP) ins = h;
				if (e->used == 1 && e->t == t && e->level == lvl) { hit = e; break; }
				h = (h + 1u) & (MIP_HASH_CAP - 1u);
			}
			if (rec && tile_is_deferred(t) && !tile_recipe_is_cheap(t)) continue;
			bool rough = mip_from_mini(t, lvl); uint64_t seq = rough ? t->seq | MIP_ROUGH : t->seq;
			if (hit && hit->seq == seq) { hit->last_gen = cur_gen; continue; }
			if (t->is_uniform) continue;
			if (t->data) { TileMeta tm; tile_meta_get(s, t, &tm); if (tm.uniform) continue; }
			if (nt >= cap_tasks) {
				int ncap = cap_tasks * 2; if (ncap > max_tasks) ncap = max_tasks;
				MipTask *ntasks = (MipTask *)pc_alloc((size_t)ncap * sizeof(MipTask), MEM_SCRATCH);
				memcpy(ntasks, tasks, (size_t)nt * sizeof(MipTask));
				if (tasks != stack_tasks) pc_free(tasks);
				tasks = ntasks; cap_tasks = ncap;
			}
			if (hit) {
				MipTask *tk = &tasks[nt++]; tk->t = t; tk->page_idx = hit->page_idx; tk->sub = hit->sub; tk->level = lvl; tk->rough = rough;
				hit->seq = seq; hit->last_gen = cur_gen;
			} else {
				if (ins == MIP_HASH_CAP) continue;
				uint32_t pi = 0; uint8_t sub = 0;
				if (!mip_alloc_sub(mc, res, lvl, &pi, &sub)) { mip_evict_old(mc, res, cur_gen); if (!mip_alloc_sub(mc, res, lvl, &pi, &sub)) continue; }
				if (mc->ht[ins].used == 2) mc->tombs--;
				mc->ht[ins] = (MipEntry){ t, seq, cur_gen, pi, lvl, sub, 1 };
				mc->count++;
				MipTask *tk = &tasks[nt++]; tk->t = t; tk->page_idx = pi; tk->sub = sub; tk->level = lvl; tk->rough = rough;
			}
		}
	}
collect_done:
	if (nt <= 0) { if (tasks != stack_tasks) pc_free(tasks); return; }
	uint8_t *buf = (uint8_t *)pc_alloc((size_t)nt * (size_t)nb, MEM_SCRATCH);
	MipDownCtx dc = { tasks, buf, nb };
	PC_ZONE_BEGIN_ID(zmb, "gpu.mips_build", CAT_WORKER);
	par_for(nt, mip_down_worker, &dc);
	PC_ZONE_END_ID(zmb);
	PC_ZONE_BEGIN_ID(zmu, "gpu.mips_upload", CAT_UI);
	plat_gpu_res_upload_begin(res);
	for (int i = 0; i < nt; i++) {
		MipTask *tk = &tasks[i];
		if (!tk->ok) { mip_entry_inval(mc, tk->t, tk->level); continue; }
		MipPage *pg = &mc->pages[tk->page_idx];
		plat_gpu_res_upload_subtile(res, pg->buf, pg->slot, (uint32_t)tk->sub * (uint32_t)nb, (uint32_t)nb, buf + (size_t)i * nb);
	}
	plat_gpu_res_upload_end(res);
	PC_ZONE_END_ID(zmu);
	pc_free(buf);
	if (tasks != stack_tasks) pc_free(tasks);
}

static void mip_make(GpuMipCache *mc, PlatGpuRes *res, Tile *t, const MipPage *pg, int sub, int lvl, bool rough) {
	uint32_t nb = (uint32_t)(TILE_SIZE >> lvl) * (uint32_t)(TILE_SIZE >> lvl) * 4u;
	if (rough) downsample_mini(tile_mini(t), mc->scratch, lvl);
	else { downsample_tile_rgba8(tile_pin(t), mc->scratch, lvl); tile_unpin(t); }
	plat_gpu_res_upload_subtile(res, pg->buf, pg->slot, (uint32_t)sub * nb, nb, mc->scratch);
}

bool gpu_mip_ensure(GpuMipCache *mc, PlatGpuRes *res, uint32_t pool_id, uint64_t cur_gen,
                    const Surface *s, int tx, int ty, int step, GpuResEntry *out_e) {
	if (!mc || !res || !s || step <= 1 || !CPHOTO_SW(CPHOTO_GPU_LAYER_MIPS)) return false;
	if (s->fmt.mode != MODE_RGB || s->fmt.sample != SAMPLE_U8 || !s->fmt.alpha) return false;
	Tile *t = surface_tile_get(s, tx, ty);
	if (!t) return false;
	/* If level 0 is already resident in the pool for this tile, serve it for free. */
	if (t->gpu_pool_id == pool_id && t->gpu_tag == 0u && t->gpu_seq == t->seq) return false;
	uint8_t lvl = step >= 8 ? 3 : step >= 4 ? 2 : 1;
	bool rough = mip_from_mini(t, lvl);
	/* Check if a finer or equal mip level is already resident. */
	for (uint8_t try_l = 1; try_l <= lvl; try_l++) {
		uint32_t h = mip_hash(t, try_l);
		for (uint32_t p = 0; p < MIP_HASH_CAP; p++) {
			MipEntry *e = &mc->ht[h];
			if (e->used == 0) break;
			if (e->used == 1 && e->t == t && e->level == try_l) {
				if (e->seq == t->seq || (rough && e->seq == (t->seq | MIP_ROUGH))) {
					e->last_gen = cur_gen;
					MipPage *pg = &mc->pages[e->page_idx];
					out_e->op = GPU_OP_RASTER; out_e->buf = pg->buf; out_e->slot = pg->slot;
					out_e->pad[0] = ((uint32_t)e->sub << 8) | try_l;
					return true;
				}
				if (try_l == lvl) {
					MipPage *pg = &mc->pages[e->page_idx];
					mip_make(mc, res, t, pg, e->sub, lvl, rough);
					e->seq = rough ? t->seq | MIP_ROUGH : t->seq; e->last_gen = cur_gen;
					out_e->op = GPU_OP_RASTER; out_e->buf = pg->buf; out_e->slot = pg->slot;
					out_e->pad[0] = ((uint32_t)e->sub << 8) | lvl;
					return true;
				}
				break;
			}
			h = (h + 1u) & (MIP_HASH_CAP - 1u);
		}
	}
	if ((mc->count + mc->tombs) * 4u >= MIP_HASH_CAP * 3u) mip_evict_old(mc, res, cur_gen);
	if ((mc->count + 1u) * 4u >= MIP_HASH_CAP * 3u || mc->count >= MIP_HASH_CAP - 1u) return false;
	uint32_t pi = 0; uint8_t sub = 0;
	if (!mip_alloc_sub(mc, res, lvl, &pi, &sub)) {
		mip_evict_old(mc, res, cur_gen);
		if (!mip_alloc_sub(mc, res, lvl, &pi, &sub)) return false;
	}
	MipPage *pg = &mc->pages[pi];
	mip_make(mc, res, t, pg, sub, lvl, rough);
	uint32_t h = mip_hash(t, lvl);
	while (mc->ht[h].used == 1) h = (h + 1u) & (MIP_HASH_CAP - 1u);
	if (mc->ht[h].used == 2) mc->tombs--;
	mc->ht[h] = (MipEntry){ t, rough ? t->seq | MIP_ROUGH : t->seq, cur_gen, pi, lvl, sub, 1 };
	mc->count++;
	out_e->op = GPU_OP_RASTER; out_e->buf = pg->buf; out_e->slot = pg->slot;
	out_e->pad[0] = ((uint32_t)sub << 8) | lvl;
	return true;
}

/* Z1: Route budget per level: raw_tiles >> (2 * level) when mip packing is enabled. */
static bool mip_layer_ok(const Layer *l) {
	if (!l || l->kind == LAYER_GROUP || l->kind == LAYER_ADJUSTMENT || !l->visible || l->opacity <= 0.0f) return false;
	const Surface *s = &l->pixels;
	if (s->fmt.mode != MODE_RGB || s->fmt.sample != SAMPLE_U8 || !s->fmt.alpha) return false;
	if (((l->ox & 255) != 0 || (l->oy & 255) != 0) && s->def[3] <= 0.0f) return false;
	return true;
}

static uint64_t mip_layer_cost(const Layer *l, uint64_t div) {
	if (!l || !l->visible) return 0;
	uint64_t c = mip_layer_ok(l) ? ((uint64_t)l->pixels.count + div - 1ULL) / div : (uint64_t)l->pixels.count;
	if (l->has_mask && l->mask_enabled) c += (uint64_t)((l->mask.count + 3) / 4);
	if (l->fx && l->fx->on && l->opacity > 0.0f && l->fx_stack) {
		const FxStack *st = l->fx_stack;
		for (int k = 0; k < st->next; k++) c += (uint64_t)st->ext[k].pixels.count;
		for (int k = 0; k < st->nover; k++) c += (uint64_t)st->over[k].pixels.count;
	}
	return c;
}

GpuRoute compose_gpu_choose_route_step(const Document *d, uint64_t vram_bytes, int step, int *out_prefix_end) {
	if (out_prefix_end) *out_prefix_end = 0;
	if (!d || vram_bytes == 0) return GPU_ROUTE_CPU;
	/* The graph and layer mips keep the whole stack resident; this switch removes the CPU prefix
	 * route for testing that claim. Off by default: the pool can still run out on a small card. */
	if (CPHOTO_SW(CPHOTO_GPU_NO_PARTIAL)) return GPU_ROUTE_FULL;
	if (step <= 1 || !CPHOTO_SW(CPHOTO_GPU_LAYER_MIPS))
		return compose_gpu_choose_route(d, vram_bytes, out_prefix_end);
	int lvl = step >= 8 ? 3 : step >= 4 ? 2 : 1;
	uint64_t div = 1ULL << (2 * lvl);
	uint64_t pool_cap = (uint64_t)plat_gpu_res_max_slots() * (uint64_t)TILE_SIZE * TILE_SIZE * 4ULL;
	uint64_t pm = plat_physical_memory();
	if (pm > 0 && ((pm * 15ULL) / 100ULL) < pool_cap) pool_cap = (pm * 15ULL) / 100ULL;
	uint64_t vram_budget = (vram_bytes * 50ULL) / 100ULL, pool_budget = (pool_cap * 65ULL) / 100ULL;
	uint64_t budget = vram_budget < pool_budget ? vram_budget : pool_budget, eff_tiles = 0;
	bool pure_mip = true;
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		if (!l->visible) continue;
		eff_tiles += mip_layer_cost(l, div);
		if (!mip_layer_ok(l) || (l->has_mask && l->mask_enabled) ||
			(l->fx && l->fx->on && l->opacity > 0.0f && l->fx_stack && (l->fx_stack->next + l->fx_stack->nover > 0))) pure_mip = false;
	}
	if (eff_tiles * (uint64_t)TILE_SIZE * TILE_SIZE * 4ULL <= budget) return GPU_ROUTE_FULL;
	int uniq = 0;
	uint64_t eff_uniq = ((uint64_t)compose_gpu_census(d, &uniq) + div - 1ULL) / div;
	if (pure_mip && eff_uniq <= budget) return GPU_ROUTE_FULL;
	int prefix = 0; uint64_t acc = 0;
	for (int i = d->nlayers - 1; i >= 0; i--) {
		const Layer *l = d->layers[i];
		if (!l->visible) continue;
		uint64_t lb = mip_layer_cost(l, 1) * (uint64_t)TILE_SIZE * TILE_SIZE * 4ULL; /* partial route keeps the plain prefix */
		if (acc + lb > budget / 2ULL) { prefix = i + 1; break; }
		acc += lb;
	}
	while (prefix > 0 && prefix < d->nlayers) {
		int top = prefix;
		while (top < d->nlayers && d->layers[top]->parent_id != 0) top++;
		if (d->layers[prefix - 1]->parent_id == 0 && top < d->nlayers && !d->layers[top]->clipped) break;
		prefix--;
	}
	if (out_prefix_end) *out_prefix_end = prefix;
	return GPU_ROUTE_PARTIAL;
}

/* Z3.1: Zoom gesture sync deferral (CPHOTO_ZOOM_SYNC restores old blocking behaviour). */
static uint64_t g_last_zoom_ticks;

void compose_gpu_note_zoom(void) { g_last_zoom_ticks = plat_ticks(); }

static inline int step_to_lvl(int s) { return s >= 64 ? 6 : s >= 32 ? 5 : s >= 16 ? 4 : s >= 8 ? 3 : s >= 4 ? 2 : s >= 2 ? 1 : 0; }

bool compose_gpu_zoom_defer(int cur_step, int shown_step) {
	if (CPHOTO_SW(CPHOTO_ZOOM_SYNC) || shown_step <= 0 || g_last_zoom_ticks == 0) return false;
	uint64_t freq = plat_tick_freq();
	if (freq == 0 || (plat_ticks() - g_last_zoom_ticks) * 1000ULL >= freq * 120ULL) return false;
	int d = step_to_lvl(cur_step) - step_to_lvl(shown_step);
	return d > -2 && d < 2;
}

static int cmp_u64(const void *a, const void *b) {
	uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
	return (x > y) - (x < y);
}

/* Z3.2: Sort visible dirty tiles from viewport centre outwards for progressive zoom-in refinement. */
void compose_gpu_sort_center_out(uint32_t *tiles, int n, int tw, int cx, int cy) {
	if (!tiles || n <= 1 || tw <= 0 || CPHOTO_SW(CPHOTO_ZOOM_SYNC)) return;
	if (n > 64) { /* a whole large document: distance, then the order they came in (as below) */
		uint64_t *k = pc_alloc((size_t)n * (sizeof(uint64_t) + sizeof(uint32_t)), MEM_SCRATCH);
		uint32_t *was = (uint32_t *)(k + n);
		memcpy(was, tiles, (size_t)n * sizeof *was);
		for (int i = 0; i < n; i++) {
			int kx = (int)(was[i] % (uint32_t)tw) - cx, ky = (int)(was[i] / (uint32_t)tw) - cy;
			k[i] = (uint64_t)(uint32_t)(kx * kx + ky * ky) << 32 | (uint32_t)i;
		}
		qsort(k, (size_t)n, sizeof *k, cmp_u64);
		for (int i = 0; i < n; i++) tiles[i] = was[(uint32_t)k[i]];
		pc_free(k);
		return;
	}
	for (int i = 1; i < n; i++) {
		uint32_t key = tiles[i];
		int kx = (int)(key % (uint32_t)tw) - cx, ky = (int)(key / (uint32_t)tw) - cy;
		int kd = kx * kx + ky * ky;
		int j = i - 1;
		while (j >= 0) {
			int jx = (int)(tiles[j] % (uint32_t)tw) - cx, jy = (int)(tiles[j] / (uint32_t)tw) - cy;
			if (jx * jx + jy * jy <= kd) break;
			tiles[j + 1] = tiles[j];
			j--;
		}
		tiles[j + 1] = key;
	}
}

/* Ported from GIMP's GimpChunkIterator (3-sample sliding window of tiles/tick):
 * dynamically sizes each gpu.sync batch to fit the remaining frame budget instead of
 * submitting a fixed 8/16-tile batch that can stall for 500+ ms on dense documents. */
static struct { double hist[3]; int hi, hn; uint64_t doc; int step; } g_chunk_rate;

int compose_gpu_adaptive_batch(uint64_t doc_id, int step, uint64_t rem_ticks, int max_limit) {
	if (CPHOTO_SW(CPHOTO_FIXED_GPU_BATCH) || max_limit <= 1) return max_limit;
	if (g_chunk_rate.doc != doc_id || g_chunk_rate.step != step) {
		g_chunk_rate.doc = doc_id; g_chunk_rate.step = step; g_chunk_rate.hi = 0; g_chunk_rate.hn = 0;
		return imin(max_limit, 4);
	}
	if (g_chunk_rate.hn <= 0) return imin(max_limit, 4);
	double sum = 0.0;
	for (int i = 0; i < g_chunk_rate.hn; i++) sum += g_chunk_rate.hist[i];
	int est = (int)((sum / (double)g_chunk_rate.hn) * (double)rem_ticks);
	return iclamp(est, 1, max_limit);
}

void compose_gpu_note_batch_time(uint64_t doc_id, int step, int ntiles, uint64_t dt_ticks) {
	if (ntiles <= 0 || dt_ticks == 0 || CPHOTO_SW(CPHOTO_FIXED_GPU_BATCH)) return;
	if (g_chunk_rate.doc != doc_id || g_chunk_rate.step != step) {
		g_chunk_rate.doc = doc_id; g_chunk_rate.step = step; g_chunk_rate.hi = 0; g_chunk_rate.hn = 0;
	}
	g_chunk_rate.hist[g_chunk_rate.hi] = (double)ntiles / (double)dt_ticks;
	g_chunk_rate.hi = (g_chunk_rate.hi + 1) % 3;
	if (g_chunk_rate.hn < 3) g_chunk_rate.hn++;
}

/* Z4/R6: When view is settled and memory budget allows, queue up to 2 visible tiles at the
 * next finer zoom level on the S3 render thread; the UI only uploads finished tiles. */
bool compose_gpu_prefetch_next_zoom(CompGpu *cg, CompCache *c, const Document *d, ViewTileStore *vt,
                                    int tw, int vtx0, int vty0, int vtx1, int vty1, int cur_step, uint64_t t0, uint64_t freq) {
	if (!cg || !c || !d || !vt || cur_step <= 1) return false;
	if (!CPHOTO_SW(CPHOTO_ZOOM_PREFETCH) || !CPHOTO_SW(CPHOTO_RENDER_THREAD)) return false;
	/* Never prefetch while a GPU transform preview is active (CPU worker cannot see it and would
	 * overwrite out_buf with untransformed pixels) or under a GPU spatial Photo Look (different step
	 * changes the sharpen kernel on screen and burns CPU on a pass the GPU does in <1 ms). */
	if (compose_gpu_tf_active() || compose_look_top_gpu_idx(d) >= 0) return false;
	if (spill_room() < (128LL << 20)) return false;
	if (freq && (plat_ticks() - t0) * 1000ULL >= freq * 2ULL) return false;
	int next_step = cur_step >> 1;
	uint32_t batch[2]; int nb = 0;
	for (int ty = vty0; ty <= vty1 && nb < 2; ty++) {
		for (int tx = vtx0; tx <= vtx1 && nb < 2; tx++) {
			uint32_t idx = (uint32_t)(ty * tw + tx);
			if (!c->gpu_dirty[idx] && !view_tiles_doc_is_ready(vt, next_step, idx))
				batch[nb++] = idx;
		}
	}
	if (nb <= 0) return false;
	return render_thread_submit_prefetch(d, batch, nb, next_step, tw);
}
