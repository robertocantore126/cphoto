/* Deterministic large-document fixture shared by test_perf_counters, test_cache_fuzz, bench_scenarios
 * and later large-document gates (M0 P0.2, rule 5). Ported from probe_giant.c's --mixed generator:
 * covers raster, text, shape, fill, adjustment, clipped adjustment, layer styles, smart objects,
 * hidden/locked/clipped/masked layers and nested groups. */
#ifndef PC_FIXTURE_LARGE_H
#define PC_FIXTURE_LARGE_H

#include "engine.h"
#include "doc_text.h"
#include "filters.h"
#include "plat_dwrite_win32.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

typedef struct {
	Session *s;
	uint32_t rng;
	int cw, ch, cols;
} FixGen;

static bool fix_rasterize_text(void *app, const TextData *td, float dpi, uint8_t **rgba, int *w, int *h, int *x, int *y) {
	(void)app;
	return plat_text_rasterize(td, dpi, rgba, w, h, x, y);
}

static double fix_rnd(FixGen *g) {
	g->rng ^= g->rng << 13;
	g->rng ^= g->rng >> 17;
	g->rng ^= g->rng << 5;
	return (g->rng & 0xFFFFFF) / 16777216.0;
}

static void fix_cell_box(FixGen *g, int n, double *x0, double *y0, double *bw, double *bh) {
	int c = (n * 37) % 64;
	double cx = (c % g->cols) * (double)g->cw, cy = (c / g->cols) * (double)g->ch;
	*bw = g->cw * (0.15 + 0.45 * fix_rnd(g));
	*bh = g->ch * (0.15 + 0.45 * fix_rnd(g));
	if (*bw < 8.0) *bw = 8.0;
	if (*bh < 8.0) *bh = 8.0;
	*x0 = cx + fix_rnd(g) * fmax(1.0, g->cw - *bw);
	*y0 = cy + fix_rnd(g) * fmax(1.0, g->ch - *bh);
}

static void fix_marquee(Session *s, Tool t, double x0, double y0, double w, double h) {
	session_set_tool(s, t);
	tool_down(s, x0, y0, 1.0f, 0);
	tool_move(s, x0 + w, y0 + h, 1.0f, 0);
	tool_up(s, x0 + w, y0 + h, 0);
}

static void fix_colors(FixGen *g) {
	for (int k = 0; k < 3; k++) { g->s->fg[k] = (float)fix_rnd(g); g->s->bg[k] = (float)fix_rnd(g); }
	g->s->fg[3] = g->s->bg[3] = 1.0f;
}

static int fix_raster(FixGen *g, int n) {
	Session *s = g->s;
	double x0, y0, w, h;
	fix_cell_box(g, n, &x0, &y0, &w, &h);
	cmd_run(s, "layer.new");
	fix_colors(g);
	fix_marquee(s, n % 3 == 1 ? TOOL_ELLIPSE_MARQUEE : TOOL_RECT_MARQUEE, x0, y0, w, h);
	session_set_tool(s, TOOL_GRADIENT);
	s->grad.type = (GradientType)(n % 5);
	s->grad.preset = n % 3 == 0 ? 1 : 0;
	tool_down(s, x0, y0, 1.0f, 0);
	tool_up(s, x0 + w, y0 + h, 0);
	cmd_run(s, "select.deselect");
	s->grad.type = GRAD_LINEAR;
	return s->doc->active;
}

static void fix_mask(FixGen *g, int n) {
	double x0, y0, w, h;
	fix_cell_box(g, n, &x0, &y0, &w, &h);
	fix_marquee(g->s, TOOL_ELLIPSE_MARQUEE, x0, y0, w, h);
	layer_add_mask(g->s, false);
	cmd_run(g->s, "select.deselect");
	g->s->mask_edit = false;
}

