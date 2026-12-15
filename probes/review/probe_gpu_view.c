/* GPU view composite of a real document at a given step, repeated syncs (so caches such as the
 * S1 graph fill), timed, dumped, and compared with a reference dump or with the CPU at step 1.
 * Usage: probe_gpu_view doc.pcc step reps out.raw [ref.raw | cpu] */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "compose.h"
#include "io.h"
#include "job.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

int main(int argc, char **argv) {
	trace_init(); job_init();
	if (argc < 5) { printf("usage: probe_gpu_view doc.pcc step reps out.raw [ref.raw|cpu]\n"); return 2; }
	wchar_t path[600]; mbstowcs(path, argv[1], 600);
	int step = atoi(argv[2]), reps = atoi(argv[3]);
	char err[256] = { 0 };
	Document *d = io_open(path, err, sizeof err);
	if (!d) { printf("open failed: %s\n", err); return 1; }
	PlatGpu *g = plat_gpu_create();
	if (!g) { printf("no GPU\n"); return 1; }
	CompGpu *cg = compose_gpu_create(g);
	CompCache cc = { 0 }; cache_init(&cc, d->w, d->h);
	cache_update(&cc, d);
	int tw = (d->w + 255) / 256, th = (d->h + 255) / 256, nt = tw * th;
	uint32_t *tiles = malloc((size_t)nt * sizeof(uint32_t));
	for (int t = 0; t < nt; t++) tiles[t] = (uint32_t)t;
	double first = 0, last = 0;
	bool ok = true;
	for (int r = 0; r < reps && ok; r++) {
		uint64_t t0 = plat_ticks();
		int bs = getenv("PROBE_BATCH") ? atoi(getenv("PROBE_BATCH")) : nt; /* the view frame syncs 8 at a time */
		for (int k = 0; ok && k < nt; k += bs) ok = compose_gpu_sync_view(cg, &cc, d, tiles + k, nt - k < bs ? nt - k : bs, step);
		double ms = trace_ticks_ms(plat_ticks() - t0);
		if (r == 0) first = ms;
		last = ms;
	}
	/* render thread: like the view frame loop, wait, re-sync the tiles it marks dirty, until none */
	for (int round = 0; ok && cphoto_env_opt_in("CPHOTO_RENDER_THREAD") && round < 200; round++) {
		render_thread_wait_deadline(5000.0);
		memset(cc.gpu_dirty, 0, (size_t)nt);
		render_thread_requeue_ready(&cc, d);
		int nd = 0;
		for (int t = 0; t < nt; t++) if (cc.gpu_dirty[t]) tiles[nd++] = (uint32_t)t;
		if (nd == 0) { printf("render thread settled after %d rounds\n", round); break; }
		int bs = getenv("PROBE_BATCH") ? atoi(getenv("PROBE_BATCH")) : nd;
		for (int k = 0; ok && k < nd; k += bs) ok = compose_gpu_sync_view(cg, &cc, d, tiles + k, nd - k < bs ? nd - k : bs, step);
	}
	size_t n = (size_t)d->w * d->h * 4;
	uint8_t *px = malloc(n), *ref = malloc(n);
	ok = ok && compose_gpu_read_rect(cg, d, rect_make(0, 0, d->w, d->h), px, d->w);
	printf("%d layers, step %d, %d tiles: sync ok=%d first %.0f ms, last (rep %d) %.0f ms\n", d->nlayers, step, nt, ok, first, reps, last);
	FILE *f = fopen(argv[4], "wb"); fwrite(px, 1, n, f); fclose(f);
	if (argc > 5) {
		bool have = false;
		if (!strcmp(argv[5], "cpu")) {
			float *cf = malloc(n * sizeof(float));
			compose_region(d, rect_make(0, 0, d->w, d->h), cf);
			for (size_t i = 0; i < n; i++) ref[i] = (uint8_t)(fminf(fmaxf(cf[i], 0.0f), 1.0f) * 255.0f + 0.5f);
			free(cf); have = true;
		} else {
			f = fopen(argv[5], "rb");
			have = f && fread(ref, 1, n, f) == n;
			if (f) fclose(f);
		}
		if (have) {
			int mx = 0; size_t off = 0; double sum = 0; int wx = 0, wy = 0;
			for (size_t i = 0; i < n; i++) {
				int dd = abs((int)px[i] - (int)ref[i]); sum += dd;
				if (dd > 4) off++;
				if (dd > mx) { mx = dd; wx = (int)((i / 4) % d->w); wy = (int)((i / 4) / d->w); }
			}
			printf("  vs %s: max %d at %d,%d, mean %.3f, values > 4: %zu of %zu\n", argv[5], mx, wx, wy, sum / (double)n, off, n);
		}
	}
	return 0;
}
