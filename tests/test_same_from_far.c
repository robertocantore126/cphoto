/* Gate: a layer looks the same zoomed out whether the processor or the graphics card draws it. Which of the two does
 * changes with what is edited, so where they differ single tiles change their look under the brush. Every kind of layer
 * (pixels, moved ones, masks, effects inside and out, fills, Dissolve, groups) at 1/2, 1/4 and 1/8. */
#define PC_MEM_TAG MEM_MISC
#include "compose_gpu_int.h"
#include "doc.h"
#include "engine.h"
#include "job.h"
#include "plat.h"
#include "psd_fx.h"
#include "trace/trace.h"
#include <stdio.h>
#include <stdlib.h>

enum { W = 2048, H = 1536, VW = 1024, VH = 768 };
static PlatGpu *g_gpu;
static Session g_s;
static uint32_t g_seed = 11;
static int rnd(int n) { g_seed = g_seed * 1664525u + 1013904223u; return (int)((g_seed >> 8) % (uint32_t)n); }

/* Lines one pixel wide, soft edges: what picking pixels and averaging them make differ. */
static void paint(Surface *s, Rect r) {
	for (int ty = r.y0 >> 8; ty <= (r.y1 - 1) >> 8; ty++) for (int tx = r.x0 >> 8; tx <= (r.x1 - 1) >> 8; tx++) {
		uint8_t *p = tile_pin_mut(surface_tile_mut(s, tx, ty));
		for (int y = 0; y < 256; y++) for (int x = 0; x < 256; x++, p += 4) {
			int X = tx * 256 + x, Y = ty * 256 + y;
			if (X < r.x0 || X >= r.x1 || Y < r.y0 || Y >= r.y1) continue;
			bool line = (X + Y) % 7 == 0 || X % 11 == 3;
			p[0] = line ? 20 : (uint8_t)(200 + (X & 31)); p[1] = (uint8_t)(X ^ Y); p[2] = line ? 230 : 60; p[3] = (Y % 13 == 5) ? 0 : (uint8_t)(X % 5 ? 255 : 90);
		}
		tile_unpin_mut(surface_tile_get(s, tx, ty));
	}
}

enum { PIXELS, MOVED, MASKED, MASKED_MOVED, SHADOW, OVERLAY, OVERLAY_MOVED, GRADIENT_FILL, PATTERN_FILL, DISSOLVE, HALF, IN_GROUP, KINDS };
static const char *NAME[KINDS] = { "pixels", "moved", "masked", "masked, moved", "shadow", "overlay", "overlay, moved", "gradient fill", "pattern fill", "dissolve", "half fill", "in a group" };

static void build(int kind) {
	Document *d = doc_new(W, H, MODE_RGB, SAMPLE_U8, (float[4]){ 1, 1, 1, 1 }, "far");
	uint64_t gid = kind == IN_GROUP ? next_id() : 0;
	for (int i = 0; i < 6; i++) {
		Layer l; layer_init(&l, d, "l");
		l.parent_id = gid;
		int x = rnd(W - 900), y = rnd(H - 700); Rect r = rect_make(x, y, x + 300 + rnd(600), y + 300 + rnd(400));
		if (kind == GRADIENT_FILL || kind == PATTERN_FILL) {
			l.kind = LAYER_FILL; l.fill_kind = kind == PATTERN_FILL ? FILL_PATTERN : FILL_GRADIENT;
			l.fill_pat_kind = i % 4;
			if (i) l.opacity = 0.4f;
		} else paint(&l.pixels, r);
		if (kind == MASKED || kind == MASKED_MOVED || kind == PATTERN_FILL) {
			l.has_mask = l.mask_enabled = true;
			surface_init(&l.mask, pf_make(MODE_GRAYSCALE, SAMPLE_U8, false), (float[MAX_CHANNELS]){ 0 });
			surface_fill_rect(&l.mask, rect_make(r.x0 + 40, r.y0 + 24, r.x1 - 32, r.y1 - 56), (float[4]){ 0.8f });
		}
		if (kind == MOVED || kind == MASKED_MOVED || kind == OVERLAY_MOVED) { l.ox = 17 + i * 9; l.oy = -23 - i * 5; }
		if (kind == DISSOLVE) { l.blend = BLEND_DISSOLVE; l.opacity = 0.6f; }
		if (kind == HALF) { l.fill_opacity = 0.5f; l.blend = BLEND_MULTIPLY; }
		if (kind == SHADOW || kind == OVERLAY || kind == OVERLAY_MOVED) {
			Fx fx = { 0 }; fx.on = true; fx.n = 1;
			fx.e[0] = fx_effect_default(kind == SHADOW ? FX_DROP_SHADOW : i & 1 ? FX_GRADIENT_OVERLAY : FX_COLOR_OVERLAY);
			fx.e[0].enabled = true; if (kind != SHADOW) fx.e[0].opacity = 0.5f;
			layer_fx_assign(&l, &fx);
		}
		doc_insert_layer(d, d->nlayers, &l);
		if (l.fx) layer_rebuild_fx(d, doc_layer_mut(d, d->nlayers - 1));
	}
	if (gid) { Layer g; layer_init(&g, d, "g"); g.kind = LAYER_GROUP; g.id = gid; g.blend = BLEND_NORMAL; g.opacity = 0.7f; doc_insert_layer(d, d->nlayers, &g); }
	for (int i = 0; i < 20; i++) { Layer l; layer_init(&l, d, "top"); surface_fill_rect(&l.pixels, rect_make(W - 60, H - 60, W - 20, H - 20), (float[4]){ 0.5f, 0.5f, 0.5f, 1 }); doc_insert_layer(d, d->nlayers, &l); }
	session_set_document(&g_s, d, "Open");
}

