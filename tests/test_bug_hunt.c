/* Gate for the 2026-12-12 bug hunt: one block per bug that was found by reading and fixed, each
 * failing on the code as it was before. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "compose.h"
#include "io.h"
#include "json.h"
#include "llm.h"
#include "ops.h"
#include "ops_vector.h"
#include "job.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static int g_fail;

static void check(bool ok, const char *what) {
	printf("  %-76s %s\n", what, ok ? "ok" : "FAIL");
	if (!ok) g_fail++;
}

static const float RED[4] = { 0.8f, 0.2f, 0.1f, 1.0f };
#define PCC L"obj\\tests\\bug_hunt.pcc"

static Layer *lmut(Session *s, int i) { return doc_layer_mut(s->doc, i); }
static int at(const Session *s, uint64_t id) { return doc_find_layer_by_id(s->doc, id); }

/* Background, A, B, C, each with a 20x20 square; their ids in id[1..3] */
static void three_layers(Session *s, uint64_t id[4]) {
	session_new_document(s, 256, 256, 0, "bug-hunt");
	for (int i = 1; i <= 3; i++) {
		cmd_run(s, "layer.new");
		surface_fill_rect(&lmut(s, i)->pixels, rect_make(40 * i, 30 * i, 40 * i + 20, 30 * i + 20), RED);
	}
	for (int i = 0; i < 4; i++) id[i] = s->doc->layers[i]->id;
}

/* ---- the Gradient Map's stops in a .pcc ---- */
static void test_gradient_map_pcc(Session *s) {
	session_new_document(s, 64, 64, 0, "gm");
	Adjust a = adjust_default(ADJ_GRADIENT_MAP);
	const float rgb[4][3] = { { 0.1f, 0, 0.3f }, { 0.9f, 0.1f, 0 }, { 0, 0.8f, 0.2f }, { 1, 1, 0.7f } };
	const float pos[4] = { 0.0f, 0.2f, 0.65f, 1.0f }, mid[4] = { 0.5f, 0.3f, 0.7f, 0.5f };
	a.grad_n = 4;
	memcpy(a.grad_stops, rgb, sizeof rgb);
	memcpy(a.grad_pos, pos, sizeof pos);
	memcpy(a.grad_mid, mid, sizeof mid);
	a.grad_smooth = 0.4f; a.grad_method = 1;
	adj_grad_bake(&a);
	layer_new_adjustment_with(s, &a);
	layer_new_adjustment(s, ADJ_GRADIENT_MAP); /* a two-stop one after it: the records must not shift */
	cmd_run(s, "layer.new");
	char err[256] = "";
	bool saved = io_save(s->doc, PCC, 90, err, sizeof err);
	Document *d = saved ? io_open(PCC, err, sizeof err) : NULL;
	check(d != NULL && d->nlayers == s->doc->nlayers, "a .pcc with Gradient Maps saves and opens");
	if (!d) { printf("    %s\n", err); return; }
	const Adjust *b = &d->layers[1]->adjust;
	check(b->grad_n == 4 && b->grad_method == 1 && fabsf(b->grad_smooth - 0.4f) < 1e-6f &&
		!memcmp(b->grad_stops, rgb, sizeof rgb) && !memcmp(b->grad_pos, pos, sizeof pos) && !memcmp(b->grad_mid, mid, sizeof mid),
		"  ...and the four stops, midpoints, smoothness and method read back");
	float p[4] = { 0.4f, 0.4f, 0.4f, 1 }, q[4] = { 0.4f, 0.4f, 0.4f, 1 };
	adjust_apply(p, 1, &a, 1.0f, NULL, 8);
	adjust_apply(q, 1, b, 1.0f, NULL, 8);
	check(!memcmp(p, q, sizeof p), "  ...so the layer maps a grey to the same colour");
	check(d->layers[2]->adjust.grad_n == s->doc->layers[2]->adjust.grad_n && d->layers[3]->kind == LAYER_RASTER,
		"  ...and the layers after it are intact");
	doc_free(d);
}

