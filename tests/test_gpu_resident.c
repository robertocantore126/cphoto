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

static int diff_gpu_vs_ref(CompGpu *cg, const Document *d, int max_allow, const char *label) {
	int tw = (d->w + TILE_SIZE - 1) / TILE_SIZE, th = (d->h + TILE_SIZE - 1) / TILE_SIZE;
	int nt = tw * th;
	uint32_t *tiles = (uint32_t *)pc_alloc((size_t)nt * sizeof(uint32_t), MEM_SCRATCH);
	for (int i = 0; i < nt; i++) tiles[i] = (uint32_t)i;
	bool synced = compose_gpu_sync(cg, d, tiles, nt);
	pc_free(tiles);
	if (!synced) { check(false, label); return 255; }

	size_t np = (size_t)d->w * (size_t)d->h;
	uint8_t *gpu_out = (uint8_t *)pc_alloc(np * 4u, MEM_SCRATCH);
	bool read_ok = compose_gpu_read_rect(cg, d, rect_make(0, 0, d->w, d->h), gpu_out, d->w);
	float *ref_f = (float *)pc_alloc(np * 4u * sizeof(float), MEM_SCRATCH);
	compose_ref_region(d, rect_make(0, 0, d->w, d->h), 0, ref_f);

	int max_diff = 0;
	for (size_t i = 0; i < np; i++) {
		for (int ch = 0; ch < 4; ch++) {
			int ref_q = iclamp((int)(fclamp(ref_f[i * 4 + ch], 0.0f, 1.0f) * 255.0f + 0.5f), 0, 255);
			int dch = abs(ref_q - (int)gpu_out[i * 4 + ch]);
			if (dch > max_diff) max_diff = dch;
		}
	}
	printf("  %-50s max=%d/255\n", label, max_diff);
	check(read_ok && max_diff <= max_allow, label);
	pc_free(ref_f);
	pc_free(gpu_out);
	return max_diff;
}

static void make_base(Session *s) {
	session_init(s, (Services){ 0 });
	session_new_document(s, 512, 512, 0, "gpu-res");
	for (int i = 0; i < 3; i++) {
		cmd_run(s, "layer.new");
		Layer *l = doc_layer_mut(s->doc, s->doc->active);
		float col[4] = { 0.2f + 0.25f * i, 0.7f - 0.2f * i, 0.3f + 0.1f * i, 1.0f };
		surface_fill_rect(&l->pixels, rect_make(60 + i * 70, 60 + i * 50, 300 + i * 50, 300 + i * 40), col);
	}
}

/* ---- random stacks: nested groups, masks, clipping, every adjustment and effect kind, fills ---- */
#define RW 768
#define RH 512
static uint32_t g_r;
static double rnd(void) { g_r ^= g_r << 13; g_r ^= g_r >> 17; g_r ^= g_r << 5; return (g_r & 0xFFFFFF) / 16777216.0; }
static int rint_(int n) { return (int)(rnd() * n) % n; }
static const BlendMode RBL[] = { BLEND_NORMAL, BLEND_MULTIPLY, BLEND_SCREEN, BLEND_OVERLAY, BLEND_SOFT_LIGHT,
	BLEND_DIFFERENCE, BLEND_HUE, BLEND_COLOR, BLEND_LINEAR_DODGE, BLEND_DARKEN };
static const char *RADJ[] = { "brightnessContrast", "hueSaturation", "threshold", "posterize", "invert",
	"photoFilter", "blackWhite", "gradientMap", "desaturate", "levels", "curves", "exposure" };

typedef struct { bool lut3d, step; } StackKinds;

