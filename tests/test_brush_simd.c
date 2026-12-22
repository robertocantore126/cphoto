/* Gate: the brush's eight-pixels-at-once rows (paint_simd.c) give the bytes of the plain code.
 * The same random strokes are painted with and without them: soft and hard tips of many sizes, on empty and on painted
 * layers, with transparency locked, at partial opacity and flow, erasing. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "io.h"
#include "job.h"
#include "paint.h"
#include "plat.h"
#include "spill.h"
#include "switches.h"
#include "trace/trace.h"
#include <stdio.h>
#include <string.h>

enum { W = 900, H = 700 };
static uint32_t g_seed = 11;
static int rnd(int n) { g_seed = g_seed * 1664525u + 1013904223u; return (int)((g_seed >> 8) % (uint32_t)n); }
static float unit(void) { return (float)rnd(1001) / 1000.0f; }

static void noise(Surface *s, Rect r, int holes) {
	for (int ty = r.y0 >> 8; ty <= (r.y1 - 1) >> 8; ty++) for (int tx = r.x0 >> 8; tx <= (r.x1 - 1) >> 8; tx++) {
		uint8_t *p = tile_pin_mut(surface_tile_mut(s, tx, ty));
		for (int i = 0; i < TILE_SIZE * TILE_SIZE; i++, p += 4) {
			p[0] = (uint8_t)rnd(256); p[1] = (uint8_t)rnd(256); p[2] = (uint8_t)rnd(256);
			p[3] = (uint8_t)(rnd(4) < holes ? 0 : rnd(3) ? 255 : rnd(256));
		}
		tile_unpin_mut(surface_tile_get(s, tx, ty));
	}
}

static void stroke(Surface *out, const Surface *in, const BrushSettings *b, const Surface *sel, bool lock, const StrokePoint *p, int np) {
	StrokeRenderer r;
	surface_clone(out, in);
	stroke_begin(&r, b, in, sel, rect_make(0, 0, W, H), lock);
	for (int i = 0; i < np; i++) stroke_add(&r, p[i], out);
	stroke_end(&r);
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	par_init(); trace_init(); io_init(); spill_set_ui_thread();
	if (!cpu_has_avx2()) { printf("test_brush_simd: this processor has no AVX2, nothing to compare\n"); return 0; }
	Session s = { 0 };
	session_init(&s, (Services){ 0 });
	session_new_document(&s, W, H, 0, "brush");
	cmd_run(&s, "layer.new");
	Surface empty, full;
	surface_clone(&empty, &doc_layer_mut(s.doc, s.doc->active)->pixels);
	surface_clone(&full, &empty);
	noise(&full, rect_make(0, 0, W, H), 1);
	uint8_t *a = malloc(W * H * 4 * sizeof(float)), *c = malloc(W * H * 4 * sizeof(float));
	int bad = 0, painted = 0, strokes = 0;
	static const float SIZE[] = { 9, 24, 61, 130, 333, 700 };
	for (int i = 0; i < 240; i++) {
		BrushSettings b;
		brush_default(&b);
		b.size = SIZE[i % 6]; b.hardness = i % 5 == 4 ? 1.0f : unit(); b.opacity = i % 3 ? 1.0f : unit(); b.flow = i % 4 ? 1.0f : unit();
		b.color[0] = unit(); b.color[1] = unit(); b.color[2] = i % 7 ? unit() : 1.0f; b.color[3] = 1.0f;
		b.pressure_opacity = i % 2; b.erase = i % 11 == 10;
		StrokePoint p[4] = { { 0 } };
		for (int k = 0; k < 4; k++) { p[k].x = rnd(W * 8) / 8.0; p[k].y = rnd(H * 8) / 8.0; p[k].pressure = 0.2f + 0.8f * unit(); }
		const Surface *in = i & 1 ? &full : &empty;
		Surface fast, plain;
		g_pc_sw.CPHOTO_NO_SIMD = false; stroke(&fast, in, &b, NULL, i % 6 == 5, p, 4);
		g_pc_sw.CPHOTO_NO_SIMD = true; stroke(&plain, in, &b, NULL, i % 6 == 5, p, 4);
		g_pc_sw.CPHOTO_NO_SIMD = false;
		surface_read_rgba_region(&fast, rect_make(0, 0, W, H), (float *)a); surface_read_rgba_region(&plain, rect_make(0, 0, W, H), (float *)c);
		bad += memcmp(a, c, W * H * 4 * sizeof(float)) != 0;
		surface_read_rgba_region(in, rect_make(0, 0, W, H), (float *)c);
		painted += memcmp(a, c, W * H * 4 * sizeof(float)) != 0; strokes++;
		surface_free(&fast); surface_free(&plain);
	}
	printf("test_brush_simd: %d strokes, %d of them changed the layer, %d differ from the plain code\n", strokes, painted, bad);
	return bad || painted < strokes / 2;
}
