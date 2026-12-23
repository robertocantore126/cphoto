/* Gate: the 2026-12-08 review of the Filter Gallery / Perspective Crop / gradients round.
 *   B1 a bilinear crop warp whose tile footprint is too big for a dense copy still samples the
 *      pixels that map about 1:1 (it read a NULL buffer)
 *   B2 Gradient Overlay with Align with Layer off spans the canvas, not the layer
 *   B3 a gradient midpoint at Photoshop's 5 % is drawn at 5 % (render clamped it to 13 %)
 *   B4 crop moves saved alpha channels with the pixels
 * Each check fails without its fix. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "io.h"
#include "engine_fx_later.h"
#include "doc_recipe.h"
#include "compose_gpu_int.h"
#include "paint.h"
#include "raster_defer.h"
#include "ops.h"
#include "plat.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static int g_fail;

static void check(bool ok, const char *what) {
	printf("  %-74s %s\n", what, ok ? "ok" : "FAIL");
	if (!ok) g_fail++;
}

static void settle(Session *s) { while (!rect_is_empty(cache_update(&s->cache, s->doc))) {} }

static void b1_sparse_bilinear_warp(void) {
	Surface src, out;
	float clear[4] = { 0, 0, 0, 0 }, col[4] = { 0.2f, 0.4f, 0.6f, 1.0f };
	surface_init(&src, pf_make(MODE_RGB, SAMPLE_F32, true), clear);
	surface_fill_rect(&src, rect_make(0, 0, 512, 512), col);
	/* output -> source: u = x / (1 - y/260), v = y / (1 - y/260): row 0 is 1:1, row 239 spans 13 px
	 * of source per output pixel, so the tile's footprint (clipped to the 4096 source rect) is far
	 * past the dense limit of 16.7M floats */
	Homography inv = { { 1, 0, 0, 0, 1, 0, 0, -1.0 / 260.0, 1 } }, fwd;
	homography_inverse(&inv, &fwd);
	op_warp_surface_clipped_for_crop(&out, &src, rect_make(0, 0, 4096, 4096), &fwd, INTERP_BILINEAR, rect_make(0, 0, 256, 240));
	float px[4] = { 0 };
	surface_read_rgba_region(&out, rect_make(10, 10, 11, 11), px);
	printf("    warped (10,10): %.3f %.3f %.3f %.3f\n", px[0], px[1], px[2], px[3]);
	check(fabsf(px[0] - 0.2f) < 0.01f && fabsf(px[2] - 0.6f) < 0.01f && px[3] > 0.99f,
		"B1 sparse bilinear crop warp samples the 1:1 pixels (no NULL read)");
	surface_free(&src); surface_free(&out);
}

/* a layer filling x 100..200 of a 200x40 canvas, black -> white Gradient Overlay left to right */
static int b2_value_at(bool align, int x) {
	Session s;
	session_init(&s, (Services){ 0 });
	session_new_document(&s, 200, 40, 0, "grad");
	cmd_run(&s, "layer.new");
	const Layer *l = doc_active(s.doc);
	float red[4] = { 1, 0, 0, 1 };
	surface_fill_rect(&l->pixels, rect_make(100, 0, 200, 40), red);
	Fx fx = { 0 };
	FxEffect *g = fx_ensure_kind(&fx, FX_GRADIENT_OVERLAY);
	g->opacity = 1.0f;
	FxGradient *gr = &g->grad;
	gr->nc = 2; gr->na = 2;
	gr->cat[0] = 0; gr->cat[1] = 1; gr->aat[0] = 0; gr->aat[1] = 1;
	gr->aalpha[0] = gr->aalpha[1] = 1;
	for (int k = 0; k < 3; k++) { gr->crgb[0][k] = 0; gr->crgb[1][k] = 1; }
	gr->cmid[0] = gr->amid[0] = 0.5f;
	gr->ckind[0] = gr->ckind[1] = GRAD_STOP_USER;
	gr->style = FX_GRAD_LINEAR; gr->angle = 0.0f; gr->scale = 1.0f; gr->method = GRAD_METHOD_CLASSIC;
	gr->align = align; gr->reverse = false; gr->dither = false; gr->has_vec = false;
	layer_fx_set(&s, 1, &fx, true);
	settle(&s);
	int v = s.cache.lvl[0][(20 * 200 + x) * 4 + 1];
	return v;
}

static void b2_align_with_layer(void) {
	int on = b2_value_at(true, 110), off = b2_value_at(false, 110);
	printf("    green at x=110: aligned %d, canvas %d\n", on, off);
	check(on < 60, "B2 aligned: the gradient starts at the layer's left edge (x=100)");
	check(off > 110, "B2 Align with Layer off: the gradient spans the canvas (x=110 is past its middle)");
}

