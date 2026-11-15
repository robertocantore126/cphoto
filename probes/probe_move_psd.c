/* Probe (not a gate): a Move Tool drag on a real PSD/PSB, the composite update per pointer step
 * with the kept backdrop (compose.c cache_backdrop_begin) and without it. Two cases: the topmost
 * pixel layer, and a new layer pasted on top (a filled rectangle, like edit.paste).
 *   probe_move_psd.exe [--budget-mb N] [--steps N] file.psd */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "spill.h"
#include "io.h"
#include "psd_fx.h"
#include <string.h>
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>
#include <stdlib.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h> /* CommandLineToArgvW: without its prototype C truncates the pointer to int */

static Session g_s;
static int g_stride = 1; /* --stride N: N times the pointer travel per step (a wide, fast drag) */
static bool g_plain;      /* --plain: skip the per-effect cases */
static int g_level;       /* --level N: the canvas shows pyramid level N (zoom 1/2^N) */

static int cmp_d(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return (x > y) - (x < y); }

static void settle(void) { while (!rect_is_empty(cache_update(&g_s.cache, g_s.doc))) {} }

static void drag(const char *what, int li, int steps, bool backdrop) {
	layer_select(&g_s, li);
	session_set_tool(&g_s, TOOL_MOVE);
	settle();
	trace_frame_end();
	double cx = g_s.doc->w / 2.0, cy = g_s.doc->h / 2.0;
	g_s.cache.preview_level = g_level;
	tool_down(&g_s, cx, cy, 1.0f, 0);
	if (!backdrop) cache_backdrop_end(&g_s.cache);
	double *t = malloc(sizeof(double) * steps);
	int64_t composed = 0;
	for (int i = 1; i <= steps; i++) {
		tool_move(&g_s, cx + i * 9 * g_stride, cy + i * 4 * g_stride, 1.0f, 0);
		int64_t a = plat_ticks();
		cache_update(&g_s.cache, g_s.doc);
		t[i - 1] = trace_ticks_ms(plat_ticks() - a);
		trace_frame_end();
		composed += trace_counter_last(C_TILES_COMPOSED);
	}
	tool_cancel(&g_s);
	qsort(t, steps, sizeof *t, cmp_d);
	printf("  %-34s backdrop %-3s  tiles/step %5.1f  compose ms: first-sorted %6.1f  p50 %6.1f  p95 %6.1f\n", what,
		backdrop ? "on" : "off", (double)composed / steps, t[0], t[steps / 2], t[steps * 95 / 100]);
	free(t);
}

