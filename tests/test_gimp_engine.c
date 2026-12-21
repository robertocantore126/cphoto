/* Gate for GIMP-inspired engine improvements:
 * 1. SIMD non-Normal blend & composite differential gate (compose_simd.c)
 * 2. Adaptive time-sliced chunk controller (compose_chunk.c)
 * 3. Sparse tiled selection boundary extraction (ops_boundary.c) */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "compose.h"
#include "ops.h"
#include "doc_text.h"
#include "psd.h"
#include "job.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail;

static void check(bool ok, const char *what) {
	printf("  %-68s %s\n", what, ok ? "ok" : "FAIL");
	if (!ok) g_fail++;
}

static uint32_t rng_next(uint32_t *st) {
	uint32_t x = *st;
	x ^= x << 13; x ^= x >> 17; x ^= x << 5;
	*st = x;
	return x;
}

static float rng_f(uint32_t *st) { return (float)(rng_next(st) & 0xFFFFu) / 65535.0f; }

static void fill_varied_rgba(float *buf, int n, uint32_t seed) {
	uint32_t st = seed;
	for (int i = 0; i < n; i++) {
		float *p = buf + (size_t)i * 4;
		p[0] = rng_f(&st); p[1] = rng_f(&st); p[2] = rng_f(&st);
		int k = i % 11;
		if (k == 0) p[3] = 0.0f;
		else if (k == 1) p[3] = 1.0f;
		else if (k == 2) p[3] = 1e-4f;
		else p[3] = rng_f(&st);
	}
}

static float max_diff_rgba(const float *a, const float *b, int n, int *nan_count) {
	float mx = 0.0f;
	int nans = 0;
	for (int i = 0; i < n * 4; i++) {
		if (!isfinite(a[i]) || !isfinite(b[i])) { nans++; continue; }
		float d = fabsf(a[i] - b[i]);
		if (d > mx) mx = d;
	}
	if (nan_count) *nan_count = nans;
	return mx;
}

