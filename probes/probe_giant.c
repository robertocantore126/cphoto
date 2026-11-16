/* Probe (not a gate): stress on giant documents. Builds a document through the real tools (marquee +
 * dithered gradient, so every tile varies; brush strokes), then times what a user does on it:
 * full composite, brush strokes on the top and bottom layer, a Move drag, Free Transform (the
 * synchronous commit and the background one), a visibility toggle, undo/redo, .pcc and PSB save and
 * reopen. Each step prints wall time, private bytes and the scratch-disk split. Stops (exit 3) when
 * private memory passes limit_mb, so the 15.8 GB PC never pages.
 *   probe_giant.exe w h layers [limit_mb budget_mb out_dir]
 * e.g. 4096 4096 4096  /  30000 30000 5 */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "spill.h"
#include "io.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

static Session g_s;
static uint64_t g_limit_mb;
static double g_worst_frame;

static double ms_since(uint64_t t0) { return (double)(plat_ticks() - t0) * 1000.0 / (double)plat_tick_freq(); }

static uint64_t private_mb(void) {
	PlatMemory pm;
	plat_process_memory(&pm);
	return pm.private_bytes >> 20;
}

static void guard(const char *where) {
	uint64_t mb = private_mb();
	if (mb > g_limit_mb) {
		printf("STOP at %s: private %llu MB > limit %llu MB\n", where, (unsigned long long)mb, (unsigned long long)g_limit_mb);
		fflush(stdout);
		exit(3);
	}
}

static void line(const char *what, double ms) {
	PlatMemory pm;
	plat_process_memory(&pm);
	MemStats tile, cache;
	pc_mem_stats(MEM_TILE, &tile);
	pc_mem_stats(MEM_CACHE, &cache);
	SpillStats ss;
	spill_stats(&ss);
	trace_frame_end();
	printf("%-44s %9.1f ms | private %6.0f MB  peak WS %6.0f MB | tiles %6.0f MB (resident %6.0f, scratch %6.0f) cache %5.0f MB\n",
		what, ms, pm.private_bytes / 1048576.0, pm.peak_working_set / 1048576.0, tile.live / 1048576.0,
		ss.resident / 1048576.0, ss.scratch_used / 1048576.0, cache.live / 1048576.0);
	fflush(stdout);
	guard(what);
}

/* The canvas catching up, as the app's frames do: cache_update until nothing is left. */
/* What app_render_canvas sets every frame, for the whole document fitted into a 1600x1000 canvas
 * (how a document opens). Without a view the tiled display of a giant document composes nothing,
 * and every composite would time as 0 ms. */
static void fit_view(void) {
	double zoom = fmin(1600.0 / g_s.doc->w, 1000.0 / g_s.doc->h);
	g_s.cache.view_rect = rect_make(0, 0, g_s.doc->w, g_s.doc->h);
	g_s.cache.preview_level = zoom < 1.0 ? iclamp((int)floor(log2(1.0 / zoom)), 0, g_s.cache.levels - 1) : 0;
	printf("view: whole document at zoom %.3f, level %d\n", zoom, g_s.cache.preview_level);
}

static double settle(void) {
	uint64_t t = plat_ticks();
	while (!rect_is_empty(cache_update(&g_s.cache, g_s.doc))) {}
	return ms_since(t);
}

/* One "frame": a tool event plus the canvas catching up. */
static void frame_stats(double ms, double *sum, double *worst) {
	*sum += ms;
	if (ms > *worst) *worst = ms;
	if (ms > g_worst_frame) g_worst_frame = ms;
}

static uint32_t rng = 0x9e3779b9u;
static double rnd(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return (rng & 0xFFFFFF) / 16777216.0; }

/* A layer through the real tools: a marquee and a dithered gradient inside it (content that varies
 * in every tile), or a brush stroke every 16th layer. Blend modes and opacity vary. */