/* ---- Delete Hidden ---- */
static void test_delete_hidden(Session *s) {
	uint64_t id[4];
	three_layers(s, id);
	layer_select(s, 1);
	layer_select_toggle(s, 2);
	cmd_run(s, "layer.groupLayers");
	int g = s->doc->active;
	uint64_t gid = s->doc->layers[g]->id;
	check(s->doc->layers[g]->kind == LAYER_GROUP && g == 3, "fixture: A and B in a group, C above it");
	layer_set_visible(s, g, false);
	layer_select(s, at(s, id[3]));
	int h = s->nhist;
	cmd_run(s, "layer.delete.hiddenLayers");
	check(at(s, gid) < 0 && at(s, id[1]) < 0 && at(s, id[2]) < 0, "Delete Hidden takes a hidden group with its contents");
	check(s->doc->nlayers == 2 && s->doc->layers[s->doc->active]->id == id[3], "  ...and the active layer stays active");
	check(s->nhist == h + 1, "  ...in one history step");
	cmd_run(s, "edit.undo");
	check(at(s, gid) == 3 && s->doc->nlayers == 5, "  ...that undo brings back");
}

/* ---- Reverse ---- */
static void test_reverse(Session *s) {
	uint64_t id[4];
	three_layers(s, id);
	layer_select(s, 1);
	layer_select_toggle(s, 2);
	cmd_run(s, "layer.groupLayers"); /* bg, A, B, group, C */
	uint64_t gid = s->doc->layers[s->doc->active]->id;
	cmd_run(s, "layer.arrange.reverse"); /* bg, C, A, B, group */
	check(at(s, id[3]) == 1 && at(s, id[1]) == 2 && at(s, id[2]) == 3 && at(s, gid) == 4, "Reverse keeps a group above its own contents");
	check(doc_group_span(s->doc, 4) == 2 && s->doc->layers[s->doc->active]->id == gid, "  ...and the group whole and active");

	three_layers(s, id);
	lmut(s, 2)->clipped = true; /* B clipped to A */
	cmd_run(s, "layer.arrange.reverse");
	check(at(s, id[3]) == 1 && at(s, id[1]) == 2 && at(s, id[2]) == 3, "Reverse keeps a clipped layer on its base");

	three_layers(s, id);
	lmut(s, 1)->clipped = true; /* A clipped to the Background */
	cmd_run(s, "layer.arrange.reverse");
	check(at(s, id[1]) == 1 && at(s, id[3]) == 2 && at(s, id[2]) == 3, "  ...the Background included");
}

/* ---- locks and masks ---- */
static void surface_translated_at(Session *s, int i, int dx) {
	Layer *l = lmut(s, i);
	l->ox = dx;
	engine_bake_offset(s->doc, l);
}

