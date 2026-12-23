/* Which tiles of the canvas can be composed now (compose.h): a command may have left the pixels a tile
 * needs still to be computed (raster_defer.h). Drawing it anyway would hold the frame for as long as
 * that takes, so the canvas keeps showing what it has there and the tile comes a frame or two later. */
#define PC_MEM_TAG MEM_SCRATCH
#include "compose.h"
#include "raster_defer.h"
#include "doc_recipe.h"
#include "compose_gpu_recipe.h"
#include "plat.h"
#include "trace/trace.h"

enum { WAIT_MAX = 8192 };
typedef struct { Tile *t[WAIT_MAX]; int n; bool full; } Waits;

static void need(Waits *w, const Surface *s, int ox, int oy, Rect r, int step) {
	if (!s->may_defer) return;
	r = rect_make(r.x0 - ox, r.y0 - oy, r.x1 - ox, r.y1 - oy);
	for (int ty = tile_of(r.y0); ty <= tile_of(r.y1 - 1); ty++)
		for (int tx = tile_of(r.x0); tx <= tile_of(r.x1 - 1); tx++) {
			Tile *t = surface_tile_get(s, tx, ty);
			if (!t || !tile_is_deferred(t) || (step % MINI_STEP == 0 && !tile_mini_waits(t))) continue;
			if (w->n < WAIT_MAX) w->t[w->n++] = t; else w->full = true;
		}
}

bool compose_layer_approx_ok(const Layer *l, int step) {
	if (step < GPU_RECIPE_MIN_STEP || !l->pixels.may_defer || l->kind == LAYER_GROUP || l->kind == LAYER_ADJUSTMENT) return false;
	PixelFormat f = l->pixels.fmt;
	return f.mode == MODE_RGB && f.sample == SAMPLE_U8 && f.alpha && l->pixels.def[3] == 0.0f;
}

bool compose_layer_tile_waits(const Layer *l, int tx, int ty) {
	int x0 = tx * TILE_SIZE - l->ox, y0 = ty * TILE_SIZE - l->oy;
	for (int sy = tile_of(y0); sy <= tile_of(y0 + TILE_SIZE - 1); sy++)
		for (int sx = tile_of(x0); sx <= tile_of(x0 + TILE_SIZE - 1); sx++) {
			Tile *t = surface_tile_get(&l->pixels, sx, sy);
			if (t && tile_is_deferred(t) && !tile_recipe_is_cheap(t)) return true;
		}
	return false;
}

/* how the card gets a layer's pixels: from their tiles or small copies, or from its recipe */
enum { CARD_NO, CARD_TILES, CARD_RECIPE };
static uint8_t card_way(const Layer *l, int step) {
	if (!compose_layer_approx_ok(l, step)) return CARD_TILES;
	LayerRecipe *r = layer_recipe_hold(l);
	bool waits = r && (!r->brief || layer_pixels_wait(l));
	layer_recipe_release(r);
	return waits ? CARD_RECIPE : CARD_TILES;
}

/* The card takes small copies of these formats only (tile_bytes, collect_mip); of the others it needs whole tiles. */
static int card_step(const Surface *s, int step) {
	PixelFormat f = s->fmt;
	return f.sample == SAMPLE_U8 && (f.mode == MODE_RGB ? f.alpha : f.mode == MODE_GRAYSCALE && !f.alpha) ? step : 1;
}

static bool fx_defer(const Layer *l) {
	if (!l->fx || !l->fx->on || !l->fx_stack) return false;
	for (int k = 0; k < l->fx_stack->next + l->fx_stack->nover; k++)
		if ((k < l->fx_stack->next ? &l->fx_stack->ext[k] : &l->fx_stack->over[k - l->fx_stack->next])->pixels.may_defer) return true;
	return false;
}

typedef struct { int idx; uint8_t card; } ReadyLayer;

static void needs_of(Waits *w, const Document *d, int idx, int tw, int step, const ReadyLayer *rl, int nrl) {
	Rect r = tile_rect(idx % tw, idx / tw);
	w->n = 0;
	for (int k = 0; k < nrl; k++) {
		const Layer *l = d->layers[rl[k].idx];
		uint8_t c = rl[k].card;
		if (c != CARD_RECIPE) need(w, &l->pixels, l->ox, l->oy, r, c ? card_step(&l->pixels, step) : step);
		if (l->has_mask) need(w, &l->mask, l->ox, l->oy, r, c ? card_step(&l->mask, step) : step);
		if (c && fx_defer(l)) for (int e = 0; e < l->fx_stack->next + l->fx_stack->nover; e++) {
			const FxPlane *p = e < l->fx_stack->next ? &l->fx_stack->ext[e] : &l->fx_stack->over[e - l->fx_stack->next];
			if (!p->no_pixels) need(w, &p->pixels, l->ox, l->oy, r, card_step(&p->pixels, step));
		}
	}
}

