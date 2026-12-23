/* Layer effects built in the background (engine_fx_later.h). */
#define PC_MEM_TAG MEM_DOC
#include "engine_fx_later.h"
#include "compose.h"
#include "job.h"
#include "ops.h"
#include "psd_fx.h"
#include <stdio.h>

enum { FXL_RUNNING, FXL_DONE, FXL_DROPPED };

typedef struct {
	Document snap;
	int *idx, n;        /* the stale layers of snap, groups after the others */
	uint64_t *group_fp; /* of the groups among them, taken before the job changed anything */
	char (*errs)[128];
	volatile long state, stop;
} FxLaterJob;

static FxLaterJob *g_job;
static bool g_look; /* the document may hold stale effects no job works on */
static uint64_t g_look_since;
enum { FIRST_MS = 30, WAIT_MS = 400 }; /* the picture with the moved effects comes first, but the job never waits longer */

static bool is_stale(const Layer *l) { return l->fx_stack && l->fx_stack->stale; }
bool session_fx_later_pending(void) { return g_job != NULL || g_look; }
void session_fx_later_kick(void) { if (!g_look) g_look_since = plat_ticks(); g_look = true; }

/* ---- what is shown meanwhile ---- */

void layer_fx_carry_warp(Layer *l, const Homography *h) {
	FxStack *st = layer_fx_stack_mut(l);
	for (int k = 0; k < st->next + st->nover; k++) {
		FxPlane *p = k < st->next ? &st->ext[k] : &st->over[k - st->next];
		if (!p->no_pixels) op_warp_plane_quick(&p->pixels, h);
	}
	st->stale = true;
	l->fx_dirty = false;
}

/* By m and clip, or by h. */
static void carry(Session *s, const PixMap *m, const Rect *clip, const Homography *h) {
	if (!s->sv.polls) return;
	for (int i = 0; i < s->doc->nlayers; i++) {
		const Layer *l = s->doc->layers[i];
		if (!l->fx_stack || l->fx_stack->next + l->fx_stack->nover == 0) continue;
		FxStack *st = layer_fx_stack_mut(doc_layer_meta_mut(s->doc, i));
		for (int k = 0; k < st->next + st->nover; k++) {
			FxPlane *p = k < st->next ? &st->ext[k] : &st->over[k - st->next];
			if (p->no_pixels) continue;
			if (m) surface_defer_map(&p->pixels, *m, clip);
			else op_warp_plane_quick(&p->pixels, h);
		}
	}
}

void session_fx_carry_map(Session *s, PixMap m, const Rect *clip) { carry(s, &m, clip, NULL); }
void session_fx_carry_warp(Session *s, const Homography *h) { carry(s, NULL, NULL, h); }

/* ---- the job ---- */

static void job_free(FxLaterJob *j) {
	doc_free_fields_later(&j->snap);
	xfree(j->idx);
	xfree(j->group_fp);
	xfree(j->errs);
	xfree(j);
}

static void build(Document *d, const int *idx, int n, char (*errs)[128], const volatile long *stop) {
	Layer **v = xmalloc(sizeof(Layer *) * (size_t)imax(1, n));
	int leaves = 0;
	while (leaves < n && d->layers[idx[leaves]]->kind != LAYER_GROUP) {
		v[leaves] = doc_layer_mut(d, idx[leaves]);
		leaves++;
	}
	layers_rebuild_fx_until(d, v, leaves, errs, stop);
	xfree(v);
	for (int k = leaves; k < n && !(stop && *stop); k++)
		layer_rebuild_fx_err(d, doc_layer_mut(d, idx[k]), errs ? errs[k] : NULL, errs ? sizeof errs[k] : 0);
}

/* The stale layers, groups last: their effects follow what the layers in them show. */
static int collect(const Document *d, int *idx) {
	int n = 0;
	for (int pass = 0; pass < 2; pass++)
		for (int i = 0; i < d->nlayers; i++)
			if (is_stale(d->layers[i]) && (d->layers[i]->kind == LAYER_GROUP) == (pass == 1)) idx[n++] = i;
	return n;
}

