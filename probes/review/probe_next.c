/* Review probe for programme/next: (1) A3 GPU resident compositor vs compose_ref_region on what the
 * test does not cover (groups, effects, 3D-LUT and luminance adjustments); (2) A5 per-tile content
 * rect after a copy-on-write partial write (the undo history holds the tile). */
#include "compose.h"
#include "../../tests/compose_ref.h"
#include "engine.h"
#include "plat.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define W 512
#define H 512

static void quant_ref(const float *f, uint8_t *q) {
	for (int i = 0; i < W * H; i++) {
		float a = fclamp(f[i * 4 + 3], 0.0f, 1.0f);
		for (int c = 0; c < 3; c++) q[i * 4 + c] = (uint8_t)iclamp((int)(fclamp(f[i * 4 + c], 0.0f, 1.0f) * 255.0f + 0.5f), 0, 255);
		q[i * 4 + 3] = (uint8_t)iclamp((int)(a * 255.0f + 0.5f), 0, 255);
	}
}

static void diff_report(const char *name, const uint8_t *a, const uint8_t *b) {
	int maxd = 0; long over = 0;
	for (int i = 0; i < W * H; i++) {
		int m = 0;
		for (int c = 0; c < 4; c++) { int d = abs((int)a[i * 4 + c] - (int)b[i * 4 + c]); if (d > m) m = d; }
		if (m > maxd) maxd = m;
		if (m > 2) over++;
	}
	printf("%-44s max %3d/255, %7ld of %d px over 2/255  %s\n", name, maxd, over, W * H, over ? "WRONG" : "ok");
}

static void base_doc(Session *s) {
	session_init(s, (Services){ 0 });
	session_new_document(s, W, H, 0, "probe");
	for (int i = 0; i < 3; i++) {
		cmd_run(s, "layer.new");
		Layer *l = doc_layer_mut(s->doc, s->doc->active);
		float col[4] = { 0.2f + 0.25f * i, 0.7f - 0.2f * i, 0.3f + 0.1f * i, 1.0f };
		surface_fill_rect(&l->pixels, rect_make(60 + i * 70, 60 + i * 50, 300 + i * 50, 300 + i * 40), col);
	}
}

static void gpu_vs_ref(PlatGpu *g, const char *name, Session *s) {
	CompGpu *cg = compose_gpu_create(g);
	uint32_t tiles[4] = { 0, 1, 2, 3 };
	bool ok = compose_gpu_sync(cg, s->doc, tiles, 4);
	uint8_t *gq = calloc((size_t)W * H, 4), *rq = calloc((size_t)W * H, 4);
	float *rf = malloc((size_t)W * H * 4 * sizeof(float));
	if (ok) ok = compose_gpu_read_rect(cg, s->doc, rect_make(0, 0, W, H), gq, W);
	compose_ref_region(s->doc, rect_make(0, 0, W, H), 0, rf);
	quant_ref(rf, rq);
	if (!ok) printf("%-44s GPU sync/read failed\n", name);
	else diff_report(name, gq, rq);
	free(gq); free(rq); free(rf);
	compose_gpu_destroy(cg);
}

static int find_kind(const Document *d, LayerKind k) {
	for (int i = 0; i < d->nlayers; i++) if (d->layers[i]->kind == k) return i;
	return -1;
}

int main(void) {
	trace_init();
	PlatGpu *g = plat_gpu_create();
	if (!g) { printf("no D3D11\n"); return 0; }
	Session s;

	base_doc(&s);
	gpu_vs_ref(g, "A3 control: 3 normal raster layers", &s);
	session_close_document(&s);

	base_doc(&s);
	cmd_run(&s, "layer.groupLayers");
	int gi = find_kind(s.doc, LAYER_GROUP);
	if (gi >= 0) { layer_set_blend(&s, gi, BLEND_MULTIPLY); layer_set_opacity(&s, gi, 0.4f, true); }
	gpu_vs_ref(g, "A3 group: Multiply, opacity 40%", &s);
	session_close_document(&s);

	base_doc(&s);
	{
		Fx fx; memset(&fx, 0, sizeof fx);
		fx_ensure_kind(&fx, FX_DROP_SHADOW);
		layer_fx_set(&s, s.doc->active, &fx, true);
	}
	gpu_vs_ref(g, "A3 effects: drop shadow on top layer", &s);
	session_close_document(&s);

	base_doc(&s);
	cmd_run(&s, "layer.adjustment.hueSaturation");
	{ Layer *l = doc_layer_mut(s.doc, s.doc->active); l->adjust.hue = 40.0f; l->adjust.saturation = 30.0f; l->gen++; }
	gpu_vs_ref(g, "A3 Hue/Saturation +40/+30 (3D LUT)", &s);
	session_close_document(&s);

	base_doc(&s);
	cmd_run(&s, "layer.adjustment.threshold");
	{ Layer *l = doc_layer_mut(s.doc, s.doc->active); l->adjust.threshold = 128.0f / 255.0f; l->gen++; }
	gpu_vs_ref(g, "A3 Threshold 128 (luminance, sent as 1D)", &s);
	session_close_document(&s);

	/* A5: fill most of tile (0,0), keep a clone (what history does), then write a small rect in the
	 * same tile: the copy-on-write tile starts with no content rect and gets only the small one. */
	base_doc(&s);
	{
		cmd_run(&s, "layer.new");
		Layer *l = doc_layer_mut(s.doc, s.doc->active);
		float red[4] = { 0.9f, 0.1f, 0.1f, 1.0f }, blue[4] = { 0.1f, 0.1f, 0.9f, 1.0f };
		surface_fill_rect(&l->pixels, rect_make(10, 10, 200, 200), red);
		Surface keep; surface_clone(&keep, &l->pixels);
		surface_fill_rect(&l->pixels, rect_make(220, 220, 240, 240), blue);
		float *a = malloc((size_t)W * H * 4 * sizeof(float)), *b = malloc((size_t)W * H * 4 * sizeof(float));
		uint8_t *qa = malloc((size_t)W * H * 4), *qb = malloc((size_t)W * H * 4);
		compose_region(s.doc, rect_make(0, 0, W, H), a);
		compose_ref_region(s.doc, rect_make(0, 0, W, H), 0, b);
		quant_ref(a, qa); quant_ref(b, qb);
		diff_report("A5 app compose after CoW partial write", qa, qb);
		gpu_vs_ref(g, "A3 same doc on the GPU route", &s);
		surface_free(&keep);
		free(a); free(b); free(qa); free(qb);
	}
	session_close_document(&s);
	plat_gpu_destroy(g);
	return 0;
}
