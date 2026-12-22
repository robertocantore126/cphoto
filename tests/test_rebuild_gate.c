/* Gate: "Rebuild Everything" differential check (all 6 layer kinds x FX off/on x 8 ops).
 * After every operation (and its undo), compares the live cached composite against cloning the
 * document, rebuilding every layer from source (text, shape, smart, fx bottom-up), and running the
 * independent compose_ref_region oracle. Any discrepancy exposes stale cached data. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "doc_text.h"
#include "ops_vector.h"
#include "psd_fx.h"
#include "compose_ref.h"
#include "plat.h"
#include "plat_dwrite_win32.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef GATE_PHASE
#define GATE_PHASE 4
#endif

static int g_fail = 0, g_checks = 0;

static bool test_rasterize(void *app, const TextData *td, float dpi, uint8_t **out_rgba, int *ow, int *oh, int *ox, int *oy) {
	(void)app;
	return plat_text_rasterize(td, dpi, out_rgba, ow, oh, ox, oy);
}

static void init_session(Session *s, int w, int h) {
	Services sv = { 0 };
	sv.rasterize_text = test_rasterize;
	session_init(s, sv);
	session_new_document(s, w, h, 2, "rebuild_gate");
	/* Opaque bottom backdrop so alpha-blend rounding ties are clean */
	Layer *bg = doc_layer_mut(s->doc, 0);
	float white[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	surface_fill_rect(&bg->pixels, doc_bounds(s->doc), white);
	session_invalidate_layer(s, bg);
}

static void settle(Session *s) {
	while (!rect_is_empty(cache_update(&s->cache, s->doc))) {}
	cache_refine_all(&s->cache, s->doc);
}

static void rebuild_doc_from_source(Document *d, Services sv) {
	Session fs = { 0 };
	fs.sv = sv;
	fs.doc = d;
	cache_init(&fs.cache, d->w, d->h);
	for (int i = 0; i < d->nlayers; i++) {
		Layer *l = doc_layer_mut(d, i);
		engine_bake_offset(d, l); /* a Move is kept as an offset until something needs the pixels moved */
		if (l->kind == LAYER_TEXT) {
			layer_text_rebuild(&fs, l);
		} else if (l->kind == LAYER_SHAPE) {
			layer_shape_rebuild(d, l);
		} else if (l->kind == LAYER_SMART) {
			smart_rebuild_layer(d, l);
		}
	}
	/* Rebuild effects bottom-up so child layers settle before parent groups. */
	for (int i = 0; i < d->nlayers; i++) {
		Layer *l = doc_layer_mut(d, i);
		if (l->fx && l->fx->on && l->fx->n > 0) layer_rebuild_fx(d, l);
	}
	cache_free(&fs.cache);
}

static long long count_oracle_diffs(Session *s, bool do_rebuild, int *out_maxd) {
	settle(s);
	Document *d = s->doc;
	int w = d->w, h = d->h;
	size_t np = (size_t)w * h;

	Document fresh;
	memset(&fresh, 0, sizeof fresh);
	doc_clone_into(&fresh, d);
	if (do_rebuild) rebuild_doc_from_source(&fresh, s->sv);

	float *ref_f = xmalloc(np * 4 * sizeof(float));
	compose_ref_region(&fresh, doc_bounds(&fresh), 0, ref_f);
	doc_free_fields(&fresh);

	long long bad = 0;
	int maxd = 0;
	const uint8_t *live = s->cache.lvl[0];
	for (size_t i = 0; i < np * 4; i++) {
		float v = fclamp(ref_f[i], 0.0f, 1.0f) * 255.0f;
		int q = iclamp((int)(v + 0.5f), 0, 255);
		int df = abs((int)live[i] - q);
		if (df > maxd) maxd = df;
		if (df == 0) continue;
		if (df == 1 && fabsf(v - floorf(v) - 0.5f) < 1e-3f) continue;
		bad++;
	}
	xfree(ref_f);
	if (out_maxd) *out_maxd = maxd;
	return bad;
}

static void assert_oracle(Session *s, const char *label) {
	g_checks++;
	int maxd = 0;
	long long diffs = count_oracle_diffs(s, true, &maxd);
	if (diffs > 0) {
		printf("  FAIL %-56s diffs=%lld max=%d/255\n", label, diffs, maxd);
		g_fail++;
	} else {
		printf("  ok   %s\n", label);
	}
}

