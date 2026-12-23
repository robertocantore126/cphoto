/* Documents that do not fit on the card: the lower layers of a tile come from the processor as one picture, the upper ones
 * are on the card (GPU_ROUTE_PARTIAL). For a change below that line the picture had to be made again at every step of a
 * slider, 150 to 400 ms with 7,900 layers. Here the line moves down to the edited layer, tile by tile: what is below it is
 * drawn once, the layers from there up go to the card. That costs 200 to 500 ms the first time, so it is done ahead, while
 * nothing else is asked for, for the layer that is selected (compose_gpu_warm); without that, once the old way has cost as much. */
#define PC_MEM_TAG MEM_CACHE
#include "compose_gpu_int.h"
#include "compose_gpu_thread.h"
#include "doc.h"
#include "job.h"
#include "plat.h"
#include "trace/trace.h"

void gpu_split_reset(GpuSplit *s) { memset(s, 0, sizeof *s); s->edit_hi = s->hi = s->paid_hi = s->warm_li = -1; }
void compose_gpu_note_todo(CompGpu *cg, int ntiles) { if (cg) cg->split.todo = ntiles; }

/* The first layer of root k, or of the one below that it is clipped to. */
static int root_start(const CompGpu *cg, const Document *d, int k) {
	int rk0 = cg->tree.kid_start[0];
	for (; k > 0; k--) { if (!d->layers[cg->tree.kid_list[rk0 + k]]->clipped) return cg->tree.kid_list[rk0 + k - 1] + 1; }
	return 0;
}

/* What changed since the last time: from which root on, and where the layers below it end. */
void gpu_track_changes(CompGpu *cg, const Document *d, int tw) {
	int n = d->nlayers;
	cg->cp_tw = tw;
	gpu_cp_update_prefix_fp(d, &cg->tree, &cg->prefix_fp, &cg->prefix_fp_cap);
	cg->last_changed_k = -1;
	if (!cg->cp_cache || n < 16) { cg->split.edit_hi = -1; cg->prev_nroots = 0; return; }
	int rk0 = cg->tree.kid_start[0], nroots = cg->tree.kid_start[1] - rk0, changed_k = -1;
	cg->prev_root_fp = (uint64_t *)grow_cache_buf(cg->prev_root_fp, &cg->prev_root_cap, nroots, 64, sizeof(uint64_t), cg->prev_nroots);
	for (int k = 0; k < nroots; k++) {
		int r_hi = cg->tree.kid_list[rk0 + k], prev_hi = k > 0 ? cg->tree.kid_list[rk0 + k - 1] : -1;
		uint64_t rfp = cg->prefix_fp[r_hi] ^ (prev_hi >= 0 ? cg->prefix_fp[prev_hi] : 0xCBF29CE484222325ULL);
		if (changed_k < 0 && cg->prev_nroots > 0 && (k >= cg->prev_nroots || cg->prev_root_fp[k] != rfp)) changed_k = k;
		cg->prev_root_fp[k] = rfp;
	}
	cg->last_changed_k = changed_k; cg->prev_nroots = nroots;
	if (changed_k >= 0) cg->split.edit_hi = root_start(cg, d, changed_k);
	if (cg->split.edit_hi >= n || (cg->split.edit_hi >= 0 && d->layers[cg->split.edit_hi]->clipped)) cg->split.edit_hi = -1;
}

/* How much of the card an edit may take. */
static uint64_t split_room(uint64_t vram_bytes) {
	uint64_t pool = (uint64_t)plat_gpu_res_max_slots() * TILE_SIZE * TILE_SIZE * 4ULL, ram = plat_physical_memory();
	uint64_t room = vram_bytes < pool ? vram_bytes : pool; /* a quarter of it, but no more than a twentieth of the memory: the driver keeps a copy */
	return ram && ram / 20 < room / 4 ? ram / 20 : room / 4;
}

