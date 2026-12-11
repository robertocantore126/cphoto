/* Claude's review probe for feat/poster-round: confirms suspected bugs by running them. */
#define PC_MEM_TAG MEM_DOC
#include "engine.h"
#include "io.h"
#include "ops.h"
#include "ops_vector.h"
#include "plat.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>

static Services services(void) { Services sv = { 0 }; return sv; }

static PathData *rect_path(float x0, float y0, float x1, float y1) {
	PathData *pd = xcalloc(1, sizeof *pd);
	pd->refs = 1; pd->nsub = 1; pd->subs[0].n = 4; pd->subs[0].closed = true;
	float xs[4] = { x0, x1, x1, x0 }, ys[4] = { y0, y0, y1, y1 };
	for (int i = 0; i < 4; i++) { pd->subs[0].pts[i].ax = xs[i]; pd->subs[0].pts[i].ay = ys[i]; }
	return pd;
}

static void add_shape(Session *s, ShapeKind k, float x0, float y0, float x1, float y1) {
	ShapeData sd; memset(&sd, 0, sizeof sd);
	sd.kind = k; sd.fill_kind = 1;
	sd.fill_rgb[0] = 0; sd.fill_rgb[1] = 0; sd.fill_rgb[2] = 1; sd.fill_rgb[3] = 1;
	sd.x = x0; sd.y = y0; sd.w = x1 - x0; sd.h = y1 - y0;
	if (k == SHAPE_CUSTOM) sd.custom_path = rect_path(x0, y0, x1, y1);
	layer_new_shape(s, &sd, NULL);
	if (sd.custom_path) path_release(sd.custom_path);
}

static float alpha_at(const Layer *l, int x, int y) {
	float p[4]; surface_read_rgba_region(&l->pixels, rect_make(x, y, x + 1, y + 1), p); return p[3];
}

