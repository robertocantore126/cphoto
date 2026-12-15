/* X3: Unified incremental render graph (L3).
 * Replaces ad-hoc per-cache invalidation with one DAG of layer/clip/run/group/adjust/display nodes,
 * per-node GPU/CPU backend selection, input-revision keying, and ancestor-cone invalidation. */
#ifndef PC_COMPOSE_GRAPH_H
#define PC_COMPOSE_GRAPH_H

#include "compose.h"
#include "compose_tree.h"

typedef enum {
	RG_NODE_LAYER = 0,
	RG_NODE_CLIP_STACK = 1,
	RG_NODE_NORMAL_RUN = 2,
	RG_NODE_GROUP_ISO = 3,
	RG_NODE_GROUP_PASS = 4,
	RG_NODE_ADJUST = 5,
	RG_NODE_DISPLAY = 6
} RgNodeKind;

typedef enum {
	RG_BACKEND_GPU = 0,
	RG_BACKEND_CPU = 1
} RgBackend;

typedef struct {
	uint64_t node_id;      /* stable id: layer->id for layers/groups, synthetic for runs/display */
	uint64_t input_rev;    /* hash of own state + child input_revs */
	int32_t parent_node;   /* index of parent node in RenderGraph.nodes, or -1 for root */
	int32_t layer_lo;      /* inclusive layer index range in Document */
	int32_t layer_hi;      /* exclusive layer index range */
	uint8_t kind;          /* RgNodeKind */
	uint8_t backend;       /* RgBackend (per-node GPU vs CPU selection) */
	uint8_t dirty;         /* marked dirty by cone invalidation */
	uint8_t pad;
} RgNode;

typedef struct {
	RgNode *nodes;
	int nnodes, cap, root_node;
	int *layer_to_node;    /* maps Document layer index -> RgNode index */
	int l2n_cap;
	uint64_t doc_id, struct_rev;
	int nlayers;
	uint64_t hits, misses, cone_invals;
} RenderGraph;

void rg_init(RenderGraph *rg);
void rg_free(RenderGraph *rg);

/* Sync graph topology and per-node input revisions from d (O(1) when struct_rev unchanged). */
void rg_sync(RenderGraph *rg, const Document *d);

/* Invalidate ONLY the ancestor cone above layer_idx over dirty_rect in tc.
 * Returns number of nodes invalidated in the cone (O(depth)). */
int rg_invalidate_layer(RenderGraph *rg, TreeCache *tc, const Document *d, int layer_idx, Rect dirty_rect);

/* Evaluate tile (tx, ty) at mip shift through the graph + TreeCache.
 * Returns true if served from cache, false if freshly composed. */
bool rg_eval_tile(RenderGraph *rg, TreeCache *tc, const Document *d, int tx, int ty, int shift, float *out_rgba);

/* Query per-node backend (GPU vs CPU) for a document layer index. */
RgBackend rg_layer_backend(const RenderGraph *rg, int layer_idx);

/* X9 + X4: Idle pre-warm of view tiles in tc up to budget_ms deadline. Returns tiles warmed. */
int rg_prewarm_view(RenderGraph *rg, TreeCache *tc, const Document *d, Rect view_rect, int shift, double budget_ms);

#endif
