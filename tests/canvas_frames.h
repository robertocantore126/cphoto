/* For the gates that look at every frame the canvas shows during an action, not only the last one (test_canvas_frames*.c).
 *
 * An action is a number of steps. First every step is made and left to come to rest: these are the right pictures. Then the
 * same steps again, with one frame after each, like a hand that does not wait: every frame has to be one of the right
 * pictures, whole, never tiles of two, never other colors. The same after the action ends and after it is undone, until the
 * canvas is at rest. A step that changes nothing on screen fails too: a test of it would say nothing.
 *
 * Include after "engine.h" and what draws the drag (app_drag_view.c, with plat_present_gpu as test_present_gpu). */
#ifndef PC_TEST_CANVAS_FRAMES_H
#define PC_TEST_CANVAS_FRAMES_H

#include "compose.h"
#include "engine_fx_later.h"
#include "raster_defer.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { W = 2400, H = 1900, VW = 960, VH = 768, B = 32, C = 8, STEPS = 12, LAYERS = 120, L = 40, AFTER = 14, CALM = 3 };
enum { SEEN = 5 }; /* squares a step has to change, where the action does not say less */
static App A;
#define S A.s
static int g_fail;
static uint8_t *g_ref[STEPS + 2]; /* before, after each step, after the end */
static float *g_px;
static double g_pan_x, g_pan_y;
static uint32_t g_rnd = 77;
static float rf(void) { g_rnd ^= g_rnd << 13; g_rnd ^= g_rnd >> 17; g_rnd ^= g_rnd << 5; return (float)(g_rnd & 1023) / 1023.0f; }

/* What the app does before and while it draws a frame (app_tick, app_transform_sync); true: another frame has to come. */
static bool (*g_tick)(void);
static void (*g_sync)(void);
static bool (*g_refused)(void); /* the card could not show the frame and the document was changed for that: draw it again */
static void (*g_sabotage)(void); /* breaks a frame on purpose, after the step and before the canvas composes */

/* cell: the size of one square of a single color, so that a resampled picture can be compared too. */
static void noise(Surface *sf, Rect r, float a, int cell, bool red) {
	int w = rect_w(r), h = rect_h(r), cw = w / cell + 1;
	float *p = malloc((size_t)w * h * 16), *row = malloc((size_t)cw * 12), tint[3] = { rf(), rf(), rf() };
	if (red) { tint[0] = 1.5f; tint[1] = tint[2] = -0.5f; }
	for (int y = 0; y < h; y++) {
		if (y % cell == 0) for (int i = 0; i < cw * 3; i++) row[i] = fclamp(0.6f * tint[i % 3] + 0.4f * rf(), 0, 1);
		for (int x = 0; x < w; x++) { float *q = p + ((size_t)y * w + x) * 4; memcpy(q, row + (x / cell) * 3, 12); q[3] = a; }
	}
	surface_write_rgba_region(sf, r, p);
	free(p);
	free(row);
}

/* Layer L is in the view at every zoom, and few of the layers over it cover the place where it moves. */
static void document(bool look, int cell) {
	const Rect subject = rect_xywh(230, 160, 420, 360), way = rect_make(200, 130, 1000, 768);
	g_rnd = 77;
	Document *d = doc_new(W, H, MODE_RGB, SAMPLE_U8, (float[4]){ 1, 1, 1, 1 }, "frames");
	noise(&doc_layer_mut(d, 0)->pixels, rect_make(0, 0, W, H), 1, cell, false);
	for (int i = 1; i <= LAYERS; i++) {
		Layer l;
		layer_init(&l, d, "layer");
		bool over = i > L && i % 10 == 0; /* over the way, and seen through */
		Rect r;
		do r = rect_xywh((int)(rf() * 1900), (int)(rf() * 1500), 420, 360); while (i > L && !over && !rect_is_empty(rect_isect(r, way)));
		noise(&l.pixels, i == L ? subject : r, i == L ? 1.0f : over ? 0.3f : 0.8f, cell, i == L);
		if (i % 5 == 0 && i != L) l.blend = BLEND_MULTIPLY;
		doc_insert_layer(d, d->nlayers, &l);
	}
	session_set_document(&S, d, "Open");
	if (!look) return;
	layer_select(&S, d->nlayers - 1);
	layer_new_adjustment(&S, ADJ_PHOTO_LOOK);
	Adjust a = adjust_default(ADJ_PHOTO_LOOK);
	adj_look_init_defaults(&a);
	a.look_exposure = 0.8f; a.look_vig_amount = -50.0f;
	layer_adjust_set(&S, S.doc->active, &a, true);
}

static void view(double z, double pan_x, double pan_y) {
	A.zoom = z;
	A.panx = g_pan_x = pan_x; A.pany = g_pan_y = pan_y;
	A.canvas_r = rect_make(0, 0, VW, VH);
	S.cache.view_rect = rect_make((int)floor(pan_x), (int)floor(pan_y), (int)ceil(pan_x + VW / z) + 1, (int)ceil(pan_y + VH / z) + 1);
	S.cache.preview_level = z < 1.0 ? iclamp((int)floor(log2(1.0 / z)), 0, S.cache.levels - 1) : 0;
	S.cache.progressive = true;
}

