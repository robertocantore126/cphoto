/* S1 first slice: Retained GPU render graph (CPHOTO_GRAPH).
 * Caches isolated groups and contiguous top-level Normal runs per (node, tile, level)
 * in the GPU pool so clean subtrees emit as a single GPU_OP_RASTER entry instead of
 * walking hundreds/thousands of layers per tile. Evicts by rebuild cost * recency. */
#define PC_MEM_TAG MEM_CACHE
#include "compose.h"
#include "job.h"
#include "plat.h"
#include "trace/trace.h"
#include <string.h>

enum { GG_HASH_CAP = 4096u, GG_MAX_SLOTS = 1024u, GG_MAX_PENDING = 16, GG_CPU_CAP = 512u };
typedef enum { GNODE_ISO_GROUP = 1, GNODE_NORMAL_RUN = 2, GNODE_BACKDROP_CP = 3 } GNodeKind;

typedef struct {
	GNodeKind kind;
	uint64_t node_id;
	uint64_t fp;
	int layer_idx;     /* group index, first layer of run, or checkpoint layer index */
	int k0, k1;        /* range in kid_list[0] for Normal runs */
	int nlayers;       /* approximate cost weight */
} GraphNode;

typedef struct {
	uint64_t node_id, fp, last_gen;
	int tx, ty;
	uint32_t buf, slot;
	float cost;
	uint8_t level, used;
} GraphSlot;

typedef struct {
	uint64_t node_id, fp;
	int tx, ty;
	uint8_t level, used;
	uint8_t *rgba8;    /* 256*256*4 straight RGBA8 shared with CPU compositor */
} CpuGraphSlot;

typedef struct { int node_idx, tx, ty, step; } GraphPending;

struct GpuGraph {
	uint64_t doc_id, topo_rev, parent_rev;
	int nlayers;
	GraphNode *nodes;
	int nnodes, node_cap;
	int *layer_to_node;
	int l2n_cap;
	GraphSlot *slots;
	uint32_t slot_count, tomb_count;
	GraphPending pending[GG_MAX_PENDING];
	int npending;
};

static PlatRw g_cpu_gg_lock;
static CpuGraphSlot g_cpu_gg[GG_CPU_CAP];
static uint32_t g_cpu_gg_hand;

static void cpu_gg_put(uint64_t nid, uint64_t fp, int tx, int ty, uint8_t lvl, const uint8_t *rgba8) {
	if (!rgba8) return;
	uint32_t h = (uint32_t)((nid ^ ((uint64_t)(uint32_t)tx * 0x9E3779B97F4A7C15ULL) ^ ((uint64_t)(uint32_t)ty * 0xBF58476D1CE4E5B9ULL) ^ ((uint64_t)lvl << 56)) >> 16) & (GG_CPU_CAP - 1u);
	plat_rw_exclusive(&g_cpu_gg_lock);
	CpuGraphSlot *s = &g_cpu_gg[h];
	if (!s->rgba8) s->rgba8 = (uint8_t *)pc_alloc((size_t)TILE_SIZE * TILE_SIZE * 4u, MEM_CACHE);
	memcpy(s->rgba8, rgba8, (size_t)TILE_SIZE * TILE_SIZE * 4u);
	s->node_id = nid; s->fp = fp; s->tx = tx; s->ty = ty; s->level = lvl; s->used = 1;
	(void)g_cpu_gg_hand;
	plat_rw_exclusive_done(&g_cpu_gg_lock);
}