static void worker(void *ctx, int i) {
	(void)i;
	FxLaterJob *j = ctx;
	build(&j->snap, j->idx, j->n, j->errs, &j->stop);
	if (plat_cas(&j->state, FXL_DONE, FXL_RUNNING) == FXL_DROPPED) job_free(j);
}

static void job_drop(void) {
	FxLaterJob *j = g_job;
	if (!j) return;
	g_job = NULL;
	plat_xchg(&j->stop, 1);
	if (plat_cas(&j->state, FXL_DROPPED, FXL_RUNNING) == FXL_DONE) job_free(j);
}

static void job_start(Session *s) {
	g_look = false;
	int *idx = xmalloc(sizeof(int) * (size_t)imax(1, s->doc->nlayers));
	int n = collect(s->doc, idx);
	if (!n) { xfree(idx); return; }
	FxLaterJob *j = xcalloc(1, sizeof *j);
	doc_clone_into(&j->snap, s->doc);
	j->idx = idx;
	j->n = n;
	j->errs = xcalloc((size_t)n, sizeof *j->errs);
	j->group_fp = xcalloc((size_t)n, sizeof *j->group_fp);
	for (int k = 0; k < n; k++)
		if (j->snap.layers[idx[k]]->kind == LAYER_GROUP) j->group_fp[k] = session_fx_group_fp(&j->snap, j->snap.layers[idx[k]]->id);
	g_job = j;
	JobDesc desc = { JOB_PRIO_REFINE, 1, worker, NULL, j, 0, NULL };
	JobHandle h = job_submit(&desc);
	if (h.seq == 0 && plat_cas(&j->state, FXL_RUNNING, FXL_RUNNING) == FXL_RUNNING) worker(j, 0);
}

/* ---- the result ---- */

static bool same_doc(const Document *a, const Document *b) {
	return a->id == b->id && a->w == b->w && a->h == b->h && a->mode == b->mode && a->depth == b->depth &&
		a->global_light_angle == b->global_light_angle && a->global_light_altitude == b->global_light_altitude;
}

static bool same_layer(const Layer *a, const Layer *b, bool any_style) {
	bool ma = a->has_mask && a->mask_enabled, mb = b->has_mask && b->mask_enabled;
	return a->kind == b->kind && a->pixels.ver == b->pixels.ver && ma == mb && (!ma || a->mask.ver == b->mask.ver) &&
		(any_style || (a->fill_opacity == b->fill_opacity && a->blend == b->blend && (a->fx == b->fx || fx_equal(a->fx, b->fx))));
}

/* One document's stale layers get the job's effects. s: it is the one on screen. */
static void put(const FxLaterJob *j, Document *d, Session *s) {
	if (!same_doc(d, &j->snap)) return;
	uint8_t *ok = xcalloc((size_t)j->n, 1);
	int *at = xmalloc(sizeof(int) * (size_t)j->n);
	for (int k = 0; k < j->n; k++) { /* all of them before the first change, which a group's fingerprint would see */
		const Layer *b = j->snap.layers[j->idx[k]];
		at[k] = j->idx[k] < d->nlayers && d->layers[j->idx[k]]->id == b->id ? j->idx[k] : doc_find_layer_by_id(d, b->id);
		if (at[k] < 0 || !is_stale(d->layers[at[k]])) continue;
		const Layer *a = d->layers[at[k]];
		if (b->fx_dirty && a->visible && a->opacity > 0.0f && doc_layer_ancestors_visible(d, at[k])) continue; /* hidden then, not now */
		ok[k] = b->kind == LAYER_GROUP ? session_fx_group_fp(d, a->id) == j->group_fp[k] : same_layer(a, b, false);
		/* a slider that moves on all the time: the style of a moment ago is nearer than the one shown, and still stale */
		if (!ok[k] && s && b->kind != LAYER_GROUP && a->fx && a->fx->on && same_layer(a, b, true)) ok[k] = 2;
	}
	for (int k = 0; k < j->n; k++) {
		if (!ok[k]) continue;
		const Layer *b = j->snap.layers[j->idx[k]];
		Layer *a = doc_layer_meta_mut(d, at[k]);
		Rect old_b = layer_fx_bounds(a);
		fx_stack_release(a->fx_stack);
		a->fx_stack = b->fx_stack;
		if (a->fx_stack) plat_inc(&a->fx_stack->refs);
		if (ok[k] == 2) layer_fx_stack_mut(a)->stale = true;
		a->fx_dirty = b->fx_dirty;
		a->fx_skipped = b->fx_skipped;
		if (!s) continue;
		if (j->errs[k][0]) snprintf(s->status, sizeof s->status, "%s", j->errs[k]);
		Rect u = rect_isect(rect_union(old_b, layer_fx_bounds(a)), doc_bounds(d));
		if (rect_is_empty(u)) continue;
		cache_invalidate_layer(&s->cache, d, a, u);
		s->damage = rect_union(s->damage, u);
	}
	xfree(at);
	xfree(ok);
}

