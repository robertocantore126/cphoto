/* Gate: Free Transform sampled by the resident GPU compositor (compose_gpu_tf.c) against the same
 * warp done here in doubles and composed by the naive reference. Also the cases the shader cannot
 * show: a tile composed on the CPU must raise compose_gpu_tf_failed, or the canvas would show the
 * layer where it was before the transform. */
#define PC_MEM_TAG MEM_SCRATCH
#include "compose.h"
#include "compose_ref.h"
#include "engine.h"
#include "plat.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define W 700
#define H 600
#define TW 220
#define TH 180

static int g_fail;
static void check(bool ok, const char *msg) {
	printf("  %-72s %s\n", msg, ok ? "ok" : "FAIL");
	if (!ok) g_fail++;
}

static const Rect SRC = { 90, 70, 90 + TW, 70 + TH };
static uint32_t g_tex[TW * TH];

/* Varies in both axes and in alpha: a swapped axis, a half-texel shift or straight-alpha filtering shows. */
static void fill_layer(Surface *px) {
	float *row = xmalloc(TW * 4 * sizeof(float));
	for (int y = 0; y < TH; y++) {
		for (int x = 0; x < TW; x++) {
			int c[4] = { x * 255 / TW, y * 255 / TH, ((x / 20 + y / 20) & 1) ? 220 : 30, 90 + (x + y) % 166 };
			for (int k = 0; k < 4; k++) row[x * 4 + k] = c[k] / 255.0f;
			g_tex[y * TW + x] = (uint32_t)c[0] | ((uint32_t)c[1] << 8) | ((uint32_t)c[2] << 16) | ((uint32_t)c[3] << 24);
		}
		surface_write_rgba_region(px, rect_make(SRC.x0, SRC.y0 + y, SRC.x1, SRC.y0 + y + 1), row);
	}
	xfree(row);
}

static int make_doc(Session *s) { /* returns the transformed layer's index */
	session_init(s, (Services){ 0 });
	session_new_document(s, W, H, 0, "gpu-tf");
	cmd_run(s, "layer.new");
	float a[4] = { 0.2f, 0.5f, 0.8f, 1.0f };
	surface_fill_rect(&doc_layer_mut(s->doc, s->doc->active)->pixels, rect_make(0, 0, W, H), a);
	cmd_run(s, "layer.new");
	int ti = s->doc->active;
	fill_layer(&doc_layer_mut(s->doc, ti)->pixels);
	layer_set_opacity(s, ti, 0.8f, true);
	cmd_run(s, "layer.new"); /* clipped to the transformed layer: follows its new alpha */
	float b[4] = { 0.9f, 0.3f, 0.1f, 0.7f };
	surface_fill_rect(&doc_layer_mut(s->doc, s->doc->active)->pixels, rect_make(60, 40, 420, 420), b);
	cmd_run(s, "layer.clippingMask");
	cmd_run(s, "layer.new");
	float m[4] = { 0.7f, 0.9f, 0.4f, 0.6f };
	surface_fill_rect(&doc_layer_mut(s->doc, s->doc->active)->pixels, rect_make(200, 0, W, 350), m);
	layer_set_blend(s, s->doc->active, BLEND_MULTIPLY);
	return ti;
}

static void sample(const Homography *inv, double front, double X, double Y, float out[4]) {
	memset(out, 0, 4 * sizeof(float));
	if (front * homography_w(inv, X, Y) <= 1e-9) return;
	double u, v;
	homography_apply(inv, X, Y, &u, &v);
	double fx = u - SRC.x0 - 0.5, fy = v - SRC.y0 - 0.5, acc[4] = { 0 };
	int x0 = (int)floor(fx), y0 = (int)floor(fy);
	for (int j = 0; j < 2; j++) for (int i = 0; i < 2; i++) {
		int x = x0 + i, y = y0 + j;
		if (x < 0 || y < 0 || x >= TW || y >= TH) continue;
		uint32_t p = g_tex[y * TW + x];
		double w = (i ? fx - x0 : 1 - fx + x0) * (j ? fy - y0 : 1 - fy + y0) * (p >> 24) / 255.0;
		for (int c = 0; c < 3; c++) acc[c] += ((p >> (8 * c)) & 255) / 255.0 * w;
		acc[3] += w;
	}
	if (acc[3] <= 1e-6) return;
	for (int c = 0; c < 3; c++) out[c] = (float)(acc[c] / acc[3]);
	out[3] = (float)acc[3];
}

static bool sync_tiles(CompGpu *cg, const Document *d, const Rect *only) {
	uint32_t tiles[16];
	int n = 0, tw = (W + 255) / 256, th = (H + 255) / 256;
	for (int ty = 0; ty < th; ty++) for (int tx = 0; tx < tw; tx++)
		if (!only || !rect_is_empty(rect_isect(tile_rect(tx, ty), *only))) tiles[n++] = (uint32_t)(ty * tw + tx);
	return n == 0 || compose_gpu_sync(cg, d, tiles, n);
}