static inline uint64_t gg_layer_fp(const Document *d, const Layer *l) {
	uint32_t op, fop, gla, glz;
	memcpy(&op, &l->opacity, 4); memcpy(&fop, &l->fill_opacity, 4);
	memcpy(&gla, &d->global_light_angle, 4); memcpy(&glz, &d->global_light_altitude, 4);
	uint64_t bif = 0, tfv = (compose_gpu_tf_find(l->id) || compose_gpu_tf_hidden(l->id)) ? compose_gpu_tf_ver() : l->xf.rev;
	for (int c = 0; c < 4; c++) { uint64_t v = 0; memcpy(&v, l->blend_if[c], 8); bif = (bif ^ v) * 0x100000001b3ULL; }
	bool fx_on = l->fx && l->fx->on && l->fx_stack && (l->fx_stack->next + l->fx_stack->nover > 0);
	return l->id ^ (l->gen * 0x9E3779B97F4A7C15ULL) ^ (l->pixels.ver * 0xBF58476D1CE4E5B9ULL) ^
		(l->mask.ver * 0x94D049BB133111EBULL) ^ (bif * 0x9E3779B185EBCA87ULL) ^ (tfv * 0xD6E8FEB86659FD93ULL) ^
		((uint64_t)(uint32_t)l->ox << 32) ^ (uint32_t)l->oy ^ ((uint64_t)op << 24) ^ (uint64_t)fop ^
		((uint64_t)gla << 17) ^ ((uint64_t)glz << 5) ^
		((uint64_t)(uintptr_t)l->fx_stack * 0x517cc1b727220a95ULL) ^ ((uint64_t)l->blend << 52) ^
		((uint64_t)l->visible << 60) ^ ((uint64_t)l->clipped << 61) ^ ((uint64_t)(l->has_mask && l->mask_enabled) << 62) ^
		((uint64_t)fx_on << 63);
}

static uint64_t gg_group_fp(const Document *d, const GpuTreeState *ts, int gi, int *out_cnt, int depth) {
	if (depth > 16 || !ts->kid_start) return 0ULL;
	uint64_t h = 0x14650FB0739D0383ULL;
	for (int k = ts->kid_start[gi + 1]; k < ts->kid_start[gi + 2]; k++) {
		int ci = ts->kid_list[k];
		const Layer *c = d->layers[ci];
		h = (h ^ gg_layer_fp(d, c)) * 0x100000001b3ULL;
		(*out_cnt)++;
		if (c->kind == LAYER_GROUP) h = (h ^ gg_group_fp(d, ts, ci, out_cnt, depth + 1)) * 0x100000001b3ULL;
	}
	return h | 1ULL;
}

static bool gg_run_layer_ok(const Layer *l) {
	if (!l || l->kind == LAYER_GROUP || l->kind == LAYER_ADJUSTMENT) return false;
	if (l->blend != BLEND_NORMAL || l->clipped || l->knockout != 0 || l->xf.active) return false;
	if (compose_gpu_tf_find(l->id) || compose_gpu_tf_hidden(l->id)) return false;
	return true;
}

static inline uint32_t gg_slot_hash(uint64_t nid, int tx, int ty, uint8_t lvl) {
	uint64_t x = nid ^ ((uint64_t)(uint32_t)tx * 0x9E3779B97F4A7C15ULL) ^
		((uint64_t)(uint32_t)ty * 0xBF58476D1CE4E5B9ULL) ^ ((uint64_t)lvl << 56);
	x ^= x >> 33; x *= 0xff51afd7ed558ccdULL; x ^= x >> 33;
	return (uint32_t)x & (GG_HASH_CAP - 1u);
}

GpuGraph *gpu_graph_create(void) {
	GpuGraph *gg = (GpuGraph *)pc_calloc(1, sizeof *gg, MEM_CACHE);
	gg->slots = (GraphSlot *)pc_calloc(GG_HASH_CAP, sizeof(GraphSlot), MEM_CACHE);
	return gg;
}

void gpu_graph_clear(GpuGraph *gg, PlatGpuRes *res) {
	if (!gg) return;
	if (res && gg->slots) {
		for (uint32_t i = 0; i < GG_HASH_CAP; i++)
			if (gg->slots[i].used == 1) plat_gpu_res_free_slot(res, gg->slots[i].buf, gg->slots[i].slot);
	}
	if (gg->slots) memset(gg->slots, 0, GG_HASH_CAP * sizeof(GraphSlot));
	gg->slot_count = 0; gg->tomb_count = 0; gg->npending = 0;
	gg->doc_id = 0; gg->nnodes = 0;
}

void gpu_graph_destroy(GpuGraph *gg, PlatGpuRes *res) {
	if (!gg) return;
	gpu_graph_clear(gg, res);
	pc_free(gg->nodes); pc_free(gg->layer_to_node); pc_free(gg->slots); pc_free(gg);
}

