/* Probe (not a gate): work per pointer step of a Move Tool drag on a two-layer document whose top
 * layer covers the whole canvas, like a placed photo. Prints counts and times per step:
 * the engine part (tool_move) and the composite update (cache_update). The window's canvas redraw
 * (app_canvas.c) is not included.
 *   probe_move.exe [width height steps] */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>
#include <stdlib.h>

static Session g_s;

static void stroke(double x0, double y0, double x1, double y1, float r, float g, float b) {
	session_set_tool(&g_s, TOOL_BRUSH);
	g_s.fg[0] = r; g_s.fg[1] = g; g_s.fg[2] = b; g_s.fg[3] = 1;
	tool_down(&g_s, x0, y0, 1.0f, 0);
	for (int i = 1; i <= 16; i++) tool_move(&g_s, x0 + (x1 - x0) * i / 16.0, y0 + (y1 - y0) * i / 16.0, 1.0f, 0);
	tool_up(&g_s, x1, y1, 0);
}

static int cmp_d(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return (x > y) - (x < y); }

int main(int argc, char **argv) {
	int w = argc > 2 ? atoi(argv[1]) : 3000, h = argc > 2 ? atoi(argv[2]) : 2000;
	int steps = argc > 3 ? atoi(argv[3]) : 40;
	par_init();
	trace_init();
	trace_set_enabled(true);
	session_init(&g_s, (Services){ 0 });
	session_new_document(&g_s, w, h, 0, "probe-move");
	cmd_run(&g_s, "layer.new");
	g_s.fg[0] = 0.3f; g_s.fg[1] = 0.6f; g_s.fg[2] = 0.8f; g_s.fg[3] = 1;
	cmd_run(&g_s, "edit.fillForeground");                 /* the "photo": every tile of the canvas */
	g_s.brush.size = 120;
	stroke(0, 0, w, h, 0.9f, 0.2f, 0.1f);                  /* vary the content */
	stroke(w, 0, 0, h, 0.1f, 0.8f, 0.2f);
	while (!rect_is_empty(cache_update(&g_s.cache, g_s.doc))) {}
	trace_frame_end();

	session_set_tool(&g_s, TOOL_MOVE);
	double *t_move = malloc(sizeof(double) * steps), *t_comp = malloc(sizeof(double) * steps);
	int64_t composed = 0, created = 0, freed = 0, allocs = 0, bytes = 0;
	tool_down(&g_s, w / 2.0, h / 2.0, 1.0f, 0);
	trace_frame_end();
	for (int i = 1; i <= steps; i++) {
		int64_t a = plat_ticks();
		tool_move(&g_s, w / 2.0 + i * 7, h / 2.0 + i * 3, 1.0f, 0);
		int64_t b = plat_ticks();
		cache_update(&g_s.cache, g_s.doc);
		int64_t c = plat_ticks();
		trace_frame_end();
		t_move[i - 1] = trace_ticks_ms(b - a);
		t_comp[i - 1] = trace_ticks_ms(c - b);
		composed += trace_counter_last(C_TILES_COMPOSED);
		created += trace_counter_last(C_TILE_CREATED);
		freed += trace_counter_last(C_TILE_FREED);
		allocs += trace_counter_last(C_ALLOCS);
		bytes += trace_counter_last(C_ALLOC_BYTES);
	}
	tool_up(&g_s, w / 2.0 + steps * 7, h / 2.0 + steps * 3, 0);
	qsort(t_move, steps, sizeof *t_move, cmp_d);
	qsort(t_comp, steps, sizeof *t_comp, cmp_d);
	int tiles = g_s.cache.tw * g_s.cache.th;
	printf("probe_move: %dx%d, %d canvas tiles, 2 layers, %d steps\n", w, h, tiles, steps);
	printf("  per step: tiles composed %.1f, tiles created %.1f, freed %.1f, allocs %.1f, MB allocated %.1f\n",
		(double)composed / steps, (double)created / steps, (double)freed / steps, (double)allocs / steps, bytes / 1048576.0 / steps);
	printf("  tool_move ms  p50 %.1f  p95 %.1f\n", t_move[steps / 2], t_move[steps * 95 / 100]);
	printf("  compose   ms  p50 %.1f  p95 %.1f\n", t_comp[steps / 2], t_comp[steps * 95 / 100]);
	return 0;
}
