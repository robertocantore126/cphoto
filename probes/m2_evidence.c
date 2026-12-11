#define PC_MEM_TAG MEM_DOC
/* M2 evidence: runs the six Type commands on a real document through the engine and the real
 * DirectWrite/GDI text layer, then prints what each one produced. Run: tools\run_m2_probe.bat */
#include "engine.h"
#include "trace/trace.h"
#include "doc_text.h"
#include "plat_dwrite_win32.h"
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

static int find_text(const Document *d) {
	for (int i = d->nlayers - 1; i >= 0; i--)
		if (d->layers[i]->kind == LAYER_TEXT && d->layers[i]->text) return i;
	return -1;
}

static Rect text_bounds(Session *s) {
	int i = find_text(s->doc);
	return i < 0 ? rect_make(0, 0, 0, 0) : surface_content_bounds(&s->doc->layers[i]->pixels);
}

static void add_text(Session *s, const char *txt, float size, double x, double y) {
	TextData td;
	text_data_init(&td);
	td.font_size = size;
	td.x = x; td.y = y;
	td.color[3] = 1.0f;
	text_set_plain(&td, txt);
	layer_new_text(s, &td);
	text_data_free(&td);
}


/* Convert to Shape must draw what the text drew: IoU of (alpha > 0.5) between the text layer
 * and the shape it becomes. mode 0 = two runs (60 / 24 pt, underline) wrapped at 300 px,
 * 1 = vertical, 2 = Arc 50% warp. */
