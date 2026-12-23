/* Gate: a layer drawn from its recipe while its pixels are computed (doc_recipe.h, compose_gpu_recipe.c).
 *  1. zoomed out, the picture made from the recipe is close to the one made from the real pixels, at every step
 *  2. the real pixels replace it by themselves, and are what a composer that never saw a recipe draws
 *  3. moved, masked, clipped and grouped layers, undo, and a second command on top
 *  4. an edit made while the compose worker draws the document before it is not lost
 *  5. a full cache refuses instead of overwriting what the same dispatch uses; what does not fit falls back */
#define PC_MEM_TAG MEM_MISC
#include "compose.h"
#include "compose_gpu_recipe.h"
#include "compose_view_tiles.h"
#include "doc_recipe.h"
#include "engine.h"
#include "filters.h"
#include "io.h"
#include "job.h"
#include "ops_vector.h"
#include "plat.h"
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

static void check(bool ok, const char *msg) {
	g_checks++;
	if (!ok) g_fail++;
	printf("  %-88s %s\n", msg, ok ? "ok" : "FAIL");
}

static Tile *pattern_tile(int k) {
	Tile *t = tile_new((size_t)TILE_SIZE * TILE_SIZE * 4u);
	uint8_t *p = tile_pin_mut(t);
	for (int y = 0; y < TILE_SIZE; y++) for (int x = 0; x < TILE_SIZE; x++) {
		uint8_t *o = p + ((size_t)y * TILE_SIZE + (size_t)x) * 4u;
		o[0] = (uint8_t)(x / 2 + k * 9); o[1] = (uint8_t)(y / 2 + k * 5); o[2] = (uint8_t)(((x ^ y) & 64) ? 200 : 60);
		o[3] = k % 4 == 0 ? (uint8_t)(120 + x / 3) : 255;
	}
	tile_unpin_mut(t);
	return t;
}

static void add_layer(Session *s, int k0) {
	cmd_run(s, "layer.new");
	Layer *l = doc_layer_mut(s->doc, s->doc->active);
	Tile *pat[12];
	for (int i = 0; i < 12; i++) pat[i] = pattern_tile(i + k0);
	int nx = (s->doc->w + 255) / 256, ny = (s->doc->h + 255) / 256;
	for (int y = 0; y < ny; y++) for (int x = 0; x < nx; x++) {
		if ((x * 5 + y * 3 + k0) % 13 == 0) continue; /* holes */
		Tile *t = pat[(x * 3 + y * 5) % 12];
		tile_retain(t);
		surface_put_tile(&l->pixels, x, y, t);
	}
	for (int i = 0; i < 12; i++) tile_release(pat[i]);
	session_invalidate(s, doc_bounds(s->doc));
	history_push(s, "Pattern");
}

static void open_doc(Session *s, int size, int nlayers) {
	session_init(s, (Services){ 0 });
	session_new_document(s, size, size, 0, "recipe");
	for (int i = 0; i < nlayers; i++) add_layer(s, i * 4);
}

static PlatGpuViewParams view_at(const Session *s, int step, double pan) {
	return (PlatGpuViewParams){ .dst_w = VW, .dst_h = VH, .doc_w = s->doc->w, .doc_h = s->doc->h, .pan_x = pan, .pan_y = pan,
		.inv_zoom = (double)step, .bg_argb = 0xFF202020u, .checker_sz = 8 };
}

/* Draw until nothing on screen is missing. */
static bool settle(Session *s, const PlatGpuViewParams *vp, float *out) {
	uint64_t t0 = plat_ticks();
	do {
		if (!compose_gpu_view_frame(g_gpu, &s->cache, s->doc, vp)) return false;
		if (!compose_gpu_view_behind() && !compose_gpu_view_pending(&s->cache)) break;
		plat_sleep(1);
	} while (plat_ticks() - t0 < 20u * plat_tick_freq());
	return !compose_gpu_view_behind() && (!out || plat_gpu_read_view_rgba(g_gpu, VW, VH, out));
}

typedef struct { double mean; int max; } Diff; /* in 1/255 */
static Diff diff_of(const float *a, const float *b) {
	Diff d = { 0, 0 };
	for (int i = 0; i < VW * VH * 4; i++) {
		if ((i & 3) == 3) continue;
		int e = abs((int)(a[i] * 255.0f + 0.5f) - (int)(b[i] * 255.0f + 0.5f));
		d.mean += e;
		if (e > d.max) d.max = e;
	}
	d.mean /= VW * VH * 3;
	return d;
}