static void b3_midpoint_range(void) {
	FxGradient g;
	memset(&g, 0, sizeof g);
	g.nc = 2; g.na = 2;
	g.cat[0] = 0; g.cat[1] = 1; g.aat[0] = 0; g.aat[1] = 1; g.aalpha[0] = g.aalpha[1] = 1;
	for (int k = 0; k < 3; k++) { g.crgb[0][k] = 0; g.crgb[1][k] = 1; }
	g.method = GRAD_METHOD_CLASSIC;
	float mid_half[4], mid_tight[4];
	g.cmid[0] = 0.5f;
	op_gradient_sample(&g, 0.5f, mid_half);
	g.cmid[0] = 0.05f;
	op_gradient_sample(&g, 0.05f, mid_tight);
	printf("    50%% mix: at a 50%% midpoint %.3f, at a 5%% midpoint %.3f\n", mid_half[0], mid_tight[0]);
	check(fabsf(mid_tight[0] - mid_half[0]) < 0.01f, "B3 a 5 % midpoint puts the 50 % mix at 5 % (Photoshop's 5..95 %)");
}

static void b4_crop_moves_channels(void) {
	Session s;
	session_init(&s, (Services){ 0 });
	session_new_document(&s, 64, 64, 0, "chan");
	Surface m;
	float zero = 0.0f, one = 1.0f;
	surface_init(&m, pf_make(MODE_GRAYSCALE, SAMPLE_U8, false), &zero);
	surface_fill_rect(&m, rect_make(10, 10, 20, 20), &one);
	int ci = doc_add_channel(s.doc, "Alpha 1", &m);
	surface_free(&m);
	check(ci >= 0, "B4 a saved channel is added");
	session_crop_rect(&s, rect_make(5, 5, 40, 40), true, false, "Crop");
	const Surface *c = &s.doc->channels[ci].data;
	float in_v = surface_sample0(c, 6, 6), old_v = surface_sample0(c, 16, 16), out_v = surface_sample0(c, 4, 4);
	printf("    channel after crop: (6,6) %.2f  (16,16) %.2f  (4,4) %.2f\n", in_v, old_v, out_v);
	check(in_v > 0.99f && old_v < 0.01f && out_v < 0.01f, "B4 the crop moves the channel with the pixels (10,10 -> 5,5)");
}

static void c1_fx_create_layers_cow(void) {
	Session s;
	session_init(&s, (Services){ 0 });
	session_new_document(&s, 128, 128, 0, "c1");
	cmd_run(&s, "layer.new");
	float red[4] = { 1, 0, 0, 1 };
	surface_fill_rect(&doc_layer_mut(s.doc, 1)->pixels, rect_make(24, 24, 72, 72), red);
	Fx fx = { 0 };
	FxEffect *ds = fx_ensure_kind(&fx, FX_DROP_SHADOW);
	ds->opacity = 0.8f; ds->distance = 10.0f; ds->size = 6.0f;
	layer_fx_set(&s, 1, &fx, true);
	settle(&s);
	uint8_t *before = pc_alloc(128 * 128 * 4, MEM_SCRATCH);
	memcpy(before, s.cache.lvl[0], 128 * 128 * 4);
	check(layer_fx_create_layers(&s, 1), "C1 layer_fx_create_layers succeeds");
	check(history_undo(&s), "C1 undo after Create Layers succeeds");
	settle(&s);
	const Layer *l = s.doc->layers[1];
	bool stack_ok = l->fx_stack && l->fx_stack->next > 0 && l->fx_stack->ext[0].pixels.count > 0;
	bool px_ok = memcmp(before, s.cache.lvl[0], 128 * 128 * 4) == 0;
	check(stack_ok && px_ok, "C1 undo restores intact FxStack and identical composite (no UAF)");
	/* Also verify CoW on l->fx when l->fx->on was false in history */
	Fx off = *l->fx;
	off.on = false;
	layer_fx_set(&s, 1, &off, true);
	check(layer_fx_create_layers(&s, 1), "C1 Create Layers with fx->on==false succeeds");
	check(history_undo(&s), "C1 undo restores pre-Create-Layers state");
	check(s.doc->layers[1]->fx && !s.doc->layers[1]->fx->on, "C1 shared history Fx.on stays false (CoW)");
	pc_free(before);
}

static bool cmp_fresh_cache(const Document *d, const uint8_t *got) {
	CompCache ref = { 0 };
	cache_init(&ref, d->w, d->h);
	cache_invalidate_all(&ref);
	while (!rect_is_empty(cache_update(&ref, d))) {}
	bool eq = memcmp(got, ref.lvl[0], (size_t)d->w * d->h * 4) == 0;
	cache_free(&ref);
	return eq;
}

