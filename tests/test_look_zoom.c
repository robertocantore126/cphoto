/* Zoomed out one view tile holds many canvas tiles. A change that draws only some of them again must leave the picture that
 * drawing all of them gives: a Photo Look was put a second and third time over the ones that were not drawn, and tiles
 * taken from a kept picture of the layers were softer than their neighbours. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "compose.h"
#include "engine_fx_later.h"
#include "plat.h"
#include "psd_fx.h"
#include "raster_defer.h"
#include "trace/trace.h"
#include <stdio.h>
#include <stdlib.h>
#include <math.h>

enum { W = 2300, H = 1900, VW = 1000, VH = 800 };
static Session s;
static PlatGpu *G;
static PlatGpuViewParams V;
static int g_fail;

static uint32_t g_rnd = 77;
static float rf(void) { g_rnd ^= g_rnd << 13; g_rnd ^= g_rnd >> 17; g_rnd ^= g_rnd << 5; return (float)(g_rnd & 1023) / 1023.0f; }

static void noise(Surface *sf, Rect r, float a) {
	size_t n = (size_t)rect_w(r) * (size_t)rect_h(r);
	float *p = malloc(n * 16);
	for (size_t i = 0; i < n; i++) { p[i * 4] = rf(); p[i * 4 + 1] = 0.5f * rf() + 0.2f; p[i * 4 + 2] = rf(); p[i * 4 + 3] = a; }
	surface_write_rgba_region(sf, r, p);
	free(p);
}

static void document(bool look) {
	Document *d = doc_new(W, H, MODE_RGB, SAMPLE_U8, (float[4]){ 1, 1, 1, 1 }, "zoom");
	noise(&doc_layer_mut(d, 0)->pixels, rect_make(0, 0, W, H), 1);
	for (int i = 0; i < 24; i++) {
		Layer l;
		layer_init(&l, d, "layer");
		Rect r = rect_xywh((int)(rf() * 1500), (int)(rf() * 1200), 620, 560);
		noise(&l.pixels, r, 0.6f);
		if (i % 3 == 0) { l.ox = 37; l.oy = 21; }
		if (i % 5 == 0) l.blend = BLEND_MULTIPLY;
		if (i % 4 == 1) {
			l.has_mask = l.mask_enabled = true;
			surface_init(&l.mask, pf_make(MODE_GRAYSCALE, SAMPLE_U8, false), (float[MAX_CHANNELS]){ 1 });
			noise(&l.mask, rect_xywh(r.x0 + 50, r.y0 + 50, 300, 300), 1);
		}
		doc_insert_layer(d, d->nlayers, &l);
	}
	session_set_document(&s, d, "Open");
	if (look) {
		layer_select(&s, d->nlayers - 1);
		layer_new_adjustment(&s, ADJ_PHOTO_LOOK);
		Adjust a = adjust_default(ADJ_PHOTO_LOOK);
		adj_look_init_defaults(&a);
		a.look_sharp_amt = 120.0f; a.look_sharp_rad = 3.0f; a.look_grain_amount = 60.0f; a.look_vig_amount = -50.0f;
		layer_adjust_set(&s, s.doc->active, &a, true);
	}
}

static void zoom(double inv) {
	V = (PlatGpuViewParams){ .dst_w = VW, .dst_h = VH, .doc_w = W, .doc_h = H, .inv_zoom = inv, .bg_argb = 0xFF202020u, .checker_sz = 8 };
	s.cache.view_rect = rect_make(0, 0, (int)(VW * inv) + 1, (int)(VH * inv) + 1);
	s.cache.preview_level = iclamp((int)floor(log2(inv)), 0, s.cache.levels - 1);
	s.cache.progressive = true;
}

static float *picture(void) { /* when nothing is left to do */
	int calm = 0;
	static int64_t refined;
	for (int n = 0; n < 3000 && calm < 8; n++) {
		bool b = session_fx_later_poll(&s);
		if (!defer_fill_busy() && refined != tile_mini_refined()) { refined = tile_mini_refined(); cache_invalidate_all(&s.cache); b = true; } /* app_rough_view_poll */
		compose_gpu_view_budget(8);
		compose_gpu_view_frame(G, &s.cache, s.doc, &V);
		calm = b || compose_gpu_view_behind() || compose_gpu_view_pending(&s.cache) || session_fx_later_pending() || defer_fill_busy() ? 0 : calm + 1;
		plat_sleep(2);
	}
	float *p = malloc((size_t)VW * VH * 16);
	if (calm < 8 || !plat_gpu_read_view_rgba(G, VW, VH, p)) { printf("  FAIL no picture\n"); g_fail++; }
	return p;
}

static void same(const float *a, const float *b, const char *what, bool look, double inv) {
	long off = 0;
	for (size_t i = 0; i < (size_t)VW * VH; i++) for (int c = 0; c < 3; c++) if (fabsf(a[i * 4 + c] - b[i * 4 + c]) > 0.02f) { off++; break; }
	bool ok = off == 0;
	if (!ok) g_fail++;
	printf("  1/%.0f %-10s %-34s %s", inv, look ? "with look" : "no look", what, ok ? "ok\n" : "FAIL");
	if (!ok) {
		int x0 = VW, y0 = VH, x1 = 0, y1 = 0;
		for (int y = 0; y < VH; y++) for (int x = 0; x < VW; x++) for (int c = 0; c < 3; c++)
			if (fabsf(a[((size_t)y * VW + x) * 4 + c] - b[((size_t)y * VW + x) * 4 + c]) > 0.02f) { x0 = imin(x0, x); y0 = imin(y0, y); x1 = imax(x1, x); y1 = imax(y1, y); }
		printf(" (%ld pixels, from %d,%d to %d,%d)\n", off, x0, y0, x1, y1);
	}
}

int main(void) {
	trace_init(); par_init();
	Services sv = { 0 };
	session_init(&s, sv);
	s.sv.polls = true;
	G = plat_gpu_create();
	if (!G) { printf("test_look_zoom: no graphics card, skipped\n"); return 0; }
	compose_set_mip_gpu(G);
	for (int k = 0; k < 2; k++) {
		document(k == 1);
		for (double inv = 1; inv <= 4; inv *= 2) {
			zoom(inv);
			cache_invalidate(&s.cache, doc_bounds(s.doc));
			float *whole = picture();
			for (int i = 0; i < 6; i++) { cache_invalidate(&s.cache, rect_xywh(200 + i * 190, 300 + i * 110, 200, 160)); free(picture()); }
			float *part = picture();
			same(whole, part, "parts drawn again", k, inv);
			free(part);
			layer_select(&s, 9);
			double sr[4] = { 0, 0, 900, 700 }, q[4][2] = { { 60, 40 }, { 860, 70 }, { 840, 690 }, { 80, 660 } };
			for (int i = 0; i < 3; i++) { engine_transform_apply_quad(&s, sr, q, INTERP_BICUBIC, "T"); free(picture()); }
			part = picture();
			cache_invalidate(&s.cache, doc_bounds(s.doc));
			float *fresh = picture();
			same(fresh, part, "after three transforms", k, inv);
			free(part); free(fresh);
			for (int i = 0; i < 3; i++) { history_undo(&s); free(picture()); }
			part = picture();
			same(whole, part, "after undoing them", k, inv);
			free(part); free(whole);
		}
	}
	printf("test_look_zoom: %s\n", g_fail ? "FAIL" : "ok");
	return g_fail != 0;
}