/* Bytes on the card to draw ntodo tiles like these from layer lo up to hi. */
static uint64_t split_cost(const Document *d, int lo, int hi, const uint32_t *tiles, int nt, int tw, int ntodo, int step) {
	if (nt <= 0 || tw <= 0) return 0;
	Rect box = { 0, 0, 0, 0 };
	for (int i = 0; i < nt; i++) box = rect_union(box, rect_xywh((int)(tiles[i] % (uint32_t)tw), (int)(tiles[i] / (uint32_t)tw), 1, 1));
	double seen = 0;
	for (int i = lo; i < hi && i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		if (!l->visible || l->pixels.count == 0) continue;
		Rect b = surface_tile_bounds(&l->pixels);
		b = rect_isect(rect_make(tile_of(b.x0 + l->ox), tile_of(b.y0 + l->oy), tile_of(b.x1 + l->ox - 1) + 1, tile_of(b.y1 + l->oy - 1) + 1), box);
		if (!rect_is_empty(b)) seen += (double)rect_w(b) * rect_h(b);
	}
	double per = seen / ((double)rect_w(box) * rect_h(box)); /* layers in one tile */
	return (uint64_t)(per * ntodo * TILE_SIZE * TILE_SIZE * 4.0 / (step > 1 ? 4.0 : 1.0)); /* masks and effects are not made smaller */
}

static uint64_t below(const CompGpu *cg, int hi) { return hi > 0 ? cg->prefix_fp[hi - 1] : 1ULL; }

static int find_tile(const GpuSplit *s, uint32_t tile, int step) {
	for (int i = 0; i < s->ntile; i++) if (s->tile[i] == tile && s->step[i] == (uint8_t)step) return i;
	return -1;
}
static bool prepared(const GpuSplit *s, uint32_t tile, int step) { int i = find_tile(s, tile, step); return i >= 0 && s->ready[i]; }

static void note_tile(GpuSplit *s, uint32_t tile, int step, bool ready) {
	int i = find_tile(s, tile, step);
	if (i < 0) {
		if (s->ntile < SPLIT_MAX_TILES) i = s->ntile++;
		else { for (i = 0; i < s->ntile && s->ready[i]; i++) { } if (!ready || i == s->ntile) return; }
		s->tile[i] = tile; s->step[i] = (uint8_t)step; s->ready[i] = 0;
	}
	if (ready) s->ready[i] = 1;
}

/* These tiles were drawn the old way. A tile drawn once is not an edit: it may just have come on screen. */
void gpu_split_paid(CompGpu *cg, const uint32_t *tiles, int nt, int step, double ms) {
	int again = 0;
	for (int i = 0; i < nt; i++) { again += find_tile(&cg->split, tiles[i], step) >= 0; note_tile(&cg->split, tiles[i], step, false); }
	cg->split.paid_ms += ms * again / nt;
}

static void set_split(CompGpu *cg, int hi, bool now) {
	GpuSplit *s = &cg->split;
	if (!s->on || s->hi != hi || s->fp != below(cg, hi)) memset(s->ready, 0, sizeof s->ready);
	s->on = true; s->hi = hi; s->fp = below(cg, hi); s->now = now;
}

/* From which layer on these tiles are drawn on the card. */
enum { WORTH = 6 }; /* it holds up the change that does it, and changes cost little with the sections kept (compose_below.c) */
int gpu_split_at(CompGpu *cg, const Document *d, const uint32_t *tiles, int nt, int step, bool changed) {
	GpuSplit *s = &cg->split;
	if (cg->route != GPU_ROUTE_PARTIAL) { s->on = false; return 0; }
	int end = cg->prefix_end;
	if (s->on && (s->hi > end || s->hi >= d->nlayers || (s->hi > 0 && d->layers[s->hi]->clipped) || s->fp != below(cg, s->hi))) s->on = false;
	uint64_t room = split_room(cg->vram_bytes);
	if (s->warm_li >= 0) {
		int k = cg->tree.kid_start[0]; while (k + 1 < cg->tree.kid_start[1] && cg->tree.kid_list[k] < s->warm_li) k++;
		int hi = root_start(cg, d, k - cg->tree.kid_start[0]);
		if (hi > end) hi = end; /* what is above the line is on the card, unless it had to go */
		if (s->on && s->hi == hi) return hi;
		if (hi < end && split_cost(d, hi, end, tiles, nt, cg->cp_tw, imax(s->todo, nt), step) > room) { s->warm_li = -1; return end; }
		set_split(cg, hi, false);
		return hi;
	}
	if (changed && s->edit_hi >= 0 && s->edit_hi < end && !(s->on && s->hi <= s->edit_hi && s->now)) {
		if (s->paid_hi != s->edit_hi) { s->paid_hi = s->edit_hi; s->paid_ms = 0; if (!s->on) s->ntile = 0; }
		else if (s->paid_ms > 0) { /* a megabyte takes about a millisecond */
			int hi = s->on && s->hi <= s->edit_hi ? s->hi : s->edit_hi;
			uint64_t cost = split_cost(d, hi, end, tiles, nt, cg->cp_tw, imax(s->todo, nt), step);
			if (cost <= room && s->paid_ms * 1048576.0 > WORTH * (double)cost) set_split(cg, hi, true);
		}
	}
	if (!s->on || (s->edit_hi >= 0 && s->edit_hi < s->hi)) return end;
	for (int i = 0; i < nt; i++) { int k = find_tile(s, tiles[i], step); if (k < 0 || !(s->ready[k] || s->now)) return end; }
	return s->hi;
}

