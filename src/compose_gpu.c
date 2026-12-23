/* Resident-tile GPU compositor planner, residency tracker, and hybrid CPU+GPU lowering (A3). */
#define PC_MEM_TAG MEM_CACHE
#include "compose.h"
#include "compose_view_tiles.h"
#include "compose_gpu_cp.h"
#include "compose_gpu_recipe.h"
#include "compose_gpu_thread.h"
#include "doc_recipe.h"
#include "adjust.h"
#include "doc.h"
#include "raster.h"
#include "plat.h"
#include "spill.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "compose_gpu_int.h"
static inline uint32_t tile_key_hash(const Tile *t, uint32_t tag) {
	uint64_t x = (uint64_t)(uintptr_t)t ^ ((uint64_t)tag * 0x9E3779B97F4A7C15ULL);
	x ^= x >> 33; x *= 0xff51afd7ed558ccdULL; x ^= x >> 33; x *= 0xc4ceb9fe1a85ec53ULL;
	return (uint32_t)(x ^ (x >> 33));
}
static void choose_route_cached(CompGpu *cg, const Document *d, int step) {
	int raw = 0;
	for (int i = 0; i < d->nlayers; i++) if (d->layers[i]->visible)
		raw += d->layers[i]->pixels.count + ((d->layers[i]->has_mask && d->layers[i]->mask_enabled) ? (d->layers[i]->mask.count + 3) / 4 : 0);
	if (d->id == cg->route_doc_id && d->nlayers == cg->route_nlayers && cg->vram_bytes == cg->route_vram && cg->route_step == step && abs(raw - cg->route_raw_tiles) <= 256) return;
	PC_ZONE_BEGIN("gpu.route", CAT_UI);
	cg->route = compose_gpu_choose_route_step(d, cg->vram_bytes, step, &cg->prefix_end);
	cg->route_doc_id = d->id; cg->route_nlayers = d->nlayers; cg->route_vram = cg->vram_bytes; cg->route_raw_tiles = raw; cg->route_step = step;
	PC_ZONE_END();
}
static void free_cp_slots(CompGpu *cg, bool keep_hot) {
	if (cg && cg->cp_cache) gpu_cp_clear(cg->cp_cache, cg->res, keep_hot, CG_MAX_CPS);
}
static volatile long g_gpu_pool_epoch = 1;
CompGpu *compose_gpu_create(PlatGpu *g) {
	if (!g) return NULL;
	PlatGpuRes *res = plat_gpu_res_create(g);
	if (!res) return NULL;
	CompGpu *cg = (CompGpu *)pc_calloc(1, sizeof *cg, MEM_CACHE);
	cg->gpu = g; cg->res = res; cg->pool_id = (uint32_t)plat_inc(&g_gpu_pool_epoch); cg->vram_bytes = plat_gpu_vram_bytes(g);
	cg->slot_cap = CG_HASH_CAP; cg->slots = (TileSlotEntry *)pc_calloc(cg->slot_cap, sizeof(TileSlotEntry), MEM_CACHE);
	cg->luts = (GpuLutSlot *)pc_calloc(CG_LUT_SLOTS, sizeof(GpuLutSlot), MEM_CACHE);
	cg->tile_scratch = (uint8_t *)pc_alloc((size_t)TILE_SIZE * TILE_SIZE * 4u, MEM_CACHE); cg->mip_cache = gpu_mip_cache_create(); cg->graph = gpu_graph_create(); cg->vpool = view_tiles_create(); cg->cp_cache = gpu_cp_create(); cg->recipe_cache = gpu_recipe_cache_create(GPU_RECIPE_MAX_SLOTS); cg->last_look_li = -1; gpu_split_reset(&cg->split); return cg;
}
void compose_gpu_destroy(CompGpu *cg) {
	if (!cg) return;
	compose_gpu_tf_forget(cg); gpu_recipe_cache_destroy(cg->recipe_cache, cg->res); gpu_cp_destroy(cg->cp_cache, cg->res); gpu_mip_cache_destroy(cg->mip_cache, cg->res); gpu_graph_destroy(cg->graph, cg->res); view_tiles_destroy(cg->vpool); if (cg->acct_gpu_bytes) spill_account_external(-cg->acct_gpu_bytes); plat_gpu_look_destroy(cg->look); pc_free(cg->look_pre_step); if (cg->res) plat_gpu_res_destroy(cg->res); compose_gpu_tree_free(&cg->tree); gpu_plan_cache_destroy(cg->plan_cache);
	pc_free(cg->slots); pc_free(cg->luts); pc_free(cg->entries); pc_free(cg->ranges); pc_free(cg->tlist_tmp); pc_free(cg->cuts.use); pc_free(cg->temps);
	pc_free(cg->prefix_fp); pc_free(cg->prev_root_fp); pc_free(cg->lut_id); pc_free(cg->lut_gen); pc_free(cg->lut_idx); pc_free(cg->lut_3d);
	pc_free(cg->tstate); pc_free(cg->late_cpu); pc_free(cg->cpu_jobs); pc_free(cg->tile_scratch); pc_free(cg->rough_scratch); pc_free(cg->fbuf_scratch); pc_free(cg);
}
GpuRoute compose_gpu_route(const CompGpu *cg) { return cg ? cg->route : GPU_ROUTE_CPU; }
void compose_gpu_set_vram_for_test(CompGpu *cg, uint64_t bytes) { if (cg) cg->vram_bytes = bytes; }
static uint32_t pack_rgb_f(const float c[3]) {
	return (uint32_t)iclamp((int)(c[0] * 255.0f + 0.5f), 0, 255) | ((uint32_t)iclamp((int)(c[1] * 255.0f + 0.5f), 0, 255) << 8) | ((uint32_t)iclamp((int)(c[2] * 255.0f + 0.5f), 0, 255) << 16);
}
static uint32_t pack_rgba_f(const float c[4]) { return pack_rgb_f(c) | ((uint32_t)iclamp((int)(c[3] * 255.0f + 0.5f), 0, 255) << 24); }
static float *ensure_fbuf_scratch(CompGpu *cg) { if (!cg->fbuf_scratch) cg->fbuf_scratch = (float *)pc_alloc((size_t)TILE_SIZE * TILE_SIZE * 4u * sizeof(float), MEM_CACHE); return cg->fbuf_scratch; }
static void free_slot_entry(CompGpu *cg, const TileSlotEntry *e) { if (e->is_g8) plat_gpu_res_free_gray_slot(cg->res, e->buf, e->slot); else plat_gpu_res_free_slot(cg->res, e->buf, e->slot); }
static void rehash_slots(CompGpu *cg) {
	TileSlotEntry *fresh = (TileSlotEntry *)pc_calloc(cg->slot_cap, sizeof(TileSlotEntry), MEM_CACHE);
	uint32_t kept = 0;
	for (uint32_t i = 0; i < cg->slot_cap; i++) if (cg->slots[i].used == 1) {
		uint32_t h = tile_key_hash(cg->slots[i].t, cg->slots[i].tag) & (cg->slot_cap - 1);
		while (fresh[h].used) h = (h + 1) & (cg->slot_cap - 1);
		fresh[h] = cg->slots[i]; kept++;
	}
	pc_free(cg->slots); cg->slots = fresh; cg->slot_count = kept; cg->tomb_count = 0; cg->pool_id = (uint32_t)plat_inc(&g_gpu_pool_epoch);
}
static bool evict_old_slots(CompGpu *cg, bool evict_all) {
	PC_ZONE_BEGIN("gpu.evict", CAT_UI);
	if (evict_all) {
		uint32_t freed = 0; gpu_mip_cache_clear(cg->mip_cache, cg->res); gpu_graph_clear(cg->graph, cg->res);
		for (uint32_t i = 0; i < cg->slot_cap; i++) if (cg->slots[i].used == 1) { free_slot_entry(cg, &cg->slots[i]); freed++; }
		memset(cg->slots, 0, cg->slot_cap * sizeof(TileSlotEntry));
		cg->slot_count = 0; cg->tomb_count = 0; cg->pool_id = (uint32_t)plat_inc(&g_gpu_pool_epoch);
		PC_ZONE_END(); return freed > 0;
	}
	uint64_t min_gen = cg->gen, cutoff = cg->gen;
	for (uint32_t i = 0; i < cg->slot_cap; i++) if (cg->slots[i].used == 1 && cg->slots[i].last_gen < min_gen) min_gen = cg->slots[i].last_gen;
	if (min_gen < cg->gen) { cutoff = min_gen + (cg->gen - min_gen) / 2ULL; if (cutoff >= cg->gen) cutoff = cg->gen - 1ULL; }
	uint32_t freed = 0, target = cg->slot_count / 8u < 256u ? 256u : cg->slot_count / 8u > 2048u ? 2048u : cg->slot_count / 8u;
	uint32_t max_evict = target * 2u < 4096u ? 4096u : target * 2u;
	for (uint32_t i = 0; i < cg->slot_cap && freed < max_evict; i++) if (cg->slots[i].used == 1 && cg->slots[i].last_gen <= cutoff && cg->slots[i].last_gen < cg->gen) {
		free_slot_entry(cg, &cg->slots[i]); cg->slots[i].used = 2; cg->slot_count--; cg->tomb_count++; freed++;
	}
	for (uint32_t i = 0; i < cg->slot_cap && freed < target; i++) if (cg->slots[i].used == 1 && cg->slots[i].last_gen < cg->gen) {
		free_slot_entry(cg, &cg->slots[i]); cg->slots[i].used = 2; cg->slot_count--; cg->tomb_count++; freed++;
	}
	if ((cg->slot_count + cg->tomb_count) * 4u >= cg->slot_cap * 3u) rehash_slots(cg);
	if (freed > 0) cg->evict_gen++;
	PC_ZONE_END(); return freed > 0;
}
void compose_gpu_reset_doc(CompGpu *cg) {
	if (!cg) return;
	compose_below_drop();
	cg->gen++; evict_old_slots(cg, true); free_cp_slots(cg, false); gpu_recipe_cache_clear(cg->recipe_cache, cg->res); gpu_plan_cache_clear(cg->plan_cache);
	if (cg->luts) memset(cg->luts, 0, CG_LUT_SLOTS * sizeof(GpuLutSlot));
	cg->route_doc_id = 0; cg->tree.tree_fp = 0; cg->prev_nroots = cg->dyn_hi = cg->ncps = 0; gpu_split_reset(&cg->split); cg->last_look_li = -1; if (cg->look_pre_step && cg->look_pre_nt > 0) memset(cg->look_pre_step, 0, (size_t)cg->look_pre_nt);
	plat_gpu_res_clear_target(cg->res); view_tiles_reset(cg->vpool);
}
static bool alloc_pool_slot(CompGpu *cg, uint32_t *out_buf, uint32_t *out_slot, bool is_g8) {
	if (is_g8 ? plat_gpu_res_alloc_gray_slot(cg->res, out_buf, out_slot) : plat_gpu_res_alloc_slot(cg->res, out_buf, out_slot)) return true;
	/* Budget eviction order: 1) group graph cache, 2) non-visible layer tiles (view tiles live in their own store). */
	if (gpu_graph_evict(cg->graph, cg->res, 256u, cg->gen) > 0 && (is_g8 ? plat_gpu_res_alloc_gray_slot(cg->res, out_buf, out_slot) : plat_gpu_res_alloc_slot(cg->res, out_buf, out_slot))) return true;
	if (evict_old_slots(cg, false) && (is_g8 ? plat_gpu_res_alloc_gray_slot(cg->res, out_buf, out_slot) : plat_gpu_res_alloc_slot(cg->res, out_buf, out_slot))) return true;
	if (cg->in_sync) return false;
	free_cp_slots(cg, true);
	if (is_g8 ? plat_gpu_res_alloc_gray_slot(cg->res, out_buf, out_slot) : plat_gpu_res_alloc_slot(cg->res, out_buf, out_slot)) return true;
	free_cp_slots(cg, false);
	return is_g8 ? plat_gpu_res_alloc_gray_slot(cg->res, out_buf, out_slot) : plat_gpu_res_alloc_slot(cg->res, out_buf, out_slot);
}
static bool slot_cache_acquire(CompGpu *cg, const Tile *t, uint64_t seq, uint32_t tag, bool is_g8,
                               uint32_t *out_buf, uint32_t *out_slot, uint16_t *out_hidx, bool *need_upload) {
	if ((cg->slot_count + cg->tomb_count) * 4u >= cg->slot_cap * 3u) evict_old_slots(cg, false);
	uint32_t h = tile_key_hash(t, tag) & (cg->slot_cap - 1);
	for (uint32_t probe = 0; probe < cg->slot_cap; probe++) {
		uint8_t u = cg->slots[h].used;
		if (u == 0) break;
		if (u == 1 && cg->slots[h].t == t && cg->slots[h].tag == tag) {
			*need_upload = (cg->slots[h].seq != seq);
			cg->slots[h].seq = seq; cg->slots[h].last_gen = cg->gen;
			*out_buf = cg->slots[h].buf; *out_slot = cg->slots[h].slot; if (out_hidx) *out_hidx = (uint16_t)h;
			return true;
		}
		h = (h + 1) & (cg->slot_cap - 1);
	}
	if (cg->slot_count >= cg->slot_cap - 1u) { cg->miss = true; return false; }
	uint32_t buf = 0, slot = 0;
	if (!alloc_pool_slot(cg, &buf, &slot, is_g8)) { cg->miss = true; return false; }
	h = tile_key_hash(t, tag) & (cg->slot_cap - 1);
	while (cg->slots[h].used == 1) h = (h + 1) & (cg->slot_cap - 1);
	if (cg->slots[h].used == 2) cg->tomb_count--;
	cg->slots[h] = (TileSlotEntry){ t, seq, tag, buf, slot, cg->gen, 1, (uint8_t)is_g8 }; cg->slot_count++;
	*out_buf = buf; *out_slot = slot; if (out_hidx) *out_hidx = (uint16_t)h; *need_upload = true; return true;
}
static void pack_surface_rect_fallback(CompGpu *cg, const Surface *s, Rect lr, bool is_mask, const float *solid_rgb) {
	size_t np = (size_t)TILE_SIZE * TILE_SIZE;
	float *fbuf = ensure_fbuf_scratch(cg);
	uint8_t *rgba8 = cg->tile_scratch;
	if (solid_rgb || is_mask) {
		uint32_t rgb = solid_rgb ? pack_rgb_f(solid_rgb) : 0u, *dst = (uint32_t *)rgba8;
		surface_read_mask_region(s, lr, fbuf);
		for (size_t i = 0; i < np; i++) dst[i] = rgb | ((uint32_t)iclamp((int)(fbuf[i] * 255.0f + 0.5f), 0, 255) << 24);
	} else {
		surface_read_rgba_region(s, lr, fbuf);
		for (size_t i = 0; i < np * 4u; i++) rgba8[i] = (uint8_t)iclamp((int)(fbuf[i] * 255.0f + 0.5f), 0, 255);
	}
}
/* The tile's own bytes, pinned; or, for a view from far, its small copy spread out when they are still to be computed:
 * the canvas reads one pixel in four at most, and the tile is sent again when it is there. */
