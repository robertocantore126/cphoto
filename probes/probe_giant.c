/* Probe (not a gate): stress on giant documents. Builds a document through the real tools (marquee +
 * dithered gradient, so every tile varies; brush strokes), then times what a user does on it:
 * full composite, brush strokes on the top and bottom layer, a Move drag, Free Transform (the
 * synchronous commit and the background one), a visibility toggle, undo/redo, .pcc and PSB save and
 * reopen. Each step prints wall time, private bytes and the scratch-disk split. Stops (exit 3) when
 * private memory passes limit_mb, so the 15.8 GB PC never pages.
 *   probe_giant.exe w h layers [limit_mb budget_mb out_dir]
 * e.g. 4096 4096 4096  /  30000 30000 5
 *   probe_giant.exe --extend giant-4096x4096-4096.pcc 4096   the same file plus 4096 heavy layers
 *   (big gradients, masks, layer styles, clipped adjustments, groups of 64) */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "spill.h"
#include "io.h"
#include "plat.h"
#include "trace/trace.h"
#include "doc_text.h"
#include "filters.h"
#include "plat_dwrite_win32.h"
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

static Session g_s;
static uint64_t g_limit_mb;
static double g_worst_frame;

/* text layers render through DirectWrite, as in the app (the engine asks Services for it) */
static bool probe_rasterize(void *app, const TextData *td, float dpi, uint8_t **rgba, int *w, int *h, int *x, int *y) {
	(void)app;
	return plat_text_rasterize(td, dpi, rgba, w, h, x, y);
}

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
	MemStats tile, cache, doc;
	pc_mem_stats(MEM_TILE, &tile);
	pc_mem_stats(MEM_CACHE, &cache);
	pc_mem_stats(MEM_DOC, &doc);
	SpillStats ss;
	spill_stats(&ss);
	trace_frame_end();
	printf("%-44s %9.1f ms | private %6.0f MB  peak WS %6.0f MB | tiles %6.0f MB (resident %6.0f, scratch %6.0f) cache %5.0f MB doc %5.0f MB\n",
		what, ms, pm.private_bytes / 1048576.0, pm.peak_working_set / 1048576.0, tile.live / 1048576.0,
		ss.resident / 1048576.0, ss.scratch_used / 1048576.0, cache.live / 1048576.0, doc.live / 1048576.0);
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
	g_s.cache.progressive = cphoto_env_on("CPHOTO_PROGRESSIVE_COMPOSE"); /* as app_canvas sets it each frame */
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

/* A heavy layer, for --extend: a big region (1024 px to three quarters of the canvas, every 8th
 * the whole canvas) filled with a dithered gradient of a varying type, often elliptical; then,
 * by turns, a layer mask (from an ellipse, sometimes faded by a gradient on the mask), a layer
 * style of 1-3 effects with large sizes, a clipped adjustment layer above it, and every 97th a
 * full-document adjustment. Returns the layers it added. */