static void add_layer(int n, int w, int h, int min_sz, int max_sz) {
	static const BlendMode modes[] = { BLEND_NORMAL, BLEND_MULTIPLY, BLEND_SCREEN, BLEND_OVERLAY, BLEND_NORMAL, BLEND_SOFT_LIGHT, BLEND_NORMAL, BLEND_LINEAR_DODGE };
	cmd_run(&g_s, "layer.new");
	g_s.fg[0] = (float)rnd(); g_s.fg[1] = (float)rnd(); g_s.fg[2] = (float)rnd(); g_s.fg[3] = 1;
	int sw = min_sz + (int)(rnd() * (max_sz - min_sz)), sh = min_sz + (int)(rnd() * (max_sz - min_sz));
	double x0 = rnd() * (w - sw), y0 = rnd() * (h - sh);
	if (n % 16 == 15) {
		session_set_tool(&g_s, TOOL_BRUSH);
		g_s.brush.size = (float)fmax(8.0, sw * 0.15);
		tool_down(&g_s, x0, y0, 1.0f, 0);
		for (int k = 1; k <= 12; k++) tool_move(&g_s, x0 + sw * k / 12.0, y0 + sh * (0.5 + 0.5 * sin(k * 0.7)), 0.5f + 0.5f * (float)rnd(), 0);
		tool_up(&g_s, x0 + sw, y0 + sh, 0);
	} else {
		session_set_tool(&g_s, TOOL_RECT_MARQUEE);
		tool_down(&g_s, x0, y0, 1.0f, 0);
		tool_move(&g_s, x0 + sw, y0 + sh, 1.0f, 0);
		tool_up(&g_s, x0 + sw, y0 + sh, 0);
		session_set_tool(&g_s, TOOL_GRADIENT);
		g_s.grad.preset = n % 3 == 0 ? 1 : 0; /* FG->Transparent: soft alpha too */
		double a = rnd() * 6.283;
		tool_down(&g_s, x0 + sw / 2.0 - cos(a) * sw / 2, y0 + sh / 2.0 - sin(a) * sh / 2, 1.0f, 0);
		tool_up(&g_s, x0 + sw / 2.0 + cos(a) * sw / 2, y0 + sh / 2.0 + sin(a) * sh / 2, 0);
		cmd_run(&g_s, "select.deselect");
	}
	int i = g_s.doc->active;
	if (n % 5 == 4) layer_set_blend(&g_s, i, modes[(n / 5) % 8]);
	if (n % 3 == 2) layer_set_opacity(&g_s, i, 0.4f + 0.6f * (float)rnd(), true);
}

static void stroke(const char *what, int layer, double cx, double cy, double span, float size) {
	g_s.doc->active = layer;
	session_set_tool(&g_s, TOOL_BRUSH);
	g_s.brush.size = size;
	g_s.fg[0] = 0.9f; g_s.fg[1] = 0.2f; g_s.fg[2] = 0.1f;
	double sum = 0, worst = 0;
	uint64_t t = plat_ticks();
	tool_down(&g_s, cx, cy, 1.0f, 0);
	frame_stats(ms_since(t) + settle(), &sum, &worst);
	const int steps = 40;
	for (int k = 1; k <= steps; k++) {
		t = plat_ticks();
		tool_move(&g_s, cx + span * k / steps, cy + span * 0.3 * sin(k * 0.3), 1.0f, 0);
		double ms = ms_since(t);
		frame_stats(ms + settle(), &sum, &worst);
	}
	t = plat_ticks();
	tool_up(&g_s, cx + span, cy, 0);
	double up = ms_since(t) + settle();
	char buf[128];
	snprintf(buf, sizeof buf, "%s: frame avg %.1f worst %.1f, up", what, sum / (steps + 1), worst);
	line(buf, up);
}

static void move_drag(int layer, int w) {
	g_s.doc->active = layer;
	g_s.move_auto_select = false;
	session_set_tool(&g_s, TOOL_MOVE);
	double sum = 0, worst = 0, x = w * 0.5, y = w * 0.5, d = w * 0.002 + 1;
	uint64_t t = plat_ticks();
	tool_down(&g_s, x, y, 1.0f, 0);
	frame_stats(ms_since(t) + settle(), &sum, &worst);
	for (int k = 1; k <= 30; k++) {
		t = plat_ticks();
		tool_move(&g_s, x + d * k, y + d * 0.5 * k, 1.0f, 0);
		frame_stats(ms_since(t) + settle(), &sum, &worst);
	}
	t = plat_ticks();
	tool_up(&g_s, x + d * 30, y + d * 15, 0);
	double up = ms_since(t) + settle();
	char buf[128];
	snprintf(buf, sizeof buf, "move drag L%d: frame avg %.1f worst %.1f, up", layer, sum / 31, worst);
	line(buf, up);
}

