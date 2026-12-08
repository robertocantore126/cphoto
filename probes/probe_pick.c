/* Probe (not a gate): the cost of a Move Tool click with Auto-Select on a real document, split into
 * the layer pick (layer_pick_at), the press (tool_down: pick + drag setup), the release (tool_up)
 * and the composite catch-up after it. A click that only changes the layer should cost the pick.
 *   probe_pick.exe [--points N] file.pcc */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "io.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>
#include <stdlib.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h> /* CommandLineToArgvW: without its prototype C truncates the pointer to int */

static Session g_s;

static void settle(void) { while (!rect_is_empty(cache_update(&g_s.cache, g_s.doc))) {} }

int main(void) {
	int argc = 0;
	wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
	int points = 12;
	const wchar_t *path = NULL;
	for (int i = 1; i < argc; i++) {
		if (!wcscmp(argv[i], L"--points") && i + 1 < argc) points = _wtoi(argv[++i]);
		else path = argv[i];
	}
	if (!path) { printf("usage: probe_pick.exe [--points N] file.pcc\n"); return 2; }
	setvbuf(stdout, NULL, _IONBF, 0);
	par_init();
	io_init();
	trace_init();
	session_init(&g_s, (Services){ 0 });
	int64_t t0 = plat_ticks();
	if (!session_open_path(&g_s, path)) { printf("could not open the file\n"); return 1; }
	double open_ms = trace_ticks_ms(plat_ticks() - t0);
	t0 = plat_ticks();
	settle();
	printf("probe_pick: %dx%d, %d layers, open %.0f ms, first composite %.0f ms\n", g_s.doc->w, g_s.doc->h,
		g_s.doc->nlayers, open_ms, trace_ticks_ms(plat_ticks() - t0));
	session_set_tool(&g_s, TOOL_MOVE);
	g_s.move_auto_select = true;
	Document *d = g_s.doc;
	for (int k = 0; k < points; k++) {
		double x = d->w * (0.1 + 0.8 * ((k * 7) % points) / (double)imax(1, points - 1));
		double y = d->h * (0.1 + 0.8 * ((k * 5) % points) / (double)imax(1, points - 1));
		int before = d->active;
		int64_t a = plat_ticks();
		int pick = layer_pick_at(d, (int)x, (int)y);
		int64_t b = plat_ticks();
		tool_down(&g_s, x, y, 1.0f, 0);
		int64_t c = plat_ticks();
		tool_up(&g_s, x, y, 0);
		int64_t e = plat_ticks();
		settle();
		int64_t f = plat_ticks();
		printf("  click %2d at %5.0f,%5.0f  layer %4d -> %4d  pick %7.2f ms  press %8.2f ms  release %8.2f ms  catch-up %8.2f ms\n",
			k, x, y, before, pick, trace_ticks_ms(b - a), trace_ticks_ms(c - b), trace_ticks_ms(e - c), trace_ticks_ms(f - e));
	}
	return 0;
}
