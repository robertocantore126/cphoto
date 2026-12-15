/* Gate: chunked cancellable filter apply (differential vs monolithic + cancel rollback). */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "filters.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct { int calls, cancel_after, prog_calls; float last_prog; } CancelCtx;
static bool test_cancel(void *p) { CancelCtx *c = (CancelCtx *)p; return ++c->calls > c->cancel_after; }
static void test_prog(void *p, float f) { CancelCtx *c = (CancelCtx *)p; c->prog_calls++; c->last_prog = f; }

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

int main(void) {
	trace_init(); par_init();
	const int W = 768, H = 768; /* > 512x512 triggers chunked path */
	Services sv = { 0 };
	Session s1, s2;
	session_init(&s1, sv); session_init(&s2, sv);
	float bg[4] = { 0, 0, 0, 0 };
	session_set_document(&s1, doc_new(W, H, MODE_RGB, SAMPLE_U8, bg, "Chunk"), "New");
	session_set_document(&s2, doc_new(W, H, MODE_RGB, SAMPLE_U8, bg, "Mono"), "New");
	fill_pattern(&doc_active_mut(s1.doc)->pixels, W, H);
	fill_pattern(&doc_active_mut(s2.doc)->pixels, W, H);

	FilterExParams fp;
	filter_ex_defaults(FILTER_GAUSSIAN_BLUR, &fp);
	fp.base.radius = 4.0f;

	/* 1. Cancel after 1 chunk: document must remain byte-identical to original */
	float *orig = xmalloc((size_t)W * (size_t)H * 4 * sizeof(float));
	surface_read_rgba_region(&doc_active(s1.doc)->pixels, rect_make(0, 0, W, H), orig);
	CancelCtx cc = { 0, 1, 0, 0.0f };
	Interrupt it_cancel = { test_cancel, test_prog, &cc };
	MemStats ms_before, ms_after;
	pc_mem_stats(MEM_SCRATCH, &ms_before);
	bool ok_cancel = engine_filter_apply_ex(&s1, &fp, true, it_cancel, NULL, 0);
	pc_mem_stats(MEM_SCRATCH, &ms_after);
	if (ok_cancel) { fprintf(stderr, "FAIL: cancelled filter returned true\n"); return 1; }
	if (ms_after.live > ms_before.live) { fprintf(stderr, "FAIL: scratch leak on cancel\n"); return 1; }
	float *after_c = xmalloc((size_t)W * (size_t)H * 4 * sizeof(float));
	surface_read_rgba_region(&doc_active(s1.doc)->pixels, rect_make(0, 0, W, H), after_c);
	if (memcmp(orig, after_c, (size_t)W * (size_t)H * 4 * sizeof(float)) != 0) {
		fprintf(stderr, "FAIL: cancelled filter mutated document\n"); return 1;
	}
	xfree(orig); xfree(after_c);

	/* 2. Full chunked run vs monolithic run (differential check) */
	CancelCtx cp = { 0, 9999, 0, 0.0f };
	Interrupt it_prog = { test_cancel, test_prog, &cp };
	if (!engine_filter_apply_ex(&s1, &fp, false, it_prog, NULL, 0)) {
		fprintf(stderr, "FAIL: chunked filter failed\n"); return 1;
	}
	if (cp.prog_calls < 4 || cp.last_prog < 0.99f) {
		fprintf(stderr, "FAIL: expected >=4 progress updates, got %d (last=%.2f)\n", cp.prog_calls, cp.last_prog); return 1;
	}
	/* Run monolithic by setting CPHOTO_NO_CHUNKED_FILTER=1 in-process before first lookup?
	 * Already cached; instead run filter_ex_apply directly on s2 as ground truth */
	float *in2 = xmalloc((size_t)W * (size_t)H * 4 * sizeof(float));
	float *out2 = xmalloc((size_t)W * (size_t)H * 4 * sizeof(float));
	surface_read_rgba_region(&doc_active(s2.doc)->pixels, rect_make(0, 0, W, H), in2);
	FilterPass pass = { in2, out2, W, H, 0, 0, 0, 0, W, H };
	filter_ex_apply(&fp, &pass, W, H, 0, 0);
	for (size_t i = 0; i < (size_t)W * (size_t)H; i++) out2[i * 4 + 3] = in2[i * 4 + 3];

	float *out1 = xmalloc((size_t)W * (size_t)H * 4 * sizeof(float));
	surface_read_rgba_region(&doc_active(s1.doc)->pixels, rect_make(0, 0, W, H), out1);
	float max_diff = 0.0f;
	for (size_t i = 0; i < (size_t)W * (size_t)H * 4; i++) {
		float d = fabsf(out1[i] - out2[i]);
		if (d > max_diff) max_diff = d;
	}
	if (max_diff > 1.0f / 255.0f + 1e-4f) {
		fprintf(stderr, "FAIL: chunked vs monolithic max_diff=%.6f\n", max_diff); return 1;
	}
	xfree(in2); xfree(out2); xfree(out1);
	session_close_document(&s1); session_close_document(&s2);
	printf("test_filter_chunk: PASS (max_diff=%.6f, chunks=%d)\n", max_diff, cp.prog_calls);
	return 0;
}
