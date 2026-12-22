/* Gate: what an edit of many layers relies on.
 *  1. the live view of an open transform is finished at some point: it does not ask for frames for ever
 *  2. a filter shown from its recipe keeps the layer's transparency, as the computed pixels do
 *  3. a shape moved past the canvas edge and back is the shape that was there, without being drawn again;
 *     one that was cut by the edge is drawn again
 *  4. a selection box finds the layers a pixel by pixel search finds
 *  5. layers that do not fit on the card are drawn soon, and right
 *  6. a layer merged into one below its group is gone from the group's effects too */
#define PC_MEM_TAG MEM_MISC
#include "compose.h"
#include "doc_recipe.h"
#include "engine.h"
#include "filters.h"
#include "io.h"
#include "job.h"
#include "plat.h"
#include "psd_fx.h"
#include "raster_defer.h"
#include "spill.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { VW = 512, VH = 512 };
static int g_checks, g_fail;
static PlatGpu *g_gpu;
static uint32_t g_seed = 7;

static void check(bool ok, const char *msg) {
	g_checks++;
	if (!ok) g_fail++;
	printf("  %-100s %s\n", msg, ok ? "ok" : "FAIL");
}
static int rnd(int n) { g_seed = g_seed * 1664525u + 1013904223u; return (int)((g_seed >> 8) % (uint32_t)n); }

static PlatGpuViewParams view_at(const Session *s, int step) {
	return (PlatGpuViewParams){ .dst_w = VW, .dst_h = VH, .doc_w = s->doc->w, .doc_h = s->doc->h,
		.inv_zoom = (double)step, .bg_argb = 0xFF202020u, .checker_sz = 8 };
}

/* Frames until nothing is asked for any more; -1: still asking after ms. */
static int settle(Session *s, const PlatGpuViewParams *vp, double ms, float *out) {
	uint64_t t0 = plat_ticks();
	for (int n = 1;; n++) {
		if (!compose_gpu_view_frame(g_gpu, &s->cache, s->doc, vp)) return -1;
		if (!compose_gpu_view_behind() && !compose_gpu_view_pending(&s->cache)) return !out || plat_gpu_read_view_rgba(g_gpu, VW, VH, out) ? n : -1;
		if ((double)(plat_ticks() - t0) * 1000.0 > ms * (double)plat_tick_freq()) return -1;
		plat_sleep(1);
	}
}

static double mean_diff(const float *a, const float *b, int *most) {
	double sum = 0;
	*most = 0;
	for (int i = 0; i < VW * VH * 4; i++) {
		if ((i & 3) == 3) continue;
		int e = abs((int)(a[i] * 255.0f + 0.5f) - (int)(b[i] * 255.0f + 0.5f));
		sum += e;
		if (e > *most) *most = e;
	}
	return sum / (VW * VH * 3);
}

/* Smooth colours; a disc of each tile's quarter is see-through when holes. */
static void paint(Session *s, bool holes) {
	cmd_run(s, "layer.new");
	Layer *l = doc_layer_mut(s->doc, s->doc->active);
	for (int ty = 0; ty < (s->doc->h + 255) / 256; ty++) for (int tx = 0; tx < (s->doc->w + 255) / 256; tx++) {
		Tile *t = tile_new((size_t)TILE_SIZE * TILE_SIZE * 4u);
		uint8_t *p = tile_pin_mut(t);
		for (int y = 0; y < TILE_SIZE; y++) for (int x = 0; x < TILE_SIZE; x++, p += 4) {
			double px = tx * 256 + x, py = ty * 256 + y;
			double hx = fmod(px, 1500.0) - 750.0, hy = fmod(py, 1500.0) - 750.0;
			p[0] = (uint8_t)(128 + 100 * sin(px / 170)); p[1] = (uint8_t)(128 + 100 * sin(py / 210)); p[2] = (uint8_t)(128 + 100 * sin((px + py) / 260));
			p[3] = holes && hx * hx + hy * hy < 400.0 * 400.0 ? 0 : 255;
		}
		tile_unpin_mut(t);
		surface_put_tile(&l->pixels, tx, ty, t);
	}
	session_invalidate(s, doc_bounds(s->doc));
	history_push(s, "Paint");
}

