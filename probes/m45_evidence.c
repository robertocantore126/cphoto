/* M4.2-M4.4 and M5 evidence: every menu row of this round on a real document, through the same
 * engine_filter_apply / m5_content_aware_fill call the menu makes, with the numbers printed.
 * Run: tools\run_m45_probe.bat */
#define PC_MEM_TAG MEM_DOC
#include "engine.h"
#include "filters.h"
#include "io.h"
#include "ops.h"
#include "plat.h"
#include "plat_dwrite_win32.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static int g_fail;
static void ok(bool cond, const char *what, const char *detail) {
	printf("%s  %-58s %s\n", cond ? "PASS" : "FAIL", what, detail ? detail : "");
	if (!cond) g_fail++;
}

static bool probe_raster(void *app, const TextData *td, float dpi, uint8_t **rgba, int *w, int *h, int *x, int *y) {
	(void)app;
	return plat_text_rasterize(td, dpi, rgba, w, h, x, y);
}
static bool probe_glyph(void *app, const TextData *td, float dpi, PathData *out) {
	(void)app;
	return plat_text_glyph_path(td, dpi, out);
}
static Services services(void) {
	Services sv = { NULL, NULL, NULL, NULL, probe_raster, probe_glyph, NULL };
	return sv;
}

#define PW 160
#define PH 120

/* A picture with something to smooth, to push and to remove: a grey ramp, a red square and a
 * black/white checker, painted into the active raster layer at (0,0)-(PW,PH). */
static void paint_scene(Session *s) {
	Layer *l = doc_layer_mut(s->doc, s->doc->active);
	float *buf = xmalloc(PW * PH * 4 * sizeof(float));
	for (int y = 0; y < PH; y++) {
		for (int x = 0; x < PW; x++) {
			size_t i = ((size_t)y * PW + x) * 4;
			float g = 0.15f + 0.7f * (float)x / (float)PW;
			float r = g, gg = g, b = g;
			if (x >= 120 && x < 150 && y >= 70 && y < 100) { r = g > 0.5f ? 0.05f : 0.95f; gg = r; b = r; }
			if (x >= 60 && x < 80 && y >= 40 && y < 60) { r = 0.85f; gg = 0.06f; b = 0.05f; }
			/* a noisy patch that a smoothing brush must calm down */
			if (x >= 20 && x < 60 && y >= 80 && y < 110) {
				unsigned hsh = (unsigned)(x * 73856093 ^ y * 19349663);
				float n = (float)((hsh >> 9) & 255) / 255.0f - 0.5f;
				r += n * 0.30f; gg += n * 0.30f; b += n * 0.30f;
			}
			buf[i] = r; buf[i + 1] = gg; buf[i + 2] = b; buf[i + 3] = 1.0f;
		}
	}
	surface_write_rgba_region(&l->pixels, rect_make(0, 0, PW, PH), buf);
	xfree(buf);
	session_invalidate_layer(s, l);
}

typedef struct { float mean, var, edge, black; double sum; } Stat;

static void stat_of(const float *px, int w, int h, Stat *st) {
	memset(st, 0, sizeof *st);
	double sum = 0, sum2 = 0, edge = 0;
	int nb = 0;
	for (int y = 0; y < h; y++) {
		for (int x = 0; x < w; x++) {
			size_t i = ((size_t)y * w + x) * 4;
			double l = 0.299 * px[i] + 0.587 * px[i + 1] + 0.114 * px[i + 2];
			sum += l; sum2 += l * l;
			if (l < 0.02) nb++;
			if (x + 1 < w) {
				size_t j = i + 4;
				double r = 0.299 * px[j] + 0.587 * px[j + 1] + 0.114 * px[j + 2];
				edge += fabs(r - l);
			}
		}
	}
	size_t n = (size_t)w * h;
	st->mean = (float)(sum / (double)n);
	st->var = (float)(sum2 / (double)n - (sum / (double)n) * (sum / (double)n));
	st->edge = (float)(edge / (double)n);
	st->black = (float)nb / (float)n;
}

