/* Gate for C2 (active-block fine checkpoints) and C3 (persistent drag splits). */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "compose.h"
#include "job.h"
#include "fixture_large.h"
#include "compose_ref.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail;

static void check(bool ok, const char *what) {
	printf("  %-68s %s\n", what, ok ? "ok" : "FAIL");
	if (!ok) g_fail++;
}

static int diff_levels_vs_ref(const Session *s) {
	int w = s->doc->w, h = s->doc->h;
	float *buf = xmalloc((size_t)w * h * 4 * sizeof(float));
	uint8_t *ref0 = xmalloc((size_t)w * h * 4);
	compose_ref_region(s->doc, rect_make(0, 0, w, h), 0, buf);
	compose_store_premul_rgba8(ref0, w, 0, 0, w, h, buf);
	int bad = 0;
	for (int y = 0; y < h; y++) {
		for (int x = 0; x < w; x++) {
			uint8_t got[4];
			cache_px_copy(&s->cache, 0, x, y, got);
			const uint8_t *rp = ref0 + ((size_t)y * w + x) * 4;
			for (int c = 0; c < 4; c++) if (abs((int)got[c] - (int)rp[c]) > 1) { bad++; break; }
		}
	}
	int w1 = s->cache.lw[1], h1 = s->cache.lh[1];
	for (int y = 0; y < h1; y++) {
		int y0 = y * 2, y1 = imin(y0 + 1, h - 1);
		for (int x = 0; x < w1; x++) {
			int x0 = x * 2, x1 = imin(x0 + 1, w - 1);
			const uint8_t *a = ref0 + ((size_t)y0 * w + x0) * 4;
			const uint8_t *b = ref0 + ((size_t)y0 * w + x1) * 4;
			const uint8_t *c = ref0 + ((size_t)y1 * w + x0) * 4;
			const uint8_t *e = ref0 + ((size_t)y1 * w + x1) * 4;
			uint8_t got[4];
			cache_px_copy(&s->cache, 1, x, y, got);
			for (int ch = 0; ch < 4; ch++) {
				int exp = (a[ch] + b[ch] + c[ch] + e[ch] + 2) >> 2;
				if (abs((int)got[ch] - exp) > 2) { bad++; break; }
			}
		}
	}
	xfree(ref0);
	xfree(buf);
	return bad;
}

static bool has_checkpoint_at(const CompCache *c, int hi) {
	for (int k = 0; k < c->nchunks; k++)
		if (c->chunks[k].hi == hi) return true;
	return false;
}

static int find_unclipped_root_near(const Document *d, int target) {
	int i = iclamp(target, 1, d->nlayers - 1);
	while (i > 1 && (d->layers[i]->parent_id != 0 || d->layers[i]->clipped)) i--;
	return i;
}

