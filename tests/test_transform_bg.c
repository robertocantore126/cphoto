/* Gate: every Free Transform commit can leave the UI thread (engine_transform_bg_*), whatever is
 * selected: more than 64 layers, smart objects, text, shapes, masks, groups, effects. The result
 * must be the synchronous commit's byte for byte. Also here, the two other stalls a commit had
 * around it: history states freed on a worker, and content bounds kept instead of rescanned. */
#define PC_MEM_TAG MEM_MISC
#include "fixture_large.h"
#include "job.h"
#include "plat.h"
#include "spill.h"
#include "trace/trace.h"

static int g_fail;

static void check(bool ok, const char *what) {
	printf("  %-72s %s\n", what, ok ? "ok" : "FAIL");
	if (!ok) g_fail++;
}

static Session g_a, g_b;

/* What the app transforms for "everything selected": the layers holding pixels or a mask. */
static int movable(const Document *d, int *idx) {
	int n = 0;
	for (int k = 1; k < d->nlayers; k++) {
		const Layer *l = d->layers[k];
		bool px = l->kind != LAYER_GROUP && l->kind != LAYER_ADJUSTMENT && l->kind != LAYER_FILL;
		if ((px && l->pixels.count) || (l->has_mask && l->mask.count)) idx[n++] = k;
	}
	return n;
}

static void build(Session *s, int layers) {
	session_init(s, (Services){ .rasterize_text = fix_rasterize_text });
	fixture_build_mixed(s, 1400, 1000, layers, 0x51ed27u);
	for (int k = 0; k < s->doc->nlayers; k++) memset(&doc_layer_mut(s->doc, k)->locks, 0, sizeof(Locks));
	/* effects on a group: the one kind still built when the job lands, with the live document */
	for (int k = s->doc->nlayers - 1; k > 0; k--) if (s->doc->layers[k]->kind == LAYER_GROUP) {
		Fx fx;
		memset(&fx, 0, sizeof fx);
		fx_ensure_kind(&fx, FX_DROP_SHADOW)->size = 6.0f;
		layer_fx_set(s, k, &fx, true);
		break;
	}
	layer_select(s, 1);
}

static bool same_surface(const Surface *a, const Surface *b) {
	if (a->count != b->count) return false;
	for (int i = 0; i < a->cap; i++) {
		if (!a->slots[i].t) continue;
		Tile *t = surface_tile_get(b, a->slots[i].x, a->slots[i].y);
		if (!t) return false;
		bool same = memcmp(tile_pin(a->slots[i].t), tile_pin(t), surface_tile_bytes(a)) == 0;
		tile_unpin(a->slots[i].t); tile_unpin(t);
		if (!same) return false;
	}
	return true;
}

static bool same_fx(const FxStack *a, const FxStack *b) {
	if (!a || !b) return (!a || a->next + a->nover == 0) && (!b || b->next + b->nover == 0);
	if (a->next != b->next || a->nover != b->nover) return false;
	for (int i = 0; i < a->next; i++) if (!same_surface(&a->ext[i].pixels, &b->ext[i].pixels)) return false;
	for (int i = 0; i < a->nover; i++) if (!same_surface(&a->over[i].pixels, &b->over[i].pixels)) return false;
	return true;
}

static int differing(const Document *a, const Document *b) {
	int bad = 0;
	for (int k = 0; k < a->nlayers; k++) {
		const Layer *x = a->layers[k], *y = b->layers[k];
		bool ok = x->kind == y->kind && same_surface(&x->pixels, &y->pixels) && same_surface(&x->mask, &y->mask) &&
			same_fx(x->fx_stack, y->fx_stack) && x->fx_dirty == y->fx_dirty && x->smart_dirty == y->smart_dirty;
		if (ok && x->smart) ok = !memcmp(x->smart->quad, y->smart->quad, sizeof x->smart->quad);
		if (ok && x->text) ok = !memcmp(x->text->mat, y->text->mat, sizeof x->text->mat) && x->text->x == y->text->x;
		if (!ok && bad++ < 5) printf("    layer %d kind %d \"%s\" differs\n", k, (int)x->kind, x->name);
	}
	return bad;
}

