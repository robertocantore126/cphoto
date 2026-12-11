/* M3 evidence: every M3 menu row on a real document, with the result printed.
 * Run: tools\run_m3_probe.bat */
#define PC_MEM_TAG MEM_DOC
#include "engine.h"
#include "io.h"
#include "plat_dwrite_win32.h"
#include "plat.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static int g_fail;
static void ok(bool cond, const char *what, const char *detail) {
	printf("%s  %-56s %s\n", cond ? "PASS" : "FAIL", what, detail ? detail : "");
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

static Rect path_rect(float x0, float y0, float x1, float y1) { return rect_make((int)x0, (int)y0, (int)x1, (int)y1); }

/* A four-point closed rectangle as a custom path. */
static PathData *rect_path(float x0, float y0, float x1, float y1) {
	PathData *pd = xcalloc(1, sizeof *pd);
	pd->refs = 1;
	pd->nsub = 1;
	pd->subs[0].n = 4;
	pd->subs[0].closed = true;
	float xs[4] = { x0, x1, x1, x0 }, ys[4] = { y0, y0, y1, y1 };
	for (int i = 0; i < 4; i++) {
		pd->subs[0].pts[i].ax = xs[i];
		pd->subs[0].pts[i].ay = ys[i];
	}
	return pd;
}

static void add_shape(Session *s, float x0, float y0, float x1, float y1, const float rgb[3]) {
	ShapeData sd;
	memset(&sd, 0, sizeof sd);
	sd.kind = SHAPE_CUSTOM;
	sd.fill_kind = 1;
	sd.fill_rgb[0] = rgb[0]; sd.fill_rgb[1] = rgb[1]; sd.fill_rgb[2] = rgb[2]; sd.fill_rgb[3] = 1.0f;
	sd.stroke_kind = 0;
	sd.custom_path = rect_path(x0, y0, x1, y1);
	layer_new_shape(s, &sd, NULL);
	path_release(sd.custom_path);
}

static int count_kind(const Document *d, LayerKind k) {
	int n = 0;
	for (int i = 0; i < d->nlayers; i++) if (d->layers[i]->kind == k) n++;
	return n;
}

/* alpha ramp 0..1 left to right, colour c, over a 64x64 tile of the active layer */
static void paint_ramp(Session *s, float r, float g, float b) {
	Layer *l = doc_layer_mut(s->doc, s->doc->active);
	float *buf = xmalloc(64 * 64 * 4 * sizeof(float));
	for (int y = 0; y < 64; y++)
		for (int x = 0; x < 64; x++) {
			size_t i = ((size_t)y * 64 + x) * 4;
			/* left half: a black fringe with partial alpha; right half: opaque red */
			float a = x < 20 ? 0.2f + 0.03f * (float)x : 1.0f;
			bool fringe = a < 1.0f;
			buf[i] = fringe ? 0.0f : r; buf[i + 1] = fringe ? 0.0f : g; buf[i + 2] = fringe ? 0.0f : b;
			buf[i + 3] = a;
		}
	surface_write_rgba_region(&l->pixels, rect_make(0, 0, 64, 64), buf);
	xfree(buf);
}

static void read_px(const Surface *sf, int x, int y, float out[4]) {
	surface_read_rgba_region(sf, rect_make(x, y, x + 1, y + 1), out);
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	trace_init();
	io_init();
	
	Session s;
	session_init(&s, services());
	session_new_document(&s, 800, 600, 0, "m3_evidence");
	char err[256];
	wchar_t dir[520];
	plat_temp_dir(L"m3probe", dir, 520);
	char line[256];

	/* ---- 1. Duplicate: the copy is written for a second window; this document stays ---- */
	uint64_t before = s.doc->id;
	layer_new_fill(&s, FILL_SOLID, (const float[4]){ 0.2f, 0.4f, 0.9f, 1.0f }, NULL, 0, 1.0f, 0.0f);
	int layers_before = s.doc->nlayers;
	wchar_t dpath[520];
	bool dup = m3_duplicate_doc_write(&s, false, dpath, 520);
	Document *dd = dup ? io_open(dpath, err, sizeof err) : NULL;
	snprintf(line, sizeof line, "this doc %llu kept (%d layers), copy has %d layers, name \"%s\"",
		(unsigned long long)s.doc->id, s.doc->nlayers, dd ? dd->nlayers : -1, dd ? dd->name : "");
	ok(dup && dd && s.doc->id == before && s.doc->nlayers == layers_before && dd->nlayers == layers_before &&
		strstr(dd->name, "copy"), "Image > Duplicate writes a copy, this document stays", line);
	if (dd) doc_free(dd);
	bool dup2 = m3_duplicate_doc_write(&s, true, dpath, 520);
	dd = dup2 ? io_open(dpath, err, sizeof err) : NULL;
	float mp[4] = { 0 };
	if (dd) surface_read_rgba_region(&dd->layers[0]->pixels, rect_make(400, 300, 401, 301), mp);
	snprintf(line, sizeof line, "layers %d, merged pixel %.2f %.2f %.2f a %.2f", dd ? dd->nlayers : -1, mp[0], mp[1], mp[2], mp[3]);
	ok(dd && dd->nlayers == 1 && mp[3] > 0.99f && fabsf(mp[2] - 0.9f) < 0.01f,
		"Duplicate with merged layers holds the picture", line);
	if (dd) doc_free(dd);

	/* fresh document for the rest */
	session_new_document(&s, 800, 600, 0, "m3_main");
	session_new_document(&s, 800, 600, 0, "m3_main");

	/* ---- 2. Place embedded and linked ---- */
	wchar_t src[520];
	{
		Session t;
		session_init(&t, services());
		session_new_document(&t, 160, 100, 0, "place_src");
		float red[4] = { 1, 0, 0, 1 };
		layer_new_fill(&t, FILL_SOLID, red, NULL, 0, 1, 0);
		_snwprintf(src, 520, L"%s\\place.pcc", dir);
		io_save(t.doc, src, 90, err, sizeof err);
		session_close_document(&t);
	}
	bool placed = m3_place(&s, src, false);
	int si = s.doc->active;
	const Layer *sl = s.doc ? s.doc->layers[si] : NULL;
	int qw = sl && sl->smart ? (int)(sl->smart->quad[1][0] - sl->smart->quad[0][0]) : -1;
	snprintf(line, sizeof line, "layer kind=%d (6=smart), source %dx%d, placed %dpx wide",
		sl ? (int)sl->kind : -1, sl && sl->smart ? sl->smart->src_w : -1,
		sl && sl->smart ? sl->smart->src_h : -1, qw);
	ok(placed && sl && sl->kind == LAYER_SMART && sl->smart && sl->smart->src_w == 160 && qw == 160,
		"File > Place Embedded puts the file in as a Smart Object", line);
	bool linked = m3_place(&s, src, true);
	int lidx = s.doc->active;
	snprintf(line, sizeof line, "linked=%d", (int)m3_is_linked(s.doc->layers[lidx]));
	ok(linked && m3_is_linked(s.doc->layers[lidx]), "File > Place Linked keeps the file path", line);
	/* the linked file changes: the layer follows it on the next poll */
	{
		Session t;
		session_init(&t, services());
		session_new_document(&t, 90, 60, 1, "changed");
		io_save(t.doc, src, 90, err, sizeof err);
		session_close_document(&t);
	}
	int refreshed = m3_refresh_linked(&s);
	const Layer *ll = s.doc->layers[s.doc->active];
	snprintf(line, sizeof line, "refreshed=%d, source now %dx%d", refreshed,
		ll->smart ? ll->smart->src_w : -1, ll->smart ? ll->smart->src_h : -1);
	ok(refreshed == 1 && ll->smart && ll->smart->src_w == 90, "a changed linked file is re-read", line);
	int again = m3_refresh_linked(&s);
	ok(again == 0, "an unchanged linked file is not re-read", "");
	int embedded = m3_embed_linked(&s, true);
	ok(embedded == 1 && !m3_is_linked(s.doc->layers[s.doc->active]), "Embed all linked drops the link", "");

	/* ---- 3b. Stack modes on a Smart Object that holds two layers ---- */
	{
		Session t;
		session_init(&t, services());
		session_new_document(&t, 128, 128, 0, "stack_src");
		cmd_run(&t, "layer.new");
		{
			Layer *pl = doc_layer_mut(t.doc, t.doc->active);
			float *buf = xmalloc(128 * 128 * 4 * sizeof(float));
			for (int i = 0; i < 128 * 128; i++) { buf[i*4] = 1.0f; buf[i*4+1] = 0; buf[i*4+2] = 0; buf[i*4+3] = 1.0f; }
			surface_write_rgba_region(&pl->pixels, rect_make(0, 0, 128, 128), buf);
			xfree(buf);
		}
		wchar_t sp[520];
		_snwprintf(sp, 520, L"%s\stack.pcc", dir);
		io_save(t.doc, sp, 90, err, sizeof err);
		session_close_document(&t);
		m3_place(&s, sp, false);
		int si2 = s.doc->active;
		float px[4] = { 0, 0, 0, 0 };
		read_px(&s.doc->layers[si2]->smart->source, 64, 64, px);
		bool mean = m3_stack_mode(&s, 4);
		float m[4] = { 0, 0, 0, 0 };
		read_px(&s.doc->layers[si2]->smart->source, 64, 64, m);
		snprintf(line, sizeof line, "before %.2f,%.2f,%.2f -> mean %.2f,%.2f,%.2f", px[0], px[1], px[2], m[0], m[1], m[2]);
		ok(mean && px[0] > 0.9f && px[1] < 0.1f && m[0] > 0.9f && m[1] > 0.4f && m[1] < 0.6f,
			"Stack Mode Mean averages the layers inside the Smart Object", line);
		bool none = m3_stack_mode(&s, 0);
		float n2[4] = { 0, 0, 0, 0 };
		read_px(&s.doc->layers[si2]->smart->source, 64, 64, n2);
		snprintf(line, sizeof line, "None -> %.2f,%.2f,%.2f", n2[0], n2[1], n2[2]);
		ok(none && n2[1] < 0.1f, "Stack Mode None restores the plain composite", line);
	}

	/* ---- 3. Combine Shapes ---- */
	float blue[3] = { 0, 0, 1 }, green[3] = { 0, 1, 0 };
	add_shape(&s, 100, 100, 300, 300, blue);
	int a_idx = s.doc->active;
	add_shape(&s, 200, 200, 400, 400, green);
	int b_idx = s.doc->active;
	layer_select(&s, a_idx);
	layer_select_toggle(&s, b_idx);
	int shapes_before = count_kind(s.doc, LAYER_SHAPE);
	bool united = m3_combine_shapes(&s, 0);
	int shapes_after = count_kind(s.doc, LAYER_SHAPE);
	Rect ub = rect_make(0, 0, 0, 0);
	if (shapes_after > 0) ub = surface_content_bounds(&s.doc->layers[s.doc->active]->pixels);
	snprintf(line, sizeof line, "shape layers %d -> %d, result %dx%d at (%d,%d), contours=%d",
		shapes_before, shapes_after, rect_w(ub), rect_h(ub), ub.x0, ub.y0,
		s.doc->layers[s.doc->active]->shape && s.doc->layers[s.doc->active]->shape->custom_path
			? s.doc->layers[s.doc->active]->shape->custom_path->nsub : -1);
	ok(united && shapes_after == 1 && rect_w(ub) >= 295 && rect_h(ub) >= 295,
		"Layer > Combine Shapes > Unite makes one shape of both", line);
	/* subtract and intersect, each on fresh layers, to show the geometry really differs */
	add_shape(&s, 100, 400, 300, 550, blue);
	a_idx = s.doc->active;
	add_shape(&s, 200, 400, 400, 550, green);
	b_idx = s.doc->active;
	layer_select(&s, a_idx);
	layer_select_toggle(&s, b_idx);
	bool sub = m3_combine_shapes(&s, 1);
	Rect sb = rect_isect(surface_content_bounds(&s.doc->layers[s.doc->active]->pixels), path_rect(0, 380, 800, 600));
	add_shape(&s, 500, 100, 700, 300, blue);
	a_idx = s.doc->active;
	add_shape(&s, 600, 100, 800, 300, green);
	b_idx = s.doc->active;
	layer_select(&s, a_idx);
	layer_select_toggle(&s, b_idx);
	bool inter = m3_combine_shapes(&s, 2);
	Rect ib = rect_isect(surface_content_bounds(&s.doc->layers[s.doc->active]->pixels), path_rect(480, 80, 800, 320));
	snprintf(line, sizeof line, "subtract %dx%d (x %d..%d), intersect %dx%d", rect_w(sb), rect_h(sb), sb.x0, sb.x1, rect_w(ib), rect_h(ib));
	ok(sub && inter && rect_w(sb) < 300 && rect_w(ib) < 120,
		"Subtract and Intersect give smaller, different geometry", line);

	/* ---- 4. Locks ---- */
	session_new_document(&s, 640, 480, 0, "m3_locks");
	layers_before = s.doc->nlayers;
	Locks lk = { false, true, false, false };
	bool locked = m3_lock_layers(&s, &lk);
	snprintf(line, sizeof line, "image-pixels lock=%d on active layer", (int)doc_active(s.doc)->locks.pixels);
	ok(locked && doc_active(s.doc)->locks.pixels && !doc_active(s.doc)->locks.all,
		"Layer > Lock Layers sets the lock flags", line);
	Locks un = { false, false, false, false };
	m3_lock_layers(&s, &un);
	ok(!doc_active(s.doc)->locks.pixels, "Lock Layers with nothing ticked unlocks", "");

	/* ---- 5. Defringe ---- */
	session_new_document(&s, 200, 200, 2, "m3_matte");
	cmd_run(&s, "layer.new");
	paint_ramp(&s, 1.0f, 0.0f, 0.0f); /* red, alpha ramp on the left edge */
	float edge0[4], edge1[4];
	read_px(&doc_active(s.doc)->pixels, 19, 10, edge0);
	bool fr = m3_defringe(&s, 2.0f);
	read_px(&doc_active(s.doc)->pixels, 19, 10, edge1);
	snprintf(line, sizeof line, "edge alpha %.2f, red %.2f -> %.2f", edge1[3], edge0[0], edge1[0]);
	ok(fr && edge1[0] > edge0[0] + 0.05f, "Layer > Matting > Defringe takes the fringe colour from the edge", line);

	/* ---- 6. Remove Black Matte ---- */
	session_new_document(&s, 200, 200, 2, "m3_matte2");
	cmd_run(&s, "layer.new");
	{
		Layer *l = doc_layer_mut(s.doc, s.doc->active);
		float buf[16 * 16 * 4];
		for (int i = 0; i < 16 * 16; i++) {
			buf[i * 4] = buf[i * 4 + 1] = buf[i * 4 + 2] = 0.5f; /* 50 % white over black */
			buf[i * 4 + 3] = 0.5f;
		}
		surface_write_rgba_region(&l->pixels, rect_make(0, 0, 16, 16), buf);
	}
	float m0[4], m1[4];
	read_px(&doc_active(s.doc)->pixels, 8, 8, m0);
	bool rm = m3_remove_matte(&s, true);
	read_px(&doc_active(s.doc)->pixels, 8, 8, m1);
	snprintf(line, sizeof line, "rgb %.2f -> %.2f at alpha %.2f", m0[0], m1[0], m1[3]);
	ok(rm && m1[0] > m0[0] + 0.2f, "Remove Black Matte divides the matte out", line);

	/* ---- 7. Export As and Export Layers to Files ---- */
	session_new_document(&s, 120, 90, 2, "m3_export");
	cmd_run(&s, "layer.new");
	paint_ramp(&s, 0.0f, 0.0f, 1.0f);
	wchar_t out[520];
	_snwprintf(out, 520, L"%s\\layer.png", dir);
	bool ex = m3_export_layer_as(&s, out);
	FILE *f = _wfopen(out, L"rb");
	uint8_t sig[8] = { 0 };
	size_t got = f ? fread(sig, 1, 8, f) : 0;
	if (f) fclose(f);
	snprintf(line, sizeof line, "png exists=%d, %zu-byte signature, magic %02x%02x", (int)plat_file_exists(out), got, sig[0], sig[1]);
	ok(ex && plat_file_exists(out) && got == 8 && sig[0] == 0x89 && sig[1] == 'P',
		"Layer > Export As writes a real PNG", line);
	session_new_document(&s, 100, 80, 0, "m3_export2");
	float red2[4] = { 1, 0.2f, 0.2f, 1 };
	layer_new_fill(&s, FILL_SOLID, red2, NULL, 0, 1, 0);
	int wrote = m3_export_layers_to_dir(&s, dir, false, 90, false);
	wchar_t one[520], two[520];
	_snwprintf(one, 520, L"%s\\Background.png", dir);
	_snwprintf(two, 520, L"%s\\%s.png", dir, s.doc->layers[1]->name);
	ok(wrote >= 2 && plat_file_exists(one), "each layer goes to its own file", "");

	printf("\n%s (%d failure%s)\n", g_fail ? "M3 EVIDENCE FAILED" : "M3 EVIDENCE OK", g_fail, g_fail == 1 ? "" : "s");
	return g_fail ? 1 : 0;
}