static bool read_layer(Session *s, float **px) {
	Rect r = rect_make(0, 0, PW, PH);
	*px = xmalloc((size_t)PW * PH * 4 * sizeof(float));
	surface_read_rgba_region(&doc_active(s->doc)->pixels, r, *px);
	return true;
}

/* Runs the row through the engine, as the Filter menu OK button does. */
static bool run_filter(Session *s, FilterKind k) {
	FilterExParams p;
	memset(&p, 0, sizeof p);
	filter_ex_defaults(k, &p);
	char err[256];
	bool r = engine_filter_apply(s, &p, false, err, sizeof err);
	if (!r) printf("      engine said: %s\n", err);
	return r;
}

/* Fraction of pixels that moved by more than 1/255 in any channel. */
static float changed_fraction(const float *a, const float *b, int n) {
	int ch = 0;
	for (int i = 0; i < n; i++) {
		if (fabsf(a[i * 4] - b[i * 4]) > 0.004f || fabsf(a[i * 4 + 1] - b[i * 4 + 1]) > 0.004f ||
			fabsf(a[i * 4 + 2] - b[i * 4 + 2]) > 0.004f) ch++;
	}
	return (float)ch / (float)n;
}

static void fresh(Session *s, const char *name) {
	session_new_document(s, PW, PH, 2, name);
	paint_scene(s);
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	trace_init();
	io_init();
	Session s;
	session_init(&s, services());
	char line[320];
	FilterKind kinds[5] = { FILTER_FIELD_BLUR, FILTER_IRIS_BLUR, FILTER_TILT_SHIFT, FILTER_PATH_BLUR, FILTER_SPIN_BLUR };
	const char *kname[5] = { "Field Blur", "Iris Blur", "Tilt-Shift", "Path Blur", "Spin Blur" };

	fresh(&s, "m45");
	ok(s.doc && s.doc->active >= 0 && doc_active(s.doc)->kind == LAYER_RASTER,
		"a fresh document gives a raster layer", s.doc ? "ok" : "no document");

	/* ---- M4.2 Stylize ---- */
	fresh(&s, "m45_oil");
	{
		float *a, *b; Stat sa, sb;
		read_layer(&s, &a); stat_of(a, PW, PH, &sa);
		bool r = run_filter(&s, FILTER_OIL_PAINT);
		read_layer(&s, &b); stat_of(b, PW, PH, &sb);
		float ch = changed_fraction(a, b, PW * PH);
		/* the noise in the lower-left patch must be calmed by the brush */
		double va = 0, vb = 0, ma = 0, mb = 0;
		int np = 0;
		for (int y = 80; y < 110; y++) for (int x = 20; x < 60; x++) {
			size_t i = ((size_t)y * PW + x) * 4;
			float la = 0.299f * a[i] + 0.587f * a[i + 1] + 0.114f * a[i + 2];
			float lb = 0.299f * b[i] + 0.587f * b[i + 1] + 0.114f * b[i + 2];
			ma += la; mb += lb; va += la * la; vb += lb * lb; np++;
		}
		ma /= np; mb /= np;
		float na = (float)(va / np - ma * ma), nb = (float)(vb / np - mb * mb);
		(void)na;
		snprintf(line, sizeof line, "changed %.1f%%, noise variance %.4f -> %.4f, edge %.4f -> %.4f",
			ch * 100.0f, na, nb, sa.edge, sb.edge);
		/* the noise is brushed out; the lit bristle relief (lighting on by default) adds stroke edges */
		ok(r && ch > 0.20f && nb < na * 0.5f, "Oil Paint calms detail into flat strokes", line);
		xfree(a); xfree(b);
	}

	/* Diffuse, all four modes: each must move pixels; Darken may not brighten the mean. */
	{
		static const char *modes[4] = { "Normal", "Darken Only", "Lighten Only", "Anisotropic" };
		for (int m = 0; m < 4; m++) {
			fresh(&s, "m45_diffuse");
			float *a, *b; Stat sa, sb;
			read_layer(&s, &a); stat_of(a, PW, PH, &sa);
			FilterExParams p; memset(&p, 0, sizeof p);
			filter_ex_defaults(FILTER_DIFFUSE, &p);
			p.i45[0] = m;
			char err[256];
			bool r = engine_filter_apply(&s, &p, false, err, sizeof err);
			read_layer(&s, &b); stat_of(b, PW, PH, &sb);
			float ch = changed_fraction(a, b, PW * PH);
			bool mean_ok = m == 1 ? sb.mean <= sa.mean + 0.02f : m == 2 ? sb.mean >= sa.mean - 0.02f : true;
			snprintf(line, sizeof line, "mode %-12s changed %.1f%%, mean %.3f -> %.3f", modes[m], ch * 100.0f, sa.mean, sb.mean);
			/* Darken / Lighten / Anisotropic keep a pixel unless its neighbour qualifies: on this
			 * ramp about half as many move as in Normal */
			ok(r && ch > (m == 0 ? 0.10f : 0.03f) && mean_ok, "Diffuse displaces pixels", line);
			xfree(a); xfree(b);
		}
	}

	fresh(&s, "m45_extrude");
	{
		float *a, *b; read_layer(&s, &a);
		FilterExParams ep; memset(&ep, 0, sizeof ep);
		filter_ex_defaults(FILTER_EXTRUDE, &ep);
		ep.i45[2] = 1;   /* Solid Front Faces (off by default, as in Photoshop) */
		char eerr[256];
		bool r = engine_filter_apply(&s, &ep, false, eerr, sizeof eerr);
		read_layer(&s, &b);
		float ch = changed_fraction(a, b, PW * PH);
		/* Solid front faces: two points inside one 20 px block have the same colour. */
		bool uniform = fabsf(b[((size_t)3 * PW + 3) * 4] - b[((size_t)3 * PW + 9) * 4]) < 0.004f;
		snprintf(line, sizeof line, "changed %.1f%%, block 20x20 flat: %s", ch * 100.0f, uniform ? "yes" : "no");
		ok(r && ch > 0.20f && uniform, "Extrude cuts the picture into pushed blocks", line);
		xfree(a); xfree(b);
	}

	fresh(&s, "m45_tiles");
	{
		float *a, *b; read_layer(&s, &a);
		bool r = run_filter(&s, FILTER_TILES);
		read_layer(&s, &b);
		float ch = changed_fraction(a, b, PW * PH);
		int opaque = 0;
		for (int y = 0; y < PH; y++) for (int x = 0; x < PW; x++) opaque += b[((size_t)y * PW + x) * 4 + 3] > 0.9f;
		snprintf(line, sizeof line, "changed %.1f%%, opaque %d/%d", ch * 100.0f, opaque, PW * PH);
		ok(r && ch > 0.10f && opaque == PW * PH, "Tiles moves each tile and fills the gaps", line);
		xfree(a); xfree(b);
	}

	fresh(&s, "m45_trace");
	{
		float *a, *b; read_layer(&s, &a);
		bool r = run_filter(&s, FILTER_TRACE_CONTOUR);
		read_layer(&s, &b);
		Stat st; stat_of(b, PW, PH, &st);
		int binary = 1;
		for (int i = 0; i < PW * PH; i++) {
			float v = b[i * 4];
			if (v > 0.004f && v < 0.996f) { binary = 0; break; }
		}
		snprintf(line, sizeof line, "black %.1f%% of the picture, binary output: %s", st.black * 100.0f, binary ? "yes" : "no");
		ok(r && st.black > 0.002f && st.black < 0.60f && binary, "Trace Contour draws one line at the level", line);
		xfree(a); xfree(b);
	}

	/* ---- M4.3/M4.4 Blur Gallery, five modes ---- */
	for (int g = 0; g < 5; g++) {
		fresh(&s, "m45_gallery");
		float *a, *b; read_layer(&s, &a);
		bool r = run_filter(&s, kinds[g]);
		read_layer(&s, &b);
		float ch = changed_fraction(a, b, PW * PH);
		/* The focused centre keeps its detail; the far corner loses it. */
		float ca[4 * 400], cb[4 * 400];
		surface_read_rgba_region(&doc_active(s.doc)->pixels, rect_make(70, 50, 90, 70), cb);
		Stat c; c.mean = 0;
		bool centre_same = true;
		for (int i = 0; i < 20 * 20; i++)
			if (fabsf(a[((size_t)(50 + i / 20) * PW + 70 + i % 20) * 4] - cb[i * 4]) > 0.004f) centre_same = false;
		(void)ca; (void)c;
		/* the default Field Blur is one pin: the whole layer blurs alike */
		bool centre_ok = kinds[g] == FILTER_IRIS_BLUR ? centre_same : true;
		snprintf(line, sizeof line, "%s: changed %.1f%%, focus kept: %s", kname[g], ch * 100.0f, centre_same ? "yes" : "no");
		/* a spin's symmetric arc averages a linear ramp back to itself: only the red square's
		 * edges inside the 36 px ellipse move */
		ok(r && ch > (kinds[g] == FILTER_SPIN_BLUR ? 0.01f : 0.10f) && centre_ok, "Blur Gallery row blurs away from its focus", line);
		xfree(a); xfree(b);
	}

	/* ---- M4.4 Lighting Effects ---- */
	fresh(&s, "m45_light");
	{
		float *a, *b; Stat sa, sb;
		read_layer(&s, &a); stat_of(a, PW, PH, &sa);
		bool r = run_filter(&s, FILTER_LIGHTING_EFFECTS);
		read_layer(&s, &b); stat_of(b, PW, PH, &sb);
		float ch = changed_fraction(a, b, PW * PH);
		/* the default spot (PhotoCraft Light::default) aims at (0.5, 0.55) of the frame: that pixel
		 * must brighten */
		size_t li = ((size_t)66 * PW + 80) * 4;
		float la = 0.299f * a[li] + 0.587f * a[li + 1] + 0.114f * a[li + 2];
		float lb = 0.299f * b[li] + 0.587f * b[li + 1] + 0.114f * b[li + 2];
		snprintf(line, sizeof line, "changed %.1f%%, luma at the light %.3f -> %.3f, mean %.3f -> %.3f",
			ch * 100.0f, la, lb, sa.mean, sb.mean);
		ok(r && ch > 0.20f && lb > la + 0.03f, "Lighting Effects lights the layer", line);
		xfree(a); xfree(b);
	}

	/* ---- M5 Content-Aware Fill ---- */
	fresh(&s, "m45_caf");
	{
		float *a; read_layer(&s, &a);
		Rect sel = sel_rect(s.doc, rect_make(60, 40, 80, 60), SEL_NEW);
		float before_red = 0;
		for (int y = 40; y < 60; y++) for (int x = 60; x < 80; x++) before_red += a[((size_t)y * PW + x) * 4];
		before_red /= 400.0f;
		int n = m5_content_aware_fill(&s);
		float *b; read_layer(&s, &b);
		float after_red = 0, after_green = 0;
		for (int y = 40; y < 60; y++) for (int x = 60; x < 80; x++) {
			after_red += b[((size_t)y * PW + x) * 4];
			after_green += b[((size_t)y * PW + x) * 4 + 1];
		}
		after_red /= 400.0f; after_green /= 400.0f;
		snprintf(line, sizeof line, "selection %dx%d, %d px rebuilt, red %.2f -> %.2f, green %.2f -> %.2f",
			rect_w(sel), rect_h(sel), n, before_red, after_red, 0.06f, after_green);
		ok(n > 0 && before_red - after_red > 0.30f && after_green > 0.30f,
			"Content-Aware Fill removes the selected square", line);
		xfree(a); xfree(b);
		/* Repeat on the same document: it must still fill, not fall over. */
		int n2 = m5_content_aware_fill(&s);
		snprintf(line, sizeof line, "second pass rebuilt %d px on the same selection", n2);
		ok(n2 > 0, "Content-Aware Fill repeats on the same document", line);
		sel_none(s.doc);
		int n3 = m5_content_aware_fill(&s);
		snprintf(line, sizeof line, "no selection -> %d px, status: %s", n3, s.status);
		ok(n3 == 0 && strstr(s.status, "selection"), "Content-Aware Fill asks for a selection", line);
	}

	/* Content-Aware Fill copies texture: on vertical stripes the filled square carries stripes
	 * (a membrane would leave it flat) and none of the removed red. */
	fresh(&s, "m45_caf_texture");
	{
		Layer *l = doc_layer_mut(s.doc, s.doc->active);
		float *buf = xmalloc(PW * PH * 4 * sizeof(float));
		for (int y = 0; y < PH; y++)
			for (int x = 0; x < PW; x++) {
				size_t i = ((size_t)y * PW + x) * 4;
				float v = (x / 3) % 2 ? 0.8f : 0.2f;
				bool blob = (x - 80) * (x - 80) + (y - 60) * (y - 60) < 100;
				buf[i] = blob ? 0.9f : v; buf[i + 1] = blob ? 0.05f : v; buf[i + 2] = blob ? 0.05f : v; buf[i + 3] = 1.0f;
			}
		surface_write_rgba_region(&l->pixels, rect_make(0, 0, PW, PH), buf);
		session_invalidate_layer(&s, l);
		sel_rect(s.doc, rect_make(68, 48, 92, 72), SEL_NEW);
		double t0 = now_ms();
		int n = m5_content_aware_fill(&s);
		double ms = now_ms() - t0;
		float *b; read_layer(&s, &b);
		double edge = 0, edge_ref = 0, red = 0;
		for (int y = 48; y < 72; y++)
			for (int x = 68; x < 91; x++) {
				size_t i = ((size_t)y * PW + x) * 4;
				edge += fabsf(b[i + 4 + 1] - b[i + 1]);
				edge_ref += fabsf(buf[i + 4 + 1 - (size_t)40 * 4] - buf[i + 1 - (size_t)40 * 4]);
				red += b[i] - b[i + 1];
			}
		snprintf(line, sizeof line, "%d px in %.0f ms, stripe edges %.1f (surroundings %.1f), red excess %.2f",
			n, ms, edge, edge_ref, red / (24.0 * 24.0));
		ok(n > 0 && edge > 0.6 * edge_ref && red / (24.0 * 24.0) < 0.02, "Content-Aware Fill copies the surrounding texture", line);
		xfree(buf); xfree(b);
	}

	/* Every row must really have a dialog and the full-buffer rule, or the menu is a stub. */
	{
		int dialogs = 0, fulls = 0;
		for (int g = 0; g < 5; g++) { dialogs += filter_ex_has_dialog(kinds[g]); fulls += filter_ex_needs_full(kinds[g]); }
		FilterKind all[6] = { FILTER_OIL_PAINT, FILTER_DIFFUSE, FILTER_EXTRUDE, FILTER_TILES, FILTER_TRACE_CONTOUR, FILTER_LIGHTING_EFFECTS };
		for (int i = 0; i < 6; i++) { dialogs += filter_ex_has_dialog(all[i]); fulls += filter_ex_needs_full(all[i]); }
		snprintf(line, sizeof line, "%d/11 open a dialog, %d/11 take the full buffer", dialogs, fulls);
		ok(dialogs == 11 && fulls == 11, "all eleven filters are dialog filters", line);
	}

	printf("\n%s (%d failure%s)\n", g_fail ? "M4/M5 EVIDENCE FAILED" : "M4/M5 EVIDENCE OK", g_fail, g_fail == 1 ? "" : "s");
	return g_fail ? 1 : 0;
}