static StackKinds build_random(Session *s, uint32_t seed) {
	StackKinds k = { false, false };
	g_r = seed * 2654435761u + 1;
	session_init(s, (Services){ 0 });
	session_new_document(s, RW, RH, 0, "fuzz");
	int n = 6 + rint_(9);
	for (int i = 0; i < n; i++) {
		int what = rint_(10);
		if (what < 6) {
			cmd_run(s, "layer.new");
			Layer *l = doc_layer_mut(s->doc, s->doc->active);
			float col[4] = { (float)rnd(), (float)rnd(), (float)rnd(), 0.4f + 0.6f * (float)rnd() };
			int x0 = rint_(RW - 100), y0 = rint_(RH - 100);
			surface_fill_rect(&l->pixels, rect_make(x0, y0, x0 + 60 + rint_(RW - x0 - 60), y0 + 60 + rint_(RH - y0 - 60)), col);
			layer_set_blend(s, s->doc->active, RBL[rint_(10)]);
			layer_set_opacity(s, s->doc->active, 0.3f + 0.7f * (float)rnd(), true);
			if (rnd() < 0.3) {
				layer_add_mask(s, false);
				float mv[1] = { (float)rnd() };
				surface_fill_rect(&doc_layer_mut(s->doc, s->doc->active)->mask, rect_make(rint_(RW / 2), rint_(RH / 2), RW, RH), mv);
			}
			if (rnd() < 0.35) {
				Fx fx; memset(&fx, 0, sizeof fx);
				fx_ensure_kind(&fx, (FxKind)rint_(FX_KIND_COUNT));
				layer_fx_set(s, s->doc->active, &fx, true);
			}
			if (i > 1 && rnd() < 0.2) cmd_run(s, "layer.clippingMask");
		} else if (what < 8) {
			int a = rint_(12);
			char id[64]; snprintf(id, sizeof id, "layer.adjustment.%s", RADJ[a]);
			cmd_run(s, id);
			Layer *l = doc_layer_mut(s->doc, s->doc->active);
			l->adjust.hue = 30.0f; l->adjust.saturation = 25.0f; l->adjust.brightness = 15.0f; l->adjust.contrast = 10.0f;
			l->gen++;
			if (a == 2 || a == 3) k.step = true;
			if (a == 1 || a == 5 || a == 6 || a == 7 || a == 8) k.lut3d = true;
		} else if (what < 9) {
			cmd_run(s, "layer.groupLayers");
			for (int j = s->doc->nlayers - 1; j >= 0; j--) if (s->doc->layers[j]->kind == LAYER_GROUP) {
				layer_set_blend(s, j, rnd() < 0.5 ? BLEND_PASS_THROUGH : RBL[rint_(10)]);
				layer_set_opacity(s, j, 0.4f + 0.6f * (float)rnd(), true);
				break;
			}
		} else {
			cmd_run(s, rnd() < 0.5 ? "layer.newFillLayer.solidColor" : "layer.newFillLayer.gradient");
		}
	}
	return k;
}

/* GPU (full route, or partial when vram is set) vs compose_ref_region: max channel difference and
 * the number of pixels more than 2/255 away; -1 when the GPU could not compose. */
static int gpu_ref_diff(PlatGpu *g, const Document *d, uint64_t vram, GpuRoute want, long *over) {
	CompGpu *cg = compose_gpu_create(g);
	if (vram) compose_gpu_set_vram_for_test(cg, vram);
	int nt = ((d->w + 255) / 256) * ((d->h + 255) / 256);
	uint32_t tiles[64];
	for (int i = 0; i < nt; i++) tiles[i] = (uint32_t)i;
	size_t np = (size_t)d->w * d->h;
	uint8_t *gq = (uint8_t *)pc_alloc(np * 4u, MEM_SCRATCH);
	float *rf = (float *)pc_alloc(np * 4u * sizeof(float), MEM_SCRATCH);
	bool ok = compose_gpu_sync(cg, d, tiles, nt) && compose_gpu_route(cg) == want &&
		compose_gpu_read_rect(cg, d, rect_make(0, 0, d->w, d->h), gq, d->w);
	compose_ref_region(d, rect_make(0, 0, d->w, d->h), 0, rf);
	int maxd = 0; *over = 0;
	for (size_t i = 0; ok && i < np; i++) {
		int m = 0;
		for (int c = 0; c < 4; c++) {
			int r = iclamp((int)(fclamp(rf[i * 4 + c], 0.0f, 1.0f) * 255.0f + 0.5f), 0, 255);
			int dd = abs(r - (int)gq[i * 4 + c]); if (dd > m) m = dd;
		}
		if (m > maxd) maxd = m;
		if (m > 2) (*over)++;
	}
	pc_free(rf); pc_free(gq);
	compose_gpu_destroy(cg);
	return ok ? maxd : -1;
}

/* Tolerances: 2/255 everywhere; 6/255 where a 3D-LUT adjustment (33^3, trilinear) is in the stack;
 * Posterize / Threshold turn those small differences into whole steps, so there at most 1 % of the
 * pixels may differ by more than 2/255. */