static void realize_all(Session *s) {
	int64_t n = tile_mini_refined();
	for (int i = 0; i < s->doc->nlayers; i++) surface_realize(&s->doc->layers[i]->pixels);
	if (tile_mini_refined() != n) cache_invalidate_all(&s->cache); /* app_rough_view_poll */
}

/* A composer that starts from nothing. */
static bool fresh(Session *s, const PlatGpuViewParams *vp, float *out) {
	compose_gpu_view_drop();
	return settle(s, vp, out);
}

enum { OP_INVERT, OP_LEVELS, OP_FILL, OP_BLUR4, OP_BLUR20, OP_BLUR60, OP_WARP, OP_WARP4, OP_CHAIN, OP_COUNT };
static const char *OP_NAME[] = { "Invert", "Levels", "Fill", "Blur 4", "Blur 20", "Blur 60", "Transform", "4 in a row", "Chain of 5" };
static void blur(Session *s, float r) {
	FilterExParams f = { .base = { .kind = FILTER_GAUSSIAN_BLUR, .radius = r } };
	engine_filter_apply(s, &f, true, NULL, 0);
}
static void run_op(Session *s, int op) {
	Adjust a = adjust_default(ADJ_LEVELS);
	a.levels[0].gamma = 1.5f; a.levels[0].in_black = 0.1f;
	switch (op) {
	case OP_INVERT: cmd_run(s, "image.adjustments.invert"); break;
	case OP_LEVELS: engine_adjust_pixels(s, &a, "Levels", NULL, 0); break;
	case OP_FILL: engine_fill_advanced(s, 2, (float[4]){ 0.2f, 0.5f, 0.9f, 1.0f }, 0.5f, BLEND_MULTIPLY, false, 1.0f, 0.0f); break;
	case OP_BLUR4: blur(s, 4.0f); break;
	case OP_BLUR20: blur(s, 20.0f); break;
	case OP_BLUR60: blur(s, 60.0f); break;
	case OP_WARP: {
		double c = cos(0.15) * 0.8, n = sin(0.15) * 0.8, m = s->doc->w * 0.5;
		Homography h = { { c, -n, m - c * m + n * m, n, c, m - n * m - c * m, 0, 0, 1 } };
		engine_transform_warp_layer(s->doc, doc_layer_mut(s->doc, s->doc->active), &h, INTERP_BILINEAR, false, NULL);
		session_invalidate(s, doc_bounds(s->doc));
		history_push(s, "Transform");
		break;
	}
	case OP_WARP4: for (int i = 0; i < 4; i++) run_op(s, OP_WARP); break; /* one matrix for the card, else it has no room for them */
	default: run_op(s, OP_BLUR4); defer_fill_stop(); run_op(s, OP_LEVELS); run_op(s, OP_WARP); defer_fill_stop(); run_op(s, OP_INVERT); run_op(s, OP_FILL); break;
	}
	defer_fill_stop(); /* the pixels stay to be computed for as long as the test wants */
}

static float *g_a, *g_b, *g_c;

/* The picture from the recipe, then the one that takes its place, then the one of a composer without either. */
static void one_op(int op, int step, int nlayers) {
	Session s = { 0 };
	open_doc(&s, step >= 16 ? 8192 : 6144, nlayers); /* a smaller layer is blurred at once */
	PlatGpuViewParams vp = view_at(&s, step, 0);
	bool ok = settle(&s, &vp, NULL);
	trace_frame_end();
	int64_t made = trace_counter_total(C_RECIPE_MISS);
	run_op(&s, op);
	const Layer *l = s.doc->layers[s.doc->active];
	LayerRecipe *r = layer_recipe_hold(l);
	bool cheap = op == OP_INVERT || op == OP_LEVELS, brief = r && r->brief, held = r != NULL;
	layer_recipe_release(r);
	ok = settle(&s, &vp, g_a) && ok;
	trace_frame_end();
	made = trace_counter_total(C_RECIPE_MISS) - made;
	bool waits = layer_pixels_wait(l);
	realize_all(&s);
	bool redrawn = session_pixels_poll(&s);
	ok = settle(&s, &vp, g_b) && fresh(&s, &vp, g_c) && ok;
	Diff near = diff_of(g_a, g_b), same = diff_of(g_b, g_c);
	bool used = made > 0;
	/* The pattern's edges lie on multiples of 16, where one sample in 16 falls on one side or on the other: the worst
	 * there is at 1/16. Closer in the real picture is a mean of the pixels, the recipe's a sample. Invert and Levels: of the
	 * mean, not the mean of them, a rounding step apart. */
	static const double LIM[OP_COUNT][2] = { { 0.1, 0.6 }, { 2, 0.6 }, { 1, 0.5 }, { 3, 12 }, { 1, 7 }, { 1, 3 }, { 4, 6 }, { 6, 8 }, { 4, 6 } };
	double lim = LIM[op][step >= 16];
	char m[200];
	snprintf(m, sizeof m, "1/%-2d %-10s %d layer(s): from the recipe %d, mean diff %.2f, max %d%s", step, OP_NAME[op], nlayers, (int)made, near.mean, near.max, ok ? "" : " (NOT DRAWN)");
	check(ok && near.mean < lim && (cheap || (brief && step < 16 && nlayers > 8) || (held && used && (waits || brief))), m);
	snprintf(m, sizeof m, "     then the real pixels: redrawn %d, against a fresh composer max %d", redrawn, same.max);
	check((!used || redrawn) && same.max == 0 && l->recipe == NULL, m);
	session_close_document(&s);
}