static void c2_chunks_runs_after_idx_inc(void) {
	Session s;
	session_init(&s, (Services){ 0 });
	session_new_document(&s, 64, 64, 0, "c2");
	float bg[4] = { 0.9f, 0.3f, 0.2f, 1.0f };
	surface_fill_rect(&doc_layer_mut(s.doc, 0)->pixels, rect_make(0, 0, 64, 64), bg);
	/* Layer 1 is Multiply so the CompRun starts at index 2 (not 0), above a non-empty backdrop. */
	cmd_run(&s, "layer.new");
	float mcol[4] = { 0.8f, 0.8f, 0.9f, 1.0f };
	surface_fill_rect(&doc_layer_mut(s.doc, 1)->pixels, rect_make(0, 0, 64, 64), mcol);
	layer_set_blend(&s, 1, BLEND_MULTIPLY);
	for (int i = 0; i < 8; i++) {
		cmd_run(&s, "layer.new");
		float col[4] = { 0.3f + 0.05f * i, 0.6f - 0.04f * i, 0.7f, 0.25f };
		surface_fill_rect(&doc_layer_mut(s.doc, s.doc->nlayers - 1)->pixels, rect_make(0, 0, 64, 64), col);
	}
	settle(&s);
	check(s.cache.nruns > 0 && s.cache.runs[0].lo == 2, "C2 setup builds a cached CompRun starting at layer 2");
	/* 1. Blend mode edit on a root raster layer inside the run */
	layer_set_blend(&s, 3, BLEND_MULTIPLY);
	settle(&s);
	check(cmp_fresh_cache(s.doc, s.cache.lvl[0]), "C2 blend-mode change inside CompRun matches fresh composite");
	/* 2. Structural insert of a filled raster layer with incremental index rebuilds runs_fp */
	layer_set_blend(&s, 3, BLEND_NORMAL);
	settle(&s);
	layer_select(&s, 2);
	cmd_run(&s, "layer.duplicate");
	settle(&s);
	check(s.cache.runs_fp != 0 && cmp_fresh_cache(s.doc, s.cache.lvl[0]), "C2 duplicating raster layer with incremental index rebuilds CompRun");
}

static void h6_settle_subset_invalidates(void) {
	Session s;
	Services sv = { 0 };
	sv.polls = true;
	session_init(&s, sv);
	session_new_document(&s, 128, 128, 0, "h6");
	cmd_run(&s, "layer.new");
	float red[4] = { 1, 0, 0, 1 };
	surface_fill_rect(&doc_layer_mut(s.doc, 1)->pixels, rect_make(16, 32, 56, 72), red);
	Fx fx = { 0 };
	FxEffect *ds = fx_ensure_kind(&fx, FX_DROP_SHADOW);
	ds->opacity = 1.0f; ds->distance = 14.0f; ds->size = 2.0f; ds->angle = 0.0f;
	layer_fx_set(&s, 1, &fx, true);
	settle(&s);
	/* Flip horizontally: with polls=true, FX is marked stale and rebuilt later. */
	cmd_run(&s, "image.flipCanvasHorizontal");
	settle(&s);
	check(s.doc->layers[1]->fx_stack && s.doc->layers[1]->fx_stack->stale, "H6 flip marks FX stale when polls=true");
	s.damage = (Rect){ 0 };
	if (s.cache.gpu_dirty) memset(s.cache.gpu_dirty, 0, (size_t)s.cache.tw * s.cache.th);
	session_fx_settle_visible(&s);
	bool marked = !rect_is_empty(s.damage) && (!s.cache.gpu_dirty || s.cache.gpu_dirty[0] != 0);
	settle(&s);
	check(marked && cmp_fresh_cache(s.doc, s.cache.lvl[0]), "H6 session_fx_settle_visible marks damage/gpu_dirty and matches fresh composite");
}