static void test_simd_blends(void) {
	const int W = 257, H = 33, N = W * H; /* odd width exercises both AVX2 pair loop and SSE2 tail */
	float *dst_init = xmalloc((size_t)N * 4 * sizeof(float));
	float *src = xmalloc((size_t)N * 4 * sizeof(float));
	float *out_simd = xmalloc((size_t)N * 4 * sizeof(float));
	float *out_ref = xmalloc((size_t)N * 4 * sizeof(float));
	fill_varied_rgba(dst_init, N, 0x12345678u);
	fill_varied_rgba(src, N, 0x9ABCDEF0u);

	/* self-check: comparator catches an injected bug (docs/RULES.md 6) */
	memcpy(out_simd, dst_init, (size_t)N * 4 * sizeof(float));
	memcpy(out_ref, dst_init, (size_t)N * 4 * sizeof(float));
	out_simd[17] += 0.02f;
	check(max_diff_rgba(out_simd, out_ref, N, NULL) > 0.01f, "SIMD diff gate catches injected 0.02 error");

	const float opacities[3] = { 0.0f, 0.43f, 1.0f };
	int tested = 0;
	float worst = 0.0f;
	int total_nans = 0;
	for (int m = 0; m < BLEND_COUNT; m++) {
		if (!compose_blend_simd_supported((BlendMode)m)) continue;
		tested++;
		for (int oi = 0; oi < 3; oi++) {
			float op = opacities[oi];
			memcpy(out_simd, dst_init, (size_t)N * 4 * sizeof(float));
			memcpy(out_ref, dst_init, (size_t)N * 4 * sizeof(float));
			bool used = compose_blend_simd((BlendMode)m, out_simd, src, W, H, op);
			if (!used) { g_fail++; continue; }
			for (int i = 0; i < N; i++)
				composite((BlendMode)m, out_ref + (size_t)i * 4, src + (size_t)i * 4, op, out_ref + (size_t)i * 4);
			int nans = 0;
			float d = max_diff_rgba(out_simd, out_ref, N, &nans);
			total_nans += nans;
			if (d > worst) worst = d;
		}
	}
	char msg[128];
	snprintf(msg, sizeof msg, "all %d SIMD blend modes match scalar (worst %.2e, nans %d)", tested, worst, total_nans);
	check(tested == 15 && worst <= 1e-5f && total_nans == 0, msg);

	/* end-to-end compose_region differential across a multi-layer stack */
	float white[4] = { 0.8f, 0.7f, 0.6f, 1.0f };
	Document *d = doc_new(128, 128, MODE_RGB, SAMPLE_U8, white, "simd_e2e");
	const BlendMode modes[5] = { BLEND_MULTIPLY, BLEND_SCREEN, BLEND_OVERLAY, BLEND_DIFFERENCE, BLEND_GRAIN_MERGE };
	for (int i = 0; i < 5; i++) {
		Layer l;
		layer_init(&l, d, "L");
		l.blend = modes[i];
		l.opacity = 0.65f;
		float col[4] = { 0.2f + 0.15f * i, 0.9f - 0.15f * i, 0.3f + 0.1f * i, 0.8f };
		surface_fill_rect(&l.pixels, rect_make(i * 12, i * 10, 120, 120), col);
		doc_insert_layer(d, d->nlayers, &l);
	}
	float *r_simd = xmalloc(128 * 128 * 4 * sizeof(float));
	float *r_scal = xmalloc(128 * 128 * 4 * sizeof(float));
	compose_set_simd_blend(true);
	compose_region(d, doc_bounds(d), r_simd);
	compose_set_simd_blend(false);
	compose_region(d, doc_bounds(d), r_scal);
	compose_set_simd_blend(true);
	int nans = 0;
	float e2e = max_diff_rgba(r_simd, r_scal, 128 * 128, &nans);
	snprintf(msg, sizeof msg, "compose_region SIMD vs scalar 5-layer stack (worst %.2e)", e2e);
	check(e2e <= 1e-5f && nans == 0, msg);

	doc_free(d);
	xfree(r_simd); xfree(r_scal);
	xfree(dst_init); xfree(src); xfree(out_simd); xfree(out_ref);
}

static void test_chunk_controller(void) {
	CompChunkCtrl cc;
	chunk_ctrl_init(&cc, 4, 1, 32);
	check(chunk_ctrl_batch(&cc, 12.0) == 4, "chunk_ctrl starts at init_batch before samples");

	/* fast workload: 4 tiles in 0.25 ms -> grows capped at 2x per step up to 32 */
	chunk_ctrl_record(&cc, 4, 0.25);
	int b1 = chunk_ctrl_batch(&cc, 12.0);
	check(b1 == 8, "chunk_ctrl caps growth to 2x (MAX_AREA_RATIO) on fast step");
	chunk_ctrl_record(&cc, 8, 0.5);
	int b2 = chunk_ctrl_batch(&cc, 12.0);
	check(b2 == 16, "chunk_ctrl scales up smoothly to 16");
	chunk_ctrl_record(&cc, 16, 1.0);
	int b3 = chunk_ctrl_batch(&cc, 12.0);
	check(b3 == 32, "chunk_ctrl reaches max_batch (32) on sustained fast workload");

	/* sudden heavy workload: 4 tiles in 40 ms -> shrinks down toward 1 */
	chunk_ctrl_record(&cc, 4, 40.0);
	chunk_ctrl_record(&cc, 4, 40.0);
	chunk_ctrl_record(&cc, 4, 40.0);
	int b_heavy = chunk_ctrl_batch(&cc, 12.0);
	check(b_heavy == 1, "chunk_ctrl shrinks to min_batch (1) on heavy 40ms workload");
}