static void test_ops(void) {
	printf("\n1-2. the recipe's picture and the real one\n");
	for (int op = 0; op < OP_COUNT; op++) for (int step = op == OP_WARP4 ? 8 : 4; step <= 16; step *= 2) one_op(op, step, 1); /* four times smaller: off the view at 1/4 */
	one_op(OP_BLUR20, 4, 11); /* many layers: canvas tiles, not whole view tiles */
	one_op(OP_WARP, 8, 11);
	one_op(OP_CHAIN, 4, 11);
}

/* A layer the recipe belongs to, in the ways a document uses layers. */
static void one_use(const char *name, void (*prepare)(Session *), void (*after)(Session *), int step) {
	Session s = { 0 };
	open_doc(&s, 6144, 2);
	if (prepare) prepare(&s);
	PlatGpuViewParams vp = view_at(&s, step, 0);
	bool ok = settle(&s, &vp, NULL);
	run_op(&s, OP_BLUR20);
	if (after) after(&s);
	defer_fill_stop();
	ok = settle(&s, &vp, g_a) && ok;
	realize_all(&s);
	session_pixels_poll(&s);
	ok = settle(&s, &vp, g_b) && fresh(&s, &vp, g_c) && ok;
	Diff near = diff_of(g_a, g_b), same = diff_of(g_b, g_c);
	char m[200];
	snprintf(m, sizeof m, "1/%d %s: mean diff %.2f, then against a fresh composer max %d", step, name, near.mean, same.max);
	check(ok && near.mean < 3.5 && same.max == 0, m);
	session_close_document(&s);
}

static void use_mask(Session *s) {
	Layer *l = doc_layer_mut(s->doc, s->doc->active);
	float v = 0.0f;
	surface_init(&l->mask, pf_make(MODE_GRAYSCALE, SAMPLE_U8, false), (float[MAX_CHANNELS]){ 1.0f });
	l->has_mask = l->mask_enabled = true;
	surface_fill_rect(&l->mask, rect_make(700, 300, 2500, 2100), &v);
	session_invalidate(s, doc_bounds(s->doc));
}
static void move_by(Session *s, int dx, int dy) {
	Layer *l = doc_layer_mut(s->doc, s->doc->active);
	l->ox += dx; l->oy += dy;
	session_invalidate(s, doc_bounds(s->doc));
}
static void use_move(Session *s) { move_by(s, 512, -256); }
static void use_shift(Session *s) { move_by(s, 137, 61); }
static void use_clip(Session *s) { doc_layer_mut(s->doc, s->doc->active)->clipped = true; session_invalidate(s, doc_bounds(s->doc)); }
static void use_group(Session *s) { cmd_run(s, "layer.group_layers"); s->doc->active = s->doc->nlayers - 2; session_invalidate(s, doc_bounds(s->doc)); }
static void use_second(Session *s) { run_op(s, OP_INVERT); }
static void use_opacity(Session *s) { Layer *l = doc_layer_mut(s->doc, s->doc->active); l->opacity = 0.4f; l->blend = BLEND_SCREEN; session_invalidate(s, doc_bounds(s->doc)); }

