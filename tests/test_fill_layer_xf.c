/* Gate: fill layers in Move and Free Transform.
 *   Solid Color moves/transforms its mask only; content is uniform.
 *   Gradient Align With Layer and Pattern Link With Layer move content with the mask on commit.
 *   Align/Link off keeps fill content fixed while the mask moves.
 *   Free Transform transforms linked Gradient/Pattern content instead of being mask-only. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "io.h"
#include "ops.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static int g_fail;

static void check(bool ok, const char *what) {
	printf("  %-76s %s\n", what, ok ? "ok" : "FAIL");
	if (!ok) g_fail++;
}

static void new_doc(Session *s, const char *name) {
	session_init(s, (Services){ 0 });
	session_new_document(s, 64, 64, 2, name);
}

static void read_px(const Document *d, int x, int y, float out[4]) {
	float *buf = xmalloc(4 * sizeof(float));
	compose_region(d, rect_make(x, y, x + 1, y + 1), buf);
	memcpy(out, buf, 4 * sizeof(float));
	xfree(buf);
}

static bool near4(const float a[4], const float b[4], float tol) {
	for (int c = 0; c < 4; c++) if (fabsf(a[c] - b[c]) > tol) return false;
	return true;
}

static bool is_red(const float p[4]) { return p[0] > 0.95f && p[1] < 0.05f && p[2] < 0.05f && p[3] > 0.95f; }
static bool is_clear(const float p[4]) { return p[3] < 0.02f; }

static void mask_rect(Layer *l, int x0, int y0, int x1, int y1) {
	float zero[1] = { 0.0f }, one[1] = { 1.0f };
	l->has_mask = true;
	l->mask_enabled = true;
	surface_free(&l->mask);
	surface_init(&l->mask, pf_make(MODE_GRAYSCALE, SAMPLE_U8, false), zero);
	surface_fill_rect(&l->mask, rect_make(x0, y0, x1, y1), one);
	surface_prune(&l->mask);
}

static bool inv_identity(const Layer *l) {
	return l->fill_inv[0] == 1.0f && l->fill_inv[1] == 0.0f && l->fill_inv[2] == 0.0f &&
		l->fill_inv[3] == 0.0f && l->fill_inv[4] == 1.0f && l->fill_inv[5] == 0.0f &&
		l->fill_inv[6] == 0.0f && l->fill_inv[7] == 0.0f && l->fill_inv[8] == 1.0f;
}

static int make_gradient(Session *s, bool align) {
	float fg[4] = { 1, 0, 0, 1 }, bg[4] = { 0, 1, 0, 1 };
	memcpy(s->fg, fg, sizeof fg);
	memcpy(s->bg, bg, sizeof bg);
	FxGradient g = { 0 };
	op_gradient_init_preset(&g, 0, fg, bg);
	g.has_vec = true;
	g.x0 = 0; g.y0 = 32; g.x1 = 64; g.y1 = 32;
	g.align = align;
	g.dither = false;
	g.scale = 1.0f;
	layer_new_fill(s, FILL_GRADIENT, fg, &g, 0, 1.0f, 0.0f);
	return s->doc->active;
}

static int make_pattern(Session *s, bool link) {
	float fg[4] = { 1, 0, 0, 1 }, bg[4] = { 0, 0, 1, 1 };
	memcpy(s->fg, fg, sizeof fg);
	memcpy(s->bg, bg, sizeof bg);
	layer_new_fill(s, FILL_PATTERN, fg, NULL, 0, 1.0f, 0.0f);
	Layer *l = doc_active(s->doc);
	l->fill_pat_link = link;
	return s->doc->active;
}

static const Layer *find_fill(const Document *d) {
	for (int i = 0; i < d->nlayers; i++) if (d->layers[i]->kind == LAYER_FILL) return d->layers[i];
	return NULL;
}

static void scale_quad(const double sr[4], double s, double q[4][2]) {
	double cx = (sr[0] + sr[2]) * 0.5, cy = (sr[1] + sr[3]) * 0.5;
	q[0][0] = cx + (sr[0] - cx) * s; q[0][1] = cy + (sr[1] - cy) * s;
	q[1][0] = cx + (sr[2] - cx) * s; q[1][1] = cy + (sr[1] - cy) * s;
	q[2][0] = cx + (sr[2] - cx) * s; q[2][1] = cy + (sr[3] - cy) * s;
	q[3][0] = cx + (sr[0] - cx) * s; q[3][1] = cy + (sr[3] - cy) * s;
}

static void test_solid_move_transform(void) {
	Session s;
	new_doc(&s, "fill-solid");
	float red[4] = { 1, 0, 0, 1 }, c[4];
	layer_new_fill(&s, FILL_SOLID, red, NULL, 0, 1.0f, 0.0f);
	int idx = s.doc->active;
	Layer *l = doc_layer_mut(s.doc, idx);
	mask_rect(l, 10, 10, 30, 30);
	read_px(s.doc, 20, 20, c);
	check(is_red(c), "solid: the mask shows the fill at its first place");
	read_px(s.doc, 40, 20, c);
	check(is_clear(c), "solid: outside the mask is clear");

	l->ox = 15; l->oy = 5; /* Move drag preview */
	read_px(s.doc, 35, 25, c);
	check(is_red(c), "solid: Move preview shifts the mask");
	read_px(s.doc, 12, 12, c);
	check(is_clear(c), "solid: Move preview vacates the old mask place");
	layer_commit_offset(&s, l);
	read_px(s.doc, 35, 25, c);
	check(l->ox == 0 && l->oy == 0 && is_red(c), "solid: Move commit keeps the mask shifted");
	check(inv_identity(l), "solid: fill content has no geometry matrix");

	Rect mb = surface_content_bounds(&l->mask);
	check(!rect_is_empty(mb), "solid: Free Transform finds the mask bounds");
	double sr[4] = { mb.x0, mb.y0, mb.x1, mb.y1 }, q[4][2];
	scale_quad(sr, 0.5, q);
	check(engine_transform_apply_quad_layers(&s, &idx, 1, sr, q, INTERP_NEAREST, "Free Transform"),
		"solid: Free Transform warps the mask");
	l = doc_layer_mut(s.doc, idx);
	Rect nb = surface_content_bounds(&l->mask);
	int cx = (mb.x0 + mb.x1) / 2, cy = (mb.y0 + mb.y1) / 2;
	read_px(s.doc, cx, cy, c);
	check(is_red(c), "solid: the transformed mask still shows at the center");
	read_px(s.doc, nb.x0 + 1, nb.y0 + 1, c);
	check(is_red(c), "solid: the shrunken mask is filled inside its new edge");
	read_px(s.doc, mb.x0 + 1, mb.y0 + 1, c);
	check(is_clear(c), "solid: the old mask corner is now clear");
	check(inv_identity(l), "solid: Free Transform leaves fill content geometry untouched");
	session_close_document(&s);
}