static bool tile_is_rough(CompGpu *cg, Tile *t) {
	if (cg->cur_step < MINI_STEP || !tile_is_deferred(t) || tile_recipe_is_cheap(t) || tile_mini_waits(t)) return false;
	return cg->plan_once = true; /* a kept plan would not ask for the real tile */
}
#define SEQ_ROUGH (1ULL << 63)
#define SEQ_SMALL (1ULL << 62) /* the same from a small copy that is the tile's own by now */
static const uint8_t *tile_bytes(CompGpu *cg, Tile *t, bool rough, int bpp, bool *out_pinned) {
	if (!rough) return tile_peek_ro(t, out_pinned);
	*out_pinned = false;
	if (!cg->rough_scratch) cg->rough_scratch = (uint8_t *)pc_alloc((size_t)TILE_SIZE * TILE_SIZE * 4u, MEM_CACHE);
	const uint8_t *m = tile_mini(t); if (!t->mini_real) defer_refine(t); size_t row = (size_t)TILE_SIZE * (size_t)bpp;
	for (int y = 0; y < MINI; y++, m += MINI * bpp) {
		uint8_t *o = cg->rough_scratch + (size_t)y * MINI_STEP * row;
		if (bpp == 1) for (int x = 0; x < MINI; x++) memset(o + (size_t)x * MINI_STEP, m[x], MINI_STEP);
		else for (int x = 0; x < TILE_SIZE; x++) memcpy(o + (size_t)x * bpp, m + (size_t)(x / MINI_STEP) * bpp, (size_t)bpp);
		for (int k = 1; k < MINI_STEP; k++) memcpy(o + (size_t)k * row, o, row);
	}
	return cg->rough_scratch;
}
static void tile_bytes_done(Tile *t, bool pinned) { if (pinned) tile_unpin(t); }
static void upload_tile_fast(CompGpu *cg, const Surface *s, Tile *t, int tx, int ty,
                             bool is_mask, const float *solid_rgb, uint32_t buf, uint32_t slot, bool rough) {
	bool pinned = false;
	if (!is_mask && !solid_rgb && s->fmt.mode == MODE_RGB && s->fmt.alpha) {
		if (s->fmt.sample == SAMPLE_U8) { plat_gpu_res_upload_tile(cg->res, buf, slot, tile_bytes(cg, t, rough, 4, &pinned)); tile_bytes_done(t, pinned); return; }
		if (s->fmt.sample == SAMPLE_U16) {
			const uint16_t *p = (const uint16_t *)tile_peek_ro(t, &pinned); uint8_t *d = cg->tile_scratch;
			for (size_t i = 0; i < (size_t)TILE_SIZE * TILE_SIZE * 4u; i++) { uint32_t v = (uint32_t)p[i] * 255u + 32768u; d[i] = (uint8_t)((v + (v >> 16)) >> 16); }
			tile_bytes_done(t, pinned); plat_gpu_res_upload_tile(cg->res, buf, slot, d); return;
		}
	}
	if (!is_mask && !solid_rgb && s->fmt.mode == MODE_GRAYSCALE && s->fmt.sample == SAMPLE_U8) {
		const uint8_t *p = tile_bytes(cg, t, false, s->fmt.alpha ? 2 : 1, &pinned); uint8_t *d = cg->tile_scratch;
		size_t np = (size_t)TILE_SIZE * TILE_SIZE;
		if (s->fmt.alpha) for (size_t i = 0; i < np; i++) { uint8_t g = p[i * 2]; d[i * 4] = g; d[i * 4 + 1] = g; d[i * 4 + 2] = g; d[i * 4 + 3] = p[i * 2 + 1]; }
		else for (size_t i = 0; i < np; i++) { uint8_t g = p[i]; d[i * 4] = g; d[i * 4 + 1] = g; d[i * 4 + 2] = g; d[i * 4 + 3] = 255; }
		tile_bytes_done(t, pinned); plat_gpu_res_upload_tile(cg->res, buf, slot, d); return;
	}
	pack_surface_rect_fallback(cg, s, tile_rect(tx, ty), is_mask, solid_rgb);
	plat_gpu_res_upload_tile(cg->res, buf, slot, cg->tile_scratch);
}
static bool ensure_tile_resident(CompGpu *cg, const Surface *s, int tx, int ty, bool is_mask,
                                 const float *solid_rgb, uint32_t *out_buf, uint32_t *out_slot, bool *out_is_g8) {
	Tile *t = surface_tile_get(s, tx, ty);
	if (!t) return false;
	bool gray = (is_mask || solid_rgb) && s->fmt.mode == MODE_GRAYSCALE && s->fmt.sample == SAMPLE_U8 && !s->fmt.alpha;
	bool rgba = !is_mask && !solid_rgb && s->fmt.mode == MODE_RGB && s->fmt.sample == SAMPLE_U8 && s->fmt.alpha;
	bool rough = (rgba || (gray && out_is_g8)) && tile_is_rough(cg, t); uint64_t seq = !rough ? t->seq : t->seq | (t->mini && t->mini_real ? SEQ_SMALL : SEQ_ROUGH);
	if (out_is_g8 && gray) {
		if (t->gpu_pool_id == cg->pool_id && t->gpu_tag == 2u && t->gpu_seq == seq) {
			TileSlotEntry *se = &cg->slots[t->gpu_hidx];
			if (se->used == 1 && se->t == t && se->tag == 2u && se->seq == seq) { se->last_gen = cg->gen; *out_buf = se->buf; *out_slot = se->slot; *out_is_g8 = true; return true; }
		}
		bool up = false; uint16_t hi = 0;
		if (!slot_cache_acquire(cg, t, seq, 2u, true, out_buf, out_slot, &hi, &up)) return false;
		if (up) { bool pinned = false; plat_gpu_res_upload_gray_tile(cg->res, *out_buf, *out_slot, tile_bytes(cg, t, rough, 1, &pinned)); tile_bytes_done(t, pinned); }
		t->gpu_pool_id = cg->pool_id; t->gpu_tag = 2u; t->gpu_buf = (uint16_t)*out_buf; t->gpu_slot = (uint16_t)*out_slot; t->gpu_hidx = hi; t->gpu_seq = seq;
		*out_is_g8 = true; return true;
	}
	if (out_is_g8) *out_is_g8 = false;
	uint32_t tag = is_mask ? 1u : (solid_rgb ? (0x80000000u | pack_rgb_f(solid_rgb)) : 0u);
	if (t->gpu_pool_id == cg->pool_id && t->gpu_tag == tag && t->gpu_seq == seq) {
		TileSlotEntry *se = &cg->slots[t->gpu_hidx];
		if (se->used == 1 && se->t == t && se->tag == tag && se->seq == seq) { se->last_gen = cg->gen; *out_buf = se->buf; *out_slot = se->slot; return true; }
	}
	bool up = false; uint16_t hi = 0;
	if (!slot_cache_acquire(cg, t, seq, tag, false, out_buf, out_slot, &hi, &up)) return false;
	if (up) upload_tile_fast(cg, s, t, tx, ty, is_mask, solid_rgb, *out_buf, *out_slot, rough);
	t->gpu_pool_id = cg->pool_id; t->gpu_tag = tag; t->gpu_buf = (uint16_t)*out_buf; t->gpu_slot = (uint16_t)*out_slot; t->gpu_hidx = hi; t->gpu_seq = seq;
	return true;
}
static bool alloc_temp_slot(CompGpu *cg, uint32_t *out_buf, uint32_t *out_slot) {
	cg->temps = (TempSlot *)grow_cache_buf(cg->temps, &cg->temps_cap, cg->ntemps + 1, 64, sizeof(TempSlot), cg->ntemps);
	uint32_t buf = 0, slot = 0;
	if (!alloc_pool_slot(cg, &buf, &slot, false)) return false;
	cg->temps[cg->ntemps++] = (TempSlot){ buf, slot }; *out_buf = buf; *out_slot = slot; return true;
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
	if (def_px == 0u) memset(dst, 0, np * 4u); else for (size_t i = 0; i < np; i++) dst[i] = def_px;
	int tx0 = floor_div(lr.x0, TILE_SIZE), ty0 = floor_div(lr.y0, TILE_SIZE);
	int tx1 = floor_div(lr.x1 - 1, TILE_SIZE), ty1 = floor_div(lr.y1 - 1, TILE_SIZE);
	for (int sty = ty0; sty <= ty1; sty++) for (int stx = tx0; stx <= tx1; stx++) {
		Tile *t = surface_tile_get(s, stx, sty);
		if (!t) continue;
		Rect ov = rect_isect(lr, tile_rect(stx, sty)); int w = rect_w(ov);
		bool rough = tile_is_rough(cg, t), pinned = false; const uint8_t *src = tile_bytes(cg, t, rough, rgba_u8 ? 4 : 1, &pinned);
		for (int y = ov.y0; y < ov.y1; y++) {
			int sy = y - sty * TILE_SIZE, sx = ov.x0 - stx * TILE_SIZE, dy = y - lr.y0, dx = ov.x0 - lr.x0;
			if (rgba_u8) memcpy(rgba8 + ((size_t)dy * TILE_SIZE + dx) * 4u, src + ((size_t)sy * TILE_SIZE + sx) * 4u, (size_t)w * 4u);
			else { const uint8_t *sr = src + (size_t)sy * TILE_SIZE + sx; uint32_t *dr = dst + (size_t)dy * TILE_SIZE + dx; for (int x = 0; x < w; x++) dr[x] = rgb | ((uint32_t)sr[x] << 24); }
		}
		tile_bytes_done(t, pinned);
	}
}

