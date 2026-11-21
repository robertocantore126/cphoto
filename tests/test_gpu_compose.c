/* Differential gate (E5): D3D11 GPU compositor vs CPU reference compose_region(). */
#define PC_MEM_TAG MEM_MISC
#include "compose.h"
#include "compose_ref.h"
#include "doc.h"
#include "filters.h"
#include "ops.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail;

static void check(bool ok, const char *what) {
	printf("  %-72s %s\n", what, ok ? "ok" : "FAIL");
	if (!ok) g_fail++;
}

static void fill_pattern_layer(Layer *l, int w, int h, int seed) {
	for (int y = 0; y < h; y++) {
		for (int x = 0; x < w; x++) {
			float px[4] = {
				fmodf((float)(x * 7 + y * 3 + seed * 31), 255.0f) / 255.0f,
				fmodf((float)(x * 5 + y * 11 + seed * 17), 255.0f) / 255.0f,
				fmodf((float)(x * 13 + y * 2 + seed * 43), 255.0f) / 255.0f,
				((x + y + seed) % 7 == 0) ? 0.0f : (0.25f + 0.75f * ((float)((x * 3 + y + seed) % 10) / 9.0f))
			};
			surface_write_pixel(&l->pixels, x, y, px);
		}
	}
}

static float max_diff(const float *a, const float *b, size_t n) {
	float m = 0.0f;
	for (size_t i = 0; i < n; i++) {
		float d = fabsf(a[i] - b[i]);
		if (d > m) m = d;
	}
	return m;
}