static bool shot(uint64_t vram, int step, float *px, GpuRoute *route) {
	PlatGpuViewParams vp = { .dst_w = VW, .dst_h = VH, .inv_zoom = step, .doc_w = W, .doc_h = H, .mip_shift = step };
	CompGpu *cg = compose_gpu_view_cg();
	if (cg) { compose_gpu_set_vram_for_test(cg, vram); cache_invalidate_all(&g_s.cache); }
	uint64_t t0 = plat_ticks();
	for (int calm = 0; calm < 3;) {
		if ((double)(plat_ticks() - t0) > 20.0 * (double)plat_tick_freq() || !compose_gpu_view_frame(g_gpu, &g_s.cache, g_s.doc, &vp)) return false;
		calm = compose_gpu_view_behind() || compose_gpu_view_pending(&g_s.cache) ? 0 : calm + 1;
		plat_sleep(1);
	}
	if (cg) *route = cg->route;
	return plat_gpu_read_view_rgba(g_gpu, VW, VH, px);
}

int main(void) {
	par_init(); trace_init();
	g_gpu = plat_gpu_create();
	if (!g_gpu) { printf("test_same_from_far: no graphics card, skipped\n"); return 0; }
	compose_set_mip_gpu(g_gpu);
	session_init(&g_s, (Services){ 0 });
	float *a = malloc((size_t)VW * VH * 16), *b = malloc((size_t)VW * VH * 16);
	int bad = 0;
	for (int kind = 0; kind < KINDS; kind++) for (int step = 2; step <= 8; step *= 2) {
		GpuRoute ra = 0, rb = 0;
		build(kind);
		if (!shot(4ULL << 30, step, a, &ra) || !shot(4ULL << 30, step, a, &ra) || !shot(1, step, b, &rb)) { printf("  FAIL %s, 1/%d: no picture\n", NAME[kind], step); bad++; continue; }
		if (ra != GPU_ROUTE_FULL || rb == GPU_ROUTE_FULL) { printf("  FAIL %s, 1/%d: not drawn both ways (%d, %d)\n", NAME[kind], step, ra, rb); bad++; continue; }
		int worst = 0, off = 0;
		for (size_t i = 0; i < (size_t)VW * VH * 4; i++) { int v = (int)(fabsf(a[i] - b[i]) * 255.0f + 0.5f); worst = imax(worst, v); off += v > 6; }
		if (off > (kind == DISSOLVE ? 100 : 12)) { /* one step of opacity decides whether a pixel is there */
			printf("  FAIL %s, 1/%d: %d samples differ, by up to %d of 255\n", NAME[kind], step, off, worst); bad++; }
	}
	printf(bad ? "test_same_from_far: %d FAILED\n" : "test_same_from_far: ok, %d kinds of layer\n", bad ? bad : KINDS);
	return bad != 0;
}