static bool layer_frame(int layer, double r[4]) {
	Rect b = engine_transform_bounds(g_s.doc, &g_s.doc->layers[layer]);
	if (rect_is_empty(b)) return false;
	r[0] = b.x0; r[1] = b.y0; r[2] = b.x1; r[3] = b.y1;
	return true;
}

static void quad_of(const double r[4], double s, double deg, double q[4][2]) {
	double cx = (r[0] + r[2]) / 2, cy = (r[1] + r[3]) / 2, a = deg * 3.14159265358979 / 180;
	double c[4][2] = { { r[0], r[1] }, { r[2], r[1] }, { r[2], r[3] }, { r[0], r[3] } };
	for (int i = 0; i < 4; i++) {
		double dx = (c[i][0] - cx) * s, dy = (c[i][1] - cy) * s;
		q[i][0] = cx + dx * cos(a) - dy * sin(a);
		q[i][1] = cy + dx * sin(a) + dy * cos(a);
	}
}

static void transforms(int layer) {
	double r[4], q[4][2];
	g_s.doc->active = layer;
	if (!layer_frame(layer, r)) { printf("transform: layer %d empty\n", layer); return; }
	quad_of(r, 0.8, 12, q);
	uint64_t t = plat_ticks();
	bool ok = engine_transform_apply_quad_layers(&g_s, &layer, 1, r, q, INTERP_BICUBIC, "Free Transform");
	double ms = ms_since(t);
	char buf[128];
	snprintf(buf, sizeof buf, "free transform L%d sync %s (+composite %.0f)", layer, ok ? "ok" : "REFUSED", settle());
	line(buf, ms);
	engine_transform_chain_drop(&g_s);
	if (!layer_frame(layer, r)) return;
	quad_of(r, 1.15, -20, q);
	t = plat_ticks();
	TfBgWork *w = engine_transform_bg_prepare(&g_s, &layer, 1, r, q, INTERP_BICUBIC, "Free Transform");
	double prep = ms_since(t);
	if (!w) { line("free transform background: not taken", prep); return; }
	t = plat_ticks();
	engine_transform_bg_run(w);
	double run = ms_since(t);
	t = plat_ticks();
	ok = engine_transform_bg_finish(&g_s, w);
	double fin = ms_since(t);
	engine_transform_bg_free(w);
	snprintf(buf, sizeof buf, "free transform L%d bg: UI prep %.0f + finish %.0f, worker", layer, prep, fin);
	line(buf, run);
	snprintf(buf, sizeof buf, "  ...composite after the bg commit (%s)", ok ? "ok" : "FAILED");
	line(buf, settle());
	engine_transform_chain_drop(&g_s);
}

static void save_reopen(const wchar_t *path, const char *what) {
	uint64_t t = plat_ticks();
	bool ok = session_save_path(&g_s, path);
	char buf[128];
	WIN32_FILE_ATTRIBUTE_DATA fa;
	double mb = GetFileAttributesExW(path, GetFileExInfoStandard, &fa) ? (((uint64_t)fa.nFileSizeHigh << 32) | fa.nFileSizeLow) / 1048576.0 : -1;
	snprintf(buf, sizeof buf, "save %s %s (%.0f MB)", what, ok ? "ok" : "FAILED: ", mb);
	if (!ok) strncat(buf, g_s.status, sizeof buf - strlen(buf) - 1);
	line(buf, ms_since(t));
}

static void reopen(const wchar_t *path, const char *what) {
	session_close_document(&g_s);
	line("closed", 0);
	uint64_t t = plat_ticks();
	bool ok = session_open_path(&g_s, path);
	double open_ms = ms_since(t);
	if (ok) fit_view();
	char buf[128];
	snprintf(buf, sizeof buf, "reopen %s %s, layers %d", what, ok ? "ok" : "FAILED", ok ? g_s.doc->nlayers : 0);
	line(buf, open_ms);
	if (ok) line("  ...first full composite", settle());
}

static void timed_suite(const wchar_t *pcc, const wchar_t *psb);

/* --open file [limit_mb budget_mb out_dir]: the timed suite on a saved document, so a stress run
 * needs no build step. Its own saves go to out_dir (default E:\cphoto-stress\resave), never over
 * the file it opened. */
