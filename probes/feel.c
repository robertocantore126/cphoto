/* App-like feel probe (A0): navigation + layer editing at bottom/mid/top/deep-group + memory.
 * Usage: feel.exe <doc> [budget_mb] */
#define PC_MEM_TAG MEM_MISC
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
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

static Session g_s;

static double now_ms(void) { return (double)plat_ticks() * 1000.0 / (double)plat_tick_freq(); }

static void app_tick_like(Session *s) {
	cache_async_poll(&s->cache);
	if (!cache_async_busy(&s->cache) && (cache_bg_pending(&s->cache) || cache_refine_pending(&s->cache)))
		cache_async_kick(&s->cache, s->doc);
}

static void view_setup(Session *s, Rect vr, double zoom) {
	s->cache.view_rect = vr;
	int lv = zoom < 1.0 ? (int)floor(log2(1.0 / zoom)) : 0;
	s->cache.preview_level = s->cache.levels > 0 ? iclamp(lv, 0, s->cache.levels - 1) : 0;
	s->cache.progressive = cphoto_env_on("CPHOTO_PROGRESSIVE_COMPOSE");
	s->cache.slice_ms = 8.0f;
}

typedef struct { double first, p50, p95, worst, sharp; int frames, blurry_start, blurry_end; } Feel;

static int cmp_dbl(const void *a, const void *b) {
	double da = *(const double *)a, db = *(const double *)b;
	return da < db ? -1 : da > db ? 1 : 0;
}

static Feel run_view_frames(Session *s, Rect vr, double zoom, double edit_ms) {
	Feel f = { 0 };
	static double times[4000];
	double t0 = now_ms() - edit_ms;
	for (int i = 0; i < 4000; i++) {
		double fs = now_ms();
		view_setup(s, vr, zoom);
		Rect ch = cache_update(&s->cache, s->doc);
		app_tick_like(s);
		double ms = now_ms() - fs;
		if (i == 0) {
			ms += edit_ms;
			f.first = ms;
			f.blurry_start = cache_refine_pending(&s->cache) ? 1 : 0;
		}
		times[f.frames++] = ms;
		if (ms > f.worst) f.worst = ms;
		bool busy = cache_async_busy(&s->cache) || cache_refine_pending(&s->cache) || cache_bg_pending(&s->cache);
		if (rect_is_empty(ch) && !busy) break;
		double left = 16.0 - (now_ms() - fs);
		if (left > 1.0) plat_sleep((int)left);
	}
	f.sharp = now_ms() - t0;
	f.blurry_end = cache_refine_pending(&s->cache) ? 1 : 0;
	qsort(times, (size_t)f.frames, sizeof(double), cmp_dbl);
	f.p50 = times[f.frames / 2];
	f.p95 = times[(int)(f.frames * 0.95)];
	return f;
}

static void report(const char *what, Feel f) {
	printf("  %-28s first %6.1f  p50 %5.1f  p95 %6.1f  max %6.1f  sharp %7.1f ms (%d fr)\n",
		what, f.first, f.p50, f.p95, f.worst, f.sharp, f.frames);
}

static Rect centered_view(const Document *d, double zoom) {
	int vw = imin(d->w, (int)(1600.0 / zoom));
	int vh = imin(d->h, (int)(1000.0 / zoom));
	int x0 = (d->w - vw) / 2, y0 = (d->h - vh) / 2;
	return rect_make(x0, y0, x0 + vw, y0 + vh);
}

int main(int argc, char **argv) {
	if (argc < 2) { printf("usage: feel <doc> [budget_mb]\n"); return 2; }
	trace_init();
	if (argc >= 3) spill_configure(L"E:\\cphoto-scratch", (int64_t)atoi(argv[2]) << 20);
	session_init(&g_s, (Services){ 0 });
	wchar_t path[512];
	MultiByteToWideChar(CP_UTF8, 0, argv[1], -1, path, 512);
	double t = now_ms();
	if (!session_open_path(&g_s, path)) { printf("open failed\n"); return 1; }
	Document *d = g_s.doc;
	printf("%s: %dx%d, %d layers, open %.0f ms\n", argv[1], d->w, d->h, d->nlayers, now_ms() - t);

	double fit_z = fmin(1600.0 / d->w, 1000.0 / d->h);
	Rect fit_vr = rect_make(0, 0, d->w, d->h);
	report("first sharp (fit)", run_view_frames(&g_s, fit_vr, fit_z, 0));
	cache_async_wait(&g_s.cache);

	/* Navigation: zoom steps + pan */
	report("zoom 25%", run_view_frames(&g_s, centered_view(d, 0.25), 0.25, 0));
	report("zoom 100%", run_view_frames(&g_s, centered_view(d, 1.0), 1.0, 0));
	report("zoom 200%", run_view_frames(&g_s, centered_view(d, 2.0), 2.0, 0));
	Rect pan = centered_view(d, 1.0);
	pan.x0 = imin(d->w - rect_w(pan), pan.x0 + 400); pan.x1 = pan.x0 + 1600;
	report("pan 100% +400px", run_view_frames(&g_s, pan, 1.0, 0));

	/* Layer editing at bottom / mid / top / deep group */
	int bot = 0, mid = d->nlayers / 2, top = d->nlayers - 1, fx_li = -1;
	for (int i = 0; i < d->nlayers; i++) {
		if (d->layers[i]->fx && d->layers[i]->fx->on && d->layers[i]->fx->n > 0) { fx_li = i; break; }
	}
	t = now_ms(); layer_set_visible(&g_s, mid, false); report("hide mid", run_view_frames(&g_s, fit_vr, fit_z, now_ms() - t));
	t = now_ms(); layer_set_visible(&g_s, mid, true); report("show mid", run_view_frames(&g_s, fit_vr, fit_z, now_ms() - t));
	t = now_ms(); layer_set_opacity(&g_s, bot, 0.5f, false); report("opacity drag bot", run_view_frames(&g_s, fit_vr, fit_z, now_ms() - t));
	t = now_ms(); layer_set_opacity(&g_s, bot, 1.0f, true); report("opacity commit bot", run_view_frames(&g_s, fit_vr, fit_z, now_ms() - t));
	if (fx_li >= 0) {
		t = now_ms(); layer_fx_toggle_all(&g_s, fx_li); report("effects toggle", run_view_frames(&g_s, fit_vr, fit_z, now_ms() - t));
		t = now_ms(); layer_fx_toggle_all(&g_s, fx_li); report("effects restore", run_view_frames(&g_s, fit_vr, fit_z, now_ms() - t));
	}
	g_s.doc->active = top;
	t = now_ms(); cmd_run(&g_s, "edit.undo"); report("undo", run_view_frames(&g_s, fit_vr, fit_z, now_ms() - t));
	t = now_ms(); cmd_run(&g_s, "edit.redo"); report("redo", run_view_frames(&g_s, fit_vr, fit_z, now_ms() - t));

	PlatMemory pm;
	plat_process_memory(&pm);
	printf("  memory: private %.0f MB, working set %.0f MB\n", pm.private_bytes / 1048576.0, pm.peak_working_set / 1048576.0);
	session_close_document(&g_s);
	return 0;
}