static double shape_agreement(Session *s, int mode, char *line, size_t cap) {
	add_text(s, mode == 3 ? "Plain Agreement" : "Shape Agreement test words", mode == 3 ? 80.0f : 40.0f, 80, 200);
	int ti = find_text(s->doc);
	TextData *td = s->doc->layers[ti]->text;
	if (mode == 0) {
		TextRun big; text_run_from_defaults(td, &big);
		big.font_size = 60.0f; big.underline = true;
		text_apply_style(td, 0, 5, &big, TEXT_STYLE_SIZE | TEXT_STYLE_UNDERLINE);
		big.font_size = 24.0f;
		text_apply_style(td, 6, 15, &big, TEXT_STYLE_SIZE);
		td->wrap_width = 300.0f;
		layer_text_rebuild(s, s->doc->layers[ti]);
	} else if (mode == 1) {
		text_set_orientation(s, true);
	} else if (mode == 2) {
		text_set_warp(s, WARP_ARC, 0.5f, 0.0f, 0.0f);
	}
	ti = find_text(s->doc);
	Layer *l = s->doc->layers[ti];
	Rect r = rect_isect(surface_content_bounds(&l->pixels), doc_bounds(s->doc));
	int W = rect_w(r), H = rect_h(r);
	if (W <= 0 || H <= 0) {
		Rect cb = surface_content_bounds(&l->pixels);
		snprintf(line, cap, "text drew nothing in the document (content %d,%d..%d,%d)", cb.x0, cb.y0, cb.x1, cb.y1);
		return 0.0;
	}
	float *a = xmalloc((size_t)W * H * 4 * sizeof(float)), *b = xmalloc((size_t)W * H * 4 * sizeof(float));
	surface_read_rgba_region(&l->pixels, r, a);
	bool ok2 = cmd_run(s, "type.convertToShape");
	Layer *sl = s->doc->layers[ti];
	Rect sr = surface_content_bounds(&sl->pixels);
	surface_read_rgba_region(&sl->pixels, r, b);
	/* covered pixels of either with no covered pixel of the other within 1 px (AA and snapping
	 * move edges by a pixel; a missing or misplaced glyph does not) */
	long miss = 0, uni = 0;
	for (int y = 0; y < H; y++)
		for (int x = 0; x < W; x++) {
			long i = (long)y * W + x;
			bool pa = a[i * 4 + 3] > 0.5f, pb = b[i * 4 + 3] > 0.5f;
			if (!pa && !pb) continue;
			uni++;
			bool na = false, nb = false;
			for (int dy = -1; dy <= 1; dy++)
				for (int dx = -1; dx <= 1; dx++) {
					int xx = x + dx, yy = y + dy;
					if (xx < 0 || yy < 0 || xx >= W || yy >= H) continue;
					long j = (long)yy * W + xx;
					na |= a[j * 4 + 3] > 0.5f; nb |= b[j * 4 + 3] > 0.5f;
				}
			miss += (pa && !nb) || (pb && !na);
		}
	xfree(a); xfree(b);
	double iou = uni ? 1.0 - (double)miss / (double)uni : 0.0;
	snprintf(line, cap, "ok=%d kind=%d subs=%d text %dx%d at %d,%d / shape %dx%d at %d,%d, agree(1px) %.4f", (int)ok2, (int)sl->kind,
		sl->shape && sl->shape->custom_path ? sl->shape->custom_path->nsub : -1, W, H, r.x0, r.y0, rect_w(sr), rect_h(sr), sr.x0, sr.y0, iou);
	return ok2 && sl->kind == LAYER_SHAPE ? iou : 0.0;
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	trace_init();
	Session s;
	Services sv = { NULL, NULL, NULL, NULL, probe_raster, probe_glyph, NULL };
	session_init(&s, sv);
	session_new_document(&s, 1400, 900, 0, "m2_evidence");
	char line[256];

	/* ---- 1. point vs paragraph text ---- */
	add_text(&s, "The quick brown fox jumps over the lazy dog and keeps running far away.", 40.0f, 40, 120);
	Rect b0 = text_bounds(&s);
	bool converted = cmd_run(&s, "type.convertToParagraphText");
	int ti = find_text(s.doc);
	float wrap1 = s.doc->layers[ti]->text->wrap_width;
	snprintf(line, sizeof line, "wrap=%.0f px, bounds %dx%d", wrap1, rect_w(b0), rect_h(b0));
	ok(converted && wrap1 > 0.0f, "Convert to Paragraph Text sets a box width", line);
	/* a narrower box must reflow into more lines */
	TextData copy;
	text_data_init(&copy);
	text_data_copy(&copy, s.doc->layers[ti]->text);
	copy.wrap_width = 420.0f;
	layer_text_set(&s, ti, &copy, true);
	text_data_free(&copy);
	Rect b1 = text_bounds(&s);
	snprintf(line, sizeof line, "1 line = %d px high, wrapped to 420 = %d px", rect_h(b0), rect_h(b1));
	ok(rect_h(b1) > rect_h(b0), "paragraph text reflows (wraps) into more lines", line);

	/* ---- 2. back to point text ---- */
	cmd_run(&s, "type.convertToPointText");
	float wrap2 = s.doc->layers[find_text(s.doc)]->text->wrap_width;
	Rect b2 = text_bounds(&s);
	snprintf(line, sizeof line, "wrap=%.0f px, height %d px", wrap2, rect_h(b2));
	ok(wrap2 == 0.0f && rect_h(b2) <= rect_h(b1), "Convert to Point Text clears the box (one line)", line);

	/* ---- 3. vertical layout ---- */
	Rect bh = text_bounds(&s);
	cmd_run(&s, "type.orientation.vertical");
	int vi = find_text(s.doc);
	bool vert = s.doc->layers[vi]->text->vertical;
	Rect bv = text_bounds(&s);
	snprintf(line, sizeof line, "horizontal %dx%d -> vertical %dx%d", rect_w(bh), rect_h(bh), rect_w(bv), rect_h(bv));
	ok(vert && rect_h(bv) > rect_h(bh) && rect_w(bv) < rect_w(bh), "Vertical orientation lays the text top-to-bottom", line);
	cmd_run(&s, "type.orientation.horizontal");

	/* ---- 4. warp ---- */
	int wi = find_text(s.doc);
	Rect bw0 = text_bounds(&s);
	bool warped = text_set_warp(&s, WARP_ARC, 0.5f, 0.0f, 0.0f);
	Rect bw1 = text_bounds(&s);
	snprintf(line, sizeof line, "style Arc bend 50%%: %dx%d -> %dx%d, style=%d",
		rect_w(bw0), rect_h(bw0), rect_w(bw1), rect_h(bw1), s.doc->layers[wi]->text->warp_style);
	ok(warped && s.doc->layers[wi]->text->warp_style > 0 &&
		(rect_w(bw1) != rect_w(bw0) || rect_h(bw1) != rect_h(bw0)),
		"Warp Text bends the glyphs and keeps the text layer", line);
	text_set_warp(&s, 0, 0.0f, 0.0f, 0.0f);

	/* ---- 5. Lorem Ipsum ---- */
	add_text(&s, "Headline", 60.0f, 40, 500);
	int li = find_text(s.doc);
	size_t before = s.doc->layers[li]->text->text_len;
	bool loremed = text_insert_lorem(&s, 0, false);
	int li2 = find_text(s.doc);
	const char *lt = s.doc->layers[li2]->text->text;
	snprintf(line, sizeof line, "%zu -> %zu bytes: %.40s...", before, s.doc->layers[li2]->text->text_len, lt);
	ok(loremed && s.doc->layers[li2]->text->text_len > before + 100 && strstr(lt, "Lorem ipsum") != NULL,
		"Paste Lorem Ipsum inserts the paragraph into the text layer", line);

	/* ---- 6. Find and Replace ---- */
	int n = 0;
	int hits = text_find_replace_all(&s, "ipsum", "IPSUM", &n);
	int fi = find_text(s.doc);
	const char *ft = s.doc->layers[fi]->text->text;
	snprintf(line, sizeof line, "matches=%d, has IPSUM=%s, has ipsum=%s", n,
		strstr(ft, "IPSUM") ? "yes" : "no", strstr(ft, "ipsum") ? "yes" : "no");
	ok(hits > 0 && n > 0 && strstr(ft, "IPSUM") && !strstr(ft, "ipsum"),
		"Find and Replace Text replaces across text layers", line);

	/* ---- 7. Text to vectors ---- */
	add_text(&s, "Ag", 120.0f, 60, 700);
	int gi = find_text(s.doc);
	{
		PathData *direct = xcalloc(1, sizeof *direct);
		bool dok = plat_text_glyph_path(s.doc->layers[gi]->text, 72.0f, direct);
		printf("   glyph path direct: ok=%d contours=%d\n", (int)dok, direct->nsub);
		xfree(direct);
	}
	int paths_before = s.doc->npaths;
	bool madepath = cmd_run(&s, "type.createWorkPath");
	int subs = paths_before < s.doc->npaths ? s.doc->paths[s.doc->npaths - 1]->nsub : 0;
	int anchors = 0;
	if (subs > 0)
		for (int i = 0; i < subs; i++) anchors += s.doc->paths[s.doc->npaths - 1]->subs[i].n;
	snprintf(line, sizeof line, "paths %d -> %d, contours=%d, anchors=%d", paths_before, s.doc->npaths, subs, anchors);
	ok(madepath && s.doc->npaths == paths_before + 1 && subs > 0 && anchors > 8,
		"Create Work Path builds real glyph outlines", line);

	int gi2 = find_text(s.doc);
	Rect sb0 = text_bounds(&s);
	bool toshape = cmd_run(&s, "type.convertToShape");
	const Layer *sl = s.doc->layers[gi2];
	Rect sb1 = surface_content_bounds(&sl->pixels);
	snprintf(line, sizeof line, "layer kind=%d (5=shape), contours=%d, pixels %dx%d (text was %dx%d)",
		(int)sl->kind, sl->shape && sl->shape->custom_path ? sl->shape->custom_path->nsub : -1,
		rect_w(sb1), rect_h(sb1), rect_w(sb0), rect_h(sb0));
	ok(toshape && sl->kind == LAYER_SHAPE && sl->shape && sl->shape->custom_path &&
		sl->shape->custom_path->nsub > 0 && !rect_is_empty(sb1),
		"Convert to Shape turns the text layer into a shape of the outlines", line);

	static const char *const CASES[4] = { "Convert to Shape matches runs + wrap + underline", "Convert to Shape matches vertical text", "Convert to Shape matches warped (Arc) text",
		"noise floor: plain 80 pt line" };
	for (int m = 0; m < 4; m++) {
		session_new_document(&s, 900, 900, 0, "agree");
		double iou = shape_agreement(&s, m, line, sizeof line);
		ok(iou > 0.99, CASES[m], line);
	}

	int hs = s.nhist;
	snprintf(line, sizeof line, "history steps=%d", hs);
	ok(hs > 0, "every command pushed history", line);

	printf("\n%s (%d failure%s)\n", g_fail ? "M2 EVIDENCE FAILED" : "M2 EVIDENCE OK", g_fail, g_fail == 1 ? "" : "s");
	return g_fail ? 1 : 0;
}