static void test_locks_and_masks(Session *s) {
	uint64_t id[4];
	three_layers(s, id);
	layer_select(s, 0);
	cmd_run(s, "select.allLayers");
	check(layer_selected_count(s->doc) == 3 && !layer_is_selected(s->doc, 0), "Select All Layers selects all but the Background");
	lmut(s, 2)->locks.position = true;
	cmd_run(s, "layer.align.leftEdges");
	check(surface_content_bounds(&s->doc->layers[2]->pixels).x0 == 80, "Align leaves a position-locked layer where it is");
	check(surface_content_bounds(&s->doc->layers[3]->pixels).x0 == 40, "  ...and still moves the others");

	three_layers(s, id);
	surface_translated_at(s, 2, 25);
	cmd_run(s, "select.allLayers");
	layer_select(s, 3); /* one layer again: the flags of the others are stale */
	cmd_run(s, "layer.distribute.leftEdges");
	check(surface_content_bounds(&s->doc->layers[2]->pixels).x0 == 105, "Distribute ignores layers no longer selected");

	three_layers(s, id);
	layer_select(s, 2);
	sel_rect(s->doc, rect_make(85, 65, 95, 75), SEL_NEW);
	lmut(s, 2)->locks.all = true;
	cmd_run(s, "layer.layerMask.revealSelection");
	cmd_run(s, "layer.layerMask.hideSelection");
	cmd_run(s, "layer.layerMask.fromTransparency");
	check(!s->doc->layers[2]->has_mask, "no Layer Mask command adds one to a locked layer");
	lmut(s, 2)->locks.all = false;
	lmut(s, 2)->ox = 10;
	cmd_run(s, "layer.layerMask.revealSelection");
	const Layer *l = s->doc->layers[2];
	check(l->has_mask && l->ox == 0 && surface_sample0(&l->mask, 90, 70) > 0.99f && surface_sample0(&l->mask, 100, 70) < 0.01f,
		"a mask from the selection lands on it when the layer has a pending offset");

	three_layers(s, id);
	layer_select(s, 2);
	sel_none(s->doc);
	layer_add_mask(s, true);
	check(surface_sample0(&s->doc->layers[2]->mask, 10, 10) < 0.01f && surface_sample0(&s->doc->layers[2]->mask, -300, 900) < 0.01f,
		"Hide All hides outside the document too");
}

/* ---- Fill on a layer with a pending offset ---- */
static void test_fill_offset(void) {
	const float clear[4] = { 0 };
	Document *d = doc_new(1024, 1024, MODE_RGB, SAMPLE_U8, clear, "fill");
	Layer *l = doc_active_mut(d);
	l->is_background = false;
	memset(&l->locks, 0, sizeof l->locks);
	l->ox = 512;
	sel_rect(d, rect_make(512, 0, 1024, 512), SEL_NEW);
	op_fill(d, l, RED, BLEND_NORMAL, 1.0f, false);
	const Tile *a = surface_tile_get(&l->pixels, 0, 0), *b = surface_tile_get(&l->pixels, 1, 1);
	check(a && a == b, "a fill on an offset layer shares its uniform tiles");
	float p[4];
	surface_read_rgba(&l->pixels, 10, 10, p);
	check(p[0] > 0.7f && p[3] > 0.99f, "  ...and lands under the selection");
	doc_free(d);
}

/* ---- path fills ---- */
static void add_rect(PathData *pd, float x0, float y0, float x1, float y1, bool ccw, PathOp op) {
	PathSubpath *sp = &pd->subs[pd->nsub++];
	const float xs[4] = { x0, x1, x1, x0 }, ys[4] = { y0, y0, y1, y1 };
	sp->n = 4; sp->closed = true; sp->op = (uint8_t)op;
	for (int i = 0; i < 4; i++) {
		int k = ccw ? 3 - i : i;
		sp->pts[i] = (PathAnchor){ .ax = xs[k], .ay = ys[k], .ix = xs[k], .iy = ys[k], .ox = xs[k], .oy = ys[k] };
	}
}

/* what the fill covers at: only the first rect, both, only the second */
static int fill_bits(Document *d, const PathData *pd) {
	Layer *l = doc_active_mut(d);
	surface_clear(&l->pixels);
	op_rasterize_path_fill(d, pd, &l->pixels, RED);
	const int x[3] = { 20, 50, 80 };
	int bits = 0;
	for (int i = 0; i < 3; i++) {
		float p[4];
		surface_read_rgba(&l->pixels, x[i], 50, p);
		if (p[3] > 0.99f) bits |= 1 << i;
		else if (p[3] > 0.01f) bits |= 8;
	}
	return bits;
}

