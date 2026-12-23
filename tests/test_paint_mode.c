/* Gate: the Paint mode. The closed shape under the right button is filled or selected, an open one is refused; a brush
 * stays inside what is selected; undo and Escape put every pixel back. */
#define PC_MEM_TAG MEM_MISC
#include "engine_media.h"
#include "plat.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

enum { W = 700, H = 520 };
static Session S;
static int g_fail;
static bool check(bool ok, const char *what) { printf("%s: %s\n", ok ? "ok" : "FAIL", what); g_fail += !ok; return ok; }
static float g_a[W * H * 4], g_b[W * H * 4];

static void read(float *out) { surface_read_rgba_region(&doc_active(S.doc)->pixels, rect_make(0, 0, W, H), out); }
static const float *px(int x, int y) { static float p[4]; surface_read_rgba_region(&doc_active(S.doc)->pixels, rect_xywh(x, y, 1, 1), p); return p; }
static float sel(int x, int y) { float v = 0; if (S.doc->has_selection) surface_read_mask_region(&S.doc->selection, rect_xywh(x, y, 1, 1), &v); return v; }
static void color(float r, float g, float b) { S.fg[0] = r; S.fg[1] = g; S.fg[2] = b; S.fg[3] = 1; }
static bool red(int x, int y) { const float *p = px(x, y); return p[0] > 0.98f && p[1] < 0.02f && p[2] < 0.02f && p[3] > 0.98f; }

static void fresh(bool clear) {
	session_set_document(&S, doc_new(W, H, MODE_RGB, SAMPLE_U8, (float[4]){ 1, 1, 1, 1 }, "paint"), "paint");
	if (clear) cmd_run(&S, "layer.new");
}
/* A ring of n steps, from angle a0 to a1, with the tool in hand. */
static void ring(double cx, double cy, double r, double a0, double a1) {
	for (int i = 0; i <= 90; i++) {
		double a = a0 + (a1 - a0) * i / 90, x = cx + r * cos(a), y = cy + r * sin(a);
		if (!i) tool_down(&S, x, y, 1, 0); else tool_move(&S, x, y, 1, 0);
	}
	tool_up(&S, cx + r * cos(a1), cy + r * sin(a1), 0);
}
static void pixel_pen(void) { session_set_tool(&S, TOOL_PENCIL); S.pencil.size = 1; color(0, 0, 0); }
static void media(int m) { session_set_tool(&S, TOOL_MEDIA); S.media = m; }
static void stroke(double x0, double y0, double x1, double y1) {
	tool_down(&S, x0, y0, 1, 0);
	for (int i = 1; i <= 20; i++) tool_move(&S, x0 + (x1 - x0) * i / 20, y0 + (y1 - y0) * i / 20, 1, 0);
}

static void fills(bool clear) {
	printf("pixel pen on %s\n", clear ? "an empty layer" : "the Background");
	fresh(clear);
	pixel_pen();
	ring(200, 200, 120, 0, 6.2831853);
	read(g_a);
	int step = S.hist_pos;
	color(1, 0, 0);
	check(session_area_fill(&S, 200, 200, false) && S.hist_pos == step + 1, "a closed ring is filled, one step");
	int holes = 0, out = 0, line = 0;
	read(g_b);
	for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
		const float *a = g_a + (y * W + x) * 4, *b = g_b + (y * W + x) * 4;
		bool ink = a[3] > 0.5f && a[0] < 0.5f, same = !memcmp(a, b, 16);
		double d = hypot(x + 0.5 - 200, y + 0.5 - 200);
		if (ink) line += !same; else if (d < 118) holes += b[1] > 0.02f; else if (d > 122) out += !same;
	}
	check(!holes && !out && !line, "no hole, nothing outside, the line untouched");
	history_undo(&S);
	read(g_b);
	check(!memcmp(g_a, g_b, sizeof g_a), "undo puts it back");
	check(!session_area_fill(&S, 20, 20, false) && S.hist_pos == step, "the outside is not a shape");
	pixel_pen();
	ring(500, 200, 100, 0.03, 6.2831853);
	read(g_a);
	color(1, 0, 0);
	check(!session_area_fill(&S, 500, 200, false), "a ring with a gap is refused");
	read(g_b);
	check(!memcmp(g_a, g_b, sizeof g_a), "and nothing is painted");
}