static void test_uses(void) {
	printf("\n3. layers with a recipe, used in other ways\n");
	for (int step = 4; step <= 8; step *= 2) {
		one_use("masked", use_mask, NULL, step);
		one_use("moved by whole tiles", NULL, use_move, step);
		one_use("moved by 137, 61", NULL, use_shift, step);
		one_use("clipped to the one below", use_clip, NULL, step);
		one_use("in a group", use_group, NULL, step);
		one_use("inverted afterwards", NULL, use_second, step);
		one_use("another opacity and blend mode", NULL, use_opacity, step);
	}
	Session s = { 0 };
	open_doc(&s, 6144, 1);
	PlatGpuViewParams vp = view_at(&s, 8, 0);
	bool ok = settle(&s, &vp, g_a);
	run_op(&s, OP_BLUR60);
	ok = settle(&s, &vp, g_b) && ok;
	int moved = diff_of(g_a, g_b).max;
	ok = history_undo(&s) && ok;
	session_pixels_poll(&s);
	ok = settle(&s, &vp, g_c) && ok;
	check(ok && moved > 20 && diff_of(g_a, g_c).max == 0, "undo while the pixels are not there: exactly the picture before");
	ok = history_redo(&s);
	ok = settle(&s, &vp, g_c) && ok;
	check(ok && diff_of(g_b, g_c).max == 0, "redo: exactly the recipe's picture");
	session_close_document(&s);
}

static void paint_box(Session *s, int k) {
	Layer *l = doc_layer_mut(s->doc, s->doc->active);
	int x = (k * 733) % (s->doc->w - 400), y = (k * 1291) % (s->doc->h - 400);
	Rect r = rect_make(x, y, x + 400, y + 400);
	surface_fill_rect(&l->pixels, r, (float[4]){ (float)(k % 7) / 7.0f, (float)(k % 5) / 5.0f, (float)(k % 3) / 3.0f, 1.0f });
	session_invalidate(s, r);
}

/* Edits come faster than the worker composes: each must be on screen in the end. One level of rounding is allowed: an
 * edit high up starts from the kept picture of the layers below, which has 8 bits. */
static void test_edits_during_compose(void) {
	printf("\n4. edits while the worker composes an older document\n");
	for (int step = 1; step <= 16; step *= 4) for (int nl = 1; nl <= 40; nl += 39) {
		Session s = { 0 };
		open_doc(&s, 4096, nl);
		PlatGpuViewParams vp = view_at(&s, step, step == 1 ? 1000 : 0);
		bool ok = settle(&s, &vp, NULL);
		int lost = 0;
		for (int round = 0; round < 12; round++) {
			for (int k = 0; k < 6; k++) {
				paint_box(&s, round * 6 + k);
				ok = compose_gpu_view_frame(g_gpu, &s.cache, s.doc, &vp) && ok;
				if (k & 1) plat_sleep(1);
			}
			ok = settle(&s, &vp, g_a) && ok;
			if (round % 4 == 3) { ok = fresh(&s, &vp, g_b) && ok; if (diff_of(g_a, g_b).max > 1) lost++; }
			else if (round % 4 == 2) { compose_gpu_view_whole(); }
		}
		char m[160];
		snprintf(m, sizeof m, "1/%d, %d layer(s), 72 edits: %d of 3 looks differ from a fresh composer", step, nl, lost);
		check(ok && lost == 0, m);
		session_close_document(&s);
	}
}

static void test_cache(void) {
	printf("\n5. the cache\n");
	PlatGpuRes *res = plat_gpu_res_create(g_gpu);
	GpuLutSlot *luts = (GpuLutSlot *)pc_calloc(CG_LUT_SLOTS, sizeof(GpuLutSlot), MEM_CACHE);
	GpuRecipeCache *rc = gpu_recipe_cache_create(4);
	Session s = { 0 };
	open_doc(&s, 8192, 1);
	run_op(&s, OP_BLUR20);
	LayerRecipe *r = layer_recipe_hold(s.doc->layers[s.doc->active]);
	uint32_t b[6], sl[6];
	int got = 0;
	gpu_recipe_batch(rc);
	for (int i = 0; i < 6; i++) got += gpu_recipe_view_tile(rc, res, luts, 1, r, 0, 0, i, 0, 4, false, &b[i], &sl[i]);
	check(r != NULL && got == 4 && gpu_recipe_cache_used(rc) == 4, "4 slots, 6 tiles in one dispatch: 4 made, 2 refused, none overwritten");
	uint32_t b2, s2;
	bool hit = gpu_recipe_view_tile(rc, res, luts, 1, r, 0, 0, 2, 0, 4, false, &b2, &s2);
	check(hit && b2 == b[2] && s2 == sl[2], "asked again: the same slot");
	gpu_recipe_batch(rc);
	got = 0;
	for (int i = 4; i < 6; i++) got += gpu_recipe_view_tile(rc, res, luts, 1, r, 0, 0, i, 0, 4, false, &b[i], &sl[i]);
	check(got == 2 && gpu_recipe_cache_used(rc) == 4, "the next dispatch: old slots are used again");
	check(!gpu_recipe_view_tile(rc, res, luts, 1, r, 0, 0, 0, 0, 2, false, &b2, &s2), "closer than 1/4: refused, the small copies are too coarse");
	layer_recipe_release(r);
	gpu_recipe_cache_destroy(rc, res);
	pc_free(luts);
	plat_gpu_res_destroy(res);
	session_close_document(&s);
}

