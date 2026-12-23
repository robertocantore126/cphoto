/* Gate for Step 2 (cached layer tree in premultiplied u16 RGBA):
 * 1. Isolated groups keep the picture of each tile (compose_graph_cpu_group_get); editing outside a group
 *    uses the kept pictures without recomposing its children.
 * 2. Moving a layer inside an isolated group uses splitting points (TREE_TILE_BELOW / ABOVE)
 *    and leaves unrelated sibling groups cached.
 * 3. Every step matches the independent per-pixel reference (compose_ref_region) within 1/255. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "compose_ref.h"
#include "fixture_large.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>
#include <stdlib.h>

static int g_fail;

static void check(bool ok, const char *what) {
	printf("  %-68s %s\n", what, ok ? "ok" : "FAIL");
	if (!ok) g_fail++;
}

static void stroke(Session *s, double x0, double y0, double x1, double y1, float r, float g, float b) {
	session_set_tool(s, TOOL_BRUSH);
	s->fg[0] = r; s->fg[1] = g; s->fg[2] = b; s->fg[3] = 1.0f;
	tool_down(s, x0, y0, 1.0f, 0);
	for (int i = 1; i <= 8; i++)
		tool_move(s, x0 + (x1 - x0) * i / 8.0, y0 + (y1 - y0) * i / 8.0, 1.0f, 0);
	tool_up(s, x1, y1, 0);
}

static long long diff_vs_ref(const Session *s, int tol) {
	const Document *d = s->doc;
	float *buf = pc_alloc((size_t)d->w * d->h * 4 * sizeof(float), MEM_SCRATCH);
	uint8_t *ref = pc_alloc((size_t)d->w * d->h * 4, MEM_SCRATCH);
	compose_ref_region(d, rect_make(0, 0, d->w, d->h), 0, buf);
	compose_store_premul_rgba8(ref, d->w, 0, 0, d->w, d->h, buf);
	size_t n = (size_t)d->w * d->h * 4;
	long long diff = 0;
	for (size_t i = 0; i < n; i++)
		diff += abs((int)s->cache.lvl[0][i] - (int)ref[i]) > tol;
	pc_free(ref);
	pc_free(buf);
	return diff;
}

int main(void) {
	par_init(); trace_init(); trace_set_enabled(true); /* the counters below */
	printf("test_tree_cache: cached layer tree & splitting points\n");

	Session s;
	session_init(&s, (Services){ 0 });
	session_new_document(&s, 512, 512, 0, "tree-cache");
	s.brush.size = 32;

	/* Isolated group A (Normal blend, 2 layers inside) */
	cmd_run(&s, "layer.new");
	stroke(&s, 40, 40, 220, 220, 0.9f, 0.2f, 0.2f);
	cmd_run(&s, "layer.new");
	stroke(&s, 60, 200, 240, 60, 0.2f, 0.8f, 0.2f);
	layer_select(&s, 1);
	layer_select_toggle(&s, 2);
	int gA = layer_group_selected(&s);
	doc_layer_mut(s.doc, gA)->blend = BLEND_NORMAL;
	doc_layer_mut(s.doc, gA)->opacity = 0.9f;
	doc_layer_mut(s.doc, gA)->expanded = false; /* the next layers go above it, not into it */

	/* Isolated group B (Normal blend, 3 layers inside: bottom, mid, top) */
	for (int k = 0; k < 3; k++) {
		cmd_run(&s, "layer.new");
		stroke(&s, 260, 60 + k * 40, 460, 240 + k * 40, 0.2f + 0.3f * k, 0.3f, 0.9f);
	}
	int b0 = s.doc->nlayers - 3;
	layer_select(&s, b0);
	layer_select_toggle(&s, b0 + 1);
	layer_select_toggle(&s, b0 + 2);
	int gB = layer_group_selected(&s);
	doc_layer_mut(s.doc, gB)->blend = BLEND_NORMAL;
	int mid_idx = gB - 2;

	/* Top-level layer above both groups */
	s.doc->active = s.doc->nlayers - 1;
	doc_layer_mut(s.doc, s.doc->active)->expanded = false; /* an open group would take the new layer in */
	cmd_run(&s, "layer.new");
	stroke(&s, 20, 400, 480, 440, 0.1f, 0.1f, 0.8f);

	cache_invalidate_all(&s.cache);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	check(diff_vs_ref(&s, 1) == 0, "initial composite with isolated groups matches reference");
	trace_frame_end();
	check(trace_counter_total(C_GROUP_PIC_MISS) > 0, "pictures of the groups made on initial compose");

	/* Everything again with nothing changed in the groups: their kept pictures are used, none is made again */
	int64_t h0 = trace_counter_total(C_GROUP_PIC_HIT), m0 = trace_counter_total(C_GROUP_PIC_MISS);
	cache_invalidate_all(&s.cache);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	trace_frame_end();
	check(trace_counter_total(C_GROUP_PIC_HIT) > h0 && trace_counter_total(C_GROUP_PIC_MISS) == m0, "redrawing everything uses the kept pictures of the groups");

	/* Edit top-level layer: neither GroupA nor GroupB is composed again */
	stroke(&s, 40, 420, 460, 460, 0.8f, 0.8f, 0.1f);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	trace_frame_end();
	check(trace_counter_total(C_GROUP_PIC_MISS) == m0, "editing top-level layer composes no group again");
	check(diff_vs_ref(&s, 1) == 0, "composite after top-level edit matches reference");

	/* Move middle layer inside GroupB: uses splitting points inside GroupB and hits GroupA! */
	layer_select(&s, mid_idx);
	session_set_tool(&s, TOOL_MOVE);
	long bh0 = s.cache.tree.below_hits, ah0 = s.cache.tree.above_hits;
	tool_down(&s, 350, 180, 1.0f, 0);
	for (int step = 1; step <= 4; step++) {
		tool_move(&s, 350 + step * 10, 180 + step * 5, 1.0f, 0);
		while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
		check(diff_vs_ref(&s, 1) == 0, "mid-drag inside GroupB matches reference");
	}
	check(s.cache.tree.below_hits > bh0, "drag inside GroupB hit TREE_TILE_BELOW");
	check(s.cache.tree.above_hits > ah0, "drag inside GroupB hit TREE_TILE_ABOVE");
	tool_up(&s, 390, 200, 0);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	check(diff_vs_ref(&s, 1) == 0, "post-drag composite matches reference");
	m0 = trace_counter_total(C_GROUP_PIC_MISS);
	cache_invalidate_all(&s.cache);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	trace_frame_end();
	check(trace_counter_total(C_GROUP_PIC_MISS) > m0, "self-check: a group that changed is composed again");

	/* Implicit chunk cache (>= 128 layers): editing 1 layer must hit cached chunks for all others */
	session_new_document(&s, 512, 512, 0, "chunks");
	for (int k = 0; k < 192; k++) {
		Layer nl;
		char name[32];
		snprintf(name, sizeof name, "L%d", k);
		layer_init(&nl, s.doc, name);
		if (k % 17 == 5) nl.blend = BLEND_MULTIPLY;
		else if (k % 17 == 11) nl.blend = BLEND_SCREEN;
		float col[4] = { (k % 7) / 7.0f, ((k * 3) % 7) / 7.0f, ((k * 5) % 7) / 7.0f, 0.25f };
		surface_fill_rect(&nl.pixels, rect_make((k * 13) % 380, (k * 17) % 380, (k * 13) % 380 + 120, (k * 17) % 380 + 120), col);
		doc_insert_layer(s.doc, s.doc->nlayers, &nl);
		if (k == 80) layer_new_adjustment(&s, ADJ_INVERT);
	}
	cache_invalidate_all(&s.cache);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	check(s.cache.nchunks >= 3, "chunk table built for 193-layer document");
	check(diff_vs_ref(&s, 1) == 0, "initial chunked composite matches reference");
	long ch0 = s.cache.tree.chunk_hits;
	layer_set_visible(&s, s.doc->nlayers - 1, false);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	check(s.cache.tree.chunk_hits > ch0, "toggling top layer hits cached chunks for lower layers");
	check(diff_vs_ref(&s, 1) == 0, "post-toggle chunked composite matches reference");

	/* L1: banded compose over cached checkpoints must match compose_ref_region */
	compose_set_tile_bands(true);
	long ch1 = s.cache.tree.chunk_hits;
	layer_set_visible(&s, s.doc->nlayers - 1, true);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	check(s.cache.tree.chunk_hits > ch1, "L1 banded compose hits cached checkpoints");
	check(diff_vs_ref(&s, 1) == 0, "L1 banded compose over cached checkpoints matches reference");

	/* L2: band-granular slicing on 1200-layer fixture with 1 ms budget */
	fixture_build_mixed(&s, 256, 512, 1200, 0x1200u);
	s.cache.progressive = false;
	s.cache.slice_ms = 1.0f;
	cache_invalidate_all(&s.cache);
	int slices = 0;
	do {
		cache_update(&s.cache, s.doc);
		slices++;
	} while (s.cache.slice_pending && slices < 200);
	s.cache.slice_ms = 0.0f;
	check(!s.cache.slice_pending && slices >= 1, "L2 band-sliced 1200-layer compose completes within budget");
	check(diff_vs_ref(&s, 1) == 0, "L2 band-sliced 1200-layer composite matches reference");

	/* C1: cost-per-byte eviction retains expensive checkpoint over MRU cheap group tile */
	{
		TreeCache tc;
		size_t one = (size_t)256 * 256 * 4 * sizeof(uint16_t) + sizeof(TreeTile);
		tree_cache_init(&tc, one * 2 + 1024);
		float *buf = xcalloc(256 * 256 * 4, sizeof(float));
		tree_cache_put_cost(&tc, 1, 0, 0, 0, TREE_TILE_FULL, 256, 256, buf, 50, 1);
		tree_cache_put_cost(&tc, 2, 0, 0, 0, TREE_TILE_CHUNK, 256, 256, buf, 50000, 512);
		TreeTile *touch = tree_cache_get(&tc, 1, 0, 0, 0, TREE_TILE_FULL);
		if (touch) tree_tile_release(touch); /* cheap tile is now MRU, expensive is LRU */
		tree_cache_put_cost(&tc, 3, 0, 0, 0, TREE_TILE_CHUNK, 256, 256, buf, 1000, 64);
		TreeTile *cheap = tree_cache_get(&tc, 1, 0, 0, 0, TREE_TILE_FULL);
		TreeTile *exp = tree_cache_get(&tc, 2, 0, 0, 0, TREE_TILE_CHUNK);
		check(cheap == NULL && exp != NULL, "C1 cost-per-byte eviction drops cheap MRU tile, keeps expensive checkpoint");
		if (cheap) tree_tile_release(cheap);
		if (exp) tree_tile_release(exp);
		xfree(buf);
		tree_cache_free(&tc);
	}

	/* per-document cache decisions (C2 fine checkpoints, C4 runs, C5 cached refine): they are used
	 * only when what they keep fits in three quarters of the tree cache. A 4096x4096 document (256
	 * tiles) with a 1 GB cache holds ~4 tiles per tile position, not the 25 checkpoints or 300
	 * runs of the 4K stress doc; a 64-tile document holds them. */
	{
		CompCache fc;
		memset(&fc, 0, sizeof fc);
		fc.tree.budget = 1ULL << 30;
		fc.tw = 16; fc.th = 16;
		check(cache_checkpoints_fit(&fc, 4), "fit: 4 cached tiles per position fit 1 GB on 4096x4096");
		check(!cache_checkpoints_fit(&fc, 25), "fit: 25 checkpoints per position do not (C5 off there)");
		check(!cache_checkpoints_fit(&fc, 300), "fit: 300 runs per position do not (C4 trimmed there)");
		fc.tw = 4; fc.th = 4;
		check(cache_checkpoints_fit(&fc, 25), "fit: 25 checkpoints fit on a 1024x1024 document");
	}

	session_close_document(&s);
	printf("test_tree_cache: %s\n", g_fail ? "FAILED" : "OK");
	return g_fail ? 1 : 0;
}