static int heavy_layer(int n, int w, int h) {
	static const BlendMode modes[] = { BLEND_NORMAL, BLEND_MULTIPLY, BLEND_SCREEN, BLEND_OVERLAY, BLEND_SOFT_LIGHT,
		BLEND_COLOR_DODGE, BLEND_LINEAR_LIGHT, BLEND_DIFFERENCE, BLEND_HUE, BLEND_LUMINOSITY, BLEND_NORMAL, BLEND_DARKER_COLOR };
	static const FxKind fxk[] = { FX_DROP_SHADOW, FX_OUTER_GLOW, FX_STROKE, FX_BEVEL, FX_INNER_SHADOW, FX_SATIN,
		FX_INNER_GLOW, FX_GRADIENT_OVERLAY, FX_COLOR_OVERLAY };
	static const AdjustKind adj[] = { ADJ_INVERT, ADJ_BLACK_WHITE, ADJ_POSTERIZE, ADJ_PHOTO_FILTER, ADJ_GRADIENT_MAP,
		ADJ_DESATURATE, ADJ_THRESHOLD };
	int before = g_s.doc->nlayers;
	cmd_run(&g_s, "layer.new");
	int i = g_s.doc->active;
	g_s.fg[0] = (float)rnd(); g_s.fg[1] = (float)rnd(); g_s.fg[2] = (float)rnd(); g_s.fg[3] = 1;
	g_s.bg[0] = (float)rnd(); g_s.bg[1] = (float)rnd(); g_s.bg[2] = (float)rnd(); g_s.bg[3] = 1;
	bool full = n % 8 == 7;
	int lo = 1024, hi = w * 3 / 4;
	int sw = full ? w : lo + (int)(rnd() * (hi - lo)), sh = full ? h : lo + (int)(rnd() * (hi - lo));
	double x0 = full ? 0 : rnd() * (w - sw), y0 = full ? 0 : rnd() * (h - sh);
	if (!full) {
		session_set_tool(&g_s, n % 2 ? TOOL_ELLIPSE_MARQUEE : TOOL_RECT_MARQUEE);
		tool_down(&g_s, x0, y0, 1.0f, 0);
		tool_move(&g_s, x0 + sw, y0 + sh, 1.0f, 0);
		tool_up(&g_s, x0 + sw, y0 + sh, 0);
	}
	session_set_tool(&g_s, TOOL_GRADIENT);
	g_s.grad.type = (GradientType)(n % 5);
	g_s.grad.preset = full ? 3 + n % 3 : n % 3 == 0 ? 1 : n % 6; /* full canvas: Spectrum/Sunset/Ocean */
	double a = rnd() * 6.283;
	tool_down(&g_s, x0 + sw / 2.0 - cos(a) * sw / 2, y0 + sh / 2.0 - sin(a) * sh / 2, 1.0f, 0);
	tool_up(&g_s, x0 + sw / 2.0 + cos(a) * sw / 2, y0 + sh / 2.0 + sin(a) * sh / 2, 0);
	if (!full) cmd_run(&g_s, "select.deselect");
	g_s.grad.type = GRAD_LINEAR;

	if (n % 3 == 0) { /* mask: an ellipse inside the region, every other one faded by a gradient */
		session_set_tool(&g_s, TOOL_ELLIPSE_MARQUEE);
		double mx = x0 + sw * 0.1, my = y0 + sh * 0.1;
		tool_down(&g_s, mx, my, 1.0f, 0);
		tool_move(&g_s, mx + sw * 0.8, my + sh * 0.8, 1.0f, 0);
		tool_up(&g_s, mx + sw * 0.8, my + sh * 0.8, 0);
		layer_add_mask(&g_s, false); /* reveals the selection; turns mask_edit on */
		cmd_run(&g_s, "select.deselect");
		if (n % 6 == 0) { /* on the mask: white to black across the region */
			float fg[4], bg[4];
			memcpy(fg, g_s.fg, sizeof fg); memcpy(bg, g_s.bg, sizeof bg);
			g_s.fg[0] = g_s.fg[1] = g_s.fg[2] = 1; g_s.bg[0] = g_s.bg[1] = g_s.bg[2] = 0;
			session_set_tool(&g_s, TOOL_GRADIENT);
			g_s.grad.preset = 0;
			tool_down(&g_s, x0, y0, 1.0f, 0);
			tool_up(&g_s, x0 + sw, y0 + sh, 0);
			memcpy(g_s.fg, fg, sizeof fg); memcpy(g_s.bg, bg, sizeof bg);
		}
		g_s.mask_edit = false;
	}
	if (n % 4 == 1) { /* a style of 1-3 effects, sized well past Photoshop's defaults */
		Fx fx;
		memset(&fx, 0, sizeof fx);
		int ne = 1 + (n / 4) % 3;
		for (int k = 0; k < ne; k++) {
			FxEffect *e = fx_ensure_kind(&fx, fxk[(n / 4 + k * 4) % 9]);
			if (!e) continue;
			e->size = e->kind == FX_STROKE ? 3.0f + (float)rnd() * 12.0f : 10.0f + (float)rnd() * 50.0f;
			e->distance = 5.0f + (float)rnd() * 40.0f;
			e->rgb[0] = (float)rnd(); e->rgb[1] = (float)rnd(); e->rgb[2] = (float)rnd();
		}
		layer_fx_set(&g_s, i, &fx, true);
	}
	if (n % 5 == 4) layer_set_blend(&g_s, i, modes[(n / 5) % 12]);
	if (n % 3 == 2) layer_set_opacity(&g_s, i, 0.35f + 0.65f * (float)rnd(), true);
	if (n % 7 == 3) { /* a clipped adjustment over this layer */
		g_s.doc->active = i;
		layer_new_adjustment(&g_s, adj[(n / 7) % 7]);
		cmd_run(&g_s, "layer.clippingMask");
	}
	if (n % 97 == 50) layer_new_adjustment(&g_s, adj[(n / 97) % 7]); /* the whole stack below */
	return g_s.doc->nlayers - before;
}

