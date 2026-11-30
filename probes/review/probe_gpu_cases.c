/* Review probe: one feature at a time over 3 opaque raster layers, GPU resident vs reference. */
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

static void base(Session *s, bool alpha) {
	session_init(s, (Services){ 0 });
	session_new_document(s, W, H, 0, "case");
	for (int i = 0; i < 3; i++) {
		cmd_run(s, "layer.new");
		Layer *l = doc_layer_mut(s->doc, s->doc->active);
		float col[4] = { 0.2f + 0.25f * i, 0.7f - 0.2f * i, 0.3f + 0.1f * i, alpha ? 0.6f : 1.0f };
		surface_fill_rect(&l->pixels, rect_make(60 + i * 70, 60 + i * 50, 300 + i * 50, 300 + i * 40), col);
	}
}

static void run(PlatGpu *g, const char *name, Session *s) {
	CompGpu *cg = compose_gpu_create(g);
	uint32_t tiles[4] = { 0, 1, 2, 3 };
	bool ok = compose_gpu_sync(cg, s->doc, tiles, 4);
	uint8_t *gq = calloc((size_t)W * H, 4);
	float *rf = malloc((size_t)W * H * 4 * sizeof(float));
	if (ok) ok = compose_gpu_read_rect(cg, s->doc, rect_make(0, 0, W, H), gq, W);
	compose_ref_region(s->doc, rect_make(0, 0, W, H), 0, rf);
	int maxd = 0, over = 0;
	for (int i = 0; ok && i < W * H; i++) {
		int m = 0;
		for (int c = 0; c < 4; c++) {
			int r = iclamp((int)(fclamp(rf[i * 4 + c], 0.0f, 1.0f) * 255.0f + 0.5f), 0, 255);
			int d = abs(r - (int)gq[i * 4 + c]); if (d > m) m = d;
		}
		if (m > maxd) maxd = m;
		if (m > 2) over++;
	}
	printf("%-46s %s max %3d over %6d  %s\n", name, ok ? "" : "SYNC FAIL", maxd, over, (ok && !over) ? "ok" : "WRONG");
	free(gq); free(rf); compose_gpu_destroy(cg);
	session_close_document(s);
}

