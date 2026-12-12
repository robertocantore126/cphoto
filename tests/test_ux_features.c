/* Gate test for Puppet Warp, Mesh Warp, Layer Color tags, Magnetic Lasso Livewire, and Copy Color / Match Palette. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail;
static void check(bool ok, const char *msg) {
	printf("  %-62s %s\n", msg, ok ? "ok" : "FAIL");
	if (!ok) g_fail++;
}

static void fill_rect_rgba(Layer *l, int x0, int y0, int x1, int y1, float r, float g, float b, float a) {
	int w = x1 - x0, h = y1 - y0;
	float *buf = xmalloc((size_t)w * h * 4 * sizeof(float));
	for (int i = 0; i < w * h; i++) {
		buf[i * 4 + 0] = r; buf[i * 4 + 1] = g; buf[i * 4 + 2] = b; buf[i * 4 + 3] = a;
	}
	surface_write_rgba_region(&l->pixels, rect_make(x0, y0, x1, y1), buf);
	xfree(buf);
}

static void test_puppet_and_mesh_warp(void) {
	Session s = { 0 };
	session_init(&s, (Services){ 0 });
	session_new_document(&s, 128, 128, 0, "puppet");
	cmd_run(&s, "layer.new");
	Document *d = s.doc;
	Layer *l = doc_layer_mut(d, d->active);
	fill_rect_rgba(l, 32, 32, 96, 96, 0.9f, 0.2f, 0.1f, 1.0f);
	history_push(&s, "Init");

	PuppetPin pins[2] = {
		{ 36, 64, 36, 64, false, 0.0, 0 },
		{ 92, 64, 112, 64, false, 0.0, 0 },
	};
	PuppetWarpParams wp = { pins, 2, PUPPET_NORMAL, PUPPET_DENSITY_NORMAL, 2.0 };
	check(session_puppet_warp(&s, &wp), "Puppet Warp (ARAP Normal) applies");
	float px[4];
	surface_read_rgba(&d->layers[d->active]->pixels, 108, 64, px);
	check(px[0] > 0.5f && px[3] > 0.5f, "Puppet Warp stretches red square to x=108");
	history_undo(&s);
	surface_read_rgba(&d->layers[d->active]->pixels, 108, 64, px);
	check(px[3] < 0.05f, "Puppet Warp undo restores original transparent area");

	float cp[16][2];
	op_mesh_warp_preset_grid(WARP_ARC, 0.6f, 0.0f, 0.0f, rect_make(32, 32, 96, 96), cp);
	check(session_mesh_warp(&s, cp), "Mesh Warp (Arc preset) applies");
	history_undo(&s);
	session_close_document(&s);
}

static void test_layer_color_tags(void) {
	Session s = { 0 };
	session_init(&s, (Services){ 0 });
	session_new_document(&s, 64, 64, 0, "lcolor");
	layer_set_color_tag(&s, 0, LCOLOR_BLUE);
	check(s.doc->layers[0]->color_tag == LCOLOR_BLUE, "layer_set_color_tag sets LCOLOR_BLUE");
	Layer *dup = layer_clone_new(s.doc->layers[0]);
	check(dup->color_tag == LCOLOR_BLUE, "layer_clone preserves color_tag");
	layer_release(dup);
	history_undo(&s);
	check(s.doc->layers[0]->color_tag == LCOLOR_NONE, "Undo restores LCOLOR_NONE");
	session_close_document(&s);
}

static void test_magnetic_lasso(void) {
	Session s = { 0 };
	session_init(&s, (Services){ 0 });
	session_new_document(&s, 128, 128, 0, "maglasso");
	Layer *l = doc_layer_mut(s.doc, 0);
	fill_rect_rgba(l, 0, 0, 64, 128, 0.05f, 0.05f, 0.05f, 1.0f);
	fill_rect_rgba(l, 64, 0, 128, 128, 0.95f, 0.95f, 0.95f, 1.0f);
	double ox, oy;
	op_mag_lasso_snap(s.doc, l, 68.0, 64.0, 12.0f, 10.0f, &ox, &oy);
	check(fabs(ox - 64.0) <= 2.0, "Magnetic Lasso snaps cursor near x=68 onto x=64 edge");
	float pts[64 * 2];
	int n = op_mag_lasso_trace(s.doc, l, 64.0, 20.0, 64.0, 100.0, 12.0f, 10.0f, pts, 32);
	bool hugs = n >= 2;
	for (int i = 0; i < n; i++) if (fabsf(pts[i * 2] - 64.0f) > 3.5f) hugs = false;
	check(hugs, "Magnetic Lasso Livewire trace hugs vertical edge x=64");
	session_close_document(&s);
}

static void test_copy_color_and_match_palette(void) {
	Session s = { 0 };
	session_init(&s, (Services){ 0 });
	session_new_document(&s, 64, 64, 0, "colorgrade");
	Layer *src = doc_layer_mut(s.doc, 0);
	fill_rect_rgba(src, 0, 0, 32, 64, 0.9f, 0.35f, 0.15f, 1.0f);
	fill_rect_rgba(src, 32, 0, 64, 64, 0.75f, 0.2f, 0.1f, 1.0f);
	check(session_copy_color_grade(&s), "session_copy_color_grade extracts warm grade");
	check(s.color_grade.valid && s.color_grade.npalette >= 2, "ColorGrade has valid palette swatches");

	cmd_run(&s, "layer.new");
	Layer *dst = doc_layer_mut(s.doc, s.doc->active);
	fill_rect_rgba(dst, 0, 0, 64, 64, 0.15f, 0.35f, 0.85f, 1.0f);
	history_push(&s, "Blue");

	check(session_apply_color_grade(&s, &s.color_grade, COLOR_MATCH_LAB_STATS, 100, 100, 0, 35, false),
		"Lab Color Transfer applies");
	float px[4];
	surface_read_rgba(&s.doc->layers[s.doc->active]->pixels, 32, 32, px);
	check(px[0] > px[2], "Lab Color Transfer shifts blue layer toward warm red");

	history_undo(&s);
	check(session_apply_color_grade(&s, &s.color_grade, COLOR_MATCH_PALETTE, 100, 100, 0, 35, false),
		"Match Palette applies");
	surface_read_rgba(&s.doc->layers[s.doc->active]->pixels, 32, 32, px);
	check(px[0] > px[2], "Match Palette shifts blue layer toward warm palette");

	history_undo(&s);
	check(session_apply_color_grade(&s, &s.color_grade, COLOR_MATCH_HISTOGRAM, 100, 100, 0, 35, false),
		"Histogram Match (CDF) applies");
	surface_read_rgba(&s.doc->layers[s.doc->active]->pixels, 32, 32, px);
	check(px[0] > px[2], "Histogram Match shifts blue layer toward warm CDF");

	/* PhotoCraft tone.rs alignment: intensity=1% desaturates to gray */
	history_undo(&s);
	check(session_apply_color_grade(&s, &s.color_grade, COLOR_MATCH_LAB_STATS, 100, 1, 0, 35, false),
		"Lab Transfer with intensity=1% succeeds");
	surface_read_rgba(&s.doc->layers[s.doc->active]->pixels, 32, 32, px);
	check(fabsf(px[0] - px[2]) < 0.05f, "PhotoCraft tone.rs alignment: intensity=1% desaturates to gray");
	session_close_document(&s);
}

