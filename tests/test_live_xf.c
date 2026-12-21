/* Gate: S2 live Free Transform regressions.
 *   raster Layer.xf samples through the homography on the CPU compose path
 *   group Layer.xf isolates the group, samples it, and keeps its own finish
 *   two active layers refuse the one-matrix GPU warp explicitly and clear it later
 *   redo restores a live-xf history state baked, and save writes that baked state */
#define PC_MEM_TAG MEM_MISC
#include "compose.h"
#include "doc.h"
#include "engine.h"
#include "io.h"
#include "ops.h"
#include "plat.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

static int g_fail;

static void check(bool ok, const char *what) {
	printf("  %-74s %s\n", what, ok ? "ok" : "FAIL");
	if (!ok) g_fail++;
}

static void fill_box(Layer *l, int x0, int y0, int x1, int y1, float r, float g, float b) {
	float c[4] = { r, g, b, 1.0f };
	surface_fill_rect(&l->pixels, rect_make(x0, y0, x1, y1), c);
}

static int add_raster(Session *s, const char *name, uint64_t pid, int x0, int y0, int x1, int y1, float r, float g, float b) {
	Layer l;
	layer_init(&l, s->doc, name);
	l.parent_id = pid;
	int idx = doc_insert_layer(s->doc, s->doc->nlayers, &l);
	if (idx >= 0) fill_box(doc_layer_mut(s->doc, idx), x0, y0, x1, y1, r, g, b);
	return idx;
}

static void set_xf_translate(Layer *l, int dx, int dy, Rect src_bb) {
	memset(&l->xf, 0, sizeof l->xf);
	double m[9] = { 1, 0, dx, 0, 1, dy, 0, 0, 1 }, inv[9] = { 1, 0, -dx, 0, 1, -dy, 0, 0, 1 };
	l->xf.active = true;
	memcpy(l->xf.m, m, sizeof m); memcpy(l->xf.inv, inv, sizeof inv);
	l->xf.front = 1.0f; l->xf.interp = INTERP_BILINEAR;
	l->xf.src_bb = src_bb;
	l->xf.dst_bb = rect_make(src_bb.x0 + dx, src_bb.y0 + dy, src_bb.x1 + dx, src_bb.y1 + dy);
	l->xf.rev++;
}

static const float *px_at(const float *buf, int w, int x, int y) { return buf + ((size_t)y * w + x) * 4u; }

static bool is_red(const float *buf, int w, int x, int y) {
	const float *p = px_at(buf, w, x, y);
	return p[0] > 0.95f && p[1] < 0.05f && p[2] < 0.05f && p[3] > 0.95f;
}

static bool is_blue(const float *buf, int w, int x, int y) {
	const float *p = px_at(buf, w, x, y);
	return p[0] < 0.05f && p[1] < 0.25f && p[2] > 0.95f && p[3] > 0.95f;
}

static void test_raster_cpu(void) {
	Session s;
	session_init(&s, (Services){ 0 });
	session_set_document(&s, doc_new(128, 128, MODE_RGB, SAMPLE_U8, NULL, "live-raster"), "live-raster");
	int li = add_raster(&s, "box", 0, 20, 20, 40, 40, 1, 0, 0);
	set_xf_translate(doc_layer_mut(s.doc, li), 30, 10, rect_make(20, 20, 40, 40));
	float *out = xmalloc((size_t)128 * 128 * 4u * sizeof(float));
	compose_region(s.doc, doc_bounds(s.doc), out);
	check(is_red(out, 128, 60, 40), "raster live xf: the box is composed at its translated place");
	check(px_at(out, 128, 30, 30)[3] < 0.01f, "raster live xf: the old place is transparent");
	xfree(out);
	session_close_document(&s);
}

static void test_group_cpu(void) {
	Session s;
	session_init(&s, (Services){ 0 });
	session_set_document(&s, doc_new(160, 128, MODE_RGB, SAMPLE_U8, NULL, "live-group"), "live-group");
	int ci = add_raster(&s, "child", 0, 20, 20, 40, 40, 0, 0.2f, 1);
	s.doc->active = ci;
	int gi = layer_new_group(&s, "Group", BLEND_PASS_THROUGH, 1.0f, true);
	check(gi >= 0 && s.doc->layers[gi]->kind == LAYER_GROUP, "group live xf: the child is wrapped in a group");
	if (gi >= 0) {
		set_xf_translate(doc_layer_mut(s.doc, gi), 50, 20, rect_make(20, 20, 40, 40));
		float *out = xmalloc((size_t)160 * 128 * 4u * sizeof(float));
		compose_region(s.doc, doc_bounds(s.doc), out);
		check(is_blue(out, 160, 75, 50), "group live xf: the group content is isolated and composed at its place");
		check(px_at(out, 160, 30, 30)[3] < 0.01f, "group live xf: the old group place is transparent");
		xfree(out);
	}
	session_close_document(&s);
}

