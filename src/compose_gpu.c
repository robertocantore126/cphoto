/* Resident-tile GPU compositor planner, residency tracker, and lowering (A3). */
#define PC_MEM_TAG MEM_CACHE
#include "compose.h"
#include "adjust.h"
#include "doc.h"
#include "raster.h"
#include "plat.h"
#include "spill.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CG_HASH_CAP 65536u
#define CG_LUT_SLOTS 1024u /* = RES_MAX_LUTS: the 7900-layer test document has 707 adjustment layers */
#define CG_LUT3D_SZ 33u
#define CG_FLAG_MASK 1u
#define CG_FLAG_CLIP 2u
#define CG_FLAG_PASS 4u
#define CG_FLAG_SOLID 8u  /* buf holds a packed RGBA colour, no tile is read */
#define CG_FLAG_PLANE 16u /* an effect plane: never becomes the clipping base */

typedef struct { const Tile *t; uint64_t seq; uint32_t tag, buf, slot; uint64_t last_gen; uint8_t used; } TileSlotEntry;
typedef struct { uint64_t layer_id, gen, sync_gen; uint32_t lut_idx; bool is_3d, used; } LutSlotEntry;
typedef struct { uint32_t buf, slot; } TempSlot;
typedef struct { uint64_t id; int pslot; } IdMapEntry;

struct CompGpu {
	PlatGpu *gpu; PlatGpuRes *res;
	uint64_t vram_bytes, gen;
	GpuRoute route;
	int prefix_end;
	TileSlotEntry *slots;
	uint32_t slot_cap, slot_count;
	LutSlotEntry luts[CG_LUT_SLOTS];
	uint8_t *need_base;
	int *kid_start, *kid_list, tree_cap;
	int *cpu_layers, ncpu_layers, cpu_layers_cap;
	uint64_t *layer_mask; int layer_mask_cap;
	int16_t *tile_bit; int tile_bit_cap;
	GpuResEntry *entries; int entries_cap;
	GpuResRange *ranges; int ranges_cap;
	TempSlot *temps; int temps_cap, ntemps;
	uint8_t *tile_scratch; float *fbuf_scratch;
	bool miss, cur_need_base;
};

static inline uint32_t ptr_hash(const void *p) {
	uint64_t x = (uint64_t)(uintptr_t)p;
	x ^= x >> 33; x *= 0xff51afd7ed558ccdULL; x ^= x >> 33; x *= 0xc4ceb9fe1a85ec53ULL;
	return (uint32_t)(x ^ (x >> 33));
}

static inline uint32_t tile_key_hash(const Tile *t, uint32_t tag) {
	uint64_t x = (uint64_t)(uintptr_t)t ^ ((uint64_t)tag * 0x9E3779B97F4A7C15ULL);
	x ^= x >> 33; x *= 0xff51afd7ed558ccdULL; x ^= x >> 33; x *= 0xc4ceb9fe1a85ec53ULL;
	return (uint32_t)(x ^ (x >> 33));
}

static void *grow_cache_buf(void *old_ptr, int *cap, int need, int min_cap, size_t elem_sz, int keep_n) {
	if (need <= *cap) return old_ptr;
	int nc = *cap < min_cap ? min_cap : *cap * 2;
	while (nc < need) nc *= 2;
	void *nb = pc_alloc((size_t)nc * elem_sz, MEM_CACHE);
	if (keep_n > 0 && old_ptr) memcpy(nb, old_ptr, (size_t)keep_n * elem_sz);
	pc_free(old_ptr);
	*cap = nc;
	return nb;
}

static void count_surface_tiles(const Surface *s, const Tile **seen, uint32_t cap, int *n_uniq) {
	if (!s || !s->slots) return;
	for (int i = 0; i < s->cap; i++) {
		const Tile *t = s->slots[i].t;
		if (!t) continue;
		uint32_t h = ptr_hash(t) & (cap - 1);
		while (seen[h] && seen[h] != t) h = (h + 1) & (cap - 1);
		if (!seen[h]) { seen[h] = t; (*n_uniq)++; }
	}
}

size_t compose_gpu_census(const Document *d, int *out_unique_tiles) {
	if (out_unique_tiles) *out_unique_tiles = 0;
	if (!d) return 0;
	uint32_t cap = 65536u;
	int total = 0;
	for (int i = 0; i < d->nlayers; i++)
		total += d->layers[i]->pixels.count + (d->layers[i]->has_mask ? d->layers[i]->mask.count : 0);
	while (cap < (uint32_t)total * 2u) cap *= 2u;
	const Tile **seen = (const Tile **)pc_calloc(cap, sizeof(Tile *), MEM_SCRATCH);
	int uniq = 0;
	for (int i = 0; i < d->nlayers; i++) {
		count_surface_tiles(&d->layers[i]->pixels, seen, cap, &uniq);
		if (d->layers[i]->has_mask) count_surface_tiles(&d->layers[i]->mask, seen, cap, &uniq);
	}
	pc_free((void *)seen);
	if (out_unique_tiles) *out_unique_tiles = uniq;
	return (size_t)uniq * (size_t)TILE_SIZE * (size_t)TILE_SIZE * 4u;
}

