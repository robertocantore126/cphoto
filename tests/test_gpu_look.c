/* Gate: GPU Photo Look spatial shader (plat_gpu_look_win32.c) vs CPU compose_region,
 * plus Free Transform GPU/CPU fallback abort (compose_gpu_tf_note_cpu). */
#define PC_MEM_TAG MEM_MISC
#include "compose.h"
#include "adjust.h"
#include "doc.h"
#include "plat.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define W 600
#define H 400

static int g_fail;

static Document *make_doc(void) {
	float clear[4] = { 0, 0, 0, 0 };
	Document *d = doc_new(W, H, MODE_RGB, SAMPLE_U8, clear, "look_test");
	Layer *bg = doc_layer_mut(d, 0);
	float *px = (float *)pc_alloc((size_t)W * H * 4u * sizeof(float), MEM_SCRATCH);
	for (int y = 0; y < H; y++) {
		for (int x = 0; x < W; x++) {
			size_t o = ((size_t)y * W + x) * 4u;
			uint32_t h = (uint32_t)x * 374761393u + (uint32_t)y * 668265263u;
			h = (h ^ (h >> 13)) * 1274126177u;
			float n = (float)(h & 255u) / 255.0f;
			bool hole = (x >= 240 && x < 272 && y >= 240 && y < 272);
			bool edge = ((x / 17 + y / 19) & 1) != 0;
			px[o + 0] = hole ? 0.0f : fclamp((float)x / W * 0.7f + (edge ? 0.25f : 0.05f) + (n - 0.5f) * 0.15f, 0.0f, 1.0f);
			px[o + 1] = hole ? 0.0f : fclamp((float)y / H * 0.7f + (edge ? 0.05f : 0.22f) + (n - 0.5f) * 0.15f, 0.0f, 1.0f);
			px[o + 2] = hole ? 0.0f : fclamp(0.5f + 0.35f * sinf(x * 0.04f) * cosf(y * 0.05f) + (n - 0.5f) * 0.15f, 0.0f, 1.0f);
			px[o + 3] = hole ? 0.0f : ((x > 520 && y > 320) ? 0.6f : 1.0f);
		}
	}
	surface_write_rgba_region(&bg->pixels, rect_make(0, 0, W, H), px);
	pc_free(px);
	return d;
}

static void add_look_layer(Document *d, const Adjust *a, float opacity) {
	Layer l;
	layer_init(&l, d, "Look");
	l.kind = LAYER_ADJUSTMENT;
	l.adjust = *a;
	l.opacity = opacity;
	doc_insert_layer(d, d->nlayers, &l);
}

static void cpu_render(const Document *d, uint8_t *out) {
	float *fb = (float *)pc_alloc((size_t)W * H * 4u * sizeof(float), MEM_SCRATCH);
	compose_region(d, rect_make(0, 0, W, H), fb);
	for (size_t i = 0; i < (size_t)W * H * 4u; i++)
		out[i] = (uint8_t)iclamp((int)(fclamp(fb[i], 0.0f, 1.0f) * 255.0f + 0.5f), 0, 255);
	pc_free(fb);
}

static int compare_imgs(const uint8_t *a, const uint8_t *b, int *out_bad, int tol) {
	int max_d = 0, bad = 0;
	for (size_t i = 0; i < (size_t)W * H; i++) {
		int dm = 0;
		for (int c = 0; c < 4; c++) {
			int d = abs((int)a[i * 4 + c] - (int)b[i * 4 + c]);
			if (d > dm) dm = d;
		}
		if (dm > max_d) max_d = dm;
		if (dm > tol) bad++;
	}
	if (out_bad) *out_bad = bad;
	return max_d;
}

