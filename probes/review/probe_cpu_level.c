/* Time and dump the CPU tile path (compose_gpu_run_cpu_jobs, the GPU partial route's prefix and
 * fallback) at view steps 2, 4 and 8 on a real document. Run it twice, with and without
 * CPHOTO_CPU_NO_PYR=1, and compare the dumps: probe_cpu_level doc.pcc out_prefix [cmp_prefix] */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "compose.h"
#include "io.h"
#include "job.h"
#include "trace/trace.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

int main(int argc, char **argv) {
	trace_init(); job_init();
	if (argc < 3) { printf("usage: probe_cpu_level doc.pcc out_prefix [cmp_prefix]\n"); return 2; }
	wchar_t path[600]; mbstowcs(path, argv[1], 600);
	char err[256] = { 0 };
	Document *d = io_open(path, err, sizeof err);
	if (!d) { printf("open failed: %s\n", err); return 1; }
	int tw = (d->w + 255) / 256, th = (d->h + 255) / 256, nt = tw * th;
	printf("%dx%d, %d layers, %d tiles\n", d->w, d->h, d->nlayers, nt);
	GpuCpuJob *jobs = calloc((size_t)nt, sizeof *jobs);
	uint8_t *out = malloc((size_t)nt * 256 * 256 * 4), *ref = malloc((size_t)nt * 256 * 256 * 4);
	int steps[3] = { 2, 4, 8 };
	for (int si = 0; si < 3; si++) {
		int step = steps[si];
		for (int t = 0; t < nt; t++) jobs[t] = (GpuCpuJob){ t % tw, t / tw, 0, d->nlayers, step, (uint32_t)t, true };
		double best = 1e30;
		for (int rep = 0; rep < 3; rep++) {
			uint64_t t0 = plat_ticks();
			compose_gpu_run_cpu_jobs(NULL, d, jobs, nt, out);
			double ms = trace_ticks_ms(plat_ticks() - t0);
			if (ms < best) best = ms;
		}
		char fn[600]; snprintf(fn, sizeof fn, "%s_s%d.raw", argv[2], step);
		FILE *f = fopen(fn, "wb"); fwrite(out, 1, (size_t)nt * 256 * 256 * 4, f); fclose(f);
		printf("step %d: %d tiles, best of 3 = %.0f ms", step, nt, best);
		if (argc > 3) {
			snprintf(fn, sizeof fn, "%s_s%d.raw", argv[3], step);
			f = fopen(fn, "rb");
			if (f && fread(ref, 1, (size_t)nt * 256 * 256 * 4, f) == (size_t)nt * 256 * 256 * 4) {
				size_t n = (size_t)nt * 256 * 256 * 4, off = 0; int mx = 0; double sum = 0;
				for (size_t i = 0; i < n; i++) { int dd = abs((int)out[i] - (int)ref[i]); if (dd > mx) mx = dd; if (dd > 8) off++; sum += dd; }
				printf("  vs %s: max %d, mean %.3f, >8: %zu of %zu", argv[3], mx, sum / (double)n, off, n);
			}
			if (f) fclose(f);
		}
		printf("\n");
	}
	doc_free(d);
	return 0;
}
