/* Gate: compact tiles (docs/ENGINE-LARGE-DOCS.md E2).
 *
 *   uniform     on a document built for it (white background, a tile-aligned solid fill, a stroke),
 *               every fully covered tile of a solid area is one shared tile: the distinct tiles of
 *               the background and of the filled layer are exactly the partial ones plus one
 *   round trip  .pcc 06 saved and reopened gives every layer's pixels and mask, and the composite,
 *               byte for byte; the uniform tiles come back shared; the file is under half the raw size
 *   damage      a file with one payload byte flipped is refused, not opened with wrong pixels
 *
 * Self-check (LEZIONI V3): the pixel comparison must fail on a layer edited after the save. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "io.h"
#include "io_tiles.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>
#include <string.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#define W 2000
#define H 1300

static int g_fail;
static Session g_s;

static void check(bool ok, const char *what) {
	printf("  %-78s %s\n", what, ok ? "ok" : "FAIL");
	if (!ok) g_fail++;
}

static int distinct_tiles(const Surface *s) {
	int n = 0;
	for (int i = 0; i < s->cap; i++) {
		if (!s->slots[i].t) continue;
		bool seen = false;
		for (int j = 0; j < i && !seen; j++) seen = s->slots[j].t == s->slots[i].t;
		if (!seen) n++;
	}
	return n;
}

/* Tiles of r's grid that r covers only in part. */
static int partial_tiles(Rect r) {
	int n = 0;
	for (int ty = tile_of(r.y0); ty <= tile_of(r.y1 - 1); ty++)
		for (int tx = tile_of(r.x0); tx <= tile_of(r.x1 - 1); tx++) {
			Rect t = rect_isect(tile_rect(tx, ty), r);
			if (rect_w(t) != TILE_SIZE || rect_h(t) != TILE_SIZE) n++;
		}
	return n;
}

static void stroke(double x0, double y0, double x1, double y1) {
	session_set_tool(&g_s, TOOL_BRUSH);
	g_s.fg[0] = 0.9f; g_s.fg[1] = 0.3f; g_s.fg[2] = 0.1f; g_s.fg[3] = 1;
	tool_down(&g_s, x0, y0, 1.0f, 0);
	for (int i = 1; i <= 24; i++) tool_move(&g_s, x0 + (x1 - x0) * i / 24.0, y0 + (y1 - y0) * i / 24.0, 1.0f, 0);
	tool_up(&g_s, x1, y1, 0);
}

static void select_rect(Rect r) {
	session_set_tool(&g_s, TOOL_RECT_MARQUEE);
	tool_down(&g_s, r.x0, r.y0, 1.0f, 0);
	tool_move(&g_s, r.x1, r.y1, 1.0f, 0);
	tool_up(&g_s, r.x1, r.y1, 0);
}

static bool same_surface(const Surface *a, const Surface *b, Rect r, bool mask) {
	size_t n = (size_t)rect_w(r) * rect_h(r) * (mask ? 1 : 4);
	float *x = xmalloc(n * sizeof(float)), *y = xmalloc(n * sizeof(float));
	if (mask) { surface_read_mask_region(a, r, x); surface_read_mask_region(b, r, y); }
	else { surface_read_rgba_region(a, r, x); surface_read_rgba_region(b, r, y); }
	bool same = memcmp(x, y, n * sizeof(float)) == 0;
	xfree(x);
	xfree(y);
	return same;
}

static bool same_doc(const Document *a, const Document *b) {
	if (a->nlayers != b->nlayers) return false;
	Rect r = doc_bounds(a);
	for (int i = 0; i < a->nlayers; i++) {
		const Layer *x = a->layers[i], *y = b->layers[i];
		if (x->has_mask != y->has_mask || x->opacity != y->opacity || x->blend != y->blend) return false;
		if (!same_surface(&x->pixels, &y->pixels, r, false)) return false;
		if (x->has_mask && !same_surface(&x->mask, &y->mask, r, true)) return false;
	}
	return true;
}

