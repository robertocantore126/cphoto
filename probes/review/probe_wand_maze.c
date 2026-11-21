/* Review probe: tiled Magic Wand on a serpentine region that crosses a tile border many times.
 * tiled_flood_fill's tile queue holds 4 * tiles entries and never wraps; each crossing re-queues a tile.
 * Also compares against a plain full-document BFS (the pre-H3 algorithm). */
#include "doc.h"
#include "ops.h"
#include "plat.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <malloc.h>
#include <windows.h>

int main(void) {
	int W = 512, H = 4096; /* 2 x 16 tiles: queue capacity 128 */
	float white[4] = { 1, 1, 1, 1 }, black[4] = { 0, 0, 0, 1 };
	Document *d = doc_new(W, H, MODE_RGB, SAMPLE_U8, white, "maze");
	Layer *l = doc_layer_mut(d, 0);
	/* black walls on even-numbered row pairs leave white lanes; lanes join alternately at the left (tile 0)
	 * and at the right (tile 1), so the fill crosses x=256 once per lane */
	int lanes = 0;
	for (int y = 2; y < H; y += 4) {
		bool open_left = (lanes & 1) == 0;
		Rect wall = open_left ? rect_make(4, y, W, y + 2) : rect_make(0, y, W - 4, y + 2);
		surface_fill_rect(&l->pixels, wall, black);
		lanes++;
	}
	printf("lanes %d, tile queue capacity %d\n", lanes + 1, 32 * 4);
	WandOptions o = { 10.0f, false, true, false };
	Rect r = op_magic_wand(d, l, 1, 0, &o, SEL_NEW);
	printf("heap check after wand: _heapchk=%d (OK=%d), HeapValidate=%d\n", _heapchk(), _HEAPOK, (int)HeapValidate(GetProcessHeap(), 0, NULL));
	printf("wand returned rect %d,%d-%d,%d\n", r.x0, r.y0, r.x1, r.y1);
	float *m = malloc((size_t)W * H * sizeof(float));
	surface_read_mask_region(&d->selection, doc_bounds(d), m);
	long sel = 0, white_px = 0;
	float *pxs = malloc((size_t)W * H * 4 * sizeof(float));
	surface_read_rgba_region(&l->pixels, doc_bounds(d), pxs);
	for (size_t i = 0; i < (size_t)W * H; i++) if (pxs[i * 4] > 0.5f) white_px++;
	for (int y = 0; y < H; y++)
		for (int x = 0; x < W; x++) {
			if (m[(size_t)y * W + x] > 0.5f) sel++;
		}
	printf("selected %ld px, white (all connected) %ld px -> %s\n", sel, white_px, sel == white_px ? "match" : "MISMATCH");
	free(m);
	doc_free(d);
	printf("probe finished\n");
	return 0;
}
