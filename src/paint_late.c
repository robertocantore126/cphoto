/* Which tile gets the dabs of a stroke when (paint_int.h).
 *
 * A stroke is the list of its dabs. Every tile takes them in order, and coverage only depends on the dabs that
 * reach a pixel, so tiles need not be equally far. With a big brush only what the screen shows is painted while the
 * pen moves: the other tiles become recipes (raster_defer.h) holding the layer before the stroke and the dabs up to
 * then, and when the view is zoomed out so do the visible ones, with their small copy painted at once. */
#define PC_MEM_TAG MEM_STROKE
#include "paint_int.h"
#include "raster_defer.h"
#include "job.h"
#include "plat.h"
#include "trace/trace.h"
#include <string.h>

enum { CHUNK = 1024, CHUNKS = 1024, HITS_MAX = 2048 /* dabs on one tile: more are not left to be done again */,
	LATE_SIZE = 256 /* smaller brushes are quick everywhere */, CHAIN_MAX = 8 };

/* What a recipe needs of the stroke. The first n dabs never change, so other threads read them. */
typedef struct {
	volatile long refs;
	StrokeRenderer look; /* settings, clip and pre; sel points to the copy below; no coverage */
	Surface sel;
	bool can_small;
	int base, n;         /* the list holds dabs base to n - 1 of the stroke; base is 0 while recipes are made from it */
	PaintDab *chunk[CHUNKS];
} StrokeLog;

enum { AS_BEFORE, PAINTED, LEFT };
typedef struct {
	int done, sdone;     /* dabs in cov, in scov */
	int hits;
	uint8_t state;       /* what the target has here */
	uint8_t avg_kind;    /* 0: avg not made */
	uint8_t *avg;        /* the small copy before the stroke */
	CovSlab *slabs;
} LateTile;

typedef struct StrokeLate {
	StrokeLog *log;
	LateTile *t;
	int tw, th, tx0, ty0;
	int from;            /* dabs before this one are flushed */
	bool on;             /* tiles may be left */
	bool direct, left, left_small;
	float **scov;        /* coverage of the small copies: one 64 x 64 per tile */
	Rect view; int step;
	Surface *target;
} StrokeLate;

static volatile long g_chain; /* strokes whose recipes may still stand on each other */

static const PaintDab *dab_at(const StrokeLog *g, int i) { i -= g->base; return &g->chunk[i / CHUNK][i % CHUNK]; }

static void log_release(StrokeLog *g) {
	if (!g || plat_dec(&g->refs) > 0) return;
	for (int i = 0; i < CHUNKS && g->chunk[i]; i++) xfree(g->chunk[i]);
	surface_free(&g->look.pre);
	surface_free(&g->sel);
	xfree(g);
}

static StrokeLog *log_new(const StrokeRenderer *s) {
	StrokeLog *g = xcalloc(1, sizeof *g);
	g->refs = 1;
	g->look = *s;
	g->look.cov = NULL; g->look.slabs = NULL; g->look.late = NULL;
	surface_clone(&g->look.pre, &s->pre);
	if (s->sel) { surface_clone(&g->sel, s->sel); g->look.sel = &g->sel; }
	return g;
}

/* ---- one tile, by itself ---- */

static Rect small_rect(Rect r) { return rect_make(r.x0 / MINI_STEP, r.y0 / MINI_STEP, (r.x1 + MINI_STEP - 1) / MINI_STEP, (r.y1 + MINI_STEP - 1) / MINI_STEP); }

/* The small copy of the layer before the stroke: averaged, as the canvas shows it, or its very pixels further out. */
static void small_before(const Surface *pre, int tx, int ty, bool averaged, uint8_t *out) {
	Tile *t = surface_tile_get(pre, tx, ty);
	if (!t) { for (int i = 0; i < MINI * MINI; i++) memcpy(out + i * 4, pre->defbytes, 4); return; }
	if (!averaged || tile_is_deferred(t)) { memcpy(out, tile_mini(t), MINI * MINI * 4); return; }
	bool pinned;
	const uint8_t *p = tile_peek_ro(t, &pinned);
	tile_downsample_rgba8(p, out, 2);
	if (pinned) tile_unpin(t);
}

typedef struct { StrokeLog *log; int n; } LateCtx;

static void late_free(void *p) { log_release(((LateCtx *)p)->log); xfree(p); }

