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
#define CG_LUT_SLOTS 64u

typedef struct {
	const Tile *t;
	uint64_t seq;
	uint32_t buf;
	uint32_t slot;
	uint64_t last_gen;
	uint8_t used;
} TileSlotEntry;

typedef struct {
	uint64_t layer_id;
	uint64_t gen;
	uint32_t lut_idx;
	bool is_3d;
	bool used;
} LutSlotEntry;

struct CompGpu {
	PlatGpu *gpu;
	PlatGpuRes *res;
	uint64_t vram_bytes;
	GpuRoute route;
	int prefix_end;
	uint64_t gen;
	TileSlotEntry *slots;
	uint32_t slot_cap;
	LutSlotEntry luts[CG_LUT_SLOTS];
	uint32_t next_lut;
};

static inline uint32_t ptr_hash(const void *p) {
	uint64_t x = (uint64_t)(uintptr_t)p;
	x ^= x >> 33; x *= 0xff51afd7ed558ccdULL;
	x ^= x >> 33; x *= 0xc4ceb9fe1a85ec53ULL;
	return (uint32_t)(x ^ (x >> 33));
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
		const Layer *l = d->layers[i];
		count_surface_tiles(&l->pixels, seen, cap, &uniq);
		if (l->has_mask) count_surface_tiles(&l->mask, seen, cap, &uniq);
	}
	pc_free((void *)seen);
	if (out_unique_tiles) *out_unique_tiles = uniq;
	return (size_t)uniq * (size_t)TILE_SIZE * (size_t)TILE_SIZE * 4u;
}

/* 70% of dedicated VRAM for resident layer tiles; the remaining 30% holds the composite target,
 * mip chain, LUTs, and D3D11/WDDM working overhead. Documents above 70% use partial residency. */
GpuRoute compose_gpu_choose_route(const Document *d, uint64_t vram_bytes, int *out_prefix_end) {
	if (out_prefix_end) *out_prefix_end = 0;
	if (!d || vram_bytes == 0) return GPU_ROUTE_CPU;
	int uniq = 0;
	size_t bytes = compose_gpu_census(d, &uniq);
	uint64_t budget = (vram_bytes * 70ULL) / 100ULL;
	if ((uint64_t)bytes <= budget) return GPU_ROUTE_FULL;
	/* Partial residency: keep the top working-set layers resident, CPU-compose bottom prefix. */
	int prefix = 0;
	size_t acc = 0;
	for (int i = d->nlayers - 1; i >= 0; i--) {
		const Layer *l = d->layers[i];
		size_t lb = (size_t)(l->pixels.count + (l->has_mask ? l->mask.count : 0)) * (size_t)TILE_SIZE * TILE_SIZE * 4u;
		if ((uint64_t)(acc + lb) > budget / 2ULL) { prefix = i + 1; break; }
		acc += lb;
	}
	if (out_prefix_end) *out_prefix_end = prefix;
	return GPU_ROUTE_PARTIAL;
}

CompGpu *compose_gpu_create(PlatGpu *g) {
	if (!g) return NULL;
	PlatGpuRes *res = plat_gpu_res_create(g);
	if (!res) return NULL;
	CompGpu *cg = (CompGpu *)pc_calloc(1, sizeof *cg, MEM_CACHE);
	cg->gpu = g;
	cg->res = res;
	cg->vram_bytes = plat_gpu_vram_bytes(g);
	cg->slot_cap = CG_HASH_CAP;
	cg->slots = (TileSlotEntry *)pc_calloc(cg->slot_cap, sizeof(TileSlotEntry), MEM_CACHE);
	return cg;
}

void compose_gpu_destroy(CompGpu *cg) {
	if (!cg) return;
	if (cg->res) plat_gpu_res_destroy(cg->res);
	pc_free(cg->slots);
	pc_free(cg);
}

GpuRoute compose_gpu_route(const CompGpu *cg) { return cg ? cg->route : GPU_ROUTE_CPU; }