static bool frame(void) { /* app_tick, then try_gpu_resident_view */
	bool more = session_fx_later_poll(&S);
	if (more) app_drag_view_keep(&A);
	if (g_tick && g_tick()) more = true;
	if (!S.dragging && session_pixels_poll(&S)) more = true;
	if (g_sync) g_sync();
	PlatGpuViewParams vp = { .dst_w = VW, .dst_h = VH, .doc_w = W, .doc_h = H, .pan_x = g_pan_x, .pan_y = g_pan_y, .inv_zoom = 1.0 / A.zoom, .bg_argb = 0xFF202020u, .checker_sz = 8 };
	int how = app_drag_view_before(&A, &vp);
	if (g_sabotage) g_sabotage();
	if (how == DRAG_VIEW_DRAWN) return true;
	if (how == DRAG_VIEW_WHOLE) compose_gpu_view_whole();
	compose_gpu_view_budget(how == DRAG_VIEW_HOLD ? 0.0 : S.dragging || A.gesture != GESTURE_NONE || app_drag_view_pending() ? 8.0 : 14.0);
	bool ok = compose_gpu_view_frame(test_present_gpu(), &S.cache, S.doc, &vp);
	if (ok) app_drag_view_after(&A, &vp);
	if (ok && g_refused && g_refused()) return frame();
	/* while a large stroke is held nothing outside the view is made ready (paint_late.c): the canvas waits for that on purpose */
	return more || compose_gpu_view_behind() || (compose_gpu_view_pending(&S.cache) && !defer_ahead_paused()) || session_fx_later_pending() || defer_fill_busy() || app_drag_view_busy();
}

static uint8_t *shot(void) {
	uint8_t *o = malloc(VW * VH * 3);
	if (!plat_gpu_read_view_rgba(test_present_gpu(), VW, VH, g_px)) { printf("FAIL: the view cannot be read\n"); g_fail++; memset(o, 0, VW * VH * 3); return o; }
	for (int i = 0; i < VW * VH; i++) for (int c = 0; c < 3; c++) o[i * 3 + c] = (uint8_t)(fclamp(g_px[i * 4 + c], 0, 1) * 255.0f + 0.5f);
	return o;
}

static uint8_t *settled(void) {
	int calm = 0;
	for (int n = 0; n < 3000 && calm < CALM; n++) { calm = frame() ? 0 : calm + 1; plat_sleep(1); }
	if (calm < CALM) { printf("FAIL: the canvas does not come to rest\n"); g_fail++; }
	return shot();
}

/* Squares of B x B that are not the same. soft: the mean of each C x C counts, for pictures that may be less sharp for a
 * moment (a zoom, a transform's preview); a tile that is missing, old or in another place still shows. */
static int differ(const uint8_t *a, const uint8_t *b, bool soft) {
	int n = 0;
	for (int by = 0; by < VH; by += B) for (int bx = 0; bx < VW; bx += B) {
		int m = 0;
		if (!soft) {
			for (int y = by; y < by + B; y++) for (int x = bx * 3; x < (bx + B) * 3; x++) m += abs(a[y * VW * 3 + x] - b[y * VW * 3 + x]) > 6;
			n += m > B * B * 3 / 50;
			continue;
		}
		for (int cy = by; cy < by + B; cy += C) for (int cx = bx; cx < bx + B; cx += C) for (int c = 0; c < 3; c++) {
			int sum = 0;
			for (int y = cy; y < cy + C; y++) for (int x = cx; x < cx + C; x++) sum += a[(y * VW + x) * 3 + c] - b[(y * VW + x) * 3 + c];
			m += abs(sum) > 14 * C * C;
		}
		n += m > 2;
	}
	return n;
}

typedef struct {
	const char *name;
	void (*step)(int k);
	void (*end)(void);
	void (*back)(void);
	bool soft;
	int late;    /* steps whose frame may still show an older state */
	int seen;    /* squares a step has to change; 0: SEEN */
	bool cancel; /* the end puts back what was there, instead of keeping the last step */
} Action;

typedef struct { int wrong, late, worst; } Seen;

/* Which of g_ref[from..to] the frame shows; the newest one first. */
static int which(const uint8_t *f, int from, int to, bool soft, Seen *s) {
	int at = to, least = 1 << 30;
	for (int q = to; q >= from && least; q--) { int m = differ(f, g_ref[q], soft); if (m < least) { least = m; at = q; } }
	if (least) { s->wrong++; s->worst = imax(s->worst, least); }
	return at;
}

static void hand_waits(uint64_t t) { /* the next frame of a 60 Hz screen */
	double ms = (double)(plat_ticks() - t) * 1000.0 / (double)plat_tick_freq();
	if (ms < 16.0) plat_sleep((int)(16.0 - ms));
}