static int gg_add_node(GpuGraph *gg, GraphNode n) {
	if (gg->nnodes >= gg->node_cap) {
		int nc = gg->node_cap < 64 ? 64 : gg->node_cap * 2;
		GraphNode *nn = (GraphNode *)pc_alloc((size_t)nc * sizeof(GraphNode), MEM_CACHE);
		if (gg->nnodes > 0) memcpy(nn, gg->nodes, (size_t)gg->nnodes * sizeof(GraphNode));
		pc_free(gg->nodes); gg->nodes = nn; gg->node_cap = nc;
	}
	int id = gg->nnodes++;
	gg->nodes[id] = n;
	return id;
}

void gpu_graph_sync(GpuGraph *gg, const Document *d, const GpuTreeState *ts) {
	if (!gg || !d || !ts || !ts->kid_start || !cphoto_env_opt_in("CPHOTO_GRAPH")) return;
	PC_ZONE_BEGIN("gpu.graph_sync", CAT_UI);
	gg->npending = 0;
	int n = d->nlayers;
	if (n > gg->l2n_cap) {
		int nc = n < 64 ? 64 : n * 2;
		pc_free(gg->layer_to_node);
		gg->layer_to_node = (int *)pc_alloc((size_t)nc * sizeof(int), MEM_CACHE);
		gg->l2n_cap = nc;
	}
	if (gg->doc_id != d->id || gg->nlayers != n || gg->topo_rev != d->topo_rev || gg->parent_rev != d->parent_rev) {
		gg->nnodes = 0;
		for (int i = 0; i < n; i++) gg->layer_to_node[i] = -1;
		for (int i = 0; i < n; i++) {
			const Layer *l = d->layers[i];
			bool fx = l->fx && l->fx->on && l->fx_stack && (l->fx_stack->next + l->fx_stack->nover > 0);
			if (l->kind == LAYER_GROUP && l->blend != BLEND_PASS_THROUGH && !fx && l->knockout == 0) {
				int cnt = 0;
				uint64_t fp = gg_group_fp(d, ts, i, &cnt, 0);
				if (cnt >= 2) {
					int ni = gg_add_node(gg, (GraphNode){ GNODE_ISO_GROUP, l->id | (1ULL << 62), fp, i, 0, 0, cnt });
					gg->layer_to_node[i] = ni;
				}
			}
		}
		int rk0 = ts->kid_start[0], rk1 = ts->kid_start[1];
		for (int k = rk0; k < rk1; ) {
			if (!gg_run_layer_ok(d->layers[ts->kid_list[k]])) { k++; continue; }
			int rstart = k;
			while (k < rk1 && gg_run_layer_ok(d->layers[ts->kid_list[k]])) k++;
			if (k < rk1 && d->layers[ts->kid_list[k]]->clipped) k--;
			int rlen = k - rstart;
			if (rlen >= 4) {
				int first_li = ts->kid_list[rstart];
				uint64_t nid = (d->layers[first_li]->id ^ ((uint64_t)rlen << 40)) | (1ULL << 63);
				int ni = gg_add_node(gg, (GraphNode){ GNODE_NORMAL_RUN, nid, 0ULL, first_li, rstart, k, rlen });
				gg->layer_to_node[first_li] = ni;
			}
			if (k == rstart) k++;
		}
		/* Pass-through groups & adjustments at root: backdrop checkpoints for [0, li). */
		int ncp = 0;
		for (int k = rk0; k < rk1 && ncp < 16; k++) {
			int li = ts->kid_list[k];
			const Layer *l = d->layers[li];
			if (k - rk0 < 4 || l->clipped) continue;
			if (l->kind == LAYER_ADJUSTMENT || (l->kind == LAYER_GROUP && l->blend == BLEND_PASS_THROUGH)) {
				uint64_t nid = (l->id ^ 0x3C6EF372FE94F82BULL) | (3ULL << 62);
				gg_add_node(gg, (GraphNode){ GNODE_BACKDROP_CP, nid, 0ULL, li, rk0, k, li });
				ncp++;
			}
		}
		gg->doc_id = d->id; gg->nlayers = n; gg->topo_rev = d->topo_rev; gg->parent_rev = d->parent_rev;
	}
	/* Refresh fingerprints for all nodes (O(layers in nodes)). */
	uint64_t pref = 0x9E3779B97F4A7C15ULL; int pref_upto = 0;
	for (int ni = 0; ni < gg->nnodes; ni++) {
		GraphNode *gn = &gg->nodes[ni];
		if (gn->kind == GNODE_ISO_GROUP) {
			int cnt = 0;
			gn->fp = gg_group_fp(d, ts, gn->layer_idx, &cnt, 0);
			gn->nlayers = cnt;
		} else if (gn->kind == GNODE_NORMAL_RUN) {
			uint64_t h = 0x517cc1b727220a95ULL;
			for (int k = gn->k0; k < gn->k1; k++)
				h = (h ^ gg_layer_fp(d, d->layers[ts->kid_list[k]])) * 0x100000001b3ULL;
			gn->fp = h | 1ULL;
		} else {
			while (pref_upto < gn->layer_idx && pref_upto < n)
				pref = (pref ^ gg_layer_fp(d, d->layers[pref_upto++])) * 0x100000001b3ULL;
			gn->fp = pref | 1ULL;
		}
	}
	PC_ZONE_END();
}