/* Every 64 heavy layers become a group (Pass Through, or Normal at reduced opacity every 3rd). */
static void group_block(int first, int last, int g) {
	if (last <= first) return;
	g_s.doc->active = first;
	layer_select(&g_s, first);
	layer_select_range(&g_s, last);
	int gi = layer_group_selected(&g_s);
	if (gi < 0) { printf("group %d: not made\n", g); return; }
	if (g % 3 == 2) { layer_set_blend(&g_s, gi, BLEND_NORMAL); layer_set_opacity(&g_s, gi, 0.8f, true); }
	layer_select(&g_s, gi);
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
	const char *tdir = getenv("PROBE_TRACE_DIR"); /* a capture of the drag, for tools/trace_summary.py */
	if (tdir) trace_capture_start();
	uint64_t t = plat_ticks();
	tool_down(&g_s, x, y, 1.0f, 0);
	{
		const CompCache *c = &g_s.cache;
		const Layer *L = g_s.doc->layers[layer];
		printf("  split: active %d group %llu lo %d hi %d above_from %d level %d | layer kind %d blend %d parent %llu\n",
			c->edit_active, (unsigned long long)c->edit_group, c->edit_lo, c->edit_hi, c->edit_ab_from, c->edit_level,
			L->kind, L->blend, (unsigned long long)L->parent_id);
	}
	frame_stats(ms_since(t) + settle(), &sum, &worst);
	for (int k = 1; k <= 30; k++) {
		t = plat_ticks();
		tool_move(&g_s, x + d * k, y + d * 0.5 * k, 1.0f, 0);
		double fms = ms_since(t) + settle();
		if (k <= 2) printf("  frame %d: %.1f ms\n", k, fms);
		frame_stats(fms, &sum, &worst);
	}
	{
		const TreeCache *tc = &g_s.cache.tree;
		printf("  tree cache: hits %ld (below %ld, above %ld) misses %ld evictions %ld, %zu of %zu MB\n", tc->hits, tc->below_hits,
			tc->above_hits, tc->misses, tc->evictions, tc->bytes >> 20, tc->budget >> 20);
	}
	t = plat_ticks();
	tool_up(&g_s, x + d * 30, y + d * 15, 0);
	double up = ms_since(t) + settle();
	char buf[128];
	snprintf(buf, sizeof buf, "move drag L%d: frame avg %.1f worst %.1f, up", layer, sum / 31, worst);
	line(buf, up);
	if (tdir) {
		wchar_t path[300];
		char summary[256];
		swprintf(path, 300, L"%hs\\drag-L%d.json", tdir, layer);
		trace_capture_stop(path, summary, sizeof summary);
	}
}

