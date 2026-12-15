/* Gate: per-tile Smart Filter evaluation (differential vs monolithic + tile cache hit/miss counts). */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "io.h"
#include "filters.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static void fill_varied(Surface *sf, int w, int h) {
	float *buf = xmalloc((size_t)w * (size_t)h * 4 * sizeof(float));
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++) {
			size_t i = ((size_t)y * (size_t)w + (size_t)x) * 4;
			buf[i + 0] = (float)((x * 9 + y * 5) & 255) / 255.0f;
			buf[i + 1] = (float)((x * 13 ^ y * 7) & 255) / 255.0f;
			buf[i + 2] = (float)((y * 11 + x * 3) & 255) / 255.0f;
			buf[i + 3] = ((x + y) % 5 == 0) ? 0.6f : 1.0f;
		}
	surface_write_rgba_region(sf, rect_make(0, 0, w, h), buf);
	xfree(buf);
}

int main(void) {
	trace_init(); par_init();
	const int W = 640, H = 640; /* 3x3 = 9 tiles */
	Services sv = { 0 };
	Session s; session_init(&s, sv);
	float bg[4] = { 0, 0, 0, 0 };
	session_set_document(&s, doc_new(W, H, MODE_RGB, SAMPLE_U8, bg, "SmartTile"), "New");
	fill_varied(&doc_active_mut(s.doc)->pixels, W, H);
	layer_convert_to_smart(&s, 0);

	FilterExParams blur;
	filter_ex_defaults(FILTER_GAUSSIAN_BLUR, &blur);
	blur.base.radius = 5.0f;

	smart_tile_cache_clear();
	layer_smart_add_filter(&s, 0, (int)FILTER_GAUSSIAN_BLUR, "Gaussian Blur", &blur, sizeof blur);

	int64_t h1 = 0, m1 = 0, e1 = 0, fb1 = 0;
	smart_tile_cache_stats(&h1, &m1, &e1, &fb1);
	if (m1 != 9 || h1 != 0 || fb1 != 0) {
		fprintf(stderr, "FAIL: cold smart tile eval expected 9 misses / 0 hits, got hits=%lld misses=%lld fb=%lld\n",
			(long long)h1, (long long)m1, (long long)fb1);
		return 1;
	}

	/* Read tiled result */
	float *tiled_px = xmalloc((size_t)W * (size_t)H * 4 * sizeof(float));
	surface_read_rgba_region(&doc_active(s.doc)->pixels, rect_make(0, 0, W, H), tiled_px);

	/* Re-run tiled filter directly with same stage key -> must get 9 hits, 0 new misses */
	const Layer *sl = doc_active(s.doc);
	Surface tmp; surface_clone(&tmp, &sl->smart->source);
	bool clipped = false;
	/* Note: smart_apply_filter_tiled used keys[1]; test cache reuse via explicit key */
	smart_tile_cache_clear();
	if (!smart_apply_filter_tiled(s.doc, sl->smart, &tmp, &sl->smart->filters[0], 0x12345678ULL, NULL, &clipped)) {
		fprintf(stderr, "FAIL: smart_apply_filter_tiled cold returned false\n"); return 1;
	}
	Surface tmp2; surface_clone(&tmp2, &sl->smart->source);
	if (!smart_apply_filter_tiled(s.doc, sl->smart, &tmp2, &sl->smart->filters[0], 0x12345678ULL, NULL, &clipped)) {
		fprintf(stderr, "FAIL: smart_apply_filter_tiled warm returned false\n"); return 1;
	}
	smart_tile_cache_stats(&h1, &m1, &e1, &fb1);
	if (h1 != 9 || m1 != 9) {
		fprintf(stderr, "FAIL: expected 9 hits and 9 misses across cold+warm, got hits=%lld misses=%lld\n",
			(long long)h1, (long long)m1);
		return 1;
	}

	/* Differential check against direct monolithic filter_ex_apply on source */
	float *in = xmalloc((size_t)W * (size_t)H * 4 * sizeof(float));
	float *out = xmalloc((size_t)W * (size_t)H * 4 * sizeof(float));
	surface_read_rgba_region(&sl->smart->source, rect_make(0, 0, W, H), in);
	FilterPass fp = { in, out, W, H, 0, 0, 0, 0, W, H };
	filter_ex_apply(&blur, &fp, W, H, 0, 0);
	float max_diff = 0.0f;
	for (size_t i = 0; i < (size_t)W * (size_t)H * 4; i++) {
		float d = fabsf(tiled_px[i] - out[i]);
		if (d > max_diff) max_diff = d;
	}
	if (max_diff > 1.0f / 255.0f + 1e-4f) {
		fprintf(stderr, "FAIL: smart tiled vs monolithic max_diff=%.6f\n", max_diff);
		return 1;
	}
	/* Per-filter mask test: left half = 0 (unfiltered), right half = 1 (filtered) */
	Surface fmask; float zero_m[1] = { 0.0f }, one_m[1] = { 1.0f };
	surface_init(&fmask, pf_make(MODE_GRAYSCALE, SAMPLE_U8, false), zero_m);
	surface_fill_rect(&fmask, rect_make(W / 2, 0, W, H), one_m);
	if (!layer_smart_set_filter_mask(&s, 0, 0, &fmask)) {
		fprintf(stderr, "FAIL: layer_smart_set_filter_mask returned false\n"); return 1;
	}
	surface_free(&fmask);
	float px_left[4] = { 0 }, px_src_l[4] = { 0 }, px_right[4] = { 0 };
	surface_read_rgba_region(&doc_active(s.doc)->pixels, rect_make(32, 32, 33, 33), px_left);
	surface_read_rgba_region(&doc_active(s.doc)->smart->source, rect_make(32, 32, 33, 33), px_src_l);
	surface_read_rgba_region(&doc_active(s.doc)->pixels, rect_make(W - 32, 32, W - 31, 33), px_right);
	if (fabsf(px_left[0] - px_src_l[0]) > 1e-3f) {
		fprintf(stderr, "FAIL: masked-out left pixel changed (%.3f vs %.3f)\n", px_left[0], px_src_l[0]); return 1;
	}
	size_t ridx = ((size_t)32 * (size_t)W + (size_t)(W - 32)) * 4;
	if (fabsf(px_right[0] - out[ridx]) > 1.0f / 255.0f + 1e-3f) {
		fprintf(stderr, "FAIL: masked-in right pixel mismatch (%.3f vs %.3f)\n", px_right[0], out[ridx]); return 1;
	}
	/* .pcc v24 round-trip: save and reopen, verify per-filter mask survives */
	const wchar_t *pcc_path = L"obj\\tests\\smart_v24_rt.pcc";
	char io_err[128] = { 0 };
	if (!io_save(s.doc, pcc_path, 90, io_err, sizeof io_err)) {
		fprintf(stderr, "FAIL: io_save v24 failed: %s\n", io_err); return 1;
	}
	Document *rd = io_open(pcc_path, io_err, sizeof io_err);
	if (!rd || rd->nlayers < 1 || !rd->layers[0]->smart || rd->layers[0]->smart->n_filters != 1 ||
	    !rd->layers[0]->smart->filters[0].has_mask || !rd->layers[0]->smart->filters[0].mask_enabled) {
		fprintf(stderr, "FAIL: io_open v24 lost per-filter Smart Filter mask\n"); return 1;
	}
	doc_free(rd);
	plat_file_delete(pcc_path);
	surface_free(&tmp); surface_free(&tmp2);
	xfree(tiled_px); xfree(in); xfree(out);
	session_close_document(&s);
	printf("test_smart_tiles: PASS (max_diff=%.6f, hits=%lld, misses=%lld)\n", max_diff, (long long)h1, (long long)m1);
	return 0;
}
