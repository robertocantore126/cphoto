/* Gate (opt-in): a PSB against Photoshop's own composite, or better, against a copy Photoshop
 * flattened (`CPHOTO_PSB_REF`: tools/ps-adjust/flatten.ps1) when the composite the file carries
 * cannot be trusted. The PSB measured with an oracle is weird-1.psb: mean 9.567, exact 68.85%.
 *
 * A 3 GB file cannot be carried by the repository, so this gate runs only when it is named:
 *   set CPHOTO_PSB=C:\Users\...\Downloads\finallynewopera.psb && build.bat test
 * Without it the gate prints that it did not run and passes — no build is broken by a fixture
 * that most machines do not have. With it, the composite of the whole document (534 records,
 * effects drawn as their own layers) must stay within the numbers measured when the effect work
 * landed: mean difference and share of exact samples. The numbers are a ratchet: they go down
 * when the engine gets closer, never up to make a failure go away.
 *
 * Scratch: the import spills tiles to %CPHOTO_PSB_SCRATCH% (default E:\cphoto-scratch) with a
 * %CPHOTO_PSB_BUDGET_MB% budget (default 4096), the way probes/probe_psd.c does. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "io.h"
#include "psd.h"
#include "spill.h"
#include "plat.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

static int g_fail;

static void check(bool ok, const char *what) {
	printf("  %-78s %s\n", what, ok ? "ok" : "FAIL");
	if (!ok) g_fail++;
}

static int budget_mb(void) {
	const char *e = getenv("CPHOTO_PSB_BUDGET_MB");
	return e && atoi(e) > 0 ? atoi(e) : 4096;
}

int main(void) {
	par_init();
	io_init();
	trace_init();
	const wchar_t *path = _wgetenv(L"CPHOTO_PSB");
	printf("test_psb: the reference PSB against Photoshop's own composite\n");
	if (!path || !path[0]) {
		printf("  not run: set CPHOTO_PSB to the file (and CPHOTO_PSB_SCRATCH / _BUDGET_MB if needed)\n");
		printf("test_psb: OK (not run)\n");
		return 0;
	}
	const wchar_t *scratch = _wgetenv(L"CPHOTO_PSB_SCRATCH");
	if (!scratch || !scratch[0]) {
		CreateDirectoryW(L"E:\\cphoto-scratch", NULL);
		scratch = L"E:\\cphoto-scratch";
	} else {
		CreateDirectoryW(scratch, NULL);
	}
	spill_configure(scratch, (int64_t)budget_mb() << 20);

	char err[256] = "";
	PsdFile *p = psd_open(path, err, sizeof err);
	check(p != NULL, "it opens");
	if (!p) { printf("    %s\n", err); printf("test_psb: 1 failure(s)\n"); return 1; }
	check(p->psb, "it is a PSB");
	PsdReport rep;
	Document *d = psd_to_document(p, "finallynewopera", &rep, err, sizeof err);
	check(d != NULL, "its layers import");
	if (!d) { printf("    %s\n", err); psd_close(p); printf("test_psb: 1 failure(s)\n"); return 1; }
	printf("    %d layers, %d pixel, %d adjustments, %d groups; effects %d drawn as %d planes, %d left out, %d switched off\n",
		rep.layers, rep.pixel_layers, rep.adjustments, rep.groups, rep.fx_applied, rep.fx_layers, rep.fx_skipped, rep.fx_none);
	if (rep.notes[0]) printf("    %s\n", rep.notes);
	check(rep.fx_skipped == 0, "every layer effect is drawn, none left out");
	/* CPHOTO_PSB_REF names a copy Photoshop flattened (tools/ps-adjust/flatten.ps1): a composite made
	 * on purpose, unlike the one a layered file carries. With it the ratchet is the measured 12.0 and
	 * 20% exact; without it, the file's own composite is all there is and the line is looser. */
	const wchar_t *refpath = _wgetenv(L"CPHOTO_PSB_REF");
	bool have_ref = refpath && refpath[0];
	uint8_t *ref = xmalloc((size_t)d->w * d->h * 4);
	bool got;
	if (have_ref) {
		PsdFile *q = psd_open(refpath, err, sizeof err);
		got = q && q->w == d->w && q->h == d->h && psd_read_merged(q, ref, err, sizeof err);
		if (!got && !err[0]) snprintf(err, sizeof err, "the flattened copy is not the same size");
		check(got, "the copy Photoshop flattened reads");
		if (q) psd_close(q);
		printf("    reference: a copy flattened by Photoshop\n");
	} else {
		got = psd_read_merged(p, ref, err, sizeof err);
		check(got, "its composite image reads");
		printf("    reference: the composite stored in the file itself\n");
	}
	if (got) {
		CompCache c;
		cache_init(&c, d->w, d->h);
		cache_update(&c, d);
		size_t n = (size_t)d->w * d->h;
		double sum = 0;
		long long exact = 0;
		for (size_t i = 0; i < n; i++) {
			const uint8_t *q = c.lvl[0] + i * 4, *r = ref + i * 4;
			for (int k = 0; k < 3; k++) {
				int v = imin(255, (q[k] * 255 + (255 - q[3]) * 255 + 127) / 255);
				int diff = abs(v - r[k]);
				sum += diff;
				exact += diff == 0;
			}
		}
		double mean = sum / (3.0 * (double)n), ex = 100.0 * (double)exact / (3.0 * (double)n);
		printf("    vs Photoshop: mean %.3f, exact %.2f%%\n", mean, ex);
		/* weird-1 with the file's own patterns painted (psd_patt.c), 2026-11-15: mean 9.567, 68.85 %.
		 * Interior effects in the layer's own buffer (compose.c compose_isolated), the stroke under a
		 * soft edge, the gradient overlay over the layer's content frame: mean 4.503, 73.01 %. */
		double mean_lim = have_ref ? 4.55 : 55.0, exact_lim = have_ref ? 72.9 : 4.4;
		check(mean <= mean_lim, have_ref ? "the composite stays within a mean of 4.55 levels of the flattened copy"
										  : "the composite stays within a mean of 55 levels of the file's composite");
		check(ex >= exact_lim, have_ref ? "at least 72.9% of the samples against the copy are exact"
										 : "at least 4.4% of the samples are exact");
		cache_free(&c);
	}
	xfree(ref);
	doc_free(d);
	psd_close(p);
	if (g_fail) { printf("test_psb: %d failure(s)\n", g_fail); return 1; }
	printf("test_psb: OK\n");
	return 0;
}