static bool poll(Session *s) {
	bool put_in = false;
	if (!s || !s->doc) { job_drop(); g_look = false; return false; }
	if (g_job && g_job->snap.id != s->doc->id) { job_drop(); g_look = true; }
	if (g_job && plat_cas(&g_job->state, FXL_DONE, FXL_DONE) == FXL_DONE) {
		FxLaterJob *j = g_job;
		g_job = NULL;
		put(j, s->doc, s);
		for (int i = 0; i < s->nhist; i++) put(j, &s->hist[i].doc, NULL);
		for (int i = 0; i < s->nsnaps; i++) put(j, s->snaps[i].doc, NULL);
		tree_cache_inval_kind(&s->cache.tree, TREE_TILE_FULL);
		job_free(j);
		put_in = true;
		g_look = true; /* what changed meanwhile is still stale */
	}
	if (!g_job && g_look) job_start(s);
	return put_in;
}

bool session_fx_later_poll(Session *s) {
	if (!session_fx_later_pending() || (s && s->dragging)) return false;
	if (!g_job && s && s->doc) {
		double ms = (double)(plat_ticks() - g_look_since) * 1000.0 / (double)plat_tick_freq();
		if (ms < FIRST_MS || (ms < WAIT_MS && (s->cache.slice_pending || compose_gpu_view_behind()))) return false;
	}
	return poll(s);
}

bool session_fx_later(Session *s, const uint8_t *keep) {
	if (!s->sv.polls) return false;
	Document *d = s->doc;
	job_drop();
	for (int i = 0; i < d->nlayers; i++) {
		if (!engine_layer_has_fx(d->layers[i]) || (keep && keep[i])) continue;
		Layer *m = doc_layer_meta_mut(d, i);
		if (!m->fx || !m->fx->on || !m->fx->n || !m->visible || m->opacity <= 0.0f || !doc_layer_ancestors_visible(d, i)) {
			layer_rebuild_fx(d, m); /* nothing to show: it only drops the old ones */
			continue;
		}
		layer_fx_stack_mut(m)->stale = true;
		m->fx_dirty = false;
	}
	session_invalidate(s, doc_bounds(d));
	session_fx_later_kick();
	return true;
}

void session_fx_later_one(Session *s, int i) {
	Layer *m = doc_layer_meta_mut(s->doc, i);
	if (!s->sv.polls || !m->fx || !m->fx->on || !m->fx->n || !m->visible || m->opacity <= 0.0f || !doc_layer_ancestors_visible(s->doc, i)) { session_refresh_layer_fx_own(s, m); return; }
	layer_fx_stack_mut(m)->stale = true;
	m->fx_dirty = false;
	session_fx_later_kick();
}

enum { FX_NOW_TILES = 9 }; /* about 700 x 700 pixels: 5 to 15 ms */

bool session_fx_later_big(Session *s, Layer *l) {
	if (!s->sv.polls || !l->fx || !l->fx->on || !l->fx->n || !l->visible || l->opacity <= 0.0f) return false;
	if (l->kind != LAYER_GROUP && l->pixels.count + (l->has_mask ? l->mask.count : 0) < FX_NOW_TILES) return false;
	int i = doc_find_layer_by_id(s->doc, l->id);
	if (i < 0 || !doc_layer_ancestors_visible(s->doc, i)) return false;
	layer_fx_stack_mut(l)->stale = true;
	l->fx_dirty = false;
	session_fx_later_kick();
	return true;
}

