/* The small copy of a tile for zoomed-out views (spill.h, tile_mini). */
#define PC_MEM_TAG MEM_TILE
#include "spill.h"
#include "plat.h"
#include "job.h"
#include "raster.h"
#include "trace/trace.h"
#include <string.h>

enum { SIDE = MINI_STEP * MINI };
static PlatRw g_install; /* a pointer swap long */
static PlatRw g_refine;  /* one small copy long */

static size_t mini_bytes(const Tile *t) { return t->len / (SIDE * SIDE) * (MINI * MINI); }
static bool has_mini_size(const Tile *t) { return t->len % (SIDE * SIDE) == 0; }

/* Takes b. The first one stays: others may be reading it. */
static void install(Tile *t, uint8_t *b, bool real) {
	plat_rw_exclusive(&g_install);
	bool mine = !t->mini;
	if (mine) { t->mini_real = real; plat_barrier(); t->mini = b; }
	plat_rw_exclusive_done(&g_install);
	if (mine) spill_account_external((int64_t)mini_bytes(t)); else pc_free(b);
}

static void sample(const Tile *t, const uint8_t *data, uint8_t *b) {
	size_t bpp = t->len / (SIDE * SIDE);
	if (t->mini_how == MINI_AVERAGE) { tile_downsample_rgba8(data, b, 2); return; }
	for (int y = 0; y < MINI; y++) {
		const uint8_t *s = data + (size_t)y * MINI_STEP * SIDE * bpp;
		if (bpp == 4) for (int x = 0; x < MINI; x++, b += 4) memcpy(b, s + (size_t)x * MINI_STEP * 4, 4);
		else for (int x = 0; x < MINI; x++, b += bpp) memcpy(b, s + (size_t)x * MINI_STEP * bpp, bpp);
	}
}

void tile_mini_keep(Tile *t, const uint8_t *data) {
	if (t->mini || t->mini_how == MINI_UNKNOWN || !has_mini_size(t)) return;
	uint8_t *b = pc_alloc(mini_bytes(t), MEM_TILE);
	sample(t, data, b);
	install(t, b, true);
}

static volatile int64_t g_refined;
int64_t tile_mini_refined(void) { return g_refined; }

void tile_mini_give(Tile *t, uint8_t *b) { install(t, b, false); }

void tile_mini_refine(Tile *t, const uint8_t *data, bool count) {
	if (!t->mini || t->mini_real) return;
	uint8_t *b = pc_alloc(mini_bytes(t), MEM_TILE);
	sample(t, data, b);
	plat_rw_exclusive(&g_refine);
	bool same = t->mini_real || memcmp(b, t->mini, mini_bytes(t)) == 0;
	if (!same) memcpy(t->mini, b, mini_bytes(t));
	t->mini_real = 1;
	plat_rw_exclusive_done(&g_refine);
	pc_free(b);
	if (count && !same) plat_add64(&g_refined, 1);
}

void tile_mini_drop(Tile *t) {
	if (!t->mini) return;
	pc_free(t->mini);
	t->mini = NULL;
	t->mini_real = 0;
	spill_account_external(-(int64_t)mini_bytes(t));
}

/* The recipe, held: another thread may be computing the tile and letting go of it. NULL also while it does. */
static TileRecipe *hold_recipe(Tile *t) {
	if (!t->recipe || t->data || !plat_rw_try_exclusive(&t->lock)) return NULL;
	TileRecipe *r = t->data ? NULL : t->recipe;
	if (r) plat_inc(&r->refs);
	plat_rw_exclusive_done(&t->lock);
	return r;
}

TileRecipe *tile_recipe_pending(Tile *t) {
	if (!tile_is_deferred(t)) return NULL;
	TileRecipe *r = hold_recipe(t);
	TileRecipe *on = !r ? NULL : r->pending ? r : r->over && r->over->pending ? r->over : NULL;
	if (on && on != r) plat_inc(&on->refs);
	if (r && on != r) tile_recipe_release(r);
	return on;
}

bool tile_waits_whole(Tile *t) {
	TileRecipe *r = tile_recipe_pending(t);
	tile_recipe_release(r);
	return r != NULL;
}

const uint8_t *tile_mini(Tile *t) {
	if (t->mini) return t->mini;
	uint8_t *b = pc_alloc(mini_bytes(t), MEM_TILE);
	TileRecipe *r = hold_recipe(t);
	bool ok = false;
	if (r && r->mini) {
		par_serial_nested_begin();
		ok = r->mini(r->ctx, t->rx, t->ry, b);
		par_serial_nested_end();
	}
	tile_recipe_release(r);
	if (t->data) ok = false; /* computed meanwhile */
	bool real = !ok;
	if (real) {
		bool pinned;
		const uint8_t *p = tile_peek_ro(t, &pinned);
		sample(t, p, b);
		if (pinned) tile_unpin(t);
	}
	install(t, b, real);
	plat_barrier();
	if (!real && t->data) { /* computed after the look above: nobody else would make it the tile's own */
		tile_mini_refine(t, tile_pin(t), true);
		tile_unpin(t);
	}
	return t->mini;
}

void tile_mini_refine_only(Tile *t) {
	if (!t->mini || t->mini_real) return;
	TileRecipe *r = hold_recipe(t);
	if (!r) return;
	uint8_t *d = tile_recipe_bytes(r, t);
	tile_mini_refine(t, d, r->rough != ROUGH_OWN);
	tile_recipe_bytes_free(d, t);
	tile_recipe_release(r);
}

bool tile_mini_waits(Tile *t) {
	if (t->mini || !tile_is_deferred(t)) return false;
	TileRecipe *r = hold_recipe(t);
	if (!r) return tile_is_deferred(t); /* being computed */
	bool waits = !r->mini || r->pending || (r->over && r->over->pending);
	tile_recipe_release(r);
	return waits;
}