int main(void) {
	par_init();
	Session s;
	session_init(&s, (Services){ .rasterize_text = fix_rasterize_text });
	printf("test_chunks: C2 active checkpoints & C3 persistent splits\n");

	fixture_build_mixed(&s, 256, 512, 1200, 0xC2001u);
	s.cache.progressive = false;

	int r750 = find_unclipped_root_near(s.doc, 750);
	s.doc->active = r750;
	cache_invalidate_all(&s.cache);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	check(has_checkpoint_at(&s.cache, r750), "C2 exact checkpoint created at root(active) ~750");
	check(s.cache.nchunks > 4, "C2 fine checkpoints populated inside active 512-block");
	check(diff_levels_vs_ref(&s) == 0,
		"C2 initial composite matches reference at levels 0 and 1");

	/* Edit ON active: must hit the exact checkpoint at root(active) */
	long hits0 = s.cache.tree.chunk_hits;
	layer_set_opacity(&s, r750, 0.5f, true);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	check(s.cache.tree.chunk_hits > hits0, "C2 edit on active hits fine/exact checkpoint");
	check(diff_levels_vs_ref(&s) == 0,
		"C2 post-edit on active matches reference at levels 0 and 1");

	/* Edit ABOVE active */
	int r1050 = find_unclipped_root_near(s.doc, 1050);
	layer_set_visible(&s, r1050, false);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	check(diff_levels_vs_ref(&s) == 0,
		"C2 edit above active matches reference at levels 0 and 1");

	/* Move active to 1050, then edit BELOW (at 300), then move active back to 750 (tests orphaned fine checkpoint invalidation!) */
	s.doc->active = r1050;
	layer_set_visible(&s, r1050, true);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	check(has_checkpoint_at(&s.cache, r1050), "C2 active checkpoint moves to ~1050");

	int r300 = find_unclipped_root_near(s.doc, 300);
	layer_set_opacity(&s, r300, 0.35f, true);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	check(diff_levels_vs_ref(&s) == 0,
		"C2 edit below active (~300) matches reference at levels 0 and 1");

	s.doc->active = r750;
	layer_set_opacity(&s, r750, 0.75f, true);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	check(diff_levels_vs_ref(&s) == 0,
		"C2 returning to ~750 after edit below has 0 staleness at levels 0 and 1");

	/* C3: persistent BELOW/ABOVE splits across consecutive drags on the same layer */
	session_new_document(&s, 256, 256, 0, "c3_split");
	for (int k = 0; k < 10; k++) {
		Layer nl; char name[16];
		snprintf(name, sizeof name, "L%d", k);
		layer_init(&nl, s.doc, name);
		float col[4] = { (k % 3) * 0.35f + 0.1f, ((k + 1) % 3) * 0.35f + 0.1f, 0.4f, 0.6f };
		surface_fill_rect(&nl.pixels, rect_make(20 + k * 8, 20 + k * 8, 160 + k * 6, 160 + k * 6), col);
		doc_insert_layer(s.doc, s.doc->nlayers, &nl);
	}
	s.cache.progressive = false;
	s.doc->active = 5;
	s.tool = TOOL_MOVE;
	cache_invalidate_all(&s.cache);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}

	/* Drag 1 on layer 5: populates BELOW and ABOVE */
	tool_down(&s, 100, 100, 1.0f, 0);
	tool_move(&s, 115, 108, 1.0f, 0);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	tool_up(&s, 115, 108, 0);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	check(diff_levels_vs_ref(&s) == 0, "C3 post-drag 1 matches reference");

	/* Drag 2 on layer 5: MUST reuse BELOW and ABOVE on its very first frame */
	long bh0 = s.cache.tree.below_hits, ah0 = s.cache.tree.above_hits;
	tool_down(&s, 115, 108, 1.0f, 0);
	tool_move(&s, 128, 118, 1.0f, 0);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	check(s.cache.tree.below_hits > bh0 && s.cache.tree.above_hits > ah0,
		"C3 consecutive drag on same layer reuses persistent BELOW and ABOVE");
	tool_up(&s, 128, 118, 0);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	check(diff_levels_vs_ref(&s) == 0, "C3 post-drag 2 matches reference");

	/* Edit below (layer 2): invalidates BELOW, keeps ABOVE; drag 3 must still match ref and hit ABOVE */
	layer_set_opacity(&s, 2, 0.25f, true);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	long ah1 = s.cache.tree.above_hits;
	tool_down(&s, 128, 118, 1.0f, 0);
	tool_move(&s, 138, 124, 1.0f, 0);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	check(s.cache.tree.above_hits > ah1, "C3 edit below preserves ABOVE across drag 3");
	tool_up(&s, 138, 124, 0);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	check(diff_levels_vs_ref(&s) == 0, "C3 post-drag 3 after edit below has 0 staleness");

	/* Edit above (layer 8): invalidates ABOVE, keeps BELOW; drag 4 must still match ref and hit BELOW */
	layer_set_opacity(&s, 8, 0.25f, true);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	long bh2 = s.cache.tree.below_hits;
	tool_down(&s, 138, 124, 1.0f, 0);
	tool_move(&s, 146, 130, 1.0f, 0);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	check(s.cache.tree.below_hits > bh2, "C3 edit above preserves BELOW across drag 4");
	tool_up(&s, 146, 130, 0);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	check(diff_levels_vs_ref(&s) == 0, "C3 post-drag 4 after edit above has 0 staleness");

	/* C5: background refine through cached checkpoints on 1200-layer fixture */
	fixture_build_mixed(&s, 256, 512, 1200, 0xC5001u);
	s.cache.progressive = false;
	cache_invalidate_all(&s.cache);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	/* Mark tiles pending at level 1 and kick async refine; must hit cached chunks and match ref */
	long rch0 = s.cache.tree.chunk_hits;
	if (s.cache.pending) {
		s.cache.pending[0] = 1;
		s.cache.pending[1] = 1;
	}
	cache_async_kick(&s.cache, s.doc);
	for (int t = 0; t < 2000 && (cache_async_busy(&s.cache) || cache_refine_pending(&s.cache)); t++) plat_sleep(1);
	cache_async_take_refined(&s.cache);
	check(!cache_refine_pending(&s.cache) && s.cache.tree.chunk_hits > rch0,
		"C5 async refine hits cached checkpoints on 1200-layer fixture");
	check(diff_levels_vs_ref(&s) == 0, "C5 post-refine composite matches reference at levels 0 and 1");

	/* C4: cached Normal runs (>= 8 layers) bordered by hidden, clipped-into, masked and Multiply layers */
	session_new_document(&s, 256, 256, 0, "c4_runs");
	for (int k = 0; k < 28; k++) {
		Layer nl; char name[16];
		snprintf(name, sizeof name, "R%d", k);
		layer_init(&nl, s.doc, name);
		float col[4] = { ((k * 5) % 9) / 9.0f, ((k * 3) % 7) / 7.0f, 0.4f, 0.35f };
		surface_fill_rect(&nl.pixels, rect_make(10 + k * 4, 10 + k * 4, 200, 200), col);
		if (k == 1) nl.visible = false;           /* hidden border */
		if (k == 12) nl.blend = BLEND_MULTIPLY;   /* Multiply border */
		if (k == 14) nl.clipped = true;           /* clips into 13 (clipped-into border!) */
		if (k == 25) { nl.has_mask = true; nl.mask_enabled = true; } /* masked inside run */
		doc_insert_layer(s.doc, s.doc->nlayers, &nl);
	}
	s.cache.progressive = false;
	cache_invalidate_all(&s.cache);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	check(s.cache.nruns >= 2, "C4 partitioned >= 2 Normal runs around hidden/Multiply/clipped borders");
	check(diff_levels_vs_ref(&s) == 0, "C4 initial composite with Normal runs matches reference");
	long th0 = s.cache.tree.hits;
	layer_set_opacity(&s, 0, 0.5f, true); /* edit bottom layer: must hit cached Normal runs above! */
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	check(s.cache.tree.hits > th0, "C4 editing bottom layer hits cached Normal runs above");
	check(diff_levels_vs_ref(&s) == 0, "C4 post-bottom-edit matches reference (0 staleness)");
	layer_set_opacity(&s, 5, 0.8f, true); /* edit inside run 0: must invalidate run 0 only */
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	check(diff_levels_vs_ref(&s) == 0, "C4 editing inside a run invalidates it (0 staleness)");

	/* H5: undo/redo chains as cache swaps on 1200-layer fixture. The per-edit cost gate keeps a
	 * state only when recomposing its dirty tiles costs more than two copies of lvl[0]; first the
	 * gate's decision on a cheap edit, then the swap mechanism with the gate off. */
	fixture_build_mixed(&s, 256, 512, 1200, 0x45001u);
	s.cache.progressive = false;
	cache_invalidate_all(&s.cache);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	{
		int cl = find_unclipped_root_near(s.doc, 600);
		cache_hist_set_cost_gate(1);
		s.cache.tile_ms = 0.001f; /* a cheap document: one tile recomposes in 1 us */
		layer_set_opacity(&s, cl, 0.6f, true);
		while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
		s.cache.tile_ms = 0.001f;
		history_undo(&s);
		bool kept = s.cache.hist_snap[0].valid || s.cache.hist_snap[1].valid;
		check(!kept, "H5 cost gate: a cheap undo keeps no copy of the display");
		while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
		check(diff_levels_vs_ref(&s) == 0, "H5 cost gate: the recomposed undo matches reference");
		s.cache.tile_ms = 1000.0f; /* an expensive one: recomposing any tile costs 1 s */
		history_redo(&s);
		kept = s.cache.hist_snap[0].valid || s.cache.hist_snap[1].valid;
		check(kept, "H5 cost gate: an expensive redo keeps the state it left");
		while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
		cache_hist_set_cost_gate(0);
	}
	fixture_build_mixed(&s, 256, 512, 1200, 0x45001u);
	s.cache.progressive = false;
	cache_invalidate_all(&s.cache);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	int hli = find_unclipped_root_near(s.doc, 600);
	layer_set_opacity(&s, hli, 0.4f, true);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	layer_set_visible(&s, hli, false);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	/* the first undo recomposes (a state's display is kept when history leaves it); after one
	 * round trip both states are kept */
	history_undo(&s);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	check(diff_levels_vs_ref(&s) == 0, "H5 first undo (recomposed) matches reference");
	history_redo(&s);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	history_undo(&s);
	check(rect_is_empty(cache_update(&s.cache, s.doc)), "H5 undo swaps cached display buffer with 0 tiles composed");
	check(diff_levels_vs_ref(&s) == 0, "H5 post-undo composite matches reference (0 staleness)");
	history_redo(&s);
	check(rect_is_empty(cache_update(&s.cache, s.doc)), "H5 redo swaps cached display buffer with 0 tiles composed");
	check(diff_levels_vs_ref(&s) == 0, "H5 post-redo composite matches reference (0 staleness)");
	history_undo(&s); history_undo(&s);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	check(diff_levels_vs_ref(&s) == 0, "H5 multi-step undo chain matches reference (0 staleness)");

	cache_hist_set_cost_gate(-1);
	session_close_document(&s);
	printf("test_chunks: %s\n", g_fail ? "FAILED" : "OK");
	return g_fail ? 1 : 0;
}