static void test_path_fill(void) {
	const float clear[4] = { 0 };
	Document *d = doc_new(128, 128, MODE_RGB, SAMPLE_U8, clear, "path");
	PathData *pd = xcalloc(1, sizeof *pd);
	const struct { PathOp op; uint8_t rule; bool ccw; int bits; const char *what; } T[] = {
		{ PATH_OP_JOIN, PATH_FILL_EVEN_ODD, false, 5, "even-odd: the overlap of one component is a hole" },
		{ PATH_OP_JOIN, PATH_FILL_NONZERO, false, 7, "nonzero: the overlap of two turns the same way is filled" },
		{ PATH_OP_JOIN, PATH_FILL_NONZERO, true, 5, "nonzero: the overlap of opposite turns is a hole" },
		{ PATH_OP_COMBINE, PATH_FILL_EVEN_ODD, false, 7, "Combine fills both shapes" },
		{ PATH_OP_SUBTRACT, PATH_FILL_EVEN_ODD, false, 1, "Subtract cuts the second shape out" },
		{ PATH_OP_INTERSECT, PATH_FILL_EVEN_ODD, false, 2, "Intersect keeps the overlap" },
		{ PATH_OP_EXCLUDE, PATH_FILL_EVEN_ODD, false, 5, "Exclude drops the overlap" },
	};
	for (size_t i = 0; i < sizeof T / sizeof T[0]; i++) {
		memset(pd, 0, sizeof *pd);
		pd->fill_rule = T[i].rule;
		add_rect(pd, 10, 10, 60, 100, false, PATH_OP_JOIN);
		add_rect(pd, 40, 20, 100, 90, T[i].ccw, T[i].op);
		check(fill_bits(d, pd) == T[i].bits, T[i].what);
	}
	xfree(pd);
	doc_free(d);
}

/* ---- HDR Toning ----
 * The edge width is in log units: it must not depend on how wide the image's own range is, which one
 * far darker pixel at the other end of the picture widens. */
static float hdr_at_edge(bool dark_corner) {
	const float grey[4] = { 0.5f, 0.5f, 0.5f, 1 }, light[4] = { 0.62f, 0.62f, 0.62f, 1 }, black[4] = { 0, 0, 0, 1 };
	Document *d = doc_new(256, 64, MODE_RGB, SAMPLE_F32, grey, "hdr");
	Layer *l = doc_active_mut(d);
	surface_fill_rect(&l->pixels, rect_make(0, 0, 32, 64), light);
	if (dark_corner) surface_fill_rect(&l->pixels, rect_make(254, 0, 256, 2), black);
	HdrToningParams p = op_hdr_toning_default();
	p.radius = 4; p.detail = 200;
	op_hdr_toning(d, &p);
	float q[4];
	surface_read_rgba(&doc_active(d)->pixels, 31, 32, q);
	doc_free(d);
	return q[0];
}

static void test_hdr(void) {
	float a = hdr_at_edge(false), b = hdr_at_edge(true);
	printf("  hdr edge: %.4f, with a far black pixel %.4f\n", a, b);
	check(fabsf(a - b) < 0.02f, "HDR Toning's detail does not depend on a far-away black pixel");
}

/* ---- LLM ---- */
static bool llm_stroke(Session *s, const char *json) {
	char err[128] = "";
	JsonVal *v = json_parse(json, strlen(json), err, sizeof err);
	LlmResult r = { 0 };
	llm_tool_paint_stroke(s, v, &r);
	bool ok = r.ok;
	llm_result_free(&r);
	json_free(v);
	return ok;
}

static void test_llm_stroke(Session *s) {
	session_new_document(s, 128, 128, 0, "llm");
	cmd_run(s, "layer.new");
	session_set_tool(s, TOOL_MOVE);
	int h = s->nhist;
	const char *bad[] = { "{}", "{\"points\":[]}", "{\"points\":[[1]]}", "{\"points\":[[5,5],[\"a\",3]]}", "{\"points\":[[5,5],[20,20]],\"color\":\"reddish\"}" };
	for (int i = 0; i < 5; i++) {
		char what[96];
		snprintf(what, sizeof what, "paint_stroke refuses %.50s", bad[i]);
		check(!llm_stroke(s, bad[i]) && s->tool == TOOL_MOVE && s->nhist == h, what);
	}
	check(llm_stroke(s, "{\"points\":[[5,5],{\"x\":20,\"y\":20}],\"color\":\"#ff0000\"}") && s->nhist == h + 1 && s->tool == TOOL_MOVE,
		"  ...and still paints a good one");
}

