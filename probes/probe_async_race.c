/* Probe for 7df152f: edit Session/Document on the main thread while compose_async refines.
 * Exercises the paths that app.c does NOT guard with cache_async_wait (layer_set_opacity,
 * cmd_run via key/panel, tool_move, cache_px reads) and measures cache_invalidate stall. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>
#include <string.h>

static double ms_since(uint64_t t0) {
	return (double)(plat_ticks() - t0) * 1000.0 / (double)plat_tick_freq();
}

static void stroke(Session *s, double x0, double y0, double x1, double y1, float r, float g, float b) {
	session_set_tool(s, TOOL_BRUSH);
	s->fg[0] = r; s->fg[1] = g; s->fg[2] = b; s->fg[3] = 1.0f;
	tool_down(s, x0, y0, 1.0f, 0);
	for (int i = 1; i <= 16; i++)
		tool_move(s, x0 + (x1 - x0) * i / 16.0, y0 + (y1 - y0) * i / 16.0, 1.0f, 0);
	tool_up(s, x1, y1, 0);
}

int main(void) {
	par_init(); trace_init();
	Session s;
	session_init(&s, (Services){ 0 });
	session_new_document(&s, 4096, 4096, 0, "async-race");
	s.brush.size = 48;
	for (int i = 0; i < 16; i++) {
		cmd_run(&s, "layer.new");
		stroke(&s, 50 + i * 30, 50, 3950 - i * 30, 3950, (i & 1) ? 0.9f : 0.2f, 0.4f, 0.7f);
	}
	/* Trigger reduced-level compose so c->pending is populated for level-0 refinement. */
	s.cache.progressive = true;
	s.cache.preview_level = 2;
	s.cache.view_rect = rect_make(0, 0, 4096, 4096);
	cache_invalidate_all(&s.cache);
	cache_update(&s.cache, s.doc);
	printf("probe_async_race: initial pending=%d\n", (int)cache_refine_pending(&s.cache));

	double max_wait_ms = 0.0;
	for (int iter = 0; iter < 40; iter++) {
		cache_invalidate_all(&s.cache);
		cache_update(&s.cache, s.doc);
		cache_async_kick(&s.cache, s.doc);
		plat_sleep(1); /* let worker enter cache_refine_step */
		uint64_t t0 = plat_ticks();
		/* Edit on main thread while worker is refining! */
		if (iter % 2 == 0) {
			cmd_run(&s, "layer.new");
			stroke(&s, 100, 100 + iter * 10, 800, 900, 0.8f, 0.2f, 0.3f);
			cmd_run(&s, "layer.delete");
		} else {
			int al = s.doc->active;
			layer_set_opacity(&s, al, 0.5f + 0.01f * (iter % 40), false);
		}
		double dt = ms_since(t0);
		if (dt > max_wait_ms) max_wait_ms = dt;
		(void)cache_px(&s.cache, 0, 100, 100);
		cache_update(&s.cache, s.doc);
		cache_async_poll(&s.cache);
	}
	cache_async_wait(&s.cache);
	cache_refine_all(&s.cache, s.doc);
	printf("probe_async_race: completed 40 iterations, max cache_invalidate stall=%.2f ms\n", max_wait_ms);
	session_close_document(&s);
	return 0;
}