static void h7_pixels_poll_after_undo_redo(void) {
	Session s;
	session_init(&s, (Services){ 0 });
	session_new_document(&s, 64, 64, 0, "h7");
	cmd_run(&s, "layer.new");
	float red[4] = { 1, 0, 0, 1 };
	surface_fill_rect(&doc_layer_mut(s.doc, 1)->pixels, rect_make(0, 0, 64, 64), red);
	history_push(&s, "Fill");
	cmd_run(&s, "image.adjustments.invert");
	/* Simulate GPU having shown the recipe/approx preview on the post-edit layer (shared with history). */
	layer_recipe_shown(s.doc->layers[1]);
	check(history_undo(&s), "H7 undo to pre-edit state succeeds");
	/* Poll on pre-edit state: sets static open=false, seen=ev. */
	session_pixels_poll(&s);
	check(history_redo(&s), "H7 redo back to post-edit state succeeds");
	/* Realize the single deferred tile so layer_recipe_settle can now settle it. */
	float px[4];
	surface_read_rgba_region(&s.doc->layers[1]->pixels, rect_make(0, 0, 1, 1), px);
	bool settled = session_pixels_poll(&s);
	check(settled && !s.doc->layers[1]->approx_shown && !session_pixels_pending(&s), "H7 session_pixels_poll settles approx_shown after undo/redo");
	/* Verify session_pixels_pending reports true when approx_shown is set even if defer_fill is idle. */
	layer_recipe_shown(s.doc->layers[1]);
	check(session_pixels_pending(&s), "Gap2 session_pixels_pending stays true until session_pixels_poll settles");
	session_pixels_poll(&s);
	check(!session_pixels_pending(&s), "Gap2 session_pixels_pending clears after poll");
}

static void h8_recipe_settle_waits_for_mask(void) {
	Session s;
	session_init(&s, (Services){ 0 });
	session_new_document(&s, 1024, 1024, 0, "h8");
	cmd_run(&s, "layer.new");
	layer_add_mask(&s, false);
	Layer *l = doc_layer_mut(s.doc, 1);
	BrushSettings b;
	brush_default(&b);
	b.size = 600.0f; b.hardness = 0.0f; b.opacity = 1.0f; b.flow = 1.0f;
	StrokeRenderer r;
	stroke_begin_mask(&r, &b, &l->mask, NULL, rect_make(0, 0, 1024, 1024));
	stroke_set_view(&r, rect_make(0, 0, 256, 256), 1);
	StrokePoint p0 = { 512.0, 512.0, 1.0f, 0, 0, 0 }, p1 = { 700.0, 700.0, 1.0f, 0, 0, 0 };
	stroke_add(&r, p0, &l->mask);
	stroke_add(&r, p1, &l->mask);
	bool minis = false, left = stroke_left_tiles(&r, &minis);
	stroke_end(&r);
	check(left, "H8 big mask brush stroke leaves deferred mask tiles");
	layer_recipe_shown(l);
	bool premature = layer_recipe_settle(l);
	check(!premature && l->approx_shown != 0, "H8 layer_recipe_settle waits while &l->mask has deferred tiles");
	/* Realize all mask tiles and verify it now settles cleanly. */
	float *tmp = pc_alloc(1024u * 1024u * sizeof(float), MEM_SCRATCH);
	surface_read_mask_region(&l->mask, rect_make(0, 0, 1024, 1024), tmp);
	pc_free(tmp);
	check(layer_recipe_settle(l) && l->approx_shown == 0, "H8 layer_recipe_settle settles once mask tiles finish");
}

static void merge_down_invalidates_clipped(void) {
	Session s;
	session_init(&s, (Services){ 0 });
	session_new_document(&s, 512, 256, 0, "merge_clip");
	float red[4] = { 1, 0, 0, 1 }, green[4] = { 0, 1, 0, 1 }, blue[4] = { 0, 0, 1, 1 };
	/* Layer 0 spans both tiles; Layer 1 only spans tile 0; Layer 2 is clipped to Layer 1 and spans both tiles. */
	surface_fill_rect(&doc_layer_mut(s.doc, 0)->pixels, rect_make(0, 0, 512, 256), red);
	cmd_run(&s, "layer.new");
	surface_fill_rect(&doc_layer_mut(s.doc, 1)->pixels, rect_make(0, 0, 128, 128), green);
	cmd_run(&s, "layer.new");
	surface_fill_rect(&doc_layer_mut(s.doc, 2)->pixels, rect_make(0, 0, 512, 256), blue);
	doc_layer_mut(s.doc, 2)->clipped = true;
	session_invalidate(&s, doc_bounds(s.doc));
	settle(&s);
	if (s.cache.gpu_dirty) memset(s.cache.gpu_dirty, 0, (size_t)s.cache.tw * s.cache.th);
	layer_select(&s, 1);
	cmd_run(&s, "layer.mergeDown");
	bool tile1_dirty = !s.cache.gpu_dirty || s.cache.gpu_dirty[1] != 0;
	settle(&s);
	check(tile1_dirty && cmp_fresh_cache(s.doc, s.cache.lvl[0]), "Merge Down invalidates clipped layers above (tile 1 updates)");
}