static bool layer_frame(int layer, double r[4]) {
	Rect b = engine_transform_bounds(g_s.doc, g_s.doc->layers[layer]);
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

/* --extend file n [limit_mb budget_mb out_dir]: opens a saved document, adds n heavy layers on top
 * (heavy_layer; every 64 of them grouped), then runs the timed suite. Its saves are the new
 * fixture: out_dir\giant-WxH-<layers>-heavy.pcc and .psb (default out_dir E:\cphoto-stress). */
static int extend_and_time(int argc, char **argv) {
	int nadd = atoi(argv[3]);
	g_limit_mb = argc > 4 ? (uint64_t)atoll(argv[4]) : 7500;
	int64_t budget_mb = argc > 5 ? atoll(argv[5]) : 2500;
	const char *dir = argc > 6 ? argv[6] : "E:\\cphoto-stress";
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
	printf("probe_giant --extend %s +%d heavy layers: limit %llu MB private, tile budget %lld MB, %d threads\n", argv[2], nadd,
		(unsigned long long)g_limit_mb, (long long)budget_mb, par_threads());
	uint64_t t = plat_ticks();
	if (!session_open_path(&g_s, wp)) { printf("open failed: %s\n", g_s.status); return 1; }
	line("open", ms_since(t));
	int w = g_s.doc->w, h = g_s.doc->h, start = g_s.doc->nlayers;
	printf("%dx%d, %d layers\n", w, h, start);
	fit_view();
	line("  ...first composite", settle());
	g_s.doc->active = g_s.doc->nlayers - 1;
	double build = 0, slow = 0;
	int block_first = g_s.doc->nlayers, groups = 0;
	for (int n = 0; n < nadd; n++) {
		t = plat_ticks();
		if (n % 64 == 0) block_first = g_s.doc->nlayers;
		heavy_layer(n, w, h);
		if (n % 64 == 63) group_block(block_first, g_s.doc->nlayers - 1, groups++);
		g_s.doc->active = g_s.doc->nlayers - 1;
		double ms = ms_since(t);
		build += ms;
		if (ms > slow) slow = ms;
		if ((n + 1) % 128 == 0 || n < 4) {
			char buf[112];
			snprintf(buf, sizeof buf, "heavy %d added, %d layers (slowest %.0f)", n + 1, g_s.doc->nlayers, slow);
			line(buf, ms);
		}
		if (private_mb() > g_limit_mb * 85 / 100) { /* keep room for the suite and the saves */
			printf("stopped adding at %d heavy layers: private %llu MB is past 85%% of the limit\n", n + 1,
				(unsigned long long)private_mb());
			nadd = n + 1;
			break;
		}
	}
	int masks = 0, styled = 0, adjs = 0, clipped = 0, grp = 0;
	for (int k = 0; k < g_s.doc->nlayers; k++) {
		const Layer *l = g_s.doc->layers[k];
		masks += l->has_mask; styled += l->fx && l->fx->on; adjs += l->kind == LAYER_ADJUSTMENT;
		clipped += l->clipped; grp += l->kind == LAYER_GROUP;
	}
	printf("added %d heavy layers in %.1f s (%.1f ms each): %d layers now, %d masks, %d styled, %d adjustments (%d clipped), %d groups\n",
		nadd, build / 1000, build / nadd, g_s.doc->nlayers, masks, styled, adjs, clipped, grp);
	line("composite after building", settle());
	t = plat_ticks();
	cache_invalidate_all(&g_s.cache);
	line("full recompose from scratch", settle());
	swprintf(pcc, 300, L"%s\\giant-%dx%d-%d-heavy.pcc", wdir, w, h, g_s.doc->nlayers);
	swprintf(psb, 300, L"%s\\giant-%dx%d-%d-heavy.psb", wdir, w, h, g_s.doc->nlayers);
	timed_suite(pcc, psb);
	return 0;
}

/* ---- --mixed: every layer kind cphoto has, so a PSB of N items stresses the reader and writer ----
 * Content goes into one of 64 cells (4 x 16 on a tall canvas, 8 x 8 on a square one). Kinds cycle:
 * raster (all blend modes, opacity, fill, masks), text (point and box), shapes, solid/gradient/pattern
 * fill layers, the 15 adjustments Photoshop also has (some masked by a selection, some clipped),
 * layer styles of 1-3 effects (also on text and shapes), smart objects (some with a smart filter, some
 * "via copy"), hidden, locked and clipped layers; every ~60 items a group (pass-through, normal at
 * reduced opacity, multiply), every 4 groups a group of them. cphoto writes text, shapes, fills and
 * smart objects to PSD as pixels; groups, masks, adjustments and effects as Photoshop's own records. */
static int g_cw, g_ch, g_cols;

static void cell_box(int n, double *x0, double *y0, double *bw, double *bh) {
	int c = (n * 37) % 64;
	double cx = (c % g_cols) * (double)g_cw, cy = (c / g_cols) * (double)g_ch;
	*bw = g_cw * (0.15 + 0.45 * rnd()); *bh = g_ch * (0.15 + 0.45 * rnd());
	*x0 = cx + rnd() * (g_cw - *bw); *y0 = cy + rnd() * (g_ch - *bh);
}

static void marquee(Tool t, double x0, double y0, double w, double h) {
	session_set_tool(&g_s, t);
	tool_down(&g_s, x0, y0, 1.0f, 0);
	tool_move(&g_s, x0 + w, y0 + h, 1.0f, 0);
	tool_up(&g_s, x0 + w, y0 + h, 0);
}

static void random_colors(void) {
	for (int k = 0; k < 3; k++) { g_s.fg[k] = (float)rnd(); g_s.bg[k] = (float)rnd(); }
	g_s.fg[3] = g_s.bg[3] = 1;
}

/* a raster layer: a dithered gradient in a box of its cell; returns its index */
static int mixed_raster(int n) {
	double x0, y0, w, h;
	cell_box(n, &x0, &y0, &w, &h);
	cmd_run(&g_s, "layer.new");
	random_colors();
	marquee(n % 3 == 1 ? TOOL_ELLIPSE_MARQUEE : TOOL_RECT_MARQUEE, x0, y0, w, h);
	session_set_tool(&g_s, TOOL_GRADIENT);
	g_s.grad.type = (GradientType)(n % 5);
	g_s.grad.preset = n % 3 == 0 ? 1 : 0;
	tool_down(&g_s, x0, y0, 1.0f, 0);
	tool_up(&g_s, x0 + w, y0 + h, 0);
	cmd_run(&g_s, "select.deselect");
	g_s.grad.type = GRAD_LINEAR;
	return g_s.doc->active;
}

static void mixed_mask(int n) {
	double x0, y0, w, h;
	cell_box(n, &x0, &y0, &w, &h);
	marquee(TOOL_ELLIPSE_MARQUEE, x0, y0, w, h);
	layer_add_mask(&g_s, false);
	cmd_run(&g_s, "select.deselect");
	g_s.mask_edit = false;
}

static void mixed_fx(int i, int n) {
	static const FxKind fxk[] = { FX_DROP_SHADOW, FX_OUTER_GLOW, FX_STROKE, FX_BEVEL, FX_INNER_SHADOW, FX_SATIN,
		FX_INNER_GLOW, FX_GRADIENT_OVERLAY, FX_COLOR_OVERLAY };
	Fx fx;
	memset(&fx, 0, sizeof fx);
	for (int k = 0; k < 1 + n % 3; k++) {
		FxEffect *e = fx_ensure_kind(&fx, fxk[(n + k * 4) % 9]);
		if (!e) continue;
		e->size = e->kind == FX_STROKE ? 2.0f + (float)rnd() * 4.0f : 4.0f + (float)rnd() * 12.0f;
		e->distance = 2.0f + (float)rnd() * 10.0f;
		e->rgb[0] = (float)rnd(); e->rgb[1] = (float)rnd(); e->rgb[2] = (float)rnd();
	}
	layer_fx_set(&g_s, i, &fx, true);
}

static void mixed_text(int n) {
	double x0, y0, w, h;
	cell_box(n, &x0, &y0, &w, &h);
	TextData td;
	text_data_init(&td);
	td.x = (float)x0; td.y = (float)y0;
	td.font_size = 10.0f + (float)(n % 15);
	if (n % 3 == 0) td.wrap_width = (float)w;
	char buf[96];
	snprintf(buf, sizeof buf, n % 3 == 0 ? "Note %d: box text that wraps inside its width" : "Label %d", n);
	text_set_plain(&td, buf);
	layer_new_text(&g_s, &td);
	text_data_free(&td);
}

static void mixed_shape(int n) {
	static const ShapeKind kinds[] = { SHAPE_RECT, SHAPE_ELLIPSE, SHAPE_POLYGON, SHAPE_STAR, SHAPE_TRIANGLE };
	double x0, y0, w, h;
	cell_box(n, &x0, &y0, &w, &h);
	ShapeData sd;
	memset(&sd, 0, sizeof sd);
	sd.kind = kinds[n % 5];
	sd.x = (float)x0; sd.y = (float)y0; sd.w = (float)w; sd.h = (float)h;
	sd.sides = 5 + n % 4; sd.inner_ratio = 0.5f; sd.corner_r = n % 2 ? 6.0f : 0.0f;
	sd.fill_kind = 1;
	sd.fill_rgb[0] = (float)rnd(); sd.fill_rgb[1] = (float)rnd(); sd.fill_rgb[2] = (float)rnd(); sd.fill_rgb[3] = 1;
	if (n % 3 == 0) { sd.stroke_kind = 1; sd.stroke_width = 2; sd.stroke_rgb[3] = 1; }
	layer_new_shape(&g_s, &sd, "shape");
}

static void mixed_fill(int n) {
	double x0, y0, w, h;
	cell_box(n, &x0, &y0, &w, &h);
	marquee(n % 2 ? TOOL_ELLIPSE_MARQUEE : TOOL_RECT_MARQUEE, x0, y0, w, h);
	float rgba[4] = { (float)rnd(), (float)rnd(), (float)rnd(), 1 };
	layer_new_fill(&g_s, (FillKind)(n % 3), rgba, NULL, n % 4, 0.5f + (float)(n % 3) * 0.25f, (float)(n % 90));
	cmd_run(&g_s, "select.deselect");
}

static const AdjustKind MIXED_ADJ[] = { ADJ_BRIGHTNESS_CONTRAST, ADJ_LEVELS, ADJ_CURVES, ADJ_EXPOSURE, ADJ_VIBRANCE,
	ADJ_HUE_SATURATION, ADJ_COLOR_BALANCE, ADJ_BLACK_WHITE, ADJ_PHOTO_FILTER, ADJ_CHANNEL_MIXER, ADJ_INVERT,
	ADJ_POSTERIZE, ADJ_THRESHOLD, ADJ_GRADIENT_MAP, ADJ_SELECTIVE_COLOR };

static void mixed_adjustment(int n) {
	if (n % 3 == 0) { double x0, y0, w, h; cell_box(n, &x0, &y0, &w, &h); marquee(TOOL_ELLIPSE_MARQUEE, x0, y0, w, h); }
	layer_new_adjustment(&g_s, MIXED_ADJ[n % 15]);
	cmd_run(&g_s, "select.deselect");
	layer_set_opacity(&g_s, g_s.doc->active, 0.4f + 0.6f * (float)rnd(), true);
}

static void mixed_smart(int n, bool via_copy) {
	int i = mixed_raster(n);
	if (!layer_convert_to_smart(&g_s, i)) return;
	if (n % 2 == 0) {
		FilterExParams ep;
		filter_ex_defaults(n % 4 ? FILTER_GAUSSIAN_BLUR : FILTER_ADD_NOISE, &ep);
		ep.base.radius = 2.0f; ep.base.amount = 8.0f;
		layer_smart_add_filter(&g_s, g_s.doc->active, (int)ep.base.kind, n % 4 ? "Gaussian Blur" : "Add Noise", &ep, sizeof ep);
	}
	if (via_copy) layer_new_smart_via_copy(&g_s, g_s.doc->active);
}

/* One item (or two: a clipped adjustment, a smart object via copy) of the cycle. `room` is how many
 * layers may still be added, so the document lands on exactly the target. */
static void mixed_item(int n, int room) {
	static const BlendMode modes[] = { BLEND_NORMAL, BLEND_MULTIPLY, BLEND_SCREEN, BLEND_OVERLAY, BLEND_SOFT_LIGHT,
		BLEND_HARD_LIGHT, BLEND_COLOR_DODGE, BLEND_COLOR_BURN, BLEND_LINEAR_BURN, BLEND_LINEAR_DODGE, BLEND_DARKEN,
		BLEND_LIGHTEN, BLEND_DIFFERENCE, BLEND_EXCLUSION, BLEND_HUE, BLEND_SATURATION, BLEND_COLOR, BLEND_LUMINOSITY,
		BLEND_VIVID_LIGHT, BLEND_LINEAR_LIGHT, BLEND_PIN_LIGHT, BLEND_HARD_MIX, BLEND_SUBTRACT, BLEND_DIVIDE,
		BLEND_DARKER_COLOR, BLEND_LIGHTER_COLOR, BLEND_DISSOLVE };
	int kind = room < 2 ? 0 : n % 20, i;
	switch (kind) {
	case 6: mixed_text(n); break;
	case 7: mixed_shape(n); break;
	case 8: mixed_fill(n); break;
	case 9: mixed_adjustment(n); break;
	case 10: mixed_raster(n); layer_new_adjustment(&g_s, MIXED_ADJ[(n / 20) % 15]); cmd_run(&g_s, "layer.clippingMask"); break;
	case 11: i = mixed_raster(n); mixed_fx(i, n / 20); break;
	case 12: mixed_smart(n, false); break;
	case 13: if (room >= 3) mixed_smart(n, true); else mixed_smart(n, false); break;
	case 14: i = mixed_raster(n); layer_set_visible(&g_s, i, false); break;
	case 15: i = mixed_raster(n); doc_layer_mut(g_s.doc, i)->locks.pixels = n % 40 == 15; doc_layer_mut(g_s.doc, i)->locks.transparent = n % 40 != 15; break;
	case 16: mixed_raster(n); cmd_run(&g_s, "layer.clippingMask"); break;
	case 17: mixed_text(n); mixed_fx(g_s.doc->active, n / 20); break;
	case 18: mixed_shape(n); mixed_fx(g_s.doc->active, n / 20 + 1); break;
	default:
		i = mixed_raster(n);
		layer_set_blend(&g_s, i, modes[(n / 2) % 27]);
		if (n % 3 == 2) layer_set_opacity(&g_s, i, 0.35f + 0.65f * (float)rnd(), true);
		if (n % 4 == 0) layer_set_fill(&g_s, i, 0.6f, true);
		if (n % 5 == 0) mixed_mask(n);
		break;
	}
}

/* Items until the document has `target` layers: a group every ~60, a group of the last 4 groups every 4th. */
static void mixed_items(int target, int *n) {
	int groups = 0, block_first = g_s.doc->nlayers, group4_first = block_first;
	double slow = 0;
	while (g_s.doc->nlayers < target) {
		uint64_t t = plat_ticks();
		mixed_item(*n, target - g_s.doc->nlayers);
		(*n)++;
		if (g_s.doc->nlayers - block_first >= 60 && g_s.doc->nlayers < target) {
			if (groups % 4 == 0) group4_first = block_first;
			group_block(block_first, g_s.doc->nlayers - 1, groups);
			groups++;
			if (groups % 4 == 0 && g_s.doc->nlayers < target) group_block(group4_first, g_s.doc->nlayers - 1, groups + 1000);
			block_first = g_s.doc->nlayers;
		}
		double ms = ms_since(t);
		if (ms > slow) slow = ms;
		guard("building");
	}
	printf("  items made %d, slowest %.0f ms\n", *n, slow);
}

/* Each copy of the seed gets its locks back (duplicating clears them), its own group blend and
 * opacity, a few repainted rasters and a few hidden or re-blended layers. */
static void mixed_vary(int unit) {
	(void)unit;
	int tops[256], ntop = 0;
	for (int i = 1; i < g_s.doc->nlayers && ntop < 256; i++) {
		const Layer *l = g_s.doc->layers[i];
		if (l->kind == LAYER_GROUP && l->parent_id == 0) tops[ntop++] = i;
	}
	if (ntop < 2) return;
	int lo0 = doc_group_span(g_s.doc, tops[0]), cnt = tops[0] - lo0 + 1, painted = 0;
	for (int u = 1; u < ntop; u++) {
		int top = tops[u], lo = doc_group_span(g_s.doc, top);
		if (top - lo + 1 != cnt) continue;
		for (int k = 0; k < cnt; k++) {
			Layer *l = doc_layer_mut(g_s.doc, lo + k);
			if (l->kind != LAYER_RASTER || l->locks.pixels || l->locks.transparent || !l->visible || rnd() > 0.05) continue;
			double x0, y0, w, h;
			cell_box(u * 131 + k, &x0, &y0, &w, &h);
			g_s.doc->active = lo + k;
			layer_select(&g_s, lo + k);
			random_colors();
			marquee(TOOL_RECT_MARQUEE, x0, y0, w, h);
			session_set_tool(&g_s, TOOL_GRADIENT);
			g_s.grad.type = (GradientType)((u + k) % 5);
			tool_down(&g_s, x0, y0, 1.0f, 0);
			tool_up(&g_s, x0 + w, y0 + h, 0);
			cmd_run(&g_s, "select.deselect");
			painted++;
		}
		for (int k = 0; k < cnt; k++) {
			const Layer *s = g_s.doc->layers[lo0 + k];
			Layer *l = doc_layer_mut(g_s.doc, lo + k);
			l->locks = s->locks;
			if (l->kind != LAYER_GROUP && rnd() < 0.03) layer_set_visible(&g_s, lo + k, false);
			else if (l->kind == LAYER_RASTER && rnd() < 0.05) layer_set_blend(&g_s, lo + k, (BlendMode)(1 + (u + k) % 20));
		}
		char name[64];
		snprintf(name, sizeof name, "unit %d", u);
		layer_rename(&g_s, top, name);
		if (u % 3 == 1) { layer_set_blend(&g_s, top, BLEND_NORMAL); layer_set_opacity(&g_s, top, 0.5f + 0.5f * (float)rnd(), true); }
		else if (u % 3 == 2) layer_set_blend(&g_s, top, (BlendMode)(1 + u % 20));
		guard("varying");
	}
	g_s.grad.type = GRAD_LINEAR;
	printf("  varied %d copies, %d rasters repainted\n", ntop - 1, painted);
}

/* --mixed w h n [limit_mb budget_mb out_dir]: builds n items (layers and groups, the Background
 * counted), times them, saves .pcc and .psb and reopens both (timed_suite). */
static int mixed_and_time(int argc, char **argv) {
	int w = atoi(argv[2]), h = atoi(argv[3]), want = atoi(argv[4]);
	g_limit_mb = argc > 5 ? (uint64_t)atoll(argv[5]) : 6500;
	int64_t budget_mb = argc > 6 ? atoll(argv[6]) : 2000;
	const char *dir = argc > 7 ? argv[7] : "E:\\cphoto-stress";
	par_init(); io_init(); trace_init(); trace_set_enabled(true);
	CreateDirectoryW(L"E:\\cphoto-scratch", NULL);
	CreateDirectoryA(dir, NULL);
	if (budget_mb > 0 && !spill_configure(L"E:\\cphoto-scratch", budget_mb << 20)) { SpillStats ss; spill_stats(&ss); printf("scratch: %s\n", ss.last_error); }
	session_init(&g_s, (Services){ .rasterize_text = probe_rasterize });
	g_s.grad.non_destructive = false;
	g_s.grad.dither = true;
	printf("probe_giant --mixed: %dx%d, %d items, limit %llu MB private, tile budget %lld MB, %d threads\n", w, h, want,
		(unsigned long long)g_limit_mb, (long long)budget_mb, par_threads());
	uint64_t t = plat_ticks();
	session_new_document(&g_s, w, h, 0, "giant-mixed");
	g_cols = h > w ? 4 : 8;
	g_cw = w / g_cols; g_ch = h / (64 / g_cols);
	fit_view();
	line("new document", ms_since(t));
	/* As in the Photoshop builder: one seed unit (a top group of every kind) made item by item, then
	 * doubled by duplicating every top group (copies share tiles, so this is cheap), then each copy
	 * varied so the units differ where it counts, then topped up item by item to the exact count. */
	uint64_t t_all = plat_ticks();
	int unit = (want - 1) / 64;
	if (unit < 2) unit = want - 1;
	int n = 0;
	mixed_items(1 + unit - 1, &n);                          /* the seed's items; the last slot is its group */
	group_block(1, g_s.doc->nlayers - 1, 1);
	line("seed unit", ms_since(t_all));
	int units = 1;
	while (1 + 2 * units * (unit) <= want) {
		t = plat_ticks();
		for (int i = g_s.doc->nlayers - 1; i >= 1; i--) {
			const Layer *l = g_s.doc->layers[i];
			if (l->kind == LAYER_GROUP && l->parent_id == 0) { layer_group_duplicate(&g_s, i); i = doc_group_span(g_s.doc, i); }
		}
		units *= 2;
		char buf[64];
		snprintf(buf, sizeof buf, "double -> %d units, %d items", units, g_s.doc->nlayers);
		line(buf, ms_since(t));
		guard("doubling");
	}
	t = plat_ticks();
	mixed_vary(unit);
	line("vary copies", ms_since(t));
	guard("varying");
	t = plat_ticks();
	mixed_items(want, &n);
	line("top up", ms_since(t));
	double build = ms_since(t_all);
	int count[8] = { 0 };
	for (int i = 0; i < g_s.doc->nlayers; i++) count[g_s.doc->layers[i]->kind]++;
	printf("built %d items in %.1f s: raster %d, group %d, adjustment %d, fill %d, text %d, shape %d, smart %d\n",
		g_s.doc->nlayers, build / 1000, count[LAYER_RASTER], count[LAYER_GROUP], count[LAYER_ADJUSTMENT],
		count[LAYER_FILL], count[LAYER_TEXT], count[LAYER_SHAPE], count[LAYER_SMART]);
	line("composite after building", settle());
	wchar_t wdir[300], pcc[300], psb[300];
	MultiByteToWideChar(CP_UTF8, 0, dir, -1, wdir, 300);
	swprintf(pcc, 300, L"%s\\giant-mixed-%dx%d-%d.pcc", wdir, w, h, want);
	swprintf(psb, 300, L"%s\\giant-mixed-%dx%d-%d.psb", wdir, w, h, want);
	timed_suite(pcc, psb);
	return 0;
}

int main(int argc, char **argv) {
	if (argc >= 5 && !strcmp(argv[1], "--mixed")) return mixed_and_time(argc, argv);
	if (argc >= 4 && !strcmp(argv[1], "--extend")) return extend_and_time(argc, argv);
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
		/* the topmost top-level group, as a Move with auto-select picks it in the app */
		for (int i = g_s.doc->nlayers - 1; i > 0; i--)
			if (g_s.doc->layers[i]->kind == LAYER_GROUP && g_s.doc->layers[i]->parent_id == 0) { move_drag(i, g_s.doc->w); break; }
		return 0;
	}
	if (argc >= 3 && !strcmp(argv[1], "--open")) return open_and_time(argc, argv);
	if (argc < 4) {
		printf("usage: probe_giant w h layers [limit_mb budget_mb out_dir]   build a document, time it, save it\n"
			"       probe_giant --open file.pcc|psb [limit_mb budget_mb out_dir]   time a saved one (no build)\n"
			"       probe_giant --drag file.pcc level [budget_mb]   one Move drag at a view level\n"
			"       probe_giant --extend file.pcc n [limit_mb budget_mb out_dir]   add n heavy layers, time, save as *-heavy\n");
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
	while (top > 0 && g_s.doc->layers[top]->kind != LAYER_RASTER) top--; /* not a group or an adjustment */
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