static bool ensure_surface_tile_off(CompGpu *cg, const Surface *s, int tx, int ty, int ox, int oy,
                                    bool is_mask, const float *solid_rgb, uint32_t *out_buf, uint32_t *out_slot, bool *out_is_g8) {
	if ((ox & 255) == 0 && (oy & 255) == 0)
		return ensure_tile_resident(cg, s, tx - (ox >> 8), ty - (oy >> 8), is_mask, solid_rgb, out_buf, out_slot, out_is_g8);
	if (out_is_g8) *out_is_g8 = false;
	Rect lr = rect_make(tx * TILE_SIZE - ox, ty * TILE_SIZE - oy, (tx + 1) * TILE_SIZE - ox, (ty + 1) * TILE_SIZE - oy);
	if (!surface_has_tiles_in(s, lr)) return false;
	uint32_t buf = 0, slot = 0;
	if (!alloc_temp_slot(cg, &buf, &slot)) { cg->miss = true; return false; }
	read_shifted_tile(cg, s, lr, is_mask, solid_rgb); plat_gpu_res_upload_tile(cg->res, buf, slot, cg->tile_scratch);
	*out_buf = buf; *out_slot = slot; return true;
}

static void push_entry(CompGpu *cg, int *nentries, const GpuResEntry *e) {
	cg->entries = (GpuResEntry *)grow_cache_buf(cg->entries, &cg->entries_cap, *nentries + 1, 4096, sizeof(GpuResEntry), *nentries);
	cg->entries[(*nentries)++] = *e;
}

static bool ensure_shifted_quad(CompGpu *cg, const Surface *s, int tx, int ty, int ox, int oy, GpuResEntry *e) {
	int x0 = tx * TILE_SIZE - ox, y0 = ty * TILE_SIZE - oy, stx = floor_div(x0, TILE_SIZE), sty = floor_div(y0, TILE_SIZE);
	uint32_t q[4] = { 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu }; bool any = false;
	for (int k = 0; k < 4; k++) {
		uint32_t b = 0, sl = 0; GpuResEntry m = { 0 };
		/* fetch_shifted: slot 16 bits, buffer 4, the place in the slot 6, level 2 */
		if (cg->cur_step > 1 && gpu_mip_ensure(cg->mip_cache, cg->res, cg->gen, s, stx + (k & 1), sty + (k >> 1), cg->cur_step, &m)) { q[k] = m.slot | (m.buf << 16) | ((m.pad[0] >> 8) << 20) | ((m.pad[0] & 3u) << 26); any = true; }
		else if (ensure_tile_resident(cg, s, stx + (k & 1), sty + (k >> 1), false, NULL, &b, &sl, NULL)) { q[k] = (b << 16) | sl; any = true; }
	}
	if (!any) return false;
	e->op = GPU_OP_RASTER; e->flags |= CG_FLAG_SHIFTED; e->buf = q[0]; e->slot = q[1];
	e->pad[0] = q[2]; e->pad[1] = q[3]; e->pad[2] = (uint32_t)(((y0 - sty * TILE_SIZE) << 8) | (x0 - stx * TILE_SIZE)); return true;
}

/* The pixels of a layer or an effect that has colours: averaged when zoomed out, as every other layer. */
static bool ensure_color_entry(CompGpu *cg, const Surface *s, int tx, int ty, int ox, int oy, GpuResEntry *e) {
	uint32_t op = e->op;
	bool off = ((ox | oy) & 255) != 0, ok = false;
	if (s->def[3] <= 0.0f && s->fmt.mode == MODE_RGB && s->fmt.sample == SAMPLE_U8 && s->fmt.alpha) {
		if (off) ok = ensure_shifted_quad(cg, s, tx, ty, ox, oy, e);
		else if (cg->cur_step > 1 && gpu_mip_ensure(cg->mip_cache, cg->res, cg->gen, s, tx - (ox >> 8), ty - (oy >> 8), cg->cur_step, e)) { e->flags |= CG_FLAG_MIP; ok = true; }
		e->op = op;
		if (ok || off) return ok;
	}
	return ensure_surface_tile_off(cg, s, tx, ty, ox, oy, false, NULL, &e->buf, &e->slot, NULL);
}

static bool ensure_shifted_g8_quad(CompGpu *cg, const Surface *s, int tx, int ty, int ox, int oy, const float *solid_rgb, GpuResEntry *e) {
	int x0 = tx * TILE_SIZE - ox, y0 = ty * TILE_SIZE - oy, stx = floor_div(x0, TILE_SIZE), sty = floor_div(y0, TILE_SIZE);
	uint32_t q[4] = { 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu }; bool any = false;
	for (int k = 0; k < 4; k++) {
		uint32_t b = 0, sl = 0; bool g8 = false;
		if (ensure_tile_resident(cg, s, stx + (k & 1), sty + (k >> 1), false, solid_rgb, &b, &sl, &g8) && g8) { q[k] = (b << 16) | sl; any = true; }
	}
	if (!any) return false;
	e->flags |= CG_FLAG_SHIFTED | CG_FLAG_SRC_G8; e->buf = q[0]; e->slot = q[1];
	e->pad[0] = q[2]; e->pad[1] = q[3]; e->pad[2] = (uint32_t)(((y0 - sty * TILE_SIZE) << 8) | (x0 - stx * TILE_SIZE));
	e->lut_idx = pack_rgb_f(solid_rgb); return true;
}

static bool ensure_solid_fx_entry(CompGpu *cg, const FxPlane *p, int tx, int ty, int ox, int oy, GpuResEntry *e) {
	bool off = ((ox | oy) & 255) != 0, g8 = false;
	if (off && p->pixels.def[0] <= 0.0f && p->pixels.fmt.mode == MODE_GRAYSCALE && p->pixels.fmt.sample == SAMPLE_U8 && !p->pixels.fmt.alpha)
		return ensure_shifted_g8_quad(cg, &p->pixels, tx, ty, ox, oy, p->solid_rgb, e);
	if (!ensure_surface_tile_off(cg, &p->pixels, tx, ty, ox, oy, false, p->solid_rgb, &e->buf, &e->slot, &g8)) return false;
	if (g8) { e->flags |= CG_FLAG_SRC_G8; e->pad[2] = pack_rgb_f(p->solid_rgb); }
	return true;
}

static void append_fx_planes(CompGpu *cg, const FxPlane *planes, int nplanes, float layer_op, int ox, int oy,
                             uint32_t flags, uint32_t mbuf, uint32_t mslot, int tx, int ty, int *nentries, bool shades_only) {
	for (int k = 0; k < nplanes; k++) {
		const FxPlane *p = &planes[k];
		if (shades_only && !p->shades_composite) continue;
		float op = fclamp(p->opacity * layer_op, 0.0f, 1.0f);
		if (op <= 0.0f || p->no_pixels) continue;
		GpuResEntry e = { GPU_OP_RASTER, 0, 0, (uint32_t)p->blend, op, flags | CG_FLAG_PLANE, mbuf, mslot, 0, { 0 } };
		if (!(p->is_solid ? ensure_solid_fx_entry(cg, p, tx, ty, ox, oy, &e) : ensure_color_entry(cg, &p->pixels, tx, ty, ox, oy, &e))) {
			if (p->pixels.def[p->is_solid ? 0 : 3] > 0.0f) cg->miss = true;
			continue;
		}
		push_entry(cg, nentries, &e);
	}
}