static void test_gpu_multi_refusal(void) {
	PlatGpu *g = plat_gpu_create();
	if (!g) { printf("  gpu multi-active refusal: SKIP (no D3D11)\n"); return; }
	Session s;
	session_init(&s, (Services){ 0 });
	session_set_document(&s, doc_new(128, 128, MODE_RGB, SAMPLE_U8, NULL, "live-gpu"), "live-gpu");
	int i1 = add_raster(&s, "a", 0, 10, 10, 30, 30, 1, 0, 0);
	int i2 = add_raster(&s, "b", 0, 60, 60, 80, 80, 0, 1, 0);
	CompGpu *cg = compose_gpu_create(g);
	check(cg != NULL, "GPU live xf: the resident compositor is created");
	if (cg) {
		compose_gpu_tf_end();
		set_xf_translate(doc_layer_mut(s.doc, i1), 20, 5, rect_make(10, 10, 30, 30));
		compose_gpu_xf_sync(cg, s.doc);
		check(!compose_gpu_tf_failed() && compose_gpu_tf_active(), "one active layer uses the GPU live warp");
		set_xf_translate(doc_layer_mut(s.doc, i2), 10, 15, rect_make(60, 60, 80, 80));
		compose_gpu_xf_sync(cg, s.doc);
		check(compose_gpu_tf_failed() && !compose_gpu_tf_active(), "two active layers refuse the GPU warp explicitly");
		doc_layer_mut(s.doc, i2)->xf.active = false;
		compose_gpu_xf_sync(cg, s.doc);
		check(!compose_gpu_tf_failed() && compose_gpu_tf_active(), "back to one active layer clears the refusal");
		doc_layer_mut(s.doc, i1)->xf.active = false;
		compose_gpu_xf_sync(cg, s.doc);
		check(!compose_gpu_tf_failed() && !compose_gpu_tf_active(), "no active layer clears the live warp");
		compose_gpu_tf_end();
		compose_gpu_destroy(cg);
	}
	session_close_document(&s);
	plat_gpu_destroy(g);
}

static void test_save_after_undo(void) {
	Session s;
	session_init(&s, (Services){ 0 });
	session_set_document(&s, doc_new(128, 128, MODE_RGB, SAMPLE_U8, NULL, "live-save"), "live-save");
	int li = add_raster(&s, "box", 0, 20, 20, 40, 40, 1, 0, 0);
	history_push(&s, "base");
	set_xf_translate(doc_layer_mut(s.doc, li), 30, 10, rect_make(20, 20, 40, 40));
	history_push(&s, "live xf");
	check(history_undo(&s), "live xf undo: the base state is restored");
	check(history_redo(&s), "live xf undo: redo restores the live-xf state");
	Layer *l = doc_layer_mut(s.doc, li);
	check(!l->xf.active, "redo restores the live transform baked (not left active)");
	float *out = xmalloc((size_t)128 * 128 * 4u * sizeof(float));
	compose_region(s.doc, doc_bounds(s.doc), out);
	check(is_red(out, 128, 60, 40), "the redo state shows the box at its transformed place");
	xfree(out);
	wchar_t path[MAX_PATH];
	GetTempPathW(MAX_PATH, path);
	wchar_t file[MAX_PATH];
	_snwprintf(file, MAX_PATH, L"%scphoto_test_live_xf_%lu.psd", path, (unsigned long)GetCurrentProcessId());
	check(session_save_path(&s, file), "live xf save after undo succeeds");
	char err[256] = { 0 };
	Document *re = io_open(file, err, sizeof err);
	check(re != NULL, "live xf saved file opens again");
	if (re) {
		out = xmalloc((size_t)re->w * re->h * 4u * sizeof(float));
		compose_region(re, doc_bounds(re), out);
		check(is_red(out, re->w, 60, 40), "the saved file holds the transformed pixels after undo and redo");
		xfree(out);
		doc_free(re);
	}
	DeleteFileW(file);
	session_close_document(&s);
}

int main(void) {
	_putenv_s("CPHOTO_LIVE_XF", "1");
	par_init();
	trace_init();
	io_init();
	printf("test_live_xf: S2 live transform regressions\n");
	test_raster_cpu();
	test_group_cpu();
	test_gpu_multi_refusal();
	test_save_after_undo();
	printf("test_live_xf: %s\n", g_fail ? "FAILED" : "OK");
	return g_fail != 0;
}