/* A renderer for just this tile, its coverage made from the first dab on. */
static void alone_cover(const LateCtx *c, Rect tr, StrokeRenderer *g, float **cov, CovSlab **slabs) {
	g->clip = g->mini ? small_rect(tr) : tr;
	g->ctw = (rect_w(g->clip) + COV_TILE - 1) / COV_TILE; g->cth = (rect_h(g->clip) + COV_TILE - 1) / COV_TILE;
	g->cov = cov;
	for (int i = 0; i < c->n; i++) {
		const PaintDab *d = dab_at(c->log, i);
		if (paint_dab_meets(d, &g->b, tr)) paint_dab_cover(g, d, g->clip, slabs);
	}
}

static void late_tile(void *p, int tx, int ty, uint8_t *out) {
	const LateCtx *c = p;
	StrokeRenderer g = c->log->look;
	Rect tr = rect_isect(tile_rect(tx, ty), g.clip);
	surface_tile_copy(&g.pre, tx, ty, out);
	float *cov[16] = { 0 };
	CovSlab *slabs = NULL;
	alone_cover(c, tr, &g, cov, &slabs);
	Tile *t = surface_tile_get(&g.pre, tx, ty);
	if (slabs) { paint_blend_tile(&g, t ? tile_pin(t) : NULL, out, tr); if (t) tile_unpin(t); }
	paint_slabs_free(slabs);
}

static bool late_mini(void *p, int tx, int ty, uint8_t *out) {
	const LateCtx *c = p;
	StrokeRenderer g = c->log->look;
	Rect tr = rect_isect(tile_rect(tx, ty), g.clip);
	uint8_t *pre = xmalloc(MINI * MINI * 4);
	small_before(&g.pre, tx, ty, true, pre);
	memcpy(out, pre, MINI * MINI * 4);
	float *cov[1] = { 0 };
	CovSlab *slabs = NULL;
	g.mini = true;
	alone_cover(c, tr, &g, cov, &slabs);
	if (slabs) paint_blend_tile(&g, pre, out, g.clip);
	paint_slabs_free(slabs);
	xfree(pre);
	return true;
}

/* ---- the tiles of one step of the stroke ---- */

static bool is_sweep(const StrokeRenderer *s) { return s->b.erase && s->b.eraser_kind == ERASE_FEATHER; } /* its coverage is made as it moves, in cov */

typedef struct { int tx, ty; Rect tr; Tile *pre, *dst; TileFill fill; uint8_t *mini; } LateJob;
typedef struct { StrokeRenderer *s; StrokeLate *l; LateJob *j; } LateRun;

static LateTile *tile_state(StrokeLate *l, int tx, int ty) { return &l->t[(ty - l->ty0) * l->tw + tx - l->tx0]; }

static void full_worker(void *vp, int i) {
	const LateRun *r = vp;
	StrokeRenderer *s = r->s;
	LateJob *j = &r->j[i];
	LateTile *t = tile_state(r->l, j->tx, j->ty);
	Rect whole = rect_isect(tile_rect(j->tx, j->ty), s->clip);
	const StrokeLog *g = r->l->log;
	const uint8_t *pre = j->dst && j->pre ? tile_pin(j->pre) : NULL;
	if (j->dst) surface_tile_fill(r->l->target, j->dst, &j->fill);
	for (int k = imax(t->done, g->base); k < g->n; k++) {
		const PaintDab *d = dab_at(g, k);
		if (paint_dab_meets(d, &s->b, whole)) paint_dab_cover(s, d, whole, &t->slabs);
	}
	t->done = g->n;
	if (!j->dst) return;
	paint_blend_tile(s, pre, tile_pin_mut(j->dst), j->tr);
	tile_unpin_mut(j->dst);
	if (pre) tile_unpin(j->pre);
}

