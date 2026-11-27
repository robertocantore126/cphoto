/* Gate: Rich text model, DirectWrite rendering/hit-testing, .pcc v15 round-trip, and live transform. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "doc_text.h"
#include "io.h"
#include "plat.h"
#include "plat_dwrite_win32.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail;

static void check(bool ok, const char *what) {
	printf("  %-62s %s\n", what, ok ? "ok" : "FAIL");
	if (!ok) g_fail++;
}

static bool test_rasterize(void *app, const TextData *td, float doc_dpi, uint8_t **out_rgba, int *out_w, int *out_h, int *out_x, int *out_y) {
	(void)app;
	return plat_text_rasterize(td, doc_dpi, out_rgba, out_w, out_h, out_x, out_y);
}

int main(void) {
	trace_init();
	_putenv("CPHOTO_TYPE_TOOL=1");
	/* CPHOTO_TRANSFORM and CPHOTO_TYPE_TOOL always on */
	printf("test_text: rich text model, DirectWrite, .pcc v15, live transform\n");

	/* 1. Rich text model (> 1024 bytes, runs, paragraphs) */
	TextData td;
	text_data_init(&td);
	char big[2200];
	memset(big, 'a', sizeof big - 1);
	big[sizeof big - 1] = 0;
	text_set_plain(&td, big);
	check(td.text_len == 2199, "text model stores > 1024 bytes without truncation");

	text_set_plain(&td, "Hello World\nSecond line");
	TextRun st;
	text_run_from_defaults(&td, &st);
	st.bold = true; st.underline = true; st.color[0] = 1.0f; st.color[1] = 0.0f; st.color[2] = 0.0f; st.color[3] = 1.0f;
	text_apply_style(&td, 6, 11, &st, TEXT_STYLE_BOLD | TEXT_STYLE_UNDERLINE | TEXT_STYLE_COLOR);
	check(td.nruns == 3, "applying style to middle splits into 3 runs");
	check(td.nparas == 2, "two paragraphs synced across newline");

	TextPara pa = td.paras[1];
	pa.bullet_level = 1; pa.space_after = 12.0f;
	text_apply_para(&td, td.paras[1].start, td.paras[1].end, &pa, TEXT_PARA_BULLET | TEXT_PARA_SPACE_AFTER);
	check(td.paras[1].bullet_level == 1 && fabsf(td.paras[1].space_after - 12.0f) < 1e-4f, "paragraph bullet and gap applied");

	/* 2. DirectWrite fonts, rasterize, fallback, hit-test */
	const char **fonts = NULL; int nfonts = 0;
	check(plat_text_fonts(&fonts, &nfonts) && nfonts > 5, "DirectWrite enumerates installed system fonts");

	snprintf(td.font_family, sizeof td.font_family, "NoSuchFontXYZ123");
	td.x = 50; td.y = 50; td.wrap_width = 300.0f;
	uint8_t *rgba = NULL; int rw = 0, rh = 0, rx = 0, ry = 0;
	check(plat_text_rasterize(&td, 72.0f, &rgba, &rw, &rh, &rx, &ry) && rgba && rw > 10 && rh > 10,
		"DirectWrite rasterizes styled text with missing-font fallback");
	xfree(rgba);

	float cx = 0, cy = 0, ch = 0;
	check(plat_text_cursor_rect(&td, 72.0f, 6, &cx, &cy, &ch) && ch > 5.0f, "cursor rect computed at byte offset");
	size_t hit = 0;
	check(plat_text_hit_test(&td, 72.0f, cx + 1.0f, cy + ch * 0.5f, &hit) && hit == 6,
		"hit-test maps cursor coordinates back to byte offset");
	PlatTextRect srects[8]; int nsr = 0;
	check(plat_text_sel_rects(&td, 72.0f, 0, 5, srects, 8, &nsr) && nsr >= 1 && srects[0].w > 5.0f,
		"selection rects computed for range");

	/* 3. .pcc v15 save & load round-trip + live transform */
	Session s;
	Services sv = { NULL, NULL, NULL, NULL, test_rasterize, NULL };
	session_init(&s, sv);
	session_new_document(&s, 800, 600, 0, "test_text");
	check(layer_new_text(&s, &td), "layer_new_text creates LAYER_TEXT");
	int tidx = s.doc->active;
	Rect b0 = surface_content_bounds(&s.doc->layers[tidx]->pixels);
	check(!rect_is_empty(b0), "text layer has non-empty rasterized pixels");

	double sr[4] = { b0.x0, b0.y0, b0.x1, b0.y1 };
	double q[4][2] = { { b0.x0, b0.y0 }, { b0.x0 + rect_w(b0) * 2.0, b0.y0 + 30.0 },
		{ b0.x0 + rect_w(b0) * 2.0 - 20.0, b0.y0 + rect_h(b0) * 1.5 + 30.0 },
		{ b0.x0 - 20.0, b0.y0 + rect_h(b0) * 1.5 } };
	check(engine_transform_apply_quad(&s, sr, q, INTERP_BILINEAR, "Transform Text"),
		"Ctrl+T scale+rotate+skew succeeds on LAYER_TEXT");
	check(s.doc->layers[tidx]->kind == LAYER_TEXT, "layer remains editable LAYER_TEXT after transform");
	Rect b1 = surface_content_bounds(&s.doc->layers[tidx]->pixels);
	check(rect_w(b1) > rect_w(b0) * 1.5, "transformed text re-rasterizes at larger size");

	const wchar_t *tmp = L"obj\\tests\\cphoto_test_text_v15.pcc";
	char err[128] = "";
	check(io_save(s.doc, tmp, 90, err, sizeof err), "save .pcc v15");

	Document *loaded = io_open(tmp, err, sizeof err);
	check(loaded != NULL, "load .pcc v15");
	_wunlink(tmp);
	if (loaded) {
		const Layer *ll = loaded->layers[loaded->nlayers - 1];
		check(ll->kind == LAYER_TEXT && ll->text != NULL, "loaded layer is LAYER_TEXT");
		check(ll->text && strcmp(ll->text->text, td.text) == 0, "text content survived .pcc v15 round-trip");
		check(ll->text && ll->text->nruns == td.nruns && ll->text->nparas == td.nparas,
			"runs and paragraphs survived .pcc v15 round-trip");
		check(ll->text && fabsf(ll->text->wrap_width - 300.0f) < 1e-4f &&
			fabs(ll->text->mat[0] - s.doc->layers[tidx]->text->mat[0]) < 1e-6,
			"wrap_width and transform matrix survived .pcc v15 round-trip");
		doc_free(loaded); /* frees the Document too */
	}

	/* 4. Paragraph attributes stay on their own lines when Enter/Backspace add or join lines */
	TextData pt; text_data_init(&pt);
	text_set_plain(&pt, "Title\none\ntwo");
	TextPara bp = pt.paras[2]; bp.bullet_level = 1;
	text_apply_para(&pt, pt.paras[2].start, pt.paras[2].end, &bp, TEXT_PARA_BULLET);
	text_insert(&pt, 5, "\n", 1, NULL); /* Enter at the end of Title */
	check(pt.nparas == 4 && pt.paras[1].bullet_level == 0 && pt.paras[2].bullet_level == 0 && pt.paras[3].bullet_level == 1,
		"Enter above a bullet line leaves the bullet on that line");
	text_delete(&pt, 5, 6); /* Backspace the new empty line */
	check(pt.nparas == 3 && pt.paras[1].bullet_level == 0 && pt.paras[2].bullet_level == 1,
		"Backspace joining lines above keeps the bullet on its line");
	text_insert(&pt, pt.text_len, "\nthree", 6, NULL); /* Enter at the end of a bullet line */
	check(pt.nparas == 4 && pt.paras[3].bullet_level == 1, "a line split from a bullet line is a bullet too");
	text_data_free(&pt);

	/* 5. A keystroke rewrites only the tiles it changes: the rest stay shared with history */
	{
		TextData nt; text_data_init(&nt);
		char buf[64 * 40 + 1]; size_t k = 0;
		for (int i = 0; i < 40; i++) k += (size_t)sprintf(buf + k, "line %02d the quick brown fox jumps over\n", i);
		buf[k - 1] = 0;
		nt.x = 10; nt.y = 10; nt.font_size = 24;
		text_set_plain(&nt, buf);
		check(layer_new_text(&s, &nt), "40-line note layer");
		int ni = s.doc->active;
		Tile *top_before = surface_tile_get(&s.doc->layers[ni]->pixels, 0, 0);
		text_insert(&nt, nt.text_len, "x", 1, NULL);
		layer_text_set(&s, ni, &nt, true);
		Tile *top_after = surface_tile_get(&s.doc->layers[ni]->pixels, 0, 0);
		check(top_before && top_before == top_after, "typing on the last line leaves the first tile untouched");
		text_data_free(&nt);
	}

	text_data_free(&td);
	session_close_document(&s);
	printf("test_text: %s\n", g_fail ? "FAIL" : "OK");
	return g_fail ? 1 : 0;
}
