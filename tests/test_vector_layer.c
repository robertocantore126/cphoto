/* Gate: the Vector layer. Its commands and undo, a change drawn in part against the same shapes drawn whole, how close
 * traced and hand-drawn outlines stay, and the file: .pcc 26 only when it has to be, nothing lost, no crash on damage. */
#define PC_MEM_TAG MEM_MISC
#include "engine_vec.h"
#include "io.h"
#include "ops_vector.h"
#include "ops_vector_poly.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { W = 700, H = 520 };
static const wchar_t *const FILE_W = L"obj\\tests\\vector_layer.pcc";
static const char *const FILE_A = "obj\\tests\\vector_layer.pcc";
static Session S;
static int g_fail;
static uint32_t g_rnd = 91;
static float rf(void) { g_rnd ^= g_rnd << 13; g_rnd ^= g_rnd >> 17; g_rnd ^= g_rnd << 5; return (float)(g_rnd & 0xffff) / 65535.0f; }
static bool check(bool ok, const char *what) { if (!ok) { printf("FAIL: %s\n", what); g_fail++; } return ok; }
static Layer *layer(void) { return doc_active_mut(S.doc); }
static int count(void) { return layer()->kind == LAYER_SHAPE ? shape_count(layer()->shape) : 0; }

static ShapeData any_shape(ShapeKind k) {
	ShapeData sd = { .refs = 1, .kind = k, .x = 20 + rf() * 450, .y = 20 + rf() * 300, .w = 40 + rf() * 160, .h = 40 + rf() * 150, .sides = 3 + (int)(rf() * 6), .inner_ratio = 0.3f + rf() * 0.5f };
	sd.fill_kind = 1 + (rf() > 0.5f);
	sd.stroke_kind = (int)(rf() * 2.99f);
	sd.stroke_width = 0.5f + rf() * 12;
	sd.stroke_align = (int)(rf() * 2.99f);
	sd.stroke_along = rf() > 0.5f;
	sd.rot = rf() * 6;
	float a[4] = { rf(), rf(), rf(), 1 }, b[4] = { rf(), rf(), rf(), 1 };
	memcpy(sd.fill_rgb, a, sizeof a); memcpy(sd.stroke_rgb, b, sizeof b);
	op_gradient_init_preset(&sd.fill_grad, 0, a, b);
	op_gradient_init_preset(&sd.stroke_grad, 0, b, a);
	sd.line_x0 = sd.x; sd.line_y0 = sd.y; sd.line_x1 = sd.x + sd.w; sd.line_y1 = sd.y + sd.h;
	return sd;
}
static void new_layer(int n) {
	session_set_document(&S, doc_new(W, H, MODE_RGB, SAMPLE_U8, (float[4]){ 1, 1, 1, 1 }, "v"), "v");
	for (int i = 0; i < n; i++) { ShapeData sd = any_shape(i % 2 ? SHAPE_FLOWER : SHAPE_ELLIPSE); vec_add(&S, &sd, i == 0, "Add"); }
}

/* Pixels where the layer is not what its shapes give when all of them are drawn. */
static int wrong_pixels(const Document *d, const Layer *l) {
	static float a[W * H * 4], b[W * H * 4];
	Surface sf;
	surface_init(&sf, l->pixels.fmt, NULL);
	op_rasterize_shape_surface(d, l->shape, &sf);
	surface_read_rgba_region(&l->pixels, rect_make(0, 0, W, H), a);
	surface_read_rgba_region(&sf, rect_make(0, 0, W, H), b);
	surface_free(&sf);
	int n = 0;
	for (int i = 0; i < W * H; i++) {
		float worst = fabsf(a[i * 4 + 3] - b[i * 4 + 3]);
		for (int c = 0; c < 3; c++) worst = fmaxf(worst, fabsf(a[i * 4 + c] * a[i * 4 + 3] - b[i * 4 + c] * b[i * 4 + 3]));
		n += worst > 1.5f / 255;
	}
	return n;
}

static void in_part(void) {
	new_layer(12);
	int bad = 0;
	for (int k = 0; k < 120; k++) {
		int n = count(), i = (int)(rf() * (float)n) % n;
		VecPick p;
		vec_pick_only(&p, i);
		float an = rf() * 6, z = 0.6f + rf() * 0.8f;
		Homography h = { { cos(an) * z, -sin(an) * z, rf() * 300, sin(an) * z, cos(an) * z, rf() * 200, 0, 0, 1 } };
		ShapeData *all = k % 3 ? vec_transformed(layer()->shape, &p, &h, false) : NULL;
		if (all) { layer_shape_put(&S, S.doc->active, all, NULL); shape_release(all); }
		else if (k % 2 && n > 6) vec_delete(&S, S.doc->active, &p);
		else { ShapeData sd = any_shape((ShapeKind)(SHAPE_RECT + (int)(rf() * 10.99f))); if (sd.kind != SHAPE_CUSTOM) vec_add(&S, &sd, false, "Add"); }
		if (k % 4 == 0) bad += wrong_pixels(S.doc, layer()) > 0;
	}
	bad += wrong_pixels(S.doc, layer()) > 0;
	check(!bad, "a change drawn in part is not what the shapes give");
	layer()->shape->fill_rgb[0] = 1 - layer()->shape->fill_rgb[0]; layer()->shape->fill_kind = 1; /* self-check: changed behind the layer's back */
	check(wrong_pixels(S.doc, layer()) > 0, "self-check: pixels that do not fit the shapes are not seen");
	printf("in part: %d shapes at the end\n", count());
}