static void fix_fx(FixGen *g, int i, int n) {
	static const FxKind fxk[] = { FX_DROP_SHADOW, FX_OUTER_GLOW, FX_STROKE, FX_BEVEL, FX_INNER_SHADOW, FX_SATIN,
		FX_INNER_GLOW, FX_GRADIENT_OVERLAY, FX_COLOR_OVERLAY };
	Fx fx;
	memset(&fx, 0, sizeof fx);
	for (int k = 0; k < 1 + n % 2; k++) {
		FxEffect *e = fx_ensure_kind(&fx, fxk[(n + k * 4) % 9]);
		if (!e) continue;
		e->size = e->kind == FX_STROKE ? 2.0f + (float)fix_rnd(g) * 3.0f : 3.0f + (float)fix_rnd(g) * 8.0f;
		e->distance = 2.0f + (float)fix_rnd(g) * 6.0f;
		e->rgb[0] = (float)fix_rnd(g); e->rgb[1] = (float)fix_rnd(g); e->rgb[2] = (float)fix_rnd(g);
	}
	layer_fx_set(g->s, i, &fx, true);
}

static void fix_text(FixGen *g, int n) {
	double x0, y0, w, h;
	fix_cell_box(g, n, &x0, &y0, &w, &h);
	TextData td;
	text_data_init(&td);
	td.x = (float)x0; td.y = (float)y0;
	td.font_size = 10.0f + (float)(n % 12);
	if (n % 3 == 0) td.wrap_width = (float)w;
	char buf[96];
	snprintf(buf, sizeof buf, n % 3 == 0 ? "Note %d: box text" : "Label %d", n);
	text_set_plain(&td, buf);
	layer_new_text(g->s, &td);
	text_data_free(&td);
}

static void fix_shape(FixGen *g, int n) {
	static const ShapeKind kinds[] = { SHAPE_RECT, SHAPE_ELLIPSE, SHAPE_POLYGON, SHAPE_STAR, SHAPE_TRIANGLE };
	double x0, y0, w, h;
	fix_cell_box(g, n, &x0, &y0, &w, &h);
	ShapeData sd;
	memset(&sd, 0, sizeof sd);
	sd.kind = kinds[n % 5];
	sd.x = (float)x0; sd.y = (float)y0; sd.w = (float)w; sd.h = (float)h;
	sd.sides = 5 + n % 4; sd.inner_ratio = 0.5f; sd.corner_r = n % 2 ? 4.0f : 0.0f;
	sd.fill_kind = 1;
	sd.fill_rgb[0] = (float)fix_rnd(g); sd.fill_rgb[1] = (float)fix_rnd(g); sd.fill_rgb[2] = (float)fix_rnd(g); sd.fill_rgb[3] = 1.0f;
	if (n % 3 == 0) { sd.stroke_kind = 1; sd.stroke_width = 2; sd.stroke_rgb[3] = 1.0f; }
	layer_new_shape(g->s, &sd, "shape");
}

static void fix_fill(FixGen *g, int n) {
	double x0, y0, w, h;
	fix_cell_box(g, n, &x0, &y0, &w, &h);
	fix_marquee(g->s, n % 2 ? TOOL_ELLIPSE_MARQUEE : TOOL_RECT_MARQUEE, x0, y0, w, h);
	float rgba[4] = { (float)fix_rnd(g), (float)fix_rnd(g), (float)fix_rnd(g), 1.0f };
	layer_new_fill(g->s, (FillKind)(n % 3), rgba, NULL, n % 4, 0.5f + (float)(n % 3) * 0.25f, (float)(n % 90));
	cmd_run(g->s, "select.deselect");
}

static const AdjustKind FIX_ADJ[] = { ADJ_BRIGHTNESS_CONTRAST, ADJ_LEVELS, ADJ_CURVES, ADJ_EXPOSURE, ADJ_VIBRANCE,
	ADJ_HUE_SATURATION, ADJ_COLOR_BALANCE, ADJ_BLACK_WHITE, ADJ_PHOTO_FILTER, ADJ_CHANNEL_MIXER, ADJ_INVERT,
	ADJ_POSTERIZE, ADJ_THRESHOLD, ADJ_GRADIENT_MAP, ADJ_SELECTIVE_COLOR };

static void fix_adjustment(FixGen *g, int n) {
	if (n % 3 == 0) { double x0, y0, w, h; fix_cell_box(g, n, &x0, &y0, &w, &h); fix_marquee(g->s, TOOL_ELLIPSE_MARQUEE, x0, y0, w, h); }
	layer_new_adjustment(g->s, FIX_ADJ[n % 15]);
	cmd_run(g->s, "select.deselect");
	layer_set_opacity(g->s, g->s->doc->active, 0.4f + 0.6f * (float)fix_rnd(g), true);
}