static void test_transform_settles(void) {
	Session s = { 0 };
	session_init(&s, (Services){ 0 });
	session_new_document(&s, 2048, 2048, 0, "transform");
	paint(&s, false); paint(&s, true);
	PlatGpuViewParams vp = view_at(&s, 4);
	check(settle(&s, &vp, 20000, NULL) > 0, "transform: the document is drawn");
	static uint32_t tex[64 * 64];
	for (int i = 0; i < 64 * 64; i++) tex[i] = 0xFF3080F0u;
	Rect src = rect_make(300, 300, 900, 900);
	GpuTfLayer gl = { s.doc->layers[s.doc->active]->id, 0, 64, 64, src, src };
	bool ok = compose_gpu_tf_begin(compose_gpu_view_cg(), &gl, 1, tex, 64 * 64);
	int never = 0;
	for (int q = 0; ok && q < 12; q++) {
		float inv[9] = { 1, 0, (float)-(q * 40), 0, 1, (float)-(q * 20), 0, 0, 1 };
		Rect bb = rect_make(300 + q * 40, 300 + q * 20, 900 + q * 40, 900 + q * 20);
		compose_gpu_tf_update(inv, 1.0f, &bb, 1);
		session_invalidate(&s, doc_bounds(s.doc));
		if (settle(&s, &vp, 1500, NULL) < 0) never++;
	}
	check(ok && !compose_gpu_tf_failed() && never == 0, "transform: each of 12 positions is finished, then no more frames are asked for");
	compose_gpu_tf_end();
	session_close_document(&s);
}

static void test_filter_alpha(void) {
	static const struct { FilterKind k; const char *name; float amount, angle; } F[] = {
		{ FILTER_RADIAL_BLUR, "Radial Blur", 15, 0 }, { FILTER_TWIRL, "Twirl", 0, 60 }, { FILTER_PINCH, "Pinch", 60, 0 },
		{ FILTER_SPHERIZE, "Spherize", 60, 0 } };
	float *a = malloc(sizeof(float) * VW * VH * 4), *b = malloc(sizeof(float) * VW * VH * 4), *c = malloc(sizeof(float) * VW * VH * 4);
	for (int i = 0; i < (int)(sizeof F / sizeof *F); i++) {
		Session s = { 0 };
		session_init(&s, (Services){ 0 });
		session_new_document(&s, 4096, 4096, 0, "alpha");
		paint(&s, true);
		PlatGpuViewParams vp = view_at(&s, 8);
		bool ok = settle(&s, &vp, 20000, c) > 0;
		FilterExParams p;
		filter_ex_defaults(F[i].k, &p);
		if (F[i].amount > 0) p.base.amount = F[i].amount;
		if (F[i].angle > 0) p.angle = F[i].angle;
		int64_t made = trace_counter_total(C_RECIPE_MISS);
		ok = engine_filter_apply(&s, &p, true, NULL, 0) && ok;
		defer_fill_stop();
		ok = settle(&s, &vp, 20000, a) > 0 && ok;
		trace_frame_end();
		made = trace_counter_total(C_RECIPE_MISS) - made;
		surface_realize(&s.doc->layers[s.doc->active]->pixels);
		session_pixels_poll(&s);
		ok = settle(&s, &vp, 20000, b) > 0 && ok;
		int most, most2;
		double off = mean_diff(a, b, &most), does = mean_diff(c, b, &most2);
		char m[160];
		snprintf(m, sizeof m, "%s on a layer with holes: preview off by %.2f, the filter itself changes %.2f, made %d", F[i].name, off, does, (int)made);
		check(ok && made > 0 && off < 2.5 && off < does * 0.6, m);
		session_close_document(&s);
	}
	free(a); free(b); free(c);
}

static int64_t rect_area(Rect r) { return (int64_t)rect_w(r) * rect_h(r); }
static uint64_t surface_sum(const Surface *f, Rect r) {
	float *px = xmalloc((size_t)rect_area(r) * 4 * sizeof(float));
	surface_read_rgba_region(f, r, px);
	uint64_t h = 1469598103934665603ull;
	for (size_t i = 0; i < (size_t)rect_area(r) * 4; i++) h = (h ^ (uint64_t)(px[i] * 255.0f + 0.5f)) * 1099511628211ull;
	xfree(px);
	return h;
}

