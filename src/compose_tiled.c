/* The canvas of a document too large to keep whole at the level shown: only the tiles in view are composed,
 * into the tile cache (compose_tree.c). */
#define PC_MEM_TAG MEM_CACHE
#include "compose.h"
#include "job.h"
#include "plat.h"
#include "trace/trace.h"
#include <math.h>
#include <string.h>

enum { TILED_MAX = 480, TILED_BATCH = 24 }; /* under the tile cache's slots */
typedef struct { int tx, ty, slot; uint8_t *buf; } LevelTile;
typedef struct { CompCache *c; const Document *d; int L; LevelTile *t; } TiledJob;

static void tiled_worker(void *vp, int i) {
	const TiledJob *j = vp;
	LevelTile *t = &j->t[i];
	if (t->buf) cache_compose_level_tile(j->c, j->d, t->tx, t->ty, j->L, t->buf, TILE_SIZE);
}

/* Leaves out the tiles whose layers still have pixels to compute: the canvas keeps its old picture there. */
static int tiled_ready(CompCache *c, const Document *d, int L, LevelTile *v, int n) {
	int span = 1 << L, m = 0;
	uint32_t *idx = pc_alloc(sizeof(uint32_t) * (size_t)n * (size_t)span * (size_t)span, MEM_SCRATCH);
	for (int i = 0; i < n; i++)
		for (int y = v[i].ty << L; y < imin((v[i].ty + 1) << L, c->th); y++)
			for (int x = v[i].tx << L; x < imin((v[i].tx + 1) << L, c->tw); x++) idx[m++] = (uint32_t)(y * c->tw + x);
	int ready = compose_ready_tiles(d, idx, m, c->tw, L > 0 ? 1 << (L - 1) : 1, 6.0);
	for (int k = ready; k < m; k++) {
		int tx = (int)idx[k] % c->tw >> L, ty = (int)idx[k] / c->tw >> L;
		for (int i = 0; i < n; i++)
			if (v[i].tx == tx && v[i].ty == ty) { memmove(v + i, v + i + 1, sizeof *v * (size_t)(--n - i)); break; }
	}
	pc_free(idx);
	return n;
}

Rect cache_update_tiled(CompCache *c, const Document *d, int L) {
	Rect vis = rect_isect(c->view_rect, rect_make(0, 0, c->w, c->h));
	/* nothing on screen (no view yet, headless): compose nothing; a whole giant document at a fine
	 * level would only churn the LRU */
	if (rect_is_empty(vis)) return vis;
	int m = (1 << L) - 1;
	Rect lr = rect_isect(rect_make(vis.x0 >> L, vis.y0 >> L, (vis.x1 + m) >> L, (vis.y1 + m) >> L), rect_make(0, 0, c->lw[L], c->lh[L]));
	if (rect_is_empty(lr)) return lr;
	PC_ZONE_BEGIN("compose.tiled", CAT_CPU);
	LevelTile *v = pc_alloc(sizeof *v * TILED_MAX, MEM_SCRATCH);
	int n = 0;
	bool missed = false;
	for (int ty = tile_of(lr.y0); ty <= tile_of(lr.y1 - 1); ty++)
		for (int tx = tile_of(lr.x0); tx <= tile_of(lr.x1 - 1); tx++) {
			if (cache_has_tile(c, L, tx, ty)) continue;
			if (n < TILED_MAX) v[n++] = (LevelTile){ tx, ty, -1, NULL }; else missed = true;
		}
	bool sliced = c->slice_ms > 0.0f && !c->edit_active;
	if (sliced && n) {
		int all = n;
		n = tiled_ready(c, d, L, v, n);
		if (n < all) missed = c->slice_pending = true;
	}
	uint64_t t0 = plat_ticks(), budget = (uint64_t)(fmax(32.0, c->slice_ms * 4.0) * (double)plat_tick_freq() / 1000.0);
	Rect changed = { 0, 0, 0, 0 };
	for (int at = 0; at < n; at += TILED_BATCH) {
		if (sliced && at && plat_ticks() - t0 >= budget) { missed = c->slice_pending = true; break; }
		int k = imin(TILED_BATCH, n - at);
		for (int i = at; i < at + k; i++) {
			v[i].buf = comp_tile_cache_put_pin(c, L, v[i].tx, v[i].ty, &v[i].slot);
			if (!v[i].buf) { missed = true; continue; } /* every slot pinned: this tile is not composed */
			changed = rect_union(changed, rect_make((v[i].tx * TILE_SIZE) << L, (v[i].ty * TILE_SIZE) << L, ((v[i].tx + 1) * TILE_SIZE) << L, ((v[i].ty + 1) * TILE_SIZE) << L));
		}
		TiledJob j = { c, d, L, v + at };
		par_for(k, tiled_worker, &j);
		for (int i = at; i < at + k; i++) if (v[i].buf) comp_tile_cache_unpin(c, v[i].slot);
	}
	/* a tile that was not composed stays dirty, so the next update composes it */
	for (int ty = tile_of(vis.y0); ty <= tile_of(vis.y1 - 1) && !missed; ty++)
		for (int tx = tile_of(vis.x0); tx <= tile_of(vis.x1 - 1); tx++) c->dirty[ty * c->tw + tx] = 0;
	if (!rect_is_empty(changed)) c->generation++;
	PC_ZONE_NOTE("%d tiles at level %d", n, L);
	pc_free(v);
	PC_ZONE_END();
	return rect_isect(changed, rect_make(0, 0, c->w, c->h));
}
