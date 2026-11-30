/* Review probe 2026-11-30: test_invariants' fixture built by the app's own commands, its layer
 * structure, then invert / layer.new on it and the cached composite against compose_ref. */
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

static void select_rect(double x0, double y0, double x1, double y1) {
	Tool t = g_s.tool;
	session_set_tool(&g_s, TOOL_RECT_MARQUEE);
	tool_down(&g_s, x0, y0, 1.0f, 0);
	tool_move(&g_s, x1, y1, 1.0f, 0);
	tool_up(&g_s, x1, y1, 0);
	session_set_tool(&g_s, t);
}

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

static void fixture(void) {
	session_new_document(&g_s, W, H, 0, "invariants");
	cmd_run(&g_s, "layer.new");
	g_s.fg[0] = 0.2f; g_s.fg[1] = 0.7f; g_s.fg[2] = 0.4f; g_s.fg[3] = 1;
	select_rect(5, 70, 55, 115);
	cmd_run(&g_s, "edit.fillForeground");
	cmd_run(&g_s, "select.deselect");
	layer_new_group(&g_s, "PT Group", BLEND_PASS_THROUGH, 1.0f, true);
	cmd_run(&g_s, "layer.new");
	g_s.fg[0] = 0.8f; g_s.fg[1] = 0.2f; g_s.fg[2] = 0.1f; g_s.fg[3] = 1;
	select_rect(10, 10, 110, 60);
	cmd_run(&g_s, "edit.fillForeground");
	g_s.fg[0] = 0.1f; g_s.fg[1] = 0.3f; g_s.fg[2] = 0.9f;
	select_rect(60, 50, 140, 100);
	cmd_run(&g_s, "edit.fillForeground");
	cmd_run(&g_s, "select.deselect");
	uint64_t blocks_id = doc_active(g_s.doc)->id;
	layer_add_mask(&g_s, false);
	g_s.mask_edit = false;
	int gi = layer_new_group(&g_s, "Normal Group", BLEND_NORMAL, 0.85f, true);
	if (gi >= 0) {
		uint64_t gid = g_s.doc->layers[gi]->id;
		int bi0 = doc_find_layer_by_id(g_s.doc, blocks_id);
		if (bi0 >= 0) layer_select(&g_s, bi0);
		cmd_run(&g_s, "layer.new");
		g_s.fg[0] = 0.95f; g_s.fg[1] = 0.85f; g_s.fg[2] = 0.1f; g_s.fg[3] = 1;
		select_rect(30, 25, 120, 45);
		cmd_run(&g_s, "edit.fillForeground");
		cmd_run(&g_s, "select.deselect");
		doc_active_mut(g_s.doc)->parent_id = gid;
		cmd_run(&g_s, "layer.clippingMask");
		int gi2 = doc_find_layer_by_id(g_s.doc, gid);
		if (gi2 >= 0) layer_select(&g_s, gi2);
	}
	cmd_run(&g_s, "layer.adjustment.levels");
	int bi = doc_find_layer_by_id(g_s.doc, blocks_id);
	if (bi >= 0) layer_select(&g_s, bi);
	g_s.mask_edit = false;
	history_push(&g_s, "fixture");
	settle();
	cache_refine_all(&g_s.cache, g_s.doc);
}

static void dump(void) {
	Document *d = g_s.doc;
	for (int i = 0; i < d->nlayers; i++)
		printf("  L%d %-14s kind=%d clip=%d blend=%d id=%llu parent=%llu%s\n", i, d->layers[i]->name, (int)d->layers[i]->kind,
			d->layers[i]->clipped, (int)d->layers[i]->blend, (unsigned long long)d->layers[i]->id,
			(unsigned long long)d->layers[i]->parent_id, i == d->active ? "  <- active" : "");
}