/* Gets tiles that are on screen ready for changes of the layer, by drawing them the way they will be drawn then: the
 * picture does not change. Until something else is asked for. */
void compose_gpu_warm(CompGpu *cg, const Document *d, int li, const uint32_t *tiles, int nt, int step) {
	if (!cg || li < 0 || li >= d->nlayers || nt <= 0 || cg->route != GPU_ROUTE_PARTIAL || cg->route_step != step) return;
	GpuSplit *s = &cg->split;
	PC_ZONE_BEGIN("gpu.warm", CAT_WORKER);
	s->todo = nt;
	for (int i = 0; i < nt && !compose_gpu_thread_cancelled(); i++) {
		bool current = cg->frame_key != 0 && cg->batch_dirty_gen == cg->frame_key && cg->batch_nlayers == d->nlayers;
		if (i > 0 && current && s->on && prepared(s, tiles[i], step)) continue;
		s->warm_li = li;
		bool ok = compose_gpu_sync_view(cg, NULL, d, &tiles[i], 1, step) && s->warm_li >= 0;
		s->warm_li = -1;
		if (!ok || !s->on || compose_gpu_thread_cancelled()) break;
		note_tile(s, tiles[i], step, true);
	}
	PC_ZONE_END();
}

void gpu_plan_checkpoints(CompGpu *cg, const Document *d, int from) {
	int n = d->nlayers;
	cg->split.plan_from = from;
	cg->part_fp = (from > 0 && from <= n) ? cg->prefix_fp[from - 1] : 0ULL;
	cg->ncps = 0; cg->dyn_hi = cg->split.edit_hi > from ? cg->split.edit_hi : 0;
	if (!cg->cp_cache || n < 16) return;
	if (cg->dyn_hi) cg->dyn_fp = cg->prefix_fp[cg->dyn_hi - 1];
	int rk0 = cg->tree.kid_start[0], nroots = cg->tree.kid_start[1] - rk0;
	int want = imin(CG_MAX_CPS, (n - from) / 48), prev_cp = from;
	for (int c = 0; c < want; c++) {
		int tgt = from + ((c + 1) * (n - from)) / (want + 1), best = -1;
		for (int k = 1; k < nroots; k++) {
			int st = cg->tree.kid_list[rk0 + k - 1] + 1;
			if (st > prev_cp && st < n && !d->layers[st]->clipped) { best = st; if (st >= tgt) break; }
		}
		if (best <= prev_cp || best >= n) break;
		cg->cp_hi[cg->ncps] = best; cg->cp_fp[cg->ncps] = cg->prefix_fp[best - 1]; cg->ncps++; prev_cp = best;
	}
}

/* Parallel pre-materialization of packed/spilled/deferred tiles before append_layer_list runs. */
enum { PREFETCH_MAX = 512, PREFETCH_HT = 1024 };

static void prefetch_add(const CompGpu *cg, Tile *t, int step, Tile **todo, int *ntodo, Tile **ht) {
	if (!t || *ntodo >= PREFETCH_MAX || t->data || t->is_uniform || t->packed) return;
	if (t->gpu_pool_id == cg->pool_id && t->gpu_seq == t->seq) return;
	if (tile_is_deferred(t) && (step >= GPU_RECIPE_MIN_STEP || (step >= MINI_STEP && !tile_recipe_is_cheap(t) && !tile_mini_waits(t)))) return;
	uint32_t h = (uint32_t)(((uintptr_t)t * 0x9E3779B97F4A7C15ULL) >> 22) & (PREFETCH_HT - 1u);
	while (ht[h]) { if (ht[h] == t) return; h = (h + 1u) & (PREFETCH_HT - 1u); }
	ht[h] = t;
	todo[(*ntodo)++] = t;
}

