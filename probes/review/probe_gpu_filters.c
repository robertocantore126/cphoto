/* Review probe: G3 CPU vs GPU wall time per filter on a 4096x4096 buffer (the size of a 4K layer),
 * to check the routing rule (filter_gpu_try: >= 1 Mpx and >= GPU_FILTER_MIN_TAPS of CPU work). */
#define PC_MEM_TAG MEM_SCRATCH
#include "filters.h"
#include "job.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>
#include <stdlib.h>

static double now_ms(void) { return (double)plat_ticks() * 1000.0 / (double)plat_tick_freq(); }

int main(void) {
	trace_init();
	const int W = 4096, H = 4096;
	size_t n = (size_t)W * H * 4;
	float *in = xmalloc(n * sizeof(float)), *out = xmalloc(n * sizeof(float));
	uint32_t rng = 7;
	for (size_t i = 0; i < n; i++) { rng = rng * 1664525u + 1013904223u; in[i] = (float)(rng >> 24) / 255.0f; }
	struct { FilterKind k; float radius, amount, threshold, angle, distance; const char *name; } cases[] = {
		{ FILTER_GAUSSIAN_BLUR, 1.5f, 0, 0, 0, 0, "Gaussian r1.5" },
		{ FILTER_GAUSSIAN_BLUR, 5.0f, 0, 0, 0, 0, "Gaussian r5" },
		{ FILTER_GAUSSIAN_BLUR, 20.0f, 0, 0, 0, 0, "Gaussian r20" },
		{ FILTER_UNSHARP_MASK, 3.0f, 120.0f, 2.0f, 0, 0, "Unsharp r3" },
		{ FILTER_MOTION_BLUR, 0, 0, 0, 30.0f, 10.0f, "Motion d10" },
		{ FILTER_MOTION_BLUR, 0, 0, 0, 30.0f, 60.0f, "Motion d60" },
		{ FILTER_SURFACE_BLUR, 3.0f, 0, 15.0f, 0, 0, "Surface r3" },
		{ FILTER_SURFACE_BLUR, 10.0f, 0, 15.0f, 0, 0, "Surface r10" },
		{ FILTER_MINIMUM, 2.0f, 0, 0, 0, 0, "Minimum r2" },
		{ FILTER_MAXIMUM, 8.0f, 0, 0, 0, 0, "Maximum r8" },
	};
	FilterPass f = { in, out, W, H, 0, 0, 0, 0, W, H };
	printf("4096x4096, CPU %d threads\n", par_threads());
	for (int i = 0; i < (int)(sizeof cases / sizeof cases[0]); i++) {
		FilterExParams p;
		filter_ex_defaults(cases[i].k, &p);
		p.base.radius = cases[i].radius; p.base.amount = cases[i].amount; p.base.threshold = cases[i].threshold;
		p.angle = cases[i].angle; p.distance = cases[i].distance; p.preserve = 0;
		double t;
		filter_gpu_set_override(1);
		filter_ex_apply(&p, &f, W, H, 0, 0); /* warm the device and shaders */
		t = now_ms(); filter_ex_apply(&p, &f, W, H, 0, 0); double gpu = now_ms() - t;
		filter_gpu_set_override(0);
		t = now_ms(); filter_ex_apply(&p, &f, W, H, 0, 0); double cpu = now_ms() - t;
		filter_gpu_set_override(-1);
		long g0 = filter_gpu_taken();
		filter_ex_apply(&p, &f, W, H, 0, 0);
		bool routed = filter_gpu_taken() > g0;
		printf("  %-16s CPU %8.1f ms  GPU %8.1f ms  -> rule sends it to %s%s\n", cases[i].name, cpu, gpu,
			routed ? "GPU" : "CPU", (routed ? gpu < cpu : cpu <= gpu) ? "" : "   (WRONG SIDE)");
	}
	return 0;
}
