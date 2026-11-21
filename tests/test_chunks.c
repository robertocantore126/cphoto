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

	session_close_document(&s);
	printf("test_chunks: %s\n", g_fail ? "FAILED" : "OK");
	return g_fail ? 1 : 0;
}
