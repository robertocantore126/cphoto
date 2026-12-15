/* X3: Unified incremental render graph implementation (L3). */
#define PC_MEM_TAG MEM_CACHE
#include "compose_graph.h"
#include "adjust.h"
#include "job.h"
#include "trace/trace.h"
#include <string.h>

#define RG_DISPLAY_ID 0x5247444953504C59ULL

void rg_init(RenderGraph *rg) {
	if (rg) memset(rg, 0, sizeof *rg);
}

void rg_free(RenderGraph *rg) {
	if (!rg) return;
	pc_free(rg->nodes);
	pc_free(rg->layer_to_node);
	memset(rg, 0, sizeof *rg);
}

static int rg_push_node(RenderGraph *rg, RgNode n) {
	if (rg->nnodes >= rg->cap) {
		int nc = rg->cap < 64 ? 64 : rg->cap * 2;
		RgNode *nn = (RgNode *)pc_alloc((size_t)nc * sizeof(RgNode), MEM_CACHE);
		if (rg->nnodes > 0) memcpy(nn, rg->nodes, (size_t)rg->nnodes * sizeof(RgNode));
		pc_free(rg->nodes);
		rg->nodes = nn;
		rg->cap = nc;
	}
	rg->nodes[rg->nnodes] = n;
	return rg->nnodes++;
}

static uint8_t rg_pick_backend(const Document *d, const Layer *l) {
	if (!l->visible) return RG_BACKEND_GPU;
	bool has_fx = l->fx && l->fx->on && l->opacity > 0.0f && l->fx_stack && (l->fx_stack->next + l->fx_stack->nover > 0);
	if (l->kind == LAYER_ADJUSTMENT && (l->adjust.kind == ADJ_EQUALIZE ||
		(l->adjust.kind == ADJ_PHOTO_LOOK && adj_look_has_spatial(&l->adjust))))
		return RG_BACKEND_CPU;
	if (l->knockout == 2 && d->nlayers > 0 && d->layers[0]->is_background) return RG_BACKEND_CPU;
	if (l->blend_interior && has_fx && l->fx_stack->nover > 0) return RG_BACKEND_CPU;
	if (l->kind == LAYER_GROUP && has_fx && (l->blend_interior || compose_fx_use_isolated(l))) return RG_BACKEND_CPU;
	return RG_BACKEND_GPU;
}

static uint64_t rg_layer_rev(const Layer *l) {
	uint64_t h = l->id ^ (l->gen * 0x9E3779B97F4A7C15ULL) ^ (l->pixels.ver * 0xBF58476D1CE4E5B9ULL) ^
		(l->mask.ver * 0x517CC1B727220A95ULL) ^ ((uint64_t)(uint32_t)l->ox << 32) ^ (uint32_t)l->oy;
	return h ^ ((uint64_t)l->visible << 63) ^ ((uint64_t)(l->blend & 63) << 56);
}

void rg_sync(RenderGraph *rg, const Document *d) {
	if (!rg || !d) return;
	if (rg->doc_id == d->id && rg->struct_rev == d->struct_rev && rg->nlayers == d->nlayers && rg->nnodes > 0)
		return;
	PC_ZONE_BEGIN("rg.sync", CAT_UI);
	int n = d->nlayers;
	if (n > rg->l2n_cap) {
		int nc = rg->l2n_cap < 64 ? 64 : rg->l2n_cap * 2;
		while (nc < n) nc *= 2;
		pc_free(rg->layer_to_node);
		rg->layer_to_node = (int *)pc_alloc((size_t)nc * sizeof(int), MEM_CACHE);
		rg->l2n_cap = nc;
	}
	rg->nnodes = 0;
	RgNode root = { RG_DISPLAY_ID ^ d->id, d->struct_rev, -1, 0, n, RG_NODE_DISPLAY, RG_BACKEND_GPU, 0, 0 };
	rg->root_node = rg_push_node(rg, root);

	const DocHotTable *hot = doc_hot_ensure(d);
	for (int i = 0; i < n; i++) {
		const Layer *l = d->layers[i];
		uint8_t kind = RG_NODE_LAYER;
		if (l->kind == LAYER_GROUP) kind = (l->blend == BLEND_PASS_THROUGH) ? RG_NODE_GROUP_PASS : RG_NODE_GROUP_ISO;
		else if (l->kind == LAYER_ADJUSTMENT) kind = RG_NODE_ADJUST;
		else if (l->clipped) kind = RG_NODE_CLIP_STACK;
		RgNode nd = {
			l->id, rg_layer_rev(l), rg->root_node, i, i + 1,
			kind, rg_pick_backend(d, l), 0, 0
		};
		rg->layer_to_node[i] = rg_push_node(rg, nd);
	}
	/* Wire parent_node pointers using the X1 hot table in O(N) */
	for (int i = 0; i < n; i++) {
		int ni = rg->layer_to_node[i];
		int pidx = hot ? hot->rows[i].parent_idx : (d->layers[i]->parent_id ? doc_find_layer_by_id(d, d->layers[i]->parent_id) : -1);
		rg->nodes[ni].parent_node = (pidx >= 0 && pidx < n) ? rg->layer_to_node[pidx] : rg->root_node;
	}
	/* Propagate child input revisions up to ancestor groups and root */
	for (int i = 0; i < n; i++) {
		int cur = rg->layer_to_node[i];
		uint64_t rev = rg->nodes[cur].input_rev;
		for (int hop = 0, p = rg->nodes[cur].parent_node; hop < 32 && p >= 0; hop++, p = rg->nodes[p].parent_node)
			rg->nodes[p].input_rev = (rg->nodes[p].input_rev ^ rev) * 0x100000001b3ULL;
	}
	rg->doc_id = d->id;
	rg->struct_rev = d->struct_rev;
	rg->nlayers = n;
	PC_ZONE_END();
}

