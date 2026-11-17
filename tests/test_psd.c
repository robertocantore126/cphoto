/* Gate: the PSD reader against Photoshop (docs/ENGINE-LARGE-DOCS.md E4).
 *
 * The composite image Photoshop saves in every file is the oracle. On real files that use only
 * what cphoto computes (python.psd: 18 layers, a pass-through group, text and smart objects kept as
 * their pixels; Untitled-122.psd: 9 layers at 2160x2592), the document opened through the real
 * door (session_open_path) composes to that image within 1 level per channel, with at least
 * 99.9% of samples exact. Measured on 2026-11-14: max 0 and max 1 (noise floor), so 1 is the bound.
 *
 * Also: a truncated file is refused with a reason, and malformed PackBits rows are rejected.
 * Self-check (LEZIONI V3): hiding one layer must make the comparison fail.
 * Adjustment layers: one Photoshop-made file per kind (E:\ps-adjust\out, or %CPHOTO_ADJ_FIXTURES%),
 * each within the difference measured when it was ported.
 * Fixtures are the user's real files in %CPHOTO_PSD_FIXTURES% (default C:\Users\39389\Downloads);
 * a missing one fails the gate, it is never skipped. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "io.h"
#include "psd.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail;

static void check(bool ok, const char *what) {
	printf("  %-78s %s\n", what, ok ? "ok" : "FAIL");
	if (!ok) g_fail++;
}

typedef struct { int maxd; double exact; } Diff;

/* The session's composite flattened over white against the file's own composite. */
static Diff compare(Session *s, const uint8_t *ref) {
	cache_invalidate_all(&s->cache);
	while (!rect_is_empty(cache_update(&s->cache, s->doc))) {}
	size_t n = (size_t)s->doc->w * s->doc->h;
	Diff r = { 0, 0 };
	long long exact = 0;
	for (size_t i = 0; i < n; i++) {
		const uint8_t *p = s->cache.lvl[0] + i * 4, *q = ref + i * 4;
		for (int c = 0; c < 3; c++) {
			int v = imin(255, (p[c] * 255 + (255 - p[3]) * 255 + 127) / 255);
			int d = abs(v - q[c]);
			if (d > r.maxd) r.maxd = d;
			exact += d == 0;
		}
	}
	r.exact = 100.0 * exact / (3.0 * n);
	return r;
}

/* One real file against Photoshop's composite: within maxd levels, at least min_exact % exact. */
static void fixture(const wchar_t *dir, const wchar_t *file, int maxd, double min_exact) {
	wchar_t path[520];
	swprintf(path, 520, L"%s\\%s", dir, file);
	char name[260];
	plat_utf16_to_utf8(file, name, sizeof name);
	printf(" %s\n", name);
	char err[256] = "", what[160];
	PsdFile *p = psd_open(path, err, sizeof err);
	snprintf(what, sizeof what, "%s is there and its structure reads", name);
	check(p != NULL, what);
	if (!p) { printf("    %s\n", err); return; }
	uint8_t *ref = xmalloc((size_t)p->w * p->h * 4);
	check(psd_read_merged(p, ref, err, sizeof err), "its composite image reads");
	PsdReport rep;
	Document *d = psd_to_document(p, name, &rep, err, sizeof err);
	check(d && rep.unsupported_adjust == 0 && rep.approx_groups == 0, "it opens with nothing left out or approximated");
	if (d) doc_free(d);
	psd_close(p);

	Session s;
	session_init(&s, (Services){ 0 });
	check(session_open_path(&s, path), "it opens through the real door (session_open_path)");
	if (s.doc) {
		Diff df = compare(&s, ref);
		printf("    vs Photoshop: max %d, exact %.3f%%\n", df.maxd, df.exact);
		snprintf(what, sizeof what, "the composite equals Photoshop's within %d level(s), %.1f%% exact", maxd, min_exact);
		check(df.maxd <= maxd && df.exact >= min_exact, what);
		int hide = s.doc->nlayers - 1;
		while (hide > 0 && !s.doc->layers[hide]->visible) hide--;
		doc_layer_mut(s.doc, hide)->visible = false;
		Diff bad = compare(&s, ref);
		check(bad.maxd > maxd || bad.exact < min_exact, "self-check: hiding the top layer fails the comparison");
		session_close_document(&s);
	}
	xfree(ref);
}

