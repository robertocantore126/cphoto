/* Gate: .pcc 12 files still open after FxGradient grew (format 13).
 * tests/data/legacy-v12.pcc was written by the engine of 7b08c00, the last one with the short
 * gradient layout: a gradient fill layer, a gradient-filled shape and a pixel layer after them.
 * A reader that takes the new sizeof for those records lands mid-record for everything after. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "io.h"
#include "trace/trace.h"
#include <stdio.h>
#include <string.h>
#include <math.h>

static int g_fail;

static void check(bool ok, const char *what) {
	printf("  %-66s %s\n", what, ok ? "ok" : "FAIL");
	if (!ok) g_fail++;
}

static bool grad_is_fixture(const FxGradient *g) {
	return g->nc == 3 && g->na == 2 && fabsf(g->cat[1] - 0.4f) < 1e-6f && g->crgb[0][0] == 1 && g->crgb[1][1] == 1 &&
		g->crgb[2][2] == 1 && g->aalpha[1] == 0.25f && g->style == 1 && g->angle == 33 && g->scale == 0.75f &&
		g->reverse && g->align;
}

static bool grad_is_old_default(const FxGradient *g) {
	for (int i = 0; i < FX_MAX_STOPS; i++) if (g->cmid[i] != 0 || g->amid[i] != 0) return false;
	return g->method == GRAD_METHOD_CLASSIC && g->smoothness == 0 && !g->dither && !g->has_vec;
}

static Layer *find(Document *d, LayerKind k) {
	for (int i = 0; i < d->nlayers; i++) if (d->layers[i]->kind == k) return (Layer *)d->layers[i];
	return NULL;
}

/* tests/data/legacy-v25-shape.pcc was written by 5370b8e, before ShapeData had a field that is not saved: the reader took
 * the new size and refused every document with a shape. A document written now must have the same layout. */
static void shape_file(const wchar_t *path, const char *what) {
	char err[256] = "";
	Document *d = io_open(path, err, sizeof err);
	check(d != NULL, what);
	if (!d) { printf("  (%s)\n", err); return; }
	Layer *sl = find(d, LAYER_SHAPE);
	const ShapeData *sh = sl ? sl->shape : NULL;
	check(sh && sh->kind == SHAPE_ELLIPSE && sh->w == 30 && sh->stroke_width == 3 && sh->line_y1 == 4 && !sh->custom_path, "  ...its shape reads back");
	const Layer *top = d->layers[d->nlayers - 1];
	float px[4] = { 0 };
	surface_read_rgba(&top->pixels, 15 - top->ox, 15 - top->oy, px);
	check(!strcmp(top->name, "after") && px[0] == 1 && px[1] == 0 && px[3] == 1, "  ...and the layer after it");
	if (sh) check(io_save(d, L"obj\\test_pcc_shape.pcc", 90, err, sizeof err), "  ...and it saves");
	doc_free(d);
}

static long file_size(const char *p) { FILE *f = fopen(p, "rb"); if (!f) return -1; fseek(f, 0, SEEK_END); long n = ftell(f); fclose(f); return n; }