static void test_sparse_boundary(void) {
	Surface mask;
	float zero[1] = { 0.0f }, one[1] = { 1.0f };
	surface_init(&mask, pf_make(MODE_GRAYSCALE, SAMPLE_U8, false), zero);
	Rect clip = rect_make(0, 0, 512, 512);

	/* span across tile seam (x=256, y=256) with an interior hole + doc-edge rect */
	surface_fill_rect(&mask, rect_make(240, 240, 280, 280), one);
	surface_fill_rect(&mask, rect_make(250, 250, 266, 266), zero); /* 16x16 hole */
	surface_fill_rect(&mask, rect_make(0, 0, 10, 12), one);        /* touches doc origin */

	BoundaryList b = { 0 };
	op_extract_mask_boundary(&mask, clip, 128, &b);

	/* exact expected perimeter: outer 40x40 (160) + hole 16x16 (64) + corner 10x12 (44) = 268 */
	int64_t perim = 0;
	for (int i = 0; i < b.n; i++) {
		BoundarySeg s = b.segs[i];
		perim += (int64_t)abs(s.x1 - s.x0) + (int64_t)abs(s.y1 - s.y0);
	}
	check(perim == 268, "sparse boundary perimeter matches exact geometry across tile seams + hole");

	/* verify against brute-force reference edge count */
	uint8_t *flat = xcalloc(512 * 512, 1);
	for (int y = 0; y < 512; y++)
		for (int x = 0; x < 512; x++)
			flat[y * 512 + x] = surface_sample0(&mask, x, y) >= 0.5f ? 1 : 0;
	int64_t ref_edges = 0;
	for (int y = 0; y < 512; y++) {
		for (int x = 0; x < 512; x++) {
			if (!flat[y * 512 + x]) continue;
			if (y == 0 || !flat[(y - 1) * 512 + x]) ref_edges++;
			if (y == 511 || !flat[(y + 1) * 512 + x]) ref_edges++;
			if (x == 0 || !flat[y * 512 + (x - 1)]) ref_edges++;
			if (x == 511 || !flat[y * 512 + (x + 1)]) ref_edges++;
		}
	}
	check(perim == ref_edges, "sparse boundary matches brute-force edge count (0 duplicates, 0 misses)");
	xfree(flat);
	surface_free(&mask);

	/* gigapixel scaling gate: 30000x30000 canvas with a 50x50 selection (would be 900 MB flat!) */
	Surface big;
	surface_init(&big, pf_make(MODE_GRAYSCALE, SAMPLE_U8, false), zero);
	surface_fill_rect(&big, rect_make(29000, 29000, 29050, 29050), one);
	op_extract_mask_boundary(&big, rect_make(0, 0, 30000, 30000), 128, &b);
	int64_t big_perim = 0;
	for (int i = 0; i < b.n; i++)
		big_perim += (int64_t)abs(b.segs[i].x1 - b.segs[i].x0) + (int64_t)abs(b.segs[i].y1 - b.segs[i].y0);
	check(big_perim == 200 && b.n <= 16, "30000x30000 sparse boundary extracts 200px perimeter with <=16 segs");

	/* P1-10 regression: negative coordinates + non-zero default mask */
	Surface neg;
	surface_init(&neg, pf_make(MODE_GRAYSCALE, SAMPLE_U8, false), zero);
	surface_fill_rect(&neg, rect_make(-50, -40, -10, -20), one); /* 40x20 -> perim 120 */
	op_extract_mask_boundary(&neg, rect_make(-100, -100, 100, 100), 128, &b);
	int64_t neg_perim = 0;
	for (int i = 0; i < b.n; i++)
		neg_perim += (int64_t)abs(b.segs[i].x1 - b.segs[i].x0) + (int64_t)abs(b.segs[i].y1 - b.segs[i].y0);
	check(neg_perim == 120, "sparse boundary handles negative coordinates without sentinel bug");
	surface_free(&neg);

	Surface def1;
	surface_init(&def1, pf_make(MODE_GRAYSCALE, SAMPLE_U8, false), one);
	op_extract_mask_boundary(&def1, rect_make(0, 0, 100, 50), 128, &b);
	int64_t def1_perim = 0;
	for (int i = 0; i < b.n; i++)
		def1_perim += (int64_t)abs(b.segs[i].x1 - b.segs[i].x0) + (int64_t)abs(b.segs[i].y1 - b.segs[i].y0);
	check(def1_perim == 300 && b.n == 4, "sparse boundary handles non-zero default pixel (empty surface)");
	surface_fill_rect(&def1, rect_make(20, 10, 40, 20), zero); /* 20x10 hole -> +60 */
	op_extract_mask_boundary(&def1, rect_make(0, 0, 100, 50), 128, &b);
	def1_perim = 0;
	for (int i = 0; i < b.n; i++)
		def1_perim += (int64_t)abs(b.segs[i].x1 - b.segs[i].x0) + (int64_t)abs(b.segs[i].y1 - b.segs[i].y0);
	check(def1_perim == 360, "sparse boundary handles non-zero default pixel with interior hole");
	surface_free(&def1);

	boundary_free(&b);
	surface_free(&big);
}