static bool ensure_tile_resident(CompGpu *cg, const Surface *s, int tx, int ty, bool is_mask,
                                 uint32_t *out_buf, uint32_t *out_slot) {
	const Tile *t = surface_tile_get(s, tx, ty);
	if (!t) return false;
	uint64_t seq = t->seq;
	uint32_t h = ptr_hash(t) & (cg->slot_cap - 1);
	while (cg->slots[h].used) {
		if (cg->slots[h].t == t && cg->slots[h].seq == seq) {
			cg->slots[h].last_gen = cg->gen;
			*out_buf = cg->slots[h].buf;
			*out_slot = cg->slots[h].slot;
			return true;
		}
		h = (h + 1) & (cg->slot_cap - 1);
	}
	uint32_t buf = 0, slot = 0;
	if (!plat_gpu_res_alloc_slot(cg->res, &buf, &slot)) return false;
	size_t np = (size_t)TILE_SIZE * TILE_SIZE;
	uint8_t *rgba8 = (uint8_t *)pc_alloc(np * 4u, MEM_SCRATCH);
	float *fbuf = (float *)pc_alloc(np * (is_mask ? 1u : 4u) * sizeof(float), MEM_SCRATCH);
	if (is_mask) {
		surface_read_mask_region(s, tile_rect(tx, ty), fbuf);
		for (size_t i = 0; i < np; i++) {
			rgba8[i * 4 + 0] = rgba8[i * 4 + 1] = rgba8[i * 4 + 2] = 0;
			rgba8[i * 4 + 3] = (uint8_t)iclamp((int)(fbuf[i] * 255.0f + 0.5f), 0, 255);
		}
	} else {
		surface_read_rgba_region(s, tile_rect(tx, ty), fbuf);
		for (size_t i = 0; i < np * 4u; i++)
			rgba8[i] = (uint8_t)iclamp((int)(fbuf[i] * 255.0f + 0.5f), 0, 255);
	}
	pc_free(fbuf);
	plat_gpu_res_upload_tile(cg->res, buf, slot, rgba8);
	pc_free(rgba8);
	cg->slots[h].t = t;
	cg->slots[h].seq = seq;
	cg->slots[h].buf = buf;
	cg->slots[h].slot = slot;
	cg->slots[h].last_gen = cg->gen;
	cg->slots[h].used = 1;
	*out_buf = buf;
	*out_slot = slot;
	return true;
}

static bool adjust_uses_3d(AdjustKind k) {
	return k == ADJ_HUE_SATURATION || k == ADJ_VIBRANCE || k == ADJ_COLOR_BALANCE ||
		k == ADJ_BLACK_WHITE || k == ADJ_PHOTO_FILTER || k == ADJ_CHANNEL_MIXER ||
		k == ADJ_COLOR_LOOKUP || k == ADJ_GRADIENT_MAP || k == ADJ_SELECTIVE_COLOR;
}

static uint32_t ensure_adjust_lut(CompGpu *cg, const Layer *l, bool *out_3d) {
	bool is_3d = adjust_uses_3d(l->adjust.kind);
	*out_3d = is_3d;
	for (uint32_t i = 0; i < CG_LUT_SLOTS; i++) {
		if (cg->luts[i].used && cg->luts[i].layer_id == l->id &&
			cg->luts[i].gen == l->gen && cg->luts[i].is_3d == is_3d)
			return cg->luts[i].lut_idx;
	}
	uint32_t idx = cg->next_lut++ % CG_LUT_SLOTS;
	cg->luts[idx].layer_id = l->id;
	cg->luts[idx].gen = l->gen;
	cg->luts[idx].lut_idx = idx;
	cg->luts[idx].is_3d = is_3d;
	cg->luts[idx].used = true;
	if (is_3d) {
		uint8_t *cube = (uint8_t *)pc_alloc(17u * 17u * 17u * 4u, MEM_SCRATCH);
		float px[4];
		for (int b = 0; b < 17; b++) {
			for (int g = 0; g < 17; g++) {
				for (int r = 0; r < 17; r++) {
					px[0] = r / 16.0f; px[1] = g / 16.0f; px[2] = b / 16.0f; px[3] = 1.0f;
					adjust_apply(px, 1, &l->adjust, 1.0f, NULL, 8);
					size_t o = ((size_t)(b * 17 + g) * 17 + r) * 4u;
					cube[o] = (uint8_t)iclamp((int)(px[0] * 255.0f + 0.5f), 0, 255);
					cube[o + 1] = (uint8_t)iclamp((int)(px[1] * 255.0f + 0.5f), 0, 255);
					cube[o + 2] = (uint8_t)iclamp((int)(px[2] * 255.0f + 0.5f), 0, 255);
					cube[o + 3] = 255;
				}
			}
		}
		plat_gpu_res_upload_lut3d(cg->res, idx, cube);
		pc_free(cube);
	} else {
		uint8_t lut[256 * 3];
		float px[4];
		for (int i = 0; i < 256; i++) {
			px[0] = px[1] = px[2] = i / 255.0f; px[3] = 1.0f;
			adjust_apply(px, 1, &l->adjust, 1.0f, NULL, 8);
			lut[i * 3] = (uint8_t)iclamp((int)(px[0] * 255.0f + 0.5f), 0, 255);
			lut[i * 3 + 1] = (uint8_t)iclamp((int)(px[1] * 255.0f + 0.5f), 0, 255);
			lut[i * 3 + 2] = (uint8_t)iclamp((int)(px[2] * 255.0f + 0.5f), 0, 255);
		}
		plat_gpu_res_upload_lut1d(cg->res, idx, lut);
	}
	return idx;
}