static void commands(void) {
	new_layer(4);
	int at = S.doc->active, h0 = S.hist_pos;
	ShapeData *before = shape_retain(layer()->shape);
	VecPick p;
	vec_pick_only(&p, 1);
	check(vec_duplicate(&S, at, &p, 5, 5) && count() == 5 && p.on[4] && vec_picked(&p, 5) == 1, "duplicate: one more, on top and picked");
	check(vec_order(&S, at, &p, VEC_TO_BOTTOM) && p.on[0] && vec_picked(&p, 5) == 1, "to the bottom");
	p.on[2] = 1;
	check(vec_combine(&S, at, &p, PATH_OP_SUBTRACT) && count() == 4 && vec_picked(&p, 4) == 1 && p.on[0], "subtract: one shape in place of two");
	VecPick made;
	VecRepeat r = { 6, 300, 260, 360, 0.95f };
	ShapeData *all = vec_repeated(layer()->shape, &p, &r, &made);
	check(all && shape_count(all) == 9 && vec_picked(&made, 9) == 6, "repeat: six of one");
	check(all && layer_shape_put(&S, at, all, "Repeat"), "repeat is taken");
	shape_release(all);
	r.n = 300;
	check(!vec_repeated(layer()->shape, &p, &r, &made), "more shapes than a layer holds are refused");
	check(S.hist_pos == h0 + 4, "each command is one step in History");
	check(!wrong_pixels(S.doc, layer()), "the pixels after the commands");
	while (S.hist_pos > h0) history_undo(&S);
	bool same = count() == 4;
	for (int i = 0; same && i < 4; i++) same = shape_same(shape_item(before, i), shape_item(layer()->shape, i));
	check(same, "undone, the shapes are as they were");
	check(!wrong_pixels(S.doc, layer()), "undone, the pixels too");
	shape_release(before);
	memset(&p, 1, sizeof p);
	int nl = S.doc->nlayers;
	check(vec_delete(&S, at, &p) && S.doc->nlayers == nl - 1, "all shapes deleted: the layer goes");
	history_undo(&S);
	check(S.doc->nlayers == nl && count() == 4, "and comes back");
	ShapeData sd = any_shape(SHAPE_STAR);
	vec_add(&S, &sd, true, "Add");
	layer_select_toggle(&S, at);
	check(vec_merge_layers(&S) && S.doc->nlayers == nl && count() == 5, "two layers become one");
}

/* The farthest the outline goes from the circle. */
static double off_circle(const PathSubpath *sp, double cx, double cy, double r) {
	Poly pl = { 0 };
	double worst = 0;
	vec_flatten(sp, &pl);
	for (int i = 0; i < pl.n; i++) worst = fmax(worst, fabs(hypot(pl.pts[i].x - cx, pl.pts[i].y - cy) - r));
	xfree(pl.pts);
	return worst;
}