static void append_interior_pass(CompGpu *cg, const Layer *l, int tx, int ty, int *nentries, bool grp_filter, bool want_grp) {
	const FxStack *st = l->fx_stack;
	for (int k = 0; k < st->nover; k++) {
		const FxPlane *p = &st->over[k];
		float op = fclamp(p->opacity, 0.0f, 1.0f);
		if (p->shades_composite || op <= 0.0f || (grp_filter && p->in_interior_group != want_grp)) continue;
		GpuResEntry e = { GPU_OP_INTERIOR_PLANE, 0, 0, (uint32_t)p->blend, op, 0, 0, 0, 0, { 0 } };
		if (p->no_pixels) { float c[4] = { p->solid_rgb[0], p->solid_rgb[1], p->solid_rgb[2], 1.0f }; e.flags = CG_FLAG_SOLID; e.buf = pack_rgba_f(c); e.pad[1] = 1u; }
		else if (!(p->is_solid ? ensure_solid_fx_entry(cg, p, tx, ty, l->ox, l->oy, &e) : ensure_color_entry(cg, &p->pixels, tx, ty, l->ox, l->oy, &e))) {
			if (p->pixels.def[p->is_solid ? 0 : 3] > 0.0f) cg->miss = true;
			continue;
		}
		push_entry(cg, nentries, &e);
	}
}

static void append_interior(CompGpu *cg, const Layer *l, uint32_t flags, uint32_t mbuf, uint32_t mslot, int tx, int ty, int *nentries) {
	float fill = fclamp(l->fill_opacity, 0.0f, 1.0f);
	bool grp_fill = l->blend_interior && fill < 1.0f;
	GpuResEntry b = { GPU_OP_INTERIOR_BEGIN, 0 };
	b.opacity = grp_fill ? 1.0f : fill;
	if (!ensure_color_entry(cg, &l->pixels, tx, ty, l->ox, l->oy, &b)) { b.flags = CG_FLAG_SOLID; b.buf = pack_rgba_f(l->pixels.def); }
	push_entry(cg, nentries, &b);
	if (grp_fill) {
		append_interior_pass(cg, l, tx, ty, nentries, true, true);
		GpuResEntry sc = { GPU_OP_INTERIOR_SCALE, 0, 0, 0, fill, 0, 0, 0, 0, { 0 } };
		push_entry(cg, nentries, &sc);
		append_interior_pass(cg, l, tx, ty, nentries, true, false);
	} else append_interior_pass(cg, l, tx, ty, nentries, false, false);
	GpuResEntry f = { GPU_OP_INTERIOR_END, 0, 0, (uint32_t)l->blend, l->opacity, flags, mbuf, mslot, 0, { 0 } };
	push_entry(cg, nentries, &f);
	append_fx_planes(cg, l->fx_stack->over, l->fx_stack->nover, l->opacity, l->ox, l->oy, l->clipped ? CG_FLAG_CLIP : 0u, 0, 0, tx, ty, nentries, true);
}

static void push_base_reset(CompGpu *cg, int *nentries) { GpuResEntry e = { GPU_OP_ADJUST_1D, 0 }; push_entry(cg, nentries, &e); }
static void push_empty_base(CompGpu *cg, const Layer *l, int *nentries) {
	if (l->clipped || !cg->cur_need_base) return;
	GpuResEntry e = { GPU_OP_FILL_SOLID, 0, 0, 0, 0.0f, CG_FLAG_SOLID, 0, 0, 0, { 0 } };
	push_entry(cg, nentries, &e);
}

static void push_layer_entry(CompGpu *cg, const Layer *l, int *nentries, const GpuResEntry *e) {
	if (l->knockout != 0) { GpuResEntry ke = *e; ke.opacity = l->opacity; ke.flags = (ke.flags & ~CG_FLAG_BLEND_IF) | (l->knockout == 1 ? CG_FLAG_KO_SHALLOW : CG_FLAG_KO_DEEP); push_entry(cg, nentries, &ke); if (e->opacity <= 0.0f) return; }
	push_entry(cg, nentries, e);
}
static void append_layer_entry(CompGpu *cg, const Document *d, const Layer *l, int tx, int ty, int *nentries) {
	if (!l->visible || (l->opacity <= 0.0f && !cg->cur_need_base)) return;
	if (l->kind != LAYER_GROUP && l->kind != LAYER_ADJUSTMENT) layer_ensure_loaded(l);
	uint32_t mbuf = 0, mslot = 0, flags = l->clipped ? CG_FLAG_CLIP : 0u;
	bool has_fx = l->fx && l->fx->on && l->opacity > 0.0f && l->fx_stack && (l->fx_stack->next > 0 || l->fx_stack->nover > 0);
	if (l->has_mask && l->mask_enabled) {
		bool mg8 = false;
		if ((l->ox & 255) == 0 && (l->oy & 255) == 0 && l->mask.fmt.mode == MODE_GRAYSCALE && l->mask.fmt.sample == SAMPLE_U8 && !l->mask.fmt.alpha) {
			Tile *mt = surface_tile_get(&l->mask, tx - (l->ox >> 8), ty - (l->oy >> 8));
			if (mt && !(cg->cur_step >= MINI_STEP && tile_is_deferred(mt))) { TileMeta tm; tile_meta_get(&l->mask, mt, &tm); if (tm.uniform && tm.uniform_px[0] == 255u) goto mask_done;
				if (tm.uniform && tm.uniform_px[0] == 0u && (!has_fx || l->mask_hides_fx)) { if (l->kind == LAYER_ADJUSTMENT) { if (!l->clipped) push_base_reset(cg, nentries); } else push_empty_base(cg, l, nentries); return; } }
		}
		if (ensure_surface_tile_off(cg, &l->mask, tx, ty, l->ox, l->oy, true, NULL, &mbuf, &mslot, &mg8))
			flags |= CG_FLAG_MASK | (mg8 ? CG_FLAG_MASK_G8 : 0u);
		else if (l->mask.def[0] <= 0.0f && (!has_fx || l->mask_hides_fx)) {
			if (l->kind == LAYER_ADJUSTMENT) { if (!l->clipped) push_base_reset(cg, nentries); }
			else push_empty_base(cg, l, nentries);
			return;
		} else if (l->mask.def[0] < 1.0f) { cg->miss = true; return; }
	}
mask_done:;
	uint32_t fx_flags = (l->clipped ? CG_FLAG_CLIP : 0u) | (l->mask_hides_fx ? (flags & (CG_FLAG_MASK | CG_FLAG_MASK_G8)) : 0u);
	if (has_fx && l->fx_stack->next > 0)
		append_fx_planes(cg, l->fx_stack->ext, l->fx_stack->next, l->opacity, l->ox, l->oy, fx_flags, mbuf, mslot, tx, ty, nentries, false);
	if (has_fx && l->kind != LAYER_FILL && l->kind != LAYER_ADJUSTMENT && compose_fx_use_isolated(l)) {
		append_interior(cg, l, flags, mbuf, mslot, tx, ty, nentries);
		return;
	}
	GpuResEntry e = { 0, 0, 0, (uint32_t)l->blend, l->opacity * l->fill_opacity, flags, mbuf, mslot, 0, { 0 } };
	if (!layer_blend_if_is_default(l) && l->kind != LAYER_GROUP && l->kind != LAYER_ADJUSTMENT) {
		e.flags |= CG_FLAG_BLEND_IF; uint32_t p[8];
		for (int c = 0; c < 4; c++) { memcpy(&p[c * 2], l->blend_if[c], 4); memcpy(&p[c * 2 + 1], l->blend_if[c] + 4, 4); }
		GpuResEntry be = { GPU_OP_BIF, p[0], p[1], p[2], 0.0f, 0u, p[3], p[4], p[5], { p[6], p[7], 0u } };
		push_entry(cg, nentries, &be);
	}
	if (l->kind == LAYER_ADJUSTMENT) {
		if (l->adjust.kind == ADJ_THRESHOLD) { e.op = GPU_OP_ADJUST_THRESHOLD; e.pad[0] = (uint32_t)iclamp((int)floorf(l->adjust.threshold * 255.0f + 0.5f), 0, 255); }
		else {
			uint32_t idx = 0; bool is_3d = false, hit = false;
			int slot_i = (int)(l->id & 1023u);
			if (cg->lut_cap > slot_i && cg->lut_id[slot_i] == l->id && cg->lut_gen[slot_i] == l->gen) {
				idx = cg->lut_idx[slot_i]; is_3d = cg->lut_3d[slot_i] != 0;
				if (idx < CG_LUT_SLOTS && cg->luts[idx].used && cg->luts[idx].is_3d == is_3d) { cg->luts[idx].sync_gen = cg->gen; hit = true; }
			}
			if (!hit) {
				idx = compose_gpu_ensure_lut(cg->res, cg->luts, cg->gen, l, &is_3d, &cg->miss);
				if (!cg->miss && cg->lut_cap > slot_i) { cg->lut_id[slot_i] = l->id; cg->lut_gen[slot_i] = l->gen; cg->lut_idx[slot_i] = idx; cg->lut_3d[slot_i] = is_3d ? 1 : 0; }
			}
			e.lut_idx = idx; e.op = is_3d ? GPU_OP_ADJUST_3D : GPU_OP_ADJUST_1D;
		}
		push_entry(cg, nentries, &e);
	} else if (l->kind == LAYER_FILL) {
		if (l->fill_kind == FILL_SOLID) { e.op = GPU_OP_FILL_SOLID; e.flags |= CG_FLAG_SOLID; e.buf = pack_rgba_f(l->fill_rgb); push_layer_entry(cg, l, nentries, &e); }
		else if (gpu_mip_fill_entry(cg->mip_cache, cg->res, cg->gen, d, l, tx, ty, cg->cur_step, &e)) push_layer_entry(cg, l, nentries, &e);
		else cg->miss = true;
	} else if (l->kind != LAYER_GROUP) {
		const GpuTfLayer *tfl = compose_gpu_tf_find(l->id);
		if (tfl) {
			if (!rect_is_empty(rect_isect(tfl->dst_bb, tile_rect(tx, ty)))) {
				e.op = GPU_OP_RASTER; e.flags |= CG_FLAG_WARP; e.buf = tfl->off; e.slot = (uint32_t)tfl->tw | ((uint32_t)tfl->th << 16);
				e.pad[0] = (uint32_t)tfl->src.x0; e.pad[1] = (uint32_t)tfl->src.y0; e.pad[2] = (uint32_t)rect_w(tfl->src) | ((uint32_t)rect_h(tfl->src) << 16);
				push_layer_entry(cg, l, nentries, &e);
			} else push_empty_base(cg, l, nentries);
		} else if (gpu_recipe_entry(cg->recipe_cache, cg->mip_cache, cg->res, cg->luts, cg->gen, l, tx, ty, cg->cur_step, &e)) {
			cg->plan_once = true; push_layer_entry(cg, l, nentries, &e);
		} else {
			uint32_t buf = 0, slot = 0; bool sh = ((l->ox & 255) != 0 || (l->oy & 255) != 0) && l->pixels.def[3] <= 0.0f;
			Tile *pt = (!sh && (l->ox & 255) == 0 && (l->oy & 255) == 0 && l->pixels.fmt.mode == MODE_RGB && l->pixels.fmt.sample == SAMPLE_U8 && l->pixels.fmt.alpha) ? surface_tile_get(&l->pixels, tx - (l->ox >> 8), ty - (l->oy >> 8)) : NULL;
			if (pt && !(cg->cur_step >= MINI_STEP && tile_is_deferred(pt))) { /* asking would compute it, here and now */
				TileMeta tm; tile_meta_get(&l->pixels, pt, &tm);
				if (tm.uniform) {
					if (tm.uniform_px[3] > 0u) { uint32_t pk; memcpy(&pk, tm.uniform_px, 4); e.op = GPU_OP_FILL_SOLID; e.flags |= CG_FLAG_SOLID; e.buf = pk; push_layer_entry(cg, l, nentries, &e); }
					else push_empty_base(cg, l, nentries);
					goto after_px;
				}
			}
			if (!sh && (l->ox & 255) == 0 && (l->oy & 255) == 0 && cg->cur_step > 1 && gpu_mip_ensure(cg->mip_cache, cg->res, cg->gen, &l->pixels, tx - (l->ox >> 8), ty - (l->oy >> 8), cg->cur_step, &e)) { e.flags |= CG_FLAG_MIP; push_layer_entry(cg, l, nentries, &e); }
			else if (sh ? ensure_shifted_quad(cg, &l->pixels, tx, ty, l->ox, l->oy, &e) : ensure_surface_tile_off(cg, &l->pixels, tx, ty, l->ox, l->oy, false, NULL, &buf, &slot, NULL)) { if (!sh) { e.op = GPU_OP_RASTER; e.buf = buf; e.slot = slot; } push_layer_entry(cg, l, nentries, &e); }
			else if (!l->pixels.fmt.alpha || l->pixels.def[3] > 0.0f) { float dc[4] = { l->pixels.def[0], l->pixels.def[1], l->pixels.def[2], l->pixels.fmt.alpha ? l->pixels.def[3] : 1.0f }; e.op = GPU_OP_FILL_SOLID; e.flags |= CG_FLAG_SOLID; e.buf = pack_rgba_f(dc); push_layer_entry(cg, l, nentries, &e); }
			else push_empty_base(cg, l, nentries);
		}
after_px:;
	}
	if (has_fx && l->fx_stack->nover > 0) append_fx_planes(cg, l->fx_stack->over, l->fx_stack->nover, l->opacity, l->ox, l->oy, fx_flags, mbuf, mslot, tx, ty, nentries, false);
}

