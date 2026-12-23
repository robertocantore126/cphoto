/* A command whose result can only be made for the whole picture at once (raster_defer.h: surface_defer_whole):
 * it returns at once, a job makes the result on the cores that frames leave free, and until then the tiles
 * are deferred ones that nobody but a real reader waits for. */
#define PC_MEM_TAG MEM_MISC
#include "raster_defer.h"
#include "job.h"
#include "plat.h"
#include "trace/trace.h"
#include <string.h>

typedef struct {
	Surface s; /* the picture before; the result once the recipe is no longer pending */
	WholeFn fn;
	void (*free_params)(void *);
	void *params;
	PlatRw lock; /* held while the result is made */
} WholeCtx;

static void params_free(WholeCtx *c) {
	if (!c->params) return;
	if (c->free_params) c->free_params(c->params);
	xfree(c->params);
	c->params = NULL;
}

static void whole_free(void *p) {
	WholeCtx *c = p;
	params_free(c);
	surface_free(&c->s);
	xfree(c);
}

/* The first to come makes it, whether the job or a reader: nobody waits for a job that has no thread yet. */
static void whole_run(TileRecipe *r) {
	WholeCtx *c = r->ctx;
	plat_rw_exclusive(&c->lock);
	if (r->pending) {
		PC_ZONE_BEGIN("defer.whole", CAT_WORKER);
		int depth = par_nested_suspend(); /* a reader's tile lets its loops run on one thread only */
		c->fn(&c->s, c->params);
		par_nested_resume(depth);
		params_free(c);
		plat_barrier();
		r->pending = 0;
		PC_ZONE_END();
	}
	plat_rw_exclusive_done(&c->lock);
}

typedef struct { TileRecipe *r; Surface keep; } WholeJob;
static volatile long g_jobs;
bool defer_whole_busy(void) { return g_jobs > 0; }

static volatile long g_failed;
void defer_whole_failed(void) { plat_xchg(&g_failed, 1); }
bool defer_whole_take_failure(void) { return plat_xchg(&g_failed, 0) != 0; }

static void whole_tile(void *vp, int tx, int ty, uint8_t *out) {
	TileRecipe *r = vp; /* itself: it knows whether it is pending */
	if (r->pending) whole_run(r);
	surface_tile_copy(&((WholeCtx *)r->ctx)->s, tx, ty, out);
}

/* False once undo, a close or the next preview has let go of every tile. */
static bool wanted(const Surface *keep) {
	if (keep->slot_refs && *keep->slot_refs > 1) return true;
	for (int i = 0; i < keep->cap; i++) if (keep->slots[i].t && keep->slots[i].t->refs > 1) return true;
	return false;
}

static void whole_job(void *vp, int i) {
	(void)i;
	WholeJob *j = vp;
	if (wanted(&j->keep)) {
		whole_run(j->r);
		if (wanted(&j->keep)) defer_fill(&j->keep);
	}
	surface_free(&j->keep);
	tile_recipe_release(j->r);
	xfree(j);
	plat_dec(&g_jobs);
	defer_fill_resume();
}

void surface_defer_whole(Surface *s, Rect area, const WholeOp *op) {
	PC_ZONE_BEGIN("defer.whole_op", CAT_CPU);
	WholeCtx *c = xcalloc(1, sizeof *c);
	surface_clone(&c->s, s);
	c->fn = op->fn; c->free_params = op->free_params;
	c->params = xmalloc(op->psize ? op->psize : 1);
	if (op->psize) memcpy(c->params, op->params, op->psize);
	TileRecipe *r = tile_recipe_new(whole_tile, whole_free, c, false);
	r->fn_self = true;
	r->pending = 1;
	Surface out;
	surface_init(&out, s->fmt, s->def);
	size_t bytes = surface_tile_bytes(s);
	for (int i = 0; i < s->cap; i++) {
		TileSlot e = s->slots[i];
		if (!e.t) continue;
		Tile *t = e.t;
		if (rect_is_empty(rect_isect(tile_rect(e.x, e.y), area))) tile_retain(t); else t = tile_new_deferred(bytes, r, e.x, e.y);
		surface_put_tile(&out, e.x, e.y, t);
	}
	if (op->all_tiles)
		for (int ty = tile_of(area.y0); ty <= tile_of(area.y1 - 1); ty++)
			for (int tx = tile_of(area.x0); tx <= tile_of(area.x1 - 1); tx++)
				if (!surface_tile_get(&out, tx, ty)) surface_put_tile(&out, tx, ty, tile_new_deferred(bytes, r, tx, ty));
	surface_defer_from(&out, s, 1.0, 1.0);
	out.slack = SLACK_UNKNOWN;
	surface_free(s);
	*s = out;
	WholeJob *j = xcalloc(1, sizeof *j);
	j->r = r; /* the reference tile_recipe_new gave */
	surface_clone(&j->keep, s);
	plat_inc(&g_jobs);
	(void)job_submit(&(JobDesc){ .prio = JOB_PRIO_REFINE, .n = 1, .fn = whole_job, .ctx = j }); /* the tiles know when it is done */
	PC_ZONE_END();
}

/* What s reads is still being made as a whole: whoever computes one of out's tiles would wait for all of it. */
void surface_defer_over(Surface *out, const Surface *s) {
	if (!s->may_defer || g_jobs == 0) return;
	TileRecipe *on = NULL;
	for (int i = 0; i < s->cap && !on; i++) if (s->slots[i].t) on = tile_recipe_pending(s->slots[i].t);
	if (!on) return;
	for (int i = 0; i < out->cap; i++) {
		TileRecipe *r = out->slots[i].t ? out->slots[i].t->recipe : NULL;
		if (!r || r == on || r->over || r->pending) continue;
		plat_inc(&on->refs);
		r->over = on;
	}
	tile_recipe_release(on);
}