static int diff_ref(CompGpu *cg, const Document *d, long *over) {
	size_t np = (size_t)W * H;
	uint8_t *q = xmalloc(np * 4);
	float *f = xmalloc(np * 4 * sizeof(float));
	int maxd = compose_gpu_read_rect(cg, d, rect_make(0, 0, W, H), q, W) ? 0 : 255;
	compose_ref_region(d, rect_make(0, 0, W, H), 0, f);
	*over = 0;
	for (size_t i = 0; i < np; i++) {
		int m = 0;
		for (int c = 0; c < 4; c++) m = imax(m, abs((int)(fclamp(f[i * 4 + c], 0, 1) * 255.0f + 0.5f) - q[i * 4 + c]));
		maxd = imax(maxd, m);
		*over += m > 2;
	}
	xfree(f); xfree(q);
	return maxd;
}

/* The document with the layer's pixels replaced by the reference warp, against the GPU's tiles. */
static int diff_warped(CompGpu *cg, Document *d, int ti, const Homography *inv, double front, long *over) {
	Layer *l = doc_layer_mut(d, ti);
	Surface keep = l->pixels;
	float zero[4] = { 0 };
	surface_init(&l->pixels, keep.fmt.sample == SAMPLE_F32 ? keep.fmt : pf_make(MODE_RGB, SAMPLE_F32, true), zero);
	float *buf = xmalloc((size_t)W * H * 4 * sizeof(float));
	for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) sample(inv, front, x + 0.5, y + 0.5, buf + ((size_t)y * W + x) * 4);
	surface_write_rgba_region(&l->pixels, rect_make(0, 0, W, H), buf);
	xfree(buf);
	int m = diff_ref(cg, d, over);
	surface_free(&l->pixels);
	l->pixels = keep;
	return m;
}

static Rect set_quad(const double q[4][2], Homography *inv, double *front) {
	double r[4] = { SRC.x0, SRC.y0, SRC.x1, SRC.y1 };
	Homography h;
	check(homography_rect_to_quad(r, q, &h) && homography_inverse(&h, inv), "quad gives an invertible homography");
	double x0 = 1e9, y0 = 1e9, x1 = -1e9, y1 = -1e9, cx = (q[0][0] + q[2][0]) / 2, cy = (q[0][1] + q[2][1]) / 2;
	for (int i = 0; i < 4; i++) { x0 = fmin(x0, q[i][0]); x1 = fmax(x1, q[i][0]); y0 = fmin(y0, q[i][1]); y1 = fmax(y1, q[i][1]); }
	*front = homography_w(inv, cx, cy) >= 0 ? 1.0 : -1.0;
	Rect bb = rect_isect(rect_make((int)floor(x0) - 2, (int)floor(y0) - 2, (int)ceil(x1) + 2, (int)ceil(y1) + 2), rect_make(0, 0, W, H));
	float f[9];
	for (int i = 0; i < 9; i++) f[i] = (float)inv->m[i];
	compose_gpu_tf_update(f, (float)*front, &bb, 1);
	return bb;
}

static bool begin(CompGpu *cg, const Document *d, int ti) {
	GpuTfLayer gl = { d->layers[ti]->id, 0, TW, TH, SRC, SRC };
	return compose_gpu_tf_begin(cg, &gl, 1, g_tex, TW * TH);
}

static void run_quads(PlatGpu *g) {
	static const struct { const char *name; double q[4][2]; } Q[] = {
		{ "identity", { { 90, 70 }, { 310, 70 }, { 310, 250 }, { 90, 250 } } },
		{ "moved by a fraction of a pixel", { { 190.3, 130.6 }, { 410.3, 130.6 }, { 410.3, 310.6 }, { 190.3, 310.6 } } },
		{ "scaled up", { { 20, 30 }, { 660, 30 }, { 660, 560 }, { 20, 560 } } },
		{ "rotated", { { 300, 60 }, { 490, 170 }, { 400, 326 }, { 210, 216 } } },
		{ "mirrored", { { 500, 100 }, { 280, 100 }, { 280, 280 }, { 500, 280 } } },
		{ "perspective", { { 200, 120 }, { 420, 160 }, { 560, 500 }, { 60, 430 } } },
		{ "partly outside the canvas", { { -120, -60 }, { 180, -60 }, { 180, 200 }, { -120, 200 } } },
	};
	Session s;
	int ti = make_doc(&s);
	CompGpu *cg = compose_gpu_create(g);
	long over = 0;
	check(sync_tiles(cg, s.doc, NULL) && diff_ref(cg, s.doc, &over) <= 2, "before the transform: GPU == reference");
	check(begin(cg, s.doc, ti), "begin uploads the texture");
	Rect last = SRC;
	for (size_t i = 0; i < sizeof Q / sizeof Q[0]; i++) {
		Homography inv; double front;
		Rect bb = set_quad(Q[i].q, &inv, &front), area = rect_union(last, bb);
		/* only the tiles a drag invalidates: stale ones elsewhere would show as differences */
		bool ok = sync_tiles(cg, s.doc, &area) && !compose_gpu_tf_failed();
		int m = diff_warped(cg, s.doc, ti, &inv, front, &over);
		char msg[128];
		snprintf(msg, sizeof msg, "%s: max %d/255, %ld px over 2", Q[i].name, m, over);
		check(ok && m <= 3 && over <= 20, msg);
		last = bb;
	}
	compose_gpu_tf_end();
	Rect area = rect_union(last, SRC);
	check(compose_gpu_tf_find(s.doc->layers[ti]->id) == NULL, "end forgets the layer");
	check(sync_tiles(cg, s.doc, &area) && diff_ref(cg, s.doc, &over) <= 2, "after the end: the layer is back, GPU == reference");
	compose_gpu_destroy(cg);
	session_close_document(&s);
}