static bool tile_needs_cpu(const CompGpu *cg, const Document *d, int from, uint64_t tbit) {
	for (int k = 0; k < cg->tree.ncpu_layers; k++) {
		int i = cg->tree.cpu_layers[k];
		if (i < from && d->layers[i]->parent_id == 0) continue;
		if ((cg->tree.layer_mask[i] & tbit) != 0ULL) return true;
	}
	return false;
}

static void append_layer_list(CompGpu *cg, const Document *d, int pslot, int start_idx, int end_idx,
                              int tx, int ty, uint64_t tbit, int *nentries, int depth) {
	if (depth >= 8) { cg->miss = true; return; }
	bool base_visible = false;
	for (int k = cg->tree.kid_start[pslot]; k < cg->tree.kid_start[pslot + 1]; k++) {
		int i = cg->tree.kid_list[k];
		if (i < start_idx) continue;
		if (pslot == 0 && i >= end_idx) break;
		const Layer *l = d->layers[i];
		if (!l->clipped) base_visible = l->visible;
		if (!l->visible || (l->clipped && !base_visible) || (cg->tree.layer_mask[i] & tbit) == 0ULL || compose_gpu_tf_hidden(l->id)) continue;
		cg->cur_need_base = cg->tree.need_base ? cg->tree.need_base[i] != 0 : true;
		if (l->kind == LAYER_GROUP) {
			const GpuTfLayer *gtf = compose_gpu_tf_find(l->id); if (gtf) { if (!rect_is_empty(rect_isect(gtf->dst_bb, tile_rect(tx, ty)))) { GpuResEntry ge = { GPU_OP_RASTER, gtf->off, (uint32_t)gtf->tw | ((uint32_t)gtf->th << 16), (uint32_t)(l->blend == BLEND_PASS_THROUGH ? BLEND_NORMAL : l->blend), l->opacity * l->fill_opacity, CG_FLAG_WARP | (l->clipped ? CG_FLAG_CLIP : 0u), 0, 0, 0, { (uint32_t)gtf->src.x0, (uint32_t)gtf->src.y0, (uint32_t)rect_w(gtf->src) | ((uint32_t)rect_h(gtf->src) << 16) } }; push_layer_entry(cg, l, nentries, &ge); } continue; }
			bool has_fx = l->fx && l->fx->on && l->opacity > 0.0f && l->fx_stack && (l->fx_stack->next + l->fx_stack->nover > 0);
			bool pass = (l->blend == BLEND_PASS_THROUGH) && !has_fx, mask_zero = false;
			uint32_t mbuf = 0, mslot = 0, flags = (l->clipped ? CG_FLAG_CLIP : 0u) | (pass ? CG_FLAG_PASS : 0u);
			if (l->has_mask && l->mask_enabled) {
				bool mg8 = false; if (ensure_surface_tile_off(cg, &l->mask, tx, ty, l->ox, l->oy, true, NULL, &mbuf, &mslot, &mg8)) flags |= CG_FLAG_MASK | (mg8 ? CG_FLAG_MASK_G8 : 0u);
				else if (l->mask.def[0] <= 0.0f) { if (!has_fx || l->mask_hides_fx) { if (!pass) push_empty_base(cg, l, nentries); else if (!l->clipped) push_base_reset(cg, nentries); continue; } mask_zero = true; }
				else if (l->mask.def[0] < 1.0f) { cg->miss = true; return; }
			}
			uint32_t fx_flags = (l->clipped ? CG_FLAG_CLIP : 0u) | (l->mask_hides_fx ? (flags & (CG_FLAG_MASK | CG_FLAG_MASK_G8)) : 0u);
			if (has_fx && l->fx_stack->next > 0) append_fx_planes(cg, l->fx_stack->ext, l->fx_stack->next, l->opacity, l->ox, l->oy, fx_flags, mbuf, mslot, tx, ty, nentries, false);
			if (!mask_zero) {
				uint32_t gbuf = 0, gslot = 0; uint64_t gstamp = 0; bool gup = false;
				uint32_t gtag = 0x40000000u | (((uint32_t)(ty & 0x3FFF)) << 14) | ((uint32_t)(tx & 0x3FFF)); /* one slot per (group, tile); no frozen tiles during an edit (they may be stale) */
				if (!has_fx && l->knockout == 0 && gpu_graph_lookup(cg->graph, i, tx, ty, cg->cur_step, cg->gen, &gbuf, &gslot, NULL)) { GpuResEntry ge = { GPU_OP_RASTER, gbuf, gslot, (uint32_t)(pass ? BLEND_NORMAL : l->blend), l->opacity * l->fill_opacity, flags & ~CG_FLAG_PASS, mbuf, mslot, 0, { 0 } }; push_entry(cg, nentries, &ge); continue; }
				if (!pass && !has_fx && l->knockout == 0 && !CPHOTO_SW(CPHOTO_GRAPH) && cg->cur_cache && !cg->cur_cache->edit_active && gpu_frozen_group_unpack(&cg->cur_cache->tree, l->id, tx, ty, &gstamp, cg->tile_scratch) && slot_cache_acquire(cg, (const Tile *)(uintptr_t)(l->id | (1ULL << 62)), gstamp, gtag, false, &gbuf, &gslot, NULL, &gup)) { if (gup) plat_gpu_res_upload_tile(cg->res, gbuf, gslot, cg->tile_scratch); GpuResEntry ge = { GPU_OP_RASTER, gbuf, gslot, (uint32_t)l->blend, l->opacity * l->fill_opacity, flags, mbuf, mslot, 0, { 0 } }; push_entry(cg, nentries, &ge); continue; }
				int before_beg = *nentries; GpuResEntry beg = { GPU_OP_GROUP_BEGIN, 0, 0, 0, 0.0f, pass ? CG_FLAG_PASS : 0u, 0, 0, 0, { 0 } }; push_entry(cg, nentries, &beg);
				int after_beg = *nentries; append_layer_list(cg, d, i + 1, 0, d->nlayers, tx, ty, tbit, nentries, depth + 1);
				cg->cur_need_base = cg->tree.need_base ? cg->tree.need_base[i] != 0 : true;
				if (*nentries == after_beg) { *nentries = before_beg; if (!pass) push_empty_base(cg, l, nentries); else if (!l->clipped && cg->cur_need_base) push_base_reset(cg, nentries); }
				else {
					GpuResEntry end = { GPU_OP_GROUP_END, 0, 0, (uint32_t)l->blend, l->opacity * l->fill_opacity, flags, mbuf, mslot, 0, { 0 } }; push_entry(cg, nentries, &end);
					if (pass && !l->clipped && cg->cur_need_base) { GpuResEntry ib = { GPU_OP_GROUP_BEGIN, 0, 0, 0, 0.0f, 0u, 0, 0, 0, { 0 } }, ie = { GPU_OP_PASS_BASE_END, 0, 0, 0, 1.0f, flags & (CG_FLAG_MASK | CG_FLAG_MASK_G8), mbuf, mslot, 0, { 0 } }; push_entry(cg, nentries, &ib); append_layer_list(cg, d, i + 1, 0, d->nlayers, tx, ty, tbit, nentries, depth + 1); push_entry(cg, nentries, &ie); }
				}
			} else if (!pass) push_empty_base(cg, l, nentries);
			if (has_fx && l->fx_stack->nover > 0 && !mask_zero) append_fx_planes(cg, l->fx_stack->over, l->fx_stack->nover, l->opacity, l->ox, l->oy, fx_flags, mbuf, mslot, tx, ty, nentries, false);
		} else { uint32_t rb = 0, rs = 0; int skip_k = -1; if (pslot == 0 && gpu_graph_lookup(cg->graph, i, tx, ty, cg->cur_step, cg->gen, &rb, &rs, &skip_k) && skip_k >= k && skip_k < cg->tree.kid_start[1] && cg->tree.kid_list[skip_k] < end_idx) { GpuResEntry re = { GPU_OP_RASTER, rb, rs, (uint32_t)BLEND_NORMAL, 1.0f, 0u, 0, 0, 0, { 0 } }; push_entry(cg, nentries, &re); k = skip_k; continue; } append_layer_entry(cg, d, l, tx, ty, nentries); }
	}
}