bool gpu_graph_lookup(GpuGraph *gg, int li, int tx, int ty, int step, uint64_t cur_gen,
                      uint32_t *out_buf, uint32_t *out_slot, int *out_skip_k) {
	if (!gg || li < 0 || li >= gg->nlayers || !cphoto_env_opt_in("CPHOTO_GRAPH")) return false;
	int ni = gg->layer_to_node[li];
	if (ni < 0 || ni >= gg->nnodes) return false;
	const GraphNode *gn = &gg->nodes[ni];
	uint8_t lvl = step >= 8 ? 3 : step >= 4 ? 2 : step >= 2 ? 1 : 0;
	uint32_t h = gg_slot_hash(gn->node_id, tx, ty, lvl);
	for (uint32_t p = 0; p < GG_HASH_CAP; p++) {
		GraphSlot *s = &gg->slots[h];
		if (s->used == 0) break;
		if (s->used == 1 && s->node_id == gn->node_id && s->tx == tx && s->ty == ty && s->level == lvl) {
			if (s->fp == gn->fp) {
				s->last_gen = cur_gen;
				*out_buf = s->buf; *out_slot = s->slot;
				if (out_skip_k) *out_skip_k = gn->kind == GNODE_NORMAL_RUN ? gn->k1 - 1 : -1;
				return true;
			}
			break;
		}
		h = (h + 1u) & (GG_HASH_CAP - 1u);
	}
	if (gg->npending < GG_MAX_PENDING) {
		bool dup = false;
		for (int i = 0; i < gg->npending; i++)
			if (gg->pending[i].node_idx == ni && gg->pending[i].tx == tx && gg->pending[i].ty == ty) { dup = true; break; }
		if (!dup) gg->pending[gg->npending++] = (GraphPending){ ni, tx, ty, step };
	}
	return false;
}

static bool gg_evict_one(GpuGraph *gg, PlatGpuRes *res, uint64_t cur_gen) {
	int best = -1; double best_score = 1e30;
	for (uint32_t i = 0; i < GG_HASH_CAP; i++) {
		GraphSlot *s = &gg->slots[i];
		if (s->used != 1 || s->last_gen == cur_gen) continue;
		double age = (double)(cur_gen - s->last_gen) + 1.0;
		double score = (double)s->cost / age;
		if (score < best_score) { best_score = score; best = (int)i; }
	}
	if (best < 0) return false;
	plat_gpu_res_free_slot(res, gg->slots[best].buf, gg->slots[best].slot);
	gg->slots[best].used = 2; gg->slot_count--; gg->tomb_count++;
	return true;
}

