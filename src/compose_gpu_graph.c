/* S1 first slice: Retained GPU render graph (CPHOTO_GRAPH).
 * Caches isolated groups and contiguous top-level Normal runs per (node, tile, level)
 * in the GPU pool so clean subtrees emit as a single GPU_OP_RASTER entry instead of
 * walking hundreds/thousands of layers per tile. Evicts by rebuild cost * recency.
 * R1: single-document tree snapshots, recursive fingerprints, stable-only populate,
 * background populate job, sized table with tombstone compaction. */
#define PC_MEM_TAG MEM_CACHE
#include "compose.h"
#include "job.h"
#include "plat.h"
#include "trace/trace.h"
#include <string.h>

enum { GG_MIN_HASH_CAP = 4096u, GG_MAX_HASH_CAP = 65536u, GG_MAX_PENDING = 16, GG_CPU_CAP = 4096u, GG_CPU_SHARDS = 16u };
#define GG_CPU_MAX_BYTES (128LL << 20)
typedef enum { GNODE_ISO_GROUP = 1, GNODE_NORMAL_RUN = 2, GNODE_BACKDROP_CP = 3 } GNodeKind;

typedef struct {
	GNodeKind kind;
	uint64_t node_id;
	uint64_t fp, seen_fp;
	int stable;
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
	uint64_t doc_id, node_id, fp;
	int tx, ty;
	uint16_t w, h;
	uint32_t cap_bytes;
	uint8_t level, used;
	uint8_t *rgba8;    /* w*h*4 straight RGBA8 lazy per-group CPU projection cache */
} CpuGraphSlot;

typedef struct { int node_idx, tx, ty, step; } GraphPending;

struct GpuGraph {
	uint64_t doc_id, topo_rev, parent_rev, shape_sig, fp_struct_rev, fp_tf_ver;
	int nlayers;
	GraphNode *nodes;
	int nnodes, node_cap;
	int *layer_to_node;
	int l2n_cap;
	uint64_t *lfp, *lkey;
	int lfp_cap;
	GraphSlot *slots;
	uint32_t hash_cap, hash_mask, max_slots;
	uint32_t slot_count, tomb_count;
	uint64_t epoch; /* bumped when a slot is stored, rewritten or freed: cached plans name slots */
	GraphPending pending[GG_MAX_PENDING];
	int npending;
	/* background populate job (R1.3) */
	Document pop_doc;
	GraphPending pop_pend[GG_MAX_PENDING];
	uint64_t pop_nid[GG_MAX_PENDING], pop_fp[GG_MAX_PENDING];
	uint32_t pop_cost[GG_MAX_PENDING];
	int pop_np;
	uint64_t pop_doc_id, pop_topo, pop_parent, pop_gen;
	int *pop_kids;
	int pop_nkids;
	GraphNode *pop_nodes;
	int pop_nnodes;
	uint8_t *pop_rgba;
	volatile long pop_done;
	int pop_running;
	JobHandle pop_handle;
};

static PlatRw g_cpu_gg_lock[GG_CPU_SHARDS];
static CpuGraphSlot g_cpu_gg[GG_CPU_CAP];
static volatile int64_t g_cpu_gg_bytes;

static inline uint32_t gg_cpu_hash(uint64_t doc_id, uint64_t nid, int tx, int ty, uint8_t lvl) {
	uint64_t x = doc_id ^ nid ^ ((uint64_t)(uint32_t)tx * 0x9E3779B97F4A7C15ULL) ^
		((uint64_t)(uint32_t)ty * 0xBF58476D1CE4E5B9ULL) ^ ((uint64_t)lvl << 56);
	x ^= x >> 33; x *= 0xff51afd7ed558ccdULL; x ^= x >> 33;
	return (uint32_t)x & (GG_CPU_CAP - 1u);
}

static void cpu_gg_put(uint64_t doc_id, uint64_t nid, uint64_t fp, int tx, int ty, uint8_t lvl, int w, int h, const uint8_t *rgba8) {
	if (!rgba8 || w <= 0 || h <= 0) return;
	uint32_t bytes = (uint32_t)((size_t)w * (size_t)h * 4u);
	uint32_t idx = gg_cpu_hash(doc_id, nid, tx, ty, lvl);
	PlatRw *lk = &g_cpu_gg_lock[idx & (GG_CPU_SHARDS - 1u)];
	plat_rw_exclusive(lk);
	CpuGraphSlot *s = &g_cpu_gg[idx];
	if (s->cap_bytes < bytes) {
		int64_t delta = (int64_t)bytes - (int64_t)s->cap_bytes;
		if (g_cpu_gg_bytes + delta > GG_CPU_MAX_BYTES) { plat_rw_exclusive_done(lk); return; }
		pc_free(s->rgba8);
		s->rgba8 = (uint8_t *)pc_alloc(bytes, MEM_CACHE);
		s->cap_bytes = bytes;
		plat_add64(&g_cpu_gg_bytes, delta);
	}
	memcpy(s->rgba8, rgba8, bytes);
	s->doc_id = doc_id; s->node_id = nid; s->fp = fp; s->tx = tx; s->ty = ty;
	s->w = (uint16_t)w; s->h = (uint16_t)h; s->level = lvl; s->used = 1;
	plat_rw_exclusive_done(lk);
}