static void outlines(void) {
	static float m[W * H];
	new_layer(1);
	for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) m[y * W + x] = hypot(x + 0.5 - 180, y + 0.5 - 200) < 120 || (x >= 400 && x < 560 && y >= 90 && y < 300);
	surface_write_mask_region(&S.doc->selection, rect_make(0, 0, W, H), m);
	S.doc->has_selection = true;
	sel_normalize(S.doc);
	int at = selection_to_vec(&S, NULL, 1.25f, true);
	const PathData *pd = at < 0 ? NULL : layer()->shape->custom_path;
	if (!check(pd && pd->nsub == 2, "a circle and a rectangle selected: two outlines")) return;
	const PathSubpath *round = pd->subs[0].n == 4 && !pd->subs[0].pts[0].has_out ? &pd->subs[1] : &pd->subs[0], *box = round == pd->subs ? &pd->subs[1] : &pd->subs[0];
	double off = off_circle(round, 180, 200, 120);
	printf("traced circle: %d points, at most %.2f px off; rectangle: %d points\n", round->n, off, box->n);
	check(off < 1.0 && round->n <= 12, "the traced circle");
	bool corners = box->n == 4;
	for (int i = 0; corners && i < 4; i++) corners = (fabsf(box->pts[i].ax - 400) < 0.6f || fabsf(box->pts[i].ax - 560) < 0.6f) && (fabsf(box->pts[i].ay - 90) < 0.6f || fabsf(box->pts[i].ay - 300) < 0.6f);
	check(corners, "the traced rectangle has its four corners");
	check(!S.doc->has_selection, "the selection is gone");
	float xy[400];
	for (int i = 0; i < 200; i++) { double a = i * 6.2831853 / 200; xy[i * 2] = (float)(300 + cos(a) * 150 + rf() - 0.5f); xy[i * 2 + 1] = (float)(250 + sin(a) * 150 + rf() - 0.5f); }
	PathSubpath *sp = xmalloc(sizeof *sp);
	check(op_points_to_subpath(xy, 200, true, 2.0f, sp) && sp->n <= 16 && off_circle(sp, 300, 250, 150) < 2.6, "a circle drawn by hand");
	printf("circle by hand: %d points, at most %.2f px off\n", sp->n, off_circle(sp, 300, 250, 150));
	check(op_points_to_subpath(xy, 100, false, 2.0f, sp) && !sp->closed && fabsf(sp->pts[0].ax - xy[0]) < 0.01f && fabsf(sp->pts[sp->n - 1].ax - xy[198]) < 0.01f, "an open line keeps its ends");
	xfree(sp);
}

static int version(void) { /* of the file: "PCC 26" and the like, or a number after the magic */
	FILE *f = fopen(FILE_A, "rb");
	char b[16] = { 0 };
	if (!f) return -1;
	size_t n = fread(b, 1, sizeof b - 1, f);
	fclose(f);
	for (size_t i = 0; i < n; i++) if (b[i] >= '0' && b[i] <= '9') return atoi(b + i);
	return -1;
}

static void files(void) {
	char err[200] = "";
	new_layer(0);
	ShapeData plain = { .refs = 1, .kind = SHAPE_STAR, .x = 50, .y = 60, .w = 200, .h = 200, .sides = 5, .inner_ratio = 0.4f, .fill_kind = 1, .fill_rgb = { 1, 0, 0, 1 } };
	layer_new_shape(&S, &plain, "Star");
	check(io_save(S.doc, FILE_W, 90, err, sizeof err), "save");
	int old = version();
	check(old == 25, "one plain shape: a file older versions open");
	new_layer(9);
	check(io_save(S.doc, FILE_W, 90, err, sizeof err) && version() == 26, "several shapes: .pcc 26");
	Document *d = io_open(FILE_W, err, sizeof err);
	if (!check(d != NULL, "open")) { printf("  %s\n", err); return; }
	const Layer *was = layer(), *is = d->layers[S.doc->active];
	bool same = is->kind == LAYER_SHAPE && shape_count(is->shape) == 9;
	for (int i = 0; same && i < 9; i++) same = shape_same(shape_item(was->shape, i), shape_item(is->shape, i));
	check(same, "every shape is as it was saved");
	check(same && !wrong_pixels(d, is), "and its pixels");
	doc_free(d);
	FILE *f = fopen(FILE_A, "rb"); /* damage: said, or opened with something else in it; never a crash */
	fseek(f, 0, SEEK_END);
	long n = ftell(f);
	uint8_t *b = malloc((size_t)n), *c = malloc((size_t)n);
	fseek(f, 0, SEEK_SET);
	check(fread(b, 1, (size_t)n, f) == (size_t)n, "read back");
	fclose(f);
	int refused = 0;
	enum { TRIES = 150 };
	for (int k = 0; k < TRIES; k++) {
		memcpy(c, b, (size_t)n);
		long len = k % 5 ? n : (long)(rf() * (float)n);
		for (int q = 0; q < 6; q++) c[(size_t)(rf() * (float)(n - 1))] = (uint8_t)(rf() * 255);
		f = fopen(FILE_A, "wb");
		fwrite(c, 1, (size_t)len, f);
		fclose(f);
		d = io_open(FILE_W, err, sizeof err);
		refused += !d;
		if (d) { for (int i = 0; i < d->nlayers; i++) if (d->layers[i]->kind == LAYER_SHAPE && d->layers[i]->shape) layer_shape_rebuild(d, doc_layer_mut(d, i)); doc_free(d); }
	}
	printf("files: %d, then 26 (%ld bytes); %d of %d damaged ones refused\n", old, n, refused, TRIES);
	free(b); free(c);
	remove(FILE_A);
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	trace_init();
	session_init(&S, (Services){ 0 });
	in_part();
	commands();
	outlines();
	files();
	printf(g_fail ? "%d FAILED\n" : "all good\n", g_fail);
	return g_fail != 0;
}