static void gg_store_slot(GpuGraph *gg, PlatGpuRes *res, const GraphNode *gn, int tx, int ty, uint8_t lvl,
                          uint64_t cur_gen, const uint8_t *rgba8) {
	uint32_t h = gg_slot_hash(gn->node_id, tx, ty, lvl), ins = GG_HASH_CAP;
	for (uint32_t p = 0; p < GG_HASH_CAP; p++) {
		GraphSlot *s = &gg->slots[h];
		if (s->used == 0) { if (ins == GG_HASH_CAP) ins = h; break; }
		if (s->used == 2 && ins == GG_HASH_CAP) ins = h;
		if (s->used == 1 && s->node_id == gn->node_id && s->tx == tx && s->ty == ty && s->level == lvl) {
			plat_gpu_res_upload_tile(res, s->buf, s->slot, rgba8);
			s->fp = gn->fp; s->last_gen = cur_gen; s->cost = (float)gn->nlayers;
			return;
		}
		h = (h + 1u) & (GG_HASH_CAP - 1u);
	}
	if (ins == GG_HASH_CAP) return;
	if (gg->slot_count >= GG_MAX_SLOTS) gg_evict_one(gg, res, cur_gen);
	uint32_t buf = 0, slot = 0;
	if (!plat_gpu_res_alloc_slot(res, &buf, &slot)) {
		if (!gg_evict_one(gg, res, cur_gen) || !plat_gpu_res_alloc_slot(res, &buf, &slot)) return;
	}
	plat_gpu_res_upload_tile(res, buf, slot, rgba8);
	if (gg->slots[ins].used == 2) gg->tomb_count--;
	gg->slots[ins] = (GraphSlot){ gn->node_id, gn->fp, cur_gen, tx, ty, buf, slot, (float)gn->nlayers, lvl, 1 };
	gg->slot_count++;
}

typedef struct {
	const Document *d;
	const GpuTreeState *ts;
	const GraphNode *nodes;
	const GraphPending *pend;
	uint8_t *rgba_out;
} GgPopJob;

static void gg_pop_worker(void *ctx, int i) {
	GgPopJob *j = (GgPopJob *)ctx;
	const GraphPending *p = &j->pend[i];
	const GraphNode *gn = &j->nodes[p->node_idx];
	Rect tr = tile_rect(p->tx, p->ty);
	float *fbuf = (float *)pc_alloc((size_t)TILE_SIZE * TILE_SIZE * 4u * sizeof(float), MEM_SCRATCH);
	if (gn->kind == GNODE_ISO_GROUP) {
		compose_group_tile_isolated(j->d, j->d->layers[gn->layer_idx], tr, fbuf);
	} else if (gn->kind == GNODE_BACKDROP_CP) {
		memset(fbuf, 0, (size_t)TILE_SIZE * TILE_SIZE * 4u * sizeof(float));
		float *ba = (float *)pc_alloc((size_t)TILE_SIZE * TILE_SIZE * sizeof(float), MEM_SCRATCH);
		compose_range_bits(j->d, 0, gn->layer_idx, tr, fbuf, ba, NULL, 0);
		pc_free(ba);
	} else {
		Document sub = *j->d;
		int rlen = gn->k1 - gn->k0;
		sub.layers = (const Layer **)pc_alloc((size_t)rlen * sizeof(const Layer *), MEM_SCRATCH);
		sub.nlayers = rlen; sub.cap = rlen; sub.hot = NULL; sub.hot_lock = 0; sub.kids = NULL; sub.kids_lock = 0;
		for (int k = 0; k < rlen; k++) sub.layers[k] = j->d->layers[j->ts->kid_list[gn->k0 + k]];
		compose_region(&sub, tr, fbuf);
		doc_kids_free(&sub);
		pc_free((void *)sub.layers);
	}
	uint8_t *dst = j->rgba_out + (size_t)i * TILE_SIZE * TILE_SIZE * 4u;
	raster_pack_rgba8_simd(dst, fbuf, TILE_SIZE * TILE_SIZE);
	pc_free(fbuf);
}

void gpu_graph_populate(GpuGraph *gg, PlatGpuRes *res, const Document *d, const GpuTreeState *ts, uint64_t cur_gen) {
	if (!gg || !res || !d || gg->npending <= 0 || !cphoto_env_opt_in("CPHOTO_GRAPH")) return;
	PC_ZONE_BEGIN("gpu.graph_pop", CAT_UI);
	int np = imin(gg->npending, 4);
	uint8_t *rgba = (uint8_t *)pc_alloc((size_t)np * TILE_SIZE * TILE_SIZE * 4u, MEM_SCRATCH);
	GgPopJob job = { d, ts, gg->nodes, gg->pending, rgba };
	par_for(np, gg_pop_worker, &job);
	plat_gpu_res_upload_begin(res);
	for (int i = 0; i < np; i++) {
		const GraphPending *p = &gg->pending[i];
		uint8_t lvl = p->step >= 8 ? 3 : p->step >= 4 ? 2 : p->step >= 2 ? 1 : 0;
		const uint8_t *tile = rgba + (size_t)i * TILE_SIZE * TILE_SIZE * 4u;
		gg_store_slot(gg, res, &gg->nodes[p->node_idx], p->tx, p->ty, lvl, cur_gen, tile);
		cpu_gg_put(gg->nodes[p->node_idx].node_id, gg->nodes[p->node_idx].fp, p->tx, p->ty, lvl, tile);
	}
	plat_gpu_res_upload_end(res);
	pc_free(rgba);
	gg->npending = 0;
	PC_ZONE_END();
}

