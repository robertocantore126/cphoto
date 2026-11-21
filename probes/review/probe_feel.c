/* Review probe: what the user waits for, old build vs new. Opens a document, fits it in a
 * 1600x1000 view like the app (progressive compose, 8 ms slices, view level from zoom), then for
 * effects off/on, hide/show and a Free Transform measures, frame by frame at a 16 ms cadence the
 * way app_tick + canvas_render drive the cache:
 *   first  = the first frame after the edit (what shows up at once)
 *   worst  = the longest single frame on the UI thread until settled
 *   sharp  = wall time until nothing is dirty, pending or being refined
 * Usage: probe_feel <doc> [budget_mb]. Same source builds against both trees. */
#include "engine.h"
#include "compose.h"
#include "io.h"
#include "plat.h"
#include "spill.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

static Session g_s;

static double now_ms(void) { return (double)plat_ticks() * 1000.0 / (double)plat_tick_freq(); }

static void app_tick_like(Session *s) {
	cache_async_poll(&s->cache);
	if (!cache_async_busy(&s->cache) && (cache_bg_pending(&s->cache) || cache_refine_pending(&s->cache)))
		cache_async_kick(&s->cache, s->doc);
}

static int fit_level(const Document *d) {
	double zoom = fmin(1600.0 / d->w, 1000.0 / d->h);
	return zoom < 1.0 ? (int)floor(log2(1.0 / zoom)) : 0;
}

static void frame_setup(Session *s) {
	s->cache.view_rect = rect_make(0, 0, s->doc->w, s->doc->h);
	s->cache.preview_level = s->cache.levels > 0 ? imin(fit_level(s->doc), s->cache.levels - 1) : 0;
	s->cache.progressive = cphoto_env_on("CPHOTO_PROGRESSIVE_COMPOSE");
	s->cache.slice_ms = 8.0f;
}

typedef struct { double first, worst, sharp; int frames; } Feel;

/* frames until settled; edit_ms is the time the edit call itself took on the UI thread */
static Feel run_frames(Session *s, double edit_ms) {
	Feel f = { 0 };
	double t0 = now_ms() - edit_ms;
	for (int i = 0; i < 4000; i++) {
		double fs = now_ms();
		frame_setup(s);
		Rect ch = cache_update(&s->cache, s->doc);
		app_tick_like(s);
		double ms = now_ms() - fs;
		if (i == 0) { ms += edit_ms; f.first = ms; }
		if (ms > f.worst) f.worst = ms;
		f.frames++;
		bool busy = cache_async_busy(&s->cache) || cache_refine_pending(&s->cache) || cache_bg_pending(&s->cache);
		if (rect_is_empty(ch) && !busy) break;
		double left = 16.0 - (now_ms() - fs);
		if (left > 1.0) plat_sleep((int)left);
	}
	f.sharp = now_ms() - t0;
	return f;
}

static void settle(Session *s) {
	run_frames(s, 0);
	cache_async_wait(&s->cache);
}

static void report(const char *what, Feel f) {
	printf("  %-28s first %8.1f ms  worst %8.1f ms  sharp %8.1f ms  (%d frames)\n", what, f.first, f.worst, f.sharp, f.frames);
}

int main(int argc, char **argv) {
	if (argc < 2) { printf("usage: probe_feel <doc> [budget_mb]\n"); return 2; }
	trace_init();
	if (argc >= 3) spill_configure(L"E:\\cphoto-scratch", (int64_t)atoi(argv[2]) << 20);
	session_init(&g_s, (Services){ 0 });
	wchar_t path[512];
	MultiByteToWideChar(CP_UTF8, 0, argv[1], -1, path, 512);
	double t = now_ms();
	if (!session_open_path(&g_s, path)) { printf("open failed\n"); return 1; }
	printf("%s: %dx%d, %d layers, open %.0f ms\n", argv[1], g_s.doc->w, g_s.doc->h, g_s.doc->nlayers, now_ms() - t);
	t = now_ms();
	settle(&g_s);
	printf("  first full picture (sharp) %.0f ms\n", now_ms() - t);

	Document *d = g_s.doc;
	int fx_li = -1, top_li = -1;
	for (int i = d->nlayers - 1; i >= 0; i--) {
		const Layer *l = d->layers[i];
		if (!l->visible) continue;
		if (fx_li < 0 && l->fx && l->fx->on && l->fx->n > 0 && i < d->nlayers * 3 / 4) fx_li = i;
		if (top_li < 0 && l->kind == LAYER_RASTER && l->parent_id == 0 && i > d->nlayers / 2) top_li = i;
	}
	int mid = d->nlayers / 2;
	while (mid > 0 && (!d->layers[mid]->visible || d->layers[mid]->kind != LAYER_RASTER)) mid--;
	printf("  layers: effects %d, mid %d, transform %d\n", fx_li, mid, top_li);

	if (fx_li >= 0) {
		for (int k = 0; k < 2; k++) {
			t = now_ms(); layer_fx_toggle_all(&g_s, fx_li); report("effects off", run_frames(&g_s, now_ms() - t));
			t = now_ms(); layer_fx_toggle_all(&g_s, fx_li); report("effects on", run_frames(&g_s, now_ms() - t));
		}
	}
	for (int k = 0; k < 2; k++) {
		t = now_ms(); layer_set_visible(&g_s, mid, false); report("hide mid layer", run_frames(&g_s, now_ms() - t));
		t = now_ms(); layer_set_visible(&g_s, mid, true); report("show mid layer", run_frames(&g_s, now_ms() - t));
	}
	int tl = top_li >= 0 ? top_li : mid;
	for (int k = 0; k < 2; k++) {
		g_s.doc->active = tl;
		Rect br = engine_transform_bounds(g_s.doc, g_s.doc->layers[tl]);
		if (rect_is_empty(br)) br = rect_make(0, 0, g_s.doc->w, g_s.doc->h);
		double sr[4] = { br.x0, br.y0, br.x1, br.y1 };
		double q[4][2] = { { br.x0 + 10, br.y0 + 5 }, { br.x1 - 5, br.y0 + 10 }, { br.x1 - 10, br.y1 - 5 }, { br.x0 + 5, br.y1 - 10 } };
		t = now_ms();
		engine_transform_apply_quad(&g_s, sr, q, INTERP_BILINEAR, "Free Transform");
		report("free transform commit", run_frames(&g_s, now_ms() - t));
		t = now_ms(); history_undo(&g_s); report("undo transform", run_frames(&g_s, now_ms() - t));
	}
	PlatMemory pm;
	plat_process_memory(&pm);
	printf("  memory: private %.0f MB (peak %.0f), working set peak %.0f MB\n", pm.private_bytes / 1048576.0,
		pm.peak_private_bytes / 1048576.0, pm.peak_working_set / 1048576.0);
	session_close_document(&g_s);
	return 0;
}