static void drag_by(Session *s, int dx, int dy) {
	session_set_tool(s, TOOL_MOVE);
	s->move_auto_select = false;
	tool_down(s, 500, 500, 1.0f, 0);
	tool_move(s, 500 + dx, 500 + dy, 1.0f, 0);
	tool_up(s, 500 + dx, 500 + dy, 0);
}

static void test_shape_moves(void) {
	for (int cut = 0; cut < 2; cut++) {
		Session s = { 0 };
		session_init(&s, (Services){ 0 });
		session_new_document(&s, 1000, 1000, 0, "shape");
		ShapeData sd = { .refs = 1, .kind = SHAPE_ELLIPSE, .x = cut ? -80.0f : 300.0f, .y = 320, .w = 260, .h = 180, .fill_kind = 1, .fill_rgb = { 1, 0.3f, 0.1f, 1 } };
		check(layer_new_shape(&s, &sd, "Ellipse"), "a shape layer is made");
		Rect home = rect_make(280, 300, 600, 520);
		uint64_t whole = surface_sum(&s.doc->layers[s.doc->active]->pixels, home);
		if (!cut) {
			drag_by(&s, -450, 30); /* mostly past the left edge */
			drag_by(&s, -20, -400);
			drag_by(&s, 470, 370);
			const Layer *l = s.doc->layers[s.doc->active];
			check(l->shape->x == 300.0f && l->shape->whole_ver == l->pixels.ver, "a shape moved out and back was kept, not drawn again");
			check(surface_sum(&l->pixels, home) == whole, "and all of it is there");
		} else {
			drag_by(&s, 380, 0);
			const Layer *l = s.doc->layers[s.doc->active];
			ShapeData ref = sd;
			ref.x = 300.0f;
			layer_new_shape(&s, &ref, "As if new");
			const Layer *n = s.doc->layers[s.doc->active];
			check(l != n && surface_sum(&n->pixels, home) == surface_sum(&s.doc->layers[s.doc->active - 1]->pixels, home), "a shape the edge had cut is whole after it is moved in");
		}
		session_close_document(&s);
	}
}

/* By every pixel: 0 nothing of it in the box, 1 some, 2 all. */
static int seen_in(const Layer *l, Rect box, Rect doc) {
	Rect all = rect_make(doc.x0 - 300, doc.y0 - 300, doc.x1 + 300, doc.y1 + 300);
	float *px = xmalloc((size_t)rect_area(all) * 4 * sizeof(float));
	surface_read_rgba_region(&l->pixels, rect_make(all.x0 - l->ox, all.y0 - l->oy, all.x1 - l->ox, all.y1 - l->oy), px);
	Rect b = { 0, 0, 0, 0 };
	for (int y = all.y0; y < all.y1; y++) for (int x = all.x0; x < all.x1; x++)
		if (px[((size_t)(y - all.y0) * (size_t)rect_w(all) + (size_t)(x - all.x0)) * 4 + 3] > 0) b = rect_union(b, rect_make(x, y, x + 1, y + 1));
	xfree(px);
	Rect in = rect_isect(b, box);
	return rect_is_empty(b) || rect_is_empty(in) ? 0 : memcmp(&in, &b, sizeof b) ? 1 : 2;
}