static const double R[4] = { 100, 100, 1300, 900 };

static void quad_of(double scale, double deg, double persp, double q[4][2]) {
	double a = deg * 3.14159265358979323846 / 180.0;
	double c[4][2] = { { R[0], R[1] }, { R[2], R[1] }, { R[2], R[3] }, { R[0], R[3] } };
	for (int i = 0; i < 4; i++) {
		double dx = (c[i][0] - 700) * scale, dy = (c[i][1] - 500) * scale;
		q[i][0] = 700 + dx * cos(a) - dy * sin(a);
		q[i][1] = 500 + dx * sin(a) + dy * cos(a);
	}
	q[1][1] += persp;
}

static void run_mixed(const char *name, double scale, double deg, double persp) {
	build(&g_a, 150);
	build(&g_b, 150);
	int *idx = xmalloc(sizeof(int) * (size_t)g_a.doc->nlayers);
	int n = movable(g_a.doc, idx), kinds[16] = { 0 };
	char what[160];
	for (int i = 0; i < n; i++) kinds[g_a.doc->layers[idx[i]]->kind]++;
	snprintf(what, sizeof what, "%s: %d layers (%d smart, %d text, %d shape)", name, n, kinds[LAYER_SMART], kinds[LAYER_TEXT], kinds[LAYER_SHAPE]);
	check(n > 64 && kinds[LAYER_SMART] && kinds[LAYER_TEXT] && kinds[LAYER_SHAPE], what);
	check(differing(g_a.doc, g_b.doc) == 0, "  the two documents start equal");
	double q[4][2];
	quad_of(scale, deg, persp, q);
	TfBgWork *w = engine_transform_bg_prepare(&g_a, idx, n, R, q, INTERP_BICUBIC, "Free Transform");
	check(w != NULL, "  the background commit takes it");
	if (w) {
		engine_transform_bg_run(w);
		check(engine_transform_bg_done(w) && engine_transform_bg_progress(w) == 1.0f, "  every layer was run");
		check(engine_transform_bg_finish(&g_a, w), "  it lands");
		engine_transform_bg_free(w);
	}
	check(engine_transform_apply_quad_layers(&g_b, idx, n, R, q, INTERP_BICUBIC, "Free Transform"), "  the synchronous commit runs");
	check(differing(g_a.doc, g_b.doc) == 0, "  the results are equal: pixels, masks, effects, placement");
	check(g_a.nhist == g_b.nhist, "  one history step each");
	check(history_undo(&g_a) && history_undo(&g_b) && differing(g_a.doc, g_b.doc) == 0, "  undo gives the same document back");
	xfree(idx);
	session_close_document(&g_a);
	session_close_document(&g_b);
}

/* The app's preview turns the live layers' effects off while the job runs: the job has its own. */
static void run_preview_fx_and_cancel(void) {
	build(&g_a, 60);
	build(&g_b, 60);
	int idx[128], n = movable(g_a.doc, idx);
	double q[4][2];
	quad_of(0.8, 10.0, 0.0, q);
	TfBgWork *w = engine_transform_bg_prepare(&g_a, idx, n, R, q, INTERP_BILINEAR, "Free Transform");
	for (int i = 0; i < n; i++) { Layer *l = doc_layer_mut(g_a.doc, idx[i]); if (l->fx) l->fx->on = false; /* shared, as the preview does it */ }
	engine_transform_bg_run(w);
	for (int i = 0; i < n; i++) { Layer *l = doc_layer_mut(g_a.doc, idx[i]); if (l->fx) l->fx->on = true; }
	engine_transform_bg_finish(&g_a, w);
	engine_transform_bg_free(w);
	engine_transform_apply_quad_layers(&g_b, idx, n, R, q, INTERP_BILINEAR, "Free Transform");
	check(differing(g_a.doc, g_b.doc) == 0, "effects hidden by the preview are built all the same");
	session_close_document(&g_a);
	session_close_document(&g_b);

	build(&g_a, 60);
	build(&g_b, 60);
	n = movable(g_a.doc, idx);
	w = engine_transform_bg_prepare(&g_a, idx, n, R, q, INTERP_BICUBIC, "Free Transform");
	engine_transform_bg_cancel(w);
	engine_transform_bg_run(w);
	check(!engine_transform_bg_finish(&g_a, w), "a cancelled commit does not land");
	engine_transform_bg_free(w);
	check(differing(g_a.doc, g_b.doc) == 0 && g_a.nhist == g_b.nhist, "  ...and leaves the document alone");
	session_close_document(&g_a);
	session_close_document(&g_b);
}

