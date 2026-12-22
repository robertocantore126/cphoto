/* Gate: a big brush paints what the screen shows first (paint_late.c). Whatever the view was during the stroke, and
 * however it moved, the layer ends with the bytes of a stroke painted everywhere at once; the small copies shown
 * meanwhile are close to the picture they stand for; cancel puts the layer back. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "io.h"
#include "job.h"
#include "paint.h"
#include "plat.h"
#include "raster_defer.h"
#include "spill.h"
#include "trace/trace.h"
#include <stdio.h>
#include <string.h>

enum { W = 1900, H = 1500 };
static uint32_t g_seed = 5;
static int rnd(int n) { g_seed = g_seed * 1664525u + 1013904223u; return (int)((g_seed >> 8) % (uint32_t)n); }
static float unit(void) { return (float)rnd(1001) / 1000.0f; }
static int g_bad;
static void check(bool ok, const char *what, int i) { if (!ok) { g_bad++; if (g_bad < 20) printf("  FAIL %s, stroke %d\n", what, i); } }

static void fill(Surface *s) {
	int ch = pf_bpp(s->fmt);
	for (int ty = 0; ty <= (H - 1) >> 8; ty++) for (int tx = 0; tx <= (W - 1) >> 8; tx++) {
		if ((tx + ty) % 5 == 3) continue;
		uint8_t *p = tile_pin_mut(surface_tile_mut(s, tx, ty));
		int a = rnd(200), b = rnd(200);
		for (int y = 0; y < 256; y++) for (int x = 0; x < 256; x++) for (int c = 0; c < ch; c++) *p++ = (uint8_t)(c == 3 ? (x < 40 ? 0 : 255 - y / 3) : (a + x / 5 + (y * c) / 6 + b / (c + 1)) & 255);
		tile_unpin_mut(surface_tile_get(s, tx, ty));
	}
}

static uint8_t *bytes(const Surface *s, size_t *n) {
	size_t tb = surface_tile_bytes(s);
	int nt = ((W + 255) >> 8) * ((H + 255) >> 8), k = 0;
	uint8_t *o = malloc(tb * (size_t)nt);
	for (int ty = 0; ty <= (H - 1) >> 8; ty++) for (int tx = 0; tx <= (W - 1) >> 8; tx++) surface_tile_copy(s, tx, ty, o + tb * (size_t)k++);
	*n = tb * (size_t)nt;
	return o;
}

/* Every small copy the view was given against the average of the finished tile: mean over the tiles, in 1/255. */
static double mini_error(const Surface *seen, const Surface *done, int *count) {
	double sum = 0; int n = 0;
	static uint8_t avg[MINI * MINI * 4];
	for (int ty = 0; ty <= (H - 1) >> 8; ty++) for (int tx = 0; tx <= (W - 1) >> 8; tx++) {
		Tile *a = surface_tile_get(seen, tx, ty), *b = surface_tile_get(done, tx, ty);
		if (!a || !b || !tile_is_deferred(a) || tx == (W - 1) >> 8 || ty == (H - 1) >> 8) continue;
		const uint8_t *m = tile_mini(a);
		tile_downsample_rgba8(tile_pin(b), avg, 2);
		tile_unpin(b);
		for (int i = 0; i < MINI * MINI * 4; i += 4) for (int c = 0; c < 4; c++) {
			double pa = c == 3 ? m[i + 3] : m[i + c] * m[i + 3] / 255.0, pb = c == 3 ? avg[i + 3] : avg[i + c] * avg[i + 3] / 255.0;
			sum += fabs(pa - pb); n++;
		}
	}
	*count += n;
	return n ? sum / n : 0;
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	par_init(); trace_init(); io_init(); spill_set_ui_thread();
	Session s = { 0 };
	session_init(&s, (Services){ 0 });
	session_new_document(&s, W, H, 0, "late");
	cmd_run(&s, "layer.new");
	Surface empty, full, mask, sel;
	surface_clone(&empty, &doc_layer_mut(s.doc, s.doc->active)->pixels);
	surface_clone(&full, &empty); fill(&full);
	PixelFormat g8 = pf_make(MODE_GRAYSCALE, SAMPLE_U8, false);
	surface_init(&mask, g8, (float[MAX_CHANNELS]){ 1 }); fill(&mask);
	surface_init(&sel, g8, (float[MAX_CHANNELS]){ 0 }); fill(&sel);
	int left_strokes = 0, small_strokes = 0, compared = 0; double worst = 0;
	static const float SIZE[] = { 260, 400, 900, 2600, 120, 1500 };
	for (int i = 0; i < 150; i++) {
		BrushSettings b;
		brush_default(&b);
		b.size = SIZE[i % 6]; b.hardness = i % 5 == 4 ? 1.0f : i % 3 ? 0.0f : unit(); b.opacity = i % 3 ? 1.0f : unit(); b.flow = i % 4 ? 1.0f : unit(); b.spacing = 0.05f + 0.2f * unit();
		b.color[0] = unit(); b.color[1] = unit(); b.color[2] = unit(); b.pressure_opacity = i % 2; b.pressure_size = i % 7 == 1;
		b.erase = i % 6 == 5; if (b.erase) b.eraser_kind = (uint8_t)(i % 4 == 1 ? ERASE_BLEND : i % 4 == 3 ? ERASE_FEATHER : ERASE_CLASSIC);
		b.feather = 80; b.aliased = i % 13 == 6; b.roundness = i % 8 == 2 ? 0.4f : 1.0f; b.angle = i % 8 == 2 ? 30.0f : 0; b.scatter = i % 9 == 4 ? 0.5f : 0; b.size_jitter = i % 9 == 4 ? 0.5f : 0;
		if (i % 10 == 3) b.mode = BLEND_MULTIPLY; if (i % 17 == 9) b.mode = BLEND_DISSOLVE;
		bool on_mask = i % 8 == 7, lock = i % 7 == 5;
		const Surface *in = on_mask ? &mask : i & 1 ? &full : &empty, *se = i % 4 == 2 ? &sel : NULL;
		StrokePoint p[6] = { { 0 } }; int np = 2 + rnd(5);
		for (int k = 0; k < np; k++) { p[k].x = rnd(W * 8) / 8.0; p[k].y = rnd(H * 8) / 8.0; p[k].pressure = 0.2f + 0.8f * unit(); }
		SymmetryConfig sym = { i % 12 == 8 ? SYM_MIRROR_X : i % 12 == 10 ? SYM_MANDALA : SYM_NONE, W * 0.5, H * 0.5, 5, false };
		Surface out[2], seen = { 0 };
		bool minis = false, left = false;
		for (int way = 0; way < 2; way++) {
			StrokeRenderer r;
			surface_clone(&out[way], in);
			if (on_mask) stroke_begin_mask(&r, &b, in, se, rect_make(0, 0, W, H)); else stroke_begin(&r, &b, in, se, rect_make(0, 0, W, H), lock);
			if (b.erase && i % 2) { r.erase_to_color = true; r.erase_color[1] = 0.5f; r.erase_color[3] = 1; }
			if (sym.mode) stroke_set_symmetry(&r, sym);
			for (int k = 0; k < np; k++) {
				if (way) { int x = rnd(W), y = rnd(H); static const int STEP[] = { 1, 2, 4, 8, 16 }; bool all = rnd(3) == 0; stroke_set_view(&r, all ? rect_make(0, 0, W, H) : rect_make(x, y, x + 500, y + 300), STEP[rnd(5)]); }
				stroke_add(&r, p[k], &out[way]);
				if (way && k == np / 2 && rnd(3) == 0) { Surface c; surface_clone(&c, &out[1]); surface_realize(&c); surface_free(&c); } /* someone reads it half way */
			}
			if (way) {
				left = stroke_left_tiles(&r, &minis);
				surface_clone(&seen, &out[1]);
				if (i % 5 == 0) { Surface back; surface_clone(&back, &out[1]); surface_assign(&back, &r.pre); size_t n, m; uint8_t *x = bytes(&back, &n), *y = bytes(in, &m); check(n == m && !memcmp(x, y, n), "cancel", i); free(x); free(y); surface_free(&back); }
			}
			stroke_end(&r);
		}
		left_strokes += left; small_strokes += minis;
		if (minis) { double e = mini_error(&seen, &out[0], &compared); if (e > worst) worst = e; check(e < 2.5, "the small copies", i); }
		if (i % 2) { defer_fill(&out[1]); for (int k = 0; k < 2000 && defer_fill_busy(); k++) plat_sleep(1); }
		size_t n, m; uint8_t *x = bytes(&out[0], &n), *y = bytes(&out[1], &m);
		check(n == m && !memcmp(x, y, n), "the pixels", i);
		free(x); free(y);
		if (i % 3 == 0 && !on_mask) { surface_assign(&full, &out[1]); if (i % 30 == 0) fill(&full); } /* the next stroke on tiles still to be computed */
		surface_free(&out[0]); surface_free(&out[1]); surface_free(&seen);
	}
	printf("test_brush_late: 150 strokes, %d left tiles for later, %d drew small copies (%d values, worst mean difference %.2f/255), %d failures\n", left_strokes, small_strokes, compared, worst, g_bad);
	return g_bad || left_strokes < 60 || small_strokes < 25;
}
