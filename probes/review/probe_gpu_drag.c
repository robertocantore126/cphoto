/* Review probe: one G1 call (plat_gpu_drag_compose: upload below/moved/above, compose, read back)
 * at drag-frame sizes, to compare with a CPU drag frame (bench move_drag p50: 6.9 ms on the 7900
 * doc, 5.6 ms on the 4K doc). */
#define PC_MEM_TAG MEM_SCRATCH
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>
#include <stdlib.h>

static double now_ms(void) { return (double)plat_ticks() * 1000.0 / (double)plat_tick_freq(); }

int main(void) {
	trace_init();
	PlatGpu *g = plat_gpu_create();
	if (!g) { printf("no GPU\n"); return 1; }
	int sizes[][2] = { { 256, 256 }, { 1024, 1024 }, { 1600, 1000 }, { 4096, 4096 } };
	for (int s = 0; s < 4; s++) {
		int W = sizes[s][0], H = sizes[s][1];
		size_t n = (size_t)W * H * 4;
		float *b = xcalloc(n, 4), *m = xcalloc(n, 4), *a = xcalloc(n, 4), *o = xmalloc(n * 4);
		for (size_t i = 0; i < n; i++) { b[i] = 0.5f; m[i] = (i & 7) / 7.0f; a[i] = (i % 4 == 3) ? 0.3f : 0.2f; }
		PlatGpuDragParams dp = { 0 };
		dp.w = W; dp.h = H; dp.mov_w = W; dp.mov_h = H;
		dp.inv_mat[0] = 1; dp.inv_mat[2] = -13; dp.inv_mat[4] = 1; dp.inv_mat[5] = 7;
		dp.opacity = 1; dp.has_above = true;
		plat_gpu_drag_compose(g, &dp, b, m, NULL, a, o);
		double best = 1e9;
		for (int k = 0; k < 5; k++) {
			double t = now_ms();
			bool ok = plat_gpu_drag_compose(g, &dp, b, m, NULL, a, o);
			double ms = now_ms() - t;
			if (ok && ms < best) best = ms;
		}
		printf("  %4dx%-4d  one G1 frame (3 uploads + compose + readback): %.2f ms\n", W, H, best);
		xfree(b); xfree(m); xfree(a); xfree(o);
	}
	plat_gpu_destroy(g);
	return 0;
}