/* A blur over a whole large layer: its tiles are made later, each from the same shared pixels. Every tile holds a
 * slope to the right, and the blur of a slope is that slope: at a tile's centre nothing may change. */
static void test_large_blur(void) {
	enum { SIDE = 6144, KINDS = 12 };
	Session s = { 0 };
	session_init(&s, (Services){ 0 });
	session_new_document(&s, SIDE, SIDE, 0, "large");
	cmd_run(&s, "layer.new");
	Layer *l = doc_layer_mut(s.doc, s.doc->active);
	Tile *kinds[KINDS];
	for (int k = 0; k < KINDS; k++) {
		kinds[k] = tile_new((size_t)TILE_SIZE * TILE_SIZE * 4);
		uint8_t *p = tile_pin_mut(kinds[k]);
		for (int i = 0; i < TILE_SIZE * TILE_SIZE; i++) { p[i * 4] = (uint8_t)((i % TILE_SIZE) / 2 + k * 9); p[i * 4 + 1] = 40; p[i * 4 + 2] = 90; p[i * 4 + 3] = 255; }
		tile_unpin_mut(kinds[k]);
	}
	for (int y = 0; y < SIDE / TILE_SIZE; y++) for (int x = 0; x < SIDE / TILE_SIZE; x++) {
		Tile *t = kinds[(x * 3 + y * 5) % KINDS];
		tile_retain(t);
		surface_put_tile(&l->pixels, x, y, t);
	}
	for (int k = 0; k < KINDS; k++) tile_release(kinds[k]);
	history_push(&s, "pixels");
	FilterExParams f = { .base = { .kind = FILTER_GAUSSIAN_BLUR, .radius = 4.0f } };
	engine_filter_apply(&s, &f, true, NULL, 0);
	const Layer *a = s.doc->layers[s.doc->active];
	int wrong = 0, n = 0;
	for (int y = 0; y < SIDE / TILE_SIZE; y++) for (int x = 0; x < SIDE / TILE_SIZE; x++, n++) {
		float q[4];
		int cx = x * TILE_SIZE + TILE_SIZE / 2, cy = y * TILE_SIZE + TILE_SIZE / 2;
		surface_read_rgba_region(&a->pixels, rect_make(cx, cy, cx + 1, cy + 1), q);
		wrong += abs((int)(q[0] * 255.0f + 0.5f) - (TILE_SIZE / 4 + (x * 3 + y * 5) % KINDS * 9)) > 2;
	}
	char msg[96];
	snprintf(msg, sizeof msg, "blur of a whole %d x %d layer: %d of %d tile centres wrong", SIDE, SIDE, wrong, n);
	check(wrong == 0, msg);
	session_close_document(&s);
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	par_init(); trace_init(); io_init(); spill_set_ui_thread();
	trace_set_enabled(true);
	g_gpu = plat_gpu_create();
	if (!g_gpu) { printf("SKIP: no D3D11 GPU\n"); return 0; }
	g_a = malloc(sizeof(float) * VW * VH * 4); g_b = malloc(sizeof(float) * VW * VH * 4); g_c = malloc(sizeof(float) * VW * VH * 4);
	for (int i = 0; i < VW * VH * 4; i++) g_a[i] = g_b[i] = 0.5f;
	g_b[5] = 0.6f;
	check(diff_of(g_a, g_b).max > 20, "self-check: one wrong pixel is seen");
	test_ops();
	test_uses();
	test_edits_during_compose();
	test_cache();
	test_large_blur();
	compose_gpu_view_drop();
	plat_gpu_destroy(g_gpu);
	free(g_a); free(g_b); free(g_c);
	printf("\ntest_recipe_engine: %d checks, %d failed\n", g_checks, g_fail);
	return g_fail ? 1 : 0;
}
