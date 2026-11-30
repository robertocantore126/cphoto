/* Review probe: cost of the resident GPU compositor on a real document. Usage: probe_gpu_speed <doc>
 * Makes every tile resident, then times re-composing batches of 16 tiles (what an edit or the view's
 * per-frame sync does), waiting for the GPU by reading one tile back. */
#include "compose.h"
#include "engine.h"
#include "io.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../tests/fixture_large.h"

static double ms_since(uint64_t t0) { return (double)(plat_ticks() - t0) * 1000.0 / (double)plat_tick_freq(); }
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>
static void mem(const char *at) {
	MEMORYSTATUSEX ms = { sizeof ms }; GlobalMemoryStatusEx(&ms);
	PROCESS_MEMORY_COUNTERS_EX pm; GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&pm, sizeof pm);
	printf("  [%s] free RAM %.1f GB, process private %.1f GB, working set %.1f GB\n", at,
		ms.ullAvailPhys / 1073741824.0, pm.PrivateUsage / 1073741824.0, pm.WorkingSetSize / 1073741824.0);
}

int main(int argc, char **argv) {
	setvbuf(stdout, NULL, _IONBF, 0);
	trace_init();
	if (argc < 2) { printf("usage: probe_gpu_speed <doc>\n"); return 1; }
	wchar_t wpath[512]; mbstowcs(wpath, argv[1], 511);
	char err[256] = { 0 };
	mem("start");
	uint64_t t0 = plat_ticks();
	Document *d = NULL;
	static Session fs;
	if (!strcmp(argv[1], "mixed") && argc >= 5) { /* the large-document fixture (7900-doc mix) */
		fixture_build_mixed(&fs, atoi(argv[2]), atoi(argv[3]), atoi(argv[4]), 0x9e3779b9u);
		d = fs.doc;
	} else d = io_open(wpath, err, sizeof err);
	if (!d) { printf("open failed: %s\n", err); return 1; }
	printf("opened %dx%d, %d layers in %.0f ms\n", d->w, d->h, d->nlayers, ms_since(t0));
	PlatGpu *g = plat_gpu_create();
	CompGpu *cg = compose_gpu_create(g);
	int tw = (d->w + 255) / 256, th = (d->h + 255) / 256, nt = tw * th;
	uint32_t *all = malloc(sizeof(uint32_t) * (size_t)nt);
	for (int i = 0; i < nt; i++) all[i] = (uint32_t)i;
	uint8_t *tile = malloc(256 * 256 * 4);
	t0 = plat_ticks();
	for (int i = 0; i < nt; i += 16) {
		if ((i % 256) == 0) mem("residency");
		int n = nt - i < 16 ? nt - i : 16;
		if (!compose_gpu_sync(cg, d, all + i, n)) { printf("sync failed at %d\n", i); return 1; }
	}
	compose_gpu_read_rect(cg, d, rect_make(0, 0, 1, 1), tile, 1);
	printf("first residency of %d tiles: %.0f ms (route %d)\n", nt, ms_since(t0), (int)compose_gpu_route(cg));
	mem("resident");
	for (int rep = 0; rep < 3; rep++) {
		t0 = plat_ticks();
		int n = nt < 16 ? nt : 16;
		compose_gpu_sync(cg, d, all + (rep * 16) % (nt > 16 ? nt - 16 : 1), n);
		double cpu = ms_since(t0);
		compose_gpu_read_rect(cg, d, rect_make(0, 0, 1, 1), tile, 1);
		printf("re-compose 16 resident tiles: %.1f ms to submit, %.1f ms until the GPU is done\n", cpu, ms_since(t0));
	}
	return 0;
}