/* The oracle rebuilds from whatever the operation left in the document, so an operation that does
 * the wrong thing (a group transform that moves nothing, an Image Size that leaves text at its old
 * size) still agrees with it. These check the effect itself on the live picture: the "ink" is every
 * pixel visibly away from the white backdrop. */
static uint8_t *snap_live(Session *s) {
	settle(s);
	size_t nb = (size_t)s->doc->w * s->doc->h * 4;
	uint8_t *p = xmalloc(nb);
	memcpy(p, s->cache.lvl[0], nb);
	return p;
}

static Rect ink_bounds(Session *s) {
	settle(s);
	int w = s->doc->w, h = s->doc->h;
	const uint8_t *px = s->cache.lvl[0];
	int x0 = w, y0 = h, x1 = 0, y1 = 0;
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++) {
			const uint8_t *p = px + ((size_t)y * w + x) * 4;
			if (p[0] > 240 && p[1] > 240 && p[2] > 240) continue;
			if (x < x0) x0 = x;
			if (y < y0) y0 = y;
			if (x + 1 > x1) x1 = x + 1;
			if (y + 1 > y1) y1 = y + 1;
		}
	return x1 > x0 ? rect_make(x0, y0, x1, y1) : rect_make(0, 0, 0, 0);
}

static void assert_changed(Session *s, const uint8_t *before, const char *label) {
	g_checks++;
	settle(s);
	size_t np = (size_t)s->doc->w * s->doc->h;
	long long changed = 0;
	for (size_t i = 0; i < np; i++)
		for (int c = 0; c < 4; c++)
			if (abs((int)s->cache.lvl[0][i * 4 + c] - (int)before[i * 4 + c]) > 8) { changed++; break; }
	if (changed < 50) {
		printf("  FAIL %-56s only %lld px changed: the operation did nothing visible\n", label, changed);
		g_fail++;
	} else {
		printf("  ok   %s (%lld px changed)\n", label, changed);
	}
}

static void assert_scaled(Rect before, Rect after, double k, int tol, const char *label) {
	g_checks++;
	double e[4] = { after.x0 - before.x0 * k, after.y0 - before.y0 * k, after.x1 - before.x1 * k, after.y1 - before.y1 * k };
	double worst = 0.0;
	for (int i = 0; i < 4; i++) worst = fmax(worst, fabs(e[i]));
	if (rect_is_empty(before) || rect_is_empty(after) || worst > tol) {
		printf("  FAIL %-56s ink %d,%d..%d,%d -> %d,%d..%d,%d (x%.2f off by %.1f px)\n", label, before.x0, before.y0, before.x1,
			before.y1, after.x0, after.y0, after.x1, after.y1, k, worst);
		g_fail++;
	} else {
		printf("  ok   %s (ink box scaled within %.1f px)\n", label, worst);
	}
}

static Fx make_test_fx(void) {
	Fx fx;
	memset(&fx, 0, sizeof fx);
	fx.refs = 1;
	fx.on = true;
	fx.n = 2;
	fx.e[0] = fx_effect_default(FX_DROP_SHADOW);
	fx.e[0].enabled = true;
	fx.e[0].distance = 15.0f;
	fx.e[0].size = 10.0f;
	fx.e[0].angle = 135.0f;
	fx.e[0].opacity = 0.8f;
	fx.e[1] = fx_effect_default(FX_STROKE);
	fx.e[1].enabled = true;
	fx.e[1].size = 3.0f;
	fx.e[1].rgb[0] = 0.9f; fx.e[1].rgb[1] = 0.1f; fx.e[1].rgb[2] = 0.1f;
	return fx;
}

