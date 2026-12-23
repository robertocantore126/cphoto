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

enum { MIP_HASH_CAP = 131072u }; /* 10,000 layers of a few tiles each, and it is never more than three quarters full */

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
	int room[4], unused; /* no page before room[level] has a free place of that level, none before unused is empty */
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
	memset(mc->room, 0, sizeof mc->room); mc->unused = 0;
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
		mc->room[p->level] = imin(mc->room[p->level], (int)e->page_idx);
		if (p->used_mask == 0ULL) {
			mc->unused = imin(mc->unused, (int)e->page_idx);
			if (res) plat_gpu_res_free_slot(res, p->buf, p->slot);
		}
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
	for (int i = mc->room[lvl]; i < mc->npages; i++) {
		MipPage *p = &mc->pages[i];
		if (p->used_mask == 0ULL || p->level != lvl || p->used_mask == full) continue;
		mc->room[lvl] = i;
		for (int s = 0; s < nsub; s++) {
			if (!(p->used_mask & (1ULL << s))) {
				p->used_mask |= 1ULL << s;
				*out_page = (uint32_t)i; *out_sub = (uint8_t)s;
				return true;
			}
		}
	}
	mc->room[lvl] = mc->npages;
	uint32_t buf = 0, slot = 0;
	if (!plat_gpu_res_alloc_slot(res, &buf, &slot)) return false;
	int pi = mc->unused;
	while (pi < mc->npages && mc->pages[pi].used_mask != 0ULL) pi++;
	if (pi == mc->npages) {
		if (mc->npages >= mc->page_cap) {
			int nc = mc->page_cap < 64 ? 64 : mc->page_cap * 2;
			MipPage *np = (MipPage *)pc_alloc((size_t)nc * sizeof(MipPage), MEM_CACHE);
			if (mc->npages > 0) memcpy(np, mc->pages, (size_t)mc->npages * sizeof(MipPage));
			pc_free(mc->pages); mc->pages = np; mc->page_cap = nc;
		}
		mc->npages++;
	}
	mc->unused = pi + 1;
	mc->room[lvl] = imin(mc->room[lvl], pi);
	mc->pages[pi] = (MipPage){ buf, slot, 1ULL, lvl };
	*out_page = (uint32_t)pi; *out_sub = 0;
	return true;
}

/* A tile still to be computed is drawn from its small copy, every 4th pixel of it; its mip is then marked, and made
 * again from the real pixels when they are there. */
#define MIP_ROUGH (1ULL << 63)
#define MIP_SMALL (1ULL << 62) /* from the small copy too, which is the tile's own by now */
static uint64_t mip_seq(const Tile *t, bool rough) { return !rough ? t->seq : t->seq | (t->mini && t->mini_real ? MIP_SMALL : MIP_ROUGH); }
static bool mini_is_average(const Tile *t) { return t->mini && t->mini_real && t->mini_how == MINI_AVERAGE; } /* of the tile's own pixels */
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

/* A tile's pixels averaged: at 1/8 by way of the 1/4 copy, so the result is the same when that is already there. */
static void downsample(const uint8_t *px, uint8_t *dst, int level) {
	uint8_t quarter[MINI * MINI * 4];
	if (level < 3) { tile_downsample_rgba8(px, dst, level); return; }
	tile_downsample_rgba8(px, quarter, 2);
	downsample_mini(quarter, dst, level);
}

typedef struct { Tile *t; uint32_t page_idx; uint8_t level, sub, ok; bool rough; } MipTask;
typedef struct { MipTask *tasks; uint8_t *buf; int nb; } MipDownCtx;

/* The copy just drawn may be rough: say so. */
static void want_real(Tile *t) { if (!t->mini_real) defer_refine(t); }