static void run_cpu_tiles(PlatGpu *g) {
	static const double far_q[4][2] = { { 560, 400 }, { 690, 400 }, { 690, 590 }, { 560, 590 } };
	Session s;
	Homography inv; double front;
	int ti = make_doc(&s);
	CompGpu *cg = compose_gpu_create(g);
	cmd_run(&s, "layer.adjustment.brightnessContrast");
	Layer *top = doc_layer_mut(s.doc, s.doc->active);
	top->adjust.kind = ADJ_EQUALIZE; /* GPU cannot: every tile falls back to the CPU */
	top->gen++;
	check(begin(cg, s.doc, ti), "begin with a layer the shader cannot compose");
	set_quad(far_q, &inv, &front);
	check(sync_tiles(cg, s.doc, NULL) && compose_gpu_tf_failed(), "a CPU-composed tile raises the failure");
	compose_gpu_tf_end();
	check(!compose_gpu_tf_failed(), "end clears the failure");
	compose_gpu_destroy(cg);
	session_close_document(&s);

	ti = make_doc(&s);
	cg = compose_gpu_create(g);
	compose_gpu_set_vram_for_test(cg, (uint64_t)compose_gpu_census(s.doc, NULL));
	check(begin(cg, s.doc, ti), "begin under tight VRAM budget");
	set_quad(far_q, &inv, &front);
	bool synced = sync_tiles(cg, s.doc, NULL);
	int prefix = 0;
	compose_gpu_choose_route(s.doc, (uint64_t)compose_gpu_census(s.doc, NULL), &prefix);
	check(synced && compose_gpu_route(cg) == GPU_ROUTE_FULL && prefix == 0 && !compose_gpu_tf_failed(),
		"tight VRAM stays on GPU_ROUTE_FULL without CPU-prefix transform failure");
	compose_gpu_destroy(cg);
	check(compose_gpu_tf_failed() && !compose_gpu_tf_find(s.doc->layers[ti]->id), "a destroyed compositor takes the transform with it");
	compose_gpu_tf_end();
	session_close_document(&s);
}

/* Every selected layer of a large document has to be found, and no other. */
static void run_lookup(PlatGpu *g) {
	enum { N = 5000 };
	GpuTfLayer *gl = xcalloc(N, sizeof *gl);
	for (int i = 0; i < N; i++) gl[i] = (GpuTfLayer){ 1000u + (uint64_t)i * 2u, 0, 1, 1, rect_make(i, 0, i + 1, 1), rect_make(i, 0, i + 1, 1) };
	CompGpu *cg = compose_gpu_create(g);
	uint32_t one = 0xFFFFFFFFu;
	bool ok = compose_gpu_tf_begin(cg, gl, N, &one, 1);
	for (int i = 0; ok && i < N; i++) {
		const GpuTfLayer *t = compose_gpu_tf_find(gl[i].id);
		ok = t && t->src.x0 == i && !compose_gpu_tf_find(gl[i].id + 1);
	}
	check(ok, "5000 transformed layers are each found by id");
	gl[0].src = rect_make(0, 0, 70000, 10);
	check(!compose_gpu_tf_begin(cg, gl, 1, &one, 1), "a source wider than the shader entry is refused");
	compose_gpu_destroy(cg);
	xfree(gl);
}

int main(void) {
	trace_init();
	PlatGpu *g = plat_gpu_create();
	if (!g) { printf("test_gpu_transform: SKIP (no D3D11)\n"); return 0; }
	run_quads(g);
	run_cpu_tiles(g);
	run_lookup(g);
	printf("test_gpu_transform: %s\n", g_fail ? "FAILED" : "passed");
	return g_fail != 0;
}