static inline uint64_t gg_layer_fp(const Document *d, const Layer *l) {
	uint32_t op, fop, gla, glz;
	memcpy(&op, &l->opacity, 4); memcpy(&fop, &l->fill_opacity, 4);
	memcpy(&gla, &d->global_light_angle, 4); memcpy(&glz, &d->global_light_altitude, 4);
	uint64_t bif = 0, tfv = compose_gpu_tf_layer_ver(l->id, l->xf.rev); /* also runs on compositor workers */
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

/* One recursive fingerprint used by both the GPU graph and the CPU lookup (R1.4); uses shared kids when ready. */
static uint64_t gg_group_fp_doc(const Document *d, uint64_t gid, int *out_cnt, int depth) {
	if (depth > 16) return 0ULL;
	uint64_t h = 0x14650FB0739D0383ULL;
	const DocKidTree *kk = NULL; const int *kl = NULL; int k0 = 0, k1 = 0;
	if (compose_kids_ref(d, gid, &kk, &kl, &k0, &k1)) {
		for (int k = k0; k < k1; k++) {
			const Layer *c = d->layers[kl[k]];
			h = (h ^ gg_layer_fp(d, c)) * 0x100000001b3ULL;
			if (out_cnt) (*out_cnt)++;
			if (c->kind == LAYER_GROUP) h = (h ^ gg_group_fp_doc(d, c->id, out_cnt, depth + 1)) * 0x100000001b3ULL;
		}
		compose_kids_unref(kk);
		return h | 1ULL;
	}
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *c = d->layers[i];
		if (!c || c->parent_id != gid) continue;
		h = (h ^ gg_layer_fp(d, c)) * 0x100000001b3ULL;
		if (out_cnt) (*out_cnt)++;
		if (c->kind == LAYER_GROUP) h = (h ^ gg_group_fp_doc(d, c->id, out_cnt, depth + 1)) * 0x100000001b3ULL;
	}
	return h | 1ULL;
}

static bool gg_fx_on(const Layer *l) {
	return l->fx && l->fx->on && l->fx_stack && (l->fx_stack->next + l->fx_stack->nover > 0);
}

static bool gg_has_knockout_below(const Document *d, uint64_t gid, int depth) {
	if (depth > 16) return true;
	const DocKidTree *kk = NULL; const int *kl = NULL; int k0 = 0, k1 = 0;
	if (compose_kids_ref(d, gid, &kk, &kl, &k0, &k1)) {
		bool ko = false;
		for (int k = k0; k < k1 && !ko; k++) {
			const Layer *c = d->layers[kl[k]];
			if (c->knockout != 0 || (c->kind == LAYER_GROUP && gg_has_knockout_below(d, c->id, depth + 1))) ko = true;
		}
		compose_kids_unref(kk);
		return ko;
	}
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *c = d->layers[i];
		if (!c || c->parent_id != gid) continue;
		if (c->knockout != 0) return true;
		if (c->kind == LAYER_GROUP && gg_has_knockout_below(d, c->id, depth + 1)) return true;
	}
	return false;
}

static bool gg_run_layer_ok(const Layer *l);

/* What decides the node list besides the topology: the predicates gg_build_nodes tests per layer. */
static uint64_t gg_shape_sig(const Document *d) {
	uint64_t h = 0xCBF29CE484222325ULL;
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		uint64_t v = (uint64_t)l->kind | ((uint64_t)l->blend << 8) | ((uint64_t)(l->clipped != 0) << 16) | ((uint64_t)(l->knockout != 0) << 17) |
			((uint64_t)gg_fx_on(l) << 18) | ((uint64_t)gg_run_layer_ok(l) << 19);
		h = (h ^ v) * 0x100000001b3ULL;
	}
	return h;
}

static bool gg_run_layer_ok(const Layer *l) {
	if (!l || l->kind == LAYER_GROUP || l->kind == LAYER_ADJUSTMENT) return false;
	if (l->blend != BLEND_NORMAL || l->blend == BLEND_DISSOLVE) return false;
	if (l->clipped || l->knockout != 0 || l->xf.active) return false;
	if (gg_fx_on(l) || !layer_blend_if_is_default(l)) return false;
	if (compose_gpu_tf_find(l->id) || compose_gpu_tf_hidden(l->id)) return false;
	return true;
}

static inline uint32_t gg_slot_hash(const GpuGraph *gg, uint64_t nid, int tx, int ty, uint8_t lvl) {
	uint64_t x = nid ^ ((uint64_t)(uint32_t)tx * 0x9E3779B97F4A7C15ULL) ^
		((uint64_t)(uint32_t)ty * 0xBF58476D1CE4E5B9ULL) ^ ((uint64_t)lvl << 56);
	x ^= x >> 33; x *= 0xff51afd7ed558ccdULL; x ^= x >> 33;
	return (uint32_t)x & gg->hash_mask;
}

static void gg_set_cap(GpuGraph *gg, uint32_t cap) {
	if (cap < GG_MIN_HASH_CAP) cap = GG_MIN_HASH_CAP;
	if (cap > GG_MAX_HASH_CAP) cap = GG_MAX_HASH_CAP;
	gg->hash_cap = cap; gg->hash_mask = cap - 1u;
	uint32_t pool = plat_gpu_res_max_slots();
	uint32_t by_pool = pool > 128u ? pool / 2u : 64u;
	gg->max_slots = cap / 4u < by_pool ? cap / 4u : by_pool;
	if (gg->max_slots < 64u) gg->max_slots = 64u;
}

