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
	session_close_document(&s);
}

int main(void) {
	trace_init();
	printf("test_ux_features:\n");
	test_puppet_and_mesh_warp();
	test_layer_color_tags();
	test_magnetic_lasso();
	test_copy_color_and_match_palette();
	printf("test_ux_features: %s\n", g_fail ? "FAIL" : "OK");
	return g_fail ? 1 : 0;
}