GpuRoute compose_gpu_choose_route(const Document *d, uint64_t vram_bytes, int *out_prefix_end) {
	if (out_prefix_end) *out_prefix_end = 0;
	if (!d || vram_bytes == 0) return GPU_ROUTE_CPU;
	uint64_t budget = (vram_bytes * 70ULL) / 100ULL, raw_tiles = 0;
	for (int i = 0; i < d->nlayers; i++)
		raw_tiles += (uint64_t)(d->layers[i]->pixels.count + (d->layers[i]->has_mask ? d->layers[i]->mask.count : 0));
	if (raw_tiles * (uint64_t)TILE_SIZE * TILE_SIZE * 4ULL <= budget) return GPU_ROUTE_FULL;
	int uniq = 0;
	if ((uint64_t)compose_gpu_census(d, &uniq) <= budget) return GPU_ROUTE_FULL;
	int prefix = 0;
	size_t acc = 0;
	for (int i = d->nlayers - 1; i >= 0; i--) {
		const Layer *l = d->layers[i];
		size_t lb = (size_t)(l->pixels.count + (l->has_mask ? l->mask.count : 0)) * (size_t)TILE_SIZE * TILE_SIZE * 4u;
		if ((uint64_t)(acc + lb) > budget / 2ULL) { prefix = i + 1; break; }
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

CompGpu *compose_gpu_create(PlatGpu *g) {
	if (!g) return NULL;
	PlatGpuRes *res = plat_gpu_res_create(g);
	if (!res) return NULL;
	CompGpu *cg = (CompGpu *)pc_calloc(1, sizeof *cg, MEM_CACHE);
	cg->gpu = g; cg->res = res;
	cg->vram_bytes = plat_gpu_vram_bytes(g);
	cg->slot_cap = CG_HASH_CAP;
	cg->slots = (TileSlotEntry *)pc_calloc(cg->slot_cap, sizeof(TileSlotEntry), MEM_CACHE);
	cg->tile_scratch = (uint8_t *)pc_alloc((size_t)TILE_SIZE * TILE_SIZE * 4u, MEM_CACHE);
	return cg;
}

void compose_gpu_destroy(CompGpu *cg) {
	if (!cg) return;
	if (cg->res) plat_gpu_res_destroy(cg->res);
	pc_free(cg->slots); pc_free(cg->need_base); pc_free(cg->kid_start); pc_free(cg->kid_list);
	pc_free(cg->cpu_layers); pc_free(cg->layer_mask); pc_free(cg->tile_bit);
	pc_free(cg->entries); pc_free(cg->ranges); pc_free(cg->temps);
	pc_free(cg->tile_scratch); pc_free(cg->fbuf_scratch);
	pc_free(cg);
}

GpuRoute compose_gpu_route(const CompGpu *cg) { return cg ? cg->route : GPU_ROUTE_CPU; }
void compose_gpu_set_vram_for_test(CompGpu *cg, uint64_t bytes) { if (cg) cg->vram_bytes = bytes; }

static uint32_t pack_rgb_f(const float c[3]) {
	return (uint32_t)iclamp((int)(c[0] * 255.0f + 0.5f), 0, 255) | ((uint32_t)iclamp((int)(c[1] * 255.0f + 0.5f), 0, 255) << 8) | ((uint32_t)iclamp((int)(c[2] * 255.0f + 0.5f), 0, 255) << 16);
}
static uint32_t pack_rgba_f(const float c[4]) { return pack_rgb_f(c) | ((uint32_t)iclamp((int)(c[3] * 255.0f + 0.5f), 0, 255) << 24); }
static float *ensure_fbuf_scratch(CompGpu *cg) {
	if (!cg->fbuf_scratch) cg->fbuf_scratch = (float *)pc_alloc((size_t)TILE_SIZE * TILE_SIZE * 4u * sizeof(float), MEM_CACHE);
	return cg->fbuf_scratch;
}

static bool evict_old_slots(CompGpu *cg, bool evict_all) {
	TileSlotEntry *fresh = (TileSlotEntry *)pc_calloc(cg->slot_cap, sizeof(TileSlotEntry), MEM_CACHE);
	uint64_t cutoff = cg->gen;
	if (!evict_all) {
		uint64_t min_gen = cg->gen;
		for (uint32_t i = 0; i < cg->slot_cap; i++)
			if (cg->slots[i].used && cg->slots[i].last_gen < min_gen) min_gen = cg->slots[i].last_gen;
		if (min_gen < cg->gen) { cutoff = min_gen + (cg->gen - min_gen) / 2ULL; if (cutoff >= cg->gen) cutoff = cg->gen - 1ULL; }
	}
	uint32_t kept = 0, freed = 0, target = evict_all ? cg->slot_count : (cg->slot_count / 4u < 256u ? 256u : cg->slot_count / 4u);
	for (uint32_t i = 0; i < cg->slot_cap; i++) {
		TileSlotEntry *e = &cg->slots[i];
		if (!e->used) continue;
		if (evict_all || (e->last_gen <= cutoff && e->last_gen < cg->gen)) { plat_gpu_res_free_slot(cg->res, e->buf, e->slot); freed++; }
		else {
			uint32_t h = tile_key_hash(e->t, e->tag) & (cg->slot_cap - 1);
			while (fresh[h].used) h = (h + 1) & (cg->slot_cap - 1);
			fresh[h] = *e; kept++;
		}
	}
	if (!evict_all && freed < target) {
		for (uint32_t i = 0; i < cg->slot_cap && freed < target; i++)
			if (fresh[i].used && fresh[i].last_gen < cg->gen) { plat_gpu_res_free_slot(cg->res, fresh[i].buf, fresh[i].slot); fresh[i].used = 0; freed++; kept--; }
		if (freed > 0) {
			TileSlotEntry *re = (TileSlotEntry *)pc_calloc(cg->slot_cap, sizeof(TileSlotEntry), MEM_CACHE);
			for (uint32_t i = 0; i < cg->slot_cap; i++) if (fresh[i].used) {
				uint32_t h = tile_key_hash(fresh[i].t, fresh[i].tag) & (cg->slot_cap - 1);
				while (re[h].used) h = (h + 1) & (cg->slot_cap - 1);
				re[h] = fresh[i];
			}
			pc_free(fresh); fresh = re;
		}
	}
	pc_free(cg->slots);
	cg->slots = fresh; cg->slot_count = kept;
	return freed > 0;
}

static void compose_gpu_reset_doc(CompGpu *cg) { if (!cg) return; cg->gen++; evict_old_slots(cg, true); memset(cg->luts, 0, sizeof cg->luts); }

static void pack_surface_rect_fallback(CompGpu *cg, const Surface *s, Rect lr, bool is_mask, const float *solid_rgb) {
	size_t np = (size_t)TILE_SIZE * TILE_SIZE;
	float *fbuf = ensure_fbuf_scratch(cg);
	uint8_t *rgba8 = cg->tile_scratch;
	if (solid_rgb || is_mask) {
		uint32_t rgb = solid_rgb ? pack_rgb_f(solid_rgb) : 0u;
		uint32_t *dst = (uint32_t *)rgba8;
		surface_read_mask_region(s, lr, fbuf);
		for (size_t i = 0; i < np; i++) dst[i] = rgb | ((uint32_t)iclamp((int)(fbuf[i] * 255.0f + 0.5f), 0, 255) << 24);
	} else {
		surface_read_rgba_region(s, lr, fbuf);
		for (size_t i = 0; i < np * 4u; i++) rgba8[i] = (uint8_t)iclamp((int)(fbuf[i] * 255.0f + 0.5f), 0, 255);
	}
}

static void upload_tile_fast(CompGpu *cg, const Surface *s, Tile *t, int tx, int ty,
                             bool is_mask, const float *solid_rgb, uint32_t buf, uint32_t slot) {
	size_t np = (size_t)TILE_SIZE * TILE_SIZE;
	if (!is_mask && !solid_rgb && s->fmt.mode == MODE_RGB && s->fmt.sample == SAMPLE_U8 && s->fmt.alpha) {
		plat_gpu_res_upload_tile(cg->res, buf, slot, tile_pin(t)); tile_unpin(t); return;
	}
	if ((is_mask || solid_rgb) && s->fmt.mode == MODE_GRAYSCALE && s->fmt.sample == SAMPLE_U8 && !s->fmt.alpha) {
		uint32_t rgb = solid_rgb ? pack_rgb_f(solid_rgb) : 0u, *dst = (uint32_t *)cg->tile_scratch;
		const uint8_t *g = tile_pin(t);
		for (size_t i = 0; i < np; i++) dst[i] = rgb | ((uint32_t)g[i] << 24);
		tile_unpin(t); plat_gpu_res_upload_tile(cg->res, buf, slot, cg->tile_scratch); return;
	}
	pack_surface_rect_fallback(cg, s, tile_rect(tx, ty), is_mask, solid_rgb);
	plat_gpu_res_upload_tile(cg->res, buf, slot, cg->tile_scratch);
}

static bool ensure_tile_resident(CompGpu *cg, const Surface *s, int tx, int ty, bool is_mask,
                                 const float *solid_rgb, uint32_t *out_buf, uint32_t *out_slot) {
	Tile *t = surface_tile_get(s, tx, ty);
	if (!t) return false;
	uint64_t seq = t->seq;
	uint32_t tag = is_mask ? 1u : (solid_rgb ? (0x80000000u | pack_rgb_f(solid_rgb)) : 0u);
	if (cg->slot_count * 4u >= cg->slot_cap * 3u) evict_old_slots(cg, false);
	uint32_t h = tile_key_hash(t, tag) & (cg->slot_cap - 1);
	for (uint32_t probe = 0; probe < cg->slot_cap; probe++) {
		if (!cg->slots[h].used) break;
		if (cg->slots[h].t == t && cg->slots[h].tag == tag) {
			if (cg->slots[h].seq != seq) { upload_tile_fast(cg, s, t, tx, ty, is_mask, solid_rgb, cg->slots[h].buf, cg->slots[h].slot); cg->slots[h].seq = seq; }
			cg->slots[h].last_gen = cg->gen;
			*out_buf = cg->slots[h].buf; *out_slot = cg->slots[h].slot;
			return true;
		}
		h = (h + 1) & (cg->slot_cap - 1);
	}
	if (cg->slot_count >= cg->slot_cap - 1u) { cg->miss = true; return false; }
	uint32_t buf = 0, slot = 0;
	if (!plat_gpu_res_alloc_slot(cg->res, &buf, &slot)) {
		if (!evict_old_slots(cg, false) || !plat_gpu_res_alloc_slot(cg->res, &buf, &slot)) { cg->miss = true; return false; }
		h = tile_key_hash(t, tag) & (cg->slot_cap - 1);
		while (cg->slots[h].used) h = (h + 1) & (cg->slot_cap - 1);
	}
	upload_tile_fast(cg, s, t, tx, ty, is_mask, solid_rgb, buf, slot);
	cg->slots[h] = (TileSlotEntry){ t, seq, tag, buf, slot, cg->gen, 1 };
	cg->slot_count++;
	*out_buf = buf; *out_slot = slot;
	return true;
}

static bool alloc_temp_slot(CompGpu *cg, uint32_t *out_buf, uint32_t *out_slot) {
	cg->temps = (TempSlot *)grow_cache_buf(cg->temps, &cg->temps_cap, cg->ntemps + 1, 64, sizeof(TempSlot), cg->ntemps);
	uint32_t buf = 0, slot = 0;
	if (!plat_gpu_res_alloc_slot(cg->res, &buf, &slot)) {
		if (!evict_old_slots(cg, false) || !plat_gpu_res_alloc_slot(cg->res, &buf, &slot)) return false;
	}
	cg->temps[cg->ntemps++] = (TempSlot){ buf, slot };
	*out_buf = buf; *out_slot = slot;
	return true;
}

static void read_shifted_tile(CompGpu *cg, const Surface *s, Rect lr, bool is_mask, const float *solid_rgb) {
	size_t np = (size_t)TILE_SIZE * TILE_SIZE;
	uint8_t *rgba8 = cg->tile_scratch;
	bool rgba_u8 = !is_mask && !solid_rgb && s->fmt.mode == MODE_RGB && s->fmt.sample == SAMPLE_U8 && s->fmt.alpha;
	bool gray_u8 = (is_mask || solid_rgb) && s->fmt.mode == MODE_GRAYSCALE && s->fmt.sample == SAMPLE_U8 && !s->fmt.alpha;
	if (!rgba_u8 && !gray_u8) { pack_surface_rect_fallback(cg, s, lr, is_mask, solid_rgb); return; }
	uint32_t rgb = solid_rgb ? pack_rgb_f(solid_rgb) : 0u;
	uint32_t def_px = rgba_u8 ? pack_rgba_f(s->def) : (rgb | ((uint32_t)iclamp((int)(s->def[0] * 255.0f + 0.5f), 0, 255) << 24));
	uint32_t *dst = (uint32_t *)rgba8;
	if (def_px == 0u) memset(dst, 0, np * 4u);
	else for (size_t i = 0; i < np; i++) dst[i] = def_px;
	int tx0 = floor_div(lr.x0, TILE_SIZE), ty0 = floor_div(lr.y0, TILE_SIZE);
	int tx1 = floor_div(lr.x1 - 1, TILE_SIZE), ty1 = floor_div(lr.y1 - 1, TILE_SIZE);
	for (int sty = ty0; sty <= ty1; sty++) for (int stx = tx0; stx <= tx1; stx++) {
		Tile *t = surface_tile_get(s, stx, sty);
		if (!t) continue;
		Rect ov = rect_isect(lr, tile_rect(stx, sty)); int w = rect_w(ov);
		const uint8_t *src = tile_pin(t);
		for (int y = ov.y0; y < ov.y1; y++) {
			int sy = y - sty * TILE_SIZE, sx = ov.x0 - stx * TILE_SIZE, dy = y - lr.y0, dx = ov.x0 - lr.x0;
			if (rgba_u8) memcpy(rgba8 + ((size_t)dy * TILE_SIZE + dx) * 4u, src + ((size_t)sy * TILE_SIZE + sx) * 4u, (size_t)w * 4u);
			else { const uint8_t *sr = src + (size_t)sy * TILE_SIZE + sx; uint32_t *dr = dst + (size_t)dy * TILE_SIZE + dx; for (int x = 0; x < w; x++) dr[x] = rgb | ((uint32_t)sr[x] << 24); }
		}
		tile_unpin(t);
	}
}

static bool ensure_surface_tile_off(CompGpu *cg, const Surface *s, int tx, int ty, int ox, int oy,
                                    bool is_mask, const float *solid_rgb, uint32_t *out_buf, uint32_t *out_slot) {
	if ((ox & 255) == 0 && (oy & 255) == 0)
		return ensure_tile_resident(cg, s, tx - (ox >> 8), ty - (oy >> 8), is_mask, solid_rgb, out_buf, out_slot);
	Rect lr = rect_make(tx * TILE_SIZE - ox, ty * TILE_SIZE - oy, (tx + 1) * TILE_SIZE - ox, (ty + 1) * TILE_SIZE - oy);
	if (!surface_has_tiles_in(s, lr)) return false;
	uint32_t buf = 0, slot = 0;
	if (!alloc_temp_slot(cg, &buf, &slot)) { cg->miss = true; return false; }
	read_shifted_tile(cg, s, lr, is_mask, solid_rgb);
	plat_gpu_res_upload_tile(cg->res, buf, slot, cg->tile_scratch);
	*out_buf = buf; *out_slot = slot;
	return true;
}

static bool adjust_uses_3d(AdjustKind k) {
	return k == ADJ_HUE_SATURATION || k == ADJ_VIBRANCE || k == ADJ_COLOR_BALANCE ||
		k == ADJ_BLACK_WHITE || k == ADJ_PHOTO_FILTER || k == ADJ_CHANNEL_MIXER ||
		k == ADJ_COLOR_LOOKUP || k == ADJ_GRADIENT_MAP || k == ADJ_SELECTIVE_COLOR || k == ADJ_DESATURATE;
}

static uint32_t ensure_adjust_lut(CompGpu *cg, const Layer *l, bool *out_3d) {
	bool is_3d = adjust_uses_3d(l->adjust.kind);
	*out_3d = is_3d;
	uint32_t h = (uint32_t)((l->id * 0x9E3779B97F4A7C15ull) >> 40) & (CG_LUT_SLOTS - 1);
	for (uint32_t k = 0; k < CG_LUT_SLOTS; k++) {
		LutSlotEntry *e = &cg->luts[(h + k) & (CG_LUT_SLOTS - 1)];
		if (e->used && e->layer_id == l->id && e->gen == l->gen && e->is_3d == is_3d) { e->sync_gen = cg->gen; return e->lut_idx; }
	}
	uint32_t idx = UINT32_MAX;
	for (uint32_t k = 0; k < CG_LUT_SLOTS && idx == UINT32_MAX; k++) {
		uint32_t i = (h + k) & (CG_LUT_SLOTS - 1);
		if (!cg->luts[i].used || cg->luts[i].sync_gen != cg->gen) idx = i;
	}
	if (idx == UINT32_MAX) { cg->miss = true; return 0; }
	cg->luts[idx] = (LutSlotEntry){ l->id, l->gen, cg->gen, idx, is_3d, true };
	if (is_3d) {
		const int N = (int)CG_LUT3D_SZ, total = N * N * N;
		const float inv = 1.0f / (float)(N - 1);
		float *fpx = (float *)pc_alloc((size_t)total * 4u * sizeof(float), MEM_SCRATCH);
		uint8_t *cube = (uint8_t *)pc_alloc((size_t)total * 4u, MEM_SCRATCH);
		for (int b = 0, o = 0; b < N; b++) for (int g = 0; g < N; g++) for (int r = 0; r < N; r++, o += 4)
			{ fpx[o] = r * inv; fpx[o + 1] = g * inv; fpx[o + 2] = b * inv; fpx[o + 3] = 1.0f; }
		Adjust adj = l->adjust; adj.grad_dither = false;
		adjust_apply(fpx, total, &adj, 1.0f, NULL, 8);
		for (int i = 0; i < total; i++) {
			size_t o = (size_t)i * 4u;
			cube[o] = (uint8_t)iclamp((int)(fpx[o] * 255.0f + 0.5f), 0, 255); cube[o + 1] = (uint8_t)iclamp((int)(fpx[o + 1] * 255.0f + 0.5f), 0, 255);
			cube[o + 2] = (uint8_t)iclamp((int)(fpx[o + 2] * 255.0f + 0.5f), 0, 255); cube[o + 3] = 255;
		}
		plat_gpu_res_upload_lut3d(cg->res, idx, cube);
		pc_free(cube); pc_free(fpx);
	} else {
		float fpx[256 * 4]; uint8_t lut[256 * 3];
		for (int i = 0; i < 256; i++) { fpx[i * 4] = fpx[i * 4 + 1] = fpx[i * 4 + 2] = i / 255.0f; fpx[i * 4 + 3] = 1.0f; }
		adjust_apply(fpx, 256, &l->adjust, 1.0f, NULL, 8);
		for (int i = 0; i < 256; i++) for (int c = 0; c < 3; c++) lut[i * 3 + c] = (uint8_t)iclamp((int)(fpx[i * 4 + c] * 255.0f + 0.5f), 0, 255);
		plat_gpu_res_upload_lut1d(cg->res, idx, lut);
	}
	return idx;
}

static void push_entry(CompGpu *cg, int *nentries, const GpuResEntry *e) {
	cg->entries = (GpuResEntry *)grow_cache_buf(cg->entries, &cg->entries_cap, *nentries + 1, 4096, sizeof(GpuResEntry), *nentries);
	cg->entries[(*nentries)++] = *e;
}

static void append_fx_planes(CompGpu *cg, const FxPlane *planes, int nplanes, float layer_op, int ox, int oy,
                             uint32_t flags, uint32_t mbuf, uint32_t mslot, int tx, int ty, int *nentries, bool shades_only) {
	for (int k = 0; k < nplanes; k++) {
		const FxPlane *p = &planes[k];
		if (shades_only && !p->shades_composite) continue;
		float op = fclamp(p->opacity * layer_op, 0.0f, 1.0f);
		if (op <= 0.0f || p->no_pixels) continue;
		uint32_t buf = 0, slot = 0;
		if (!ensure_surface_tile_off(cg, &p->pixels, tx, ty, ox, oy, false, p->is_solid ? p->solid_rgb : NULL, &buf, &slot)) {
			if (p->pixels.def[p->is_solid ? 0 : 3] > 0.0f) cg->miss = true;
			continue;
		}
		GpuResEntry e = { GPU_OP_RASTER, buf, slot, (uint32_t)p->blend, op, flags | CG_FLAG_PLANE, mbuf, mslot, 0, { 0 } };
		push_entry(cg, nentries, &e);
	}
}

static void append_interior(CompGpu *cg, const Layer *l, uint32_t flags, uint32_t mbuf, uint32_t mslot, int tx, int ty, int *nentries) {
	GpuResEntry b = { GPU_OP_INTERIOR_BEGIN, 0 };
	float fill = fclamp(l->fill_opacity, 0.0f, 1.0f);
	memcpy(&b.pad[0], &fill, sizeof fill);
	uint32_t buf = 0, slot = 0;
	if (ensure_surface_tile_off(cg, &l->pixels, tx, ty, l->ox, l->oy, false, NULL, &buf, &slot)) { b.buf = buf; b.slot = slot; }
	else { b.flags = CG_FLAG_SOLID; b.buf = pack_rgba_f(l->pixels.def); }
	push_entry(cg, nentries, &b);
	const FxStack *st = l->fx_stack;
	for (int k = 0; k < st->nover; k++) {
		const FxPlane *p = &st->over[k];
		float op = fclamp(p->opacity, 0.0f, 1.0f);
		if (p->shades_composite || op <= 0.0f) continue;
		GpuResEntry e = { GPU_OP_INTERIOR_PLANE, 0, 0, (uint32_t)p->blend, op, 0, 0, 0, 0, { 0 } };
		if (p->no_pixels) { float c[4] = { p->solid_rgb[0], p->solid_rgb[1], p->solid_rgb[2], 1.0f }; e.flags = CG_FLAG_SOLID; e.buf = pack_rgba_f(c); e.pad[1] = 1u; }
		else if (ensure_surface_tile_off(cg, &p->pixels, tx, ty, l->ox, l->oy, false, p->is_solid ? p->solid_rgb : NULL, &buf, &slot)) { e.buf = buf; e.slot = slot; }
		else { if (p->pixels.def[p->is_solid ? 0 : 3] > 0.0f) cg->miss = true; continue; }
		push_entry(cg, nentries, &e);
	}
	GpuResEntry f = { GPU_OP_INTERIOR_END, 0, 0, (uint32_t)l->blend, l->opacity, flags, mbuf, mslot, 0, { 0 } };
	push_entry(cg, nentries, &f);
	append_fx_planes(cg, st->over, st->nover, l->opacity, l->ox, l->oy, l->clipped ? CG_FLAG_CLIP : 0u, 0, 0, tx, ty, nentries, true);
}

static void push_base_reset(CompGpu *cg, int *nentries) { GpuResEntry e = { GPU_OP_ADJUST_1D, 0 }; push_entry(cg, nentries, &e); }
static void push_empty_base(CompGpu *cg, const Layer *l, int *nentries) {
	if (l->clipped || !cg->cur_need_base) return;
	GpuResEntry e = { GPU_OP_FILL_SOLID, 0, 0, 0, 0.0f, CG_FLAG_SOLID, 0, 0, 0, { 0 } };
	push_entry(cg, nentries, &e);
}

static void append_layer_entry(CompGpu *cg, const Layer *l, int tx, int ty, int *nentries) {
	if (!l->visible || (l->opacity <= 0.0f && !cg->cur_need_base)) return;
	if (l->kind != LAYER_GROUP && l->kind != LAYER_ADJUSTMENT) layer_ensure_loaded(l);
	uint32_t mbuf = 0, mslot = 0, flags = l->clipped ? CG_FLAG_CLIP : 0u;
	bool has_fx = l->fx && l->fx->on && l->opacity > 0.0f && l->fx_stack && (l->fx_stack->next > 0 || l->fx_stack->nover > 0);
	if (l->has_mask && l->mask_enabled) {
		if (ensure_surface_tile_off(cg, &l->mask, tx, ty, l->ox, l->oy, true, NULL, &mbuf, &mslot)) flags |= CG_FLAG_MASK;
		else if (l->mask.def[0] <= 0.0f && (!has_fx || l->mask_hides_fx)) {
			if (l->kind == LAYER_ADJUSTMENT) { if (!l->clipped) push_base_reset(cg, nentries); }
			else push_empty_base(cg, l, nentries);
			return;
		} else if (l->mask.def[0] < 1.0f) { cg->miss = true; return; }
	}
	uint32_t fx_flags = (l->clipped ? CG_FLAG_CLIP : 0u) | (l->mask_hides_fx ? (flags & CG_FLAG_MASK) : 0u);
	if (has_fx && l->fx_stack->next > 0)
		append_fx_planes(cg, l->fx_stack->ext, l->fx_stack->next, l->opacity, l->ox, l->oy, fx_flags, mbuf, mslot, tx, ty, nentries, false);
	if (has_fx && l->kind != LAYER_FILL && l->kind != LAYER_ADJUSTMENT && l->fx_stack->nover > 0 &&
		!l->mask_hides_fx && l->knockout == 0 && (l->blend == BLEND_NORMAL || l->blend == BLEND_PASS_THROUGH)) {
		append_interior(cg, l, flags, mbuf, mslot, tx, ty, nentries);
		return;
	}
	GpuResEntry e = { 0, 0, 0, (uint32_t)l->blend, l->opacity * l->fill_opacity, flags, mbuf, mslot, 0, { 0 } };
	if (l->kind == LAYER_ADJUSTMENT) {
		if (l->adjust.kind == ADJ_THRESHOLD) { e.op = GPU_OP_ADJUST_THRESHOLD; e.pad[0] = (uint32_t)iclamp((int)floorf(l->adjust.threshold * 255.0f + 0.5f), 0, 255); }
		else { bool is_3d = false; e.lut_idx = ensure_adjust_lut(cg, l, &is_3d); e.op = is_3d ? GPU_OP_ADJUST_3D : GPU_OP_ADJUST_1D; }
		push_entry(cg, nentries, &e);
	} else if (l->kind == LAYER_FILL && l->fill_kind == FILL_SOLID) {
		e.op = GPU_OP_FILL_SOLID; e.flags |= CG_FLAG_SOLID; e.buf = pack_rgba_f(l->fill_rgb);
		push_entry(cg, nentries, &e);
	} else if (l->kind != LAYER_GROUP) {
		uint32_t buf = 0, slot = 0;
		if (ensure_surface_tile_off(cg, &l->pixels, tx, ty, l->ox, l->oy, false, NULL, &buf, &slot)) { e.op = GPU_OP_RASTER; e.buf = buf; e.slot = slot; push_entry(cg, nentries, &e); }
		else if (l->pixels.def[3] > 0.0f) { e.op = GPU_OP_FILL_SOLID; e.flags |= CG_FLAG_SOLID; e.buf = pack_rgba_f(l->pixels.def); push_entry(cg, nentries, &e); }
		else push_empty_base(cg, l, nentries);
	}
	if (has_fx && l->fx_stack->nover > 0)
		append_fx_planes(cg, l->fx_stack->over, l->fx_stack->nover, l->opacity, l->ox, l->oy, fx_flags, mbuf, mslot, tx, ty, nentries, false);
}

static bool layer_needs_cpu(const CompGpu *cg, const Document *d, int i) {
	const Layer *l = d->layers[i];
	if (!l->visible) return false;
	if (l->blend == BLEND_DISSOLVE || l->knockout != 0 || !layer_blend_if_is_default(l)) return true;
	if (l->kind == LAYER_ADJUSTMENT && (l->adjust.kind == ADJ_EQUALIZE || (l->blend != BLEND_NORMAL && l->blend != BLEND_PASS_THROUGH))) return true;
	if (l->kind == LAYER_GROUP && l->blend == BLEND_PASS_THROUGH) return cg->need_base && cg->need_base[i] != 0;
	return false;
}

static bool layer_touches_tile(const Layer *l, int tx, int ty) {
	if (l->kind == LAYER_GROUP || l->kind == LAYER_ADJUSTMENT || l->kind == LAYER_FILL) return true;
	layer_ensure_loaded(l);
	Rect lr = rect_make(tx * TILE_SIZE - l->ox, ty * TILE_SIZE - l->oy, (tx + 1) * TILE_SIZE - l->ox, (ty + 1) * TILE_SIZE - l->oy);
	if (surface_has_tiles_in(&l->pixels, lr) || l->pixels.def[3] > 0.0f) return true;
	if (l->fx && l->fx->on && l->fx_stack) {
		for (int k = 0; k < l->fx_stack->next; k++) if (surface_has_tiles_in(&l->fx_stack->ext[k].pixels, lr)) return true;
		for (int k = 0; k < l->fx_stack->nover; k++) if (surface_has_tiles_in(&l->fx_stack->over[k].pixels, lr)) return true;
	}
	return false;
}

static bool tile_needs_cpu(const CompGpu *cg, const Document *d, int from, int tx, int ty) {
	for (int k = 0; k < cg->ncpu_layers; k++) {
		int i = cg->cpu_layers[k];
		if (i < from && d->layers[i]->parent_id == 0) continue;
		if (layer_touches_tile(d->layers[i], tx, ty)) return true;
	}
	return false;
}

static void append_layer_list(CompGpu *cg, const Document *d, int pslot, int start_idx,
                              int tx, int ty, uint64_t tbit, int *nentries, int depth) {
	if (depth >= 8) { cg->miss = true; return; }
	bool base_visible = false;
	for (int k = cg->kid_start[pslot]; k < cg->kid_start[pslot + 1]; k++) {
		int i = cg->kid_list[k];
		if (i < start_idx) continue;
		const Layer *l = d->layers[i];
		if (!l->clipped) base_visible = l->visible;
		if (!l->visible || (l->clipped && !base_visible) || (cg->layer_mask[i] & tbit) == 0ULL) continue;
		cg->cur_need_base = cg->need_base ? cg->need_base[i] != 0 : true;
		if (l->kind == LAYER_GROUP) {
			bool has_fx = l->fx && l->fx->on && l->opacity > 0.0f && l->fx_stack && (l->fx_stack->next + l->fx_stack->nover > 0);
			bool pass = (l->blend == BLEND_PASS_THROUGH) && !has_fx;
			uint32_t mbuf = 0, mslot = 0, flags = (l->clipped ? CG_FLAG_CLIP : 0u) | (pass ? CG_FLAG_PASS : 0u);
			if (l->has_mask && l->mask_enabled) {
				if (ensure_surface_tile_off(cg, &l->mask, tx, ty, l->ox, l->oy, true, NULL, &mbuf, &mslot)) flags |= CG_FLAG_MASK;
				else if (l->mask.def[0] <= 0.0f) { if (!pass) push_empty_base(cg, l, nentries); else if (!l->clipped) push_base_reset(cg, nentries); continue; }
				else if (l->mask.def[0] < 1.0f) { cg->miss = true; return; }
			}
			int before_beg = *nentries;
			GpuResEntry beg = { GPU_OP_GROUP_BEGIN, 0, 0, 0, 0.0f, pass ? CG_FLAG_PASS : 0u, 0, 0, 0, { 0 } };
			push_entry(cg, nentries, &beg);
			int after_beg = *nentries;
			append_layer_list(cg, d, i + 1, 0, tx, ty, tbit, nentries, depth + 1);
			cg->cur_need_base = cg->need_base ? cg->need_base[i] != 0 : true;
			if (*nentries == after_beg) {
				*nentries = before_beg;
				if (!pass) push_empty_base(cg, l, nentries);
				else if (!l->clipped && cg->cur_need_base) push_base_reset(cg, nentries);
				continue;
			}
			GpuResEntry end = { GPU_OP_GROUP_END, 0, 0, (uint32_t)l->blend, l->opacity * l->fill_opacity, flags, mbuf, mslot, 0, { 0 } };
			push_entry(cg, nentries, &end);
		} else {
			append_layer_entry(cg, l, tx, ty, nentries);
		}
	}
}

static bool compose_prefix_tile(CompGpu *cg, const Document *d, int prefix_end, int tx, int ty, int *nentries) {
	uint32_t buf = 0, slot = 0;
	if (!alloc_temp_slot(cg, &buf, &slot)) return false;
	size_t np = (size_t)TILE_SIZE * TILE_SIZE;
	float *fbuf = ensure_fbuf_scratch(cg), *base_alpha = (float *)pc_alloc(np * sizeof(float), MEM_SCRATCH);
	uint8_t *rgba8 = cg->tile_scratch;
	memset(fbuf, 0, np * 4u * sizeof(float));
	compose_range_bits(d, 0, prefix_end, tile_rect(tx, ty), fbuf, base_alpha, NULL, 0);
	pc_free(base_alpha);
	for (size_t i = 0; i < np * 4u; i++) rgba8[i] = (uint8_t)iclamp((int)(fclamp(fbuf[i], 0.0f, 1.0f) * 255.0f + 0.5f), 0, 255);
	plat_gpu_res_upload_tile(cg->res, buf, slot, rgba8);
	GpuResEntry e = { GPU_OP_RASTER, buf, slot, (uint32_t)BLEND_NORMAL, 1.0f, 0, 0, 0, 0, { 0 } };
	push_entry(cg, nentries, &e);
	return true;
}

static void build_layer_tree(CompGpu *cg, const Document *d) {
	int n = d->nlayers;
	if (n + 2 > cg->tree_cap) {
		int nc = (n + 2) < 64 ? 64 : (n + 2) * 2;
		pc_free(cg->need_base); pc_free(cg->kid_start); pc_free(cg->kid_list);
		cg->need_base = (uint8_t *)pc_alloc((size_t)nc, MEM_CACHE);
		cg->kid_start = (int *)pc_alloc((size_t)nc * sizeof(int), MEM_CACHE);
		cg->kid_list = (int *)pc_alloc((size_t)nc * sizeof(int), MEM_CACHE);
		cg->tree_cap = nc;
	}
	memset(cg->need_base, 0, (size_t)n + 1);
	memset(cg->kid_start, 0, ((size_t)n + 2) * sizeof(int));
	uint32_t ht_cap = 16u;
	while (ht_cap < (uint32_t)(n + 1) * 2u) ht_cap *= 2u;
	IdMapEntry *ht = (IdMapEntry *)pc_calloc(ht_cap, sizeof(IdMapEntry), MEM_SCRATCH);
	for (int i = 0; i < n; i++) {
		uint64_t id = d->layers[i]->id;
		uint32_t h = (uint32_t)((id * 0x9E3779B97F4A7C15ull) >> 32) & (ht_cap - 1);
		while (ht[h].id != 0) h = (h + 1) & (ht_cap - 1);
		ht[h] = (IdMapEntry){ id, i + 1 };
	}
	int *pslot = (int *)pc_alloc(((size_t)n + 1) * sizeof(int), MEM_SCRATCH);
	int8_t *last = (int8_t *)pc_calloc((size_t)n + 1, 1, MEM_SCRATCH);
	for (int i = 0; i < n; i++) {
		uint64_t pid = d->layers[i]->parent_id;
		int p = 0;
		if (pid != 0) {
			uint32_t h = (uint32_t)((pid * 0x9E3779B97F4A7C15ull) >> 32) & (ht_cap - 1);
			p = -1;
			while (ht[h].id != 0) { if (ht[h].id == pid) { p = ht[h].pslot; break; } h = (h + 1) & (ht_cap - 1); }
		}
		pslot[i] = p;
		if (p >= 0) cg->kid_start[p + 1]++;
	}
	pc_free(ht);
	for (int p = 0; p <= n; p++) cg->kid_start[p + 1] += cg->kid_start[p];
	int *fill = (int *)pc_alloc(((size_t)n + 1) * sizeof(int), MEM_SCRATCH);
	memcpy(fill, cg->kid_start, ((size_t)n + 1) * sizeof(int));
	for (int i = 0; i < n; i++) if (pslot[i] >= 0) cg->kid_list[fill[pslot[i]]++] = i;
	for (int i = n - 1; i >= 0; i--) { if (pslot[i] >= 0) { cg->need_base[i] = (uint8_t)(last[pslot[i]] == 1); last[pslot[i]] = d->layers[i]->clipped ? 1 : 0; } }
	pc_free(fill); pc_free(last); pc_free(pslot);
	cg->cpu_layers = (int *)grow_cache_buf(cg->cpu_layers, &cg->cpu_layers_cap, n, 64, sizeof(int), 0);
	cg->ncpu_layers = 0;
	for (int i = 0; i < n; i++) if (layer_needs_cpu(cg, d, i) && doc_layer_ancestors_visible(d, i)) cg->cpu_layers[cg->ncpu_layers++] = i;
}

static uint64_t propagate_masks(CompGpu *cg, const Document *d, int pslot, uint64_t all_bits) {
	uint64_t m = 0;
	for (int k = cg->kid_start[pslot]; k < cg->kid_start[pslot + 1]; k++) {
		int i = cg->kid_list[k];
		const Layer *l = d->layers[i];
		if (!l->visible) continue;
		if (l->kind == LAYER_GROUP) {
			uint64_t cm = propagate_masks(cg, d, i + 1, all_bits);
			if (cg->need_base[i]) cm |= all_bits;
			cg->layer_mask[i] = cm;
		}
		m |= cg->layer_mask[i];
	}
	return m;
}

static void build_dirty_masks(CompGpu *cg, const Document *d, const uint32_t *dirty_tiles, int ndirty, int tw, int th) {
	int n = d->nlayers, nt = tw * th;
	cg->layer_mask = (uint64_t *)grow_cache_buf(cg->layer_mask, &cg->layer_mask_cap, n + 1, 64, sizeof(uint64_t), 0);
	if (ndirty > 64) { for (int i = 0; i < n; i++) cg->layer_mask[i] = ~0ULL; return; }
	if (nt > cg->tile_bit_cap) {
		pc_free(cg->tile_bit);
		cg->tile_bit = (int16_t *)pc_alloc((size_t)nt * sizeof(int16_t), MEM_CACHE);
		memset(cg->tile_bit, 0xFF, (size_t)nt * sizeof(int16_t));
		cg->tile_bit_cap = nt;
	}
	for (int k = 0; k < ndirty; k++) if ((int)dirty_tiles[k] < nt) cg->tile_bit[dirty_tiles[k]] = (int16_t)k;
	uint64_t all_bits = (ndirty == 64) ? ~0ULL : ((1ULL << ndirty) - 1ULL);
	for (int i = 0; i < n; i++) {
		const Layer *l = d->layers[i];
		if (!l->visible || (l->opacity <= 0.0f && !cg->need_base[i]) || l->kind == LAYER_GROUP) { cg->layer_mask[i] = 0ULL; continue; }
		bool has_fx = l->fx && l->fx->on && l->opacity > 0.0f && l->fx_stack && (l->fx_stack->next + l->fx_stack->nover > 0);
		if (l->kind == LAYER_ADJUSTMENT || l->kind == LAYER_FILL || l->ox != 0 || l->oy != 0 || l->pixels.def[3] > 0.0f || cg->need_base[i] ||
			has_fx || (l->has_mask && l->mask_enabled && l->mask.def[0] > 0.0f && l->mask.def[0] < 1.0f)) { cg->layer_mask[i] = all_bits; continue; }
		layer_ensure_loaded(l);
		const Surface *s = &l->pixels;
		uint64_t m = 0ULL;
		if (s->count > 0 && s->slots && s->count < ndirty * 2) {
			for (int j = 0; j < s->cap; j++) if (s->slots[j].t) {
				int sx = s->slots[j].x, sy = s->slots[j].y;
				if (sx >= 0 && sx < tw && sy >= 0 && sy < th) { int16_t b = cg->tile_bit[sy * tw + sx]; if (b >= 0) m |= 1ULL << b; }
			}
		} else if (s->count > 0 && s->slots) {
			for (int k = 0; k < ndirty; k++) if ((int)dirty_tiles[k] < nt && surface_tile_get(s, (int)(dirty_tiles[k] % (uint32_t)tw), (int)(dirty_tiles[k] / (uint32_t)tw))) m |= 1ULL << k;
		}
		cg->layer_mask[i] = m;
	}
	for (int k = 0; k < ndirty; k++) if ((int)dirty_tiles[k] < nt) cg->tile_bit[dirty_tiles[k]] = -1;
	propagate_masks(cg, d, 0, all_bits);
}

static int find_opaque_top_start(const CompGpu *cg, const Document *d, int from, int tx, int ty, uint64_t tbit) {
	for (int k = cg->kid_start[1] - 1; k >= cg->kid_start[0]; k--) {
		int i = cg->kid_list[k];
		if (i <= from) break;
		if ((cg->layer_mask[i] & tbit) == 0ULL) continue;
		const Layer *l = d->layers[i];
		if (!l->visible || l->clipped || (l->has_mask && l->mask_enabled)) continue;
		if ((l->blend != BLEND_NORMAL && l->blend != BLEND_PASS_THROUGH) || l->opacity < 1.0f || l->fill_opacity < 1.0f) continue;
		if (l->ox != 0 || l->oy != 0 || l->kind == LAYER_GROUP || l->kind == LAYER_ADJUSTMENT) continue;
		if (l->fx && l->fx->on && l->fx_stack && (l->fx_stack->next + l->fx_stack->nover > 0)) continue;
		if (l->kind == LAYER_FILL) { if (l->fill_kind == FILL_SOLID && l->fill_rgb[3] >= 1.0f) return i; continue; }
		layer_ensure_loaded(l);
		if (l->pixels.def[3] >= 1.0f) return i;
		Tile *pt = surface_tile_get(&l->pixels, tx, ty);
		if (pt) { TileMeta tm; tile_meta_get(&l->pixels, pt, &tm); if (tm.opaque) return i; }
	}
	return from;
}

static bool compose_gpu_sync_step(CompGpu *cg, const Document *d, const uint32_t *dirty_tiles, int ndirty, int step) {
	if (!cg || !cg->res || !d || ndirty <= 0 || !dirty_tiles) return false;
	cg->gen++;
	cg->route = compose_gpu_choose_route(d, cg->vram_bytes, &cg->prefix_end);
	if (cg->route == GPU_ROUTE_CPU) return false;
	build_layer_tree(cg, d);
	int tw = (d->w + TILE_SIZE - 1) / TILE_SIZE, th = (d->h + TILE_SIZE - 1) / TILE_SIZE, nt = tw * th;
	build_dirty_masks(cg, d, dirty_tiles, ndirty, tw, th);
	cg->ranges = (GpuResRange *)grow_cache_buf(cg->ranges, &cg->ranges_cap, ndirty, 256, sizeof(GpuResRange), 0);
	int nentries = 0; cg->ntemps = 0; bool ok = true;
	for (int k = 0; ok && k < ndirty; k++) {
		uint32_t t = dirty_tiles[k];
		if ((int)t >= nt) { cg->ranges[k] = (GpuResRange){ 0, 0 }; continue; }
		int tx = (int)(t % (uint32_t)tw), ty = (int)(t / (uint32_t)tw), start = nentries;
		int from = cg->route == GPU_ROUTE_PARTIAL ? cg->prefix_end : 0;
		uint64_t tbit = ndirty <= 64 ? (1ULL << k) : ~0ULL;
		cg->miss = tile_needs_cpu(cg, d, from, tx, ty);
		if (!cg->miss) {
			int start_from = find_opaque_top_start(cg, d, from, tx, ty, tbit);
			if (from > 0 && start_from == from && !compose_prefix_tile(cg, d, from, tx, ty, &nentries)) cg->miss = true;
			if (!cg->miss) append_layer_list(cg, d, 0, start_from, tx, ty, tbit, &nentries, 0);
		}
		if (cg->miss) { nentries = start; if (!compose_prefix_tile(cg, d, d->nlayers, tx, ty, &nentries)) ok = false; }
		cg->ranges[k] = (GpuResRange){ (uint32_t)start, (uint32_t)(nentries - start) };
	}
	if (ok) ok = plat_gpu_res_compose_step(cg->res, d->w, d->h, cg->entries, nentries, cg->ranges, ndirty, dirty_tiles, ndirty, step);
	for (int i = 0; i < cg->ntemps; i++) plat_gpu_res_free_slot(cg->res, cg->temps[i].buf, cg->temps[i].slot);
	cg->ntemps = 0;
	return ok;
}

bool compose_gpu_sync(CompGpu *cg, const Document *d, const uint32_t *dirty_tiles, int ndirty) { return compose_gpu_sync_step(cg, d, dirty_tiles, ndirty, 1); }

bool compose_gpu_read_rect(CompGpu *cg, const Document *d, Rect r, uint8_t *out_rgba8, int out_stride_px) {
	if (!cg || !cg->res || !d || !out_rgba8) return false;
	r = rect_isect(r, rect_make(0, 0, d->w, d->h));
	if (rect_is_empty(r)) return true;
	int tw = (d->w + TILE_SIZE - 1) / TILE_SIZE;
	uint8_t *tile = cg->tile_scratch;
	for (int ty = tile_of(r.y0); ty <= tile_of(r.y1 - 1); ty++)
		for (int tx = tile_of(r.x0); tx <= tile_of(r.x1 - 1); tx++) {
			if (!plat_gpu_res_read_tile(cg->res, (uint32_t)(ty * tw + tx), tile)) return false;
			Rect tr = rect_isect(tile_rect(tx, ty), r);
			int rw = rect_w(tr);
			for (int y = tr.y0; y < tr.y1; y++)
				memcpy(out_rgba8 + ((size_t)(y - r.y0) * out_stride_px + (tr.x0 - r.x0)) * 4u,
				       tile + ((size_t)(y - ty * TILE_SIZE) * TILE_SIZE + (tr.x0 - tx * TILE_SIZE)) * 4u, (size_t)rw * 4u);
		}
	return true;
}

bool compose_gpu_present(CompGpu *cg, PlatGpu *g, const PlatGpuViewParams *vp) { return (cg && cg->res && g && vp) ? plat_gpu_res_present_view(cg->res, g, vp) : false; }

static bool g_view_working, g_view_has_more;
static uint64_t g_view_synced_gen;

static bool flush_sync_batch(CompGpu *cg, CompCache *c, const Document *d, uint8_t *ever_step, const uint32_t *batch, int nb, int step) {
	if (nb <= 0) return true;
	if (!compose_gpu_sync_step(cg, d, batch, nb, step) || compose_gpu_route(cg) == GPU_ROUTE_CPU) return false;
	for (int k = 0; k < nb; k++) { c->gpu_dirty[batch[k]] = 0; ever_step[batch[k]] = (uint8_t)step; }
	return true;
}

static bool sync_tile_box(CompGpu *cg, CompCache *c, const Document *d, uint8_t *ever_step, int tw,
                          int tx0, int ty0, int tx1, int ty1, int pass_ring,
                          int vtx0, int vty0, int vtx1, int vty1, int step, uint64_t t0, uint64_t budget) {
	uint32_t batch[64];
	int nb = 0;
	for (int ty = ty0; ty <= ty1; ty++) {
		for (int tx = tx0; tx <= tx1; tx++) {
			if (pass_ring && tx >= vtx0 && tx <= vtx1 && ty >= vty0 && ty <= vty1) continue;
			int idx = ty * tw + tx;
			if (!c->gpu_dirty[idx] && ever_step[idx] != 0 && ever_step[idx] <= (uint8_t)step) continue;
			batch[nb++] = (uint32_t)idx;
			if (nb == 64) {
				if (!flush_sync_batch(cg, c, d, ever_step, batch, nb, step)) return false;
				nb = 0;
				if (plat_ticks() - t0 >= budget) return true;
			}
		}
	}
	return flush_sync_batch(cg, c, d, ever_step, batch, nb, step);
}

bool compose_gpu_view_frame(PlatGpu *g, CompCache *c, const Document *d, const PlatGpuViewParams *vp) {
	if (!g || !c || !d || !vp) return false;
	static CompGpu *s_cg = NULL; static PlatGpu *s_g = NULL;
	if (s_g != g) { if (s_cg) compose_gpu_destroy(s_cg); s_cg = compose_gpu_create(g); s_g = g; }
	if (!s_cg || !c->gpu_dirty) return false;
	int tw = (d->w + TILE_SIZE - 1) / TILE_SIZE, th = (d->h + TILE_SIZE - 1) / TILE_SIZE, nt = tw * th;
	if (nt != c->tw * c->th) return false;
	static uint8_t *s_ever_step = NULL; static uint64_t s_doc = 0; static int s_w = 0, s_h = 0, s_nt = 0;
	if (s_doc != d->id || s_w != d->w || s_h != d->h || s_nt != nt) {
		xfree(s_ever_step); s_ever_step = (uint8_t *)xcalloc((size_t)nt, 1);
		s_doc = d->id; s_w = d->w; s_h = d->h; s_nt = nt;
		memset(c->gpu_dirty, 1, (size_t)nt); c->gpu_dirty_gen++;
		compose_gpu_reset_doc(s_cg);
	}
	g_view_synced_gen = c->gpu_dirty_gen;
	int cur_step = compose_gpu_view_step(vp->inv_zoom);
	int vx0 = iclamp((int)floor(vp->pan_x), 0, d->w), vy0 = iclamp((int)floor(vp->pan_y), 0, d->h);
	int vx1 = iclamp((int)ceil(vp->pan_x + vp->dst_w * vp->inv_zoom), 0, d->w), vy1 = iclamp((int)ceil(vp->pan_y + vp->dst_h * vp->inv_zoom), 0, d->h);
	int vtx0 = 0, vty0 = 0, vtx1 = -1, vty1 = -1;
	if (vx0 < vx1 && vy0 < vy1) { vtx0 = vx0 >> 8; vty0 = vy0 >> 8; vtx1 = (vx1 - 1) >> 8; vty1 = (vy1 - 1) >> 8; }
	int rtx0 = vtx1 >= vtx0 ? imax(0, vtx0 - 1) : 0, rty0 = vty1 >= vty0 ? imax(0, vty0 - 1) : 0;
	int rtx1 = vtx1 >= vtx0 ? imin(tw - 1, vtx1 + 1) : -1, rty1 = vty1 >= vty0 ? imin(th - 1, vty1 + 1) : -1;
	uint64_t t0 = plat_ticks(), freq = plat_tick_freq();
	bool ok = sync_tile_box(s_cg, c, d, s_ever_step, tw, vtx0, vty0, vtx1, vty1, 0, vtx0, vty0, vtx1, vty1, cur_step, t0, (freq * 14ULL) / 1000ULL);
	bool vis_missing = false, vis_dirty = false;
	for (int ty = vty0; ty <= vty1; ty++) for (int tx = vtx0; tx <= vtx1; tx++) {
		int idx = ty * tw + tx;
		if (s_ever_step[idx] == 0) vis_missing = true;
		if (c->gpu_dirty[idx] || s_ever_step[idx] > (uint8_t)cur_step) vis_dirty = true;
	}
	uint64_t ring_budget = (freq * 4ULL) / 1000ULL;
	if (ok && !vis_dirty && !vis_missing && plat_ticks() - t0 < ring_budget)
		ok = sync_tile_box(s_cg, c, d, s_ever_step, tw, rtx0, rty0, rtx1, rty1, 1, vtx0, vty0, vtx1, vty1, cur_step, t0, ring_budget);
	bool more = false;
	for (int ty = rty0; !more && ty <= rty1; ty++) for (int tx = rtx0; tx <= rtx1; tx++) {
		int idx = ty * tw + tx;
		if (c->gpu_dirty[idx] || s_ever_step[idx] == 0 || s_ever_step[idx] > (uint8_t)cur_step) { more = true; break; }
	}
	g_view_has_more = more; g_view_working = ok;
	if (!ok || vis_missing) return false;
	PlatGpuViewParams pvp = *vp; pvp.mip_shift = cur_step;
	return compose_gpu_present(s_cg, g, &pvp);
}

bool compose_gpu_view_pending(const CompCache *c) { return g_view_working && c && c->gpu_dirty && (g_view_has_more || c->gpu_dirty_gen != g_view_synced_gen); }
bool compose_gpu_view_active(void) { return g_view_working; }