static void fix_smart(FixGen *g, int n, bool via_copy) {
	int i = fix_raster(g, n);
	if (!layer_convert_to_smart(g->s, i)) return;
	if (n % 2 == 0) {
		FilterExParams ep;
		filter_ex_defaults(n % 4 ? FILTER_GAUSSIAN_BLUR : FILTER_ADD_NOISE, &ep);
		ep.base.radius = 2.0f; ep.base.amount = 8.0f;
		layer_smart_add_filter(g->s, g->s->doc->active, (int)ep.base.kind, n % 4 ? "Gaussian Blur" : "Add Noise", &ep, sizeof ep);
	}
	if (via_copy) layer_new_smart_via_copy(g->s, g->s->doc->active);
}

static void fix_group_block(Session *s, int first, int last, int g) {
	if (last <= first) return;
	s->doc->active = first;
	layer_select(s, first);
	layer_select_range(s, last);
	int gi = layer_group_selected(s);
	if (gi < 0) return;
	if (g % 3 == 2) { layer_set_blend(s, gi, BLEND_NORMAL); layer_set_opacity(s, gi, 0.8f, true); }
	/* closed, so the next items go above the group, not into it (a new layer joins an open group) */
	doc_layer_mut(s->doc, gi)->expanded = false;
	layer_select(s, gi);
}

static void fix_item(FixGen *g, int n, int room) {
	static const BlendMode modes[] = { BLEND_NORMAL, BLEND_MULTIPLY, BLEND_SCREEN, BLEND_OVERLAY, BLEND_SOFT_LIGHT,
		BLEND_HARD_LIGHT, BLEND_COLOR_DODGE, BLEND_COLOR_BURN, BLEND_LINEAR_BURN, BLEND_LINEAR_DODGE, BLEND_DARKEN,
		BLEND_LIGHTEN, BLEND_DIFFERENCE, BLEND_EXCLUSION, BLEND_HUE, BLEND_SATURATION, BLEND_COLOR, BLEND_LUMINOSITY,
		BLEND_VIVID_LIGHT, BLEND_LINEAR_LIGHT, BLEND_PIN_LIGHT, BLEND_HARD_MIX, BLEND_SUBTRACT, BLEND_DIVIDE,
		BLEND_DARKER_COLOR, BLEND_LIGHTER_COLOR, BLEND_DISSOLVE };
	Session *s = g->s;
	int kind = room < 2 ? 0 : n % 20, i;
	switch (kind) {
	case 6: fix_text(g, n); break;
	case 7: fix_shape(g, n); break;
	case 8: fix_fill(g, n); break;
	case 9: fix_adjustment(g, n); break;
	case 10: fix_raster(g, n); layer_new_adjustment(s, FIX_ADJ[(n / 20) % 15]); cmd_run(s, "layer.clippingMask"); break;
	case 11: i = fix_raster(g, n); fix_fx(g, i, n / 20); break;
	case 12: fix_smart(g, n, false); break;
	case 13: fix_smart(g, n, room >= 3); break;
	case 14: i = fix_raster(g, n); layer_set_visible(s, i, false); break;
	case 15: i = fix_raster(g, n); doc_layer_mut(s->doc, i)->locks.pixels = n % 40 == 15; doc_layer_mut(s->doc, i)->locks.transparent = n % 40 != 15; break;
	case 16: fix_raster(g, n); cmd_run(s, "layer.clippingMask"); break;
	case 17: fix_text(g, n); fix_fx(g, s->doc->active, n / 20); break;
	case 18: fix_shape(g, n); fix_fx(g, s->doc->active, n / 20 + 1); break;
	default:
		i = fix_raster(g, n);
		layer_set_blend(s, i, modes[(n / 2) % 27]);
		if (n % 3 == 2) layer_set_opacity(s, i, 0.35f + 0.65f * (float)fix_rnd(g), true);
		if (n % 4 == 0) layer_set_fill(s, i, 0.6f, true);
		if (n % 5 == 0) fix_mask(g, n);
		break;
	}
}

static void fix_items(FixGen *g, int target, int *n) {
	Session *s = g->s;
	int groups = 0, block_first = s->doc->nlayers, group4_first = block_first;
	while (s->doc->nlayers < target) {
		fix_item(g, *n, target - s->doc->nlayers);
		(*n)++;
		if (s->doc->nlayers - block_first >= 60 && s->doc->nlayers < target) {
			if (groups % 4 == 0) group4_first = block_first;
			fix_group_block(s, block_first, s->doc->nlayers - 1, groups);
			groups++;
			if (groups % 4 == 0 && s->doc->nlayers < target)
				fix_group_block(s, group4_first, s->doc->nlayers - 1, groups + 1000);
			block_first = s->doc->nlayers;
		}
	}
}