static int open_and_time(int argc, char **argv) {
	g_limit_mb = argc > 3 ? (uint64_t)atoll(argv[3]) : 7500;
	int64_t budget_mb = argc > 4 ? atoll(argv[4]) : 2500;
	const char *dir = argc > 5 ? argv[5] : "E:\\cphoto-stress\\resave";
	par_init(); io_init(); trace_init(); trace_set_enabled(true);
	CreateDirectoryW(L"E:\\cphoto-scratch", NULL);
	CreateDirectoryA(dir, NULL);
	if (budget_mb > 0) spill_configure(L"E:\\cphoto-scratch", budget_mb << 20);
	session_init(&g_s, (Services){ 0 });
	g_s.grad.non_destructive = false;
	g_s.grad.dither = true;
	wchar_t wp[300], wdir[300], pcc[300], psb[300];
	MultiByteToWideChar(CP_UTF8, 0, argv[2], -1, wp, 300);
	MultiByteToWideChar(CP_UTF8, 0, dir, -1, wdir, 300);
	printf("probe_giant --open %s: limit %llu MB private, tile budget %lld MB, %d threads\n", argv[2],
		(unsigned long long)g_limit_mb, (long long)budget_mb, par_threads());
	uint64_t t = plat_ticks();
	if (!session_open_path(&g_s, wp)) { printf("open failed: %s\n", g_s.status); return 1; }
	line("open", ms_since(t));
	printf("%dx%d, %d layers\n", g_s.doc->w, g_s.doc->h, g_s.doc->nlayers);
	fit_view();
	line("  ...first composite", settle());
	guard("opening");
	const wchar_t *base = wcsrchr(wp, L'\\');
	base = base ? base + 1 : wp;
	swprintf(pcc, 300, L"%s\\%s.pcc", wdir, base);
	swprintf(psb, 300, L"%s\\%s.psb", wdir, base);
	timed_suite(pcc, psb);
	return 0;
}