int main(void) {
	setbuf(stdout, NULL);
	trace_init();
	printf("test_gpu_compose: D3D11 GPU vs CPU differential\n");
	const int W = 96, H = 96;
	Rect r = rect_make(0, 0, W, H);
	float *cpu = xmalloc((size_t)W * H * 4 * sizeof(float));
	float *gpu = xmalloc((size_t)W * H * 4 * sizeof(float));

	Document *d = doc_new(W, H, MODE_RGB, SAMPLE_U8, NULL, "gpu");
	fill_pattern_layer(doc_layer_mut(d, 0), W, H, 1);
	Layer l1;
	layer_init(&l1, d, "Top");
	fill_pattern_layer(&l1, W, H, 2);
	l1.opacity = 0.75f;
	l1.fill_opacity = 0.85f;
	l1.has_mask = true;
	l1.mask_enabled = true;
	for (int y = 0; y < H; y++)
		for (int x = 0; x < W; x++) {
			float m = (float)x / (float)W;
			surface_write_pixel(&l1.mask, x, y, &m);
		}
	doc_insert_layer(d, d->nlayers, &l1);

	/* Test every GPU blend mode against CPU reference */
	float worst = 0.0f;
	for (int m = BLEND_NORMAL; m < BLEND_COUNT; m++) {
		if (m == BLEND_DISSOLVE) continue;
		doc_layer_mut(d, 1)->blend = (BlendMode)m;
		compose_ref_region(d, r, 0, cpu);
		bool used_gpu = compose_region_gpu(d, r, gpu);
		if (!used_gpu) {
			check(false, "GPU compositor initialised and ran");
			break;
		}
		float md = max_diff(cpu, gpu, (size_t)W * H * 4);
		if (md > worst) worst = md;
		if (md > 1e-3f) {
			char msg[128];
			snprintf(msg, sizeof msg, "blend %s (%d) max diff %.6f <= 1e-3", blend_name((BlendMode)m), m, md);
			check(false, msg);
		}
	}
	char msg[128];
	snprintf(msg, sizeof msg, "all 26 blend modes + mask + opacity match CPU (worst %.6f)", worst);
	check(worst <= 1e-3f, msg);

	/* Test clipping mask */
	Layer l2;
	layer_init(&l2, d, "Clipped");
	fill_pattern_layer(&l2, W, H, 3);
	l2.clipped = true;
	l2.blend = BLEND_MULTIPLY;
	l2.opacity = 0.9f;
	doc_layer_mut(d, 1)->blend = BLEND_NORMAL;
	doc_insert_layer(d, d->nlayers, &l2);
	compose_ref_region(d, r, 0, cpu);
	bool used_gpu = compose_region_gpu(d, r, gpu);
	float clip_diff = max_diff(cpu, gpu, (size_t)W * H * 4);
	snprintf(msg, sizeof msg, "clipping mask matches CPU (diff %.6f)", clip_diff);
	check(used_gpu && clip_diff <= 1e-3f, msg);

	/* Test CPU fallback when an adjustment layer is added */
	Layer adj;
	layer_init(&adj, d, "Adj");
	adj.kind = LAYER_ADJUSTMENT;
	adj.adjust = adjust_default(ADJ_INVERT);
	doc_insert_layer(d, d->nlayers, &adj);
	used_gpu = compose_region_gpu(d, r, gpu);
	compose_ref_region(d, r, 0, cpu);
	float fb_diff = max_diff(cpu, gpu, (size_t)W * H * 4);
	snprintf(msg, sizeof msg, "adjustment layer falls back cleanly to CPU (diff %.6f)", fb_diff);
	check(!used_gpu && fb_diff <= 1e-6f, msg);

	/* Step 4: Test zero-readback GPU view + per-subtree CPU fallback + layer move drag */
	PlatGpu *vg = plat_gpu_create();
	if (!vg) {
		check(false, "plat_gpu_create for view test");
	} else {
		/* Add a raster layer above the adjustment layer to exercise hybrid CPU base + GPU top */
		Layer top;
		layer_init(&top, d, "AboveAdj");
		fill_pattern_layer(&top, W, H, 7);
		top.blend = BLEND_SCREEN;
		top.opacity = 0.8f;
		doc_insert_layer(d, d->nlayers, &top);

		compose_ref_region(d, r, 0, cpu);
		bool vok = compose_view_gpu(vg, d, r, 0.0, 0.0, 1.0, 0xFF000000u, 0);
		bool rok = vok && plat_gpu_read_view_rgba(vg, W, H, gpu);
		float vdiff = rok ? max_diff(cpu, gpu, (size_t)W * H * 4) : 1.0f;
		snprintf(msg, sizeof msg, "GPU view hybrid CPU-subtree + GPU-top matches ref (diff %.6f)", vdiff);
		check(rok && vdiff <= 2e-3f, msg);

		/* Move the top raster layer (atlas hit, zero tile re-upload) */
		doc_layer_mut(d, d->nlayers - 1)->ox = 17;
		doc_layer_mut(d, d->nlayers - 1)->oy = -11;
		compose_ref_region(d, r, 0, cpu);
		vok = compose_view_gpu(vg, d, r, 0.0, 0.0, 1.0, 0xFF000000u, 0);
		rok = vok && plat_gpu_read_view_rgba(vg, W, H, gpu);
		float mdiff = rok ? max_diff(cpu, gpu, (size_t)W * H * 4) : 1.0f;
		snprintf(msg, sizeof msg, "GPU view after layer move matches ref (diff %.6f)", mdiff);
		check(rok && mdiff <= 2e-3f, msg);

		/* 4096x4096 3-layer fit view (zoom = 0.25, mip_shift = 2): must not thrash atlas */
		Document *big = doc_new(4096, 4096, MODE_RGB, SAMPLE_U8, NULL, "big4k");
		float c0[4] = { 0.2f, 0.4f, 0.8f, 1.0f }, c1[4] = { 0.8f, 0.2f, 0.2f, 0.5f }, c2[4] = { 0.1f, 0.9f, 0.3f, 0.5f };
		surface_fill_rect(&doc_layer_mut(big, 0)->pixels, rect_xywh(0, 0, 4096, 4096), c0);
		for (int li = 1; li < 3; li++) {
			Layer bl;
			layer_init(&bl, big, li == 1 ? "L1" : "L2");
			surface_fill_rect(&bl.pixels, rect_xywh(0, 0, 4096, 4096), li == 1 ? c1 : c2);
			bl.opacity = 0.5f;
			doc_insert_layer(big, big->nlayers, &bl);
		}
		Rect fit_cr = rect_make(0, 0, 1024, 1024);
		float *fit_gpu = xmalloc((size_t)1024 * 1024 * 4 * sizeof(float));
		bool fit_ok = compose_view_gpu(vg, big, fit_cr, 0.0, 0.0, 0.25, 0xFF000000u, 0);
		bool fit_read = fit_ok && plat_gpu_read_view_rgba(vg, 1024, 1024, fit_gpu);
		float corner_ref[4];
		compose_ref_region(big, rect_xywh(4000, 4000, 1, 1), 0, corner_ref);
		float corner_diff = 0.0f;
		if (fit_read) {
			size_t idx = ((size_t)1000 * 1024 + 1000) * 4;
			for (int k = 0; k < 4; k++) {
				float df = fabsf(fit_gpu[idx + k] - corner_ref[k]);
				if (df > corner_diff) corner_diff = df;
			}
		}
		snprintf(msg, sizeof msg, "4096x4096 3-layer fit view (zoom 0.25) matches ref (diff %.6f)", corner_diff);
		check(fit_read && corner_diff <= 2e-3f, msg);
		xfree(fit_gpu);
		doc_free(big);

		/* G1: GPU drag overlay (BELOW + moved(offset) + ABOVE) vs CPU drag frame */
		Document *gd = doc_new(W, H, MODE_RGB, SAMPLE_U8, NULL, "g1");
		fill_pattern_layer(doc_layer_mut(gd, 0), W, H, 10);
		Layer gmov, gabv;
		layer_init(&gmov, gd, "Moved");
		fill_pattern_layer(&gmov, W, H, 20);
		gmov.opacity = 0.7f;
		doc_insert_layer(gd, gd->nlayers, &gmov);
		layer_init(&gabv, gd, "Above");
		fill_pattern_layer(&gabv, W, H, 30);
		gabv.opacity = 0.5f;
		doc_insert_layer(gd, gd->nlayers, &gabv);

		float *below_b = xcalloc((size_t)W * H * 4, sizeof(float));
		float *moved_b = xcalloc((size_t)W * H * 4, sizeof(float));
		float *above_b = xcalloc((size_t)W * H * 4, sizeof(float));
		float *drag_gpu = xcalloc((size_t)W * H * 4, sizeof(float));
		float *drag_cpu = xcalloc((size_t)W * H * 4, sizeof(float));
		surface_read_rgba_region(&gd->layers[0]->pixels, r, below_b);
		surface_read_rgba_region(&gd->layers[1]->pixels, r, moved_b);
		surface_read_rgba_region(&gd->layers[2]->pixels, r, above_b);
		for (int i = 0; i < W * H; i++) above_b[i * 4 + 3] *= gd->layers[2]->opacity;

		int dx = 13, dy = -7;
		doc_layer_mut(gd, 1)->ox = dx;
		doc_layer_mut(gd, 1)->oy = dy;
		compose_ref_region(gd, r, 0, drag_cpu);

		PlatGpuDragParams dp = { 0 };
		dp.w = W; dp.h = H; dp.mov_w = W; dp.mov_h = H;
		dp.inv_mat[0] = 1.0f; dp.inv_mat[1] = 0.0f; dp.inv_mat[2] = (float)(-dx);
		dp.inv_mat[3] = 0.0f; dp.inv_mat[4] = 1.0f; dp.inv_mat[5] = (float)(-dy);
		dp.opacity = gd->layers[1]->opacity;
		dp.has_above = true;
		bool g1_ok = plat_gpu_drag_compose(vg, &dp, below_b, moved_b, NULL, above_b, drag_gpu);
		float g1_diff = max_diff(drag_cpu, drag_gpu, (size_t)W * H * 4);
		snprintf(msg, sizeof msg, "G1 GPU drag overlay matches CPU drag frame (diff %.6f <= 1/255)", g1_diff);
		check(g1_ok && g1_diff <= (1.0f / 255.0f), msg);
		xfree(below_b); xfree(moved_b); xfree(above_b); xfree(drag_gpu); xfree(drag_cpu);
		doc_free(gd);

		/* G2: GPU display pyramid matches CPU mip_rows bit-for-bit (including odd dimensions) */
		CompCache mc;
		cache_init(&mc, 257, 193);
		for (int i = 0; i < 257 * 193 * 4; i++) mc.lvl[0][i] = (uint8_t)((i * 37 + 13) & 255);
		cache_refresh_mips(&mc, 0, rect_make(0, 0, 257, 193));
		bool mip_exact = true;
		uint8_t *prev_gpu = mc.lvl[0];
		for (int k = 1; k < mc.levels; k++) {
			size_t nb = (size_t)mc.lw[k] * mc.lh[k] * 4;
			uint8_t *cur_gpu = xmalloc(nb);
			bool ok_m = plat_gpu_mip_downsample(vg, prev_gpu, mc.lw[k - 1], mc.lh[k - 1], cur_gpu, mc.lw[k], mc.lh[k]);
			if (!ok_m || memcmp(cur_gpu, mc.lvl[k], nb) != 0) mip_exact = false;
			if (prev_gpu != mc.lvl[0]) xfree(prev_gpu);
			prev_gpu = cur_gpu;
		}
		if (prev_gpu != mc.lvl[0]) xfree(prev_gpu);
		check(mip_exact, "G2 GPU display mips match CPU mip_rows bit-for-bit across all levels (257x193)");
		cache_free(&mc);

		/* G3: GPU filters vs CPU reference (within 1/255 on random 96x96 tile) */
		const int FW = 96, FH = 96;
		float *fin = xmalloc((size_t)FW * FH * 4 * sizeof(float));
		float *fcpu = xmalloc((size_t)FW * FH * 4 * sizeof(float));
		float *fgpu = xmalloc((size_t)FW * FH * 4 * sizeof(float));
		uint32_t rng = 0x12345678u;
		for (int i = 0; i < FW * FH * 4; i++) {
			rng = rng * 1664525u + 1013904223u;
			fin[i] = (float)(rng >> 24) / 255.0f;
		}
		FilterPass fp_cpu = { fin, fcpu, FW, FH, 0, 0, 0, 0, FW, FH };
		/* Gaussian Blur (radius 3.0) */
		float gkern[19], gsum = 0.0f;
		for (int i = -9; i <= 9; i++) { gkern[i + 9] = expf(-(float)(i * i) / 18.0f); gsum += gkern[i + 9]; }
		for (int i = 0; i < 19; i++) gkern[i] /= gsum;
		FilterExParams ep;
		filter_ex_defaults(FILTER_GAUSSIAN_BLUR, &ep);
		ep.base.radius = 3.0f;
		filter_ex_apply(&ep, &fp_cpu, FW, FH, 0, 0);
		PlatGpuFilterParams gp = { GPU_FILTER_GAUSSIAN, FW, FH, 9, 0, 0, gkern };
		bool ok_f = plat_gpu_filter(vg, &gp, fin, fgpu);
		float df = max_diff(fcpu, fgpu, (size_t)FW * FH * 4);
		snprintf(msg, sizeof msg, "G3 GPU Gaussian Blur matches CPU (diff %.6f <= 1/255)", df);
		check(ok_f && df <= (1.0f / 255.0f), msg);

		/* Box Blur (radius 4) */
		filter_ex_defaults(FILTER_BOX_BLUR, &ep);
		ep.base.radius = 4.0f;
		filter_ex_apply(&ep, &fp_cpu, FW, FH, 0, 0);
		gp = (PlatGpuFilterParams){ GPU_FILTER_BOX, FW, FH, 4, 0, 0, NULL };
		ok_f = plat_gpu_filter(vg, &gp, fin, fgpu);
		df = max_diff(fcpu, fgpu, (size_t)FW * FH * 4);
		snprintf(msg, sizeof msg, "G3 GPU Box Blur matches CPU (diff %.6f <= 1/255)", df);
		check(ok_f && df <= (1.0f / 255.0f), msg);

		/* Unsharp Mask (radius 3, amount 120%, threshold 4) */
		filter_ex_defaults(FILTER_UNSHARP_MASK, &ep);
		ep.base.radius = 3.0f; ep.base.amount = 120.0f; ep.base.threshold = 4.0f;
		filter_ex_apply(&ep, &fp_cpu, FW, FH, 0, 0);
		gp = (PlatGpuFilterParams){ GPU_FILTER_UNSHARP, FW, FH, 9, 1.2f, 4.0f / 255.0f, gkern };
		ok_f = plat_gpu_filter(vg, &gp, fin, fgpu);
		df = max_diff(fcpu, fgpu, (size_t)FW * FH * 4);
		snprintf(msg, sizeof msg, "G3 GPU Unsharp Mask matches CPU (diff %.6f <= 1/255)", df);
		check(ok_f && df <= (1.0f / 255.0f), msg);

		/* Motion Blur (angle 35, distance 12) */
		filter_ex_defaults(FILTER_MOTION_BLUR, &ep);
		ep.angle = 35.0f; ep.distance = 12.0f;
		filter_ex_apply(&ep, &fp_cpu, FW, FH, 0, 0);
		gp = (PlatGpuFilterParams){ GPU_FILTER_MOTION, FW, FH, 0, 35.0f, 12.0f, NULL };
		ok_f = plat_gpu_filter(vg, &gp, fin, fgpu);
		df = max_diff(fcpu, fgpu, (size_t)FW * FH * 4);
		snprintf(msg, sizeof msg, "G3 GPU Motion Blur matches CPU (diff %.6f <= 1/255)", df);
		check(ok_f && df <= (1.0f / 255.0f), msg);

		/* Surface Blur (radius 4, threshold 25) */
		filter_ex_defaults(FILTER_SURFACE_BLUR, &ep);
		ep.base.radius = 4.0f; ep.base.threshold = 25.0f;
		filter_ex_apply(&ep, &fp_cpu, FW, FH, 0, 0);
		gp = (PlatGpuFilterParams){ GPU_FILTER_SURFACE, FW, FH, 4, 25.0f, 0, NULL };
		ok_f = plat_gpu_filter(vg, &gp, fin, fgpu);
		df = max_diff(fcpu, fgpu, (size_t)FW * FH * 4);
		snprintf(msg, sizeof msg, "G3 GPU Surface Blur matches CPU (diff %.6f <= 1/255)", df);
		check(ok_f && df <= (1.0f / 255.0f), msg);

		/* Minimum & Maximum (radius 3) */
		filter_ex_defaults(FILTER_MINIMUM, &ep);
		ep.base.radius = 3.0f; ep.preserve = 0;
		filter_ex_apply(&ep, &fp_cpu, FW, FH, 0, 0);
		gp = (PlatGpuFilterParams){ GPU_FILTER_MIN, FW, FH, 3, 0, 0, NULL };
		ok_f = plat_gpu_filter(vg, &gp, fin, fgpu);
		df = max_diff(fcpu, fgpu, (size_t)FW * FH * 4);
		snprintf(msg, sizeof msg, "G3 GPU Minimum matches CPU (diff %.6f <= 1/255)", df);
		check(ok_f && df <= (1.0f / 255.0f), msg);

		filter_ex_defaults(FILTER_MAXIMUM, &ep);
		ep.base.radius = 3.0f; ep.preserve = 0;
		filter_ex_apply(&ep, &fp_cpu, FW, FH, 0, 0);
		gp = (PlatGpuFilterParams){ GPU_FILTER_MAX, FW, FH, 3, 0, 0, NULL };
		ok_f = plat_gpu_filter(vg, &gp, fin, fgpu);
		df = max_diff(fcpu, fgpu, (size_t)FW * FH * 4);
		snprintf(msg, sizeof msg, "G3 GPU Maximum matches CPU (diff %.6f <= 1/255)", df);
		check(ok_f && df <= (1.0f / 255.0f), msg);

		/* G3 wired: filter_ex_apply itself takes the GPU route (forced past the size rule) for the
		 * kinds it hands over, and its result matches its own CPU route within 1/255 */
		{
			struct { FilterKind k; float radius, amount, threshold, angle, distance; const char *name; } wk[] = {
				{ FILTER_GAUSSIAN_BLUR, 6.0f, 0, 0, 0, 0, "Gaussian Blur" },
				{ FILTER_UNSHARP_MASK, 4.0f, 150.0f, 3.0f, 0, 0, "Unsharp Mask" },
				{ FILTER_MOTION_BLUR, 0, 0, 0, 20.0f, 15.0f, "Motion Blur" },
				{ FILTER_SURFACE_BLUR, 5.0f, 0, 20.0f, 0, 0, "Surface Blur" },
				{ FILTER_MINIMUM, 3.0f, 0, 0, 0, 0, "Minimum" },
				{ FILTER_MAXIMUM, 4.0f, 0, 0, 0, 0, "Maximum" },
			};
			FilterPass fp_w = { fin, fcpu, FW, FH, 0, 0, 0, 0, FW, FH };
			for (int i = 0; i < (int)(sizeof wk / sizeof wk[0]); i++) {
				filter_ex_defaults(wk[i].k, &ep);
				ep.base.radius = wk[i].radius; ep.base.amount = wk[i].amount; ep.base.threshold = wk[i].threshold;
				ep.angle = wk[i].angle; ep.distance = wk[i].distance; ep.preserve = 0;
				filter_gpu_set_override(0);
				fp_w.out = fcpu;
				filter_ex_apply(&ep, &fp_w, FW, FH, 0, 0);
				filter_gpu_set_override(1);
				long t0 = filter_gpu_taken();
				fp_w.out = fgpu;
				filter_ex_apply(&ep, &fp_w, FW, FH, 0, 0);
				bool took = filter_gpu_taken() == t0 + 1;
				filter_gpu_set_override(-1);
				df = max_diff(fcpu, fgpu, (size_t)FW * FH * 4);
				snprintf(msg, sizeof msg, "G3 wired: %s runs on the GPU from filter_ex_apply (diff %.6f)", wk[i].name, df);
				check(took && df <= (1.0f / 255.0f), msg);
			}
			/* the size rule keeps a small buffer on the CPU */
			long t0 = filter_gpu_taken();
			filter_ex_defaults(FILTER_GAUSSIAN_BLUR, &ep);
			ep.base.radius = 6.0f;
			fp_w.out = fgpu;
			filter_ex_apply(&ep, &fp_w, FW, FH, 0, 0);
			check(filter_gpu_taken() == t0, "G3 wired: a 96x96 pass stays on the CPU (under 1 Mpx)");
		}

		xfree(fin); xfree(fcpu); xfree(fgpu);

		plat_gpu_destroy(vg);
	}

	xfree(cpu);
	xfree(gpu);
	doc_free(d);
	printf("test_gpu_compose: %s\n", g_fail ? "FAILED" : "OK");
	return g_fail ? 1 : 0;
}