static void random_stacks(PlatGpu *g, int nseeds) {
	int bad_full = 0, bad_part = 0;
	for (int sd = 1; sd <= nseeds; sd++) {
		Session s;
		StackKinds k = build_random(&s, (uint32_t)sd);
		long of = 0, op = 0, budget = (long)RW * RH / 100;
		int mf = gpu_ref_diff(g, s.doc, 0, GPU_ROUTE_FULL, &of);
		int mp = gpu_ref_diff(g, s.doc, (uint64_t)compose_gpu_census(s.doc, NULL), GPU_ROUTE_PARTIAL, &op);
		int lim = k.lut3d ? 6 : 2;
		bool okf = mf >= 0 && (k.step ? of <= budget : mf <= lim);
		bool okp = mp >= 0 && (k.step ? op <= budget : mp <= lim);
		if (!okf || !okp)
			printf("  seed %3d (3d %d step %d): full max %d over %ld | partial max %d over %ld\n", sd, k.lut3d, k.step, mf, of, mp, op);
		bad_full += !okf; bad_part += !okp;
		session_close_document(&s);
	}
	char msg[128];
	snprintf(msg, sizeof msg, "A3: %d random stacks match the reference on the full route", nseeds);
	check(bad_full == 0, msg);
	snprintf(msg, sizeof msg, "A3: %d random stacks match the reference on the partial route", nseeds);
	check(bad_part == 0, msg);
}

/* More adjustment layers than the old 64 LUT slots, all over one tile: every one keeps its own table. */
static void many_adjustments(PlatGpu *g) {
	Session s;
	make_base(&s);
	static const char *kinds[] = { "hueSaturation", "brightnessContrast", "photoFilter", "curves" };
	for (int i = 0; i < 100; i++) {
		char id[64]; snprintf(id, sizeof id, "layer.adjustment.%s", kinds[i & 3]);
		cmd_run(&s, id);
		Layer *l = doc_layer_mut(s.doc, s.doc->active);
		l->adjust.hue = (float)((i * 37) % 360 - 180) * 0.05f; l->adjust.brightness = (float)(i % 7 - 3);
		l->opacity = 0.2f; l->gen++;
	}
	long over = 0;
	int m = gpu_ref_diff(g, s.doc, 0, GPU_ROUTE_FULL, &over);
	printf("  100 adjustment layers over one tile: max %d/255, %ld px over 2/255\n", m, over);
	check(m >= 0 && m <= 6, "A3: 100 adjustment layers keep their own LUTs (<= 6/255)");
	session_close_document(&s);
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
	diff_gpu_vs_ref(cg, s.doc, 1, "A3: 8 blends + masks + clip + B/C <= 1/255");
	session_close_document(&s);

	make_base(&s);
	cmd_run(&s, "layer.groupLayers");
	for (int i = 0; i < s.doc->nlayers; i++) {
		if (s.doc->layers[i]->kind == LAYER_GROUP) {
			layer_set_blend(&s, i, BLEND_MULTIPLY);
			layer_set_opacity(&s, i, 0.4f, true);
		}
	}
	diff_gpu_vs_ref(cg, s.doc, 1, "A3: group Multiply 40% <= 1/255");
	session_close_document(&s);

	make_base(&s);
	{ Fx fx; memset(&fx, 0, sizeof fx); fx_ensure_kind(&fx, FX_DROP_SHADOW); layer_fx_set(&s, s.doc->active, &fx, true); }
	diff_gpu_vs_ref(cg, s.doc, 1, "A3: drop shadow effect <= 1/255");
	session_close_document(&s);

	make_base(&s);
	cmd_run(&s, "layer.adjustment.hueSaturation");
	{ Layer *l = doc_layer_mut(s.doc, s.doc->active); l->adjust.hue = 40.0f; l->adjust.saturation = 30.0f; l->gen++; }
	diff_gpu_vs_ref(cg, s.doc, 1, "A3: Hue/Saturation +40/+30 (33^3 LUT) <= 1/255");
	session_close_document(&s);

	make_base(&s);
	cmd_run(&s, "layer.adjustment.threshold");
	{ Layer *l = doc_layer_mut(s.doc, s.doc->active); l->adjust.threshold = 128.0f / 255.0f; l->gen++; }
	diff_gpu_vs_ref(cg, s.doc, 1, "A3: Threshold 128 (luminance) <= 1/255");
	session_close_document(&s);

	compose_gpu_destroy(cg);
	many_adjustments(g);
	random_stacks(g, 150);
	plat_gpu_destroy(g);
	printf("test_gpu_resident: %s\n", g_fail ? "FAILED" : "OK");
	return g_fail ? 1 : 0;
}
