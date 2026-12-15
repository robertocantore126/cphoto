/* Gate: the Free Transform preview of a mask-only layer (fill, adjustment, group) warps its mask
 * the way Enter does. engine_warp_mask_fast (each preview step) must agree with
 * engine_warp_mask_preserve (the commit), the mask's default included: a mask whose default is
 * white but whose canvas is painted black reveals the layer outside the box once it shrinks. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>

static int g_fail;

/* src (offset ox, oy) through the box rect -> quad: fast against the commit, read over area. */
static void check(const char *name, const Surface *src, int ox, int oy, const double rect[4], const double quad[4][2], Rect area) {
	Homography h, hl;
	double rl[4] = { rect[0] - ox, rect[1] - oy, rect[2] - ox, rect[3] - oy }, ql[4][2];
	for (int c = 0; c < 4; c++) { ql[c][0] = quad[c][0] - ox; ql[c][1] = quad[c][1] - oy; }
	if (!homography_rect_to_quad(rect, quad, &h) || !homography_rect_to_quad(rl, ql, &hl)) { printf("FAIL %s: homography\n", name); g_fail++; return; }
	Surface fast, ref;
	uint64_t t0 = plat_ticks();
	engine_warp_mask_fast(src, &h, ox, oy, rect_make(-100000, -100000, 100000, 100000), &fast);
	double ms = (plat_ticks() - t0) * 1000.0 / plat_tick_freq();
	surface_clone(&ref, src);
	engine_warp_mask_preserve(&ref, &hl, INTERP_NEAREST); /* the commit works in layer space */
	int w = rect_w(area), hh = rect_h(area);
	float *a = xmalloc((size_t)w * hh * sizeof(float)), *b = xmalloc((size_t)w * hh * sizeof(float));
	Rect la = rect_make(area.x0 - ox, area.y0 - oy, area.x1 - ox, area.y1 - oy);
	surface_read_mask_region(&fast, la, a);
	surface_read_mask_region(&ref, la, b);
	long bad = 0;
	double sa = 0, sb = 0;
	for (long i = 0; i < (long)w * hh; i++) { if (fabsf(a[i] - b[i]) > 0.02f) bad++; sa += a[i]; sb += b[i]; }
	double frac = (double)bad / ((double)w * hh);
	bool ok = frac < 0.002 && fabs(sa - sb) / ((double)w * hh) < 0.002;
	printf("%s %s: %ld of %d px differ (%.4f%%), mean %.4f vs %.4f, fast %.1f ms\n", ok ? "ok  " : "FAIL", name, bad, w * hh, frac * 100.0, sa / ((double)w * hh), sb / ((double)w * hh), ms);
	if (!ok) g_fail++;
	xfree(a); xfree(b);
	surface_free(&fast); surface_free(&ref);
}

static void box(double cx, double cy, double sx, double sy, double deg, const double r[4], double q[4][2]) {
	double c = cos(deg * 3.14159265358979 / 180.0), s = sin(deg * 3.14159265358979 / 180.0);
	double mx = (r[0] + r[2]) * 0.5, my = (r[1] + r[3]) * 0.5;
	double pts[4][2] = { { r[0], r[1] }, { r[2], r[1] }, { r[2], r[3] }, { r[0], r[3] } };
	for (int i = 0; i < 4; i++) {
		double x = (pts[i][0] - mx) * sx, y = (pts[i][1] - my) * sy;
		q[i][0] = cx + x * c - y * s; q[i][1] = cy + x * s + y * c;
	}
}

int main(void) {
	trace_init(); par_init();
	PixelFormat g8 = pf_make(MODE_GRAYSCALE, SAMPLE_U8, false);
	float white[4] = { 1, 1, 1, 1 }, black[4] = { 0, 0, 0, 0 }, mid[4] = { 0.5f, 0.5f, 0.5f, 0.5f };
	const int W = 1100, H = 800;
	Rect area = rect_make(-64, -64, W + 64, H + 64);
	double rect[4] = { 0, 0, W, H }, q[4][2];

	/* 1. The stress-document shape: default white, the canvas painted black, a grey hole. */
	Surface m;
	surface_init(&m, g8, white);
	surface_fill_rect(&m, rect_make(0, 0, W, H), black);
	surface_fill_rect(&m, rect_make(300, 200, 620, 470), mid);
	surface_fill_rect(&m, rect_make(700, 90, 730, 700), white);
	box(W * 0.5, H * 0.5, 0.5, 0.5, 0.0, rect, q);  check("def 1, shrink", &m, 0, 0, rect, q, area);
	box(W * 0.45, H * 0.55, 0.6, 0.4, 23.0, rect, q); check("def 1, rotate", &m, 0, 0, rect, q, area);
	box(W * 0.5 + 333, H * 0.5 - 51, 1.0, 1.0, 0.0, rect, q); check("def 1, move", &m, 0, 0, rect, q, area);
	box(W * 0.5, H * 0.5, 1.7, 1.3, -40.0, rect, q); check("def 1, grow", &m, 0, 0, rect, q, area);
	q[2][0] += 180; q[2][1] += 90;                     check("def 1, perspective", &m, 0, 0, rect, q, area);
	surface_free(&m);

	/* 2. A default-black mask with a white shape, at a layer offset. */
	surface_init(&m, g8, black);
	surface_fill_rect(&m, rect_make(100, 120, 500, 380), white);
	surface_fill_rect(&m, rect_make(260, 200, 300, 600), mid);
	box(W * 0.5 - 70, H * 0.5 + 40, 0.75, 0.75, 15.0, rect, q); check("def 0, offset", &m, 37, -29, rect, q, area);
	box(W * 0.5, H * 0.5, -1.0, 1.0, 0.0, rect, q);  check("def 0, flip", &m, 0, 0, rect, q, area);
	surface_free(&m);

	/* 3. Nothing stored: the default everywhere, no tiles. */
	surface_init(&m, g8, white);
	Homography h;
	box(W * 0.5, H * 0.5, 0.5, 0.5, 10.0, rect, q);
	homography_rect_to_quad(rect, q, &h);
	Surface e;
	engine_warp_mask_fast(&m, &h, 0, 0, rect_make(0, 0, W, H), &e);
	if (e.count != 0 || e.def[0] != 1.0f) { printf("FAIL empty: %d tiles, def %.2f\n", (int)e.count, e.def[0]); g_fail++; }
	else printf("ok   empty: no tiles, default kept\n");
	surface_free(&e); surface_free(&m);

	if (g_fail) { printf("test_tf_premask: %d FAILED\n", g_fail); return 1; }
	printf("test_tf_premask: OK\n");
	return 0;
}