static void mip_down_worker(void *ctx, int i) {
	MipDownCtx *j = (MipDownCtx *)ctx;
	MipTask *tk = &j->tasks[i];
	bool pinned = false;
	if (tk->level >= 2 && !tk->rough && mini_is_average(tk->t)) { /* it is the same average, without unpacking the tile */
		downsample_mini(tk->t->mini, j->buf + (size_t)i * j->nb, tk->level); tk->ok = tk->t->failed ? 0 : 1; return;
	}
	if (tk->rough) { downsample_mini(tile_mini(tk->t), j->buf + (size_t)i * j->nb, tk->level); want_real(tk->t); tk->ok = 1; return; }
	const uint8_t *px = tile_peek_ro(tk->t, &pinned);
	tk->ok = tk->t->failed ? 0 : 1; /* a failed spill read gives a placeholder, not pixels */
	if (tk->ok) downsample(px, j->buf + (size_t)i * j->nb, tk->level);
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

typedef struct { const Document *d; const uint64_t *mask; const uint32_t *dirty; int ndirty, tw, from, step; uint32_t pool; } WarmJob;

/* The small copies of one mask or effect that the pass will read, which the planning would make one by one. */
static void warm_minis(const WarmJob *j, const Layer *l, uint64_t bits, const Surface *s) {
	if (s->count == 0 || !s->may_defer) return;
	for (int k = 0; k < j->ndirty; k++) {
		if (!(bits >> (k & 63) & 1)) continue;
		int tx = (int)(j->dirty[k] % (uint32_t)j->tw) - (l->ox >> 8), ty = (int)(j->dirty[k] / (uint32_t)j->tw) - (l->oy >> 8);
		for (int q = 0; q < 4; q++) { /* up to four of its tiles in one of the canvas */
			if (((q & 1) && !(l->ox & 255)) || ((q >> 1) && !(l->oy & 255))) continue;
			Tile *t = surface_tile_get(s, tx - (q & 1), ty - (q >> 1));
			if (t && !t->mini && mip_from_mini(t, 2)) tile_mini(t);
		}
	}
}

/* What the collecting loop and the upload would otherwise do one tile at a time on the UI thread:
 * the tile's statistics. */
static void warm_layer(const WarmJob *j, int li) {
	const Layer *l = j->d->layers[j->from + li];
	const Surface *s = &l->pixels;
	if (j->step >= MINI_STEP && l->visible && l->opacity > 0.0f && !(j->mask && j->mask[j->from + li] == 0ULL)) {
		uint64_t bits = j->mask ? j->mask[j->from + li] : ~0ULL;
		if (l->has_mask && l->mask_enabled) warm_minis(j, l, bits, &l->mask);
		const FxStack *st = l->fx && l->fx->on ? l->fx_stack : NULL;
		for (int k = 0; st && k < st->next + st->nover; k++) warm_minis(j, l, bits, k < st->next ? &st->ext[k].pixels : &st->over[k - st->next].pixels);
	}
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

typedef struct {
	GpuMipCache *mc; PlatGpuRes *res; uint64_t gen; uint8_t lvl;
	MipTask *tasks, *stack; int nt, cap, max;
} MipCollect;

/* One tile's mip: kept, or a place reserved and a task to make it. False: there is no more room. */
static bool collect_mip(MipCollect *c, const Surface *s, Tile *t, bool drawn_elsewhere) {
	GpuMipCache *mc = c->mc; uint8_t lvl = c->lvl; uint64_t cur_gen = c->gen;
	if (c->nt >= c->max) return false;
	if ((mc->count + mc->tombs) * 4u >= MIP_HASH_CAP * 3u) mip_evict_old(mc, c->res, cur_gen);
	if ((mc->count + 1u) * 4u >= MIP_HASH_CAP * 3u) return false;
	uint32_t h = mip_hash(t, lvl), ins = MIP_HASH_CAP; MipEntry *hit = NULL;
	for (uint32_t p = 0; p < MIP_HASH_CAP; p++) {
		MipEntry *e = &mc->ht[h];
		if (e->used == 0) { if (ins == MIP_HASH_CAP) ins = h; break; }
		if (e->used == 2 && ins == MIP_HASH_CAP) ins = h;
		if (e->used == 1 && e->t == t && e->level == lvl) { hit = e; break; }
		h = (h + 1u) & (MIP_HASH_CAP - 1u);
	}
	if (drawn_elsewhere && tile_is_deferred(t) && !tile_recipe_is_cheap(t)) return true;
	bool rough = mip_from_mini(t, lvl); uint64_t seq = mip_seq(t, rough);
	if (hit && hit->seq == seq) { hit->last_gen = cur_gen; return true; }
	if (t->is_uniform) return true;
	if (t->data) { TileMeta tm; tile_meta_get(s, t, &tm); if (tm.uniform) return true; }
	if (c->nt >= c->cap) {
		int ncap = imin(c->cap * 2, c->max);
		MipTask *ntasks = (MipTask *)pc_alloc((size_t)ncap * sizeof(MipTask), MEM_SCRATCH);
		memcpy(ntasks, c->tasks, (size_t)c->nt * sizeof(MipTask));
		if (c->tasks != c->stack) pc_free(c->tasks);
		c->tasks = ntasks; c->cap = ncap;
	}
	if (hit) {
		MipTask *tk = &c->tasks[c->nt++]; tk->t = t; tk->page_idx = hit->page_idx; tk->sub = hit->sub; tk->level = lvl; tk->rough = rough;
		hit->seq = seq; hit->last_gen = cur_gen;
	} else {
		if (ins == MIP_HASH_CAP) return true;
		uint32_t pi = 0; uint8_t sub = 0;
		if (!mip_alloc_sub(mc, c->res, lvl, &pi, &sub)) { mip_evict_old(mc, c->res, cur_gen); return true; } /* may move the entries: gpu_mip_ensure makes it */
		if (mc->ht[ins].used == 2) mc->tombs--;
		mc->ht[ins] = (MipEntry){ t, seq, cur_gen, pi, lvl, sub, 1 };
		mc->count++;
		MipTask *tk = &c->tasks[c->nt++]; tk->t = t; tk->page_idx = pi; tk->sub = sub; tk->level = lvl; tk->rough = rough;
	}
	return true;
}

/* R5: collect missing (tile, level) mips for the dirty tiles, build them in parallel and upload
 * them in one batch before planning. Each entry is reserved here with tile->seq so planning hits it. */
void gpu_mip_prepare(GpuMipCache *mc, PlatGpuRes *res, uint32_t pool_id, uint64_t cur_gen,
                     const Document *d, const uint64_t *layer_mask, const uint32_t *dirty_tiles, int ndirty, int tw, int th, int step, int from) {
	if (d && dirty_tiles && (ndirty >= 8 || step >= MINI_STEP) && step > 1) {
		WarmJob w = { d, ndirty <= 64 ? layer_mask : NULL, dirty_tiles, ndirty, tw, imax(from, 0), step, pool_id };
		par_for((d->nlayers - w.from + WARM_GROUP - 1) / WARM_GROUP, warm_group, &w);
	}
	if (!mc || !res || !d || !dirty_tiles || ndirty <= 0 || step <= 1 || !CPHOTO_SW(CPHOTO_GPU_LAYER_MIPS)) return;
	if (from < 0) from = 0;
	uint8_t lvl = step >= 8 ? 3 : step >= 4 ? 2 : 1;
	int dim = TILE_SIZE >> lvl, nb = dim * dim * 4;
	int max_tasks = (d->nlayers - from) * imin(ndirty, 16); if (max_tasks <= 0) return;
	MipTask stack_tasks[256];
	MipCollect mk = { mc, res, cur_gen, lvl, stack_tasks, stack_tasks, 0, 256, max_tasks };
	for (int i = from; i < d->nlayers && mk.nt < max_tasks; i++) {
		uint64_t lm = layer_mask ? layer_mask[i] : ~0ULL;
		if (lm == 0ULL) continue;
		const Layer *l = d->layers[i];
		if (!l->visible || l->kind == LAYER_GROUP || l->kind == LAYER_ADJUSTMENT) continue;
		const Surface *s = &l->pixels;
		if (s->fmt.mode != MODE_RGB || s->fmt.sample != SAMPLE_U8 || !s->fmt.alpha || l->opacity <= 0.0f) continue;
		if (((l->ox | l->oy) & 255) != 0 && s->def[3] > 0.0f) continue; /* drawn from tiles put together for it */
		layer_ensure_loaded(l);
		LayerRecipe *rec = lvl >= 2 && s->may_defer ? layer_recipe_hold(l) : NULL; /* only asked whether: it draws what waits */
		layer_recipe_release(rec);
		uint64_t bits = ndirty <= 64 ? (lm & (ndirty == 64 ? ~0ULL : ((1ULL << ndirty) - 1ULL))) : 0ULL;
		for (int k = 0; (ndirty <= 64 ? (bits != 0ULL) : (k < ndirty)) && mk.nt < max_tasks; ) {
			if (ndirty <= 64) { k = mip_ctz64(bits); bits &= bits - 1ULL; }
			uint32_t tidx = dirty_tiles[k];
			if (ndirty > 64) k++;
			if ((int)(tidx / (uint32_t)tw) >= th) continue;
			int tx = (int)(tidx % (uint32_t)tw) - (l->ox >> 8), ty = (int)(tidx / (uint32_t)tw) - (l->oy >> 8);
			int mx = (l->ox & 255) != 0, my = (l->oy & 255) != 0; /* a shifted layer has up to four tiles in one of the canvas */
			for (int q = 0; q < 4; q++) {
				if (((q & 1) && !mx) || ((q >> 1) && !my)) continue;
				Tile *t = surface_tile_get(s, tx - (q & 1), ty - (q >> 1));
				if (t && !collect_mip(&mk, s, t, rec != NULL)) goto collect_done;
			}
		}
	}
collect_done:;
	MipTask *tasks = mk.tasks; int nt = mk.nt;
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
	if (rough || (lvl >= 2 && mini_is_average(t))) { downsample_mini(tile_mini(t), mc->scratch, lvl); if (rough) want_real(t); }
	else { downsample(tile_pin(t), mc->scratch, lvl); tile_unpin(t); }
	plat_gpu_res_upload_subtile(res, pg->buf, pg->slot, (uint32_t)sub * nb, nb, mc->scratch);
}

bool gpu_mip_ensure(GpuMipCache *mc, PlatGpuRes *res, uint64_t cur_gen,
                    const Surface *s, int tx, int ty, int step, GpuResEntry *out_e) {
	if (!mc || !res || !s || step <= 1 || !CPHOTO_SW(CPHOTO_GPU_LAYER_MIPS)) return false;
	if (s->fmt.mode != MODE_RGB || s->fmt.sample != SAMPLE_U8 || !s->fmt.alpha) return false;
	Tile *t = surface_tile_get(s, tx, ty);
	if (!t) return false;
	/* Always this level, also when the tile itself or a finer level is on the card: single pixels of those look different,
	 * and the picture would depend on what had been looked at or moved before. */
	uint8_t lvl = step >= 8 ? 3 : step >= 4 ? 2 : 1;
	bool rough = mip_from_mini(t, lvl);
	uint32_t h = mip_hash(t, lvl); uint64_t seq = mip_seq(t, rough);
	for (uint32_t p = 0; p < MIP_HASH_CAP && mc->ht[h].used != 0; p++, h = (h + 1u) & (MIP_HASH_CAP - 1u)) {
		MipEntry *e = &mc->ht[h];
		if (e->used != 1 || e->t != t || e->level != lvl) continue;
		MipPage *pg = &mc->pages[e->page_idx];
		if (e->seq != t->seq && e->seq != seq) { mip_make(mc, res, t, pg, e->sub, lvl, rough); e->seq = seq; }
		e->last_gen = cur_gen;
		out_e->op = GPU_OP_RASTER; out_e->buf = pg->buf; out_e->slot = pg->slot;
		out_e->pad[0] = ((uint32_t)e->sub << 8) | lvl;
		return true;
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
	h = mip_hash(t, lvl);
	while (mc->ht[h].used == 1) h = (h + 1u) & (MIP_HASH_CAP - 1u);
	if (mc->ht[h].used == 2) mc->tombs--;
	mc->ht[h] = (MipEntry){ t, seq, cur_gen, pi, lvl, sub, 1 };
	mc->count++;
	out_e->op = GPU_OP_RASTER; out_e->buf = pg->buf; out_e->slot = pg->slot;
	out_e->pad[0] = ((uint32_t)sub << 8) | lvl;
	return true;
}

/* ---- gradient and pattern fill layers ---- */

/* They have no tiles: a place is found by the layer and the canvas tile, and holds what the fill looked like (seq). */
static const Tile *fill_key(const Layer *l, int tx, int ty) {
	return (const Tile *)(uintptr_t)((1ULL << 63) | (l->id << 28) | (uint64_t)(ty & 0x3FFF) << 14 | (uint64_t)(tx & 0x3FFF));
}

static uint64_t look_bytes(uint64_t h, const void *p, size_t n) {
	for (const uint8_t *b = p; n--; b++) h = (h ^ *b) * 0x100000001b3ULL;
	return h;
}

static uint64_t fill_look(const Layer *l, const Document *d) {
	struct { int32_t kind, w, h, ox, oy, pat; float scale, angle, fg[4], bg[4], inv[9]; } k = { l->fill_kind, d->w, d->h, 0, 0, l->fill_pat_kind, l->fill_pat_scale, l->fill_pat_angle };
	if (layer_fill_content_linked(l)) { k.ox = l->ox; k.oy = l->oy; }
	memcpy(k.fg, l->fill_pat_fg, sizeof k.fg); memcpy(k.bg, l->fill_pat_bg, sizeof k.bg); memcpy(k.inv, l->fill_inv, sizeof k.inv);
	uint64_t h = look_bytes(0xCBF29CE484222325ULL, &k, sizeof k);
	if (l->fill_kind == FILL_GRADIENT) h = look_bytes(h, &l->fill_grad, sizeof l->fill_grad);
	return h | 1ULL;
}

static uint8_t fill_level(int step) { return step >= 8 ? 3 : step >= 4 ? 2 : step >= 2 ? 1 : 0; }

/* The place of key at this level, new or known; NULL: no room. *make: its pixels are not there yet. */
static MipEntry *fill_place(GpuMipCache *mc, PlatGpuRes *res, uint64_t gen, const Tile *key, uint64_t seq, uint8_t lvl, bool *make) {
	for (int tries = 0; tries < 2; tries++) {
		uint32_t h = mip_hash(key, lvl), ins = MIP_HASH_CAP;
		for (uint32_t p = 0; p < MIP_HASH_CAP; p++, h = (h + 1u) & (MIP_HASH_CAP - 1u)) {
			MipEntry *e = &mc->ht[h];
			if (e->used == 2 && ins == MIP_HASH_CAP) ins = h;
			if (e->used == 0) { if (ins == MIP_HASH_CAP) ins = h; break; }
			if (e->used != 1 || e->t != key || e->level != lvl) continue;
			*make = e->seq != seq;
			e->seq = seq; e->last_gen = gen;
			return e;
		}
		uint32_t pi = 0; uint8_t sub = 0;
		if ((mc->count + mc->tombs) * 4u < MIP_HASH_CAP * 3u && ins < MIP_HASH_CAP && mip_alloc_sub(mc, res, lvl, &pi, &sub)) {
			if (mc->ht[ins].used == 2) mc->tombs--;
			mc->ht[ins] = (MipEntry){ key, seq, gen, pi, lvl, sub, 1 };
			mc->count++;
			*make = true;
			return &mc->ht[ins];
		}
		mip_evict_old(mc, res, gen);
	}
	return NULL;
}

/* Every pixel the canvas reads at this level, the first of each block, as the processor draws a fill layer. */
static void fill_pixels(const Layer *l, const Document *d, int tx, int ty, uint8_t lvl, uint8_t *out) {
	int dim = TILE_SIZE >> lvl;
	size_t n = (size_t)dim * (size_t)dim * 4u;
	float *f = pc_alloc(n * sizeof *f, MEM_SCRATCH);
	compose_fill_layer_step(l, d, tx * TILE_SIZE, ty * TILE_SIZE, dim, dim, 1 << lvl, f);
	for (size_t i = 0; i < n; i++) out[i] = (uint8_t)iclamp((int)(fclamp(f[i], 0.0f, 1.0f) * 255.0f + 0.5f), 0, 255);
	pc_free(f);
}

typedef struct { const Layer *l; int tx, ty; uint32_t buf, slot, sub; } FillTask;
typedef struct { const Document *d; const FillTask *v; uint8_t *px; size_t nb; uint8_t lvl; } FillJob;
static void fill_one(void *vp, int i) {
	const FillJob *j = vp;
	fill_pixels(j->v[i].l, j->d, j->v[i].tx, j->v[i].ty, j->lvl, j->px + (size_t)i * j->nb);
}

enum { FILL_BATCH = 64 };
static void fill_flush(PlatGpuRes *res, FillJob *j, int *n) {
	if (!*n) return;
	par_for(*n, fill_one, j);
	plat_gpu_res_upload_begin(res);
	for (int i = 0; i < *n; i++) plat_gpu_res_upload_subtile(res, j->v[i].buf, j->v[i].slot, j->v[i].sub * (uint32_t)j->nb, (uint32_t)j->nb, j->px + (size_t)i * j->nb);
	plat_gpu_res_upload_end(res);
	*n = 0;
}

/* All that these canvas tiles need, on every core: one by one, on the thread that draws, it was most of a picture's time. */
void gpu_mip_fills(GpuMipCache *mc, PlatGpuRes *res, uint64_t gen, const Document *d, const uint64_t *layer_mask,
                   const uint32_t *dirty, int ndirty, int tw, int step, int from) {
	FillTask v[FILL_BATCH];
	uint8_t lvl = fill_level(step);
	size_t nb = ((size_t)TILE_SIZE >> lvl) * ((size_t)TILE_SIZE >> lvl) * 4u;
	FillJob j = { d, v, NULL, nb, lvl };
	int n = 0;
	for (int i = imax(from, 0); i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		uint64_t lm = layer_mask && ndirty <= 64 ? layer_mask[i] : ~0ULL;
		if (l->kind != LAYER_FILL || l->fill_kind == FILL_SOLID || !l->visible || l->opacity <= 0.0f || lm == 0ULL) continue;
		uint64_t look = fill_look(l, d);
		for (int k = 0; k < ndirty; k++) {
			if (ndirty <= 64 && !(lm >> k & 1ULL)) continue;
			int tx = (int)(dirty[k] % (uint32_t)tw), ty = (int)(dirty[k] / (uint32_t)tw);
			bool make = false;
			MipEntry *e = fill_place(mc, res, gen, fill_key(l, tx, ty), look, lvl, &make);
			if (!e || !make) continue;
			if (!j.px) j.px = pc_alloc(nb * FILL_BATCH, MEM_SCRATCH);
			v[n++] = (FillTask){ l, tx, ty, mc->pages[e->page_idx].buf, mc->pages[e->page_idx].slot, e->sub };
			if (n == FILL_BATCH) fill_flush(res, &j, &n);
		}
	}
	fill_flush(res, &j, &n);
	pc_free(j.px);
}

bool gpu_mip_fill_entry(GpuMipCache *mc, PlatGpuRes *res, uint64_t gen, const Document *d, const Layer *l, int tx, int ty, int step, GpuResEntry *out) {
	uint8_t lvl = fill_level(step);
	bool make = false;
	MipEntry *e = fill_place(mc, res, gen, fill_key(l, tx, ty), fill_look(l, d), lvl, &make);
	if (!e) return false;
	const MipPage *pg = &mc->pages[e->page_idx];
	if (make) {
		uint32_t nb = (uint32_t)(TILE_SIZE >> lvl) * (uint32_t)(TILE_SIZE >> lvl) * 4u;
		uint8_t *px = pc_alloc(nb, MEM_SCRATCH);
		fill_pixels(l, d, tx, ty, lvl, px);
		plat_gpu_res_upload_subtile(res, pg->buf, pg->slot, e->sub * nb, nb, px);
		pc_free(px);
	}
	out->op = GPU_OP_RASTER; out->buf = pg->buf; out->slot = pg->slot;
	out->pad[0] = ((uint32_t)e->sub << 8) | lvl;
	out->flags |= CG_FLAG_MIP;
	return true;
}

/* Z1: Route budget per level: raw_tiles >> (2 * level) when mip packing is enabled. */
static bool mip_layer_ok(const Layer *l) {
	if (!l || l->kind == LAYER_GROUP || l->kind == LAYER_ADJUSTMENT || !l->visible || l->opacity <= 0.0f) return false;
	const Surface *s = &l->pixels;
	if (s->fmt.mode != MODE_RGB || s->fmt.sample != SAMPLE_U8 || !s->fmt.alpha) return false;
	if (((l->ox & 255) != 0 || (l->oy & 255) != 0) && s->def[3] > 0.0f) return false; /* drawn from tiles put together for it */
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
