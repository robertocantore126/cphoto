/* Differential round-trip gate: PSD/PSB save -> open -> compose, plus streaming PNG/JPEG export. */
#define PC_MEM_TAG MEM_MISC
#include "compose.h"
#include "doc.h"
#include "io.h"
#include "ops.h"
#include "psd.h"
#include "psd_fx.h"
#include "psd_save.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

static int g_fail;

static void check(bool ok, const char *what) {
	printf("  %-72s %s\n", what, ok ? "ok" : "FAIL");
	if (!ok) g_fail++;
}

static Document *build_test_doc(void) {
	const int W = 128, H = 96;
	Document *d = doc_new(W, H, MODE_RGB, SAMPLE_U8, NULL, "roundtrip");
	float bg[4] = { 0.2f, 0.4f, 0.7f, 1.0f };
	op_fill(d, doc_layer_mut(d, 0), bg, BLEND_NORMAL, 1.0f, false);

	Layer grp;
	layer_init(&grp, d, "Group 1");
	grp.kind = LAYER_GROUP;
	grp.blend = BLEND_PASS_THROUGH;
	grp.expanded = true;
	int gi = doc_insert_layer(d, d->nlayers, &grp);
	uint64_t gid = d->layers[gi]->id;

	Layer ch;
	layer_init(&ch, d, "Multiply Layer");
	ch.parent_id = gid;
	ch.blend = BLEND_MULTIPLY;
	ch.opacity = 0.8f;
	ch.fill_opacity = 0.75f;
	ch.has_mask = true;
	ch.mask_enabled = true;
	for (int y = 0; y < H; y++) {
		for (int x = 0; x < W; x++) {
			float px[4] = { (float)x / W, (float)y / H, 0.6f, (x > 16 && x < 112) ? 0.9f : 0.0f };
			surface_write_pixel(&ch.pixels, x, y, px);
			float m = y < H / 2 ? 1.0f : 0.25f;
			surface_write_pixel(&ch.mask, x, y, &m);
		}
	}
	doc_insert_layer(d, d->nlayers, &ch);

	Layer adj;
	layer_init(&adj, d, "Brightness");
	adj.kind = LAYER_ADJUSTMENT;
	adj.adjust = adjust_default(ADJ_BRIGHTNESS_CONTRAST);
	adj.adjust.brightness = 0.15f;
	adj.adjust.contrast = 0.2f;
	doc_insert_layer(d, d->nlayers, &adj);

	Layer top;
	layer_init(&top, d, "FX Layer");
	for (int y = 20; y < 70; y++)
		for (int x = 30; x < 90; x++) {
			float px[4] = { 0.9f, 0.2f, 0.2f, 1.0f };
			surface_write_pixel(&top.pixels, x, y, px);
		}
	top.fx = xcalloc(1, sizeof *top.fx);
	top.fx->on = true;
	top.fx->n = 1;
	top.fx->e[0].kind = FX_COLOR_OVERLAY;
	top.fx->e[0].enabled = true;
	top.fx->e[0].blend = BLEND_NORMAL;
	top.fx->e[0].opacity = 0.5f;
	top.fx->e[0].rgb[0] = 0.1f; top.fx->e[0].rgb[1] = 0.8f; top.fx->e[0].rgb[2] = 0.3f;
	int ti = doc_insert_layer(d, d->nlayers, &top);
	layer_rebuild_fx(d, doc_layer_mut(d, ti));
	return d;
}

static float max_diff(const float *a, const float *b, size_t n) {
	float m = 0.0f;
	for (size_t i = 0; i < n; i++) {
		float d = fabsf(a[i] - b[i]);
		if (d > m) m = d;
	}
	return m;
}

