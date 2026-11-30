/* Review probe 2026-11-30: the nested tree test_invariants now builds, made by hand so every commit
 * gets the same document; invert on the clip base, cached composite against compose_ref. */
#define PC_MEM_TAG MEM_SCRATCH
#include "compose.h"
#include "../../tests/compose_ref.h"
#include "engine.h"
#include "plat.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define W 160
#define H 120

static Session g_s;

static void settle(void) { while (!rect_is_empty(cache_update(&g_s.cache, g_s.doc))) {} }

static long long stale(void) {
	settle();
	cache_refine_all(&g_s.cache, g_s.doc);
	size_t n = (size_t)W * H * 4;
	float *f = xmalloc(n * sizeof(float));
	uint8_t *q = xmalloc(n);
	compose_ref_region(g_s.doc, rect_make(0, 0, W, H), 0, f);
	compose_store_premul_rgba8(q, W, 0, 0, W, H, f);
	long long d = 0;
	for (size_t i = 0; i < n; i++) d += g_s.cache.lvl[0][i] != q[i];
	xfree(f);
	xfree(q);
	return d;
}

static uint64_t add(const char *name, LayerKind k, uint64_t parent, Rect fill, float r, float g, float b) {
	Document *d = g_s.doc;
	Layer l;
	layer_init(&l, d, name);
	l.kind = k;
	l.parent_id = parent;
	if (k == LAYER_ADJUSTMENT) { l.adjust = adjust_default(ADJ_LEVELS); adj_lut_prepare(&l.adjust); }
	if (k == LAYER_GROUP) l.expanded = true;
	if (k == LAYER_RASTER && !rect_is_empty(fill)) { float c[4] = { r, g, b, 1 }; surface_fill_rect(&l.pixels, fill, c); }
	uint64_t id = l.id;
	doc_insert_layer(d, d->nlayers, &l);
	return id;
}

int main(int argc, char **argv) {
	job_init(0);
	session_init(&g_s, (Services){ 0 });
	session_new_document(&g_s, W, H, 0, "probe");
	Document *d = g_s.doc;
	/* ids are needed before the groups exist: reserve them by building bottom-up, groups last,
	 * then patch parent ids */
	uint64_t l1 = add("Layer 1", LAYER_RASTER, 0, rect_make(5, 70, 55, 115), 0.2f, 0.7f, 0.4f);
	uint64_t l2 = add("Layer 2", LAYER_RASTER, 0, rect_make(10, 10, 110, 60), 0.8f, 0.2f, 0.1f);
	uint64_t l3 = add("Layer 3", LAYER_RASTER, 0, rect_make(30, 25, 120, 45), 0.95f, 0.85f, 0.1f);
	uint64_t lv = add("Levels", LAYER_ADJUSTMENT, 0, rect_make(0, 0, 0, 0), 0, 0, 0);
	uint64_t ng = add("Normal Group", LAYER_GROUP, 0, rect_make(0, 0, 0, 0), 0, 0, 0);
	uint64_t pt = add("PT Group", LAYER_GROUP, 0, rect_make(0, 0, 0, 0), 0, 0, 0);
	d = g_s.doc;
	doc_layer_mut(d, doc_find_layer_by_id(d, l1))->parent_id = pt;
	doc_layer_mut(d, doc_find_layer_by_id(d, l2))->parent_id = ng;
	Layer *m3 = doc_layer_mut(d, doc_find_layer_by_id(d, l3));
	m3->parent_id = ng;
	m3->clipped = true;
	doc_layer_mut(d, doc_find_layer_by_id(d, lv))->parent_id = ng;
	Layer *mg = doc_layer_mut(d, doc_find_layer_by_id(d, ng));
	mg->parent_id = pt;
	mg->blend = BLEND_NORMAL;
	mg->opacity = 0.85f;
	doc_layer_mut(d, doc_find_layer_by_id(d, pt))->blend = BLEND_PASS_THROUGH;
	bool mask = argc < 2 || strcmp(argv[1], "nomask") != 0;
	g_s.doc->active = doc_find_layer_by_id(g_s.doc, l2);
	if (mask) { layer_add_mask(&g_s, false); g_s.mask_edit = false; }
	cache_invalidate_all(&g_s.cache);
	history_push(&g_s, "built");
	printf("built (mask=%d): stale %lld\n", mask, stale());
	layer_select(&g_s, doc_find_layer_by_id(g_s.doc, l2));
	cmd_run(&g_s, "image.adjustments.invert");
	printf("invert on clip base: stale %lld\n", stale());
	return 0;
}