static void small_worker(void *vp, int i) {
	const LateRun *r = vp;
	StrokeLate *l = r->l;
	LateJob *j = &r->j[i];
	LateTile *t = tile_state(l, j->tx, j->ty);
	const StrokeLog *g = l->log;
	StrokeRenderer q = *r->s;
	q.mini = true; q.clip = small_rect(q.clip); q.cov = l->scov; q.ctw = l->tw; q.cth = l->th;
	Rect whole = rect_isect(tile_rect(j->tx, j->ty), r->s->clip), sr = small_rect(whole);
	uint8_t kind = l->step < 16 ? 1 : 2;
	if (t->avg_kind != kind) {
		if (!t->avg) t->avg = xmalloc(MINI * MINI * 4);
		small_before(&q.pre, j->tx, j->ty, kind == 1, t->avg);
		t->avg_kind = kind;
	}
	for (int k = imax(t->sdone, g->base); k < g->n; k++) {
		const PaintDab *d = dab_at(g, k);
		if (paint_dab_meets(d, &q.b, whole)) paint_dab_cover(&q, d, sr, &t->slabs);
	}
	t->sdone = g->n;
	j->mini = pc_alloc(MINI * MINI * 4, MEM_TILE);
	memcpy(j->mini, t->avg, MINI * MINI * 4);
	paint_blend_tile(&q, t->avg, j->mini, sr);
}

static void run(StrokeRenderer *s, LateJob *j, int n, void (*fn)(void *, int)) {
	LateRun r = { s, s->late, j };
	if (n == 1) fn(&r, 0); else if (n > 0) par_for(n, fn, &r);
}

static void put_before(StrokeRenderer *s, Surface *target, int tx, int ty) {
	Tile *t = surface_tile_get(&s->pre, tx, ty);
	if (t) { tile_retain(t); surface_put_tile(target, tx, ty, t); } else surface_drop_tile(target, tx, ty);
}

/* Paints or leaves the tiles of dmg the dabs since the last call reach. all: paints every tile that is behind. */
static void flush(StrokeRenderer *s, Rect dmg, Surface *target, bool all) {
	StrokeLate *l = s->late;
	StrokeLog *g = l->log;
	dmg = rect_isect(dmg, s->clip);
	if (rect_is_empty(dmg)) return;
	int x0 = tile_of(dmg.x0), y0 = tile_of(dmg.y0), x1 = tile_of(dmg.x1 - 1), y1 = tile_of(dmg.y1 - 1);
	int max = (x1 - x0 + 1) * (y1 - y0 + 1), nfull = 0, nmini = 0, nleft = 0;
	LateJob stk[32], *full = max <= 16 ? stk : xmalloc(sizeof *full * (size_t)max * 2), *mini = full + (max <= 16 ? 16 : max);
	TileRecipe *rec = NULL;
	for (int ty = y0; ty <= y1; ty++) for (int tx = x0; tx <= x1; tx++) {
		LateTile *t = tile_state(l, tx, ty);
		Rect whole = rect_isect(tile_rect(tx, ty), s->clip), tr = rect_isect(whole, dmg);
		int hits = is_sweep(s) && paint_cov_any(s, tr);
		for (int k = l->from; k < g->n; k++) hits += paint_dab_meets(dab_at(g, k), &s->b, whole);
		t->hits += hits;
		if (!hits && !(all && t->state == LEFT)) continue;
		bool leave = l->on && !all && t->hits <= HITS_MAX;
		bool seen = rect_is_empty(l->view) || !rect_is_empty(rect_isect(whole, l->view));
		bool as_small = leave && seen && g->can_small && l->step >= MINI_STEP;
		LateJob j = { tx, ty, tr, surface_tile_get(&s->pre, tx, ty), NULL, { NULL, false }, NULL };
		if (as_small) { mini[nmini++] = j; continue; }
		if (leave && !seen) {
			if (!rec) {
				LateCtx *c = xmalloc(sizeof *c);
				plat_inc(&g->refs);
				*c = (LateCtx){ g, g->n };
				rec = tile_recipe_new(late_tile, late_free, c, false);
				if (g->can_small) { rec->mini = late_mini; rec->rough = ROUGH_OWN; }
			}
			Tile *d = tile_new_deferred(surface_tile_bytes(target), rec, tx, ty);
			surface_put_tile(target, tx, ty, d);
			t->state = LEFT; nleft++;
			continue;
		}
		if (l->direct) {
			if (t->state != PAINTED) { if (t->state == LEFT) put_before(s, target, tx, ty); j.tr = whole; }
			j.dst = surface_tile_claim(target, tx, ty, &j.fill);
			t->state = PAINTED;
		}
		full[nfull++] = j;
	}
	run(s, full, nfull, full_worker);
	run(s, mini, nmini, small_worker);
	if (nmini && !rec) {
		LateCtx *c = xmalloc(sizeof *c);
		plat_inc(&g->refs);
		*c = (LateCtx){ g, g->n };
		rec = tile_recipe_new(late_tile, late_free, c, false);
		rec->mini = late_mini; rec->rough = ROUGH_OWN;
	}
	for (int i = 0; i < nmini; i++) {
		Tile *d = tile_new_deferred(surface_tile_bytes(target), rec, mini[i].tx, mini[i].ty);
		tile_mini_give(d, mini[i].mini);
		surface_put_tile(target, mini[i].tx, mini[i].ty, d);
		tile_state(l, mini[i].tx, mini[i].ty)->state = LEFT;
	}
	if (nleft + nmini) { target->may_defer = l->left = true; if (nmini) l->left_small = true; }
	if (rec) tile_recipe_release(rec);
	if (full != stk) xfree(full);
}