static uint8_t *snap_composite(Session *s) {
	cache_invalidate_all(&s->cache);
	while (!rect_is_empty(cache_update(&s->cache, s->doc))) {}
	size_t n = (size_t)W * H * 4;
	uint8_t *p = xmalloc(n);
	memcpy(p, s->cache.lvl[0], n);
	return p;
}

static long long file_size(const wchar_t *path) {
	FILE *f = _wfopen(path, L"rb");
	if (!f) return -1;
	_fseeki64(f, 0, SEEK_END);
	long long n = _ftelli64(f);
	fclose(f);
	return n;
}

int main(void) {
	par_init();
	io_init();
	trace_init();
	session_init(&g_s, (Services){ 0 });
	printf("test_compact: uniform tiles and the compressed .pcc 06\n");
	session_new_document(&g_s, W, H, 0, "compact");
	Rect fill = rect_make(256, 256, 1536, 1024);
	cmd_run(&g_s, "layer.new");
	select_rect(fill);
	g_s.fg[0] = 0.2f; g_s.fg[1] = 0.6f; g_s.fg[2] = 0.3f; g_s.fg[3] = 1;
	cmd_run(&g_s, "edit.fillForeground");
	cmd_run(&g_s, "select.deselect");
	cmd_run(&g_s, "layer.new"); /* dithered gradient: every tile differs, LZ4 gets real work */
	layer_set_opacity(&g_s, g_s.doc->active, 0.5f, true);
	g_s.grad.dither = true;
	session_set_tool(&g_s, TOOL_GRADIENT);
	g_s.fg[0] = 0.1f; g_s.fg[1] = 0.2f; g_s.fg[2] = 0.8f; g_s.fg[3] = 1;
	tool_down(&g_s, 0, 0, 1.0f, 0);
	tool_up(&g_s, W, H, 0);
	cmd_run(&g_s, "layer.new");
	stroke(40, 60, 1900, 1250);
	cmd_run(&g_s, "layer.mask.revealAll");
	session_set_tool(&g_s, TOOL_BRUSH);
	g_s.mask_edit = true;
	stroke(1900, 100, 100, 1200); /* paints the mask: a varied mask surface */
	g_s.mask_edit = false;

	const Document *d = g_s.doc;
	int bg = distinct_tiles(&d->layers[0]->pixels), fl = distinct_tiles(&d->layers[1]->pixels);
	printf("  background %d distinct tiles of %d, fill layer %d of %d\n", bg, d->layers[0]->pixels.count, fl, d->layers[1]->pixels.count);
	check(bg == partial_tiles(doc_bounds(d)) + 1, "the white background is its partial tiles plus one shared tile");
	check(fl == partial_tiles(fill) + 1 || fl == 1, "the tile-aligned fill is one shared tile");

	wchar_t dir[260] = L".\\obj\\tests", path[300], bad[300];
	if (plat_dir_exists(L"E:\\")) { wcscpy(dir, L"E:\\cphoto-stress"); CreateDirectoryW(dir, NULL); }
	swprintf(path, 300, L"%s\\test_compact.pcc", dir);
	swprintf(bad, 300, L"%s\\test_compact_bad.pcc", dir);
	uint8_t *before = snap_composite(&g_s);
	check(session_save_path(&g_s, path), "the document saves as .pcc 06");
	long long raw = 0;
	for (int i = 0; i < d->nlayers; i++) raw += (long long)d->layers[i]->pixels.count * (long long)surface_tile_bytes(&d->layers[i]->pixels);
	long long size = file_size(path);
	printf("  file %lld KB, raw tiles %lld KB\n", size >> 10, raw >> 10);
	check(size > 0 && size * 2 < raw, "the file is under half the raw tile bytes");

	Session r;
	session_init(&r, (Services){ 0 });
	check(session_open_path(&r, path), "and opens again");
	if (r.doc) {
		check(same_doc(g_s.doc, r.doc), "every layer's pixels and mask are identical");
		uint8_t *after = snap_composite(&r);
		check(memcmp(before, after, (size_t)W * H * 4) == 0, "the composite is identical");
		xfree(after);
		check(distinct_tiles(&r.doc->layers[0]->pixels) == bg, "the uniform background tiles come back shared");
		/* self-check: an edit after the save must be seen by the comparison */
		float red[4] = { 1, 0, 0, 1 };
		surface_fill_rect(&doc_layer_mut(r.doc, 3)->pixels, rect_make(10, 10, 20, 20), red);
		check(!same_doc(g_s.doc, r.doc), "self-check: the comparison catches an edited layer");
		session_close_document(&r);
	}

	/* damage: flip one byte in the middle of the file */
	FILE *f = _wfopen(path, L"rb"), *g = _wfopen(bad, L"wb");
	bool copied = f && g;
	for (long long i = 0; copied && i < size; i++) {
		int ch = fgetc(f);
		if (i == size / 2) ch ^= 0x5A;
		fputc(ch, g);
	}
	if (f) fclose(f);
	if (g) fclose(g);
	check(copied && !session_open_path(&r, bad), "a file with one flipped byte is refused");
	_wremove(bad);
	_wremove(path);
	xfree(before);

	/* M3 gate: streaming parallel save (>64 tiles) is byte-for-byte identical to serial save */
	wchar_t p_ser[300], p_par[300];
	swprintf(p_ser, 300, L"%s\\test_compact_ser.pcc", dir);
	swprintf(p_par, 300, L"%s\\test_compact_par.pcc", dir);
	Document *big = doc_new(2560, 2560, MODE_RGB, SAMPLE_U8, NULL, "m3"); /* 10x10 = 100 tiles > CODEC_BATCH */
	Layer *bl = doc_layer_mut(big, 0);
	for (int ty = 0; ty < 10; ty++)
		for (int tx = 0; tx < 10; tx++) {
			float c[4] = { (tx * 0.09f), (ty * 0.09f), ((tx + ty) & 1) ? 0.8f : 0.2f, 1.0f };
			surface_fill_rect(&bl->pixels, rect_make(tx * 256, ty * 256, tx * 256 + 64, ty * 256 + 64), c);
		}
	char serr[128] = "";
	pcc_set_stream_save_override(0);
	bool ok_ser = io_save(big, p_ser, 90, serr, sizeof serr);
	pcc_set_stream_save_override(1);
	bool ok_par = io_save(big, p_par, 90, serr, sizeof serr);
	pcc_set_stream_save_override(-1);
	long long sz_ser = file_size(p_ser), sz_par = file_size(p_par);
	bool eq = ok_ser && ok_par && sz_ser > 0 && sz_ser == sz_par;
	if (eq) {
		uint8_t *ba = xmalloc((size_t)sz_ser), *bb = xmalloc((size_t)sz_par);
		FILE *fa = _wfopen(p_ser, L"rb"), *fb = _wfopen(p_par, L"rb");
		eq = fa && fb && fread(ba, 1, (size_t)sz_ser, fa) == (size_t)sz_ser &&
			fread(bb, 1, (size_t)sz_par, fb) == (size_t)sz_par && memcmp(ba, bb, (size_t)sz_ser) == 0;
		if (fa) fclose(fa);
		if (fb) fclose(fb);
		xfree(ba);
		xfree(bb);
	}
	check(eq, "M3 streaming parallel .pcc save is byte-equal to serial writer (100 tiles)");
	_wremove(p_ser);
	_wremove(p_par);
	doc_free(big);

	if (g_fail) { printf("test_compact: %d failure(s)\n", g_fail); return 1; }
	printf("test_compact: OK\n");
	return 0;
}