int main(int argc, char **argv) {
	if (argc >= 4 && !strcmp(argv[1], "--drag")) { /* --drag file level [budget_mb]: a Move drag as the app does it at that view level */
		par_init(); io_init(); trace_init(); trace_set_enabled(true);
		g_limit_mb = 7500;
		CreateDirectoryW(L"E:\\cphoto-scratch", NULL);
		spill_configure(L"E:\\cphoto-scratch", (int64_t)(argc > 4 ? atoll(argv[4]) : 800) << 20);
		session_init(&g_s, (Services){ 0 });
		wchar_t wp[300];
		MultiByteToWideChar(CP_UTF8, 0, argv[2], -1, wp, 300);
		uint64_t t0 = plat_ticks();
		if (!session_open_path(&g_s, wp)) { printf("open failed\n"); return 1; }
		line("open", ms_since(t0));
		fit_view();
		line("  ...first composite", settle());
		g_s.cache.preview_level = atoi(argv[3]);
		printf("preview level %d (the app sets floor(log2(1/zoom)), drags cap it at 6)\n", g_s.cache.preview_level);
		move_drag(g_s.doc->nlayers / 2, g_s.doc->w);
		return 0;
	}
	if (argc >= 3 && !strcmp(argv[1], "--open")) return open_and_time(argc, argv);
	if (argc < 4) {
		printf("usage: probe_giant w h layers [limit_mb budget_mb out_dir]   build a document, time it, save it\n"
			"       probe_giant --open file.pcc|psb [limit_mb budget_mb out_dir]   time a saved one (no build)\n"
			"       probe_giant --drag file.pcc level [budget_mb]   one Move drag at a view level\n");
		return 2;
	}
	int w = atoi(argv[1]), h = atoi(argv[2]), nl = atoi(argv[3]);
	g_limit_mb = argc > 4 ? (uint64_t)atoll(argv[4]) : 7000;
	int64_t budget_mb = argc > 5 ? atoll(argv[5]) : 2500;
	const char *dir = argc > 6 ? argv[6] : "E:\\cphoto-stress";
	par_init();
	io_init();
	CreateDirectoryW(L"E:\\cphoto-scratch", NULL);
	CreateDirectoryA(dir, NULL);
	if (budget_mb > 0 && !spill_configure(L"E:\\cphoto-scratch", budget_mb << 20)) { SpillStats ss; spill_stats(&ss); printf("scratch: %s\n", ss.last_error); }
	trace_init();
	trace_set_enabled(true);
	session_init(&g_s, (Services){ 0 });
	g_s.grad.non_destructive = false; /* pixels, as the PSD would hold them */
	g_s.grad.dither = true;
	printf("probe_giant: %dx%d, %d layers, limit %llu MB private, tile budget %lld MB, %d threads\n", w, h, nl,
		(unsigned long long)g_limit_mb, (long long)budget_mb, par_threads());
	uint64_t t = plat_ticks();
	session_new_document(&g_s, w, h, 0, "giant");
	fit_view();
	line("new document", ms_since(t));
	line("  ...first composite", settle());

	/* layers: small to medium regions on a 4K canvas; on a giant canvas few huge ones */
	bool giant = (int64_t)w * h > 200000000;
	int min_sz = giant ? w / 3 : 96, max_sz = giant ? w : w / 6;
	double build = 0, slow = 0;
	for (int n = 0; n < nl; n++) {
		t = plat_ticks();
		if (giant && n == 0) { /* one full-canvas layer, every pixel different */
			cmd_run(&g_s, "layer.new");
			session_set_tool(&g_s, TOOL_GRADIENT);
			g_s.fg[0] = 0.2f; g_s.fg[1] = 0.5f; g_s.fg[2] = 0.8f;
			tool_down(&g_s, 0, 0, 1.0f, 0);
			tool_up(&g_s, w, h, 0);
		} else {
			add_layer(n, w, h, min_sz, max_sz);
		}
		double ms = ms_since(t);
		build += ms;
		if (ms > slow) slow = ms;
		if (giant || (n + 1) % 512 == 0 || n < 2) {
			char buf[96];
			snprintf(buf, sizeof buf, "layer %d added (slowest so far %.0f)", n + 1, slow);
			line(buf, ms);
		}
		guard("building");
	}
	printf("built %d layers in %.1f s (%.1f ms per layer)\n", nl, build / 1000, build / nl);
	line("composite after building", settle());
	t = plat_ticks();
	cache_invalidate_all(&g_s.cache);
	line("full recompose from scratch", settle() + ms_since(t) * 0);

	wchar_t wdir[300];
	MultiByteToWideChar(CP_UTF8, 0, dir, -1, wdir, 300);
	wchar_t pcc[300], psb[300];
	swprintf(pcc, 300, L"%s\\giant-%dx%d-%d.pcc", wdir, w, h, nl);
	swprintf(psb, 300, L"%s\\giant-%dx%d-%d.psb", wdir, w, h, nl);
	timed_suite(pcc, psb);
	return 0;
}

/* The timed part, on whatever document g_s holds: strokes, drag, transforms, visibility, undo/redo,
 * then save to both formats and reopen each. */
static void timed_suite(const wchar_t *pcc, const wchar_t *psb) {
	int w = g_s.doc->w, h = g_s.doc->h;
	bool giant = (int64_t)w * h > 200000000;
	uint64_t t;
	int top = g_s.doc->nlayers - 1, bottom = g_s.doc->nlayers > 1 ? 1 : 0, mid = g_s.doc->nlayers / 2;
	stroke("brush stroke on the top layer", top, w * 0.3, h * 0.4, w * 0.3, giant ? 400.0f : 120.0f);
	stroke("brush stroke on the bottom layer", bottom, w * 0.3, h * 0.6, w * 0.3, giant ? 400.0f : 120.0f);
	move_drag(mid, w);
	transforms(mid);
	t = plat_ticks();
	layer_set_visible(&g_s, bottom, false);
	line("hide bottom layer + composite", ms_since(t) + settle());
	t = plat_ticks();
	layer_set_visible(&g_s, bottom, true);
	line("show it again + composite", ms_since(t) + settle());
	t = plat_ticks();
	bool u = history_undo(&g_s);
	line(u ? "undo + composite" : "undo FAILED", ms_since(t) + settle());
	t = plat_ticks();
	u = history_redo(&g_s);
	line(u ? "redo + composite" : "redo FAILED", ms_since(t) + settle());
	printf("worst interactive frame: %.1f ms\n", g_worst_frame);
	save_reopen(pcc, ".pcc");
	save_reopen(psb, ".psb");
	reopen(pcc, ".pcc");
	reopen(psb, ".psb");
	session_close_document(&g_s);
	line("done", 0);
}