static void add_kind_layer(Session *s, LayerKind kind, bool off_canvas, bool custom_shape, bool with_fx) {
	if (kind == LAYER_RASTER) {
		cmd_run(s, "layer.new");
		Layer *l = doc_layer_mut(s->doc, s->doc->active);
		float col[4] = { 0.2f, 0.5f, 0.9f, 1.0f };
		Rect r = off_canvas ? rect_make(-120, 40, -40, 120) : rect_make(40, 40, 120, 110);
		surface_fill_rect(&l->pixels, r, col);
		session_invalidate_layer(s, l);
		history_push(s, "Paint Rect");
	} else if (kind == LAYER_TEXT) {
		TextData td;
		text_data_init(&td);
		text_set_plain(&td, "AB");
		snprintf(td.font_family, sizeof td.font_family, "Arial");
		td.font_size = 36.0f;
		td.x = off_canvas ? -20.0 : 30.0;
		td.y = 30.0;
		td.color[0] = 0.1f; td.color[1] = 0.2f; td.color[2] = 0.8f; td.color[3] = 1.0f;
		layer_new_text(s, &td);
		text_data_free(&td);
	} else if (kind == LAYER_SHAPE) {
		ShapeData sd;
		memset(&sd, 0, sizeof sd);
		sd.refs = 1;
		sd.kind = SHAPE_RECT;
		sd.x = off_canvas ? -40.0f : 40.0f;
		sd.y = 35.0f; sd.w = 80.0f; sd.h = 60.0f;
		sd.corner_r = 8.0f;
		sd.fill_kind = 1;
		sd.fill_rgb[0] = 0.85f; sd.fill_rgb[1] = 0.3f; sd.fill_rgb[2] = 0.2f; sd.fill_rgb[3] = 1.0f;
		sd.stroke_kind = 1;
		sd.stroke_rgb[0] = 0.1f; sd.stroke_rgb[1] = 0.1f; sd.stroke_rgb[2] = 0.1f; sd.stroke_rgb[3] = 1.0f;
		sd.stroke_width = 3.0f;
		if (custom_shape) {
			PathData *pd = xcalloc(1, sizeof *pd);
			pd->refs = 1;
			op_shape_to_path(&sd, pd);
			sd.kind = SHAPE_CUSTOM;
			sd.custom_path = pd;
		}
		layer_new_shape(s, &sd, custom_shape ? "CustomShape" : "RectShape");
		if (sd.custom_path) path_release(sd.custom_path);
	} else if (kind == LAYER_SMART) {
		cmd_run(s, "layer.new");
		Layer *l = doc_layer_mut(s->doc, s->doc->active);
		float col[4] = { 0.1f, 0.8f, 0.3f, 1.0f };
		Rect r = off_canvas ? rect_make(-60, 40, 40, 120) : rect_make(40, 40, 130, 110);
		surface_fill_rect(&l->pixels, r, col);
		session_invalidate_layer(s, l);
		history_push(s, "Rect");
		layer_convert_to_smart(s, s->doc->active);
		FilterExParams fp;
		filter_ex_defaults(FILTER_GAUSSIAN_BLUR, &fp);
		fp.base.radius = 10.0f;
		layer_smart_add_filter(s, s->doc->active, FILTER_GAUSSIAN_BLUR, "Gaussian Blur", &fp, sizeof fp);
		/* Also give it a split half-white / half-black filter mask */
		Layer *sl = doc_layer_mut(s->doc, s->doc->active);
		SmartData *sd = layer_smart_mut(sl);
		sd->has_filter_mask = true;
		sd->filter_mask_enabled = true;
		float zero = 0.0f;
		surface_fill_rect(&sd->filter_mask, rect_make(r.x0, r.y0, (r.x0 + r.x1) / 2, r.y1), &zero);
		smart_rebuild_layer(s->doc, sl);
		session_invalidate_layer(s, sl);
		history_push(s, "Filter Mask");
	} else if (kind == LAYER_ADJUSTMENT) {
		layer_new_adjustment(s, ADJ_LEVELS);
		Layer *l = doc_layer_mut(s->doc, s->doc->active);
		Adjust a = l->adjust;
		a.levels[0].gamma = 1.6f;
		a.levels[0].out_white = 0.8f;
		layer_adjust_set(s, s->doc->active, &a, true);
		layer_add_mask(s, false);
		Layer *ml = doc_layer_mut(s->doc, s->doc->active);
		float mval = 0.25f;
		surface_fill_rect(&ml->mask, rect_make(0, 0, 100, 180), &mval);
		session_invalidate_layer(s, ml);
		history_push(s, "Mask Adj");
	} else if (kind == LAYER_GROUP) {
		add_kind_layer(s, LAYER_RASTER, false, false, false);
		int r_idx = s->doc->active;
		add_kind_layer(s, LAYER_TEXT, false, false, false);
		add_kind_layer(s, LAYER_SHAPE, false, false, false);
		layer_select(s, r_idx);
		layer_select_range(s, s->doc->nlayers - 1);
		layer_group_selected(s);
	}
	if (with_fx) {
		Fx fx = make_test_fx();
		layer_fx_set(s, s->doc->active, &fx, true);
	}
}

