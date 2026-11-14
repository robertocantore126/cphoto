/* Gate: layer effects against Photoshop (docs/ENGINE-LARGE-DOCS.md E4).
 *
 * Each fixture is a photo plus one filled rectangle carrying a single layer style, made by
 * Photoshop (tools/ps-adjust/make-fx.ps1, E:\ps-fx\out or %CPHOTO_FX_FIXTURES%). Photoshop's
 * saved composite is the oracle: the document opened through the real door (session_open_path)
 * must compose to it within the difference measured when the effect was ported, with at least the
 * measured fraction of exact samples. The numbers are a ratchet: lower them when the math gets
 * closer, never raise them.
 *
 * Also: every fixture must open with no effect left out (rep.fx_skipped == 0), and hiding the
 * rectangle must make the comparison fail (self-check, LEZIONI V3). A missing fixture fails the
 * gate, it is never skipped. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "io.h"
#include "psd.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>
#include <string.h>

static int g_fail;
typedef struct { int d, x, y, c, v, ref; } Worst; /* the biggest misses, printed per fixture */
static Worst g_worst[6];

static void check(bool ok, const char *what) {
	printf("  %-78s %s\n", what, ok ? "ok" : "FAIL");
	if (!ok) g_fail++;
}

typedef struct { int maxd; double exact; int x0, y0, x1, y1; } Diff; /* x0..y1: where they differ */

static Diff compare(Session *s, const uint8_t *ref) {
	cache_invalidate_all(&s->cache);
	while (!rect_is_empty(cache_update(&s->cache, s->doc))) {}
	int w = s->doc->w, h = s->doc->h;
	size_t n = (size_t)w * h;
	Diff r = { 0, 0, w, h, 0, 0 };
	long long exact = 0;
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++) {
			size_t i = (size_t)y * w + x;
			const uint8_t *p = s->cache.lvl[0] + i * 4, *q = ref + i * 4;
			for (int c = 0; c < 3; c++) {
				int v = imin(255, (p[c] * 255 + (255 - p[3]) * 255 + 127) / 255);
				int d = abs(v - q[c]);
				if (d > r.maxd) r.maxd = d;
				exact += d == 0;
				if (d != 0) {
					for (int k = 0; k < 6; k++)
						if (d > g_worst[k].d) {
							for (int j = 5; j > k; j--) g_worst[j] = g_worst[j - 1];
							g_worst[k] = (Worst){ d, x, y, c, v, q[c] };
							break;
						}
					if (x < r.x0) r.x0 = x;
					if (y < r.y0) r.y0 = y;
					if (x + 1 > r.x1) r.x1 = x + 1;
					if (y + 1 > r.y1) r.y1 = y + 1;
				}
			}
		}
	r.exact = 100.0 * exact / (3.0 * n);
	return r;
}

static void fixture(const wchar_t *dir, const wchar_t *file, int maxd, double min_exact) {
	wchar_t path[520];
	swprintf(path, 520, L"%s\\%s", dir, file);
	char name[260];
	plat_utf16_to_utf8(file, name, sizeof name);
	printf(" %s\n", name);
	char err[256] = "", what[200];
	PsdFile *p = psd_open(path, err, sizeof err);
	snprintf(what, sizeof what, "%s is there and its structure reads", name);
	check(p != NULL, what);
	if (!p) { printf("    %s\n", err); return; }
	uint8_t *ref = xmalloc((size_t)p->w * p->h * 4);
	/* The oracle is the flattened copy Photoshop saved beside the layered fixture: a layered save's
	 * own merged image is not always recomposited after the style is set. */
	wchar_t fpath[520];
	wcscpy(fpath, path);
	size_t fl = wcslen(fpath);
	if (fl > 4) wcscpy(fpath + fl - 4, L"-flat.psd");
	PsdFile *fp = psd_open(fpath, err, sizeof err);
	check(fp != NULL, "its flattened copy (the oracle) is there");
	bool got = fp && fp->w == p->w && fp->h == p->h && psd_read_merged(fp, ref, err, sizeof err);
	if (fp) psd_close(fp);
	check(got, "its composite image reads");
	if (!got) { xfree(ref); psd_close(p); return; }
	PsdReport rep;
	Document *d = psd_to_document(p, name, &rep, err, sizeof err);
	printf("    effects: %d drawn as %d layers, %d left out", rep.fx_applied, rep.fx_layers, rep.fx_skipped);
	for (int k = 0; k < 3 && rep.fx_why[k][0]; k++) printf(", %d %s", rep.fx_why_n[k], rep.fx_why[k]);
	printf("\n");
	check(d != NULL && rep.fx_skipped == 0, "it opens with every effect drawn");
	if (d) doc_free(d);
	psd_close(p);

	Session s;
	session_init(&s, (Services){ 0 });
	check(session_open_path(&s, path), "it opens through the real door (session_open_path)");
	if (s.doc) {
		memset(g_worst, 0, sizeof g_worst);
		Diff df = compare(&s, ref);
		for (int k = 0; k < 6 && g_worst[k].d; k++)
			printf("    worst (%d,%d) c%d ours %d, Photoshop %d (%d levels)\n", g_worst[k].x, g_worst[k].y, g_worst[k].c, g_worst[k].v, g_worst[k].ref, g_worst[k].d);
		printf("    vs Photoshop: max %d, exact %.3f%%, differ in %d,%d..%d,%d\n", df.maxd, df.exact, df.x0, df.y0, df.x1, df.y1);
		snprintf(what, sizeof what, "the composite equals Photoshop's within %d level(s), %.1f%% exact", maxd, min_exact);
		check(df.maxd <= maxd && df.exact >= min_exact, what);
		int hide = s.doc->nlayers - 1;
		while (hide > 0 && !s.doc->layers[hide].visible) hide--;
		s.doc->layers[hide].visible = false;
		Diff bad = compare(&s, ref);
		check(bad.maxd > maxd || bad.exact < min_exact, "self-check: hiding the top layer fails the comparison");
		session_close_document(&s);
	}
	xfree(ref);
}

int main(void) {
	par_init();
	io_init();
	trace_init();
	wchar_t dir[260] = L"E:\\ps-fx\\out";
	const wchar_t *env = _wgetenv(L"CPHOTO_FX_FIXTURES");
	if (env && env[0]) wcsncpy(dir, env, 259);
	printf("test_psd_fx: layer effects against Photoshop's own composite\n");
	static const struct { const wchar_t *file; int maxd; double exact; } FX[] = {
		/* Measured on the fixtures as they stand (2026-11-14). A ratchet: tighten, never loosen. */
		{ L"overlay.psd", 0, 100.0 },
		{ L"shadow.psd", 2, 98.9 },
		{ L"innershadow.psd", 3, 97.8 },
		{ L"satin.psd", 1, 99.0 },
		{ L"stroke.psd", 42, 99.7 }, /* the outside stroke's corners: Photoshop's join is rounder */
		{ L"glow.psd", 7, 96.0 },
		{ L"innerglow.psd", 7, 95.4 },
		{ L"bevel.psd", 109, 95.1 }, /* the facets do not sit where Photoshop's smooth bevel puts them */
		{ L"emboss.psd", 160, 94.3 },
	};
	for (size_t i = 0; i < sizeof FX / sizeof *FX; i++) fixture(dir, FX[i].file, FX[i].maxd, FX[i].exact);
	if (g_fail) { printf("test_psd_fx: %d failure(s)\n", g_fail); return 1; }
	printf("test_psd_fx: OK\n");
	return 0;
}
