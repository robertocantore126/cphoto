/* Gate: the tiled Magic Wand / Grow flood fill (ops_select.c tiled_flood_fill, H3) on a region that
 * winds across a tile edge once per lane, so every tile comes back to the queue many times. The
 * selection must be exactly the connected white pixels (what the pre-H3 full-document BFS gave),
 * and the heap must be intact afterwards: the tile queue once held 4 * tiles entries without
 * wrapping and overran on this document (0xC0000374). */
#define PC_MEM_TAG MEM_MISC
#include "doc.h"
#include "ops.h"
#include "plat.h"
#include "trace/trace.h"
#include <malloc.h>
#include <stdio.h>
#include <windows.h>

static int g_fail;

static void check(bool ok, const char *what) {
	printf("  %-64s %s\n", what, ok ? "ok" : "FAIL");
	if (!ok) g_fail++;
}

/* white lanes 2 px tall between black walls; the lanes join alternately at the left edge (tile
 * column 0) and the right edge (tile column 1) */
static Document *maze(int w, int h, int *lanes) {
	float white[4] = { 1, 1, 1, 1 }, black[4] = { 0, 0, 0, 1 };
	Document *d = doc_new(w, h, MODE_RGB, SAMPLE_U8, white, "maze");
	Layer *l = doc_layer_mut(d, 0);
	*lanes = 1;
	for (int y = 2; y < h; y += 4, (*lanes)++) {
		bool open_left = (*lanes & 1) != 0;
		surface_fill_rect(&l->pixels, open_left ? rect_make(4, y, w, y + 2) : rect_make(0, y, w - 4, y + 2), black);
	}
	return d;
}

static long count_above(const Surface *s, int w, int h, int ch, int nch) {
	float *buf = xmalloc((size_t)w * h * nch * sizeof(float));
	if (nch == 1) surface_read_mask_region(s, rect_make(0, 0, w, h), buf);
	else surface_read_rgba_region(s, rect_make(0, 0, w, h), buf);
	long n = 0;
	for (size_t i = 0; i < (size_t)w * h; i++) n += buf[i * nch + ch] > 0.5f;
	xfree(buf);
	return n;
}

static bool heap_ok(void) { return _heapchk() == _HEAPOK && HeapValidate(GetProcessHeap(), 0, NULL); }

int main(void) {
	trace_init();
	printf("test_wand: tiled flood fill on a region that crosses a tile edge once per lane\n");
	int W = 512, H = 4096, lanes = 0;
	Document *d = maze(W, H, &lanes);
	const Layer *l = d->layers[0];
	long white = count_above(&l->pixels, W, H, 0, 4);
	printf("  %d lanes over %d tiles\n", lanes, ((W + TILE_SIZE - 1) / TILE_SIZE) * ((H + TILE_SIZE - 1) / TILE_SIZE));

	WandOptions o = { 10.0f, false, true, false };
	op_magic_wand(d, l, 1, 0, &o, SEL_NEW);
	check(heap_ok(), "contiguous Magic Wand leaves the heap intact");
	check(count_above(&d->selection, W, H, 0, 1) == white, "it selects exactly the connected white pixels");

	/* Grow from one lane: the same flood fill seeded by the selection */
	float one[1] = { 1.0f };
	surface_clear(&d->selection);
	surface_fill_rect(&d->selection, rect_make(0, 0, 8, 2), one);
	d->has_selection = true;
	op_select_grow(d, l, 10.0f, false);
	check(heap_ok(), "Grow leaves the heap intact");
	check(count_above(&d->selection, W, H, 0, 1) == white, "Grow reaches every connected white pixel");

	/* self-check: a wall cut through the maze must shrink the selection (the count can fail) */
	float black[4] = { 0, 0, 0, 1 };
	surface_fill_rect(&doc_layer_mut(d, 0)->pixels, rect_make(0, H / 2, W, H / 2 + 2), black);
	l = d->layers[0];
	op_magic_wand(d, l, 1, 0, &o, SEL_NEW);
	check(count_above(&d->selection, W, H, 0, 1) < count_above(&l->pixels, W, H, 0, 4), "self-check: a cut maze selects only the upper half");
	doc_free(d);
	printf("test_wand: %s\n", g_fail ? "FAILED" : "OK");
	return g_fail ? 1 : 0;
}
