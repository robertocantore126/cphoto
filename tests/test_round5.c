/* Gate: Round 5 — tracer provenance + LLM digest, SubInterrupt, babl row-conv + zero-copy tile pin, Smart ROI propagation. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "engine_smart.h"
#include "raster_defer.h"
#include "spill.h"
#include "filters.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { float last_p; bool cancelled; } SubCtx;
static bool sub_cancel(void *c) { return ((SubCtx *)c)->cancelled; }
static void sub_prog(void *c, float f) { ((SubCtx *)c)->last_p = f; }

static bool file_contains(const wchar_t *path, const char *needle) {
	FILE *f = _wfopen(path, L"rb");
	if (!f) return false;
	fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
	if (sz <= 0 || sz > (16 << 20)) { fclose(f); return false; }
	char *buf = xmalloc((size_t)sz + 1);
	size_t n = fread(buf, 1, (size_t)sz, f);
	buf[n] = 0; fclose(f);
	bool found = strstr(buf, needle) != NULL;
	xfree(buf);
	return found;
}

static int64_t computed(void) { SpillStats ss; spill_stats(&ss); return ss.recipe_runs; } /* deferred tiles, so far */

int main(void) {
	trace_init(); par_init();

	/* 1. GimpSubProgress (SubInterrupt) */
	SubCtx sc = { 0.0f, false };
	Interrupt parent = { sub_cancel, sub_prog, &sc };
	SubInterrupt sub;
	Interrupt child = interrupt_sub_init(&sub, parent, 0.2f, 0.6f);
	interrupt_progress(child, 0.5f);
	if (fabsf(sc.last_p - 0.4f) > 1e-5f) { fprintf(stderr, "FAIL: SubInterrupt progress %.4f != 0.4\n", sc.last_p); return 1; }
	if (interrupt_cancelled(child)) { fprintf(stderr, "FAIL: SubInterrupt cancelled early\n"); return 1; }
	sc.cancelled = true;
	if (!interrupt_cancelled(child)) { fprintf(stderr, "FAIL: SubInterrupt did not forward cancel\n"); return 1; }

	/* 2. babl-style row conversion (RGBA16 + Gray8) and single-tile zero-copy read */
	Surface s16; float z4[4] = { 0 };
	surface_init(&s16, pf_make(MODE_RGB, SAMPLE_U16, true), z4);
	float in16[16 * 4], out16[16 * 4];
	for (int i = 0; i < 64; i++) in16[i] = (float)i / 63.0f;
	surface_write_rgba_region(&s16, rect_make(10, 10, 14, 14), in16);
	surface_read_rgba_region(&s16, rect_make(10, 10, 14, 14), out16);
	for (int i = 0; i < 64; i++) {
		if (fabsf(in16[i] - out16[i]) > 1.0f / 65535.0f + 1e-5f) {
			fprintf(stderr, "FAIL: RGBA16 row-conv diff %.6f at %d\n", fabsf(in16[i] - out16[i]), i); return 1;
		}
	}
	SurfaceLinearPin lpin;
	if (!surface_linear_pin_ro(&s16, rect_make(10, 10, 14, 14), &lpin) || !lpin.px || lpin.bpp != 8 || lpin.stride_bytes != TILE_SIZE * 8) {
		fprintf(stderr, "FAIL: surface_linear_pin_ro failed for intra-tile rect\n"); return 1;
	}
	const uint16_t *p16 = (const uint16_t *)lpin.px;
	if (p16[0] != 0 || p16[1] == 0) { fprintf(stderr, "FAIL: linear pin pixel mismatch\n"); return 1; }
	surface_linear_unpin_ro(&lpin);
	if (surface_linear_pin_ro(&s16, rect_make(250, 10, 260, 14), &lpin)) {
		fprintf(stderr, "FAIL: surface_linear_pin_ro should return false across tile boundary\n"); return 1;
	}
	surface_free(&s16);

	/* 3. GEGL-style Smart Filter ROI propagation: 768x768 (9 tiles), dirty 32x32 in tile (0,0) -> <= 1 tile recomputed */
	const int W = 768, H = 768;
	Services sv = { 0 };
	Session s; session_init(&s, sv);
	float bg[4] = { 0.2f, 0.4f, 0.8f, 1.0f };
	session_set_document(&s, doc_new(W, H, MODE_RGB, SAMPLE_U8, bg, "SmartROI"), "New");
	layer_convert_to_smart(&s, 0);
	FilterExParams blur; filter_ex_defaults(FILTER_GAUSSIAN_BLUR, &blur); blur.base.radius = 2.0f;
	layer_smart_add_filter(&s, 0, (int)FILTER_GAUSSIAN_BLUR, "Gaussian Blur", &blur, sizeof blur);

	Layer *ml = doc_layer_mut(s.doc, 0);
	surface_realize(&ml->pixels);
	int64_t first = computed();
	if (!smart_rebuild_layer_roi(s.doc, ml, rect_make(32, 32, 64, 64))) {
		fprintf(stderr, "FAIL: smart_rebuild_layer_roi returned false\n"); return 1;
	}
	surface_realize(&ml->pixels);
	int64_t misses = computed() - first;
	if (misses > 1) { /* 0: one tile is little enough to be made at once */
		fprintf(stderr, "FAIL: expected at most 1 tile recomputed for 32x32 ROI in tile (0,0), got misses=%lld\n", (long long)misses);
		return 1;
	}
	session_close_document(&s);

	/* 3b. ROI rebuild = full rebuild, pixel for pixel, with two chained filters (the second reads
	 * the first's halo) after an edit of the source. 1280x1280 = 25 tiles per stage. */
	{
		const int W2 = 1280, H2 = 1280;
		Session s2; session_init(&s2, sv);
		session_set_document(&s2, doc_new(W2, H2, MODE_RGB, SAMPLE_U8, bg, "SmartROI2"), "New");
		float *pat = malloc((size_t)W2 * H2 * 4 * sizeof(float));
		for (int y = 0; y < H2; y++) for (int x = 0; x < W2; x++) {
			float *q = pat + ((size_t)y * W2 + x) * 4;
			q[0] = (float)((x * 7 + y * 3) & 255) / 255.0f; q[1] = (float)(((x / 9) ^ (y / 5)) & 255) / 255.0f;
			q[2] = (float)((x * y / 61) & 255) / 255.0f; q[3] = 1.0f;
		}
		surface_write_rgba_region(&doc_layer_mut(s2.doc, 0)->pixels, rect_make(0, 0, W2, H2), pat);
		layer_convert_to_smart(&s2, 0);
		FilterExParams f1; filter_ex_defaults(FILTER_GAUSSIAN_BLUR, &f1); f1.base.radius = 6.0f;
		FilterExParams f2; filter_ex_defaults(FILTER_BOX_BLUR, &f2); f2.base.radius = 5.0f;
		layer_smart_add_filter(&s2, 0, (int)FILTER_GAUSSIAN_BLUR, "Gaussian Blur", &f1, sizeof f1);
		layer_smart_add_filter(&s2, 0, (int)FILTER_BOX_BLUR, "Box Blur", &f2, sizeof f2);
		Layer *l2 = doc_layer_mut(s2.doc, 0);
		Rect dirty = rect_make(500, 500, 540, 540); /* straddles the tile 1/2 edge on both axes */
		float blk[40 * 40 * 4];
		for (int i = 0; i < 40 * 40; i++) { blk[i * 4] = 1; blk[i * 4 + 1] = 0; blk[i * 4 + 2] = 0; blk[i * 4 + 3] = 1; }
		surface_write_rgba_region(&layer_smart_mut(l2)->source, dirty, blk);
		surface_realize(&l2->pixels);
		int64_t before = computed();
		if (!smart_rebuild_layer_roi(s2.doc, l2, dirty)) { fprintf(stderr, "FAIL: ROI rebuild (2 filters) returned false\n"); return 1; }
		surface_realize(&l2->pixels);
		int64_t m2 = computed() - before;
		float *roi_px = malloc((size_t)W2 * H2 * 4 * sizeof(float)), *full_px = malloc((size_t)W2 * H2 * 4 * sizeof(float));
		surface_read_rgba_region(&l2->pixels, rect_make(0, 0, W2, H2), roi_px);
		smart_stages_clear();
		smart_rebuild_layer_force(s2.doc, l2);
		surface_read_rgba_region(&l2->pixels, rect_make(0, 0, W2, H2), full_px);
		size_t bad = 0;
		for (size_t i = 0; i < (size_t)W2 * H2 * 4; i++) if (fabsf(roi_px[i] - full_px[i]) > 0.5f / 255.0f) bad++;
		if (bad) { fprintf(stderr, "FAIL: ROI rebuild differs from the full rebuild in %zu samples\n", bad); return 1; }
		if (m2 <= 0 || m2 >= 50) { fprintf(stderr, "FAIL: ROI rebuild computed %lld tiles (full = 50)\n", (long long)m2); return 1; }
		free(pat); free(roi_px); free(full_px);
		session_close_document(&s2);
	}

	/* 4. Tracer provenance JSON + LLM bottleneck digest (.summary.txt) */
	trace_set_enabled(true);
	PC_ZONE_BEGIN("round5.sample_zone", CAT_CPU);
	PC_ZONE_END();
	trace_frame_end();
	const wchar_t *tpath = L"obj\\tests\\round5_trace.json";
	const wchar_t *spath = L"obj\\tests\\round5_trace.json.summary.txt";
	char sum[256] = { 0 };
	if (!trace_export_json(tpath, sum, sizeof sum)) { fprintf(stderr, "FAIL: trace_export_json failed\n"); return 1; }
	if (!file_contains(tpath, "\"build\":{\"git\":") || !file_contains(tpath, "\"switches\":{")) {
		fprintf(stderr, "FAIL: trace JSON missing build/switches provenance\n"); return 1;
	}
	if (!file_contains(spath, "# cphoto bottleneck digest") || !file_contains(spath, "round5.sample_zone") || !file_contains(spath, "flags:")) {
		fprintf(stderr, "FAIL: companion .summary.txt digest missing expected sections\n"); return 1;
	}
	plat_file_delete(tpath); plat_file_delete(spath);

	printf("test_round5: PASS (SubInterrupt, babl RGBA16+linear_pin, SmartROI=%lld tile, trace provenance+digest)\n", (long long)misses);
	return 0;
}