static void h3_gpu_split_at_oob(void) {
	float white[4] = { 1, 1, 1, 1 };
	Document *d = doc_new(64, 64, MODE_RGB, SAMPLE_U8, white, "h3");
	Layer l; layer_init(&l, d, "L1");
	doc_insert_layer(d, d->nlayers, &l);
	CompGpu cg = { 0 };
	uint64_t pfp[4] = { 1, 2, 3, 4 };
	cg.route = GPU_ROUTE_PARTIAL;
	cg.prefix_end = d->nlayers;
	cg.prefix_fp = pfp;
	cg.split.on = true;
	cg.split.hi = d->nlayers; /* equals end == d->nlayers; d->layers[s->hi] is OOB/NULL */
	cg.split.warm_li = -1;
	cg.split.edit_hi = -1;
	uint32_t tile = 0;
	int r = gpu_split_at(&cg, d, &tile, 1, 1, false);
	check(!cg.split.on && r == d->nlayers, "H3 gpu_split_at guards s->hi >= d->nlayers without OOB read");
	doc_free(d);
}

static void h4_compose_below_cuts_after_cpu_tile(void) {
	PlatGpu *g = plat_gpu_create();
	if (!g) { printf("  H4 skipped (no GPU)\n"); return; }
	float bg[4] = { 0.8f, 0.4f, 0.2f, 1.0f };
	Document *d = doc_new(512, 256, MODE_RGB, SAMPLE_U8, bg, "h4");
	/* Enough layers spanning both tiles to exceed tiny VRAM and force GPU_ROUTE_PARTIAL. */
	for (int i = 0; i < 16; i++) {
		Layer l; layer_init(&l, d, "L");
		float c[4] = { 0.1f * (i % 5), 0.5f, 0.8f, 0.5f };
		surface_fill_rect(&l.pixels, rect_make(0, 0, 512, 256), c);
		doc_insert_layer(d, d->nlayers, &l);
	}
	/* Top layer with KNOCKOUT_DEEP ONLY on tile 0 -> tile 0 takes tile_needs_cpu, tile 1 takes prefix path. */
	Layer dl; layer_init(&dl, d, "Knockout");
	dl.knockout = 2;
	float dc[4] = { 0.2f, 0.9f, 0.3f, 0.5f };
	surface_fill_rect(&dl.pixels, rect_make(0, 0, 128, 128), dc);
	doc_insert_layer(d, d->nlayers, &dl);
	CompGpu *cg = compose_gpu_create(g);
	cg->vram_bytes = 2ULL << 20; /* force GPU_ROUTE_PARTIAL */
	uint32_t tids[2] = { 0, 1 };
	bool ok = compose_gpu_sync(cg, d, tids, 2);
	check(ok && cg->route == GPU_ROUTE_PARTIAL && cg->cuts.n > 0, "H4 full-CPU tile before prefix tile runs compose_below_cuts cleanly");
	compose_gpu_destroy(cg);
	doc_free(d);
	plat_gpu_destroy(g);
}

static void m1_pic_state_reset(void) {
	PlatGpu *g = plat_gpu_create();
	if (!g) { printf("  M1 skipped (no GPU)\n"); return; }
	Session s;
	session_init(&s, (Services){ 0 });
	session_new_document(&s, 256, 256, 0, "m1");
	float col[4] = { 0.3f, 0.6f, 0.9f, 1.0f };
	surface_fill_rect(&doc_layer_mut(s.doc, 0)->pixels, rect_make(0, 0, 256, 256), col);
	PlatGpuViewParams vp = { .dst_w = 256, .dst_h = 256, .doc_w = 256, .doc_h = 256, .inv_zoom = 1.0, .bg_argb = 0xFF202020u, .checker_sz = 8 };
	for (int n = 0; n < 200; n++) {
		compose_gpu_view_frame(g, &s.cache, s.doc, &vp);
		if (!compose_gpu_view_behind() && !compose_gpu_view_pending(&s.cache)) break;
		plat_sleep(1);
	}
	check(compose_gpu_view_took_ms() > 0.0, "M1 completed frame records compose_gpu_view_took_ms > 0");
	compose_gpu_view_drop();
	check(compose_gpu_view_took_ms() == 0.0, "M1 compose_gpu_view_drop clears g_pic timer and state");
	plat_gpu_destroy(g);
}

