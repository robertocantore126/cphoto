/* Review probe 2026-11-30 (ed6ba4d): layer.new with a clipping base active, and the cached
 * composite against compose_ref afterwards. */
#define PC_MEM_TAG MEM_SCRATCH
#include "compose.h"
#include "../../tests/compose_ref.h"
#include "engine.h"
#include "plat.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define W 256
#define H 256

static Session g_s;

static long long stale(void) {
	cache_update(&g_s.cache, g_s.doc);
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

static void fill_active(float r, float g, float b, Rect rc) {
	Layer *l = doc_layer_mut(g_s.doc, g_s.doc->active);
	float col[4] = { r, g, b, 1.0f };
	surface_fill_rect(&l->pixels, rc, col);
	session_invalidate_layer(&g_s, l);
	session_invalidate(&g_s, rc);
}

int main(void) {
	job_init(0);
	session_init(&g_s, (Services){ 0 });
	session_new_document(&g_s, W, H, 0, "probe");
	cmd_run(&g_s, "layer.new"); /* base A */
	fill_active(0.9f, 0.1f, 0.1f, rect_make(40, 40, 200, 200));
	int a = g_s.doc->active;
	cmd_run(&g_s, "layer.new"); /* B, clipped to A */
	fill_active(0.1f, 0.2f, 0.9f, rect_make(0, 0, W, H));
	doc_layer_mut(g_s.doc, g_s.doc->active)->clipped = true;
	session_invalidate(&g_s, doc_bounds(g_s.doc));
	printf("before: stale bytes %lld\n", stale());
	layer_select(&g_s, a);
	cmd_run(&g_s, "layer.new");
	Document *d = g_s.doc;
	for (int i = 0; i < d->nlayers; i++)
		printf("  L%d %-12s clipped=%d parent=%llu%s\n", i, d->layers[i]->name, d->layers[i]->clipped,
			(unsigned long long)d->layers[i]->parent_id, i == d->active ? "  <- active" : "");
	printf("after layer.new with the clipping base active: stale bytes %lld\n", stale());

	/* invert on a masked layer inside a Normal group inside a pass-through group, a clipped layer above */
	session_new_document(&g_s, W, H, 0, "probe2");
	cmd_run(&g_s, "layer.new");
	fill_active(0.2f, 0.7f, 0.4f, rect_make(5, 70, 55, 115));
	cmd_run(&g_s, "layer.new");
	fill_active(0.8f, 0.2f, 0.1f, rect_make(10, 10, 110, 60));
	uint64_t blocks = doc_active(g_s.doc)->id;
	layer_add_mask(&g_s, false);
	g_s.mask_edit = false;
	int gi = layer_new_group(&g_s, "Normal", BLEND_NORMAL, 0.85f, true);
	layer_select(&g_s, gi);
	layer_new_group(&g_s, "PT", BLEND_PASS_THROUGH, 1.0f, true);
	d = g_s.doc;
	for (int i = 0; i < d->nlayers; i++)
		printf("  L%d %-12s kind=%d clipped=%d parent=%llu id=%llu\n", i, d->layers[i]->name, (int)d->layers[i]->kind,
			d->layers[i]->clipped, (unsigned long long)d->layers[i]->parent_id, (unsigned long long)d->layers[i]->id);
	printf("nested: stale bytes %lld\n", stale());
	layer_select(&g_s, doc_find_layer_by_id(g_s.doc, blocks));
	printf("invert enabled=%d\n", cmd_enabled(&g_s, "image.adjustments.invert"));
	cmd_run(&g_s, "image.adjustments.invert");
	printf("after invert on the nested masked layer: stale bytes %lld\n", stale());
	return 0;
}