static int find_opaque_top_start(const CompGpu *cg, const Document *d, int from, int tx, int ty, uint64_t tbit) {
	for (int k = cg->tree.kid_start[1] - 1; k >= cg->tree.kid_start[0]; k--) {
		int i = cg->tree.kid_list[k];
		if (i <= from) break;
		if ((cg->tree.layer_mask[i] & tbit) == 0ULL) continue;
		const Layer *l = d->layers[i];
		if (!l->visible || l->clipped || (l->has_mask && l->mask_enabled) || !layer_blend_if_is_default(l) || l->knockout != 0) continue;
		if ((l->blend != BLEND_NORMAL && l->blend != BLEND_PASS_THROUGH) || l->opacity < 1.0f || l->fill_opacity < 1.0f) continue;
		if (l->ox != 0 || l->oy != 0 || l->xf.active || l->kind == LAYER_GROUP || l->kind == LAYER_ADJUSTMENT || compose_gpu_tf_find(l->id) || compose_gpu_tf_hidden(l->id)) continue;
		if (l->fx && l->fx->on && l->fx_stack && (l->fx_stack->next + l->fx_stack->nover > 0)) continue;
		if (l->kind == LAYER_FILL) { if (l->fill_kind == FILL_SOLID && l->fill_rgb[3] >= 1.0f) return i; continue; }
		layer_ensure_loaded(l);
		if (l->pixels.def[3] >= 1.0f) return i;
		Tile *pt = surface_tile_get(&l->pixels, tx, ty);
		if (pt && !(cg->cur_step >= GPU_RECIPE_MIN_STEP && tile_is_deferred(pt))) { TileMeta tm; tile_meta_get(&l->pixels, pt, &tm); if (tm.opaque) return i; }
	}
	return from;
}

static bool cp_alloc_cb(void *ctx, uint32_t *ob, uint32_t *os) { return alloc_pool_slot((CompGpu *)ctx, ob, os, false); }

static bool ensure_cp_slot(CompGpu *cg, int row, int t, uint32_t *out_buf, uint32_t *out_slot) {
	if (!cg->cp_cache || row < 0 || row >= CG_CP_SLOTS || cg->cp_tw <= 0) return false;
	return gpu_cp_acquire(cg->cp_cache, cg->res, row, 0, t % cg->cp_tw, t / cg->cp_tw, out_buf, out_slot, cp_alloc_cb, cg);
}

static void init_tile_states(CompGpu *cg, const Document *d, const uint32_t *dirty_tiles, int ndirty, int tw, int nt, int from, int limit, int step, int *ncpu, int *nhits) {
	*ncpu = 0; *nhits = 0;
	bool cuts_ready = false;
	for (int k = 0; k < ndirty && !compose_gpu_thread_cancelled(); k++) {
		TileSyncState *ts = &cg->tstate[k]; memset(ts, 0, sizeof *ts);
		uint32_t tidx = dirty_tiles[k];
		if ((int)tidx >= nt) { ts->done = true; continue; }
		int tx = (int)(tidx % (uint32_t)tw), ty = (int)(tidx / (uint32_t)tw);
		uint64_t tbit = ndirty <= 64 ? (1ULL << k) : ~0ULL;
		if (tile_needs_cpu(cg, d, from, tbit)) {
			cg->cpu_jobs[(*ncpu)++] = (GpuCpuJob){ tx, ty, 0, d->nlayers, step, tidx, true }; PC_COUNT(C_GPU_TILE_CPU, 1);
			cg->late_cpu[k] = 2; ts->done = true; continue;
		}
		PC_ZONE_BEGIN_ID(zo, "gpu.opaque_top", CAT_UI); int opq = find_opaque_top_start(cg, d, from, tx, ty, tbit); PC_ZONE_END_ID(zo); int best_li = opq; gpu_graph_seed_tile(cg->graph, tx, ty, step, cg->gen, &best_li, &ts->buf, &ts->slot, &ts->has_seed);
		if (cg->cp_cache) {
			uint32_t cb = 0, cs = 0;
			if (from > 0 && best_li <= from && !CPHOTO_SW(CPHOTO_GPU_NO_PREFIX_CACHE) &&
				gpu_cp_lookup(cg->cp_cache, CG_CP_PART, 0, tx, ty, cg->part_fp, (uint8_t)step, &cb, &cs))
				{ best_li = from; ts->buf = cb; ts->slot = cs; ts->has_seed = true; (*nhits)++; }
			for (int c = 0; c < cg->ncps; c++) if (cg->cp_hi[c] < limit && cg->cp_hi[c] > best_li &&
				gpu_cp_lookup(cg->cp_cache, c, 0, tx, ty, cg->cp_fp[c], (uint8_t)step, &cb, &cs))
				{ best_li = cg->cp_hi[c]; ts->buf = cb; ts->slot = cs; ts->has_seed = true; }
			if (cg->dyn_hi < limit && cg->dyn_hi > best_li &&
				gpu_cp_lookup(cg->cp_cache, CG_CP_DYN, 0, tx, ty, cg->dyn_fp, (uint8_t)step, &cb, &cs))
				{ best_li = cg->dyn_hi; ts->buf = cb; ts->slot = cs; ts->has_seed = true; }
		}
		ts->cur_li = best_li;
		if (!ts->has_seed && from > 0 && best_li <= from) {
			PC_COUNT(C_GPU_TILE_PREFIX, 1); GpuCpuJob *job = &cg->cpu_jobs[(*ncpu)++]; *job = (GpuCpuJob){ tx, ty, 0, from, step, tidx, false };
			if (ndirty > 64) continue;
			if (!cuts_ready) { compose_below_cuts(cg, d); cuts_ready = true; }
			compose_below_parts(cg, d, job, tbit); }
	}
}

bool compose_gpu_upload_render_tile(CompGpu *cg, const GpuCpuJob *job, int step, uint64_t part_fp, const uint8_t *rgba) { /* rgba NULL: can it land? */
	if (!cg || !cg->res || !job) return false;
	if (job->is_full) { if (rgba) { view_tiles_upload_cpu_doc(cg->vpool, cg->res, job->tile_idx, step, rgba); compose_look_gpu_forget(cg->look_pre_step, cg->look_pre_nt, &job->tile_idx, 1); } return true; }
	uint32_t buf = 0, slot = 0;
	bool cp_ok = !CPHOTO_SW(CPHOTO_GPU_NO_PREFIX_CACHE) && ensure_cp_slot(cg, CG_CP_PART, (int)job->tile_idx, &buf, &slot);
	if (!cp_ok || !rgba) return cp_ok; /* never a temp slot: it was not freed, and nothing seeds from it */
	plat_gpu_res_upload_tile(cg->res, buf, slot, rgba);
	gpu_cp_commit(cg->cp_cache, CG_CP_PART, 0, (int)job->tile_idx % cg->cp_tw, (int)job->tile_idx / cg->cp_tw, part_fp, (uint8_t)step); return true;
}

static void upload_cpu_results(CompGpu *cg, CompCache *c, const Document *d, const uint32_t *dirty_tiles, int ndirty, int from, int step, int ncpu) {
	if (ncpu <= 0) return;
	PC_ZONE_BEGIN("gpu.cpu_jobs", CAT_UI);
	if (compose_gpu_tf_note_cpu(d, cg->cpu_jobs, ncpu)) { PC_ZONE_END(); return; }
	uint8_t *rgba = NULL;
	if (c && CPHOTO_SW(CPHOTO_RENDER_THREAD)) { /* it takes jobs [0, na); a prefix with no CG_CP_PART slot stays here */
		int na = render_thread_submit_missing(cg, d, cg->cpu_jobs, ncpu, from, step, cg->part_fp);
		for (int j = 0; j < na; j++) for (int k = 0; k < ndirty; k++) if (dirty_tiles[k] == cg->cpu_jobs[j].tile_idx) cg->tstate[k].done = true;
		memmove(cg->cpu_jobs, cg->cpu_jobs + na, (size_t)(ncpu - na) * sizeof(GpuCpuJob)); ncpu -= na;
		if (ncpu <= 0) { PC_ZONE_END(); return; }
	}
	rgba = (uint8_t *)pc_alloc((size_t)ncpu * TILE_SIZE * TILE_SIZE * 4u, MEM_SCRATCH); compose_gpu_run_cpu_jobs(c, d, cg->cpu_jobs, ncpu, rgba);
	if (compose_gpu_thread_late(compose_gpu_thread_ticket())) ncpu = 0; /* it stopped half way */
	for (int j = 0; j < ncpu; j++) {
		const uint8_t *tile = rgba + (size_t)j * TILE_SIZE * TILE_SIZE * 4u;
		uint32_t tidx = cg->cpu_jobs[j].tile_idx;
		if (cg->cpu_jobs[j].is_full) { view_tiles_upload_cpu_doc(cg->vpool, cg->res, tidx, step, tile); continue; }
		uint32_t buf = 0, slot = 0;
		bool cp_ok = !CPHOTO_SW(CPHOTO_GPU_NO_PREFIX_CACHE) && ensure_cp_slot(cg, CG_CP_PART, (int)tidx, &buf, &slot);
		if (!cp_ok && !alloc_temp_slot(cg, &buf, &slot)) { /* no room for the seed: the late pass composes the whole tile */
			for (int k = 0; k < ndirty; k++) if (dirty_tiles[k] == tidx) { cg->late_cpu[k] = 1; cg->tstate[k].done = true; } continue; }
		plat_gpu_res_upload_tile(cg->res, buf, slot, tile);
		if (cp_ok) gpu_cp_commit(cg->cp_cache, CG_CP_PART, 0, (int)tidx % cg->cp_tw, (int)tidx / cg->cp_tw, cg->part_fp, (uint8_t)step);
		for (int k = 0; k < ndirty; k++) if (dirty_tiles[k] == tidx && !cg->tstate[k].done) {
			cg->tstate[k].cur_li = from; cg->tstate[k].buf = buf; cg->tstate[k].slot = slot; cg->tstate[k].has_seed = true;
		}
	}
	pc_free(rgba); PC_ZONE_END();
}