static uint32_t pack_rgba_f(const float c[4]) {
	uint32_t r = (uint32_t)iclamp((int)(c[0] * 255.0f + 0.5f), 0, 255);
	uint32_t g = (uint32_t)iclamp((int)(c[1] * 255.0f + 0.5f), 0, 255);
	uint32_t b = (uint32_t)iclamp((int)(c[2] * 255.0f + 0.5f), 0, 255);
	uint32_t a = (uint32_t)iclamp((int)(c[3] * 255.0f + 0.5f), 0, 255);
	return r | (g << 8) | (b << 16) | (a << 24);
}

static void append_layer_entry(CompGpu *cg, const Document *d, const Layer *l, int tx, int ty,
                               GpuResEntry *entries, int *nentries, int cap) {
	if (*nentries >= cap || !l->visible || l->opacity <= 0.0f) return;
	uint32_t mbuf = 0, mslot = 0, flags = l->clipped ? 2u : 0u;
	if (l->has_mask && l->mask_enabled) {
		if (ensure_tile_resident(cg, &l->mask, tx, ty, true, &mbuf, &mslot)) {
			flags |= 1u;
		} else if (l->mask.def[0] <= 0.0f) {
			return;
		}
	}
	GpuResEntry e = { 0 };
	e.blend = (uint32_t)l->blend;
	e.opacity = l->opacity * l->fill_opacity;
	e.flags = flags;
	e.mask_buf = mbuf;
	e.mask_slot = mslot;

	if (l->kind == LAYER_ADJUSTMENT) {
		bool is_3d = false;
		e.lut_idx = ensure_adjust_lut(cg, l, &is_3d);
		e.op = is_3d ? GPU_OP_ADJUST_3D : GPU_OP_ADJUST_1D;
		entries[(*nentries)++] = e;
	} else if (l->kind == LAYER_FILL && l->fill_kind == FILL_SOLID) {
		e.op = GPU_OP_FILL_SOLID;
		e.buf = pack_rgba_f(l->fill_rgb);
		entries[(*nentries)++] = e;
	} else if (l->kind != LAYER_GROUP) {
		uint32_t buf = 0, slot = 0;
		if (ensure_tile_resident(cg, &l->pixels, tx, ty, false, &buf, &slot)) {
			e.op = GPU_OP_RASTER;
			e.buf = buf; e.slot = slot;
			entries[(*nentries)++] = e;
		} else if (l->pixels.def[3] > 0.0f) {
			e.op = GPU_OP_FILL_SOLID;
			e.buf = pack_rgba_f(l->pixels.def);
			entries[(*nentries)++] = e;
		}
	}
	(void)d;
}