int main(void) {
	trace_init();
	shape_file(L"tests\\data\\legacy-v25-shape.pcc", "a .pcc 25 with a shape, written before ShapeData grew, opens");
	check(file_size("obj\\test_pcc_shape.pcc") == file_size("tests\\data\\legacy-v25-shape.pcc"), "a document written now has the same layout");
	shape_file(L"obj\\test_pcc_shape.pcc", "  ...and opens");
	printf("test_pcc_legacy: a .pcc 12 with fill and shape layers opens in format 13\n");
	char err[256] = "";
	Document *d = io_open(L"tests\\data\\legacy-v12.pcc", err, sizeof err);
	check(d != NULL, "the .pcc 12 fixture opens");
	if (!d) { printf("  (%s)\ntest_pcc_legacy: FAIL\n", err); return 1; }
	check(d->nlayers == 4, "it has its four layers");
	Layer *fl = find(d, LAYER_FILL), *sl = find(d, LAYER_SHAPE);
	check(fl && fl->fill_kind == FILL_GRADIENT && grad_is_fixture(&fl->fill_grad), "the fill layer's gradient reads back");
	check(fl && grad_is_old_default(&fl->fill_grad), "  ...with the new fields zero (Classic, 50 % midpoints: drawn as before)");
	const ShapeData *sh = sl ? sl->shape : NULL;
	check(sh && sh->kind == SHAPE_ELLIPSE && sh->x == 5 && sh->y == 6 && sh->w == 30 && sh->h == 20 && sh->fill_kind == 2,
		"the shape reads back");
	check(sh && sh->stroke_width == 3 && sh->stroke_align == 2 && sh->stroke_rgb[0] == 0.5f && sh->line_x1 == 3 && sh->line_y1 == 4,
		"  ...its fields after the gradient too");
	check(sh && grad_is_fixture(&sh->fill_grad) && grad_is_old_default(&sh->fill_grad), "  ...and its gradient fill");
	const Layer *top = d->layers[d->nlayers - 1];
	float px[4] = { 0 };
	surface_read_rgba(&top->pixels, 15 - top->ox, 15 - top->oy, px);
	check(!strcmp(top->name, "after") && px[0] == 1 && px[1] == 0 && px[3] == 1, "the layer after them is intact (name and pixels)");

	/* format 13 keeps the new fields, on fill layers and on gradient effects */
	if (fl) {
		fl->fill_grad.method = GRAD_METHOD_PERCEPTUAL; fl->fill_grad.cmid[0] = 0.3f; fl->fill_grad.smoothness = 0.6f;
		fl->fill_grad.dither = true;
	}
	Fx *fx = layer_fx_mut(top);
	fx->on = true; fx->n = 1;
	fx->e[0].kind = FX_GRADIENT_OVERLAY; fx->e[0].enabled = true; fx->e[0].opacity = 1;
	fx->e[0].grad = fl ? fl->fill_grad : (FxGradient){ 0 };
	fx->e[0].grad.amid[0] = 0.7f; fx->e[0].grad.method = GRAD_METHOD_LINEAR;
	FxGradient want_fill = fl ? fl->fill_grad : (FxGradient){ 0 }, want_fx = fx->e[0].grad;
	const wchar_t *tmp = L"E:\\cphoto-test-pcc13.pcc";
	check(io_save(d, tmp, 90, err, sizeof err), "it saves as format 13");
	Document *e = io_open(tmp, err, sizeof err);
	check(e != NULL, "and opens again");
	if (e) {
		const Layer *fl2 = find(e, LAYER_FILL), *top2 = e->layers[e->nlayers - 1];
		check(fl2 && !memcmp(&fl2->fill_grad, &want_fill, sizeof want_fill), "the fill gradient's method, midpoints, smoothness and dither survive");
		const FxGradient *g2 = top2->fx && top2->fx->n == 1 ? &top2->fx->e[0].grad : NULL;
		check(g2 && g2->method == want_fx.method && g2->amid[0] == want_fx.amid[0] && g2->cmid[0] == want_fx.cmid[0] &&
			g2->smoothness == want_fx.smoothness && g2->dither == want_fx.dither, "a Gradient Overlay keeps them too");
		/* M2: verify v17 embedded 1/16 preview is present and matches full composite with 0 staleness */
		check(top2 && surface_pyr_has_lvl1(&top2->pixels), "M2 v17 round-trip loads embedded 1/16 preview");
		float px_full[4] = { 0 }, px_step[4] = { 0 };
		surface_read_rgba(&top2->pixels, 0, 0, px_full);
		bool used_pyr = surface_pyr_read_step(&top2->pixels, 0, 0, 1, 1, 16, px_step);
		check(used_pyr && fabsf(px_full[0] - px_step[0]) <= 0.01f && fabsf(px_full[3] - px_step[3]) <= 0.01f,
			"M2 embedded 1/16 preview serves step>=16 reads accurately");
		/* Full composite equality across a v17 round trip. d itself can't be the reference: its fill
		 * gradient and Gradient Overlay were edited above by writing the fields, so its fill pixels and
		 * effect planes are still the old ones. e came in through io_open, so save e and compare it
		 * with what reopens (both carry embedded previews). */
		const wchar_t *tmp2 = L"E:\\cphoto-test-pcc17b.pcc";
		check(io_save(e, tmp2, 90, err, sizeof err), "M2 the reopened document saves again as v17");
		Document *f = io_open(tmp2, err, sizeof err);
		check(f != NULL && f->w == e->w && f->h == e->h, "  ...and opens again");
		if (f && f->w == e->w && f->h == e->h) {
			float *a_rgba = xcalloc((size_t)e->w * e->h * 4, sizeof(float));
			float *b_rgba = xcalloc((size_t)f->w * f->h * 4, sizeof(float));
			compose_region(e, doc_bounds(e), a_rgba);
			compose_region(f, doc_bounds(f), b_rgba);
			check(memcmp(a_rgba, b_rgba, (size_t)e->w * e->h * 4 * sizeof(float)) == 0,
				"M2 v17 reopened document composite is bit-equal to the one saved");
			xfree(a_rgba);
			xfree(b_rgba);
		}
		if (f) doc_free(f);
		_wremove(tmp2);
		doc_free(e);
	}
	_wremove(tmp);
	doc_free(d);
	printf("test_pcc_legacy: %s\n", g_fail ? "FAIL" : "OK");
	return g_fail ? 1 : 0;
}