static int build_milestones(const CompGpu *cg, int nlayers, SyncMilestone *ms) {
	int nm = 0;
	if (cg->cur_step > 1) nm = 0; /* a view tile holds many canvas tiles: no slot can keep what one looked like half way */
	else if (cg->dyn_hi > 0 && cg->dyn_hi < nlayers) {
		for (int c = 0; c < cg->ncps && cg->cp_hi[c] < cg->dyn_hi; c++) ms[nm++] = (SyncMilestone){ cg->cp_hi[c], c, cg->cp_fp[c] };
		ms[nm++] = (SyncMilestone){ cg->dyn_hi, CG_CP_DYN, cg->dyn_fp };
	} else if (cg->last_changed_k < 0) {
		for (int c = 0; c < cg->ncps && cg->cp_hi[c] < nlayers; c++) ms[nm++] = (SyncMilestone){ cg->cp_hi[c], c, cg->cp_fp[c] };
	}
	ms[nm++] = (SyncMilestone){ nlayers, -1, 0 }; return nm;
}

static bool run_milestone_pass(CompGpu *cg, const Document *d, const uint32_t *dirty_tiles, int ndirty,
                               int tw, int step, const SyncMilestone *m, bool final_pass) {
	if (m->cp_row >= 0) {
		uint32_t db = 0, ds = 0;
		for (int k = 0; k < ndirty; k++) {
			TileSyncState *ts = &cg->tstate[k];
			if (ts->done || ts->cur_li >= m->hi) continue;
			if (!ensure_cp_slot(cg, m->cp_row, (int)dirty_tiles[k], &db, &ds)) return true;
		}
	}
	PC_ZONE_BEGIN("gpu.milestone", CAT_UI);
	int nentries = 0, nb = 0, temp_base = cg->ntemps; gpu_recipe_batch(cg->recipe_cache);
	if (!cg->plan_cache) cg->plan_cache = gpu_plan_cache_create();
	uint64_t doc_fp = (d->nlayers > 0 && cg->prefix_fp) ? cg->prefix_fp[d->nlayers - 1] : 0ULL;
	uint64_t slot_ep = /* step, mip and graph epochs: the cached entry lists name mip and graph slots, chosen by step */ ((uint64_t)cg->cur_step << 56) ^ (gpu_mip_epoch(cg->mip_cache) * 0xD6E8FEB86659FD93ULL) ^ (gpu_graph_epoch(cg->graph) * 0x94D049BB133111EBULL), pass_fp = (doc_fp ^ slot_ep ^ cg->doc_id ^ (cg->evict_gen * 0x9E3779B97F4A7C15ULL) ^ ((uint64_t)cg->pool_id << 32) ^ (compose_gpu_tf_ver() * 0xBF58476D1CE4E5B9ULL) ^ ((uint64_t)m->hi << 48)) | 1ULL;
	gpu_prefetch_tiles(cg, d, dirty_tiles, ndirty, tw, step, m->hi, final_pass);
	plat_gpu_res_upload_begin(cg->res);
	for (int k = 0; k < ndirty && !compose_gpu_thread_cancelled(); k++) {
		TileSyncState *ts = &cg->tstate[k];
		if (ts->done || (!final_pass && ts->cur_li >= m->hi)) continue;
		uint32_t tidx = dirty_tiles[k]; int tx = (int)(tidx % (uint32_t)tw), ty = (int)(tidx / (uint32_t)tw), start = nentries, temp_k = cg->ntemps;
		uint64_t pkey = (pass_fp ^ ((uint64_t)(uint32_t)ts->cur_li * 0x517CC1B727220A95ULL) ^ (ts->has_seed ? (((uint64_t)ts->buf << 20) ^ ts->slot ^ 0x10000000000ULL) : 0ULL)) | 1ULL;
		const GpuResEntry *ce = NULL; int cn = 0;
		if (gpu_plan_cache_get(cg->plan_cache, tidx, pkey, &ce, &cn)) {
			if (nentries + cn > cg->entries_cap) cg->entries = (GpuResEntry *)grow_cache_buf(cg->entries, &cg->entries_cap, nentries + cn, 256, sizeof(GpuResEntry), nentries);
			if (cn > 0) memcpy(cg->entries + nentries, ce, (size_t)cn * sizeof(GpuResEntry));
			nentries += cn;
		} else {
			uint64_t tbit = ndirty <= 64 ? (1ULL << k) : ~0ULL; cg->miss = cg->plan_once = false;
			if (ts->has_seed) { GpuResEntry se = { GPU_OP_RASTER, ts->buf, ts->slot, (uint32_t)BLEND_NORMAL, 1.0f, 0, 0, 0, 0, { 0 } }; push_entry(cg, &nentries, &se); }
			append_layer_list(cg, d, 0, ts->cur_li, m->hi, tx, ty, tbit, &nentries, 0);
			if (cg->miss) { nentries = start; cg->late_cpu[k] = 1; ts->done = true; continue; }
			if (cg->ntemps == temp_k && !cg->plan_once) gpu_plan_cache_put(cg->plan_cache, tidx, pkey, cg->entries + start, nentries - start);
		}
		cg->ranges[nb] = (GpuResRange){ (uint32_t)start, (uint32_t)(nentries - start) }; cg->tlist_tmp[nb++] = (uint32_t)k;
	}
	plat_gpu_res_upload_end(cg->res);
	bool ok = true, canc = compose_gpu_thread_cancelled(), cp_only = (m->cp_row >= 0 && step == 1 && !final_pass);
	uint32_t scratch_base = cp_only ? view_tiles_need_slots(cg->vpool) : 0u;
	if (nb > 0 && !canc) {
		if (cp_only && !plat_gpu_res_ensure_pool(cg->res, scratch_base + (uint32_t)nb)) ok = false;
		if (ok) {
			uint32_t *tids = (uint32_t *)pc_alloc((size_t)nb * 2u * sizeof(uint32_t), MEM_SCRATCH), *oslots = tids + nb;
			for (int u = 0; u < nb; u++) {
				tids[u] = dirty_tiles[cg->tlist_tmp[u]];
				oslots[u] = cp_only ? (scratch_base + (uint32_t)u) : view_tiles_acquire_for_doc(cg->vpool, step, tids[u]);
			}
			ok = plat_gpu_res_compose_slots(cg->res, d->w, d->h, cg->entries, nentries, cg->ranges, nb, tids, oslots, nb, step);
			pc_free(tids);
		}
	}
	for (int i = temp_base; i < cg->ntemps; i++) plat_gpu_res_free_slot(cg->res, cg->temps[i].buf, cg->temps[i].slot);
	cg->ntemps = temp_base;
	if (ok && !canc && m->cp_row >= 0 && step == 1) {
		for (int u = 0; u < nb; u++) {
			int k = (int)cg->tlist_tmp[u]; uint32_t tidx = dirty_tiles[k], buf = 0, slot = 0;
			uint32_t os = cp_only ? (scratch_base + (uint32_t)u) : view_tiles_slot_for_doc(cg->vpool, 1, tidx);
			if (os == VIEW_TILE_NONE || !ensure_cp_slot(cg, m->cp_row, (int)tidx, &buf, &slot) || !plat_gpu_res_copy_out_to_pool(cg->res, os, buf, slot)) continue;
			gpu_cp_commit(cg->cp_cache, m->cp_row, 0, (int)tidx % tw, (int)tidx / tw, m->fp, (uint8_t)step);
			cg->tstate[k].buf = buf; cg->tstate[k].slot = slot; cg->tstate[k].has_seed = true; cg->tstate[k].cur_li = m->hi;
		}
	} else if (ok && !canc && final_pass) for (int u = 0; u < nb; u++) cg->tstate[cg->tlist_tmp[u]].done = true;
	PC_ZONE_END(); return ok;
}

