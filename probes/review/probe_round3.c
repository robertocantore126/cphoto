/* Round-3 review probe: (1) the display tile cache's hash under churn (tombstones), (2) the cost of
 * surface_pyr_ensure on a giant layer, (3) dense-level sampling: point sample vs box average. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "spill.h"
#include "io.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

static double ms_since(uint64_t t0) { return (double)(plat_ticks() - t0) * 1000.0 / (double)plat_tick_freq(); }

static volatile long g_done;
static DWORD WINAPI watchdog(LPVOID p) {
	(void)p;
	for (int i = 0; i < 100 && !g_done; i++) Sleep(100);
	if (!g_done) { printf("  HANG: a lookup did not return within 10 s\n"); fflush(stdout); ExitProcess(4); }
	return 0;
}

int main(int argc, char **argv) {
	par_init(); io_init(); trace_init();
	/* 1: tile cache churn */
	CompCache c;
	cache_init(&c, 2000, 2000);
	if (argc >= 2) goto pyramid;
	printf("tile cache churn: put distinct (level, tx, ty), probe a missing key every 1000 puts\n");
	CreateThread(NULL, 0, watchdog, NULL, 0, NULL);
	for (int i = 0; i < 2000000; i++) {
		comp_tile_cache_put(&c, 0, i % 3000, i / 3000);
		if (i % 1000 == 999) {
			(void)cache_tile_ptr(&c, 1, 99999, 99999); /* a miss walks to an empty slot */
			if (i % 200000 == 199999) { printf("  %d puts ok\n", i + 1); fflush(stdout); }
		}
	}
	g_done = 1;
	printf("  churn: no hang in 2M puts\n");
	cache_free(&c);
	if (argc < 2) return 0;
pyramid:;
	/* 2: pyramid build on a giant document's layers */
	CreateDirectoryW(L"E:\\cphoto-scratch", NULL);
	spill_configure(L"E:\\cphoto-scratch", (int64_t)800 << 20);
	static Session s;
	session_init(&s, (Services){ 0 });
	wchar_t wp[300];
	MultiByteToWideChar(CP_UTF8, 0, argv[1], -1, wp, 300);
	if (!session_open_path(&s, wp)) { printf("open failed\n"); return 1; }
	for (int i = 0; i < s.doc->nlayers; i++) {
		Layer *l = &s.doc->layers[i];
		uint64_t t = plat_ticks();
		surface_pyr_ensure(&l->pixels);
		printf("pyramid L%d (%d tiles): %.0f ms on the calling thread\n", i, l->pixels.count, ms_since(t));
		fflush(stdout);
	}
	/* a one-tile edit drops the whole pyramid: the next tick rebuilds it all */
	Layer *l = &s.doc->layers[s.doc->nlayers - 1];
	surface_tile_mut(&l->pixels, 0, 0);
	uint64_t t = plat_ticks();
	surface_pyr_ensure(&l->pixels);
	printf("after a one-tile edit, rebuild of the top layer: %.0f ms\n", ms_since(t));
	return 0;
}