static void op_move_drag(Session *s, int dx, int dy) {
	session_set_tool(s, TOOL_MOVE);
	tool_down(s, 60.0, 60.0, 1.0f, 0);
	tool_move(s, 60.0 + dx, 60.0 + dy, 1.0f, 0);
	tool_up(s, 60.0 + dx, 60.0 + dy, 0);
}

static void op_tf_shift(Session *s, int dx, int dy) {
	double sr[4] = { 20, 20, 140, 120 };
	double q[4][2] = { { 20 + dx, 20 + dy }, { 140 + dx, 20 + dy }, { 140 + dx, 120 + dy }, { 20 + dx, 120 + dy } };
	engine_transform_apply_quad(s, sr, q, INTERP_BILINEAR, "Shift TF");
}

static void op_tf_scale_rot(Session *s) {
	double sr[4] = { 30, 30, 130, 110 };
	double q[4][2] = { { 35, 25 }, { 165, 45 }, { 150, 135 }, { 25, 115 } };
	engine_transform_apply_quad(s, sr, q, INTERP_BILINEAR, "Scale Rotate TF");
}

static void op_tf_persp(Session *s) {
	double sr[4] = { 30, 30, 130, 110 };
	double q[4][2] = { { 45, 30 }, { 115, 35 }, { 145, 120 }, { 20, 115 } };
	engine_transform_apply_quad(s, sr, q, INTERP_BILINEAR, "Persp TF");
}