static void test_gradient_move_transform(void) {
	/* Linked Move: preview and commit both move the gradient. */
	Session s;
	new_doc(&s, "fill-gradient-move");
	int idx = make_gradient(&s, true);
	Layer *l = doc_layer_mut(s.doc, idx);
	float base20[4], base40[4], c[4];
	read_px(s.doc, 20, 32, base20);
	read_px(s.doc, 40, 32, base40);
	check(fabsf(base20[0] - base40[0]) > 0.05f, "gradient: baseline varies across x");
	l->ox = 10; l->oy = 0;
	read_px(s.doc, 30, 32, c);
	check(near4(c, base20, 0.01f), "gradient align on: Move preview shifts content with the layer");
	layer_commit_offset(&s, l);
	read_px(s.doc, 30, 32, c);
	check(near4(c, base20, 0.01f), "gradient align on: Move commit keeps the shifted content");
	check(fabsf(l->fill_inv[2] + 10.0f) < 1e-4f, "gradient align on: commit stores the shift in fill_inv");
	session_close_document(&s);

	/* Align off: Move keeps the gradient fixed. */
	new_doc(&s, "fill-gradient-unlinked");
	idx = make_gradient(&s, false);
	l = doc_layer_mut(s.doc, idx);
	read_px(s.doc, 30, 32, base20);
	l->ox = 10; l->oy = 0;
	read_px(s.doc, 30, 32, c);
	check(near4(c, base20, 0.001f), "gradient align off: Move preview leaves content fixed");
	layer_commit_offset(&s, l);
	read_px(s.doc, 30, 32, c);
	check(near4(c, base20, 0.001f) && inv_identity(l), "gradient align off: Move commit leaves content fixed");
	session_close_document(&s);

	/* Linked Free Transform without a mask: move by whole pixels. */
	new_doc(&s, "fill-gradient-shift");
	idx = make_gradient(&s, true);
	char err[128] = "";
	check(engine_transform_can_start(&s, err, sizeof err), "gradient align on: Free Transform can start without a mask");
	l = doc_layer_mut(s.doc, idx);
	read_px(s.doc, 20, 32, base20);
	double sr[4] = { 0, 0, 64, 64 };
	double qs[4][2] = { { 10, 0 }, { 74, 0 }, { 74, 64 }, { 10, 64 } };
	check(engine_transform_apply_quad_layers(&s, &idx, 1, sr, qs, INTERP_BILINEAR, "Free Transform"),
		"gradient align on: Free Transform shift commit runs");
	l = doc_layer_mut(s.doc, idx);
	read_px(s.doc, 30, 32, c);
	check(near4(c, base20, 0.01f), "gradient align on: Free Transform shift moves gradient content");
	check(fabsf(l->fill_inv[2] + 10.0f) < 1e-4f, "gradient align on: shift transform updates fill_inv");
	session_close_document(&s);

	/* Linked Free Transform scale: content scales with the box. */
	new_doc(&s, "fill-gradient-scale");
	idx = make_gradient(&s, true);
	l = doc_layer_mut(s.doc, idx);
	float base9[4];
	read_px(s.doc, 9, 32, base9);
	read_px(s.doc, 20, 32, base20);
	double q2[4][2];
	scale_quad(sr, 0.5, q2);
	check(engine_transform_apply_quad_layers(&s, &idx, 1, sr, q2, INTERP_BILINEAR, "Free Transform"),
		"gradient align on: Free Transform scale commit runs");
	l = doc_layer_mut(s.doc, idx);
	read_px(s.doc, 20, 32, c);
	check(near4(c, base9, 0.03f), "gradient align on: scaled transform samples the source gradient");
	check(!near4(c, base20, 0.03f), "gradient align on: scaled transform changes the rendered gradient");
	check(!inv_identity(l), "gradient align on: scale transform updates fill_inv");
	session_close_document(&s);
}