static bool waits_maybe(const Layer *l, bool gpu) { return l->visible && (l->pixels.may_defer || l->mask.may_defer || (gpu && fx_defer(l))); }

/* idx: canvas tiles, tw per row, most wanted first; step: the canvas reads one pixel in step x step. Moves the ones that can be drawn to the front,
 * keeping their order, and returns how many they are. */
static int ready_tiles(const Document *d, uint32_t *idx, int n, int tw, int step, double wait_ms, bool gpu) {
	if (n <= 0) return n;
	int nrl = 0;
	for (int i = 0; i < d->nlayers; i++)
		if (waits_maybe(d->layers[i], gpu)) nrl++;
	if (!nrl) return n;
	PC_ZONE_BEGIN("compose.ready", CAT_UI);
	ReadyLayer *rl = pc_alloc(sizeof *rl * (size_t)nrl, MEM_SCRATCH);
	for (int i = 0, k = 0; i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		if (waits_maybe(l, gpu))
			rl[k++] = (ReadyLayer){ i, gpu ? card_way(l, step) : CARD_NO };
	}
	Waits *w = pc_alloc(sizeof *w, MEM_SCRATCH);
	Tile **quick = pc_alloc(sizeof(Tile *) * WAIT_MAX, MEM_SCRATCH), **slow = pc_alloc(sizeof(Tile *) * WAIT_MAX, MEM_SCRATCH);
	int nq = 0, ns = 0;
	w->full = false;
	uint64_t begun = plat_ticks(), room = (uint64_t)(fmax(wait_ms, 1.0) * (double)plat_tick_freq() / 1000.0);
	for (int i = 0; i < n; i++) {
		if (i % 4 == 0 && i) { /* a few at a time: the whole view at once took longer than a frame, and with little memory the first were gone before the last were made */
			tiles_realize(quick, nq); /* about as fast as reading them */
			nq = 0;
			if (plat_ticks() - begun > room) { n = i; break; }
		}
		needs_of(w, d, (int)idx[i], tw, step, rl, nrl);
		for (int k = 0; k < w->n; k++) {
			bool cheap = tile_recipe_is_cheap(w->t[k]);
			if (cheap && nq < WAIT_MAX) quick[nq++] = w->t[k];
			else if (!cheap && ns < WAIT_MAX) slow[ns++] = w->t[k];
		}
	}
	tiles_realize(quick, nq);
	uint64_t t0 = plat_ticks(), end = t0 + (uint64_t)(wait_ms * (double)plat_tick_freq() / 1000.0);
	int left = ns;
	if (ns && wait_ms <= 0.0 && defer_ahead_paused()) left = ns;
	else if (ns) {
		defer_fill_first(slow, ns);
		while (left > 0 && plat_ticks() < end) {
			left = 0;
			for (int i = 0; i < ns; i++) left += tile_is_deferred(slow[i]);
			if (left) plat_sleep_fine(0.2);
		}
	}
	int ready = n;
	if (left) {
		uint32_t *late = pc_alloc(sizeof(uint32_t) * (size_t)n, MEM_SCRATCH);
		int nl = 0;
		ready = 0;
		for (int i = 0; i < n; i++) {
			needs_of(w, d, (int)idx[i], tw, step, rl, nrl);
			if (w->n) late[nl++] = idx[i]; else idx[ready++] = idx[i];
		}
		for (int i = 0; i < nl; i++) idx[ready + i] = late[i];
		pc_free(late);
	}
	pc_free(slow); pc_free(quick); pc_free(w); pc_free(rl);
	PC_ZONE_NOTE("%d of %d tiles ready, %d quick, %d slow, %d def_layers", ready, n, nq, ns, nrl);
	PC_ZONE_END();
	return ready;
}

int compose_ready_tiles(const Document *d, uint32_t *idx, int n, int tw, int step, double wait_ms) { return ready_tiles(d, idx, n, tw, step, wait_ms, false); }
int compose_ready_tiles_gpu(const Document *d, uint32_t *idx, int n, int tw, int step, double wait_ms) { return ready_tiles(d, idx, n, tw, step, wait_ms, true); }

/* The same for a list cache_update is about to compose: the tiles that wait stay dirty. False: none is ready. */
bool cache_keep_ready(CompCache *c, const Document *d, int *list, int *count, int *in_view, int L) {
	if (!c->progressive || c->slice_ms <= 0.0f || c->edit_active) return true;
	int ready = compose_ready_tiles(d, (uint32_t *)list, *count, c->tw, L > 0 && c->dense_from > 0 ? 1 << (L - 1) : 1 << L, 6.0);
	if (ready == *count) return true;
	c->slice_pending = true;
	for (int i = ready; i < *count; i++) c->dirty[list[i]] = 1;
	*count = ready;
	*in_view = imin(*in_view, ready);
	return ready > 0;
}