static void run_ops_for(LayerKind kind, const char *kname, bool off_canvas, bool custom_shape, bool with_fx) {
	char label[128];
	Session s;
	init_session(&s, 240, 180);
	add_kind_layer(&s, kind, off_canvas, custom_shape, with_fx);
	snprintf(label, sizeof label, "%s fx=%d initial", kname, with_fx ? 1 : 0);
	assert_oracle(&s, label);

	/* 1. Move drag (bring off-canvas layer inward!) */
	int mdx = off_canvas ? 140 : 24;
	uint8_t *before_move = snap_live(&s);
	op_move_drag(&s, mdx, 15);
	snprintf(label, sizeof label, "%s fx=%d move_drag", kname, with_fx ? 1 : 0);
	assert_oracle(&s, label);
	if (kind != LAYER_ADJUSTMENT) { /* an unmasked area of an adjustment moves nothing */
		snprintf(label, sizeof label, "%s fx=%d move_drag moved the content", kname, with_fx ? 1 : 0);
		assert_changed(&s, before_move, label);
	}
	xfree(before_move);
	cmd_run(&s, "edit.undo");
	snprintf(label, sizeof label, "%s fx=%d move_drag undo", kname, with_fx ? 1 : 0);
	assert_oracle(&s, label);

	/* 2. Whole-pixel Free Transform shift */
	op_tf_shift(&s, mdx, 12);
	snprintf(label, sizeof label, "%s fx=%d tf_shift", kname, with_fx ? 1 : 0);
	assert_oracle(&s, label);
	cmd_run(&s, "edit.undo");

	/* Bring inward for remaining ops if off_canvas */
	if (off_canvas) {
		uint8_t *before_in = snap_live(&s);
		op_move_drag(&s, 140, 0);
		snprintf(label, sizeof label, "%s fx=%d brought on canvas", kname, with_fx ? 1 : 0);
		assert_changed(&s, before_in, label);
		xfree(before_in);
	}

#if GATE_PHASE >= 3
	/* 3. Scale + Rotate Free Transform (includes groups containing shapes & text!) */
	if (kind != LAYER_ADJUSTMENT) {
		uint8_t *before = snap_live(&s);
		op_tf_scale_rot(&s);
		snprintf(label, sizeof label, "%s fx=%d tf_scale_rot", kname, with_fx ? 1 : 0);
		assert_oracle(&s, label);
		snprintf(label, sizeof label, "%s fx=%d tf_scale_rot moved the content", kname, with_fx ? 1 : 0);
		assert_changed(&s, before, label);
		xfree(before);
		cmd_run(&s, "edit.undo");
		snprintf(label, sizeof label, "%s fx=%d tf_scale_rot undo", kname, with_fx ? 1 : 0);
		assert_oracle(&s, label);
	}
	/* Perspective on group with shape + text, and on shape/text individually */
	if (kind == LAYER_GROUP || kind == LAYER_SHAPE || kind == LAYER_TEXT || kind == LAYER_SMART || kind == LAYER_RASTER) {
		uint8_t *before = snap_live(&s);
		op_tf_persp(&s);
		snprintf(label, sizeof label, "%s fx=%d tf_persp", kname, with_fx ? 1 : 0);
		assert_oracle(&s, label);
		snprintf(label, sizeof label, "%s fx=%d tf_persp moved the content", kname, with_fx ? 1 : 0);
		assert_changed(&s, before, label);
		xfree(before);
		cmd_run(&s, "edit.undo");
	}
	/* 4. Flip canvas horizontal + layer flip horizontal */
	uint8_t *before_flip = snap_live(&s);
	cmd_run(&s, "image.flipCanvasHorizontal");
	snprintf(label, sizeof label, "%s fx=%d flip_canvas_h", kname, with_fx ? 1 : 0);
	assert_oracle(&s, label);
	snprintf(label, sizeof label, "%s fx=%d flip_canvas_h flipped the content", kname, with_fx ? 1 : 0);
	assert_changed(&s, before_flip, label);
	cmd_run(&s, "edit.undo");
	if (kind != LAYER_ADJUSTMENT) {
		engine_transform_flip_rotate_layer(&s, true, false, 0.0, "Flip Layer H");
		snprintf(label, sizeof label, "%s fx=%d flip_layer_h", kname, with_fx ? 1 : 0);
		assert_oracle(&s, label);
		cmd_run(&s, "edit.undo");
		/* a solid rectangle flipped about its own centre (or a square turned by 90) looks the same:
		 * whether the layer rotate path moves anything is checked on a 30 degree turn */
		bool rot_ok = engine_transform_flip_rotate_layer(&s, false, false, 30.0, "Rotate Layer 30");
		if (!rot_ok) printf("  (rotate refused: %s)\n", s.status);
		snprintf(label, sizeof label, "%s fx=%d rotate_layer_30", kname, with_fx ? 1 : 0);
		assert_oracle(&s, label);
		snprintf(label, sizeof label, "%s fx=%d rotate_layer_30 turned the content", kname, with_fx ? 1 : 0);
		assert_changed(&s, before_flip, label);
		cmd_run(&s, "edit.undo");
	}
	xfree(before_flip);
	/* 5. Image Size (0.5x and 1.5x) */
	Rect ink0 = ink_bounds(&s);
	session_image_size(&s, 120, 90, 72.0f, true, RESAMPLE_BILINEAR, true);
	snprintf(label, sizeof label, "%s fx=%d image_size_0.5x", kname, with_fx ? 1 : 0);
	assert_oracle(&s, label);
	snprintf(label, sizeof label, "%s fx=%d image_size_0.5x scaled the content", kname, with_fx ? 1 : 0);
	assert_scaled(ink0, ink_bounds(&s), 0.5, 3, label);
	cmd_run(&s, "edit.undo");
	snprintf(label, sizeof label, "%s fx=%d image_size undo", kname, with_fx ? 1 : 0);
	assert_oracle(&s, label);

	session_image_size(&s, 300, 225, 72.0f, true, RESAMPLE_BICUBIC, true);
	snprintf(label, sizeof label, "%s fx=%d image_size_1.25x", kname, with_fx ? 1 : 0);
	assert_oracle(&s, label);
	snprintf(label, sizeof label, "%s fx=%d image_size_1.25x scaled the content", kname, with_fx ? 1 : 0);
	assert_scaled(ink0, ink_bounds(&s), 1.25, 3, label);
	cmd_run(&s, "edit.undo");
#else
	(void)op_tf_scale_rot;
	(void)op_tf_persp;
#endif

	/* 6. Canvas Size */
	session_canvas_size(&s, 300, 220, 30, 20, EXT_TRANSPARENT);
	snprintf(label, sizeof label, "%s fx=%d canvas_size", kname, with_fx ? 1 : 0);
	assert_oracle(&s, label);
	cmd_run(&s, "edit.undo");
	snprintf(label, sizeof label, "%s fx=%d canvas_size undo", kname, with_fx ? 1 : 0);
	assert_oracle(&s, label);

	/* 7. Crop */
	session_crop_rect(&s, rect_make(20, 15, 200, 150), true, false, "Crop");
	snprintf(label, sizeof label, "%s fx=%d crop", kname, with_fx ? 1 : 0);
	assert_oracle(&s, label);
	cmd_run(&s, "edit.undo");
	snprintf(label, sizeof label, "%s fx=%d crop undo", kname, with_fx ? 1 : 0);
	assert_oracle(&s, label);

	/* 8. Duplicate + Undo */
	if (kind == LAYER_GROUP) layer_group_duplicate(&s, s.doc->active);
	else cmd_run(&s, "layer.duplicate");
	snprintf(label, sizeof label, "%s fx=%d duplicate", kname, with_fx ? 1 : 0);
	assert_oracle(&s, label);
	cmd_run(&s, "edit.undo");
	snprintf(label, sizeof label, "%s fx=%d duplicate undo", kname, with_fx ? 1 : 0);
	assert_oracle(&s, label);

	session_close_document(&s);
}