static void m1_whole_drag_pan_no_freeze(void) {
	PlatGpu *g = plat_gpu_create();
	if (!g) { printf("  M1-pan skipped (no GPU)\n"); return; }
	Session s;
	session_init(&s, (Services){ 0 });
	session_new_document(&s, 1536, 1024, 0, "m1_pan");
	/* Layer 1 moves at the bottom of a heavy stack so checkpoints cannot skip it and each frame takes > 1 ms. */
	Layer bot; layer_init(&bot, s.doc, "Bot");
	surface_fill_rect(&bot.pixels, rect_make(60, 60, 420, 420), (float[4]){ 1, 0, 0, 1 });
	doc_insert_layer(s.doc, s.doc->nlayers, &bot);
	for (int i = 0; i < 60; i++) {
		Layer l; layer_init(&l, s.doc, "L");
		float c[4] = { (float)((i * 37) & 255) / 255.0f, (float)((i * 73) & 255) / 255.0f, 0.5f, 0.15f };
		surface_fill_rect(&l.pixels, rect_make(0, 0, 1536, 1024), c);
		l.blend = (i % 3 == 0) ? BLEND_MULTIPLY : (i % 3 == 1) ? BLEND_OVERLAY : BLEND_SCREEN;
		doc_insert_layer(s.doc, s.doc->nlayers, &l);
	}
	/* Spatial Photo Look + knockout above forces CPU spatial look (~30-60 ms/frame > 8 ms frame cadence). */
	Layer lk; layer_init(&lk, s.doc, "Look");
	lk.kind = LAYER_ADJUSTMENT; lk.adjust = adjust_default(ADJ_PHOTO_LOOK); adj_look_init_defaults(&lk.adjust);
	lk.adjust.look_nr_color = 80.0f; lk.adjust.look_sharp_amt = 120.0f; lk.adjust.look_sharp_rad = 10.0f;
	doc_insert_layer(s.doc, s.doc->nlayers, &lk);
	Layer ko; layer_init(&ko, s.doc, "KO");
	ko.knockout = 1;
	surface_fill_rect(&ko.pixels, rect_make(0, 0, 1536, 1024), (float[4]){ 0, 0, 0, 0.01f });
	doc_insert_layer(s.doc, s.doc->nlayers, &ko);
	PlatGpuViewParams vp = { .dst_w = 1024, .dst_h = 768, .doc_w = 1536, .doc_h = 1024, .inv_zoom = 1.0, .bg_argb = 0xFF202020u, .checker_sz = 8 };
	for (int n = 0; n < 400; n++) {
		compose_gpu_view_frame(g, &s.cache, s.doc, &vp);
		if (!compose_gpu_view_behind() && !compose_gpu_view_pending(&s.cache)) break;
		plat_sleep(1);
	}
	size_t nfloats = 1024u * 768u * 4u;
	float *prev = pc_alloc(nfloats * sizeof(float), MEM_SCRATCH);
	float *cur = pc_alloc(nfloats * sizeof(float), MEM_SCRATCH);
	plat_gpu_read_view_rgba(g, 1024, 768, prev);
	/* Drag with compose_gpu_view_whole() every frame and change pan once mid-drag. */
	vp.pan_x = 32.0;
	int updates = 0;
	for (int f = 0; f < 35; f++) {
		Layer *ml = doc_layer_mut(s.doc, 1);
		ml->ox = (f + 1) * 12;
		session_invalidate(&s, doc_bounds(s.doc));
		compose_gpu_view_whole();
		compose_gpu_view_budget(1.0);
		compose_gpu_view_frame(g, &s.cache, s.doc, &vp);
		if (plat_gpu_read_view_rgba(g, 1024, 768, cur) && memcmp(prev, cur, nfloats * sizeof(float)) != 0) {
			updates++;
			memcpy(prev, cur, nfloats * sizeof(float));
		}
		plat_sleep(8);
	}
	printf("    M1 whole-drag after pan: %d new pictures presented (expect >= 2)\n", updates);
	check(updates >= 2, "M1 changing pan mid-drag with compose_gpu_view_whole keeps presenting");
	pc_free(prev); pc_free(cur);
	compose_gpu_view_drop();
	plat_gpu_destroy(g);
}

static void m2_empty_vis_ready(void) {
	ViewTileStore *vt = view_tiles_create();
	view_tiles_ensure_doc(vt, 1, 256, 256);
	check(view_tiles_all_vis_ready(vt, NULL, 1, 0, 0, -1, -1, 1), "M2 view_tiles_all_vis_ready returns true for empty off-canvas rect");
	check(!view_tiles_all_vis_ready(NULL, NULL, 1, 0, 0, -1, -1, 1), "M2 view_tiles_all_vis_ready returns false for NULL store");
	view_tiles_destroy(vt);
}