/* ---- background tiles ---- */
static void test_step_bg_count(void) {
	const float white[4] = { 1, 1, 1, 1 };
	Document *d = doc_new(16384, 16384, MODE_RGB, SAMPLE_U8, white, "bg"); /* large enough for background tiles */
	CompCache c = { 0 };
	cache_init(&c, d->w, d->h);
	check(c.dense_from > 0 && c.bg_dirty, "fixture: a document whose full-size level is composed in the background");
	if (c.bg_dirty) {
		memset(c.bg_dirty, 0, (size_t)c.tw * c.th);
		for (int i = 0; i < 5; i++) c.bg_dirty[i] = 1;
		int n1 = cache_step_bg(&c, d, 3), n2 = cache_step_bg(&c, d, 32), n3 = cache_step_bg(&c, d, 32);
		check(n1 == 3 && n2 == 2 && n3 == 0, "cache_step_bg says how many tiles it composed, not how many were asked");
	}
	cache_free(&c);
	doc_free(d);
}

/* ---- 2026-12-14: what a cancelled or empty gesture leaves behind ---- */
static const float GREEN[4] = { 0, 1, 0, 1 };

static float alpha_of(const Session *s, int i, int x, int y) {
	float p[4];
	surface_read_rgba_region(&s->doc->layers[i]->pixels, rect_make(x, y, x + 1, y + 1), p);
	return p[3];
}

/* prior: 0 nothing before the marquee, 1 a finished move, 2 a cancelled one */
static void marquee_esc(int prior, const char *what) {
	static Session s;
	session_init(&s, (Services){ 0 });
	session_set_document(&s, doc_new(256, 256, MODE_RGB, SAMPLE_U8, NULL, "esc"), "esc");
	surface_fill_rect(&lmut(&s, 0)->pixels, rect_make(20, 20, 60, 60), RED);
	history_push(&s, "square");
	s.tool = TOOL_MOVE;
	s.move_auto_select = true;
	if (prior) {
		tool_down(&s, 30, 30, 1, 0);
		tool_move(&s, 33, 33, 1, 0);
		if (prior == 1) tool_up(&s, 33, 33, 0);
		else tool_cancel(&s);
	}
	for (int i = 0; i < 2; i++) { /* twice: the second one freed the first one's surface again */
		tool_down(&s, 150, 150, 1, 0);
		tool_move(&s, 200, 200, 1, 0);
		tool_cancel(&s);
	}
	const Surface *px = &s.doc->layers[0]->pixels;
	check(px->fmt.alpha && px->fmt.mode == MODE_RGB && alpha_of(&s, 0, 40, 40) == 1.0f, what);
	session_close_document(&s);
}

static void test_empty_gestures(Session *s) {
	marquee_esc(0, "Esc in a Move marquee keeps the layer (no move before it)");
	marquee_esc(1, "Esc in a Move marquee keeps the layer (after a move)");
	marquee_esc(2, "Esc in a Move marquee keeps the layer (after a cancelled move)");
	session_new_document(s, 256, 256, 0, "empty");
	layer_new_fill(s, FILL_SOLID, GREEN, NULL, 0, 1.0f, 0.0f);
	int nl = s->doc->nlayers, nh = s->nhist, act = s->doc->active;
	s->tool = TOOL_BUCKET;
	tool_down(s, -10, -10, 1, 0);
	tool_up(s, -10, -10, 0);
	check(s->doc->nlayers == nl && s->nhist == nh && s->doc->active == act, "Paint Bucket outside the canvas leaves no layer");
	tool_down(s, 10, 10, 1, 0);
	tool_up(s, 10, 10, 0);
	check(s->doc->nlayers == nl + 1 && s->nhist == nh + 1, "  ...and inside it fills a new one");
	history_undo(s);
	s->tool = TOOL_GRADIENT;
	for (int nd = 0; nd < 2; nd++) {
		s->grad.non_destructive = nd != 0;
		tool_down(s, 100, 100, 1, 0);
		tool_up(s, 100, 100, 0);
		check(s->doc->nlayers == nl && s->doc->active == act, nd ? "a Gradient click leaves no layer (fill layer mode)" : "a Gradient click leaves no layer");
	}
	s->tool = TOOL_BRUSH;
}