static void test_photo_look_adjustment(void) {
	Session s = { 0 };
	session_init(&s, (Services){ 0 });
	session_new_document(&s, 64, 64, 0, "photolook");
	Layer *bg = doc_layer_mut(s.doc, 0);
	fill_rect_rgba(bg, 0, 0, 64, 64, 0.35f, 0.55f, 0.70f, 1.0f);
	check(cmd_run(&s, "layer.adjustment.photoLook"), "layer.adjustment.photoLook creates adjustment layer");
	int idx = s.doc->active;
	check(s.doc->layers[idx]->kind == LAYER_ADJUSTMENT && s.doc->layers[idx]->adjust.kind == ADJ_PHOTO_LOOK,
		"Active layer is ADJ_PHOTO_LOOK");
	check(!adjust_is_identity(&s.doc->layers[idx]->adjust), "Photo Look starts with Golden Hour look");

	/* Neutral preset is identity */
	Adjust a = s.doc->layers[idx]->adjust;
	adj_look_apply_preset(&a, 0); /* Neutral */
	check(adjust_is_identity(&a), "Neutral Photo Look preset is identity");

	/* Apply Golden Hour preset & verify composite warms up */
	adj_look_apply_preset(&a, 1); /* Golden Hour */
	layer_adjust_set(&s, idx, &a, true);
	float px[4] = { 0.35f, 0.55f, 0.70f, 1.0f };
	adjust_apply(px, 1, &s.doc->layers[idx]->adjust, 1.0f, NULL, 8);
	check(px[0] > 0.35f && px[0] - px[2] > -0.35f, "Golden Hour warms cool blue-gray pixel");

	/* Moody Noir desaturates */
	adj_look_apply_preset(&a, 4); /* Moody Noir */
	layer_adjust_set(&s, idx, &a, true);
	float noir[4] = { 0.80f, 0.25f, 0.15f, 1.0f };
	adjust_apply(noir, 1, &s.doc->layers[idx]->adjust, 1.0f, NULL, 8);
	check(fabsf(noir[0] - noir[1]) < 0.08f, "Moody Noir preset grades vibrant red to monochrome");

	/* Intensity 0% is identity */
	a.look_intensity = 0.0f;
	check(adjust_is_identity(&a), "Photo Look with intensity=0% is identity");

	/* Lightcraft 8-band Color Mixer + Calibration + Spatial Vignette & Grain */
	adj_look_apply_preset(&a, 0);
	a.look_mixer[0][1] = -100.0f; /* Red band saturation -100 */
	float redp[4] = { 0.9f, 0.1f, 0.1f, 1.0f };
	adjust_apply(redp, 1, &a, 1.0f, NULL, 8);
	check(fabsf(redp[0] - redp[1]) < 0.1f, "Lightcraft 8-band Red Mixer desaturates red");

	adj_look_apply_preset(&a, 0);
	a.look_vig_amount = -80.0f;
	float corner[4] = { 0.8f, 0.8f, 0.8f, 1.0f }, center[4] = { 0.8f, 0.8f, 0.8f, 1.0f };
	adj_look_spatial_tile(corner, 0, 0, 1, 1, 100, 100, &a, 1.0f, NULL);
	adj_look_spatial_tile(center, 50, 50, 1, 1, 100, 100, &a, 1.0f, NULL);
	check(corner[0] < center[0] - 0.2f, "Lightcraft Vignette darkens corners while preserving center");

	adj_look_apply_preset(&a, 0);
	a.look_grain_amount = 80.0f;
	float gpx[16 * 4];
	for (int i = 0; i < 16; i++) { gpx[i * 4] = gpx[i * 4 + 1] = gpx[i * 4 + 2] = 0.5f; gpx[i * 4 + 3] = 1.0f; }
	adj_look_spatial_tile(gpx, 10, 10, 4, 4, 100, 100, &a, 1.0f, NULL);
	bool varies = false;
	for (int i = 1; i < 16; i++) if (fabsf(gpx[i * 4] - gpx[0]) > 1e-3f) varies = true;
	check(varies, "Lightcraft Film Grain produces deterministic per-pixel variation");
	session_close_document(&s);
}

int main(void) {
	trace_init();
	printf("test_ux_features:\n");
	test_puppet_and_mesh_warp();
	test_layer_color_tags();
	test_magnetic_lasso();
	test_copy_color_and_match_palette();
	test_photo_look_adjustment();
	printf("test_ux_features: %s\n", g_fail ? "FAIL" : "OK");
	return g_fail ? 1 : 0;
}
