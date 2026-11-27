/* Gate test for Step 7: runtime-dispatched AVX2/SSE2 blend & unpack kernels,
 * parallel filters/matting, and zero per-pixel getenv. */
#define PC_MEM_TAG MEM_MISC
#include "compose.h"
#include "engine.h"
#include "filters.h"
#include "ops.h"
#include "raster.h"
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

int main(void) {
	printf("test_kernels (cpu_has_avx2=%d):\n", cpu_has_avx2() ? 1 : 0);

	/* 1. Verify compose_blend_normal_sse (AVX2/SSE2) against scalar reference */
	const int W = 73, H = 19; /* odd width to exercise AVX2 + SSE2 + scalar tails */
	size_t n = (size_t)W * H;
	float *out_simd = xmalloc(n * 4 * sizeof(float));
	float *out_ref = xmalloc(n * 4 * sizeof(float));
	float *src = xmalloc(n * 4 * sizeof(float));
	for (size_t i = 0; i < n; i++) {
		out_simd[i * 4 + 0] = out_ref[i * 4 + 0] = (float)((i * 13) % 100) / 100.0f;
		out_simd[i * 4 + 1] = out_ref[i * 4 + 1] = (float)((i * 29) % 100) / 100.0f;
		out_simd[i * 4 + 2] = out_ref[i * 4 + 2] = (float)((i * 47) % 100) / 100.0f;
		out_simd[i * 4 + 3] = out_ref[i * 4 + 3] = (i % 7 == 0) ? 0.0f : (0.1f + 0.8f * ((float)(i % 11) / 10.0f));
		src[i * 4 + 0] = (float)((i * 19 + 5) % 100) / 100.0f;
		src[i * 4 + 1] = (float)((i * 37 + 11) % 100) / 100.0f;
		src[i * 4 + 2] = (float)((i * 53 + 3) % 100) / 100.0f;
		src[i * 4 + 3] = (i % 5 == 0) ? 0.0f : (i % 9 == 0 ? 1.0f : (0.2f + 0.7f * ((float)(i % 7) / 6.0f)));
	}
	float opacity = 0.73f;
	compose_blend_normal_sse(out_simd, src, W, H, opacity);
	for (size_t i = 0; i < n; i++) {
		float *o = out_ref + i * 4, *s = src + i * 4;
		float as = s[3] * opacity;
		if (as <= 0.0f) continue;
		if (as >= 1.0f) { o[0] = s[0]; o[1] = s[1]; o[2] = s[2]; o[3] = 1.0f; continue; }
		float ab = o[3];
		if (ab <= 0.0f) { o[0] = s[0]; o[1] = s[1]; o[2] = s[2]; o[3] = as; continue; }
		float ao = as + ab * (1.0f - as);
		float f0 = (1.0f - as) * ab / ao, f1 = as / ao;
		o[0] = o[0] * f0 + s[0] * f1;
		o[1] = o[1] * f0 + s[1] * f1;
		o[2] = o[2] * f0 + s[2] * f1;
		o[3] = ao;
	}
	float worst_blend = 0.0f;
	for (size_t i = 0; i < n * 4; i++) {
		float d = fabsf(out_simd[i] - out_ref[i]);
		if (d > worst_blend) worst_blend = d;
	}
	check(worst_blend < 1e-6f, "compose_blend_normal_sse (AVX2/SSE2) matches scalar within 1e-6");

	/* 2. Verify compose_store_premul_rgba8 (AVX2/SSE2) against scalar rounding */
	uint8_t *p8_simd = xmalloc(n * 4);
	uint8_t *p8_ref = xmalloc(n * 4);
	compose_store_premul_rgba8(p8_simd, W, 0, 0, W, H, out_ref);
	for (size_t i = 0; i < n; i++) {
		const float *s = out_ref + i * 4;
		float a = fclamp(s[3], 0.0f, 1.0f);
		p8_ref[i * 4 + 0] = (uint8_t)(fclamp(s[0], 0.0f, 1.0f) * a * 255.0f + 0.5f);
		p8_ref[i * 4 + 1] = (uint8_t)(fclamp(s[1], 0.0f, 1.0f) * a * 255.0f + 0.5f);
		p8_ref[i * 4 + 2] = (uint8_t)(fclamp(s[2], 0.0f, 1.0f) * a * 255.0f + 0.5f);
		p8_ref[i * 4 + 3] = (uint8_t)(a * 255.0f + 0.5f);
	}
	check(memcmp(p8_simd, p8_ref, n * 4) == 0, "compose_store_premul_rgba8 (AVX2/SSE2) matches scalar bit-for-bit");

	/* 3. Verify raster_unpack_rgba8_avx2 against scalar */
	float *up_avx = xmalloc(n * 4 * sizeof(float));
	raster_unpack_rgba8_avx2(up_avx, p8_ref, (int)n);
	float worst_unpack = 0.0f;
	for (size_t i = 0; i < n * 4; i++) {
		float d = fabsf(up_avx[i] - (float)p8_ref[i] / 255.0f);
		if (d > worst_unpack) worst_unpack = d;
	}
	check(worst_unpack < 1e-6f, "raster_unpack_rgba8_avx2 matches scalar within 1e-6");

	/* 4. Verify K2 compose_blend_rgba8_over_f32 (with and without 8-bit mask) vs generic float path */
	{
		float *out_k2 = xmalloc(n * 4 * sizeof(float));
		float *out_gen = xmalloc(n * 4 * sizeof(float));
		uint8_t *src8 = xmalloc(n * 4);
		uint8_t *mask8 = xmalloc(n);
		float *src_f = xmalloc(n * 4 * sizeof(float));
		for (size_t i = 0; i < n; i++) {
			out_k2[i * 4 + 0] = out_gen[i * 4 + 0] = (float)((i * 17) % 100) / 100.0f;
			out_k2[i * 4 + 1] = out_gen[i * 4 + 1] = (float)((i * 31) % 100) / 100.0f;
			out_k2[i * 4 + 2] = out_gen[i * 4 + 2] = (float)((i * 43) % 100) / 100.0f;
			out_k2[i * 4 + 3] = out_gen[i * 4 + 3] = (i % 7 == 0) ? 0.0f : 0.6f;
			bool blank_row = ((i / W) % 4 == 0);
			src8[i * 4 + 0] = (uint8_t)((i * 23 + 7) & 255);
			src8[i * 4 + 1] = (uint8_t)((i * 59 + 3) & 255);
			src8[i * 4 + 2] = (uint8_t)((i * 97 + 11) & 255);
			src8[i * 4 + 3] = blank_row ? 0 : (uint8_t)((i * 41) & 255);
			mask8[i] = (uint8_t)((i * 67 + 13) & 255);
			src_f[i * 4 + 0] = src8[i * 4 + 0] / 255.0f;
			src_f[i * 4 + 1] = src8[i * 4 + 1] / 255.0f;
			src_f[i * 4 + 2] = src8[i * 4 + 2] / 255.0f;
			src_f[i * 4 + 3] = (src8[i * 4 + 3] / 255.0f) * (mask8[i] / 255.0f);
		}
		compose_blend_rgba8_over_f32(out_k2, W, src8, W, mask8, W, W, H, 0.73f);
		compose_blend_normal_sse(out_gen, src_f, W, H, 0.73f);
		uint8_t *q_k2 = xmalloc(n * 4), *q_gen = xmalloc(n * 4);
		compose_store_premul_rgba8(q_k2, W, 0, 0, W, H, out_k2);
		compose_store_premul_rgba8(q_gen, W, 0, 0, W, H, out_gen);
		check(memcmp(q_k2, q_gen, n * 4) == 0, "K2 compose_blend_rgba8_over_f32 (masked) matches generic 8-bit exact");
		xfree(q_k2); xfree(q_gen); xfree(out_k2); xfree(out_gen); xfree(src8); xfree(mask8); xfree(src_f);
	}

	/* 4b. Verify K5 compose_blend_batch_rgba8_over_f32 (4 layers) vs one-by-one */
	{
		float *out_b = xmalloc(n * 4 * sizeof(float));
		float *out_1 = xmalloc(n * 4 * sizeof(float));
		uint8_t *sbuf[4];
		BatchLayer bl[4];
		Rect full = rect_make(0, 0, W, H);
		for (size_t i = 0; i < n; i++) {
			out_b[i * 4 + 0] = out_1[i * 4 + 0] = (float)((i * 11) % 100) / 100.0f;
			out_b[i * 4 + 1] = out_1[i * 4 + 1] = (float)((i * 23) % 100) / 100.0f;
			out_b[i * 4 + 2] = out_1[i * 4 + 2] = (float)((i * 37) % 100) / 100.0f;
			out_b[i * 4 + 3] = out_1[i * 4 + 3] = (i % 5 == 0) ? 0.0f : 0.4f;
		}
		for (int k = 0; k < 4; k++) {
			sbuf[k] = xmalloc(n * 4);
			for (size_t i = 0; i < n; i++) {
				sbuf[k][i * 4 + 0] = (uint8_t)((i * (17 + k * 7) + k * 19) & 255);
				sbuf[k][i * 4 + 1] = (uint8_t)((i * (31 + k * 5) + k * 41) & 255);
				sbuf[k][i * 4 + 2] = (uint8_t)((i * (53 + k * 3) + k * 67) & 255);
				sbuf[k][i * 4 + 3] = ((i + k) % 4 == 0) ? 0 : (uint8_t)((i * 29 + k * 51) & 255);
			}
			Rect sr = rect_make(k * 5, k * 2, W - (3 - k) * 4, H - (3 - k) * 2);
			float op = 0.45f + 0.15f * k;
			bl[k] = (BatchLayer){ sbuf[k], W, 0, 0, sr, op * (1.0f / 255.0f) };
			compose_blend_rgba8_over_f32(out_1 + ((size_t)sr.y0 * W + sr.x0) * 4, W,
				sbuf[k] + ((size_t)sr.y0 * W + sr.x0) * 4, W, NULL, 0, rect_w(sr), rect_h(sr), op);
		}
		compose_blend_batch_rgba8_over_f32(out_b, W, full, bl, 4);
		uint8_t *qb = xmalloc(n * 4), *q1 = xmalloc(n * 4);
		compose_store_premul_rgba8(qb, W, 0, 0, W, H, out_b);
		compose_store_premul_rgba8(q1, W, 0, 0, W, H, out_1);
		check(memcmp(qb, q1, n * 4) == 0, "K5 compose_blend_batch_rgba8_over_f32 matches one-by-one 8-bit exact");
		xfree(qb); xfree(q1); xfree(out_b); xfree(out_1);
		for (int k = 0; k < 4; k++) xfree(sbuf[k]);
	}

	/* 5. Verify K6 one-colour uniform areas vs per-pixel reference */
	{
		trace_init();
		trace_set_enabled(true);
		Session su;
		session_init(&su, (Services){ 0 });
		session_new_document(&su, 512, 512, 0, "k6-uniform");
		cmd_run(&su, "layer.new");
		su.fg[0] = 0.2f; su.fg[1] = 0.6f; su.fg[2] = 0.8f; su.fg[3] = 1.0f;
		session_set_tool(&su, TOOL_BRUSH);
		su.brush.size = 24.0f;
		tool_down(&su, 60, 60, 1.0f, 0);
		tool_up(&su, 80, 80, 0);
		layer_new_adjustment(&su, ADJ_INVERT);
		trace_frame_end();
		int64_t u0 = trace_counter_total(C_UNIFORM_TILES);
		compose_set_uniform_areas(true);
		cache_invalidate_all(&su.cache);
		while (!rect_is_empty(cache_update(&su.cache, su.doc))) {}
		trace_frame_end();
		int64_t u1 = trace_counter_total(C_UNIFORM_TILES);
		size_t bytes = (size_t)512 * 512 * 4;
		uint8_t *got = xmalloc(bytes);
		memcpy(got, su.cache.lvl[0], bytes);
		compose_set_uniform_areas(false);
		cache_invalidate_all(&su.cache);
		while (!rect_is_empty(cache_update(&su.cache, su.doc))) {}
		compose_set_uniform_areas(true);
		check(u1 - u0 >= 3, "K6 uniform areas skipped per-pixel compose on sparse tiles (counter > 0)");
		check(memcmp(got, su.cache.lvl[0], bytes) == 0, "K6 uniform areas matches per-pixel reference bit-for-bit");
		xfree(got);
		session_close_document(&su);
	}

	/* 6. Parallel Gaussian & Box blur (H2) byte-equal to serial, and the blur changed the image
	 * (FilterPass is { in, out, w, h, x0, y0, rx, ry, rw, rh }: the whole buffer is written) */
	float *fout = xmalloc(n * 4 * sizeof(float)), *fser = xmalloc(n * 4 * sizeof(float));
	FilterKind blur_kinds[2] = { FILTER_GAUSSIAN_BLUR, FILTER_BOX_BLUR };
	for (int bk = 0; bk < 2; bk++) {
		FilterParams fp = { blur_kinds[bk], 2.5f, 0.0f, 0.0f, false, false, 1 };
		FilterPass pass = { out_ref, fser, W, H, 0, 0, 0, 0, W, H };
		memset(fser, 0xFF, n * 4 * sizeof(float));
		memset(fout, 0xFF, n * 4 * sizeof(float));
		filter_set_par_override(0);
		filter_apply(&fp, &pass);
		pass.out = fout;
		filter_set_par_override(1);
		filter_apply(&fp, &pass);
		filter_set_par_override(-1);
		check(memcmp(fout, fser, n * 4 * sizeof(float)) == 0 && memcmp(fout, out_ref, n * 4 * sizeof(float)) != 0,
			bk == 0 ? "H2 parallel Gaussian blur byte-equal to serial (and blurred)" : "H2 parallel Box blur byte-equal to serial (and blurred)");
	}
	xfree(fser);

	xfree(fout);
	xfree(up_avx);
	xfree(p8_simd);
	xfree(p8_ref);
	xfree(out_simd);
	xfree(out_ref);
	xfree(src);
	printf("test_kernels: %s\n", g_fail ? "FAILED" : "OK");
	return g_fail ? 1 : 0;
}