static void test_select_box(void) {
	Session s = { 0 };
	session_init(&s, (Services){ 0 });
	session_new_document(&s, 700, 700, 0, "box");
	for (int i = 0; i < 24; i++) {
		cmd_run(&s, "layer.new");
		Layer *l = doc_layer_mut(s.doc, s.doc->active);
		int x = rnd(620), y = rnd(620), w = 1 + rnd(i % 3 ? 160 : 3), h = 1 + rnd(i % 3 ? 160 : 3); /* some fall between the samples of the small copy */
		surface_fill_rect(&l->pixels, rect_xywh(x, y, w, h), (float[4]){ 1, 0, 0, 1 });
		for (int k = 0; i % 2 && k < l->pixels.cap; k++) if (l->pixels.slots[k].t) (void)tile_mini(l->pixels.slots[k].t);
	}
	int bad = 0, some = 0;
	for (int q = 0; q < 40; q++) {
		int x = rnd(600), y = rnd(600);
		Rect box = rect_xywh(x, y, 1 + rnd(400), 1 + rnd(400));
		bool whole = q & 1;
		int want = 0, got = layer_select_in_rect(&s, box, false, false, whole);
		for (int i = 0; i < s.doc->nlayers; i++) {
			const Layer *l = s.doc->layers[i];
			if (l->is_background) continue;
			int in = seen_in(l, box, doc_bounds(s.doc));
			bool sel = whole ? in == 2 : in > 0;
			want += sel;
			if (got > 0 && sel != l->selected) bad++;
		}
		bad += want != got;
		some += got > 0;
	}
	char m[120];
	snprintf(m, sizeof m, "40 selection boxes against a search of every pixel: %d wrong, %d with layers in them", bad, some);
	check(bad == 0 && some > 15, m);
	session_close_document(&s);
}

static void test_card_too_small(void) {
	Session s = { 0 };
	session_init(&s, (Services){ 0 });
	session_new_document(&s, 512, 512, 0, "route");
	for (int i = 0; i < 6; i++) paint(&s, true);
	int prefix = -1, uniq = 0;
	size_t need = compose_gpu_census(s.doc, &uniq);
	GpuRoute big = compose_gpu_choose_route(s.doc, (uint64_t)need * 64, &prefix), small = compose_gpu_choose_route(s.doc, (uint64_t)need, &prefix);
	check(big == GPU_ROUTE_FULL && small == GPU_ROUTE_PARTIAL && prefix > 0, "layers that do not fit on the card: the lower ones come from the processor");
	session_close_document(&s);
}

static void test_merge_out_of_group(void) {
	Session s = { 0 };
	session_init(&s, (Services){ 0 });
	session_new_document(&s, 900, 600, 0, "merge");
	static const int X[3] = { 20, 600, 40 }; /* below the group, then two in it: the lower one far to the right */
	uint64_t gid = next_id();
	for (int i = 0; i < 4; i++) {
		Layer l;
		layer_init(&l, s.doc, i < 3 ? "Layer" : "Group");
		if (i < 3) surface_fill_rect(&l.pixels, rect_xywh(X[i], 100, 150, 150), (float[4]){ 1, 0, 0, 1 });
		else {
			Fx fx = { 0 };
			fx.on = true; fx.n = 1; fx.e[0] = fx_effect_default(FX_DROP_SHADOW); fx.e[0].enabled = true;
			l.kind = LAYER_GROUP; l.id = gid; l.blend = BLEND_NORMAL;
			layer_fx_assign(&l, &fx);
		}
		l.parent_id = i == 1 || i == 2 ? gid : 0;
		doc_insert_layer(s.doc, s.doc->nlayers, &l);
	}
	int g = s.doc->nlayers - 1;
	layer_rebuild_fx(s.doc, doc_layer_mut(s.doc, g));
	Rect before = layer_fx_bounds(s.doc->layers[g]);
	layer_select(&s, g - 2);
	bool ran = cmd_run(&s, "layer.mergeDown");
	Rect after = layer_fx_bounds(s.doc->layers[g - 1]);
	check(ran && s.doc->nlayers == g && before.x1 > 600 && after.x1 > 0 && after.x1 <= 512, "a layer merged out of a group: the group's shadow no longer has it");
	session_close_document(&s);
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	par_init(); trace_init(); io_init(); spill_set_ui_thread();
	trace_set_enabled(true);
	test_shape_moves();
	test_select_box();
	test_card_too_small();
	test_merge_out_of_group();
	g_gpu = plat_gpu_create();
	if (g_gpu) {
		test_transform_settles();
		test_filter_alpha();
		compose_gpu_view_drop();
		plat_gpu_destroy(g_gpu);
	} else printf("  no D3D11 GPU: the live view is not checked\n");
	printf("\ntest_edit_core: %d checks, %d failed\n", g_checks, g_fail);
	return g_fail ? 1 : 0;
}