static void gg_rehash(GpuGraph *gg, uint32_t cap) {
	GraphSlot *old = gg->slots;
	uint32_t old_cap = gg->hash_cap;
	/* shrinking under the live slots filled the table and the probe below never ended: keep 2x room */
	if (old) { uint32_t live = 0; for (uint32_t i = 0; i < old_cap; i++) live += old[i].used == 1; while (cap < GG_MAX_HASH_CAP && cap < live * 2u) cap <<= 1; }
	GraphSlot *fresh = (GraphSlot *)pc_calloc(cap < GG_MIN_HASH_CAP ? GG_MIN_HASH_CAP : cap, sizeof(GraphSlot), MEM_CACHE);
	uint32_t kept = 0;
	if (old) {
		for (uint32_t i = 0; i < old_cap; i++) if (old[i].used == 1) {
			uint64_t x = old[i].node_id ^ ((uint64_t)(uint32_t)old[i].tx * 0x9E3779B97F4A7C15ULL) ^
				((uint64_t)(uint32_t)old[i].ty * 0xBF58476D1CE4E5B9ULL) ^ ((uint64_t)old[i].level << 56);
			x ^= x >> 33; x *= 0xff51afd7ed558ccdULL; x ^= x >> 33;
			uint32_t h = (uint32_t)x & (cap - 1u);
			while (fresh[h].used == 1) h = (h + 1u) & (cap - 1u);
			fresh[h] = old[i]; kept++;
		}
	}
	gg_set_cap(gg, cap);
	gg->slots = fresh; gg->slot_count = kept; gg->tomb_count = 0;
	pc_free(old);
}

uint64_t gpu_graph_epoch(const GpuGraph *gg) { return gg ? gg->epoch : 0; }

GpuGraph *gpu_graph_create(void) {
	GpuGraph *gg = (GpuGraph *)pc_calloc(1, sizeof *gg, MEM_CACHE);
	gg_set_cap(gg, GG_MIN_HASH_CAP);
	gg->slots = (GraphSlot *)pc_calloc(gg->hash_cap, sizeof(GraphSlot), MEM_CACHE);
	return gg;
}

static void gg_pop_free(GpuGraph *gg) {
	if (!gg->pop_running) return;
	doc_free_fields_later(&gg->pop_doc);
	pc_free(gg->pop_rgba); gg->pop_rgba = NULL;
	pc_free(gg->pop_kids); gg->pop_kids = NULL;
	pc_free(gg->pop_nodes); gg->pop_nodes = NULL;
	gg->pop_running = 0; gg->pop_np = 0;
}

void gpu_graph_clear(GpuGraph *gg, PlatGpuRes *res) {
	if (!gg) return;
	if (gg->pop_running) {
		job_bump_gen((volatile int64_t *)&gg->pop_gen);
		job_wait(gg->pop_handle);
		gg_pop_free(gg);
	}
	if (res && gg->slots) {
		for (uint32_t i = 0; i < gg->hash_cap; i++)
			if (gg->slots[i].used == 1) plat_gpu_res_free_slot(res, gg->slots[i].buf, gg->slots[i].slot);
	}
	if (gg->slots) memset(gg->slots, 0, gg->hash_cap * sizeof(GraphSlot));
	gg->slot_count = 0; gg->tomb_count = 0; gg->npending = 0; gg->epoch++;
	gg->doc_id = 0; gg->nnodes = 0;
}

/* Only what this frame has not used: its entries may already be in the pass being prepared. */
uint32_t gpu_graph_evict(GpuGraph *gg, PlatGpuRes *res, uint32_t target, uint64_t cur_gen) {
	if (!gg || !res || !gg->slots || gg->slot_count == 0) return 0u;
	uint32_t freed = 0;
	for (uint32_t i = 0; i < gg->hash_cap && freed < target; i++) {
		GraphSlot *s = &gg->slots[i];
		if (s->used != 1 || s->last_gen >= cur_gen) continue;
		plat_gpu_res_free_slot(res, s->buf, s->slot);
		s->used = 2; gg->slot_count--; gg->tomb_count++; freed++;
	}
	if (freed > 0) gg->epoch++;
	return freed;
}

void gpu_graph_destroy(GpuGraph *gg, PlatGpuRes *res) {
	if (!gg) return;
	gpu_graph_clear(gg, res);
	pc_free(gg->lfp); pc_free(gg->lkey); pc_free(gg->nodes); pc_free(gg->layer_to_node); pc_free(gg->slots); pc_free(gg);
}

static int gg_add_node(GpuGraph *gg, GraphNode n) {
	if (gg->nnodes >= gg->node_cap) {
		int nc = gg->node_cap < 64 ? 64 : gg->node_cap * 2;
		GraphNode *nn = (GraphNode *)pc_alloc((size_t)nc * sizeof(GraphNode), MEM_CACHE);
		if (gg->nnodes > 0) memcpy(nn, gg->nodes, (size_t)gg->nnodes * sizeof(GraphNode));
		pc_free(gg->nodes); gg->nodes = nn; gg->node_cap = nc;
	}
	int id = gg->nnodes++;
	gg->nodes[id] = n; gg->nodes[id].seen_fp = 0; gg->nodes[id].stable = 0;
	return id;
}