int main(void) {
	int argc = 0;
	wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
	int64_t budget = 0;
	int steps = 20;
	const wchar_t *path = NULL;
	for (int i = 1; i < argc; i++) {
		if (!wcscmp(argv[i], L"--budget-mb") && i + 1 < argc) budget = _wtoi64(argv[++i]) << 20;
		else if (!wcscmp(argv[i], L"--steps") && i + 1 < argc) steps = _wtoi(argv[++i]);
		else if (!wcscmp(argv[i], L"--stride") && i + 1 < argc) g_stride = _wtoi(argv[++i]);
		else if (!wcscmp(argv[i], L"--plain")) g_plain = true;
		else if (!wcscmp(argv[i], L"--level") && i + 1 < argc) g_level = _wtoi(argv[++i]);
		else path = argv[i];
	}
	if (!path) { printf("usage: probe_move_psd.exe [--budget-mb N] [--steps N] file.psd\n"); return 2; }
	setvbuf(stdout, NULL, _IONBF, 0);
	par_init();
	io_init();
	trace_init();
	trace_set_enabled(true);
	if (budget > 0) { CreateDirectoryW(L"E:\\cphoto-scratch", NULL); spill_configure(L"E:\\cphoto-scratch", budget); }
	session_init(&g_s, (Services){ 0 });
	if (!session_open_path(&g_s, path)) { printf("could not open the file\n"); return 1; }
	settle();
	printf("probe_move_psd: %dx%d, %d layers, %d canvas tiles, %d steps\n", g_s.doc->w, g_s.doc->h, g_s.doc->nlayers,
		g_s.cache.tw * g_s.cache.th, steps);

	int top = -1;
	for (int i = g_s.doc->nlayers - 1; i > 0 && top < 0; i--) {
		const Layer *l = &g_s.doc->layers[i];
		if (l->kind == LAYER_RASTER && l->parent_id == 0 && !l->clipped) top = i;
	}
	if (top > 0) {
		drag("topmost top-level pixel layer", top, steps, false);
		drag("topmost top-level pixel layer", top, steps, true);
	}
	/* what keeps the top from being flattened: the top-level layers from the top down that are not
	 * plain Normal, with why (a rough copy of compose.c flat_ok, for reading only) */
	int shown = 0;
	for (int i = g_s.doc->nlayers - 1; i > 0 && shown < 25; i--) {
		const Layer *l = &g_s.doc->layers[i];
		if (l->parent_id != 0 || !l->visible) continue;
		const char *why = NULL;
		if (l->kind == LAYER_ADJUSTMENT) why = "adjustment";
		else if (l->knockout) why = "knockout";
		else if (!layer_blend_if_is_default(l)) why = "blend if";
		else if (l->blend != BLEND_NORMAL && !(l->kind == LAYER_GROUP && l->blend == BLEND_PASS_THROUGH)) why = "blend mode";
		else if (l->fx_stack) {
			for (int k = 0; k < l->fx_stack->next && !why; k++) if (l->fx_stack->ext[k].blend != BLEND_NORMAL) why = "effect under, not Normal";
			for (int k = 0; k < l->fx_stack->nover && !why; k++) if (l->fx_stack->over[k].blend != BLEND_NORMAL) why = "effect over, not Normal";
		}
		if (l->kind == LAYER_GROUP && l->blend == BLEND_PASS_THROUGH && !why) why = "(pass-through group: depends on children)";
		if (why) { printf("    layer %d '%s' kind %d blend %d: %s\n", i, l->name, l->kind, l->blend, why); shown++; }
	}
	/* layers lower in the stack: everything above them is still composed per step */
	for (int q = 1; q <= 3; q++) {
		int want = g_s.doc->nlayers * (4 - q) / 4, mid = -1;
		for (int i = want; i > 0 && mid < 0; i--) {
			const Layer *l = &g_s.doc->layers[i];
			if (l->kind == LAYER_RASTER && l->parent_id == 0 && !l->clipped) mid = i;
		}
		if (mid <= 0) continue;
		char what[64];
		snprintf(what, sizeof what, "layer %d of %d", mid, g_s.doc->nlayers);
		drag(what, mid, steps, true);
	}
	/* a pasted layer: a rectangle over half the canvas on a new top layer, plain and then with each
	 * layer effect alone (its default settings) */
	for (int kind = -1; kind < (g_plain ? 0 : FX_KIND_COUNT); kind++) {
		layer_select(&g_s, g_s.doc->nlayers - 1);
		cmd_run(&g_s, "layer.new");
		float c[4] = { 0.8f, 0.3f, 0.2f, 1.0f };
		int w = g_s.doc->w, h = g_s.doc->h;
		surface_fill_rect(&doc_active(g_s.doc)->pixels, rect_make(w / 4, h / 4, w * 3 / 4, h * 3 / 4), c);
		session_invalidate(&g_s, doc_bounds(g_s.doc));
		char what[64] = "pasted layer on top";
		if (kind >= 0) {
			Fx fx;
			memset(&fx, 0, sizeof fx);
			fx_ensure_kind(&fx, (FxKind)kind);
			int64_t a = plat_ticks();
			layer_fx_set(&g_s, g_s.doc->active, &fx, true);
			double build = trace_ticks_ms(plat_ticks() - a);
			snprintf(what, sizeof what, "pasted + %s", fx_kind_label((FxKind)kind));
			printf("  %-34s effect built in %.0f ms\n", what, build);
		}
		drag(what, g_s.doc->active, steps, false);
		drag(what, g_s.doc->active, steps, true);
		cmd_run(&g_s, "layer.delete");
	}
	return 0;
}
