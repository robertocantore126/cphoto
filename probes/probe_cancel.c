/* Cancellation latency probe (M2 L4): starts background refine and background Free Transform
 * on the 1200-layer fixture (or a 4096x4096 layer), cancels each after 10 ms, and measures wait time
 * (target <= 20 ms). */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "io.h"
#include "plat.h"
#include "trace/trace.h"
#include "../tests/fixture_large.h"
#include <stdio.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

static double ms_since(uint64_t t0) { return (double)(plat_ticks() - t0) * 1000.0 / (double)plat_tick_freq(); }

static DWORD WINAPI tf_thread_fn(void *arg) {
	engine_transform_bg_run((TfBgWork *)arg);
	return 0;
}

int main(void) {
	par_init(); io_init(); trace_init();
	Session s;
	session_init(&s, (Services){ .rasterize_text = fix_rasterize_text });
	fixture_build_mixed(&s, 512, 1024, 1200, 0x9e3779b9u);
	s.cache.progressive = true;
	s.cache.preview_level = 2;
	cache_invalidate_all(&s.cache);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}

	/* 1. Cancel background refine */
	cache_async_kick(&s.cache, s.doc);
	plat_sleep(10);
	uint64_t t0 = plat_ticks();
	cache_async_wait(&s.cache);
	double ref_ms = ms_since(t0);
	printf("probe_cancel: async refine cancel wait = %.2f ms (target <= 20 ms)\n", ref_ms);
	session_close_document(&s);

	/* 2. Cancel background Free Transform on a 4096x4096 layer */
	session_init(&s, (Services){ 0 });
	session_new_document(&s, 4096, 4096, 0, "tf-cancel");
	cmd_run(&s, "layer.new");
	s.fg[0] = 0.4f; s.fg[1] = 0.7f; s.fg[2] = 0.2f; s.fg[3] = 1.0f;
	cmd_run(&s, "edit.fillForeground");
	int idx[1] = { 1 };
	double sr[4] = { 0, 0, 4096, 4096 };
	double q[4][2] = { { 50, 20 }, { 4040, 80 }, { 4010, 4020 }, { 30, 4060 } };
	TfBgWork *w = engine_transform_bg_prepare(&s, idx, 1, sr, q, INTERP_BICUBIC, "Free Transform");
	HANDLE th = CreateThread(NULL, 0, tf_thread_fn, w, 0, NULL);
	plat_sleep(10);
	t0 = plat_ticks();
	engine_transform_bg_cancel(w);
	WaitForSingleObject(th, 5000);
	double tf_ms = ms_since(t0);
	CloseHandle(th);
	engine_transform_bg_free(w);
	printf("probe_cancel: bg Free Transform (4096x4096) cancel wait = %.2f ms (target <= 20 ms)\n", tf_ms);
	session_close_document(&s);
	return 0;
}