static void run_look_case(PlatGpu *g, const char *name, const Adjust *a, float opacity, int tol, bool split_batches) {
	Document *d = make_doc();
	add_look_layer(d, a, opacity);
	if (compose_look_top_gpu_idx(d) != 1) {
		printf("  %-32s top_gpu_idx=%d (expected 1)  FAIL\n", name, compose_look_top_gpu_idx(d));
		g_fail++; doc_free(d); return;
	}
	uint8_t *cpu = (uint8_t *)pc_alloc((size_t)W * H * 4u, MEM_SCRATCH);
	uint8_t *gpu = (uint8_t *)pc_calloc((size_t)W * H * 4u, 1, MEM_SCRATCH);
	cpu_render(d, cpu);

	CompGpu *cg = compose_gpu_create(g);
	int tw = (W + TILE_SIZE - 1) / TILE_SIZE, th = (H + TILE_SIZE - 1) / TILE_SIZE, nt = tw * th;
	uint32_t tids[64];
	for (int i = 0; i < nt; i++) tids[i] = (uint32_t)i;
	bool ok = true;
	if (split_batches && nt >= 2) {
		int half = nt / 2;
		ok = compose_gpu_sync(cg, d, tids, half) && compose_gpu_sync(cg, d, tids + half, nt - half);
	} else {
		ok = compose_gpu_sync(cg, d, tids, nt);
	}
	if (!ok || !compose_gpu_read_rect(cg, d, rect_make(0, 0, W, H), gpu, W)) {
		printf("  %-32s GPU sync/read failed  FAIL\n", name);
		g_fail++;
	} else {
		int bad = 0;
		int md = compare_imgs(cpu, gpu, &bad, tol);
		if (bad > 0) {
			printf("  %-32s max_diff=%d bad_px=%d (tol=%d)  FAIL\n", name, md, bad, tol);
			g_fail++;
		} else {
			printf("  %-32s max_diff=%d  PASS\n", name, md);
		}
		/* Self-check (docs/RULES.md 6): mutating one pixel must be caught */
		gpu[100 * 4] ^= 0x40;
		int bad2 = 0;
		compare_imgs(cpu, gpu, &bad2, tol);
		if (bad2 == 0) { printf("  %-32s self-check failed  FAIL\n", name); g_fail++; }
	}
	compose_gpu_destroy(cg);
	pc_free(gpu); pc_free(cpu);
	doc_free(d);
}

static void test_look_pre_grow(PlatGpu *g) {
	/* H1: growing out_tiles_cap (>64 slots) must preserve existing pre_buf tiles for spatial Look neighbors. */
	int bw = 2560, bh = 2048; /* 10 x 8 = 80 tiles > initial 64-slot out_buf */
	float col[4] = { 0.8f, 0.5f, 0.3f, 1.0f };
	Document *d = doc_new(bw, bh, MODE_RGB, SAMPLE_U8, col, "look_grow");
	Adjust a = adjust_default(ADJ_PHOTO_LOOK);
	a.look_sharp_amt = 80.0f; a.look_sharp_rad = 2.0f; a.look_sharp_detail = 50.0f;
	add_look_layer(d, &a, 1.0f);
	CompGpu *cg = compose_gpu_create(g);
	uint32_t row0[10], rest[70];
	for (int i = 0; i < 10; i++) row0[i] = (uint32_t)i;
	for (int i = 0; i < 70; i++) rest[i] = (uint32_t)(10 + i);
	bool ok = compose_gpu_sync(cg, d, row0, 10);
	uint8_t *before = (uint8_t *)pc_calloc(256u * 256u * 4u, 1, MEM_SCRATCH);
	uint8_t *tile = (uint8_t *)pc_calloc(256u * 256u * 4u, 1, MEM_SCRATCH);
	ok = ok && compose_gpu_read_rect(cg, d, rect_make(0, 0, 256, 256), before, 256);
	ok = ok && compose_gpu_sync(cg, d, rest, 70);
	ok = ok && compose_gpu_read_rect(cg, d, rect_make(0, 0, 256, 256), tile, 256);
	int bad = 0;
	for (int y = 0; y < 240; y++) for (int x = 0; x < 256; x++) {
		int i = (y * 256 + x) * 4;
		if (tile[i + 3] < 250 || abs((int)tile[i] - (int)before[i]) > 2 || abs((int)tile[i + 1] - (int)before[i + 1]) > 2) bad++;
	}
	if (!ok || bad > 0) {
		printf("  %-32s ok=%d bad_px=%d (px0=%u,%u,%u,%u vs %u,%u,%u,%u)  FAIL\n", "look_pre_buf_grow", ok, bad,
			tile[0], tile[1], tile[2], tile[3], before[0], before[1], before[2], before[3]);
		g_fail++;
	} else {
		printf("  %-32s PASS\n", "look_pre_buf_grow");
	}
	pc_free(before); pc_free(tile); compose_gpu_destroy(cg); doc_free(d);
}