static void h5_recipe_half_pixel_shift(void) {
	PlatGpu *g = plat_gpu_create();
	if (!g) { printf("  H5 skipped (no GPU)\n"); return; }
	Session s;
	session_init(&s, (Services){ 0 });
	session_new_document(&s, 4096, 4096, 0, "h5");
	cmd_run(&s, "layer.new");
	/* Smooth horizontal wave (period 64 px) so a 0.5-screen-pixel shift at step=8 (4 px) is clearly visible. */
	float *row = pc_alloc(4096u * 4u * sizeof(float), MEM_SCRATCH);
	for (int x = 0; x < 4096; x++) {
		float v = 0.5f + 0.5f * sinf((float)x * 6.2831853f / 64.0f);
		row[x * 4 + 0] = v; row[x * 4 + 1] = v; row[x * 4 + 2] = v; row[x * 4 + 3] = 1.0f;
	}
	Layer *l = doc_layer_mut(s.doc, 1);
	for (int y = 0; y < 4096; y += 256) {
		float *band = pc_alloc(4096u * 256u * 4u * sizeof(float), MEM_SCRATCH);
		for (int dy = 0; dy < 256; dy++) memcpy(band + (size_t)dy * 4096u * 4u, row, 4096u * 4u * sizeof(float));
		surface_write_rgba_region(&l->pixels, rect_make(0, y, 4096, y + 256), band);
		pc_free(band);
	}
	pc_free(row);
	history_push(&s, "wave");
	FilterExParams f;
	filter_ex_defaults(FILTER_TWIRL, &f);
	f.angle = 0.01f;
	engine_filter_apply(&s, &f, true, NULL, 0);
	defer_fill_stop();
	check(s.doc->layers[1]->recipe != NULL, "H5 Twirl creates a deferred LayerRecipe");
	PlatGpuViewParams vp = { .dst_w = 512, .dst_h = 512, .doc_w = 4096, .doc_h = 4096, .inv_zoom = 8.0, .mip_shift = 8, .bg_argb = 0xFF202020u, .checker_sz = 8 };
	for (int n = 0; n < 200; n++) {
		compose_gpu_view_frame(g, &s.cache, s.doc, &vp);
		if (!compose_gpu_view_behind() && !compose_gpu_view_pending(&s.cache)) break;
		plat_sleep(1);
	}
	float *gpu_px = pc_alloc(512u * 512u * 4u * sizeof(float), MEM_SCRATCH);
	float *cpu_px = pc_alloc(512u * 512u * 4u * sizeof(float), MEM_SCRATCH);
	bool rd = plat_gpu_read_view_rgba(g, 512, 512, gpu_px);
	bool approx = s.doc->layers[1]->approx_shown != 0;
	surface_realize(&s.doc->layers[1]->pixels);
	session_pixels_poll(&s);
	for (int n = 0; n < 200; n++) {
		compose_gpu_view_frame(g, &s.cache, s.doc, &vp);
		if (!compose_gpu_view_behind() && !compose_gpu_view_pending(&s.cache)) break;
		plat_sleep(1);
	}
	rd = rd && plat_gpu_read_view_rgba(g, 512, 512, cpu_px);
	double sum = 0.0; int cnt = 0;
	for (int y = 128; y < 384; y++) for (int x = 128; x < 384; x++) {
		sum += fabsf(gpu_px[(y * 512 + x) * 4] - cpu_px[(y * 512 + x) * 4]);
		cnt++;
	}
	double mean = sum / (double)cnt;
	printf("    H5 identity Twirl wave at step=8: mean diff %.4f (approx=%d, expect < 0.06)\n", mean, approx);
	check(rd && approx && mean < 0.06, "H5 GPU recipe Distort matches realized CPU without 0.5-px shift");
	pc_free(gpu_px); pc_free(cpu_px);
	compose_gpu_view_drop();
	plat_gpu_destroy(g);
}

static void m6_smart_convert_settles_fx_first(void) {
	Session s;
	Services sv = { 0 };
	sv.polls = true;
	session_init(&s, sv);
	session_new_document(&s, 1024, 256, 0, "m6");
	cmd_run(&s, "layer.new");
	float red[4] = { 1, 0, 0, 1 };
	surface_fill_rect(&doc_layer_mut(s.doc, 1)->pixels, rect_make(20, 20, 60, 60), red);
	Fx fx = { 0 };
	FxEffect *ds = fx_ensure_kind(&fx, FX_DROP_SHADOW);
	ds->opacity = 1.0f; ds->distance = 30.0f; ds->size = 4.0f; ds->angle = 180.0f;
	layer_fx_set(&s, 1, &fx, true);
	/* Flip horizontally: pixels move to tile 3 [964, 1004], while stale FX remains in tile 0 [0, 256]. */
	cmd_run(&s, "image.flipCanvasHorizontal");
	layer_select(&s, 1);
	check(layer_convert_selection_to_smart(&s), "M6 convert to Smart Object succeeds");
	const Layer *sl = s.doc->layers[1];
	int sw = sl->smart ? sl->smart->src_w : 0;
	printf("    M6 Smart Object nested width: %d (expect <= 512; stale FX inflates to 1024)\n", sw);
	check(sw > 40 && sw <= 512, "M6 Smart Object bounds computed after settling stale FX");
}

