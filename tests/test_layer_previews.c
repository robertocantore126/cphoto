/* Gate: the Layers panel's previews (gui_thumbs.c, compiled in). Whatever the size of the document
 * and of the preview, it is the average of what it covers; it follows edits; making it never
 * computes or reads a large layer on the interface's thread; and what is kept stays bounded. */
#include "../src/gui_thumbs.c"
#include "ops.h"
#include <stdio.h>
#include <string.h>

static int g_bad;
static App A;
static uint32_t g_px[256 * 256];

static void check(bool ok, const char *what) {
	printf("  %-86s %s\n", what, ok ? "ok" : "FAIL");
	g_bad += !ok;
}

static void paint(Surface *s, int w, int h, int seed) {
	float *row = xmalloc((size_t)w * 4 * sizeof(float));
	for (int y = 0; y < h; y++) {
		for (int x = 0; x < w; x++) {
			float *p = row + x * 4;
			p[0] = (float)x / w; p[1] = (float)y / h; p[2] = (float)(((x >> 5) ^ (y >> 5) ^ seed) & 15) / 15.0f;
			p[3] = (x * 7 / w + y * 5 / h + seed) % 4 ? 1.0f : 0.0f;
		}
		surface_write_rgba_region(s, rect_make(0, y, w, y + 1), row);
	}
	xfree(row);
}

static bool draw(const Layer *l, int kind, int size) {
	gui_thumbs_frame(&A);
	return gui_thumb_draw(&A, rect_make(0, 0, size, size), l, kind);
}

static int wait_for(const Layer *l, int kind, int size) { /* how many frames until it shows and is up to date */
	for (int i = 1; i < 2000; i++) {
		if (draw(l, kind, size) && !A.thumbs_pending) return i;
		Sleep(2);
	}
	return -1;
}

/* Mean difference, of 255, from the plain average of every pixel; the chequers are left out: only where the layer is opaque. */
static double off_by(const Document *d, const Layer *l, int size, int shift) {
	Rect r = gui_thumb_rect(d, rect_make(0, 0, size, size));
	double sum = 0, n = 0;
	for (int y = r.y0; y < r.y1; y++) for (int x = r.x0; x < r.x1; x++) {
		Rect c = rect_make((int)((int64_t)(x - r.x0) * d->w / rect_w(r)), (int)((int64_t)(y - r.y0) * d->h / rect_h(r)), 0, 0);
		c.x1 = imax(c.x0 + 1, (int)((int64_t)(x - r.x0 + 1) * d->w / rect_w(r))); c.y1 = imax(c.y0 + 1, (int)((int64_t)(y - r.y0 + 1) * d->h / rect_h(r)));
		double v[3] = { 0 }, k = 0;
		int dx = imax(1, rect_w(c) / 12), dy = imax(1, rect_h(c) / 12); /* 144 of them say the same */
		bool solid = true;
		for (int j = c.y0; j < c.y1 && solid; j += dy) for (int i = c.x0; i < c.x1; i += dx) {
			float p[4];
			surface_read_rgba(&l->pixels, i - l->ox + shift, j - l->oy, p);
			if (p[3] < 1.0f) { solid = false; break; }
			for (int q = 0; q < 3; q++) v[q] += p[q];
			k++;
		}
		if (!solid) continue;
		uint32_t is = g_px[y * 256 + x];
		int got[3] = { (int)(is >> 16 & 255), (int)(is >> 8 & 255), (int)(is & 255) };
		for (int q = 0; q < 3; q++) sum += fabs(got[q] - v[q] / k * 255.0);
		n += 3;
	}
	return n ? sum / n : 999;
}

int main(void) {
	par_init();
	trace_init();
	A.ui.fb.px = g_px; A.ui.fb.w = A.ui.fb.h = 256; A.ui.fb.clip = rect_make(0, 0, 256, 256); A.ui.sc = 1;
	static const struct { int w, h; SampleType t; int ox, oy; } D[] = {
		{ 90, 60, SAMPLE_U8, 0, 0 }, { 700, 1000, SAMPLE_U8, 13, -21 }, { 3000, 2000, SAMPLE_U8, 0, 0 }, { 3000, 2000, SAMPLE_U16, -37, 90 }, { 2100, 2900, SAMPLE_F32, 5, 3 } };
	char what[160];
	for (int i = 0; i < 5; i++) {
		session_init(&A.s, (Services){ 0 });
		session_set_document(&A.s, doc_new(D[i].w, D[i].h, MODE_RGB, D[i].t, NULL, "t"), "t");
		Document *d = A.s.doc;
		Layer *l = doc_active_mut(d);
		paint(&l->pixels, D[i].w, D[i].h, i);
		l->ox = D[i].ox; l->oy = D[i].oy;
		for (int size = 40; size <= 224; size = size == 40 ? 112 : size * 2) {
			memset(g_px, 0, sizeof g_px);
			int f = wait_for(l, 0, size);
			double e = off_by(d, l, size, 0), wrong = off_by(d, l, size, D[i].w / 8);
			snprintf(what, sizeof what, "%d x %d at %d px: %.1f of 255 off the true average (%.0f if shifted)", D[i].w, D[i].h, size, e, wrong);
			check(f > 0 && e < (size == 40 ? 10.0 : 4.0) && wrong > 2.0 * e + 4.0, what);
		}
		uint32_t before = g_px[128 * 256 + 100];
		float red[4] = { 1, 0, 0, 1 };
		surface_fill_rect(&l->pixels, rect_make(0, 0, D[i].w, D[i].h), red);
		l->ox = l->oy = 0;
		l->gen++;
		check(wait_for(l, 0, 224) > 0 && g_px[112 * 256 + 112] == rgb(255, 0, 0) && before != rgb(255, 0, 0), "an edit shows");
	}

	/* A large layer whose pixels are still to be computed: the panel asks and goes on. */
	session_set_document(&A.s, doc_new(6000, 6000, MODE_RGB, SAMPLE_U8, NULL, "big"), "big");
	Layer *l = doc_active_mut(A.s.doc);
	paint(&l->pixels, 6000, 6000, 3);
	double t0 = now_ms();
	bool at_once = draw(l, 0, 112);
	double asked = now_ms() - t0;
	bool waiting = A.thumbs_pending;
	int frames = wait_for(l, 0, 112);
	snprintf(what, sizeof what, "36 megapixels never drawn before: asked for in %.1f ms, shown %d frames later", asked, frames);
	check(!at_once && waiting && frames > 0 && asked < 8.0, what);
	check(draw(l, 0, 112) && !A.thumbs_pending, "and then it is kept");
	for (int i = 0; i < 900; i++) { /* as many layers scrolled past */
		Layer other = *l;
		other.id = 1000000 + (uint64_t)i;
		draw(&other, 0, 112);
	}
	size_t held = 0;
	int n = 0;
	for (int i = 0; i < THUMB_SLOTS; i++) if (g_t[i].px) { held += key_bytes(&g_t[i].key); n++; }
	snprintf(what, sizeof what, "900 layers scrolled past: %d previews kept, %.0f MB of %d", n, held / 1048576.0, THUMB_BYTES >> 20);
	check(held == g_bytes && held <= THUMB_BYTES && n > 100, what);
	printf("test_layer_previews: %s\n", g_bad ? "FAIL" : "OK");
	return g_bad != 0;
}