static void gg_refresh_stable(GraphNode *gn) {
	if (gn->seen_fp == gn->fp) { if (gn->stable < 2) gn->stable++; }
	else { gn->seen_fp = gn->fp; gn->stable = 1; }
}

static void gg_pending_add(GpuGraph *gg, int ni, int tx, int ty, int step) {
	if (ni < 0 || ni >= gg->nnodes || gg->nodes[ni].stable < 2) return;
	/* the CPU populate renders a group without the GPU-only Free Transform preview: a pause in a drag
	 * cached the untransformed group under the current preview version */
	if (gg->nodes[ni].kind == GNODE_ISO_GROUP && compose_gpu_tf_active()) return;
	if (gg->npending >= GG_MAX_PENDING) return;
	for (int i = 0; i < gg->npending; i++)
		if (gg->pending[i].node_idx == ni && gg->pending[i].tx == tx && gg->pending[i].ty == ty) return;
	gg->pending[gg->npending++] = (GraphPending){ ni, tx, ty, step };
}

static bool gg_pass_group_iso_ok(const Document *d, uint64_t gid, int depth) {
	if (depth > 16) return false;
	const DocKidTree *kk = NULL; const int *kl = NULL; int k0 = 0, k1 = 0;
	if (compose_kids_ref(d, gid, &kk, &kl, &k0, &k1)) {
		bool ok = true;
		for (int k = k0; k < k1 && ok; k++) {
			const Layer *c = d->layers[kl[k]];
			if (!c->visible) continue;
			if (c->kind == LAYER_ADJUSTMENT || c->knockout != 0 || gg_fx_on(c) || !layer_blend_if_is_default(c)) ok = false;
			else if (c->kind == LAYER_GROUP) {
				if (c->blend == BLEND_PASS_THROUGH) ok = gg_pass_group_iso_ok(d, c->id, depth + 1);
				else if (c->blend != BLEND_NORMAL) ok = false;
			} else if (c->blend != BLEND_NORMAL) ok = false;
		}
		compose_kids_unref(kk);
		return ok;
	}
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *c = d->layers[i];
		if (c->parent_id != gid || !c->visible) continue;
		if (c->kind == LAYER_ADJUSTMENT || c->knockout != 0 || gg_fx_on(c) || !layer_blend_if_is_default(c)) return false;
		if (c->kind == LAYER_GROUP) {
			if (c->blend == BLEND_PASS_THROUGH) { if (!gg_pass_group_iso_ok(d, c->id, depth + 1)) return false; }
			else if (c->blend != BLEND_NORMAL) return false;
		} else if (c->blend != BLEND_NORMAL) return false;
	}
	return true;
}

