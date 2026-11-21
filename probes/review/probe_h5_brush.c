/* Review probe: cost of H5's cache_hist_save during a brush stroke on a plain photo-sized document
 * (few layers, so no edit split). Times each stroke frame (tool_move + cache_update) and counts
 * how many frames ended in a whole-level-0 copy. Run once as is and once with CPHOTO_HIST_CACHE_SWAP=0. */
#include "engine.h"
#include "compose.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>
#include <stdlib.h>

static Session g_s;

int main(void) {
	trace_init();
	session_init(&g_s, (Services){ 0 });
	session_new_document(&g_s, 6000, 4000, 0, "h5");
	cmd_run(&g_s, "layer.new");
	cmd_run(&g_s, "layer.new");
	while (!rect_is_empty(cache_update(&g_s.cache, g_s.doc))) {}
	session_set_tool(&g_s, TOOL_BRUSH);
	g_s.brush.size = 40;
	double total = 0, worst = 0;
	int frames = 0;
	for (int stroke = 0; stroke < 4; stroke++) {
		int y = 500 + stroke * 700;
		tool_down(&g_s, 300, y, 1.0f, 0);
		while (!rect_is_empty(cache_update(&g_s.cache, g_s.doc))) {}
		for (int i = 1; i <= 60; i++) {
			uint64_t t0 = plat_ticks();
			tool_move(&g_s, 300 + i * 80, y + (i & 1) * 30, 1.0f, 0);
			while (!rect_is_empty(cache_update(&g_s.cache, g_s.doc))) {}
			double ms = (double)(plat_ticks() - t0) * 1000.0 / (double)plat_tick_freq();
			total += ms; if (ms > worst) worst = ms; frames++;
		}
		tool_up(&g_s, 300 + 60 * 80, y, 0);
		while (!rect_is_empty(cache_update(&g_s.cache, g_s.doc))) {}
	}
	printf("H5 %s: %d stroke frames, avg %.2f ms, worst %.2f ms, hist slot bytes %zu/%zu\n",
		cphoto_env_on("CPHOTO_HIST_CACHE_SWAP") ? "on " : "off", frames, total / frames, worst,
		g_s.cache.hist_snap[0].bytes, g_s.cache.hist_snap[1].bytes);
	return 0;
}