static void test_pattern_move_transform(void) {
	Session s;
	new_doc(&s, "fill-pattern-move");
	int idx = make_pattern(&s, true);
	Layer *l = doc_layer_mut(s.doc, idx);
	float base35[4], base40[4], c[4];
	read_px(s.doc, 35, 30, base35);
	read_px(s.doc, 40, 30, base40);
	check(!near4(base35, base40, 0.02f), "pattern: baseline differs between the chosen points");
	l->ox = 5; l->oy = 0;
	read_px(s.doc, 40, 30, c);
	check(near4(c, base35, 0.01f), "pattern link on: Move preview shifts content with the layer");
	layer_commit_offset(&s, l);
	read_px(s.doc, 40, 30, c);
	check(near4(c, base35, 0.01f), "pattern link on: Move commit keeps the shifted content");
	check(fabsf(l->fill_inv[2] + 5.0f) < 1e-4f, "pattern link on: commit stores the shift in fill_inv");
	char rerr[256] = "";
	const wchar_t *tmp = L"obj\\test_fill_roundtrip.pcc";
	check(io_save(s.doc, tmp, 90, rerr, sizeof rerr), "pattern link on: native save writes the fill fields");
	Document *rd = io_open(tmp, rerr, sizeof rerr);
	const Layer *rl = rd ? find_fill(rd) : NULL;
	check(rl && rl->fill_pat_link && fabsf(rl->fill_inv[2] + 5.0f) < 1e-4f,
		"pattern link on: native roundtrip keeps link and fill geometry");
	if (rd) doc_free(rd);
	_wremove(tmp);
	session_close_document(&s);

	/* Link off with a mask: mask moves, pattern stays fixed. */
	new_doc(&s, "fill-pattern-unlinked");
	idx = make_pattern(&s, false);
	l = doc_layer_mut(s.doc, idx);
	mask_rect(l, 10, 10, 30, 30);
	float base26[4];
	read_px(s.doc, 26, 20, base26);
	l->ox = 12; l->oy = 0;
	read_px(s.doc, 26, 20, c);
	check(near4(c, base26, 0.01f), "pattern link off: Move preview leaves pattern fixed under the mask");
	read_px(s.doc, 12, 20, c);
	check(is_clear(c), "pattern link off: Move preview shifts the mask away");
	read_px(s.doc, 40, 20, c);
	check(c[3] > 0.95f, "pattern link off: shifted mask reveals opaque pattern at the new place");
	layer_commit_offset(&s, l);
	read_px(s.doc, 26, 20, c);
	check(near4(c, base26, 0.01f) && inv_identity(l), "pattern link off: Move commit keeps pattern fixed");
	read_px(s.doc, 12, 20, c);
	check(is_clear(c), "pattern link off: Move commit keeps the shifted mask");
	session_close_document(&s);

	/* Linked Free Transform scale without a mask. */
	new_doc(&s, "fill-pattern-scale");
	idx = make_pattern(&s, true);
	l = doc_layer_mut(s.doc, idx);
	float base8[4], base20[4];
	read_px(s.doc, 8, 32, base8);
	read_px(s.doc, 20, 32, base20);
	char err[128] = "";
	check(engine_transform_can_start(&s, err, sizeof err), "pattern link on: Free Transform can start without a mask");
	double sr[4] = { 0, 0, 64, 64 }, q[4][2];
	scale_quad(sr, 0.5, q);
	check(engine_transform_apply_quad_layers(&s, &idx, 1, sr, q, INTERP_NEAREST, "Free Transform"),
		"pattern link on: Free Transform scale commit runs");
	l = doc_layer_mut(s.doc, idx);
	read_px(s.doc, 20, 32, c);
	check(near4(c, base8, 0.01f), "pattern link on: scaled transform samples the source pattern");
	check(!near4(c, base20, 0.02f), "pattern link on: scaled transform changes the rendered pattern");
	check(!inv_identity(l), "pattern link on: scale transform updates fill_inv");
	session_close_document(&s);
}

int main(void) {
	trace_init();
	par_init();
	printf("test_fill_layer_xf: solid, gradient and pattern fill Move/Free Transform\n");
	test_solid_move_transform();
	test_gradient_move_transform();
	test_pattern_move_transform();
	if (g_fail) { printf("test_fill_layer_xf: %d FAILED\n", g_fail); return 1; }
	printf("test_fill_layer_xf: OK\n");
	return 0;
}