static void gg_build_nodes(GpuGraph *gg, const Document *d, const GpuTreeState *ts) {
	int n = d->nlayers;
	gg->nnodes = 0;
	for (int i = 0; i < n; i++) gg->layer_to_node[i] = -1;
	for (int i = 0; i < n; i++) {
		const Layer *l = d->layers[i];
		bool iso_ok = l->kind == LAYER_GROUP && !l->xf.active && !gg_fx_on(l) && l->knockout == 0 && !gg_has_knockout_below(d, l->id, 0) &&
			(l->blend != BLEND_PASS_THROUGH || gg_pass_group_iso_ok(d, l->id, 0));
		if (iso_ok) {
			int cnt = 0;
			uint64_t fp = gg_group_fp_doc(d, l->id, &cnt, 0);
			if (cnt >= 2) {
				int ni = gg_add_node(gg, (GraphNode){ GNODE_ISO_GROUP, l->id | (1ULL << 62), fp, 0, 0, i, 0, 0, cnt });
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
			int ni = gg_add_node(gg, (GraphNode){ GNODE_NORMAL_RUN, nid, 0ULL, 0, 0, first_li, rstart, k, rlen });
			gg->layer_to_node[first_li] = ni;
		}
		if (k == rstart) k++;
	}
	int ncp = 0;
	for (int k = rk0; k < rk1 && ncp < 16; k++) {
		int li = ts->kid_list[k];
		const Layer *l = d->layers[li];
		if (k - rk0 < 4 || l->clipped) continue;
		if (l->kind == LAYER_ADJUSTMENT || (l->kind == LAYER_GROUP && l->blend == BLEND_PASS_THROUGH)) {
			uint64_t nid = (l->id ^ 0x3C6EF372FE94F82BULL) | (3ULL << 62);
			gg_add_node(gg, (GraphNode){ GNODE_BACKDROP_CP, nid, 0ULL, 0, 0, li, rk0, k, li });
			ncp++;
		}
	}
}

static void gg_size_table(GpuGraph *gg, const Document *d) {
	int tw = (d->w + TILE_SIZE - 1) / TILE_SIZE, th = (d->h + TILE_SIZE - 1) / TILE_SIZE;
	long nt = (long)imax(1, tw) * (long)imax(1, th);
	long est = (long)imax(1, gg->nnodes) * nt;
	uint32_t cap = GG_MIN_HASH_CAP;
	while (cap < GG_MAX_HASH_CAP && (long)cap < est * 2) cap <<= 1;
	if (cap != gg->hash_cap || gg->tomb_count * 4u > gg->hash_cap) gg_rehash(gg, cap);
}

void gpu_graph_sync(GpuGraph *gg, const Document *d, const GpuTreeState *ts, bool same_frame) {
	if (!gg || !d || !ts || !ts->kid_start || !CPHOTO_SW(CPHOTO_GRAPH)) return;
	gg->npending = 0;
	int n = d->nlayers;
	uint64_t tfv = compose_gpu_tf_ver();
	if (same_frame && gg->doc_id == d->id && gg->nlayers == n && gg->topo_rev == d->topo_rev &&
	    gg->parent_rev == d->parent_rev && gg->fp_struct_rev == d->struct_rev && gg->fp_tf_ver == tfv)
		return;
	PC_ZONE_BEGIN("gpu.graph_sync", CAT_UI);
	if (n > gg->l2n_cap) {
		int nc = n < 64 ? 64 : n * 2;
		pc_free(gg->layer_to_node);
		gg->layer_to_node = (int *)pc_alloc((size_t)nc * sizeof(int), MEM_CACHE);
		gg->l2n_cap = nc;
	}
	if (gg->doc_id == d->id && gg->nlayers == n && gg->topo_rev == d->topo_rev &&
	    gg->parent_rev == d->parent_rev && gg->fp_struct_rev == d->struct_rev && gg->fp_tf_ver == tfv) {
		for (int ni = 0; ni < gg->nnodes; ni++) gg_refresh_stable(&gg->nodes[ni]);
		PC_ZONE_END();
		return;
	}
	/* in-place edits (blend, clip, knockout, effects, a transform starting) change which layers form
	 * a run or an isolated group without touching the topology */
	uint64_t sig = gg_shape_sig(d);
	bool rebuilt = false;
	if (gg->doc_id != d->id || gg->nlayers != n || gg->topo_rev != d->topo_rev || gg->parent_rev != d->parent_rev || gg->shape_sig != sig) {
		gg_build_nodes(gg, d, ts);
		gg_size_table(gg, d);
		gg->doc_id = d->id; gg->nlayers = n; gg->topo_rev = d->topo_rev; gg->parent_rev = d->parent_rev; gg->shape_sig = sig;
		rebuilt = true;
	}
	if (n > gg->lfp_cap) {
		int nc = n < 64 ? 64 : n * 2;
		pc_free(gg->lfp); pc_free(gg->lkey);
		gg->lfp = (uint64_t *)pc_calloc((size_t)nc, sizeof(uint64_t), MEM_CACHE);
		gg->lkey = (uint64_t *)pc_calloc((size_t)nc, sizeof(uint64_t), MEM_CACHE);
		gg->lfp_cap = nc;
		rebuilt = true;
	}
	uint32_t gla, glz;
	memcpy(&gla, &d->global_light_angle, 4); memcpy(&glz, &d->global_light_altitude, 4);
	uint64_t gkey = ((uint64_t)gla << 17) ^ ((uint64_t)glz << 5) ^ (tfv * 0xD6E8FEB86659FD93ULL);
	int first_chg = n;
	for (int i = 0; i < n; i++) {
		const Layer *l = d->layers[i];
		uint64_t k = gkey ^ l->id ^ (l->gen * 0x9E3779B97F4A7C15ULL) ^ (l->pixels.ver * 0xBF58476D1CE4E5B9ULL) ^
			(l->mask.ver * 0x94D049BB133111EBULL) ^ ((uint64_t)(uint32_t)l->ox << 32) ^ (uint32_t)l->oy ^
			((uint64_t)(uintptr_t)l->fx_stack * 0x517cc1b727220a95ULL) ^ (l->xf.rev * 0xA0761D6478BD642FULL);
		if (rebuilt || gg->lkey[i] != k || gg->lfp[i] == 0ULL) {
			gg->lkey[i] = k;
			gg->lfp[i] = gg_layer_fp(d, l) | 1ULL;
			if (i < first_chg) first_chg = i;
		}
	}
	uint64_t pref = 0x9E3779B97F4A7C15ULL; int pref_upto = 0;
	for (int ni = 0; ni < gg->nnodes; ni++) {
		GraphNode *gn = &gg->nodes[ni];
		if (!rebuilt && gn->fp != 0ULL && first_chg >= n) { gg_refresh_stable(gn); continue; }
		if (gn->kind == GNODE_ISO_GROUP) {
			int cnt = 0;
			gn->fp = gg_group_fp_doc(d, d->layers[gn->layer_idx]->id, &cnt, 0);
			gn->nlayers = cnt;
		} else if (gn->kind == GNODE_NORMAL_RUN) {
			bool chg = rebuilt || gn->fp == 0ULL;
			for (int k = gn->k0; !chg && k < gn->k1; k++) if (ts->kid_list[k] >= first_chg) chg = true;
			if (chg) {
				uint64_t h = 0x517cc1b727220a95ULL;
				for (int k = gn->k0; k < gn->k1; k++) h = (h ^ gg->lfp[ts->kid_list[k]]) * 0x100000001b3ULL;
				gn->fp = h | 1ULL;
			}
		} else {
			if (rebuilt || gn->fp == 0ULL || first_chg < gn->layer_idx) {
				while (pref_upto < gn->layer_idx && pref_upto < n)
					pref = (pref ^ gg->lfp[pref_upto++]) * 0x100000001b3ULL;
				gn->fp = pref | 1ULL;
			}
		}
		gg_refresh_stable(gn);
	}
	gg->fp_struct_rev = d->struct_rev; gg->fp_tf_ver = tfv;
	PC_ZONE_END();
}

bool gpu_graph_lookup(GpuGraph *gg, int li, int tx, int ty, int step, uint64_t cur_gen,
                      uint32_t *out_buf, uint32_t *out_slot, int *out_skip_k) {
	if (!gg || li < 0 || li >= gg->nlayers || !CPHOTO_SW(CPHOTO_GRAPH)) return false;
	int ni = gg->layer_to_node[li];
	if (ni < 0 || ni >= gg->nnodes) return false;
	const GraphNode *gn = &gg->nodes[ni];
	uint8_t lvl = step >= 8 ? 3 : step >= 4 ? 2 : step >= 2 ? 1 : 0;
	uint32_t h = gg_slot_hash(gg, gn->node_id, tx, ty, lvl);
	for (uint32_t p = 0; p < gg->hash_cap; p++) {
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
		h = (h + 1u) & gg->hash_mask;
	}
	gg_pending_add(gg, ni, tx, ty, step);
	return false;
}

static bool gg_evict_one(GpuGraph *gg, PlatGpuRes *res, uint64_t cur_gen) {
	int best = -1; double best_score = 1e30;
	for (uint32_t i = 0; i < gg->hash_cap; i++) {
		GraphSlot *s = &gg->slots[i];
		if (s->used != 1 || s->last_gen >= cur_gen) continue; /* the harvest passes the older pop_gen: later stamps are this frame's */
		double age = (double)(cur_gen - s->last_gen) + 1.0;
		double score = (double)s->cost / age;
		if (score < best_score) { best_score = score; best = (int)i; }
	}
	if (best < 0) return false;
	plat_gpu_res_free_slot(res, gg->slots[best].buf, gg->slots[best].slot);
	gg->slots[best].used = 2; gg->slot_count--; gg->tomb_count++; gg->epoch++;
	return true;
}

static void gg_store_slot(GpuGraph *gg, PlatGpuRes *res, uint64_t nid, uint64_t fp, uint32_t cost,
                          int tx, int ty, uint8_t lvl, uint64_t cur_gen, const uint8_t *rgba8) {
	if (gg->tomb_count * 4u > gg->hash_cap) gg_rehash(gg, gg->hash_cap);
	uint32_t h = gg_slot_hash(gg, nid, tx, ty, lvl), ins = gg->hash_cap;
	for (uint32_t p = 0; p < gg->hash_cap; p++) {
		GraphSlot *s = &gg->slots[h];
		if (s->used == 0) { if (ins == gg->hash_cap) ins = h; break; }
		if (s->used == 2 && ins == gg->hash_cap) ins = h;
		if (s->used == 1 && s->node_id == nid && s->tx == tx && s->ty == ty && s->level == lvl) {
			plat_gpu_res_upload_tile(res, s->buf, s->slot, rgba8);
			s->fp = fp; s->last_gen = cur_gen; s->cost = (float)cost; gg->epoch++;
			return;
		}
		h = (h + 1u) & gg->hash_mask;
	}
	if (ins == gg->hash_cap) return;
	if (gg->slot_count >= gg->max_slots) gg_evict_one(gg, res, cur_gen);
	uint32_t buf = 0, slot = 0;
	if (!plat_gpu_res_alloc_slot(res, &buf, &slot)) {
		if (!gg_evict_one(gg, res, cur_gen) || !plat_gpu_res_alloc_slot(res, &buf, &slot)) return;
	}
	plat_gpu_res_upload_tile(res, buf, slot, rgba8);
	if (gg->slots[ins].used == 2) gg->tomb_count--;
	gg->slots[ins] = (GraphSlot){ nid, fp, cur_gen, tx, ty, buf, slot, (float)cost, lvl, 1 };
	gg->slot_count++; gg->epoch++;
}

typedef struct {
	const Document *ctx_doc;
	const int *kid_list;
	const GraphNode *nodes;
	const GraphPending *pend;
	uint8_t *rgba_out;
} GgPopJob;

static void gg_pop_worker(void *ctx, int i) {
	GgPopJob *j = (GgPopJob *)ctx;
	const GraphPending *p = &j->pend[i];
	const GraphNode *gn = &j->nodes[p->node_idx];
	int lvl = p->step >= 8 ? 3 : p->step >= 4 ? 2 : p->step >= 2 ? 1 : 0;
	int st = 1 << lvl, dim = TILE_SIZE >> lvl;
	Rect tr = rect_make(p->tx * dim, p->ty * dim, (p->tx + 1) * dim, (p->ty + 1) * dim);
	size_t npix = (size_t)dim * (size_t)dim;
	float *fbuf = (float *)pc_alloc(npix * 4u * sizeof(float), MEM_SCRATCH);
	/* Private document copy per worker: share immutable refcounted kid tree when nlayers matches. */
	Document sub = *j->ctx_doc;
	sub.llist = NULL; sub.kids = NULL; sub.kids_lock = 0; sub.hot = NULL; sub.hot_lock = 0;
	compose_set_subrect_ctx(NULL, p->tx, p->ty, lvl, 0, 0, false);
	if (gn->kind == GNODE_ISO_GROUP) {
		doc_kids_clone(&sub, j->ctx_doc);
		compose_group_tile_isolated(&sub, sub.layers[gn->layer_idx], tr, fbuf);
	} else if (gn->kind == GNODE_BACKDROP_CP) {
		doc_kids_clone(&sub, j->ctx_doc);
		memset(fbuf, 0, npix * 4u * sizeof(float));
		float *ba = (float *)pc_alloc(npix * sizeof(float), MEM_SCRATCH);
		compose_range_bits(&sub, 0, gn->layer_idx, tr, fbuf, ba, NULL, 0);
		pc_free(ba);
	} else {
		int rlen = gn->k1 - gn->k0;
		const Layer **ls = (const Layer **)pc_alloc((size_t)rlen * sizeof(const Layer *), MEM_SCRATCH);
		for (int k = 0; k < rlen; k++) ls[k] = j->ctx_doc->layers[j->kid_list[gn->k0 + k]];
		sub.layers = ls; sub.nlayers = rlen; sub.cap = rlen;
		compose_region(&sub, tr, fbuf);
		pc_free((void *)ls);
	}
	compose_set_subrect_ctx(NULL, -1, -1, 0, 0, 0, false);
	doc_kids_free(&sub);
	uint8_t *dst = j->rgba_out + (size_t)i * TILE_SIZE * TILE_SIZE * 4u;
	if (lvl == 0) {
		raster_pack_rgba8_simd(dst, fbuf, TILE_SIZE * TILE_SIZE);
	} else {
		uint32_t *sm = (uint32_t *)pc_alloc(npix * sizeof(uint32_t), MEM_SCRATCH);
		raster_pack_rgba8_simd((uint8_t *)sm, fbuf, (int)npix);
		for (int y = 0; y < dim; y++) {
			const uint32_t *sr = sm + (size_t)y * (size_t)dim;
			for (int yy = 0; yy < st; yy++) {
				uint32_t *dr = (uint32_t *)(dst + ((size_t)(y * st + yy) * TILE_SIZE) * 4u);
				for (int x = 0; x < dim; x++) {
					uint32_t px = sr[x];
					for (int xx = 0; xx < st; xx++) dr[x * st + xx] = px;
				}
			}
		}
		pc_free(sm);
	}
	pc_free(fbuf);
}

static void gg_pop_job_fn(void *ctx, int i) {
	(void)i;
	GpuGraph *gg = (GpuGraph *)ctx;
	if (gg->pop_np > 0) {
		GgPopJob job = { &gg->pop_doc, gg->pop_kids, gg->pop_nodes, gg->pop_pend, gg->pop_rgba };
		par_for(gg->pop_np, gg_pop_worker, &job);
	}
	plat_xchg(&gg->pop_done, 1);
}

static void gg_pop_harvest(GpuGraph *gg, PlatGpuRes *res) {
	if (!gg->pop_running || plat_cas(&gg->pop_done, 0, 0) == 0) return;
	PC_ZONE_BEGIN("gpu.graph_pop", CAT_UI);
	bool match = gg->pop_doc_id == gg->doc_id && gg->pop_topo == gg->topo_rev && gg->pop_parent == gg->parent_rev;
	if (match && res) {
		plat_gpu_res_upload_begin(res);
		for (int i = 0; i < gg->pop_np; i++) {
			const GraphPending *p = &gg->pop_pend[i];
			uint8_t lvl = p->step >= 8 ? 3 : p->step >= 4 ? 2 : p->step >= 2 ? 1 : 0;
			const uint8_t *tile = gg->pop_rgba + (size_t)i * TILE_SIZE * TILE_SIZE * 4u;
			gg_store_slot(gg, res, gg->pop_nid[i], gg->pop_fp[i], gg->pop_cost[i], p->tx, p->ty, lvl, gg->pop_gen, tile);
			if (lvl == 0) cpu_gg_put(gg->pop_doc_id, gg->pop_nid[i], gg->pop_fp[i], p->tx, p->ty, 0, TILE_SIZE, TILE_SIZE, tile);
		}
		plat_gpu_res_upload_end(res);
	}
	PC_ZONE_END();
	gg_pop_free(gg);
}

void gpu_graph_populate(GpuGraph *gg, PlatGpuRes *res, const Document *d, const GpuTreeState *ts, uint64_t cur_gen) {
	if (!gg || !res || !d || !CPHOTO_SW(CPHOTO_GRAPH)) return;
	gg_pop_harvest(gg, res);
	if (gg->npending <= 0 || gg->pop_running) { if (gg->npending > 0 && gg->pop_running) gg->npending = 0; return; }
	int np = gg->npending;
	for (int i = 0; i < np; i++) {
		const GraphPending *p = &gg->pending[i];
		const GraphNode *gn = &gg->nodes[p->node_idx];
		gg->pop_pend[i] = *p;
		gg->pop_nid[i] = gn->node_id; gg->pop_fp[i] = gn->fp; gg->pop_cost[i] = (uint32_t)imax(1, gn->nlayers);
	}
	gg->pop_np = np; gg->npending = 0;
	gg->pop_doc_id = d->id; gg->pop_topo = d->topo_rev; gg->pop_parent = d->parent_rev; gg->pop_gen = cur_gen;
	compose_kids_ensure(d);
	doc_clone_into(&gg->pop_doc, d);
	gg->pop_nodes = (GraphNode *)pc_alloc((size_t)imax(1, gg->nnodes) * sizeof(GraphNode), MEM_CACHE);
	if (gg->nnodes > 0) memcpy(gg->pop_nodes, gg->nodes, (size_t)gg->nnodes * sizeof(GraphNode));
	gg->pop_nnodes = gg->nnodes;
	int nk = ts->kid_start ? ts->kid_start[1] : 0;
	gg->pop_kids = (int *)pc_alloc((size_t)imax(1, nk) * sizeof(int), MEM_CACHE);
	for (int i = 0; i < nk; i++) gg->pop_kids[i] = ts->kid_list[i];
	gg->pop_nkids = nk;
	gg->pop_rgba = (uint8_t *)pc_alloc((size_t)np * TILE_SIZE * TILE_SIZE * 4u, MEM_SCRATCH);
	gg->pop_done = 0; gg->pop_running = 1;
	JobDesc desc = { JOB_PRIO_FRAME, 1, gg_pop_job_fn, NULL, gg, 0, NULL };
	gg->pop_handle = job_submit(&desc);
	if (gg->pop_handle.seq == 0 && plat_cas(&gg->pop_done, 0, 0) == 0) gg_pop_job_fn(gg, 0);
	gg_pop_harvest(gg, res);
}

/* S1 later: Seed a GPU tile from the highest clean pass-through/adjustment backdrop checkpoint. */
bool gpu_graph_seed_tile(GpuGraph *gg, int tx, int ty, int step, uint64_t cur_gen,
                         int *io_best_li, uint32_t *out_buf, uint32_t *out_slot, bool *out_has_seed) {
	if (!gg || !CPHOTO_SW(CPHOTO_GRAPH)) return false;
	uint8_t lvl = step >= 8 ? 3 : step >= 4 ? 2 : step >= 2 ? 1 : 0;
	bool hit = false;
	for (int ni = gg->nnodes - 1; ni >= 0; ni--) {
		const GraphNode *gn = &gg->nodes[ni];
		if (gn->kind != GNODE_BACKDROP_CP || gn->layer_idx <= *io_best_li) continue;
		uint32_t h = gg_slot_hash(gg, gn->node_id, tx, ty, lvl);
		bool found = false;
		for (uint32_t p = 0; p < gg->hash_cap; p++) {
			GraphSlot *s = &gg->slots[h];
			if (s->used == 0) break;
			if (s->used == 1 && s->node_id == gn->node_id && s->tx == tx && s->ty == ty && s->level == lvl && s->fp == gn->fp) {
				s->last_gen = cur_gen;
				*io_best_li = gn->layer_idx; *out_buf = s->buf; *out_slot = s->slot; *out_has_seed = true;
				found = true; hit = true; break;
			}
			h = (h + 1u) & gg->hash_mask;
		}
		if (found) break;
		gg_pending_add(gg, ni, tx, ty, step);
	}
	return hit;
}

/* GIMP-style lazy per-group CPU projection cache (works at any zoom shift and on render_thread). */
bool compose_graph_cpu_group_get(const Document *d, const Layer *g, int tx, int ty, int shift, int w, int h, float *out_rgba, uint64_t *out_fp) {
	if (out_fp) *out_fp = 0ULL;
	if (!d || !g || tx < 0 || ty < 0 || shift < 0 || shift > 6 || w <= 0 || h <= 0 || !CPHOTO_SW(CPHOTO_GRAPH)) return false;
	if (g->knockout != 0 || gg_fx_on(g) || gg_has_knockout_below(d, g->id, 0)) return false;
	if (g->blend == BLEND_PASS_THROUGH && !gg_pass_group_iso_ok(d, g->id, 0)) return false;
	int cnt = 0;
	uint64_t fp = gg_group_fp_doc(d, g->id, &cnt, 0);
	if (cnt < 2) return false;
	if (out_fp) *out_fp = fp;
	uint64_t nid = g->id | (1ULL << 62);
	uint32_t idx = gg_cpu_hash(d->id, nid, tx, ty, (uint8_t)shift);
	PlatRw *lk = &g_cpu_gg_lock[idx & (GG_CPU_SHARDS - 1u)];
	bool hit = false;
	plat_rw_shared(lk);
	const CpuGraphSlot *s = &g_cpu_gg[idx];
	if (s->used == 1 && s->doc_id == d->id && s->node_id == nid && s->fp == fp &&
	    s->tx == tx && s->ty == ty && s->level == (uint8_t)shift && s->w == (uint16_t)w && s->h == (uint16_t)h && s->rgba8) {
		raster_unpack_rgba8_avx2(out_rgba, s->rgba8, w * h);
		hit = true;
	}
	plat_rw_shared_done(lk);
	return hit;
}

void compose_graph_cpu_group_put(const Document *d, const Layer *g, int tx, int ty, int shift, int w, int h, uint64_t fp, const float *rgba) {
	if (!d || !g || !rgba || !fp || tx < 0 || ty < 0 || shift < 0 || shift > 6 || w <= 0 || h <= 0 || !CPHOTO_SW(CPHOTO_GRAPH)) return;
	uint8_t *tmp = (uint8_t *)pc_alloc((size_t)w * (size_t)h * 4u, MEM_SCRATCH);
	raster_pack_rgba8_simd(tmp, rgba, w * h);
	cpu_gg_put(d->id, g->id | (1ULL << 62), fp, tx, ty, (uint8_t)shift, w, h, tmp);
	pc_free(tmp);
}
