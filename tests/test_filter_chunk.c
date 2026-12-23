/* Gate: a filter that returns before its pixels are made gives those of the filter over the whole picture: tile by
 * tile, and in one background job when its reach is wider than a tile. Undo while it is made gives the original back. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "filters.h"
#include "spill.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int64_t deferred(void) { SpillStats ss; spill_stats(&ss); return ss.deferred + ss.recipe_runs; } /* tiles left for later, so far */

static void fill_pattern(Surface *sf, int w, int h) {
	float *buf = xmalloc((size_t)w * (size_t)h * 4 * sizeof(float));
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++) {
			size_t i = ((size_t)y * (size_t)w + (size_t)x) * 4;
			buf[i + 0] = (float)((x * 7 + y * 3) & 255) / 255.0f;
			buf[i + 1] = (float)((x * 11 ^ y * 5) & 255) / 255.0f;
			buf[i + 2] = (float)((y * 13 + x) & 255) / 255.0f;
			buf[i + 3] = ((x + y) % 7 == 0) ? 0.5f : 1.0f;
		}
	surface_write_rgba_region(sf, rect_make(0, 0, w, h), buf);
	xfree(buf);
}

/* The document of s, filtered, against filter_ex_apply over all of it. */
static float worst(Session *s, const FilterExParams *fp, int w, int h) {
	size_t n = (size_t)w * h;
	float *in2 = xmalloc(n * 4 * sizeof(float)), *out2 = xmalloc(n * 4 * sizeof(float)), *out1 = xmalloc(n * 4 * sizeof(float));
	surface_read_rgba_region(&doc_active(s->doc)->pixels, rect_make(0, 0, w, h), in2);
	FilterPass pass = { in2, out2, w, h, 0, 0, 0, 0, w, h };
	filter_ex_apply(fp, &pass, w, h, 0, 0);
	int64_t before = deferred();
	float most = engine_filter_apply(s, fp, true, NULL, 0) && deferred() > before ? 0.0f : 99.0f; /* 99: made before it returned */
	surface_read_rgba_region(&doc_active(s->doc)->pixels, rect_make(0, 0, w, h), out1);
	for (size_t i = 0; i < n * 4; i++) most = fmaxf(most, i % 4 == 3 ? fabsf(out1[i] - in2[i]) : fabsf(out1[i] - out2[i]));
	xfree(in2); xfree(out2); xfree(out1);
	return most;
}

int main(void) {
	trace_init(); par_init();
	enum { W = 768, H = 768 };
	Services sv = { 0 };
	Session s;
	session_init(&s, sv);
	float bg[4] = { 0, 0, 0, 0 };
	session_set_document(&s, doc_new(W, H, MODE_RGB, SAMPLE_U8, bg, "Filter"), "New");
	fill_pattern(&doc_active_mut(s.doc)->pixels, W, H);
	history_push(&s, "Pattern");
	float *orig = xmalloc((size_t)W * H * 4 * sizeof(float)), *back = xmalloc((size_t)W * H * 4 * sizeof(float));
	surface_read_rgba_region(&doc_active(s.doc)->pixels, rect_make(0, 0, W, H), orig);
	static const float RADIUS[] = { 4.0f, 100.0f };
	float most = 0.0f;
	for (int i = 0; i < 2; i++) {
		FilterExParams fp;
		filter_ex_defaults(FILTER_GAUSSIAN_BLUR, &fp);
		fp.base.radius = RADIUS[i];
		if (i == 1 && filter_ex_halo(&fp) <= TILE_SIZE) { fprintf(stderr, "FAIL: radius %.0f no longer reads past a tile\n", fp.base.radius); return 1; }
		most = fmaxf(most, worst(&s, &fp, W, H));
		history_undo(&s);
		for (int k = 0; k < 6; k++) { /* undone at once, before or while the job runs */
			if (!engine_filter_apply(&s, &fp, true, NULL, 0)) { fprintf(stderr, "FAIL: the filter was refused\n"); return 1; }
			history_undo(&s);
		}
		surface_read_rgba_region(&doc_active(s.doc)->pixels, rect_make(0, 0, W, H), back);
		if (memcmp(orig, back, (size_t)W * H * 4 * sizeof(float)) != 0) { fprintf(stderr, "FAIL: undo does not give the original back\n"); return 1; }
	}
	if (most > 1.0f / 255.0f + 1e-4f) { fprintf(stderr, "FAIL: differs from the filter over the whole picture by %.6f\n", most); return 1; }
	xfree(orig); xfree(back);
	session_close_document(&s);
	printf("test_filter_chunk: PASS (max_diff=%.6f)\n", most);
	return 0;
}