static void test_p0_regressions(void) {
	/* P0-1: CMYK + Alpha F32 (20 bpp) non-aligned parallel translate must not overflow def_row */
	Surface cmyk, moved;
	float def5[5] = { 0.1f, 0.2f, 0.3f, 0.4f, 0.5f };
	float px5[5] = { 0.25f, 0.5f, 0.75f, 0.1f, 1.0f };
	surface_init(&cmyk, pf_make(MODE_CMYK, SAMPLE_F32, true), def5);
	surface_fill_rect(&cmyk, rect_make(0, 0, 520, 520), px5); /* >= 4 tiles -> triggers surface_translated_par */
	surface_translated(&moved, &cmyk, 17, 29);
	float got[5] = { 0 };
	surface_read_pixel(&moved, 17 + 10, 29 + 10, got);
	bool cmyk_ok = fabsf(got[0] - 0.25f) < 1e-5f && fabsf(got[4] - 1.0f) < 1e-5f;
	surface_read_pixel(&moved, 5, 5, got);
	cmyk_ok = cmyk_ok && fabsf(got[0] - 0.1f) < 1e-5f && fabsf(got[4] - 0.5f) < 1e-5f;
	check(cmyk_ok, "P0-1: CMYK32F+A (20 bpp) surface_translated_par preserves pixels safely");
	surface_free(&moved);
	surface_free(&cmyk);

	/* P0-2: crafted 8-byte grdm block with 0x7FFFFFFB name length must not wrap 32-bit has() */
	PsdLayer pl;
	memset(&pl, 0, sizeof pl);
	memcpy(pl.adj, "grdm", 4);
	uint8_t bad_grdm[8] = { 0, 1, 0, 0, 0x7F, 0xFF, 0xFF, 0xFB };
	memcpy(pl.adj_data, bad_grdm, sizeof bad_grdm);
	pl.adj_len = sizeof bad_grdm;
	Adjust adj;
	char why[128] = { 0 };
	bool parsed = psd_map_adjust(&pl, &adj, why, sizeof why);
	check(!parsed, "P0-2: crafted grdm 32-bit wraparound payload safely rejected");

	/* P0-8: text_insert / text_apply_style cap_runs must never exceed actual allocation */
	TextData td;
	text_data_init(&td);
	text_set_plain(&td, "abcdefghij");
	TextRun st;
	text_style_at(&td, 0, &st);
	st.bold = true;
	text_apply_style(&td, 2, 8, &st, TEXT_STYLE_BOLD); /* splits 1 run -> 3 runs */
	st.italic = true;
	text_insert(&td, 5, "XYZ", 3, &st); /* splits middle run -> 5 runs */
	check(td.nruns >= 5 && td.nruns <= td.cap_runs, "P0-8: text_apply_style + text_insert keep valid cap_runs");
	text_data_free(&td);
}