static float comp_alpha(Document *d, int x, int y) {
	float p[4]; compose_region(d, rect_make(x, y, x + 1, y + 1), p); return p[3];
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	trace_init(); io_init();
	Session s; session_init(&s, services());

	/* 1. Unite of two overlapping custom rectangles: the overlap must stay filled */
	session_new_document(&s, 600, 600, 2, "unite");
	add_shape(&s, SHAPE_CUSTOM, 100, 100, 300, 300); int a = s.doc->active;
	add_shape(&s, SHAPE_CUSTOM, 200, 200, 400, 400); int b = s.doc->active;
	layer_select(&s, a); layer_select_toggle(&s, b);
	bool ok = m3_combine_shapes(&s, 0);
	const Layer *l = s.doc->layers[s.doc->active];
	printf("UNITE custom: ok=%d alpha in A only %.2f, B only %.2f, OVERLAP %.2f\n", ok,
		alpha_at(l, 150, 150), alpha_at(l, 350, 350), alpha_at(l, 250, 250));

	/* 2. Unite of two plain rectangle shapes (Rectangle tool) */
	session_new_document(&s, 600, 600, 2, "unite_rect");
	add_shape(&s, SHAPE_RECT, 100, 100, 300, 300); a = s.doc->active;
	add_shape(&s, SHAPE_ELLIPSE, 200, 200, 400, 400); b = s.doc->active;
	int before = s.doc->nlayers;
	layer_select(&s, a); layer_select_toggle(&s, b);
	ok = m3_combine_shapes(&s, 0);
	printf("UNITE rect+ellipse: ok=%d layers %d -> %d status \"%s\"\n", ok, before, s.doc->nlayers, s.status);

	/* 3. Unite keeps holes: a ring (outer + inner JOIN, even-odd) united with a far square */
	session_new_document(&s, 600, 600, 2, "ring");
	add_shape(&s, SHAPE_CUSTOM, 100, 100, 300, 300); a = s.doc->active;
	{
		ShapeData *sd = layer_shape_mut(doc_layer_mut(s.doc, a));
		PathData *pd = shape_custom_path_mut(sd);
		PathData *in = rect_path(150, 150, 250, 250);
		pd->subs[pd->nsub++] = in->subs[0];
		path_release(in);
		layer_shape_rebuild(s.doc, doc_layer_mut(s.doc, a));
	}
	add_shape(&s, SHAPE_CUSTOM, 400, 400, 500, 500); b = s.doc->active;
	layer_select(&s, a); layer_select_toggle(&s, b);
	m3_combine_shapes(&s, 0);
	l = s.doc->layers[s.doc->active];
	printf("UNITE ring+square: ring %.2f hole %.2f square %.2f\n", alpha_at(l, 120, 120), alpha_at(l, 200, 200), alpha_at(l, 450, 450));
	/* Subtract / Intersect / Exclude exact on two overlapping squares */
	for (int op = 1; op <= 3; op++) {
		session_new_document(&s, 600, 600, 2, "ops");
		add_shape(&s, SHAPE_RECT, 100, 100, 300, 300); a = s.doc->active;
		add_shape(&s, SHAPE_RECT, 200, 200, 400, 400); b = s.doc->active;
		layer_select(&s, a); layer_select_toggle(&s, b);
		bool r = m3_combine_shapes(&s, op);
		l = s.doc->layers[s.doc->active];
		printf("OP %d ok=%d kind=%d: A-only %.2f overlap %.2f B-only %.2f, history \"%s\"\n", op, r, l->kind,
			alpha_at(l, 150, 150), alpha_at(l, 250, 250), alpha_at(l, 350, 350), s.hist[s.hist_pos].label);
		history_undo(&s);
		printf("   undo -> %d layers\n", s.doc->nlayers);
	}

	/* 5. Content-Aware Fill on a red 200x200 square in a grey 1000x1000 layer */
	int W = 1000, H = 1000;
	session_new_document(&s, W, H, 0, "caf");
	{
		Layer *bl = doc_layer_mut(s.doc, s.doc->active);
		float *buf = xmalloc((size_t)W * H * 16);
		for (int i = 0; i < W * H; i++) {
			int x = i % W, y = i / W;
			bool red = x >= 400 && x < 600 && y >= 400 && y < 600;
			buf[i*4] = red ? 1.f : 0.5f; buf[i*4+1] = red ? 0.f : 0.5f; buf[i*4+2] = red ? 0.f : 0.5f; buf[i*4+3] = 1;
		}
		surface_write_rgba_region(&bl->pixels, doc_bounds(s.doc), buf);
		xfree(buf);
		if (bl->kind != LAYER_RASTER) printf("CAF layer kind %d\n", bl->kind);
	}
	sel_rect(s.doc, rect_make(390, 390, 610, 610), SEL_NEW);
	LARGE_INTEGER f, t0, t1; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t0);
	int n = m5_content_aware_fill(&s);
	QueryPerformanceCounter(&t1);
	float p[4]; surface_read_rgba_region(&s.doc->layers[s.doc->active]->pixels, rect_make(500, 500, 501, 501), p);
	printf("CAF 1000^2, 220px hole: %d px, %.0f ms, centre rgb %.2f %.2f %.2f (grey 0.50 expected) status \"%s\"\n",
		n, (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / f.QuadPart, p[0], p[1], p[2], s.status);

	/* Remove tool: a stroke along a red line on vertical stripes, and a loop around a red disc
	 * (close_loops: what the loop encloses goes too). The fill must be stripes, not red, not flat. */
	{
		const int RW = 320, RH = 220;
		session_new_document(&s, RW, RH, 2, "remove");
		Layer *rl = doc_layer_mut(s.doc, s.doc->active);
		float *buf = xmalloc((size_t)RW * RH * 16);
		for (int i = 0; i < RW * RH; i++) {
			int x = i % RW, y = i / RW;
			float v = (x / 3) % 2 ? 0.8f : 0.2f;
			bool red = (y >= 58 && y < 63 && x >= 60 && x < 260) || (x - 160) * (x - 160) + (y - 150) * (y - 150) < 15 * 15;
			buf[i*4] = red ? 0.9f : v; buf[i*4+1] = red ? 0.05f : v; buf[i*4+2] = red ? 0.05f : v; buf[i*4+3] = 1;
		}
		surface_write_rgba_region(&rl->pixels, doc_bounds(s.doc), buf);
		session_invalidate_layer(&s, rl);
		session_set_tool(&s, TOOL_REMOVE);
		BrushSettings *bs = session_brush(&s);
		if (bs) { bs->size = 14.0f; bs->hardness = 1.0f; bs->opacity = 1.0f; bs->flow = 1.0f; }
		QueryPerformanceCounter(&t0);
		tool_down(&s, 60, 60, 1.0f, 0);
		for (int x = 60; x <= 260; x += 4) tool_move(&s, x, 60, 1.0f, 0);
		tool_up(&s, 260, 60, 0);
		QueryPerformanceCounter(&t1);
		double line_ms = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / f.QuadPart;
		tool_down(&s, 160 + 26, 150, 1.0f, 0);
		for (int k = 1; k <= 64; k++) {
			double a2 = k * 6.2831853 / 64.0;
			tool_move(&s, 160 + 26 * cos(a2), 150 + 26 * sin(a2), 1.0f, 0);
		}
		tool_up(&s, 160 + 26, 150, 0);
		float *o = xmalloc((size_t)RW * RH * 16);
		surface_read_rgba_region(&s.doc->layers[s.doc->active]->pixels, doc_bounds(s.doc), o);
		double red_line = 0, red_disc = 0, edges = 0, edges_ref = 0;
		for (int x = 70; x < 250; x++) {
			size_t i = ((size_t)60 * RW + x) * 4;
			red_line += o[i] - o[i + 1];
			edges += fabsf(o[i + 4 + 1] - o[i + 1]);
			edges_ref += fabsf(buf[i + 4 + 1 - (size_t)30 * RW * 4] - buf[i + 1 - (size_t)30 * RW * 4]);
		}
		for (int y = 140; y < 160; y++)
			for (int x = 150; x < 170; x++) { size_t i = ((size_t)y * RW + x) * 4; red_disc += o[i] - o[i + 1]; }
		printf("REMOVE line: %.0f ms, red excess %.3f, stripe edges %.1f (reference %.1f); loop: disc red excess %.3f; history \"%s\"\n",
			line_ms, red_line / 180.0, edges, edges_ref, red_disc / 400.0, s.status);
		printf("REMOVE %s\n", red_line / 180.0 < 0.03 && red_disc / 400.0 < 0.03 && edges > 0.6 * edges_ref ? "OK" : "FAILED");
		xfree(o); xfree(buf);
	}
	return 0;
}