/* S1 later: Seed a GPU tile from the highest clean pass-through/adjustment backdrop checkpoint. */
bool gpu_graph_seed_tile(GpuGraph *gg, int tx, int ty, int step, uint64_t cur_gen,
                         int *io_best_li, uint32_t *out_buf, uint32_t *out_slot, bool *out_has_seed) {
	if (!gg || !cphoto_env_opt_in("CPHOTO_GRAPH")) return false;
	uint8_t lvl = step >= 8 ? 3 : step >= 4 ? 2 : step >= 2 ? 1 : 0;
	bool hit = false;
	for (int ni = gg->nnodes - 1; ni >= 0; ni--) {
		const GraphNode *gn = &gg->nodes[ni];
		if (gn->kind != GNODE_BACKDROP_CP || gn->layer_idx <= *io_best_li) continue;
		uint32_t h = gg_slot_hash(gn->node_id, tx, ty, lvl);
		bool found = false;
		for (uint32_t p = 0; p < GG_HASH_CAP; p++) {
			GraphSlot *s = &gg->slots[h];
			if (s->used == 0) break;
			if (s->used == 1 && s->node_id == gn->node_id && s->tx == tx && s->ty == ty && s->level == lvl && s->fp == gn->fp) {
				s->last_gen = cur_gen;
				*io_best_li = gn->layer_idx; *out_buf = s->buf; *out_slot = s->slot; *out_has_seed = true;
				found = true; hit = true; break;
			}
			h = (h + 1u) & (GG_HASH_CAP - 1u);
		}
		if (found) break;
		if (gg->npending < GG_MAX_PENDING) {
			bool dup = false;
			for (int i = 0; i < gg->npending; i++)
				if (gg->pending[i].node_idx == ni && gg->pending[i].tx == tx && gg->pending[i].ty == ty) { dup = true; break; }
			if (!dup) gg->pending[gg->npending++] = (GraphPending){ ni, tx, ty, step };
		}
	}
	return hit;
}

/* S1 later: CPU compositor lookup into the shared node cache for isolated groups. */
bool compose_graph_cpu_group(const Document *d, const Layer *g, int tx, int ty, int shift, float *out_rgba) {
	if (!d || !g || shift != 0 || !cphoto_env_opt_in("CPHOTO_GRAPH")) return false;
	uint64_t nid = g->id | (1ULL << 62);
	uint64_t fp = 0x14650FB0739D0383ULL;
	for (int i = 0; i < d->nlayers; i++)
		if (d->layers[i]->parent_id == g->id) fp = (fp ^ gg_layer_fp(d, d->layers[i])) * 0x100000001b3ULL;
	fp |= 1ULL;
	uint32_t h = (uint32_t)((nid ^ ((uint64_t)(uint32_t)tx * 0x9E3779B97F4A7C15ULL) ^ ((uint64_t)(uint32_t)ty * 0xBF58476D1CE4E5B9ULL)) >> 16) & (GG_CPU_CAP - 1u);
	bool hit = false;
	plat_rw_shared(&g_cpu_gg_lock);
	const CpuGraphSlot *s = &g_cpu_gg[h];
	if (s->used == 1 && s->node_id == nid && s->fp == fp && s->tx == tx && s->ty == ty && s->level == 0 && s->rgba8) {
		raster_unpack_rgba8_avx2(out_rgba, s->rgba8, TILE_SIZE * TILE_SIZE);
		hit = true;
	}
	plat_rw_shared_done(&g_cpu_gg_lock);
	return hit;
}