bool compose_gpu_sync(CompGpu *cg, const Document *d, const uint32_t *dirty_tiles, int ndirty) {
	if (!cg || !cg->res || !d || ndirty <= 0 || !dirty_tiles) return false;
	cg->gen++;
	cg->route = compose_gpu_choose_route(d, cg->vram_bytes, &cg->prefix_end);
	if (cg->route == GPU_ROUTE_CPU) return false;

	int tw = (d->w + TILE_SIZE - 1) / TILE_SIZE, th = (d->h + TILE_SIZE - 1) / TILE_SIZE;
	int nt = tw * th;
	int max_entries = ndirty * (d->nlayers + 8);
	if (max_entries < 64) max_entries = 64;
	GpuResEntry *entries = (GpuResEntry *)pc_alloc((size_t)max_entries * sizeof(GpuResEntry), MEM_SCRATCH);
	GpuResRange *ranges = (GpuResRange *)pc_calloc((size_t)nt, sizeof(GpuResRange), MEM_SCRATCH);
	int nentries = 0;

	for (int k = 0; k < ndirty; k++) {
		uint32_t t = dirty_tiles[k];
		if ((int)t >= nt) continue;
		int tx = (int)(t % (uint32_t)tw), ty = (int)(t / (uint32_t)tw);
		uint32_t start = (uint32_t)nentries;
		for (int i = cg->prefix_end; i < d->nlayers; i++) {
			const Layer *l = d->layers[i];
			if (!l->visible || !doc_layer_ancestors_visible(d, i)) continue;
			append_layer_entry(cg, d, l, tx, ty, entries, &nentries, max_entries);
		}
		ranges[t].start = start;
		ranges[t].count = (uint32_t)nentries - start;
	}
	bool ok = plat_gpu_res_compose(cg->res, d->w, d->h, entries, nentries, ranges, nt, dirty_tiles, ndirty);
	pc_free(ranges);
	pc_free(entries);
	return ok;
}

bool compose_gpu_read_rect(CompGpu *cg, const Document *d, Rect r, uint8_t *out_rgba8, int out_stride_px) {
	if (!cg || !cg->res || !d || !out_rgba8) return false;
	r = rect_isect(r, rect_make(0, 0, d->w, d->h));
	if (rect_is_empty(r)) return true;
	int tw = (d->w + TILE_SIZE - 1) / TILE_SIZE;
	uint8_t *tile = (uint8_t *)pc_alloc((size_t)TILE_SIZE * TILE_SIZE * 4u, MEM_SCRATCH);
	for (int ty = tile_of(r.y0); ty <= tile_of(r.y1 - 1); ty++) {
		for (int tx = tile_of(r.x0); tx <= tile_of(r.x1 - 1); tx++) {
			if (!plat_gpu_res_read_tile(cg->res, (uint32_t)(ty * tw + tx), tile)) {
				pc_free(tile); return false;
			}
			Rect tr = rect_isect(tile_rect(tx, ty), r);
			int rw = rect_w(tr);
			for (int y = tr.y0; y < tr.y1; y++) {
				int sy = y - ty * TILE_SIZE, sx = tr.x0 - tx * TILE_SIZE;
				int dy = y - r.y0, dx = tr.x0 - r.x0;
				memcpy(out_rgba8 + ((size_t)dy * out_stride_px + dx) * 4u,
				       tile + ((size_t)sy * TILE_SIZE + sx) * 4u, (size_t)rw * 4u);
			}
		}
	}
	pc_free(tile);
	return true;
}

bool compose_gpu_present(CompGpu *cg, PlatGpu *g, const PlatGpuViewParams *vp) {
	if (!cg || !cg->res || !g || !vp) return false;
	return plat_gpu_res_present_view(cg->res, g, vp);
}

bool compose_gpu_view_frame(PlatGpu *g, CompCache *c, const Document *d, const PlatGpuViewParams *vp) {
	if (!g || !c || !d || !vp) return false;
	static CompGpu *s_cg = NULL;
	static PlatGpu *s_g = NULL;
	if (s_g != g) {
		if (s_cg) compose_gpu_destroy(s_cg);
		s_cg = compose_gpu_create(g);
		s_g = g;
	}
	if (!s_cg) return false;
	int tw = (d->w + TILE_SIZE - 1) / TILE_SIZE, th = (d->h + TILE_SIZE - 1) / TILE_SIZE;
	int nt = tw * th;
	uint32_t *dirty = (uint32_t *)pc_alloc((size_t)nt * sizeof(uint32_t), MEM_SCRATCH);
	int nd = 0;
	for (int i = 0; i < nt && i < c->tw * c->th; i++) {
		if (c->dirty && c->dirty[i]) {
			dirty[nd++] = (uint32_t)i;
			c->dirty[i] = 0;
		}
	}
	bool ok = true;
	if (nd > 0) ok = compose_gpu_sync(s_cg, d, dirty, nd);
	pc_free(dirty);
	if (!ok || compose_gpu_route(s_cg) == GPU_ROUTE_CPU) return false;
	return compose_gpu_present(s_cg, g, vp);
}
