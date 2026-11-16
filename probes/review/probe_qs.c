#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "ops.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>
int main(void) {
	par_init(); trace_init();
	static Session s;
	session_init(&s, (Services){ 0 });
	session_new_document(&s, 1200, 900, 2, "qs");
	cmd_run(&s, "layer.new");
	Layer *l = doc_active(s.doc);
	/* white everywhere, a red 160x120 block at (700..860, 500..620) */
	for (int y = 0; y < 900; y++) for (int x = 0; x < 1200; x++) {
		bool in = x >= 700 && x < 860 && y >= 500 && y < 620;
		float px[4] = { 1, in ? 0.f : 1.f, in ? 0.f : 1.f, 1 };
		surface_write_pixel(&l->pixels, x, y, px);
	}
	float pts[2] = { 780, 560 };
	Rect r = op_quick_select(s.doc, l, pts, 1, 20.0f, false, SEL_NEW);
	printf("changed %d,%d..%d,%d has_sel %d\n", r.x0, r.y0, r.x1, r.y1, s.doc->has_selection);
	int pts_chk[][2] = { {780,560}, {705,505}, {855,615}, {650,560}, {900,560}, {780,450}, {780,700}, {100,100} };
	for (int i = 0; i < 8; i++) {
		float v = surface_sample0(&s.doc->selection, pts_chk[i][0], pts_chk[i][1]);
		printf("  sel(%d,%d) = %.2f  expect %s\n", pts_chk[i][0], pts_chk[i][1], v, i < 3 ? "1" : "0");
	}
	return 0;
}