static void fix_vary(FixGen *g) {
	Session *s = g->s;
	int tops[256], ntop = 0;
	for (int i = 1; i < s->doc->nlayers && ntop < 256; i++)
		if (s->doc->layers[i]->kind == LAYER_GROUP && s->doc->layers[i]->parent_id == 0) tops[ntop++] = i;
	if (ntop < 2) return;
	int lo0 = doc_group_span(s->doc, tops[0]), cnt = tops[0] - lo0 + 1;
	for (int u = 1; u < ntop; u++) {
		int top = tops[u], lo = doc_group_span(s->doc, top);
		if (top - lo + 1 != cnt) continue;
		for (int k = 0; k < cnt; k++) {
			const Layer *src = s->doc->layers[lo0 + k];
			Layer *l = doc_layer_mut(s->doc, lo + k);
			l->locks = src->locks;
			if (l->kind != LAYER_GROUP && fix_rnd(g) < 0.03) layer_set_visible(s, lo + k, false);
			else if (l->kind == LAYER_RASTER && fix_rnd(g) < 0.05) layer_set_blend(s, lo + k, (BlendMode)(1 + (u + k) % 20));
		}
		if (u % 3 == 1) { layer_set_blend(s, top, BLEND_NORMAL); layer_set_opacity(s, top, 0.5f + 0.5f * (float)fix_rnd(g), true); }
		else if (u % 3 == 2) layer_set_blend(s, top, (BlendMode)(1 + u % 20));
	}
}

/* Builds a deterministic mixed document with `want` layers using the real engine API. */
static void fixture_build_mixed(Session *s, int w, int h, int want, uint32_t seed) {
	s->grad.non_destructive = false;
	s->grad.dither = true;
	session_new_document(s, w, h, 0, "fixture-mixed");
	FixGen g = { s, seed ? seed : 0x9e3779b9u, 0, 0, h > w ? 4 : 8 };
	g.cw = w / g.cols;
	g.ch = h / (64 / g.cols);
	if (g.cw < 16) g.cw = 16;
	if (g.ch < 16) g.ch = 16;
	int unit = want >= 256 ? (want - 1) / 16 : want - 1;
	if (unit < 2) unit = want - 1;
	int n = 0;
	fix_items(&g, 1 + unit - 1, &n);
	if (want >= 256) {
		fix_group_block(s, 1, s->doc->nlayers - 1, 1);
		int units = 1;
		while (1 + 2 * units * unit <= want) {
			for (int i = s->doc->nlayers - 1; i >= 1; i--) {
				const Layer *l = s->doc->layers[i];
				if (l->kind == LAYER_GROUP && l->parent_id == 0) {
					layer_group_duplicate(s, i);
					i = doc_group_span(s->doc, i);
				}
			}
			units *= 2;
		}
		fix_vary(&g);
		fix_items(&g, want, &n);
	}
	s->cache.view_rect = rect_make(0, 0, w, h);
	s->cache.progressive = true;
	s->cache.preview_level = 0;
}

/* Builds a deterministic 16-bit layered document (for K2/P0.2 16-bit measurement). */
static void fixture_build_16bit(Session *s, int w, int h, int nlayers, uint32_t seed) {
	s->grad.non_destructive = false;
	s->grad.dither = true;
	session_new_document(s, w, h, 0, "fixture-16bit");
	session_convert_depth(s, SAMPLE_U16);
	FixGen g = { s, seed ? seed : 0x16b17u, w / 4, h / 4, 4 };
	for (int n = 0; n < nlayers - 1; n++) {
		int i = fix_raster(&g, n);
		if (n % 5 == 4) layer_set_blend(s, i, BLEND_MULTIPLY);
		if (n % 3 == 2) layer_set_opacity(s, i, 0.5f + 0.5f * (float)fix_rnd(&g), true);
	}
	s->cache.view_rect = rect_make(0, 0, w, h);
	s->cache.progressive = true;
	s->cache.preview_level = 0;
}

#endif