static void test_smart_filter_mask_warp(void) {
#if GATE_PHASE >= 2 && !defined(SKIP_MASK_WARP_PROBE)
	Session s;
	init_session(&s, 240, 180);
	add_kind_layer(&s, LAYER_SMART, false, false, false);
	int idx = s.doc->active;
	Surface expected;
	surface_clone(&expected, &s.doc->layers[idx]->smart->filter_mask);

	double sr[4] = { 40, 40, 130, 110 };
	double q[4][2] = { { 45, 35 }, { 170, 50 }, { 155, 145 }, { 30, 125 } };
	Homography h;
	homography_rect_to_quad(sr, q, &h);
	op_warp_mask_deferred(&expected, &h, INTERP_BILINEAR);

	engine_transform_apply_quad(&s, sr, q, INTERP_BILINEAR, "Warp Smart+Mask");
	const Surface *got = &s.doc->layers[idx]->smart->filter_mask;
	float *eb = xmalloc(240 * 180 * sizeof(float));
	float *gb = xmalloc(240 * 180 * sizeof(float));
	surface_read_mask_region(&expected, doc_bounds(s.doc), eb);
	surface_read_mask_region(got, doc_bounds(s.doc), gb);
	float maxd = 0.0f;
	for (int i = 0; i < 240 * 180; i++) {
		float df = fabsf(eb[i] - gb[i]);
		if (df > maxd) maxd = df;
	}
	g_checks++;
	if (maxd > 1.0f / 255.0f + 1e-4f) {
		printf("  FAIL smart filter_mask warp maxd=%.4f\n", maxd);
		g_fail++;
	} else {
		printf("  ok   smart filter_mask warped with transform (maxd=%.5f)\n", maxd);
	}
	xfree(eb); xfree(gb);
	surface_free(&expected);
	session_close_document(&s);
#endif
}

static void test_self_check_stale_detector(void) {
	/* Deliberately shift a smart object without rebuilding its filter to prove the oracle catches it. */
	Session s;
	init_session(&s, 240, 180);
	add_kind_layer(&s, LAYER_SMART, true, false, false);
	Layer *l = doc_layer_mut(s.doc, s.doc->active);
	/* Corrupt cached pixels by translating without rebuilding filters */
	Surface moved;
	surface_translated(&moved, &l->pixels, 140, 0);
	surface_free(&l->pixels);
	l->pixels = moved;
	layer_smart_offset(l, 140, 0);
	session_invalidate(&s, doc_bounds(s.doc));
	int maxd = 0;
	long long diffs = count_oracle_diffs(&s, true, &maxd);
	g_checks++;
	if (diffs == 0) {
		printf("  FAIL self-check: stale smart filter went undetected!\n");
		g_fail++;
	} else {
		printf("  ok   self-check: stale smart filter detected (%lld diffs, max=%d/255)\n", diffs, maxd);
	}
	session_close_document(&s);
}