void session_refresh_ancestor_group_fx_later(Session *s, uint64_t pid) {
	if (!s || !s->doc) return;
	if (!s->sv.polls) { session_refresh_ancestor_group_fx(s, pid); return; }
	for (int hop = 0; pid && hop < 32; hop++) {
		int gi = doc_find_layer_by_id(s->doc, pid);
		if (gi < 0) break;
		const Layer *g = s->doc->layers[gi];
		pid = g->parent_id;
		if (g->kind == LAYER_GROUP && engine_layer_has_fx(g)) session_fx_later_one(s, gi);
	}
}

void session_fx_settle(Session *s) {
	if (!s || !s->doc) return;
	while (session_fx_later_pending()) {
		poll(s);
		if (g_job) plat_sleep(1);
	}
}

void doc_fx_settle(Document *d) {
	int *idx = xmalloc(sizeof(int) * (size_t)imax(1, d->nlayers));
	int n = collect(d, idx);
	if (n) build(d, idx, n, NULL, NULL);
	xfree(idx);
}

static void settle_subset(Session *s, const int *cand, int ncand) {
	if (!s || !s->doc || ncand <= 0) return;
	Document *d = s->doc;
	size_t cap = (size_t)imax(1, d->nlayers);
	uint8_t *want = xmalloc(cap);
	memset(want, 0, cap);
	for (int k = 0; k < ncand; k++) {
		int i = cand[k];
		if (i < 0 || i >= d->nlayers) continue;
		want[i] = 1;
		if (d->layers[i]->kind == LAYER_GROUP) {
			int lo = doc_group_span(d, i);
			for (int j = lo; j < i; j++) want[j] = 1;
		}
	}
	int *idx = xmalloc(sizeof(int) * cap);
	int n = 0;
	for (int pass = 0; pass < 2; pass++)
		for (int i = 0; i < d->nlayers; i++)
			if (want[i] && is_stale(d->layers[i]) && ((d->layers[i]->kind == LAYER_GROUP) == (pass == 1))) idx[n++] = i;
	xfree(want);
	if (n > 0) {
		Rect *old_b = xmalloc(sizeof(Rect) * (size_t)n);
		for (int k = 0; k < n; k++) old_b[k] = layer_fx_bounds(d->layers[idx[k]]);
		build(d, idx, n, NULL, NULL);
		for (int k = 0; k < n; k++) {
			const Layer *l = d->layers[idx[k]];
			if (l->fx_stack && l->fx_stack->stale) layer_fx_stack_mut(doc_layer_meta_mut(d, idx[k]))->stale = false;
			Rect u = rect_isect(rect_union(old_b[k], layer_fx_bounds(d->layers[idx[k]])), doc_bounds(d));
			if (rect_is_empty(u)) continue;
			cache_invalidate_layer(&s->cache, d, d->layers[idx[k]], u);
			s->damage = rect_union(s->damage, u);
		}
		tree_cache_inval_kind(&s->cache.tree, TREE_TILE_FULL);
		xfree(old_b);
	}
	xfree(idx);
}

void session_fx_settle_layers(Session *s, const int *idx, int n) {
	settle_subset(s, idx, n);
}

void session_fx_settle_range(Session *s, int lo, int hi) {
	if (!s || !s->doc || hi < lo) return;
	int n = hi - lo + 1;
	int *idx = xmalloc(sizeof(int) * (size_t)n);
	for (int i = 0; i < n; i++) idx[i] = lo + i;
	settle_subset(s, idx, n);
	xfree(idx);
}

void session_fx_settle_visible(Session *s) {
	if (!s || !s->doc) return;
	Document *d = s->doc;
	doc_hot_settle(d);
	int *idx = xmalloc(sizeof(int) * (size_t)imax(1, d->nlayers));
	int n = 0;
	for (int i = 0; i < d->nlayers; i++)
		if (is_stale(d->layers[i]) && d->layers[i]->visible && doc_layer_ancestors_visible(d, i)) idx[n++] = i;
	if (n > 0) settle_subset(s, idx, n);
	xfree(idx);
}
