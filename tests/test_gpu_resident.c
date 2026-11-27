#include "compose.h"
#include "compose_ref.h"
#include "engine.h"
#include "plat.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail = 0;
static void check(bool ok, const char *msg) {
	if (!ok) { printf("  FAIL: %s\n", msg); g_fail++; }
	else printf("  %-64s ok\n", msg);
}

int main(void) {
	trace_init();
	PlatGpu *g = plat_gpu_create();
	if (!g) { printf("test_gpu_resident: SKIP (no D3D11)\n"); return 0; }

	CompGpu *cg = compose_gpu_create(g);
	check(cg != NULL, "A3: compose_gpu_create succeeds");

	Session s = { 0 };
	session_init(&s, (Services){ 0 });
	session_new_document(&s, 512, 512, 0, "gpu-res");

	static const BlendMode modes[] = {
		BLEND_NORMAL, BLEND_MULTIPLY, BLEND_SCREEN, BLEND_OVERLAY,
		BLEND_SOFT_LIGHT, BLEND_DIFFERENCE, BLEND_HUE, BLEND_COLOR
	};
	for (int i = 0; i < 8; i++) {
		cmd_run(&s, "layer.new");
		Layer *l = doc_layer_mut(s.doc, s.doc->active);
		float col[4] = { 0.1f + 0.1f * i, 0.8f - 0.08f * i, 0.3f + 0.07f * i, 0.75f };
		surface_fill_rect(&l->pixels, rect_make(32 + i * 16, 32 + i * 12, 440, 440), col);
		layer_set_blend(&s, s.doc->active, modes[i]);
		layer_set_opacity(&s, s.doc->active, 0.7f, true);
		if (i == 2 || i == 5) {
			layer_add_mask(&s, false);
			float mhalf[1] = { 0.5f };
			surface_fill_rect(&doc_layer_mut(s.doc, s.doc->active)->mask, rect_make(100, 100, 350, 350), mhalf);
		}
		if (i == 4) cmd_run(&s, "layer.clippingMask");
	}
	cmd_run(&s, "layer.adjustment.brightnessContrast");
	doc_layer_mut(s.doc, s.doc->active)->adjust.brightness = 20.0f;
	doc_layer_mut(s.doc, s.doc->active)->adjust.contrast = 15.0f;
	doc_layer_mut(s.doc, s.doc->active)->gen++;

	int prefix = -1;
	GpuRoute rt = compose_gpu_choose_route(s.doc, plat_gpu_vram_bytes(g), &prefix);
	check(rt == GPU_ROUTE_FULL && prefix == 0, "A3: route chooses GPU_ROUTE_FULL when census <= 70% VRAM");
	GpuRoute rt_small = compose_gpu_choose_route(s.doc, 1024ULL * 1024ULL, &prefix);
	check(rt_small == GPU_ROUTE_PARTIAL && prefix > 0, "A3: route chooses GPU_ROUTE_PARTIAL when census > 70% VRAM");

	uint32_t tiles[4] = { 0, 1, 2, 3 };
	bool synced = compose_gpu_sync(cg, s.doc, tiles, 4);
	check(synced, "A3: compose_gpu_sync uploads and composes all 4 tiles");

	uint8_t *gpu_out = (uint8_t *)pc_alloc(512u * 512u * 4u, MEM_SCRATCH);
	bool read_ok = compose_gpu_read_rect(cg, s.doc, rect_make(0, 0, 512, 512), gpu_out, 512);
	check(read_ok, "A3: compose_gpu_read_rect reads back 512x512");

	float *ref_f = (float *)pc_alloc(512u * 512u * 4u * sizeof(float), MEM_SCRATCH);
	compose_ref_region(s.doc, rect_make(0, 0, 512, 512), 0, ref_f);
	int max_diff = 0, first_x = -1, first_y = -1;
	uint8_t first_ref[4] = { 0 }, first_gpu[4] = { 0 };
	for (int i = 0; i < 512 * 512; i++) {
		float a = fclamp(ref_f[i * 4 + 3], 0.0f, 1.0f);
		for (int ch = 0; ch < 3; ch++) {
			int ref_q = iclamp((int)(fclamp(ref_f[i * 4 + ch], 0.0f, 1.0f) * 255.0f + 0.5f), 0, 255);
			int gpu_q = gpu_out[i * 4 + ch];
			int d = abs(ref_q - gpu_q);
			if (d > max_diff) {
				max_diff = d;
				first_x = i % 512; first_y = i / 512;
				first_ref[0] = (uint8_t)iclamp((int)(ref_f[i * 4 + 0] * 255.0f + 0.5f), 0, 255);
				first_ref[1] = (uint8_t)iclamp((int)(ref_f[i * 4 + 1] * 255.0f + 0.5f), 0, 255);
				first_ref[2] = (uint8_t)iclamp((int)(ref_f[i * 4 + 2] * 255.0f + 0.5f), 0, 255);
				first_ref[3] = (uint8_t)iclamp((int)(a * 255.0f + 0.5f), 0, 255);
				memcpy(first_gpu, gpu_out + i * 4, 4);
			}
		}
		int ref_a = iclamp((int)(a * 255.0f + 0.5f), 0, 255);
		int d = abs(ref_a - (int)gpu_out[i * 4 + 3]);
		if (d > max_diff) max_diff = d;
	}
	printf("  A3 differential max channel diff vs compose_ref_region = %d / 255 (at %d,%d ref=%u,%u,%u,%u gpu=%u,%u,%u,%u)\n",
		max_diff, first_x, first_y, first_ref[0], first_ref[1], first_ref[2], first_ref[3],
		first_gpu[0], first_gpu[1], first_gpu[2], first_gpu[3]);
	check(max_diff <= 2, "A3: GPU resident composite matches compose_ref_region within 2/255");

	pc_free(ref_f);
	pc_free(gpu_out);
	session_close_document(&s);
	compose_gpu_destroy(cg);
	plat_gpu_destroy(g);
	printf("test_gpu_resident: %s\n", g_fail ? "FAILED" : "OK");
	return g_fail ? 1 : 0;
}