static void test_fx_1gb_cap_non_silent(void) {
	Session s;
	init_session(&s, 10000, 10000);
	cmd_run(&s, "layer.new");
	Layer *l = doc_layer_mut(s.doc, s.doc->active);
	float px[4] = { 1, 0, 0, 1 };
	surface_fill_rect(&l->pixels, rect_make(0, 0, 1, 1), px);
	surface_fill_rect(&l->pixels, rect_make(9999, 9999, 10000, 10000), px);
	Fx fx = make_test_fx();
	s.status[0] = 0;
	layer_fx_set(&s, s.doc->active, &fx, true);
	g_checks++;
	if (!s.doc->layers[s.doc->active]->fx_skipped || s.status[0] == 0) {
		printf("  FAIL >1 GB FX cap was silent (fx_skipped=%d status='%s')\n",
			s.doc->layers[s.doc->active]->fx_skipped ? 1 : 0, s.status);
		g_fail++;
	} else {
		printf("  ok   >1 GB FX cap reported non-silently: %s\n", s.status);
	}
	session_close_document(&s);
}

static void test_group_fx_child_edits(void) {
#if GATE_PHASE >= 4
	Session s;
	init_session(&s, 240, 180);
	add_kind_layer(&s, LAYER_GROUP, false, false, true);
	assert_oracle(&s, "group_fx_child initial");

	/* Paint onto child raster layer inside FX group */
	int r_idx = -1;
	for (int i = 0; i < s.doc->nlayers; i++)
		if (s.doc->layers[i]->kind == LAYER_RASTER && s.doc->layers[i]->parent_id != 0) { r_idx = i; break; }
	if (r_idx >= 0) {
		layer_select(&s, r_idx);
		float blue[4] = { 0.1f, 0.2f, 0.9f, 1.0f };
		Layer *cl = doc_layer_mut(s.doc, r_idx);
		surface_fill_rect(&cl->pixels, rect_make(120, 90, 175, 130), blue);
		session_invalidate_layer(&s, cl);
		session_refresh_layer_fx(&s, cl);
		history_push(&s, "Paint Child");
		assert_oracle(&s, "group_fx_child paint");

		/* Toggle child visibility off & back on */
		layer_set_visible(&s, r_idx, false);
		assert_oracle(&s, "group_fx_child hide");
		layer_set_visible(&s, r_idx, true);
		assert_oracle(&s, "group_fx_child show");

		/* Move child via Move tool */
		op_move_drag(&s, 20, -10);
		assert_oracle(&s, "group_fx_child move");
		cmd_run(&s, "edit.undo");
		assert_oracle(&s, "group_fx_child move undo");

		/* Undo paint */
		cmd_run(&s, "edit.undo");
		assert_oracle(&s, "group_fx_child paint undo");
	}
	session_close_document(&s);
#endif
}

int main(void) {
	par_init();
	trace_init();
	printf("test_rebuild_gate (GATE_PHASE=%d):\n", GATE_PHASE);

	test_self_check_stale_detector();
	test_smart_filter_mask_warp();
	test_fx_1gb_cap_non_silent();

#if GATE_PHASE >= 2
	run_ops_for(LAYER_RASTER, "raster", true, false, false);
	run_ops_for(LAYER_RASTER, "raster_off_fx", true, false, true);
	run_ops_for(LAYER_SMART, "smart_off_blur", true, false, false);
	run_ops_for(LAYER_SMART, "smart_off_blur_fx", true, false, true);
	run_ops_for(LAYER_ADJUSTMENT, "adjustment", false, false, false);
#endif

#if GATE_PHASE >= 3
	run_ops_for(LAYER_TEXT, "text", false, false, false);
	run_ops_for(LAYER_SHAPE, "shape_rect", false, false, false);
	run_ops_for(LAYER_SHAPE, "shape_custom", false, true, false);
	run_ops_for(LAYER_GROUP, "group", false, false, false);
#endif

#if GATE_PHASE >= 4
	run_ops_for(LAYER_TEXT, "text_fx", true, false, true);
	run_ops_for(LAYER_SHAPE, "shape_rect_fx", true, false, true);
	run_ops_for(LAYER_SHAPE, "shape_custom_fx", false, true, true);
	run_ops_for(LAYER_GROUP, "group_fx", false, false, true);
	test_group_fx_child_edits();
#else
	(void)run_ops_for;
#endif

	printf("test_rebuild_gate: %s (%d checks, %d failed)\n", g_fail ? "FAILED" : "OK", g_checks, g_fail);
	return g_fail ? 1 : 0;
}