static void other_layer(void) {
	fresh(true);
	pixel_pen();
	ring(200, 200, 120, 0, 6.2831853);
	int lines = S.doc->active;
	layer_select(&S, 0);
	color(1, 0, 0);
	check(session_area_fill(&S, 200, 200, false) && red(200, 200) && S.doc->active == 0, "lines on one layer, color on the one under it");
	layer_select(&S, lines);
	check(px(200, 200)[3] == 0, "the line layer stays as it was");
}

static void pencil(int m) {
	printf("%s\n", media_brush(m)->name);
	fresh(false);
	media(m);
	color(0.1f, 0.1f, 0.12f);
	ring(260, 240, 150, 0, 6.2831853);
	check(session_area_select(&S, 260, 240, SEL_NEW), "the shape in its line is selected");
	check(sel(260, 240) == 1 && sel(260 + 135, 240) == 1 && sel(20, 20) == 0 && sel(260 + 175, 240) == 0, "all of it and nothing else");
	read(g_a);
	media(MEDIA_WATER);
	color(0.9f, 0.3f, 0.3f);
	int step = S.hist_pos;
	stroke(60, 240, 640, 240);
	tool_up(&S, 640, 240, 0);
	read(g_b);
	int in = 0, out = 0;
	for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
		bool same = !memcmp(g_a + (y * W + x) * 4, g_b + (y * W + x) * 4, 16);
		double d = hypot(x + 0.5 - 260, y + 0.5 - 240);
		if (d > 160) out += !same; else if (d < 140) in += !same;
	}
	check(in > 5000 && !out, "watercolor stays inside it");
	check(S.hist_pos == step + 1, "one step");
	history_undo(&S);
	read(g_b);
	check(!memcmp(g_a, g_b, sizeof g_a), "undo puts it back");
	stroke(60, 240, 640, 240);
	tool_cancel(&S);
	read(g_b);
	check(!memcmp(g_a, g_b, sizeof g_a) && S.hist_pos == step && !S.media_stroke, "Escape too");
}

static void two_shapes(void) {
	fresh(false);
	pixel_pen();
	ring(150, 200, 90, 0, 6.2831853);
	ring(450, 200, 90, 0, 6.2831853);
	bool a = session_area_select(&S, 150, 200, SEL_NEW), b = session_area_select(&S, 450, 200, SEL_ADD);
	check(a && b && sel(150, 200) == 1 && sel(450, 200) == 1 && sel(300, 200) == 0, "Shift adds a second shape");
	check(session_area_select(&S, 150, 200, SEL_NEW) && sel(150, 200) == 1 && sel(450, 200) == 0, "without it, only the new one");
	history_undo(&S);
	check(sel(450, 200) == 1, "undo brings both back");
}

static void gaps(void) { /* a soft line, broken by g pixels */
	for (int g = 3; g <= 14; g += 11) {
		fresh(false);
		pixel_pen();
		S.pencil.size = 3;
		tool_down(&S, 100, 100, 1, 0); tool_move(&S, 400, 100, 1, 0); tool_move(&S, 400, 300, 1, 0); tool_move(&S, 100, 300, 1, 0); tool_move(&S, 100, 103 + g, 1, 0);
		tool_up(&S, 100, 103 + g, 0);
		bool got = session_area_select(&S, 250, 200, SEL_NEW);
		if (g == 3) check(got && sel(103, 297) == 1 && sel(50, 200) == 0, "a small gap in a pencil line is closed, the corners are full");
		else check(!got, "self-check: a wide gap is not");
	}
}

static void locked(void) {
	fresh(true);
	pixel_pen();
	S.pencil.size = 40;
	tool_down(&S, 200, 200, 1, 0); tool_up(&S, 200, 200, 0);
	doc_active_mut(S.doc)->locks.transparent = true;
	media(MEDIA_WASH);
	color(0, 0.6f, 0.9f);
	S.media_brush[MEDIA_WASH].opacity = 1;
	stroke(150, 200, 250, 200);
	tool_up(&S, 250, 200, 0);
	check(px(200, 200)[2] > 0.2f && px(200, 200)[3] == 1 && px(240, 200)[3] == 0, "Lock Transparency holds");
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	trace_init();
	plat_image_init();
	session_init(&S, (Services){ 0 });
	media_set_folder(L"assets");
	for (int m = MEDIA_PENCIL; m <= MEDIA_WASH; m++) check(media_ready(m), media_brush(m)->name);
	fills(false);
	fills(true);
	other_layer();
	pencil(MEDIA_PENCIL);
	pencil(MEDIA_SHADE);
	two_shapes();
	gaps();
	locked();
	printf(g_fail ? "%d FAILED\n" : "all good\n", g_fail);
	return g_fail != 0;
}