/* Frames after the end or the undo: one of the pictures before it, never an older one than the frame before, then the new one, which stays. */
static void frames_after(int at, int to, bool soft, Seen *s) {
	bool there = false;
	for (int k = 0; k < AFTER; k++) {
		uint64_t t = plat_ticks();
		frame();
		uint8_t *f = shot();
		int n = differ(f, g_ref[to], soft);
		if (n && there) { s->wrong++; s->worst = imax(s->worst, n); }
		else if (n) { s->late++; at = to ? which(f, at, STEPS, soft, s) : which(f, STEPS + 1, STEPS + 1, soft, s); }
		there = there || !n;
		free(f);
		hand_waits(t);
	}
}

static void right_pictures(const Action *a, const char *doc) {
	free(settled());
	g_ref[0] = settled();
	int least = 1 << 30;
	for (int k = 0; k < STEPS; k++) { a->step(k); g_ref[k + 1] = settled(); least = imin(least, differ(g_ref[k], g_ref[k + 1], a->soft)); }
	a->end();
	g_ref[STEPS + 1] = settled();
	if (least < (a->seen ? a->seen : SEEN)) { printf("FAIL: %s, %s, 1/%.1f: a step changes %d squares, too few to see\n", doc, a->name, 1 / A.zoom, least); g_fail++; }
	int jump = differ(g_ref[a->cancel ? 0 : STEPS], g_ref[STEPS + 1], a->soft); /* what was shown on the way was not what came of it */
	if (jump) { printf("FAIL: %s, %s, 1/%.1f: the end changes %d squares\n", doc, a->name, 1 / A.zoom, jump); g_fail++; }
	a->back();
	uint8_t *f = settled();
	int n = differ(f, g_ref[0], a->soft);
	if (n) { printf("FAIL: %s, %s, 1/%.1f: undone, %d squares are not as before\n", doc, a->name, 1 / A.zoom, n); g_fail++; }
	free(f);
}

static int g_at; /* the state the last frame showed */
static Seen steps_live(const Action *a) {
	Seen s = { 0 };
	g_at = 0;
	for (int k = 0; k < STEPS; k++) {
		uint64_t t = plat_ticks();
		a->step(k);
		frame();
		uint8_t *f = shot();
		g_at = which(f, g_at, k + 1, a->soft, &s);
		s.late += g_at < k + 1;
		free(f);
		hand_waits(t);
	}
	return s;
}

static void run(const Action *a, const char *doc, double z) {
	layer_select(&S, L);
	view(z, 0, 0);
	right_pictures(a, doc);
	Seen s = steps_live(a), end = { 0 }, undo = { 0 };
	a->end();
	frames_after(g_at, STEPS + 1, a->soft, &end);
	uint8_t *f = settled();
	int last = differ(f, g_ref[STEPS + 1], a->soft);
	free(f);
	a->back();
	frames_after(STEPS + 1, 0, a->soft, &undo);
	bool bad = s.wrong || end.wrong || undo.wrong || last || s.late > a->late;
	printf("%s: %s, %s, 1/%.1f: %d of %d frames show no state of the document (up to %d squares), %d late; after the end %d (%d), %d late; after the undo %d (%d), %d late%s\n", bad ? "FAIL" : "ok",
		doc, a->name, 1 / z, s.wrong, STEPS, s.worst, s.late, end.wrong, end.worst, end.late, undo.wrong, undo.worst, undo.late, last ? "; the last picture is wrong" : "");
	g_fail += bad;
	free(settled());
	for (int k = 0; k < STEPS + 2; k++) { free(g_ref[k]); g_ref[k] = NULL; }
}

/* A frame made of two states: half of the tiles the step made old are taken for good ones. The test has to see it. */
static void half_done(void) {
	int tw = S.cache.tw;
	for (int i = 0; S.cache.gpu_dirty && i < tw * S.cache.th; i++) if ((i % tw) & 1) S.cache.gpu_dirty[i] = 0;
}
static void self_check(const Action *a) {
	layer_select(&S, L);
	view(1.0, 0, 0);
	right_pictures(a, "self-check");
	g_sabotage = half_done;
	Seen s = steps_live(a);
	g_sabotage = NULL;
	a->end();
	a->back();
	cache_invalidate_all(&S.cache);
	free(settled());
	printf("%s: self-check: tiles of two states in the canvas: %d of %d frames seen as wrong\n", s.wrong >= STEPS / 2 ? "ok" : "FAIL", s.wrong, STEPS);
	g_fail += s.wrong < STEPS / 2;
	for (int k = 0; k < STEPS + 2; k++) { free(g_ref[k]); g_ref[k] = NULL; }
}

static bool frames_start(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	par_init();
	trace_init();
	g_px = malloc((size_t)VW * VH * 16);
	if (!test_present_gpu()) { printf("SKIP: no graphics card\n"); return false; }
	compose_set_mip_gpu(test_present_gpu());
	session_init(&S, (Services){ 0 });
	S.sv.polls = true;
	A.gpu_canvas_active = true;
	return true;
}
static int frames_end(void) {
	printf(g_fail ? "%d FAILED\n" : "all good\n", g_fail);
	return g_fail != 0;
}
#endif
