/* Probe (not a gate): open PSD/PSB files, time the structure read and the pixel load, compose,
 * and compare with the composite image the file carries (Photoshop's own render), flattened over
 * white. Prints the report (what was approximated or left out) and the difference histogram.
 *   probe_psd.exe [--budget-mb N] file.psd [...] */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "psd.h"
#include "spill.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>
#include <stdlib.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

static double ms_since(uint64_t t0) { return (double)(plat_ticks() - t0) * 1000.0 / (double)plat_tick_freq(); }

static void compare(const CompCache *c, const uint8_t *ref) {
	size_t n = (size_t)c->w * c->h;
	long long hist[5] = { 0 }; /* 0, 1, 2-3, 4-15, 16+ levels */
	int maxd = 0;
	double sum = 0;
	for (size_t i = 0; i < n; i++) {
		const uint8_t *p = c->lvl[0] + i * 4, *q = ref + i * 4;
		int a = p[3];
		for (int ch = 0; ch < 3; ch++) {
			int v = (p[ch] * 255 + (255 - a) * 255 + 127) / 255; /* premultiplied over white */
			if (v > 255) v = 255;
			int d = abs(v - q[ch]);
			sum += d;
			if (d > maxd) maxd = d;
			hist[d == 0 ? 0 : d == 1 ? 1 : d <= 3 ? 2 : d <= 15 ? 3 : 4]++;
		}
	}
	double t = (double)n * 3;
	printf("  vs file composite: mean %.3f, max %d; exact %.2f%%, 1: %.2f%%, 2-3: %.2f%%, 4-15: %.2f%%, 16+: %.3f%%\n", sum / t, maxd,
		100 * hist[0] / t, 100 * hist[1] / t, 100 * hist[2] / t, 100 * hist[3] / t, 100 * hist[4] / t);
}

int main(int argc, char **argv) {
	par_init();
	trace_init();
	int i = 1;
	if (argc > 2 && strcmp(argv[1], "--budget-mb") == 0) {
		CreateDirectoryW(L"E:\\cphoto-scratch", NULL);
		spill_configure(L"E:\\cphoto-scratch", (int64_t)atoll(argv[2]) << 20);
		i = 3;
	}
	for (; i < argc; i++) {
		wchar_t path[520];
		MultiByteToWideChar(CP_UTF8, 0, argv[i], -1, path, 520);
		char err[256] = "";
		uint64_t t0 = plat_ticks();
		PsdFile *p = psd_open(path, err, sizeof err);
		if (!p) { printf("%s: %s\n", argv[i], err); continue; }
		double t_struct = ms_since(t0);
		PsdReport rep;
		uint64_t t1 = plat_ticks();
		Document *d = psd_to_document(p, "probe", &rep, err, sizeof err);
		double t_pix = ms_since(t1);
		PlatMemory pm;
		plat_process_memory(&pm);
		printf("%s: %s %dx%d, %d records, %.0f MB of channels; structure %.0f ms, pixels %.0f ms, private %.0f MB (peak %.0f)\n", argv[i],
			p->psb ? "PSB" : "PSD", p->w, p->h, p->nlayers, p->layer_bytes / 1048576.0, t_struct, t_pix, pm.private_bytes / 1048576.0,
			pm.peak_private_bytes / 1048576.0);
		if (!d) { printf("  FAILED: %s\n", err); psd_close(p); continue; }
		printf("  %d layers (%d pixel, %d adjustments), %d groups; %s\n", rep.layers, rep.pixel_layers, rep.adjustments, rep.groups,
			rep.notes[0] ? rep.notes : "everything supported");
		printf("  effects: %d drawn as %d layers, %d left out, %d layers with every effect switched off", rep.fx_applied, rep.fx_layers, rep.fx_skipped, rep.fx_none);
		for (int k = 0; k < 3 && rep.fx_why[k][0]; k++) printf(", %d %s", rep.fx_why_n[k], rep.fx_why[k]);
		printf("\n");
		CompCache c;
		cache_init(&c, d->w, d->h);
		uint64_t t2 = plat_ticks();
		cache_update(&c, d);
		printf("  composite %.0f ms\n", ms_since(t2));
		uint8_t *ref = xmalloc((size_t)d->w * d->h * 4);
		if (psd_read_merged(p, ref, err, sizeof err)) compare(&c, ref);
		else printf("  %s\n", err);
		xfree(ref);
		cache_free(&c);
		doc_free(d);
		psd_close(p);
	}
	return 0;
}