static int64_t tiles_alive(void) { SpillStats st; spill_stats(&st); return st.live; }

static void noise(Surface *s, int seed) {
	for (int y = 37; y < 700; y += 3)
		for (int x = 53; x < 900; x += 5) {
			float px[4] = { (float)((x * 7 + y * seed) & 255) / 255.0f, 0.5f, 0.2f, 1.0f };
			surface_write_pixel(s, x, y, px);
		}
}

static void run_reclaim(void) {
	session_init(&g_a, (Services){ 0 });
	session_new_document(&g_a, 1024, 1024, 2, "reclaim");
	for (int k = 0; k < 4; k++) {
		cmd_run(&g_a, "layer.new");
		noise(&doc_active_mut(g_a.doc)->pixels, k + 3);
		history_push(&g_a, "noise");
	}
	for (int k = 0; k < 6; k++) history_undo(&g_a);
	int64_t full = tiles_alive();
	history_push(&g_a, "edit");
	doc_reclaim_wait();
	char what[128];
	snprintf(what, sizeof what, "redo states dropped by an edit are freed (%lld -> %lld tiles)", (long long)full, (long long)tiles_alive());
	check(full - tiles_alive() == 36 /* three layers of 12 tiles */, what);
	check(history_undo(&g_a) && history_redo(&g_a), "  ...and the history left still steps");
	session_close_document(&g_a);
}

static void run_bounds(void) {
	Surface s, c, m;
	float zero[4] = { 0, 0, 0, 0 }, red[4] = { 1, 0, 0, 1 };
	surface_init(&s, pf_make(MODE_RGB, SAMPLE_U8, true), zero);
	surface_fill_rect(&s, rect_make(300, 310, 900, 800), red);
	Rect b = surface_content_bounds(&s);
	trace_frame_end();
	surface_clone(&c, &s);
	Rect b2 = surface_content_bounds(&s), b3 = surface_content_bounds(&c);
	check(!memcmp(&b, &b2, sizeof b) && !memcmp(&b, &b3, sizeof b), "bounds: asked again, and of a clone, the same");
	surface_translated(&m, &s, 37, -21);
	Rect bm = surface_content_bounds(&m);
	check(bm.x0 == 337 && bm.y0 == 289 && bm.x1 == 937 && bm.y1 == 779, "bounds: of the moved surface, moved");
	trace_frame_end();
	check(trace_counter_last(C_BOUNDS_SCAN) == 0, "bounds: none of those read the pixels again");
	surface_write_pixel(&c, 1200, 40, red);
	Rect bc = surface_content_bounds(&c);
	b2 = surface_content_bounds(&s);
	check(bc.x1 == 1201 && bc.y0 == 40 && !memcmp(&b, &b2, sizeof b), "bounds: an edit is seen, in the edited copy only");
	surface_write_pixel(&c, 1200, 40, zero);
	surface_prune(&c);
	bc = surface_content_bounds(&c);
	check(!memcmp(&b, &bc, sizeof b), "bounds: back after erasing it");
	surface_free(&s); surface_free(&c); surface_free(&m);
}

int main(void) {
	trace_init();
	trace_set_enabled(true);
	job_init();
	run_mixed("rotate and scale", 0.7, 17.0, 0.0);
	run_mixed("perspective", 1.1, -8.0, 90.0);
	run_preview_fx_and_cancel();
	run_reclaim();
	run_bounds();
	printf(g_fail ? "test_transform_bg: %d FAILED\n" : "test_transform_bg: OK\n", g_fail);
	return g_fail ? 1 : 0;
}