static void m8_export_skips_hidden_group_children(void) {
	Session s;
	session_init(&s, (Services){ 0 });
	session_new_document(&s, 64, 64, 0, "m8");
	uint64_t gid = next_id();
	Layer child; layer_init(&child, s.doc, "HiddenChild");
	child.parent_id = gid;
	surface_fill_rect(&child.pixels, rect_make(0, 0, 32, 32), (float[4]){ 1, 0, 0, 1 });
	doc_insert_layer(s.doc, s.doc->nlayers, &child);
	Layer grp; layer_init(&grp, s.doc, "HiddenGroup");
	grp.kind = LAYER_GROUP; grp.id = gid; grp.visible = false;
	doc_insert_layer(s.doc, s.doc->nlayers, &grp);
	int exported = m3_export_layers_to_dir(&s, L"obj\\tests", false, false, 90);
	printf("    M8 exported layers: %d (expect 1)\n", exported);
	check(exported == 1, "M8 m3_export_layers_to_dir skips visible children of hidden groups");
}

static void m11a_edit_split_flushes_idx_edit_dirty(void) {
	Session s;
	session_init(&s, (Services){ 0 });
	session_new_document(&s, 512, 256, 0, "m11a");
	cmd_run(&s, "layer.new");
	surface_fill_rect(&doc_layer_mut(s.doc, 1)->pixels, rect_make(0, 0, 128, 128), (float[4]){ 1, 0, 0, 1 });
	cmd_run(&s, "layer.new");
	surface_fill_rect(&doc_layer_mut(s.doc, 2)->pixels, rect_make(0, 0, 128, 128), (float[4]){ 0, 1, 0, 1 });
	settle(&s);
	/* Move layer 1 into tile 1 and run cache_validate_identity (sets idx_edit_dirty=true) without cache_ensure_index. */
	doc_layer_mut(s.doc, 1)->ox = 300;
	cache_validate_identity(&s.cache, s.doc);
	check(s.cache.idx_edit_dirty, "M11a setup leaves idx_edit_dirty pending for layer 1");
	/* Starting a backdrop edit on layer 2 must flush pending idx_edit_dirty before composing TREE_TILE_BELOW. */
	cache_backdrop_begin(&s.cache, s.doc, 2);
	uint64_t tmp[4] = { 0 };
	const uint64_t *bits = cache_tile_bits(&s.cache, s.doc, 1, 0, 0, tmp, 4);
	check(bits && (bits[0] & (1ULL << 1)) != 0, "M11a edit_split_start flushes pending idx_edit_dirty into idx_tiles");
	cache_backdrop_end(&s.cache);
}

static void m11c_interner_ht_sync(void) {
	Surface sf;
	float clear[4] = { 0, 0, 0, 0 }, col[4] = { 100.0f / 255.0f, 150.0f / 255.0f, 200.0f / 255.0f, 1.0f };
	surface_init(&sf, pf_make(MODE_RGB, SAMPLE_U8, true), clear);
	surface_fill_rect(&sf, rect_make(0, 0, 256, 256), col);
	TileInterner in = { 0 };
	surface_share_uniform(&sf, &in);
	Tile *orig = surface_tile_get(&sf, 0, 0);
	uint8_t px[4] = { 100, 150, 200, 255 };
	Tile *got = interner_tile(&in, &sf, px);
	check(got == orig && in.n == 1, "M11c interner_tile hits uniform tile registered by surface_share_uniform_in");
	tile_release(got);
	interner_free(&in);
	surface_free(&sf);
}

int main(void) {
	par_init();
	trace_init();
	io_init();
	printf("test_review_fixes: review round of 2026-12-08\n");
	b1_sparse_bilinear_warp();
	b2_align_with_layer();
	b3_midpoint_range();
	b4_crop_moves_channels();
	c1_fx_create_layers_cow();
	c2_chunks_runs_after_idx_inc();
	h6_settle_subset_invalidates();
	h7_pixels_poll_after_undo_redo();
	h8_recipe_settle_waits_for_mask();
	merge_down_invalidates_clipped();
	h3_gpu_split_at_oob();
	h4_compose_below_cuts_after_cpu_tile();
	m1_pic_state_reset();
	m1_whole_drag_pan_no_freeze();
	m2_empty_vis_ready();
	h5_recipe_half_pixel_shift();
	m6_smart_convert_settles_fx_first();
	m8_export_skips_hidden_group_children();
	m11a_edit_split_flushes_idx_edit_dirty();
	m11c_interner_ht_sync();
	printf(g_fail ? "test_review_fixes: %d FAILED\n" : "test_review_fixes: OK\n", g_fail);
	return g_fail ? 1 : 0;
}