static void test_p1_regressions(void) {
	/* P1-2: tile-aligned surface_fill_rect bumps s->ver and invalidates surface_content_bounds */
	Surface s;
	float zero4[4] = { 0, 0, 0, 0 }, red4[4] = { 1, 0, 0, 1 };
	surface_init(&s, pf_make(MODE_RGB, SAMPLE_U8, true), zero4);
	surface_fill_rect(&s, rect_make(10, 10, 50, 50), red4);
	Rect b0 = surface_content_bounds(&s);
	uint64_t v0 = s.ver;
	surface_fill_rect(&s, rect_make(0, 0, 256, 256), red4); /* tile-aligned fast path */
	Rect b1 = surface_content_bounds(&s);
	check(s.ver > v0 && rect_w(b0) == 40 && rect_w(b1) == 256, "P1-2: tile-aligned surface_fill_rect bumps s->ver & content bounds");
	surface_free(&s);

	/* P1-8: op_sample respects l->ox, l->oy */
	float bg[4] = { 0, 0, 0, 0 };
	Document *d = doc_new(128, 128, MODE_RGB, SAMPLE_U8, bg, "ox_test");
	Layer *ml = doc_active_mut(d);
	surface_fill_rect(&ml->pixels, rect_make(0, 0, 16, 16), red4);
	ml->ox = 40; ml->oy = 50;
	float smp[4] = { 0 };
	op_sample(d, ml, 45, 55, false, smp);
	check(smp[0] > 0.9f && smp[3] > 0.9f, "P1-8: op_sample reads layer-local coordinates with l->ox/l->oy");
	doc_free(d);

	/* P1-9: HDR Toning bilateral detail works on midtone/dark logL values */
	Document *hd1 = doc_new(32, 32, MODE_RGB, SAMPLE_U8, bg, "hdr1");
	Document *hd2 = doc_new(32, 32, MODE_RGB, SAMPLE_U8, bg, "hdr2");
	Layer *hl1 = doc_active_mut(hd1), *hl2 = doc_active_mut(hd2);
	/* 0.5 apart in log luminance, inside the base's 0.6 edge width: detail. A much higher step is an
	 * edge, which the base keeps and Detail must not touch. */
	float dark[4] = { 0.15f, 0.15f, 0.15f, 1.0f }, mid[4] = { 0.20f, 0.20f, 0.20f, 1.0f };
	surface_fill_rect(&hl1->pixels, rect_make(0, 0, 32, 32), dark);
	surface_fill_rect(&hl1->pixels, rect_make(12, 12, 20, 20), mid);
	surface_fill_rect(&hl2->pixels, rect_make(0, 0, 32, 32), dark);
	surface_fill_rect(&hl2->pixels, rect_make(12, 12, 20, 20), mid);
	HdrToningParams hp1 = op_hdr_toning_default(), hp2 = op_hdr_toning_default();
	hp1.radius = 6.0f; hp1.detail = 0.0f;
	hp2.radius = 6.0f; hp2.detail = 150.0f;
	op_hdr_toning(hd1, &hp1);
	op_hdr_toning(hd2, &hp2);
	float p1[4] = { 0 }, p2[4] = { 0 };
	surface_read_rgba(&doc_active(hd1)->pixels, 15, 15, p1);
	surface_read_rgba(&doc_active(hd2)->pixels, 15, 15, p2);
	check(fabsf(p2[0] - p1[0]) > 0.02f, "P1-9: HDR Toning detail slider modulates midtone contrast via normalized logL");
	doc_free(hd1); doc_free(hd2);

	/* P1-14: ops_ai_refine_edge / ops_decontaminate_rgba safely ignore NULL / negative dims */
	ops_ai_refine_edge(NULL, NULL, NULL, NULL, -4, -4, 0, 0, 0, 0, 4);
	ops_decontaminate_rgba(NULL, NULL, -4, -4, 50.0f);
	check(true, "P1-14: matting helpers safely reject NULL and negative dimensions");
}

int main(void) {
	job_init();
	printf("test_gimp_engine: GIMP-inspired compositor & scaling gates\n");
	test_simd_blends();
	test_chunk_controller();
	test_sparse_boundary();
	test_p0_regressions();
	test_p1_regressions();
	printf("test_gimp_engine: %s\n", g_fail ? "FAIL" : "OK");
	return g_fail ? 1 : 0;
}