/* Every tile has every dab that reaches it: the list starts again. */
static void restart(StrokeRenderer *s) {
	StrokeLate *l = s->late;
	int n = l->log->n;
	if (l->log->refs > 1) { log_release(l->log); l->log = log_new(s); }
	l->log->base = l->log->n = l->from = n;
}

static bool small_allowed(const StrokeRenderer *s) { /* what differs from pixel to pixel does not survive being made small */
	return !s->mask_mode && !s->b.aliased && s->b.mode != BLEND_DISSOLVE && !(s->b.erase && s->b.eraser_kind != ERASE_CLASSIC);
}

void paint_late_begin(StrokeRenderer *s, Surface *target) {
	StrokeLate *l = s->late;
	if (!l) {
		l = s->late = xcalloc(1, sizeof *l);
		l->tx0 = tile_of(s->clip.x0); l->ty0 = tile_of(s->clip.y0);
		l->tw = tile_of(s->clip.x1 - 1) - l->tx0 + 1; l->th = tile_of(s->clip.y1 - 1) - l->ty0 + 1;
		l->t = xcalloc((size_t)l->tw * l->th, sizeof *l->t);
		l->log = log_new(s);
		l->log->can_small = small_allowed(s);
		l->direct = paint_tiles_direct(s, target);
		l->on = l->direct && s->step > 0 && s->b.size >= LATE_SIZE && !is_sweep(s) && ((s->clip.x0 | s->clip.y0) & (TILE_SIZE - 1)) == 0;
		if (l->on) {
			defer_ahead_pause(true);
			l->scov = xcalloc((size_t)l->tw * l->th, sizeof *l->scov);
			if (!s->pre.may_defer) plat_xchg(&g_chain, 0);
			else if (plat_inc(&g_chain) > CHAIN_MAX) { surface_realize(&s->pre); plat_xchg(&g_chain, 0); } /* strokes faster than they are filled in */
		}
	}
	l->target = target; l->view = s->view; l->step = s->step;
}

void paint_late_push(StrokeRenderer *s, const PaintDab *d) {
	StrokeLate *l = s->late;
	StrokeLog *g = l->log;
	if (g->n - g->base == CHUNK * CHUNKS) {
		flush(s, s->clip, l->target, true);
		restart(s);
		l->on = false;
		g = l->log;
	}
	int at = g->n - g->base;
	PaintDab **c = &g->chunk[at / CHUNK];
	if (!*c) *c = xmalloc(sizeof(PaintDab) * CHUNK);
	(*c)[at % CHUNK] = *d;
	g->n++;
}

bool paint_late_flush(StrokeRenderer *s, Rect dmg, Surface *target) {
	StrokeLate *l = s->late;
	PC_ZONE_BEGIN("paint.tiles", CAT_CPU);
	flush(s, dmg, target, false);
	l->from = l->log->n;
	if (!l->on) restart(s);
	PC_ZONE_END();
	return l->direct;
}

void paint_late_end(StrokeRenderer *s) {
	StrokeLate *l = s->late;
	if (!l) return;
	if (l->scov) defer_ahead_pause(false);
	for (int i = 0; i < l->tw * l->th; i++) { paint_slabs_free(l->t[i].slabs); xfree(l->t[i].avg); }
	log_release(l->log);
	xfree(l->t); xfree(l->scov); xfree(l);
	s->late = NULL;
}

void stroke_set_view(StrokeRenderer *s, Rect view, int step) { s->view = view; s->step = step; }

bool stroke_left_tiles(const StrokeRenderer *s, bool *minis) {
	*minis = s->late && s->late->left_small;
	return s->late && s->late->left;
}