static void truncated(const wchar_t *dir) {
	wchar_t src[520], dst[520];
	swprintf(src, 520, L"%s\\python.psd", dir);
	swprintf(dst, 520, L".\\obj\\tests\\truncated.psd");
	char err[256] = "";
	PsdFile *whole = psd_open(src, err, sizeof err);
	long long cut = whole ? (long long)whole->merged_off - 100 : 0; /* inside the last layer's channels */
	psd_close(whole);
	FILE *f = _wfopen(src, L"rb"), *g = _wfopen(dst, L"wb");
	if (f && g) for (long long i = 0; i < cut; i++) fputc(fgetc(f), g);
	if (f) fclose(f);
	if (g) fclose(g);
	err[0] = 0;
	PsdFile *p = psd_open(dst, err, sizeof err);
	Document *d = p ? psd_to_document(p, "t", NULL, err, sizeof err) : NULL;
	check(!d && err[0], "a truncated file is refused with a reason");
	printf("    (%s)\n", err);
	if (d) doc_free(d);
	psd_close(p);
	_wremove(dst);
}

static void packbits(void) {
	uint8_t out[8];
	const uint8_t good[] = { 2, 'a', 'b', 'c', (uint8_t)-4, 'z' };      /* "abc" + 5 x 'z' */
	const uint8_t over[] = { (uint8_t)-9, 'z' };                        /* a run of 10 into 8 */
	const uint8_t cut[] = { 5, 'a', 'b' };                              /* a literal cut short */
	check(packbits_row(good, sizeof good, out, 8) && memcmp(out, "abczzzzz", 8) == 0, "PackBits: literal then run");
	check(!packbits_row(over, sizeof over, out, 8), "PackBits: a run past the row is rejected");
	check(!packbits_row(cut, sizeof cut, out, 8), "PackBits: a truncated literal is rejected");
}

int main(void) {
	par_init();
	io_init();
	trace_init();
	wchar_t dir[260] = L"C:\\Users\\39389\\Downloads";
	const wchar_t *env = _wgetenv(L"CPHOTO_PSD_FIXTURES");
	if (env && env[0]) wcsncpy(dir, env, 259);
	printf("test_psd: the PSD reader against Photoshop's own composite\n");
	packbits();
	fixture(dir, L"python.psd", 1, 99.9);
	fixture(dir, L"Untitled-122.psd", 1, 99.9);

	/* One adjustment layer each over a photo, made by Photoshop (tools/ps-adjust/make.ps1). The
	 * bounds are the differences measured on 2026-11-14 (a ratchet: lower them when the math gets
	 * closer, never raise them). */
	wchar_t adir[260] = L"E:\\ps-adjust\\out";
	const wchar_t *aenv = _wgetenv(L"CPHOTO_ADJ_FIXTURES");
	if (aenv && aenv[0]) wcsncpy(adir, aenv, 259);
	static const struct { const wchar_t *file; int maxd; double exact; } ADJ[] = {
		{ L"invert.psd", 0, 100 }, { L"posterize.psd", 0, 100 }, { L"threshold.psd", 0, 100 }, { L"mixer.psd", 0, 100 },
		{ L"exposure.psd", 1, 98.5 }, { L"gradmap.psd", 1, 98.5 }, { L"curves.psd", 1, 91.5 }, { L"blackwhite.psd", 1, 91.5 },
		{ L"brightness.psd", 1, 85.5 }, { L"balance.psd", 1, 77 }, { L"levels.psd", 3, 91 }, { L"huesat.psd", 3, 63 },
		{ L"colorize.psd", 4, 48.5 }, { L"selective.psd", 5, 92.5 }, { L"vibrance.psd", 5, 68 }, { L"photofilter.psd", 5, 64 },
	};
	for (size_t i = 0; i < sizeof ADJ / sizeof *ADJ; i++) fixture(adir, ADJ[i].file, ADJ[i].maxd, ADJ[i].exact);
	truncated(dir);
	if (g_fail) { printf("test_psd: %d failure(s)\n", g_fail); return 1; }
	printf("test_psd: OK\n");
	return 0;
}