/* ---- the title's "modified" against what the file holds ---- */
static void test_saved_state(Session *s) {
	session_new_document(s, 64, 64, 0, "saved");
	surface_fill_rect(&lmut(s, 0)->pixels, rect_make(0, 0, 20, 20), RED);
	history_push(s, "square");
	bool ok = session_save_path(s, PCC);
	history_undo(s);
	bool undone = s->modified;
	history_redo(s);
	check(ok && undone && !s->modified, "Undo after Save is a change, Redo back to the saved state is none");
	history_select_snapshot(s, 0);
	ok = session_save_path(s, PCC);
	bool clean = !s->modified;
	history_jump(s, s->hist_pos);
	check(ok && clean && s->modified, "a saved snapshot does not make the history state a saved one");
}

/* ---- masks written a tile at a time hold the selection exactly ---- */
static void test_masks_by_tile(Session *s) {
	enum { W = 600, H = 530 };
	static float want[W * H], got[W * H];
	static const char *ids[] = { NULL, "add", "layer.layerMask.revealSelection", "layer.layerMask.hideSelection", "layer.layerMask.fromTransparency" };
	for (int k = 0; k < 5; k++) {
		session_new_document(s, W, H, 0, "masks");
		sel_ellipse(s->doc, rect_make(37, 41, 560, 499), SEL_NEW, true);
		surface_read_mask_region(&s->doc->selection, doc_bounds(s->doc), want);
		bool ran = true;
		if (k == 0) layer_new_fill(s, FILL_SOLID, GREEN, NULL, 0, 1.0f, 0.0f);
		else {
			cmd_run(s, "layer.new");
			if (k == 4) { /* the ellipse as the layer's alpha */
				static float px[W * H * 4];
				for (int i = 0; i < W * H; i++) { px[i * 4] = 1; px[i * 4 + 3] = want[i]; }
				surface_write_rgba_region(&lmut(s, s->doc->active)->pixels, doc_bounds(s->doc), px);
			}
			if (k == 1) layer_add_mask(s, false);
			else ran = cmd_run(s, ids[k]);
		}
		const Layer *l = doc_active(s->doc);
		surface_read_mask_region(&l->mask, doc_bounds(s->doc), got);
		int bad = 0;
		for (int i = 0; i < W * H; i++) bad += fabsf(got[i] - (k == 3 ? 1.0f - want[i] : want[i])) > 1e-4f;
		check(ran && l->has_mask && bad == 0, k == 0 ? "a fill layer's mask is the selection" : k == 1 ? "Add Mask is the selection"
			: k == 2 ? "Reveal Selection is the selection" : k == 3 ? "Hide Selection is its inverse" : "From Transparency is the alpha");
	}
}

int main(void) {
	trace_init();
	job_init();
	setvbuf(stdout, NULL, _IONBF, 0); /* a crash keeps what was printed */
	printf("test_bug_hunt\n");
	Session s = { 0 };
	session_init(&s, (Services){ 0 });
	test_gradient_map_pcc(&s);
	test_delete_hidden(&s);
	test_reverse(&s);
	test_locks_and_masks(&s);
	test_llm_stroke(&s);
	test_empty_gestures(&s);
	test_saved_state(&s);
	test_masks_by_tile(&s);
	session_close_document(&s);
	test_fill_offset();
	test_path_fill();
	test_hdr();
	test_step_bg_count();
	printf("test_bug_hunt: %s\n", g_fail ? "FAIL" : "OK");
	return g_fail ? 1 : 0;
}
