/* Regression gate for perf/runtime-speed review fixes:
 * 1. Group isolated compose / drop shadow after dragging a layer into a group on >32-layer docs.
 * 2. Merge Down inside a group preserves both layers' pixels.
 * 3. Photo Look defringe stays exact (skips 33^3 3D LUT). */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "compose.h"
#include "adjust.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static int fail(const char *msg) {
	fprintf(stderr, "FAIL: %s\n", msg);
	return 1;
}

static void fill_box(Layer *l, int x0, int y0, int x1, int y1, float r, float g, float b) {
	float c[4] = { r, g, b, 1.0f };
	for (int y = y0; y < y1; y++)
		for (int x = x0; x < x1; x++)
			surface_write_pixel(&l->pixels, x, y, c);
}

static int test_group_shadow_45_layers(void) {
	Session s;
	session_init(&s, (Services){ 0 });
	session_set_document(&s, doc_new(128, 128, MODE_RGB, SAMPLE_U8, NULL, "grp45"), "grp45");
	Document *d = s.doc;

	/* Add 42 extra layers so d->nlayers > 32 (activates CSR child index). */
	for (int i = 0; i < 42; i++) {
		Layer l;
		layer_init(&l, d, "pad");
		d->active = doc_insert_layer(d, d->nlayers, &l);
	}
	float *tmp = xmalloc(128 * 128 * 4 * sizeof(float));

	/* Create a group with a Drop Shadow FX. */
	Layer g;
	layer_init(&g, d, "G");
	g.kind = LAYER_GROUP;
	g.blend = BLEND_PASS_THROUGH;
	Fx fx = { 0 };
	fx.on = true;
	fx.n = 1;
	fx.e[0].kind = FX_DROP_SHADOW;
	fx.e[0].enabled = true;
	fx.e[0].blend = BLEND_NORMAL;
	fx.e[0].opacity = 1.0f;
	fx.e[0].angle = 135.0f;
	fx.e[0].distance = 10.0f;
	fx.e[0].size = 4.0f;
	layer_fx_assign(&g, &fx);
	int gi = doc_insert_layer(d, d->nlayers, &g);

	/* Create a painted layer outside the group, then move it into the group. */
	Layer child;
	layer_init(&child, d, "C");
	fill_box(&child, 32, 32, 64, 64, 1.0f, 0.0f, 0.0f);
	int ci = doc_insert_layer(d, d->nlayers, &child);
	/* Prime the thread-local child index now: the move keeps the layer count, so only a refresh
	 * (not the count check in compose_kids_get) can notice that the tree changed. */
	compose_region(d, rect_make(0, 0, 128, 128), tmp);
	layer_move_into_group(&s, ci, gi);

	/* Find group index after move and verify isolated compose + FX shadow are non-empty. */
	int g_now = -1;
	for (int i = 0; i < d->nlayers; i++) if (d->layers[i]->kind == LAYER_GROUP) { g_now = i; break; }
	if (g_now < 0) { xfree(tmp); session_close_document(&s); return fail("group lost after move"); }
	compose_group_tile_isolated(d, d->layers[g_now], rect_make(0, 0, 128, 128), tmp);
	float a_center = tmp[(48 * 128 + 48) * 4 + 3];
	if (a_center < 0.9f) { xfree(tmp); session_close_document(&s); return fail("compose_group_tile_isolated empty on >32 layers"); }

	const FxStack *st = d->layers[g_now]->fx_stack;
	if (!st || st->next <= 0 || rect_is_empty(surface_tile_bounds(&st->ext[0].pixels))) {
		xfree(tmp); session_close_document(&s); return fail("group drop shadow vanished on >32 layers");
	}
	xfree(tmp);
	session_close_document(&s);
	return 0;
}

static int test_merge_down_in_group(void) {
	Session s;
	session_init(&s, (Services){ 0 });
	session_set_document(&s, doc_new(64, 64, MODE_RGB, SAMPLE_U8, NULL, "mdgrp"), "mdgrp");
	Document *d = s.doc;

	Layer g;
	layer_init(&g, d, "G");
	g.kind = LAYER_GROUP;
	int gi = doc_insert_layer(d, d->nlayers, &g);
	uint64_t gid = d->layers[gi]->id;

	Layer lo, hi;
	layer_init(&lo, d, "Lo"); lo.parent_id = gid;
	fill_box(&lo, 4, 4, 24, 24, 0.0f, 1.0f, 0.0f);
	doc_insert_layer(d, d->nlayers, &lo);

	layer_init(&hi, d, "Hi"); hi.parent_id = gid;
	fill_box(&hi, 32, 32, 52, 52, 0.0f, 0.0f, 1.0f);
	d->active = doc_insert_layer(d, d->nlayers, &hi);

	if (!cmd_run(&s, "layer.mergeDown")) { session_close_document(&s); return fail("mergeDown failed"); }
	const Layer *merged = doc_active(d);
	float p_lo[4], p_hi[4];
	surface_read_rgba(&merged->pixels, 10, 10, p_lo);
	surface_read_rgba(&merged->pixels, 40, 40, p_hi);
	if (p_lo[1] < 0.9f || p_lo[3] < 0.9f) { session_close_document(&s); return fail("mergeDown inside group erased lower layer"); }
	if (p_hi[2] < 0.9f || p_hi[3] < 0.9f) { session_close_document(&s); return fail("mergeDown inside group erased upper layer"); }
	session_close_document(&s);
	return 0;
}

static int test_look_defringe_exact(void) {
	Adjust a = { 0 };
	a.kind = ADJ_PHOTO_LOOK;
	adj_look_init_defaults(&a);
	a.look_def_purple = 100.0f;
	a.look_def_purple_lo = 30.0f;
	a.look_def_purple_hi = 70.0f;

	const int N = 4096;
	float *buf = xmalloc((size_t)N * 4 * sizeof(float));
	for (int i = 0; i < N; i++) {
		buf[i * 4 + 0] = (float)(i & 63) / 63.0f;
		buf[i * 4 + 1] = (float)((i >> 6) & 63) / 63.0f;
		buf[i * 4 + 2] = 0.85f;
		buf[i * 4 + 3] = 1.0f;
	}
	float *ref = xmalloc((size_t)N * 4 * sizeof(float));
	memcpy(ref, buf, (size_t)N * 4 * sizeof(float));

	adj_look_buf(buf, N, &a, 1.0f, NULL);
	for (int i = 0; i < N; i++) adj_look_buf(ref + i * 4, 1, &a, 1.0f, NULL);

	float worst = 0.0f;
	for (int i = 0; i < N * 4; i++) {
		float e = fabsf(buf[i] - ref[i]);
		if (e > worst) worst = e;
	}
	xfree(buf);
	xfree(ref);
	if (worst > 1e-4f) return fail("defringe 4096-px run diverged from exact 1-px evaluation");
	return 0;
}

int main(void) {
	trace_init();
	if (test_group_shadow_45_layers() != 0) return 1;
	if (test_merge_down_in_group() != 0) return 1;
	if (test_look_defringe_exact() != 0) return 1;
	printf("test_perf_review: OK\n");
	return 0;
}
