/* Gate: symmetry painting (mirror X, mirror Y, dual-axis XY, N-fold mandala). */
#define PC_MEM_TAG MEM_MISC
#include "paint.h"
#include "doc.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>

static float read_alpha(const Surface *sf, int x, int y) {
	float px[4] = { 0 };
	surface_read_rgba_region(sf, rect_make(x, y, x + 1, y + 1), px);
	return px[3];
}

int main(void) {
	trace_init(); par_init();
	const int W = 128, H = 128;
	float clear[4] = { 0, 0, 0, 0 };
	BrushSettings b; brush_default(&b);
	b.size = 8.0f; b.hardness = 1.0f; b.opacity = 1.0f; b.flow = 1.0f;
	b.color[0] = 1.0f; b.color[1] = 0.2f; b.color[2] = 0.1f; b.color[3] = 1.0f;

	/* 1. Mirror XY around (64, 64) */
	Document *d = doc_new(W, H, MODE_RGB, SAMPLE_U8, clear, "SymXY");
	Layer *l = doc_layer_mut(d, 0);
	StrokeRenderer sr;
	stroke_begin(&sr, &b, &l->pixels, NULL, doc_bounds(d), false);
	stroke_set_symmetry(&sr, (SymmetryConfig){ SYM_MIRROR_XY, 64.0, 64.0, 0, false });
	stroke_add(&sr, (StrokePoint){ 24.0, 34.0, 1.0f, 0, 0, 0, 0 }, &l->pixels);
	stroke_end(&sr);
	float a0 = read_alpha(&l->pixels, 24, 34);
	float a1 = read_alpha(&l->pixels, 104, 34);
	float a2 = read_alpha(&l->pixels, 24, 94);
	float a3 = read_alpha(&l->pixels, 104, 94);
	float ac = read_alpha(&l->pixels, 64, 64);
	if (a0 < 0.99f || a1 < 0.99f || a2 < 0.99f || a3 < 0.99f || ac > 0.01f) {
		fprintf(stderr, "FAIL: SYM_MIRROR_XY alphas=(%.2f,%.2f,%.2f,%.2f) center=%.2f\n", a0, a1, a2, a3, ac);
		return 1;
	}
	doc_free(d);

	/* 2. 6-fold Mandala around (64, 64) */
	d = doc_new(W, H, MODE_RGB, SAMPLE_U8, clear, "SymMandala");
	l = doc_layer_mut(d, 0);
	stroke_begin(&sr, &b, &l->pixels, NULL, doc_bounds(d), false);
	stroke_set_symmetry(&sr, (SymmetryConfig){ SYM_MANDALA, 64.0, 64.0, 6, false });
	stroke_add(&sr, (StrokePoint){ 104.0, 64.0, 1.0f, 0, 0, 0, 0 }, &l->pixels);
	stroke_end(&sr);
	for (int k = 0; k < 6; k++) {
		double ang = k * (6.28318530717958647692 / 6.0);
		int px = (int)llround(64.0 + 40.0 * cos(ang));
		int py = (int)llround(64.0 + 40.0 * sin(ang));
		float a = read_alpha(&l->pixels, px, py);
		if (a < 0.99f) {
			fprintf(stderr, "FAIL: SYM_MANDALA sector %d at (%d,%d) alpha=%.2f\n", k, px, py, a);
			return 1;
		}
	}
	doc_free(d);

	printf("test_symmetry: PASS\n");
	return 0;
}