int main(void) {
	job_init(0);
	session_init(&g_s, (Services){ 0 });
	fixture();
	dump();
	printf("fixture: stale %lld\n", stale());
	cmd_run(&g_s, "image.adjustments.invert");
	printf("invert: stale %lld\n", stale());
	{
		size_t n = (size_t)W * H * 4;
		float *f = xmalloc(n * sizeof(float));
		uint8_t *q = xmalloc(n);
		compose_ref_region(g_s.doc, rect_make(0, 0, W, H), 0, f);
		compose_store_premul_rgba8(q, W, 0, 0, W, H, f);
		int x0 = W, y0 = H, x1 = -1, y1 = -1, shown = 0;
		for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
			size_t i = ((size_t)y * W + x) * 4;
			if (memcmp(&g_s.cache.lvl[0][i], &q[i], 4) == 0) continue;
			x0 = x < x0 ? x : x0; y0 = y < y0 ? y : y0; x1 = x > x1 ? x : x1; y1 = y > y1 ? y : y1;
			if (shown++ < 3) {
				const Layer *l = doc_active(g_s.doc);
				float c[4];
				surface_read_rgba(&l->pixels, x, y, c);
				printf("  px %d,%d cache %d %d %d %d ref %d %d %d %d  layer %.2f %.2f %.2f a=%.2f\n", x, y,
					g_s.cache.lvl[0][i], g_s.cache.lvl[0][i + 1], g_s.cache.lvl[0][i + 2], g_s.cache.lvl[0][i + 3],
					q[i], q[i + 1], q[i + 2], q[i + 3], c[0], c[1], c[2], c[3]);
			}
		}
		printf("  diff box %d,%d..%d,%d\n", x0, y0, x1, y1);
		{
			size_t i = ((size_t)50 * W + 60) * 4;
			printf("  ref float at 60,50: %.6f %.6f %.6f %.6f (x255 blue %.6f)\n", f[i], f[i + 1], f[i + 2], f[i + 3], f[i + 2] * 255.0f);
		}
		xfree(f);
		xfree(q);
	}
	cache_invalidate_all(&g_s.cache);
	printf("  after invalidate_all: stale %lld\n", stale());
	fixture();
	cache_invalidate_all(&g_s.cache);
	settle();
	cmd_run(&g_s, "image.adjustments.invert");
	printf("invert from a fully rebuilt cache: stale %lld\n", stale());
	fixture();
	{
		Document *d = g_s.doc;
		for (int i = 0; i < d->nlayers; i++) if (d->layers[i]->kind == LAYER_ADJUSTMENT) doc_layer_mut(d, i)->visible = false;
		cache_invalidate_all(&g_s.cache);
		settle();
		cmd_run(&g_s, "image.adjustments.invert");
		printf("invert, Levels hidden: stale %lld\n", stale());
	}
	fixture();
	{
		Document *d = g_s.doc;
		int a = d->active;
		doc_layer_mut(d, a)->has_mask = false;
		cache_invalidate_all(&g_s.cache);
		settle();
		cmd_run(&g_s, "image.adjustments.invert");
		printf("invert, no mask: stale %lld\n", stale());
	}
	fixture();
	{
		Document *d = g_s.doc;
		for (int i = 0; i < d->nlayers; i++) if (d->layers[i]->clipped) doc_layer_mut(d, i)->clipped = false;
		cache_invalidate_all(&g_s.cache);
		settle();
		cmd_run(&g_s, "image.adjustments.invert");
		printf("invert, nothing clipped: stale %lld\n", stale());
	}
	fixture();
	{
		Document *d = g_s.doc;
		for (int i = 0; i < d->nlayers; i++) if (d->layers[i]->blend == BLEND_PASS_THROUGH) doc_layer_mut(d, i)->blend = BLEND_NORMAL;
		cache_invalidate_all(&g_s.cache);
		settle();
		cmd_run(&g_s, "image.adjustments.invert");
		printf("invert, PT group made Normal: stale %lld\n", stale());
	}
	fixture();
	cmd_run(&g_s, "layer.new");
	dump();
	printf("layer.new: stale %lld\n", stale());
	return 0;
}