int rg_invalidate_layer(RenderGraph *rg, TreeCache *tc, const Document *d, int layer_idx, Rect dirty_rect) {
	if (!rg || !d || layer_idx < 0 || layer_idx >= d->nlayers) return 0;
	rg_sync(rg, d);
	if (layer_idx >= rg->l2n_cap) return 0;
	int cur = rg->layer_to_node[layer_idx], count = 0;
	for (int hop = 0; hop < 32 && cur >= 0 && cur < rg->nnodes; hop++) {
		RgNode *nd = &rg->nodes[cur];
		nd->dirty = 1;
		nd->input_rev = (nd->input_rev ^ 0x9E3779B97F4A7C15ULL) * 0x100000001b3ULL;
		if (tc) tree_cache_inval_node_rect_kind(tc, nd->node_id, dirty_rect, TREE_TILE_FULL);
		count++;
		cur = nd->parent_node;
	}
	rg->cone_invals += (uint64_t)count;
	return count;
}

bool rg_eval_tile(RenderGraph *rg, TreeCache *tc, const Document *d, int tx, int ty, int shift, float *out_rgba) {
	if (!rg || !d || !out_rgba) return false;
	rg_sync(rg, d);
	int s = 1 << shift;
	Rect r = rect_isect(rect_make(tx * TILE_SIZE, ty * TILE_SIZE, (tx + 1) * TILE_SIZE, (ty + 1) * TILE_SIZE),
		rect_make(0, 0, imax(1, (d->w + s - 1) >> shift), imax(1, (d->h + s - 1) >> shift)));
	int w = rect_w(r), h = rect_h(r);
	if (w <= 0 || h <= 0) return false;
	uint64_t root_id = rg->nodes[rg->root_node].node_id;
	bool use_cache = tc && !cphoto_env_opt_in("CPHOTO_NO_RENDER_GRAPH");
	if (use_cache) {
		TreeTile *tt = tree_cache_get(tc, root_id, tx, ty, shift, TREE_TILE_FULL);
		if (tt && tt->w == w && tt->h == h) {
			tree_unpack_premul_u16(out_rgba, tt->px, (size_t)w * h);
			tree_tile_release(tt);
			rg->hits++;
			return true;
		}
		if (tt) tree_tile_release(tt);
	}
	uint64_t t0 = plat_ticks();
	compose_region_shift(d, r, shift, out_rgba);
	if (use_cache) {
		uint32_t us = (uint32_t)imax(1, (int)(trace_ticks_ms(plat_ticks() - t0) * 1000.0));
		tree_cache_put_cost(tc, root_id, tx, ty, shift, TREE_TILE_FULL, w, h, out_rgba, us, (uint32_t)imax(1, d->nlayers));
	}
	rg->misses++;
	return false;
}

RgBackend rg_layer_backend(const RenderGraph *rg, int layer_idx) {
	if (!rg || layer_idx < 0 || layer_idx >= rg->nlayers) return RG_BACKEND_CPU;
	int ni = rg->layer_to_node[layer_idx];
	return (ni >= 0 && ni < rg->nnodes) ? (RgBackend)rg->nodes[ni].backend : RG_BACKEND_CPU;
}

int rg_prewarm_view(RenderGraph *rg, TreeCache *tc, const Document *d, Rect view_rect, int shift, double budget_ms) {
	if (!rg || !tc || !d || budget_ms <= 0.0) return 0;
	rg_sync(rg, d);
	int s = 1 << shift;
	Rect bounds = rect_make(0, 0, imax(1, (d->w + s - 1) >> shift), imax(1, (d->h + s - 1) >> shift));
	Rect vr = rect_isect(rect_make(view_rect.x0 >> shift, view_rect.y0 >> shift,
		(view_rect.x1 + s - 1) >> shift, (view_rect.y1 + s - 1) >> shift), bounds);
	if (rect_is_empty(vr)) return 0;
	uint64_t dl = job_deadline_from_ms(budget_ms);
	float *tmp = (float *)pc_alloc((size_t)TILE_SIZE * TILE_SIZE * 4u * sizeof(float), MEM_SCRATCH);
	int warmed = 0;
	for (int ty = tile_of(vr.y0); ty <= tile_of(vr.y1 - 1); ty++) {
		for (int tx = tile_of(vr.x0); tx <= tile_of(vr.x1 - 1); tx++) {
			if (warmed > 0 && (job_frame_pending() || job_deadline_expired(dl))) goto done;
			if (!rg_eval_tile(rg, tc, d, tx, ty, shift, tmp)) warmed++;
		}
	}
done:
	pc_free(tmp);
	return warmed;
}