static void test_tf_cpu_abort(PlatGpu *g) {
	Document *d = make_doc();
	Layer eq;
	layer_init(&eq, d, "Eq");
	eq.kind = LAYER_ADJUSTMENT;
	eq.adjust.kind = ADJ_EQUALIZE;
	doc_insert_layer(d, d->nlayers, &eq);

	CompGpu *cg = compose_gpu_create(g);
	plat_gpu_res_ensure_target(compose_gpu_res(cg), W, H);
	plat_gpu_res_clear_target(compose_gpu_res(cg));
	uint32_t dummy[16]; memset(dummy, 0xFF, sizeof dummy);
	GpuTfLayer gl = { d->layers[0]->id, 0u, 4, 4, rect_make(0, 0, 128, 128), rect_make(300, 100, 428, 228) };
	if (!compose_gpu_tf_begin(cg, &gl, 1, dummy, 16)) {
		printf("  %-32s tf_begin failed  FAIL\n", "tf_cpu_abort");
		g_fail++; compose_gpu_destroy(cg); doc_free(d); return;
	}
	uint32_t t0 = 0;
	compose_gpu_sync(cg, d, &t0, 1);
	if (!compose_gpu_tf_failed()) {
		printf("  %-32s failed flag not raised  FAIL\n", "tf_cpu_abort");
		g_fail++;
	} else {
		uint8_t *out = (uint8_t *)pc_alloc((size_t)TILE_SIZE * TILE_SIZE * 4u, MEM_SCRATCH);
		compose_gpu_read_rect(cg, d, rect_make(0, 0, TILE_SIZE, TILE_SIZE), out, TILE_SIZE);
		int nonzero = 0;
		for (size_t i = 0; i < (size_t)TILE_SIZE * TILE_SIZE * 4u; i++) if (out[i] != 0) { nonzero = 1; break; }
		if (nonzero) { printf("  %-32s stale CPU pixels uploaded  FAIL\n", "tf_cpu_abort"); g_fail++; }
		else printf("  %-32s aborted before upload  PASS\n", "tf_cpu_abort");
		pc_free(out);
	}
	compose_gpu_tf_end();

	/* Also verify hidden layer (group child) triggers abort */
	uint64_t hid = d->layers[0]->id;
	compose_gpu_tf_set_hidden(&hid, 1);
	compose_gpu_sync(cg, d, &t0, 1);
	if (!compose_gpu_tf_failed()) {
		printf("  %-32s hidden layer did not trip  FAIL\n", "tf_hidden_abort");
		g_fail++;
	} else {
		printf("  %-32s hidden layer tripped  PASS\n", "tf_hidden_abort");
	}
	/* Also verify prefetch refuses to run during active GPU transform preview */
	if (render_thread_submit_prefetch(d, &t0, 1, 4, (W + 255) / 256)) {
		printf("  %-32s prefetch ran during GPU TF  FAIL\n", "tf_no_prefetch");
		g_fail++;
	} else {
		printf("  %-32s prefetch blocked during TF  PASS\n", "tf_no_prefetch");
	}
	compose_gpu_tf_end();
	compose_gpu_destroy(cg);
	doc_free(d);
}

