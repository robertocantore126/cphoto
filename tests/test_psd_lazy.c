/* Gate test for Step 6: lazy memory-mapped PSB open & streaming save pipeline. */
#define PC_MEM_TAG MEM_MISC
#include "compose.h"
#include "doc.h"
#include "io.h"
#include "psd.h"
#include "psd_save.h"
#include "raster.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static int g_fail;

static void check(bool ok, const char *what) {
	printf("  %-68s %s\n", what, ok ? "ok" : "FAIL");
	if (!ok) g_fail++;
}

int main(void) {
	printf("test_psd_lazy:\n");
	const int W = 512, H = 512;
	const wchar_t *path1 = L"obj\\tests\\lazy_test1.psb";
	const wchar_t *path2 = L"obj\\tests\\lazy_test2.psb";
	plat_file_delete(path1);
	plat_file_delete(path2);

	Document *src = doc_new(W, H, MODE_RGB, SAMPLE_U8, NULL, "lazy");
	float green[4] = { 0.0f, 1.0f, 0.0f, 1.0f };
	surface_fill_rect(&doc_layer_mut(src, 0)->pixels, rect_xywh(0, 0, W, H), green);

	Layer hid;
	layer_init(&hid, src, "HiddenRed");
	hid.visible = false;
	float red[4] = { 1.0f, 0.0f, 0.0f, 1.0f };
	surface_fill_rect(&hid.pixels, rect_xywh(0, 0, W, H), red);
	doc_insert_layer(src, src->nlayers, &hid);

	char err[256] = { 0 };
	bool saved = psd_save(src, path1, true, err, sizeof err);
	check(saved, "psd_save (PSB streaming pipeline) succeeds");
	doc_free(src);

	PsdFile *pf = psd_open(path1, err, sizeof err);
	check(pf != NULL && pf->mmap != NULL, "psd_open maps PSB file as backing store");
	Document *d = pf ? psd_to_document(pf, "lazy", NULL, err, sizeof err) : NULL;
	if (pf) psd_close(pf);
	check(d != NULL && d->nlayers == 2, "psd_to_document creates 2 layers");

	check(d->layers[0]->pixels.count == 0 && d->layers[0]->lazy != NULL,
		"visible layer is lazy-unloaded right after open");
	check(d->layers[1]->pixels.count == 0 && d->layers[1]->lazy != NULL,
		"hidden layer is lazy-unloaded right after open");

	float *out = xmalloc((size_t)W * H * 4 * sizeof(float));
	compose_region(d, rect_xywh(0, 0, W, H), out);
	check(d->layers[0]->pixels.count > 0, "visible layer decoded on first compose");
	check(d->layers[1]->pixels.count == 0, "hidden layer stays undecoded during compose");
	check(fabsf(out[1] - 1.0f) < 0.01f && out[0] < 0.01f, "initial composite is green");

	/* Now make hidden layer visible and compose again */
	doc_layer_mut(d, 1)->visible = true;
	check(d->layers[1]->pixels.count > 0, "hidden layer decoded on doc_layer_mut");
	compose_region(d, rect_xywh(0, 0, W, H), out);
	check(fabsf(out[0] - 1.0f) < 0.01f && out[1] < 0.01f, "composite after unhiding is red");

	/* Re-save via streaming pipeline and re-open */
	bool saved2 = psd_save(d, path2, true, err, sizeof err);
	check(saved2, "second psd_save succeeds");
	doc_free(d);
	xfree(out);

	/* Probe 2a: Duplicate hidden never-loaded layer -> original must NOT stay empty */
	pf = psd_open(path1, err, sizeof err);
	d = pf ? psd_to_document(pf, "lazy_dup", NULL, err, sizeof err) : NULL;
	if (pf) psd_close(pf);
	if (d && d->nlayers == 2) {
		Layer *dup = layer_clone_new(d->layers[1]);
		check(d->layers[1]->pixels.count > 0 && dup->pixels.count > 0,
			"duplicating hidden lazy layer decodes original and clone");
		layer_release(dup);
	} else {
		check(false, "reopen path1 for duplicate probe");
	}
	if (d) doc_free(d);

	/* Probe 2b: Save freshly opened PSB to .pcc -> hidden layers must be preserved */
	const wchar_t *pcc_path = L"obj\\tests\\lazy_test.pcc";
	plat_file_delete(pcc_path);
	pf = psd_open(path1, err, sizeof err);
	d = pf ? psd_to_document(pf, "lazy_pcc", NULL, err, sizeof err) : NULL;
	if (pf) psd_close(pf);
	bool pcc_ok = d && io_save(d, pcc_path, 90, err, sizeof err);
	if (d) doc_free(d);
	Document *d_pcc = pcc_ok ? io_open(pcc_path, err, sizeof err) : NULL;
	check(d_pcc && d_pcc->nlayers == 2 && d_pcc->layers[1]->pixels.count > 0,
		"saving freshly opened PSB to .pcc preserves hidden layers");
	if (d_pcc) doc_free(d_pcc);
	plat_file_delete(pcc_path);

	/* Probe 2c: Save over the open PSB itself (Ctrl+S) -> must succeed */
	pf = psd_open(path1, err, sizeof err);
	d = pf ? psd_to_document(pf, "lazy_overwrite", NULL, err, sizeof err) : NULL;
	if (pf) psd_close(pf);
	bool overwrite_ok = d && psd_save(d, path1, true, err, sizeof err);
	check(overwrite_ok, "saving over the open PSB itself (Ctrl+S) succeeds");
	if (d) doc_free(d);

	plat_file_delete(path1);
	plat_file_delete(path2);
	printf("test_psd_lazy: %s\n", g_fail ? "FAILED" : "OK");
	return g_fail ? 1 : 0;
}