static void prefetch_surf(const CompGpu *cg, const Surface *s, int tx, int ty, int ox, int oy, int step, Tile **todo, int *ntodo, Tile **ht) {
	if (!s || s->count <= 0) return;
	if ((ox & 255) == 0 && (oy & 255) == 0) {
		prefetch_add(cg, surface_tile_get(s, tx - (ox >> 8), ty - (oy >> 8)), step, todo, ntodo, ht);
		return;
	}
	int x0 = tx * TILE_SIZE - ox, y0 = ty * TILE_SIZE - oy;
	int tx0 = floor_div(x0, TILE_SIZE), ty0 = floor_div(y0, TILE_SIZE);
	int tx1 = floor_div(x0 + TILE_SIZE - 1, TILE_SIZE), ty1 = floor_div(y0 + TILE_SIZE - 1, TILE_SIZE);
	for (int sy = ty0; sy <= ty1 && *ntodo < PREFETCH_MAX; sy++)
		for (int sx = tx0; sx <= tx1 && *ntodo < PREFETCH_MAX; sx++)
			prefetch_add(cg, surface_tile_get(s, sx, sy), step, todo, ntodo, ht);
}

static void prefetch_worker(void *ctx, int k) {
	Tile *t = ((Tile **)ctx)[k];
	if (compose_gpu_thread_cancelled() || t->data || t->is_uniform) return;
	tile_pin(t);
	tile_unpin(t);
}

void gpu_prefetch_tiles(CompGpu *cg, const Document *d, const uint32_t *dirty_tiles, int ndirty, int tw, int step, int hi, bool final_pass) {
	if (!cg || !d || ndirty <= 0 || ndirty > 64 || hi <= 0 || job_threads() <= 1) return;
	uint64_t need = 0ULL;
	int min_li = hi;
	for (int k = 0; k < ndirty; k++) {
		const TileSyncState *ts = &cg->tstate[k];
		if (ts->done || (!final_pass && ts->cur_li >= hi)) continue;
		need |= 1ULL << k;
		if (ts->cur_li < min_li) min_li = ts->cur_li;
	}
	if (!need) return;
	Tile *todo[PREFETCH_MAX];
	Tile *ht[PREFETCH_HT];
	memset(ht, 0, sizeof ht);
	int ntodo = 0;
	for (int i = min_li; i < hi && i < d->nlayers && ntodo < PREFETCH_MAX; i++) {
		uint64_t bits = cg->tree.layer_mask[i] & need;
		if (!bits) continue;
		const Layer *l = d->layers[i];
		if (!l->visible || l->kind == LAYER_ADJUSTMENT || l->kind == LAYER_FILL || compose_gpu_tf_hidden(l->id) || compose_gpu_tf_find(l->id)) continue;
		bool has_fx = l->fx && l->fx->on && l->opacity > 0.0f && l->fx_stack && (l->fx_stack->next + l->fx_stack->nover > 0);
		bool has_mask = l->has_mask && l->mask_enabled;
		bool want_px = l->kind != LAYER_GROUP && (step == 1 || (l->ox & 255) != 0 || (l->oy & 255) != 0);
		for (int k = 0; bits && k < ndirty && ntodo < PREFETCH_MAX; k++, bits >>= 1) {
			if (!(bits & 1ULL) || cg->tstate[k].cur_li > i) continue;
			int tx = (int)(dirty_tiles[k] % (uint32_t)tw), ty = (int)(dirty_tiles[k] / (uint32_t)tw);
			if (has_mask) prefetch_surf(cg, &l->mask, tx, ty, l->ox, l->oy, step, todo, &ntodo, ht);
			if (want_px) prefetch_surf(cg, &l->pixels, tx, ty, l->ox, l->oy, step, todo, &ntodo, ht);
			if (has_fx) {
				for (int f = 0; f < l->fx_stack->next; f++) prefetch_surf(cg, &l->fx_stack->ext[f].pixels, tx, ty, l->ox, l->oy, step, todo, &ntodo, ht);
				for (int f = 0; f < l->fx_stack->nover; f++) prefetch_surf(cg, &l->fx_stack->over[f].pixels, tx, ty, l->ox, l->oy, step, todo, &ntodo, ht);
			}
		}
	}
	if (ntodo >= 2 && !compose_gpu_thread_cancelled()) {
		PC_ZONE_BEGIN("gpu.prefetch_tiles", CAT_WORKER);
		par_for(ntodo, prefetch_worker, todo);
		PC_ZONE_END();
	}
}