int main(void) {
	trace_init();
	PlatGpu *g = plat_gpu_create();
	if (!g) { printf("test_gpu_look: no D3D11 GPU available (skipped)\n"); return 0; }
	printf("test_gpu_look:\n");

	Adjust a1 = adjust_default(ADJ_PHOTO_LOOK);
	a1.look_sharp_amt = 89.0f; a1.look_sharp_rad = 1.0f; a1.look_nr_color = 1.0f;
	run_look_case(g, "sharpen89_cnr1", &a1, 1.0f, 2, false);
	run_look_case(g, "sharpen89_cnr1_split", &a1, 1.0f, 2, true);

	Adjust a2 = adjust_default(ADJ_PHOTO_LOOK);
	a2.look_sharp_amt = 60.0f; a2.look_sharp_rad = 2.0f; a2.look_sharp_detail = 50.0f; a2.look_sharp_mask = 10.0f;
	a2.look_nr_lum = 40.0f; a2.look_nr_detail = 50.0f; a2.look_nr_contrast = 20.0f;
	a2.look_nr_color = 35.0f; a2.look_nr_color_detail = 50.0f; a2.look_nr_color_smooth = 40.0f;
	a2.look_nr_outliers = true;
	a2.look_exposure = 0.4f; a2.look_contrast = 25.0f; a2.look_intensity = 65.0f;
	run_look_case(g, "full_detail_grade_mix", &a2, 0.8f, 3, true);

	Adjust a3 = adjust_default(ADJ_PHOTO_LOOK);
	a3.look_opt_vig = -35.0f; a3.look_opt_vig_mid = 45.0f;
	a3.look_vig_amount = -40.0f; a3.look_vig_mid = 50.0f; a3.look_vig_feather = 50.0f; a3.look_vig_round = -30.0f;
	a3.look_grain_amount = 35.0f; a3.look_grain_size = 40.0f; a3.look_grain_rough = 60.0f;
	run_look_case(g, "vignette_grain_optvig", &a3, 1.0f, 2, false);

	Adjust a4 = adjust_default(ADJ_PHOTO_LOOK);
	a4.look_sharp_amt = 600.0f; a4.look_sharp_rad = 12.0f; a4.look_sharp_detail = 200.0f;
	run_look_case(g, "fry_sharp600_rad12", &a4, 1.0f, 8, true); /* 12x sharpen gain amplifies 0.5 LSB of RGBA8 pre_buf by ~6 LSB */

	test_tf_cpu_abort(g);
	test_look_pre_grow(g);

	/* Regression: editing the top Photo Look in a >=16-layer doc (where CG_CP_DYN is active and
	 * dyn_hi == look_li) must never drop layers below the Photo Look via stale mask_from. */
	{
		Document *d = make_doc();
		for (int k = 0; k < 20; k++) {
			Layer l; layer_init(&l, d, "L");
			float col[4] = { (k & 1) ? 1.0f : 0.1f, (k & 2) ? 0.9f : 0.2f, 0.8f, 1.0f };
			surface_fill_rect(&l.pixels, rect_make(20 + k * 20, 20 + k * 10, 120 + k * 20, 120 + k * 10), col);
			doc_insert_layer(d, d->nlayers, &l);
		}
		add_look_layer(d, &a1, 1.0f);
		int look_i = d->nlayers - 1;
		CompGpu *cg = compose_gpu_create(g);
		uint32_t tids[6] = { 0, 1, 2, 3, 4, 5 };
		compose_gpu_sync(cg, d, tids, 6);
		/* Now edit a setting on the Photo Look twice so CG_CP_DYN is populated and checked */
		doc_layer_mut(d, look_i)->adjust.look_sharp_amt = 40.0f;
		compose_gpu_sync(cg, d, tids, 6);
		doc_layer_mut(d, look_i)->adjust.look_sharp_amt = 80.0f;
		compose_gpu_sync(cg, d, tids, 6);
		uint8_t *cpu = (uint8_t *)pc_alloc((size_t)W * H * 4u, MEM_SCRATCH);
		uint8_t *gpu = (uint8_t *)pc_calloc((size_t)W * H * 4u, 1, MEM_SCRATCH);
		cpu_render(d, cpu);
		compose_gpu_read_rect(cg, d, rect_make(0, 0, W, H), gpu, W);
		int bad = 0, md = compare_imgs(cpu, gpu, &bad, 3);
		if (bad > 0) { printf("  %-32s max_diff=%d bad_px=%d  FAIL\n", "edit_look_20layers", md, bad); g_fail++; }
		else printf("  %-32s max_diff=%d  PASS\n", "edit_look_20layers", md);
		pc_free(gpu); pc_free(cpu); compose_gpu_destroy(cg); doc_free(d);
	}

	plat_gpu_destroy(g);
	if (g_fail) { printf("test_gpu_look: %d FAILED\n", g_fail); return 1; }
	printf("test_gpu_look: ALL PASS\n");
	return 0;
}