bool compose_gpu_sync_view(CompGpu *cg, CompCache *c, const Document *d, const uint32_t *dirty_tiles, int ndirty, int step) {
	if (!cg || !cg->res || !d || ndirty <= 0 || !dirty_tiles) return false;
	PC_ZONE_BEGIN("gpu.sync", CAT_UI);
	cg->in_sync = true; cg->cur_cache = c; cg->cur_step = step;
	if (cg->doc_id != d->id || cg->doc_w != d->w || cg->doc_h != d->h) { compose_gpu_reset_doc(cg); cg->doc_id = d->id; cg->doc_w = d->w; cg->doc_h = d->h; cg->batch_dirty_gen = 0; cg->batch_nlayers = -1; }
	view_tiles_ensure_doc(cg->vpool, d->id, d->w, d->h);
	if (cg->lut_cap < 1024) {
		cg->lut_id = (uint64_t *)pc_calloc(1024, sizeof(uint64_t), MEM_CACHE); cg->lut_gen = (uint64_t *)pc_calloc(1024, sizeof(uint64_t), MEM_CACHE);
		cg->lut_idx = (uint32_t *)pc_calloc(1024, sizeof(uint32_t), MEM_CACHE); cg->lut_3d = (uint8_t *)pc_calloc(1024, 1, MEM_CACHE); cg->lut_cap = 1024;
	}
	cg->gen++;
	uint64_t fkey = c ? c->gpu_dirty_gen : cg->frame_key; bool same_frame = fkey != 0 && fkey == cg->batch_dirty_gen && d->nlayers == cg->batch_nlayers;
	int old_route = cg->route, old_prefix = cg->prefix_end; if (!same_frame || cg->route_step != step) choose_route_cached(cg, d, step); bool route_moved = cg->route != old_route || cg->prefix_end != old_prefix; /* a zoom bumps no dirty gen, but its step can move the prefix */
	PC_ZONE_BEGIN_ID(z_tgt, "gpu.ensure_target", CAT_UI); bool tgt_ok = cg->route != GPU_ROUTE_CPU && plat_gpu_res_ensure_pool(cg->res, view_tiles_need_slots(cg->vpool)); PC_ZONE_END_ID(z_tgt);
	if (!tgt_ok) { cg->in_sync = false; PC_ZONE_END(); return false; }
	if (!same_frame) { PC_ZONE_BEGIN_ID(zt, "gpu.tree", CAT_UI); compose_gpu_build_tree(&cg->tree, d); PC_ZONE_END_ID(zt); }
	int tw = (d->w + TILE_SIZE - 1) / TILE_SIZE, th = (d->h + TILE_SIZE - 1) / TILE_SIZE, nt = tw * th; gpu_graph_sync(cg->graph, d, &cg->tree, same_frame);
	PC_ZONE_BEGIN_ID(zp, "gpu.plan_cp", CAT_UI); if (!same_frame) gpu_track_changes(cg, d, tw);
	int from = gpu_split_at(cg, d, dirty_tiles, ndirty, step, !same_frame);
	if (!same_frame || route_moved || from != cg->split.plan_from) { gpu_plan_checkpoints(cg, d, from); cg->batch_dirty_gen = fkey; cg->batch_nlayers = d->nlayers; }
	PC_ZONE_END_ID(zp);
	int mask_from = 0, look_li = compose_look_top_gpu_idx(d), limit = look_li >= 0 ? look_li : d->nlayers;
	if (cg->dyn_hi > 0 && cg->dyn_hi < limit && cg->cp_cache && ndirty <= 64 && cg->tree.ncpu_layers == 0) {
		bool all_cp = true;
		for (int k = 0; k < ndirty && all_cp; k++) {
			uint32_t ti = dirty_tiles[k], cb = 0, cs = 0;
			if (!gpu_cp_lookup(cg->cp_cache, CG_CP_DYN, 0, (int)(ti % (uint32_t)tw), (int)(ti / (uint32_t)tw), cg->dyn_fp, (uint8_t)step, &cb, &cs)) all_cp = false;
		}
		if (all_cp) mask_from = cg->dyn_hi;
	}
	if (!compose_gpu_tf_snap_bound()) compose_gpu_xf_sync(cg, d); PC_ZONE_BEGIN_ID(zm, "gpu.masks", CAT_UI); compose_gpu_build_masks(&cg->tree, d, dirty_tiles, ndirty, tw, th, mask_from); PC_ZONE_END_ID(zm);
	PC_ZONE_BEGIN_ID(zl, "gpu.luts", CAT_UI); compose_gpu_prebake_luts(cg->res, cg->luts, cg->gen, d, &cg->tree); PC_ZONE_END_ID(zl);
	if (ndirty > cg->sync_cap) {
		int nc = ndirty < 64 ? 64 : ndirty * 2;
		pc_free(cg->tstate); pc_free(cg->late_cpu); pc_free(cg->cpu_jobs);
		cg->tstate = (TileSyncState *)pc_alloc((size_t)nc * sizeof(TileSyncState), MEM_CACHE);
		cg->late_cpu = (uint8_t *)pc_alloc((size_t)nc, MEM_CACHE);
		cg->cpu_jobs = (GpuCpuJob *)pc_alloc((size_t)nc * sizeof(GpuCpuJob), MEM_CACHE);
		cg->sync_cap = nc;
	}
	cg->ranges = (GpuResRange *)grow_cache_buf(cg->ranges, &cg->ranges_cap, ndirty, 256, sizeof(GpuResRange), 0);
	cg->tlist_tmp = (uint32_t *)grow_cache_buf(cg->tlist_tmp, &cg->tlist_cap, ndirty, 256, sizeof(uint32_t), 0);
	memset(cg->late_cpu, 0, (size_t)ndirty);
	int ncpu = 0, nhits = 0;
	render_thread_upload_ready(cg, d, dirty_tiles, ndirty, from, step, cg->part_fp); PC_ZONE_BEGIN_ID(zy, "gpu.mips_prepare", CAT_UI); gpu_mip_prepare(cg->mip_cache, cg->res, cg->pool_id, cg->gen, d, cg->tree.layer_mask, dirty_tiles, ndirty, tw, th, step, imax(from, mask_from)); gpu_mip_fills(cg->mip_cache, cg->res, cg->gen, d, cg->tree.layer_mask, dirty_tiles, ndirty, tw, step, imax(from, mask_from)); PC_ZONE_END_ID(zy);
	PC_ZONE_BEGIN_ID(zi, "gpu.init_tiles", CAT_UI); init_tile_states(cg, d, dirty_tiles, ndirty, tw, nt, from, limit, step, &ncpu, &nhits); PC_ZONE_END_ID(zi);
	PC_ZONE_NOTE("%d tiles step=%d route=%d slots=%u cps=%d dyn=%d prefix_end=%d cpu_tiles=%d prefix_hit=%d", ndirty, step, (int)cg->route, plat_gpu_res_used_slots(cg->res), cg->ncps, cg->dyn_hi, cg->prefix_end, ncpu, nhits);
	cg->ntemps = 0;
	uint64_t t_cpu = plat_ticks(); upload_cpu_results(cg, c, d, dirty_tiles, ndirty, from, step, ncpu);
	if (from > 0 && from == cg->prefix_end) gpu_split_paid(cg, dirty_tiles, ndirty, step, (double)(plat_ticks() - t_cpu) * 1000.0 / (double)plat_tick_freq());
	SyncMilestone ms[CG_MAX_CPS + 2]; int nm = build_milestones(cg, limit, ms), nlate = 0; bool ok = true;
	for (int m = 0; ok && m < nm && !compose_gpu_thread_cancelled(); m++) { if (m > 0) cg->gen++; ok = run_milestone_pass(cg, d, dirty_tiles, ndirty, tw, step, &ms[m], m == nm - 1); }
	for (int i = 0; i < cg->ntemps; i++) plat_gpu_res_free_slot(cg->res, cg->temps[i].buf, cg->temps[i].slot);
	cg->ntemps = 0;
	bool canc = compose_gpu_thread_cancelled();
	compose_look_gpu_forget(cg->look_pre_step, cg->look_pre_nt, dirty_tiles, ndirty); if (look_li < 0) cg->last_look_li = -1; else if (ok && !canc && !compose_gpu_tf_failed()) { int npre = 0; for (int k = 0; k < ndirty; k++) if (!cg->late_cpu[k] && (int)dirty_tiles[k] < nt) cg->tlist_tmp[npre++] = dirty_tiles[k]; if (npre > 0 && !compose_look_gpu_pass(&cg->look, cg->res, cg->vpool, cg->luts, cg->gen, d, look_li, cg->tlist_tmp, npre, &cg->look_pre_step, &cg->look_pre_nt, &cg->last_look_li, tw, th, step, c ? c->gpu_dirty : NULL)) for (int k = 0; k < ndirty; k++) if (!cg->late_cpu[k]) cg->late_cpu[k] = 1; }
	for (int k = 0; k < ndirty && !canc; k++) if (cg->late_cpu[k] == 1 && (int)dirty_tiles[k] < nt) {
		uint32_t tidx = dirty_tiles[k]; PC_COUNT(C_GPU_TILE_LATE, 1);
		cg->cpu_jobs[nlate++] = (GpuCpuJob){ (int)(tidx % (uint32_t)tw), (int)(tidx / (uint32_t)tw), 0, d->nlayers, step, tidx, true };
	}
	if (ok && !canc && nlate > 0) upload_cpu_results(cg, c, d, dirty_tiles, ndirty, from, step, nlate);
	if (ok && !canc) gpu_graph_populate(cg->graph, cg->res, d, &cg->tree, cg->gen); { uint32_t us = plat_gpu_res_used_slots(cg->res), vs = view_tiles_used_slots(cg->vpool); trace_gauge(G_GPU_LAYER_MB, (double)us * 0.25); trace_gauge(G_GPU_VIEW_MB, (double)vs * 0.25); int64_t gb = cg->vram_bytes >= (1ULL << 30) ? 0 /* a card's own memory is not RAM */ : (int64_t)us * TILE_SIZE * TILE_SIZE * 4; if (gb != cg->acct_gpu_bytes) { spill_account_external(gb - cg->acct_gpu_bytes); cg->acct_gpu_bytes = gb; } } cg->in_sync = false; cg->cur_cache = NULL; PC_ZONE_END(); return ok;
}
bool compose_gpu_sync(CompGpu *cg, const Document *d, const uint32_t *dirty_tiles, int ndirty) { return compose_gpu_sync_view(cg, NULL, d, dirty_tiles, ndirty, 1); }
bool compose_gpu_read_rect(CompGpu *cg, const Document *d, Rect r, uint8_t *out_rgba8, int out_stride_px) {
	if (!cg || !cg->res || !d || !out_rgba8) return false;
	r = rect_isect(r, rect_make(0, 0, d->w, d->h)); if (rect_is_empty(r)) return true;
	int tw = (d->w + TILE_SIZE - 1) / TILE_SIZE; uint8_t *tile = cg->tile_scratch;
	for (int ty = tile_of(r.y0); ty <= tile_of(r.y1 - 1); ty++) for (int tx = tile_of(r.x0); tx <= tile_of(r.x1 - 1); tx++) {
		uint32_t s = view_tiles_slot_doc(cg->vpool, (uint32_t)(ty * tw + tx)); if (s == VIEW_TILE_NONE) memset(tile, 0, (size_t)TILE_SIZE * TILE_SIZE * 4u); else if (!plat_gpu_res_read_tile(cg->res, s, tile)) return false;
		Rect tr = rect_isect(tile_rect(tx, ty), r); int rw = rect_w(tr);
		for (int y = tr.y0; y < tr.y1; y++) memcpy(out_rgba8 + ((size_t)(y - r.y0) * out_stride_px + (tr.x0 - r.x0)) * 4u, tile + ((size_t)(y - ty * TILE_SIZE) * TILE_SIZE + (tr.x0 - tx * TILE_SIZE)) * 4u, (size_t)rw * 4u);
	} return true;
}
bool compose_gpu_present(CompGpu *cg, PlatGpu *g, const PlatGpuViewParams *vp) { if (!cg || !cg->res || !g || !vp) return false; PlatGpuViewTable vt; view_tiles_build_table(cg->vpool, vp, vp->mip_shift > 0 ? vp->mip_shift : 1, &vt); return plat_gpu_res_present_vtable(cg->res, g, vp, &vt); } PlatGpuRes *compose_gpu_res(const CompGpu *cg) { return cg ? cg->res : NULL; } ViewTileStore *compose_gpu_view_tiles(CompGpu *cg) { return cg ? cg->vpool : NULL; } void compose_gpu_set_frame(CompGpu *cg, uint64_t key) { if (cg) cg->frame_key = key | (1ULL << 63); }
GpuRecipeCache *compose_gpu_recipe_cache(CompGpu *cg) { return cg ? cg->recipe_cache : NULL; } GpuLutSlot *compose_gpu_luts(CompGpu *cg, uint64_t *out_gen) { if (out_gen) *out_gen = cg ? cg->gen : 0; return cg ? cg->luts : NULL; }