static int last_group(const Document *d) {
	for (int k = d->nlayers - 1; k >= 0; k--) if (d->layers[k]->kind == LAYER_GROUP) return k;
	return -1;
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	trace_init();
	PlatGpu *g = plat_gpu_create();
	if (!g) return 0;
	Session s;
	static const char *ADJ[] = { "brightnessContrast", "hueSaturation", "threshold", "posterize", "invert",
		"photoFilter", "blackWhite", "gradientMap", "desaturate", "levels", "curves", "exposure",
		"vibrance", "colorBalance", "channelMixer", "selectiveColor" };
	char name[96], id[96];
	for (int k = 0; k < 16; k++) {
		base(&s, false);
		snprintf(id, sizeof id, "layer.adjustment.%s", ADJ[k]);
		cmd_run(&s, id);
		Layer *l = doc_layer_mut(s.doc, s.doc->active);
		if (k == 11) { l->adjust.exposure = 0.8f; l->gen++; }
		snprintf(name, sizeof name, "adjustment %s (defaults)", ADJ[k]);
		run(g, name, &s);
	}
	for (int k = 0; k < FX_KIND_COUNT; k++) {
		base(&s, false);
		Fx fx; memset(&fx, 0, sizeof fx);
		fx_ensure_kind(&fx, (FxKind)k);
		layer_fx_set(&s, s.doc->active, &fx, true);
		snprintf(name, sizeof name, "effect kind %d on top layer", k);
		run(g, name, &s);
	}
	base(&s, true);
	run(g, "control: 3 semi-transparent layers", &s);
	base(&s, false); cmd_run(&s, "layer.newFillLayer.solidColor"); run(g, "solid color fill layer", &s);
	base(&s, false); cmd_run(&s, "layer.newFillLayer.gradient"); run(g, "gradient fill layer", &s);
	base(&s, false); cmd_run(&s, "layer.newFillLayer.pattern"); run(g, "pattern fill layer", &s);
	base(&s, false); cmd_run(&s, "layer.groupLayers"); layer_set_blend(&s, last_group(s.doc), BLEND_PASS_THROUGH);
	run(g, "pass-through group, one layer", &s);
	base(&s, false); cmd_run(&s, "layer.groupLayers"); cmd_run(&s, "layer.adjustment.invert");
	run(g, "group then invert adjustment above", &s);
	base(&s, false); cmd_run(&s, "layer.adjustment.invert"); cmd_run(&s, "layer.groupLayers");
	{ int gi = last_group(s.doc); if (gi >= 0) layer_set_blend(&s, gi, BLEND_PASS_THROUGH); }
	run(g, "invert inside pass-through group", &s);
	base(&s, false); cmd_run(&s, "layer.adjustment.invert"); cmd_run(&s, "layer.groupLayers");
	{ int gi = last_group(s.doc); if (gi >= 0) layer_set_blend(&s, gi, BLEND_NORMAL); }
	run(g, "invert inside isolated (Normal) group", &s);
	base(&s, false); cmd_run(&s, "layer.adjustment.invert"); cmd_run(&s, "layer.clippingMask");
	run(g, "invert clipped to the layer below", &s);
	base(&s, false); { Layer *l = doc_layer_mut(s.doc, s.doc->active); l->fill_opacity = 0.3f; l->gen++; }
	{ Fx fx; memset(&fx, 0, sizeof fx); fx_ensure_kind(&fx, FX_STROKE); layer_fx_set(&s, s.doc->active, &fx, true); }
	run(g, "fill 30% + stroke", &s);
	for (int k = 0; k < 16; k++) {
		base(&s, false);
		snprintf(id, sizeof id, "layer.adjustment.%s", ADJ[k]);
		cmd_run(&s, id);
		Layer *l = doc_layer_mut(s.doc, s.doc->active);
		l->adjust.hue = 30.0f; l->adjust.saturation = 25.0f; l->adjust.brightness = 15.0f; l->adjust.contrast = 10.0f;
		l->gen++;
		snprintf(name, sizeof name, "adjustment %s (fuzz params)", ADJ[k]);
		run(g, name, &s);
	}
	{
		session_init(&s, (Services){ 0 }); session_new_document(&s, W, H, 0, "case");
		cmd_run(&s, "layer.adjustment.exposure");
		{ Layer *l = doc_layer_mut(s.doc, s.doc->active); l->adjust.exposure = 0.8f; l->gen++; }
		cmd_run(&s, "layer.new");
		float col[4] = { 0.3f, 0.5f, 0.7f, 1.0f };
		surface_fill_rect(&doc_layer_mut(s.doc, s.doc->active)->pixels, rect_make(50, 50, 400, 400), col);
		run(g, "exposure directly above Background", &s);
	}
	base(&s, false); layer_set_blend(&s, s.doc->active, BLEND_MULTIPLY);
	cmd_run(&s, "layer.new");
	{ float c2[4] = { 0.9f, 0.2f, 0.2f, 0.8f }; surface_fill_rect(&doc_layer_mut(s.doc, s.doc->active)->pixels, rect_make(0, 0, 512, 512), c2); }
	cmd_run(&s, "layer.clippingMask");
	run(g, "layer clipped to a Multiply base", &s);
	base(&s, false); cmd_run(&s, "layer.new");
	{ float c2[4] = { 0.9f, 0.2f, 0.2f, 0.8f }; surface_fill_rect(&doc_layer_mut(s.doc, s.doc->active)->pixels, rect_make(0, 0, 512, 512), c2); }
	cmd_run(&s, "layer.clippingMask");
	{ Fx fx; memset(&fx, 0, sizeof fx); fx_ensure_kind(&fx, FX_DROP_SHADOW); layer_fx_set(&s, s.doc->active, &fx, true); }
	run(g, "clipped layer with drop shadow", &s);
	base(&s, false); layer_add_mask(&s, false);
	{ float mv[1] = { 0.0f }; surface_fill_rect(&doc_layer_mut(s.doc, s.doc->active)->mask, rect_make(0, 0, 256, 512), mv); }
	{ Fx fx; memset(&fx, 0, sizeof fx); fx_ensure_kind(&fx, FX_DROP_SHADOW); layer_fx_set(&s, s.doc->active, &fx, true); }
	run(g, "masked layer with drop shadow", &s);
	base(&s, true); layer_set_blend(&s, s.doc->active, BLEND_SCREEN); layer_set_opacity(&s, s.doc->active, 0.5f, true);
	{ Fx fx; memset(&fx, 0, sizeof fx); fx_ensure_kind(&fx, FX_OUTER_GLOW); layer_fx_set(&s, s.doc->active, &fx, true); }
	run(g, "Screen 50% semi-transparent layer + outer glow", &s);
	base(&s, false); cmd_run(&s, "layer.groupLayers");
	{ int gi = last_group(s.doc); layer_set_blend(&s, gi, BLEND_MULTIPLY); layer_set_opacity(&s, gi, 0.6f, true);
	  layer_add_mask(&s, false); float mv[1] = { 0.3f };
	  surface_fill_rect(&doc_layer_mut(s.doc, s.doc->active)->mask, rect_make(0, 0, 300, 512), mv); }
	run(g, "isolated group with mask (active after add)", &s);
	static const char *A4[] = { "posterize", "threshold", "blackWhite", "invert" };
	for (int k = 0; k < 4; k++) {
		base(&s, true); snprintf(id, sizeof id, "layer.adjustment.%s", A4[k]); cmd_run(&s, id);
		snprintf(name, sizeof name, "%s over semi-transparent layers", A4[k]); run(g, name, &s);
		base(&s, false); snprintf(id, sizeof id, "layer.adjustment.%s", A4[k]); cmd_run(&s, id);
		layer_set_opacity(&s, s.doc->active, 0.5f, true);
		snprintf(name, sizeof name, "%s at 50%% opacity", A4[k]); run(g, name, &s);
		base(&s, false); snprintf(id, sizeof id, "layer.adjustment.%s", A4[k]); cmd_run(&s, id);
		layer_set_blend(&s, s.doc->active, BLEND_DIFFERENCE);
		snprintf(name, sizeof name, "%s in Difference mode", A4[k]); run(g, name, &s);
		base(&s, false); snprintf(id, sizeof id, "layer.adjustment.%s", A4[k]); cmd_run(&s, id);
		cmd_run(&s, "layer.new");
		{ float c2[4] = { 0.9f, 0.2f, 0.2f, 0.8f }; surface_fill_rect(&doc_layer_mut(s.doc, s.doc->active)->pixels, rect_make(0, 0, 512, 512), c2); }
		cmd_run(&s, "layer.clippingMask");
		snprintf(name, sizeof name, "raster clipped to a %s layer", A4[k]); run(g, name, &s);
	}
	for (int b = 0; b < 4; b++) {
		static const BlendMode BB[] = { BLEND_HUE, BLEND_COLOR, BLEND_SOFT_LIGHT, BLEND_LINEAR_DODGE };
		base(&s, true); layer_set_blend(&s, s.doc->active, BB[b]); layer_set_opacity(&s, s.doc->active, 0.6f, true);
		snprintf(name, sizeof name, "semi-transparent top layer, blend %d at 60%%", (int)BB[b]); run(g, name, &s);
	}
	plat_gpu_destroy(g);
	return 0;
}