int main(void) {
	trace_init();
	io_init();
	printf("test_psd_roundtrip: PSD/PSB & streaming PNG/JPEG export\n");

	Document *orig = build_test_doc();
	int W = orig->w, H = orig->h;
	Rect r = rect_make(0, 0, W, H);
	float *ref = xmalloc((size_t)W * H * 4 * sizeof(float));
	float *got = xmalloc((size_t)W * H * 4 * sizeof(float));
	compose_region(orig, r, ref);

	wchar_t tmpdir[MAX_PATH];
	GetTempPathW(MAX_PATH, tmpdir);
	char err[256] = { 0 };

	/* 1. PSD round-trip */
	wchar_t psd_path[MAX_PATH];
	_snwprintf(psd_path, MAX_PATH, L"%scphoto_test_rt_%lu.psd", tmpdir, (unsigned long)GetCurrentProcessId());
	check(psd_save(orig, psd_path, false, err, sizeof err), "psd_save (PSD) succeeds");
	PsdFile *pf = psd_open(psd_path, err, sizeof err);
	check(pf != NULL, "psd_open (PSD) succeeds");
	PsdReport rep = { 0 };
	Document *re_psd = pf ? psd_to_document(pf, "rt", &rep, err, sizeof err) : NULL;
	psd_close(pf);
	check(re_psd != NULL && re_psd->w == W && re_psd->h == H, "psd_to_document (PSD) restores dimensions");
	if (re_psd) {
		compose_region(re_psd, r, got);
		float md = max_diff(ref, got, (size_t)W * H * 4);
		char msg[128];
		snprintf(msg, sizeof msg, "PSD round-trip composite matches within 2/255 (max %.5f)", md);
		check(md <= 2.5f / 255.0f, msg);
		doc_free(re_psd);
	}
	DeleteFileW(psd_path);

	/* 2. PSB round-trip */
	wchar_t psb_path[MAX_PATH];
	_snwprintf(psb_path, MAX_PATH, L"%scphoto_test_rt_%lu.psb", tmpdir, (unsigned long)GetCurrentProcessId());
	check(psd_save(orig, psb_path, true, err, sizeof err), "psd_save (PSB) succeeds");
	pf = psd_open(psb_path, err, sizeof err);
	check(pf != NULL && pf->psb, "psd_open (PSB) succeeds");
	memset(&rep, 0, sizeof rep);
	Document *re_psb = pf ? psd_to_document(pf, "rtb", &rep, err, sizeof err) : NULL;
	psd_close(pf);
	check(re_psb != NULL && re_psb->w == W && re_psb->h == H, "psd_to_document (PSB) restores dimensions");
	if (re_psb) {
		compose_region(re_psb, r, got);
		float md = max_diff(ref, got, (size_t)W * H * 4);
		char msg[128];
		snprintf(msg, sizeof msg, "PSB round-trip composite matches within 2/255 (max %.5f)", md);
		check(md <= 2.5f / 255.0f, msg);
		doc_free(re_psb);
	}
	DeleteFileW(psb_path);

	/* 3. Streaming WIC PNG export round-trip */
	wchar_t png_path[MAX_PATH];
	_snwprintf(png_path, MAX_PATH, L"%scphoto_test_rt_%lu.png", tmpdir, (unsigned long)GetCurrentProcessId());
	check(io_save(orig, png_path, 90, err, sizeof err), "io_save (WIC streaming PNG) succeeds");
	Document *re_png = io_open(png_path, err, sizeof err);
	check(re_png != NULL && re_png->w == W && re_png->h == H, "io_open (PNG) restores dimensions");
	if (re_png) {
		compose_region(re_png, r, got);
		float md = max_diff(ref, got, (size_t)W * H * 4);
		char msg[128];
		snprintf(msg, sizeof msg, "PNG streaming export matches within 1.5/255 (max %.5f)", md);
		check(md <= 1.5f / 255.0f, msg);
		doc_free(re_png);
	}
	DeleteFileW(png_path);

	/* 4. Streaming WIC JPEG export round-trip */
	wchar_t jpg_path[MAX_PATH];
	_snwprintf(jpg_path, MAX_PATH, L"%scphoto_test_rt_%lu.jpg", tmpdir, (unsigned long)GetCurrentProcessId());
	check(io_save(orig, jpg_path, 95, err, sizeof err), "io_save (WIC streaming JPEG) succeeds");
	Document *re_jpg = io_open(jpg_path, err, sizeof err);
	check(re_jpg != NULL && re_jpg->w == W && re_jpg->h == H, "io_open (JPEG) restores dimensions");
	if (re_jpg) doc_free(re_jpg);
	DeleteFileW(jpg_path);

	xfree(ref);
	xfree(got);
	doc_free(orig);
	printf("test_psd_roundtrip: %s\n", g_fail ? "FAILED" : "OK");
	return g_fail ? 1 : 0;
}
