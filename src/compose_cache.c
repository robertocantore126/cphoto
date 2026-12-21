#define PC_MEM_TAG MEM_CACHE
#include "compose.h"
#include "plat.h"
#include "trace/trace.h"
#include <immintrin.h>
#include <string.h>
void cache_init(CompCache *c, int w, int h) {
	memset(c, 0, sizeof *c);
	c->w = w;
	c->h = h;
	int lw = w, lh = h;
	for (int k = 0; k < MIP_MAX; k++) {
		c->lw[k] = lw;
		c->lh[k] = lh;
		c->levels = k + 1;
		if (lw <= 1 && lh <= 1) break;
		lw = imax(1, (lw + 1) / 2);
		lh = imax(1, (lh + 1) / 2);
	}
	int dense_from = 0;
	{
		size_t used = 0;
		dense_from = c->levels - 1;
		for (int k = c->levels - 1; k >= 0; k--) {
			size_t need = (size_t)c->lw[k] * c->lh[k] * 4;
			if (k < c->levels - 1 && used + need > COMP_DENSE_BUDGET) break;
			used += need;
			dense_from = k;
		}
	}
	c->dense_from = dense_from;
	for (int k = dense_from; k < c->levels; k++) {
		size_t sz = (size_t)c->lw[k] * c->lh[k] * 4;
		c->lvl[k] = pc_calloc(1, sz, MEM_CACHE);
		spill_account_external((int64_t)sz);
	}
	c->tw = (w + TILE_SIZE - 1) / TILE_SIZE; c->th = (h + TILE_SIZE - 1) / TILE_SIZE;
	size_t nt = (size_t)c->tw * c->th;
	c->dirty = pc_alloc(nt, MEM_CACHE); c->gpu_dirty = pc_alloc(nt, MEM_CACHE); c->band_done = pc_calloc(nt, 1, MEM_CACHE);
	c->cell_dirty = pc_calloc(nt, sizeof(uint16_t), MEM_CACHE);
	c->list = pc_alloc(sizeof(int) * nt, MEM_CACHE); c->pending = pc_calloc(nt, 1, MEM_CACHE);
	if (dense_from > 0) c->bg_dirty = pc_calloc(nt, 1, MEM_CACHE);
	c->idx_dirty = true;
	tree_cache_init(&c->tree, tree_cache_default_budget());
	chunk_ctrl_init(&c->bg_chunk, 4, 1, 32);
	cache_invalidate_all(c);
}

void cache_free(CompCache *c) {
	cache_async_stop(c);
	cache_hist_free(c);
	cache_backdrop_end(c);
	tree_cache_free(&c->tree);
	comp_tile_cache_free(c);
	for (int k = 0; k < c->levels; k++) {
		if (c->lvl[k]) {
			spill_account_external(-(int64_t)((size_t)c->lw[k] * c->lh[k] * 4));
			xfree(c->lvl[k]);
		}
	}
	xfree(c->dirty); xfree(c->gpu_dirty); xfree(c->band_done); xfree(c->cell_dirty);
	xfree(c->list); xfree(c->pending); xfree(c->bg_dirty); xfree(c->idx_tiles);
	xfree(c->chunks); xfree(c->runs); xfree(c->id_snap);
	memset(c, 0, sizeof *c);
}

void cache_invalidate(CompCache *c, Rect r) {
	cache_async_wait(c);
	if (cache_skip_manual_inval()) return; else c->id_inval_calls++;
	r = rect_isect(r, rect_make(0, 0, c->w, c->h));
	if (rect_is_empty(r)) return;
	if (c->edit_active && c->idx_tiles && !c->idx_dirty) c->idx_edit_dirty = true;
	else c->idx_dirty = true;
	c->coarse_kept = false; /* a real change: its tiles may not wait */
	if (!c->edit_active) {
		tree_cache_inval_rect(&c->tree, r, TREE_TILE_FULL);
		tree_cache_inval_rect(&c->tree, r, TREE_TILE_CHUNK);
		if (c->nruns > 0) tree_cache_inval_rect(&c->tree, r, TREE_TILE_RUN);
		if (c->split_valid) { tree_cache_inval_rect(&c->tree, r, TREE_TILE_BELOW); tree_cache_inval_rect(&c->tree, r, TREE_TILE_ABOVE); }
	} else { tree_cache_inval_chunks_above(&c->tree, c->edit_lo, r); if (c->nruns > 0) tree_cache_inval_rect(&c->tree, r, TREE_TILE_RUN); }
	comp_tile_cache_inval(c, r);
	cache_mark_cell_dirty(c, r); c->gpu_dirty_gen++;
	for (int ty = tile_of(r.y0); ty <= tile_of(r.y1 - 1); ty++)
		for (int tx = tile_of(r.x0); tx <= tile_of(r.x1 - 1); tx++) {
			int idx = ty * c->tw + tx; c->dirty[idx] = 1; c->gpu_dirty[idx] = 1;
			if (c->band_done) c->band_done[idx] = 0;
			if (c->pending) c->pending[idx] = 0;
			if (c->bg_dirty) c->bg_dirty[idx] = 1;
		}
}

void cache_invalidate_layer(CompCache *c, const Document *d, const Layer *l, Rect r) {
	cache_async_wait(c);
	if (cache_skip_manual_inval()) return; else c->id_inval_calls++;
	r = compose_look_spread(d, rect_isect(r, rect_make(0, 0, c->w, c->h)));
	if (rect_is_empty(r)) return;
	if (c->edit_active && c->idx_tiles && !c->idx_dirty) c->idx_edit_dirty = true;
	else c->idx_dirty = true;
	c->coarse_kept = false;
	uint64_t pid = (l && l->kind == LAYER_GROUP) ? l->id : (l ? l->parent_id : 0);
	for (int guard = 0; pid != 0 && guard < 32; guard++) {
		tree_cache_inval_node_rect_kind(&c->tree, pid, r, TREE_TILE_FULL);
		int g = doc_find_layer_by_id(d, pid);
		if (g < 0) break;
		pid = d->layers[g]->parent_id;
	}
	tree_cache_inval_node_rect_kind(&c->tree, 0, r, TREE_TILE_FULL);
	cache_chunks_inval_layer(c, d, l, r);
	if (c->nruns > 0) cache_runs_inval_layer(c, d, l, r);
	if (c->split_valid) cache_split_inval_layer(c, d, l, r);
	comp_tile_cache_inval(c, r);
	cache_mark_cell_dirty(c, r); c->gpu_dirty_gen++;
	for (int ty = tile_of(r.y0); ty <= tile_of(r.y1 - 1); ty++)
		for (int tx = tile_of(r.x0); tx <= tile_of(r.x1 - 1); tx++) {
			int idx = ty * c->tw + tx; c->dirty[idx] = 1; c->gpu_dirty[idx] = 1;
			if (c->band_done) c->band_done[idx] = 0;
			if (c->pending) c->pending[idx] = 0;
			if (c->bg_dirty) c->bg_dirty[idx] = 1;
		}
}

void cache_invalidate_all(CompCache *c) {
	cache_async_wait(c);
	if (cache_skip_manual_inval()) return; else c->id_inval_calls++;
	c->idx_dirty = true; c->split_valid = false;
	tree_cache_inval_all(&c->tree);
	comp_tile_cache_inval_all(c);
	memset(c->dirty, 1, (size_t)c->tw * c->th); memset(c->gpu_dirty, 1, (size_t)c->tw * c->th); c->gpu_dirty_gen++;
	if (c->cell_dirty) memset(c->cell_dirty, 0xFF, (size_t)c->tw * c->th * sizeof(uint16_t));
	if (c->band_done) memset(c->band_done, 0, (size_t)c->tw * c->th);
	if (c->pending) memset(c->pending, 0, (size_t)c->tw * c->th);
	if (c->bg_dirty) memset(c->bg_dirty, 1, (size_t)c->tw * c->th);
}

void cache_count_visible(const CompCache *c, Rect r) {
	r = rect_isect(r, rect_make(0, 0, c->w, c->h));
	if (rect_is_empty(r)) return;
	int64_t hit = 0, miss = 0;
	for (int ty = tile_of(r.y0); ty <= tile_of(r.y1 - 1); ty++)
		for (int tx = tile_of(r.x0); tx <= tile_of(r.x1 - 1); tx++) {
			if (c->dirty[ty * c->tw + tx]) miss++;
			else hit++;
		}
	PC_COUNT(C_COMP_CACHE_HIT, hit);
	PC_COUNT(C_COMP_CACHE_MISS, miss);
}

bool cache_bg_pending(const CompCache *c) {
	if (!c->bg_dirty || c->dense_from <= 0) return false;
	for (int i = 0; i < c->tw * c->th; i++) if (c->bg_dirty[i]) return true;
	return false;
}

static bool layer_has_fx_idx(const Layer *l) {
	return l->fx && l->fx->on && l->opacity > 0.0f && l->fx_stack && (l->fx_stack->next > 0 || l->fx_stack->nover > 0);
}

static void idx_set_tile(uint64_t *tiles, int tw, int words, int tx, int ty, int li) {
	tiles[((size_t)ty * tw + tx) * words + (li >> 6)] |= 1ULL << (li & 63);
}

static bool idx_has_tile(const uint64_t *tiles, const uint64_t *global, int tw, int words, int tx, int ty, int li) {
	uint64_t bit = 1ULL << (li & 63);
	return ((tiles[((size_t)ty * tw + tx) * words + (li >> 6)] | global[li >> 6]) & bit) != 0;
}

/* Every tile the layer's stored pixels reach gets bit li. */
static void idx_mark_layer(CompCache *c, const Layer *l, int words, int li) {
	layer_ensure_loaded(l);
	const Surface *s = &l->pixels;
	if (!s->slots || s->count == 0) return;
	for (int k = 0; k < s->cap; k++) {
		if (!s->slots[k].t) continue;
		int x0 = imax(0, s->slots[k].x * TILE_SIZE + l->ox), y0 = imax(0, s->slots[k].y * TILE_SIZE + l->oy);
		int x1 = imin(c->w, s->slots[k].x * TILE_SIZE + l->ox + TILE_SIZE), y1 = imin(c->h, s->slots[k].y * TILE_SIZE + l->oy + TILE_SIZE);
		if (x0 >= x1 || y0 >= y1) continue;
		for (int ty = tile_of(y0); ty <= tile_of(y1 - 1); ty++)
			for (int tx = tile_of(x0); tx <= tile_of(x1 - 1); tx++) idx_set_tile(c->idx_tiles, c->tw, words, tx, ty, li);
	}
}

static bool idx_update_range(CompCache *c, const Document *d, int lo, int hi) {
	int words = c->idx_words;
	size_t ntiles = (size_t)c->tw * c->th;
	for (int li = lo; li <= hi; li++) {
		const Layer *l = d->layers[li];
		if (l->parent_id != 0 || l->clipped) return false;
		if (li + 1 < d->nlayers && d->layers[li + 1]->clipped && d->layers[li + 1]->parent_id == 0) return false;
		if (l->kind != LAYER_RASTER || layer_has_fx_idx(l) || l->pixels.def[pf_channels(l->pixels.fmt) - 1] != 0.0f)
			return false;
	}
	for (size_t t = 0; t < ntiles; t++) {
		uint64_t *dst = c->idx_tiles + t * words;
		for (int li = lo; li <= hi; li++) dst[li >> 6] &= ~(1ULL << (li & 63));
	}
	for (int li = lo; li <= hi; li++) if (d->layers[li]->visible) idx_mark_layer(c, d->layers[li], words, li);
	return true;
}

/* A group's children from the child index, else a scan (all layers per nested group: 225 ms at 4000 groups) */
typedef struct { const int *list; int k, k1, i; uint64_t gid; } IdxKids;
static void idx_kids_begin(const Document *d, uint64_t gid, IdxKids *it) { it->gid = gid; it->i = 0; if (!compose_kids_get(d, gid, &it->list, &it->k, &it->k1)) it->list = NULL; }
static int idx_kids_next(const Document *d, IdxKids *it) {
	if (it->list) return it->k < it->k1 ? it->list[it->k++] : -1;
	while (it->i < d->nlayers) { int i = it->i++; if (d->layers[i]->parent_id == it->gid) return i; } return -1;
}

static bool idx_group_is_local(const Document *d, uint64_t gid, int depth) {
	if (depth > 8) return false;
	IdxKids it; idx_kids_begin(d, gid, &it);
	for (int i; (i = idx_kids_next(d, &it)) >= 0; ) {
		const Layer *ch = d->layers[i];
		if (!ch->visible) continue;
		if (layer_has_fx_idx(ch)) return false;
		if (ch->kind == LAYER_GROUP) {
			if (!idx_group_is_local(d, ch->id, depth + 1)) return false;
		} else if (ch->kind != LAYER_RASTER || ch->pixels.def[pf_channels(ch->pixels.fmt) - 1] != 0.0f) {
			return false;
		}
	}
	return true;
}

static void idx_mark_group_tiles(CompCache *c, const Document *d, int group_li, uint64_t gid, int words, int depth) {
	if (depth > 8) return;
	IdxKids it; idx_kids_begin(d, gid, &it);
	for (int i; (i = idx_kids_next(d, &it)) >= 0; ) {
		const Layer *ch = d->layers[i];
		if (!ch->visible) continue;
		if (ch->kind == LAYER_GROUP) idx_mark_group_tiles(c, d, group_li, ch->id, words, depth + 1);
		else idx_mark_layer(c, ch, words, group_li);
	}
}

void cache_ensure_index(CompCache *c, const Document *d) {
	if (!d || d->nlayers <= 0 || c->tw <= 0 || c->th <= 0) return;
	int words = (d->nlayers + 63) >> 6;
	if (!c->idx_dirty && c->idx_tiles && c->idx_nlayers == d->nlayers && c->idx_tw == c->tw && c->idx_th == c->th) {
		if (!c->idx_edit_dirty) return;
		if (c->edit_active && c->edit_lo >= 0 && c->edit_hi < d->nlayers && idx_update_range(c, d, c->edit_lo, c->edit_hi)) {
			c->idx_edit_dirty = false;
			return;
		}
	}
	c->idx_edit_dirty = false;
	compose_kids_ensure(d);
	size_t ntiles = (size_t)c->tw * c->th;
	if (!c->idx_tiles || c->idx_words != words || c->idx_tw != c->tw || c->idx_th != c->th) {
		xfree(c->idx_tiles);
		c->idx_tiles = pc_alloc(ntiles * (size_t)words * sizeof(uint64_t), MEM_CACHE);
	}
	memset(c->idx_tiles, 0, ntiles * (size_t)words * sizeof(uint64_t));
	uint64_t global_stack[16];
	uint64_t *global = words <= 16
		? (memset(global_stack, 0, (size_t)words * sizeof(uint64_t)), global_stack)
		: pc_calloc((size_t)words, sizeof(uint64_t), MEM_CACHE);
	bool base_vis = false;
	int base_idx = -1;
	for (int li = 0; li < d->nlayers; li++) {
		const Layer *l = d->layers[li];
		if (l->parent_id != 0) continue;
		if (!l->clipped) { base_vis = l->visible; base_idx = li; }
		if (!l->visible || (l->clipped && !base_vis)) continue;
		layer_ensure_loaded(l);
		bool fx = layer_has_fx_idx(l);
		if (l->kind == LAYER_GROUP && !fx && !l->clipped &&
			!(li + 1 < d->nlayers && d->layers[li + 1]->clipped && d->layers[li + 1]->parent_id == 0) &&
			idx_group_is_local(d, l->id, 0)) {
			idx_mark_group_tiles(c, d, li, l->id, words, 0);
			continue;
		}
		bool local = (l->kind == LAYER_RASTER && !fx && l->pixels.def[pf_channels(l->pixels.fmt) - 1] == 0.0f);
		if (!local) {
			global[li >> 6] |= 1ULL << (li & 63);
			if (l->clipped && base_idx >= 0)
				global[base_idx >> 6] |= 1ULL << (base_idx & 63);
			continue;
		}
		const Surface *s = &l->pixels;
		if (!s->slots || s->count == 0) continue;
		for (int i = 0; i < s->cap; i++) {
			if (!s->slots[i].t) continue;
			int x0 = imax(0, s->slots[i].x * TILE_SIZE + l->ox);
			int y0 = imax(0, s->slots[i].y * TILE_SIZE + l->oy);
			int x1 = imin(c->w, s->slots[i].x * TILE_SIZE + l->ox + TILE_SIZE);
			int y1 = imin(c->h, s->slots[i].y * TILE_SIZE + l->oy + TILE_SIZE);
			if (x0 >= x1 || y0 >= y1) continue;
			for (int ty = tile_of(y0); ty <= tile_of(y1 - 1); ty++)
				for (int tx = tile_of(x0); tx <= tile_of(x1 - 1); tx++) {
					if (l->clipped && (base_idx < 0 || !idx_has_tile(c->idx_tiles, global, c->tw, words, tx, ty, base_idx)))
						continue;
					idx_set_tile(c->idx_tiles, c->tw, words, tx, ty, li);
				}
		}
	}
	for (size_t t = 0; t < ntiles; t++) {
		uint64_t *dst = c->idx_tiles + t * words;
		for (int w = 0; w < words; w++) dst[w] |= global[w];
	}
	if (global != global_stack) xfree(global);
	c->idx_nlayers = d->nlayers;
	c->idx_tw = c->tw;
	c->idx_th = c->th;
	c->idx_words = words;
	c->idx_dirty = false;
	cache_chunks_build(c, d);
}

const uint64_t *cache_tile_bits(const CompCache *c, const Document *d, int tx, int ty, int L, uint64_t *tmp, int tmp_words) {
	if (!c || !d || !c->idx_tiles || c->idx_nlayers != d->nlayers || c->idx_tw != c->tw || c->idx_th != c->th)
		return NULL;
	int words = c->idx_words;
	if (L == 0) {
		if (tx < 0 || ty < 0 || tx >= c->tw || ty >= c->th) return NULL;
		return c->idx_tiles + ((size_t)ty * c->tw + tx) * words;
	}
	if (!tmp || words > tmp_words) return NULL;
	int tx0 = imax(0, tx << L), tx1 = imin(c->tw - 1, ((tx + 1) << L) - 1);
	int ty0 = imax(0, ty << L), ty1 = imin(c->th - 1, ((ty + 1) << L) - 1);
	if (tx0 > tx1 || ty0 > ty1) return NULL;
	memset(tmp, 0, (size_t)words * sizeof(uint64_t));
	for (int y = ty0; y <= ty1; y++)
		for (int x = tx0; x <= tx1; x++) {
			const uint64_t *src = c->idx_tiles + ((size_t)y * c->tw + x) * words;
			for (int w = 0; w < words; w++) tmp[w] |= src[w];
		}
	return tmp;
}

int cache_step_bg(CompCache *c, const Document *d, int max_tiles) {
	if (!c->bg_dirty || !d || c->dense_from <= 0 || max_tiles <= 0) return 0;
	cache_ensure_index(c, d);
	int L = c->dense_from;
	int total = c->tw * c->th, n = 0;
	Rect vis = rect_isect(c->view_rect, rect_make(0, 0, c->w, c->h));
	if (!rect_is_empty(vis)) {
		int vx0 = tile_of(vis.x0), vx1 = tile_of(vis.x1 - 1);
		int vy0 = tile_of(vis.y0), vy1 = tile_of(vis.y1 - 1);
		for (int ty = vy0; ty <= vy1 && n < max_tiles; ty++)
			for (int tx = vx0; tx <= vx1 && n < max_tiles; tx++) {
				int idx = ty * c->tw + tx;
				if (c->bg_dirty[idx]) { c->list[n++] = idx; c->bg_dirty[idx] = 0; }
			}
	}
	for (int i = 0; i < total && n < max_tiles; i++) {
		if (c->bg_dirty[i]) { c->list[n++] = i; c->bg_dirty[i] = 0; }
	}
	if (!n) return 0;
	Rect changed = { 0, 0, 0, 0 };
	int done = 0;
	for (int i = 0; i < n; i++) {
		if (cache_async_cancelled(c)) {
			for (int j = i; j < n; j++) c->bg_dirty[c->list[j]] = 1;
			break;
		}
		int t = c->list[i], tx = t % c->tw, ty = t / c->tw;
		cache_compose_level_tile(c, d, tx, ty, L, NULL, 0);
		changed = rect_union(changed, tile_rect(tx, ty));
		done++;
	}
	if (!done) return 0;
	changed = rect_isect(changed, rect_make(0, 0, c->w, c->h));
	if (!rect_is_empty(changed)) cache_refresh_mips(c, L, changed);
	c->refined = rect_union(c->refined, changed);
	c->generation++;
	return done;
}

/* mip_rows / refresh_mips_to / cache_refresh_mips live in compose_fast.c */
static Rect mip_rect_at_level(Rect r, int L) {
	int m = (1 << L) - 1;
	return rect_make(r.x0 >> L, r.y0 >> L, (r.x1 + m) >> L, (r.y1 + m) >> L);
}
void cache_refresh_mips_to(CompCache *c, int L, Rect changed, int top);
#define refresh_mips_to cache_refresh_mips_to

/* ---- progressive display (CPHOTO_PROGRESSIVE_COMPOSE, set by the canvas each frame) ----
 * Zoomed out, an edit composes its tiles at the level the canvas shows; pending[t] keeps that
 * level. cache_refine_step composes them again at full resolution a few at a time (app_tick), and
 * a pending tile that comes into view at a finer level is composed at once (pending_to_dirty). */

#define PROG_MAX_LEVEL 6 /* a 256 tile keeps 4x4 samples */
#define REFINE_BANDS 16  /* a tile is refined as 16 bands, so one tile spreads over the workers */

typedef struct {
	CompCache *c;
	const Document *d;
	int *list;
	int level; /* pyramid level the tiles are composed at (0 but in a preview) */
	int bands; /* L1: horizontal bands per tile (>1 when count < threads) */
} ComposeJob;

static bool tile_in_view(const CompCache *c, int t) {
	Rect vis = rect_isect(c->view_rect, rect_make(0, 0, c->w, c->h));
	if (rect_is_empty(vis)) return true; /* no view (headless): all of it counts */
	return !rect_is_empty(rect_isect(tile_rect(t % c->tw, t / c->tw), vis));
}

static void pending_to_dirty(CompCache *c, int disp_L) {
	for (int t = 0; t < c->tw * c->th; t++)
		if (c->pending[t] > disp_L && tile_in_view(c, t)) c->dirty[t] = 1;
}

bool cache_refine_pending(const CompCache *c) {
	if (!c->pending) return false;
	for (int t = 0; t < c->tw * c->th; t++) if (c->pending[t]) return true;
	return false;
}

static void compose_blend_normal_avx2(float *out, const float *src, int w, int h, float opacity) {
	__m256 v_one = _mm256_set1_ps(1.0f);
	for (int y = 0; y < h; y++) {
		float *o = out + (size_t)y * w * 4;
		const float *s = src + (size_t)y * w * 4;
		int x = 0;
		for (; x + 1 < w; x += 2, o += 8, s += 8) {
			float as0 = s[3] * opacity, as1 = s[7] * opacity;
			float ab0 = o[3], ab1 = o[7];
			if (as0 > 0.0f && as0 < 1.0f && ab0 > 0.0f && as1 > 0.0f && as1 < 1.0f && ab1 > 0.0f) {
				float ao0 = as0 + ab0 * (1.0f - as0);
				float ao1 = as1 + ab1 * (1.0f - as1);
				__m256 v_s = _mm256_loadu_ps(s), v_o = _mm256_loadu_ps(o);
				__m256 v_as = _mm256_set_ps(as1, as1, as1, as1, as0, as0, as0, as0);
				__m256 v_ab = _mm256_set_ps(ab1, ab1, ab1, ab1, ab0, ab0, ab0, ab0);
				__m256 v_inv_ao = _mm256_set_ps(1.0f / ao1, 1.0f / ao1, 1.0f / ao1, 1.0f / ao1,
					1.0f / ao0, 1.0f / ao0, 1.0f / ao0, 1.0f / ao0);
				__m256 v_1mas = _mm256_sub_ps(v_one, v_as);
				__m256 v_num = _mm256_add_ps(_mm256_mul_ps(_mm256_mul_ps(v_1mas, v_ab), v_o), _mm256_mul_ps(v_as, v_s));
				_mm256_storeu_ps(o, _mm256_mul_ps(v_num, v_inv_ao));
				o[3] = ao0;
				o[7] = ao1;
			} else {
				for (int k = 0; k < 2; k++) {
					float *ok = o + k * 4;
					const float *sk = s + k * 4;
					float as = sk[3] * opacity;
					if (as <= 0.0f) continue;
					if (as >= 1.0f) { ok[0] = sk[0]; ok[1] = sk[1]; ok[2] = sk[2]; ok[3] = 1.0f; continue; }
					float ab = ok[3];
					if (ab <= 0.0f) { ok[0] = sk[0]; ok[1] = sk[1]; ok[2] = sk[2]; ok[3] = as; continue; }
					float ao = as + ab * (1.0f - as);
					float f0 = (1.0f - as) * ab / ao, f1 = as / ao;
					ok[0] = ok[0] * f0 + sk[0] * f1;
					ok[1] = ok[1] * f0 + sk[1] * f1;
					ok[2] = ok[2] * f0 + sk[2] * f1;
					ok[3] = ao;
				}
			}
		}
		for (; x < w; x++, o += 4, s += 4) {
			float as = s[3] * opacity;
			if (as <= 0.0f) continue;
			if (as >= 1.0f) { o[0] = s[0]; o[1] = s[1]; o[2] = s[2]; o[3] = 1.0f; continue; }
			float ab = o[3];
			if (ab <= 0.0f) { o[0] = s[0]; o[1] = s[1]; o[2] = s[2]; o[3] = as; continue; }
			float ao = as + ab * (1.0f - as);
			float f0 = (1.0f - as) * ab / ao, f1 = as / ao;
			o[0] = o[0] * f0 + s[0] * f1; o[1] = o[1] * f0 + s[1] * f1; o[2] = o[2] * f0 + s[2] * f1; o[3] = ao;
		}
	}
}

void compose_blend_normal_sse(float *out, const float *src, int w, int h, float opacity) {
	if (cpu_has_avx2()) { compose_blend_normal_avx2(out, src, w, h, opacity); return; }
	__m128 v_one = _mm_set1_ps(1.0f);
	for (int y = 0; y < h; y++) {
		float *o = out + (size_t)y * w * 4;
		const float *s = src + (size_t)y * w * 4;
		for (int x = 0; x < w; x++, o += 4, s += 4) {
			float as = s[3] * opacity;
			if (as <= 0.0f) continue;
			if (as >= 1.0f) { o[0] = s[0]; o[1] = s[1]; o[2] = s[2]; o[3] = 1.0f; continue; }
			float ab = o[3];
			if (ab <= 0.0f) { o[0] = s[0]; o[1] = s[1]; o[2] = s[2]; o[3] = as; continue; }
			float ao = as + ab * (1.0f - as);
			__m128 v_s = _mm_loadu_ps(s), v_o = _mm_loadu_ps(o);
			__m128 v_as = _mm_set1_ps(as), v_ab = _mm_set1_ps(ab);
			__m128 v_1mas = _mm_sub_ps(v_one, v_as);
			__m128 v_num = _mm_add_ps(_mm_mul_ps(_mm_mul_ps(v_1mas, v_ab), v_o), _mm_mul_ps(v_as, v_s));
			_mm_storeu_ps(o, _mm_mul_ps(v_num, _mm_set1_ps(1.0f / ao)));
			o[3] = ao;
		}
	}
}

static void compose_store_premul_rgba8_avx2(uint8_t *base, int stride, int ox, int oy, int w, int h, const float *buf) {
	__m256 v_zero = _mm256_setzero_ps(), v_one = _mm256_set1_ps(1.0f);
	__m256 v_255 = _mm256_set1_ps(255.0f), v_half = _mm256_set1_ps(0.5f);
	for (int y = 0; y < h; y++) {
		uint8_t *o = base + ((size_t)(oy + y) * stride + ox) * 4;
		const float *s = buf + (size_t)y * w * 4;
		int x = 0;
		for (; x + 1 < w; x += 2, o += 8, s += 8) {
			__m256 v = _mm256_min_ps(_mm256_max_ps(_mm256_loadu_ps(s), v_zero), v_one);
			__m256 v_aaaa = _mm256_shuffle_ps(v, v, _MM_SHUFFLE(3, 3, 3, 3));
			__m256 v_scale_a = _mm256_blend_ps(v_aaaa, v_one, 0x88);
			__m256 v_scaled = _mm256_add_ps(_mm256_mul_ps(_mm256_mul_ps(v, v_scale_a), v_255), v_half);
			__m256i vi = _mm256_cvttps_epi32(v_scaled);
			__m128i lo = _mm256_castsi256_si128(vi);
			__m128i hi = _mm256_extracti128_si256(vi, 1);
			__m128i p16 = _mm_packs_epi32(lo, hi);
			__m128i p8 = _mm_packus_epi16(p16, p16);
			_mm_storel_epi64((__m128i *)o, p8);
		}
		if (x < w) {
			__m128 v = _mm_min_ps(_mm_max_ps(_mm_loadu_ps(s), _mm256_castps256_ps128(v_zero)), _mm256_castps256_ps128(v_one));
			__m128 v_aa1 = _mm_shuffle_ps(v, _mm256_castps256_ps128(v_one), _MM_SHUFFLE(0, 0, 3, 3));
			__m128 v_scale_a = _mm_shuffle_ps(v_aa1, v_aa1, _MM_SHUFFLE(2, 0, 0, 0));
			__m128 v_scaled = _mm_add_ps(_mm_mul_ps(_mm_mul_ps(v, v_scale_a), _mm256_castps256_ps128(v_255)), _mm256_castps256_ps128(v_half));
			__m128i vi = _mm_cvttps_epi32(v_scaled);
			vi = _mm_packs_epi32(vi, vi);
			vi = _mm_packus_epi16(vi, vi);
			*(uint32_t *)o = (uint32_t)_mm_cvtsi128_si32(vi);
		}
	}
}

/* float straight RGBA into premultiplied RGBA8: the same rounding as scalar */
void compose_store_premul_rgba8(uint8_t *base, int stride, int ox, int oy, int w, int h, const float *buf) {
	if (cpu_has_avx2()) { compose_store_premul_rgba8_avx2(base, stride, ox, oy, w, h, buf); return; }
	__m128 v_zero = _mm_setzero_ps(), v_one = _mm_set1_ps(1.0f);
	__m128 v_255 = _mm_set1_ps(255.0f), v_half = _mm_set1_ps(0.5f);
	for (int y = 0; y < h; y++) {
		uint8_t *o = base + ((size_t)(oy + y) * stride + ox) * 4;
		const float *s = buf + (size_t)y * w * 4;
		for (int x = 0; x < w; x++, o += 4, s += 4) {
			__m128 v = _mm_min_ps(_mm_max_ps(_mm_loadu_ps(s), v_zero), v_one);
			__m128 v_aa1 = _mm_shuffle_ps(v, v_one, _MM_SHUFFLE(0, 0, 3, 3));
			__m128 v_scale_a = _mm_shuffle_ps(v_aa1, v_aa1, _MM_SHUFFLE(2, 0, 0, 0));
			__m128 v_scaled = _mm_add_ps(_mm_mul_ps(_mm_mul_ps(v, v_scale_a), v_255), v_half);
			__m128i vi = _mm_cvttps_epi32(v_scaled);
			vi = _mm_packs_epi32(vi, vi);
			vi = _mm_packus_epi16(vi, vi);
			*(uint32_t *)o = (uint32_t)_mm_cvtsi128_si32(vi);
		}
	}
}

static void store_level0(CompCache *c, Rect r, const float *buf) {
	compose_store_premul_rgba8(c->lvl[0], c->lw[0], r.x0, r.y0, rect_w(r), rect_h(r), buf);
}

static bool refine_cancel_cb(void *ctx) { return cache_async_cancelled((const CompCache *)ctx); }

static void refine_band(void *ctx, int i) {
	ComposeJob *j = ctx; CompCache *c = j->c;
	if (cache_async_cancelled(c)) return;
	bool whole = (j->level != 0);
	int t = whole ? j->list[i] : j->list[i / REFINE_BANDS];
	int b = whole ? 0 : (i % REFINE_BANDS), bh = TILE_SIZE / REFINE_BANDS;
	int tx = t % c->tw, ty = t / c->tw;
	Rect tr = rect_isect(tile_rect(tx, ty), rect_make(0, 0, c->w, c->h));
	Rect r = whole ? tr : rect_isect(rect_make(tr.x0, tr.y0 + b * bh, tr.x1, tr.y0 + (b + 1) * bh), tr);
	if (rect_is_empty(r)) return;
	PC_ZONE_BEGIN("compose.refine", CAT_WORKER);
	compose_set_in_refine(true); compose_set_interrupt((Interrupt){ refine_cancel_cb, NULL, c });
	bool cached = c->refine_cached;
	if (cached) compose_set_band_ctx(c, tx, ty, 0, whole ? 0 : b * bh, !whole);
	float *buf = compose_scratch((size_t)rect_w(r) * rect_h(r) * 4);
	const uint64_t *bits = cache_tile_bits(c, j->d, tx, ty, 0, NULL, 0);
	compose_region_bits(j->d, r, buf, bits, c->idx_words);
	if (cached) compose_set_band_ctx(NULL, -1, -1, 0, 0, false);
	compose_set_interrupt(INTERRUPT_NONE); compose_set_in_refine(false);
	if (!cache_async_cancelled(c)) store_level0(c, r, buf);
	PC_ZONE_END();
}

bool cache_refine_step(CompCache *c, const Document *d, double budget_ms) {
	if (!c->pending || !d || c->edit_active || c->dense_from > 0 || !c->lvl[0]) return false;
	cache_ensure_index(c, d);
	c->refine_cached /* C5 per document: only when the checkpoints stay cached */ = cache_checkpoints_fit(c, imax(1, d->nlayers / (d->nlayers >= 1024 ? 512 : 64)) + c->nruns);
	if (c->refine_cached) cache_chunks_build(c, d);
	if (c->refine_ms <= 0.0f) c->refine_ms = 8.0f;
	int want = iclamp((int)(budget_ms / c->refine_ms), 1, 64), n = 0, total = c->tw * c->th;
	for (int pass = 0; pass < 2 && n < want; pass++)
		for (int t = 0; t < total && n < want; t++) {
			if (!c->pending[t] || c->dirty[t] || tile_in_view(c, t) != (pass == 0)) continue;
			c->list[n++] = t;
		}
	if (n == 0) n = cache_prefetch_pan_ring(c, 4);
	if (!n) return false;
	PC_ZONE_BEGIN("compose.refine_step", CAT_CPU);
	PC_ZONE_NOTE("%d tiles, %d layers", n, d->nlayers);
	uint64_t t0 = plat_ticks();
	bool whole = c->refine_cached && n >= par_threads();
	int done = 0;
	while (done < n && !cache_async_cancelled(c)) {
		int batch = whole ? imin(par_threads(), n - done) : imin(4, n - done);
		ComposeJob job = { c, d, c->list + done, whole ? 1 : 0 };
		par_for(whole ? batch : batch * REFINE_BANDS, refine_band, &job);
		if (cache_async_cancelled(c)) break;
		done += batch;
	}
	n = done;
	if (!n) { PC_ZONE_END(); return false; }
	/* each tile's levels under the one it was previewed at follow level 0 now; that level and the
	 * ones above keep the preview until every pending tile is refined, then all change in one frame
	 * (refreshed tile by tile, the canvas showed a patchwork of preview and refined tiles) */
	for (int i = 0; i < n; i++) {
		int t = c->list[i];
		Rect tr = rect_isect(tile_rect(t % c->tw, t / c->tw), rect_make(0, 0, c->w, c->h));
		refresh_mips_to(c, 0, tr, c->pending[t]);
		plat_barrier();
		c->pending[t] = 0;
		c->refine_area = rect_union(c->refine_area, tr);
	}
	PC_COUNT(C_TILES_COMPOSED, n);
	PC_COUNT(C_REFINE_TILES, n);
	if (!cache_refine_pending(c)) {
		cache_refresh_mips(c, 0, c->refine_area);
		c->refined = rect_union(c->refined, c->refine_area);
		c->refine_area = rect_make(0, 0, 0, 0);
		c->generation++;
	}
	double ms = (double)(plat_ticks() - t0) * 1000.0 / (double)plat_tick_freq();
	c->refine_ms = (float)(c->refine_ms * 0.5 + ms / n * 0.5);
	PC_ZONE_END();
	return true;
}

/* Everything pending, now (readers that need level 0 exact). */
void cache_refine_all(CompCache *c, const Document *d) {
	cache_async_wait(c);
	while (cache_refine_step(c, d, 1e9)) {}
}

static void compose_tile(void *ctx, int i) {
	ComposeJob *j = ctx; CompCache *c = j->c;
	int t = j->list[i];
	uint16_t mask = c->cell_dirty ? c->cell_dirty[t] : 0xFFFFu;
	if (c->cell_dirty) c->cell_dirty[t] = 0;
	if (j->level == 0 && c->lvl[0] && mask != 0 && mask != 0xFFFFu && (!c->pending || c->pending[t] == 0) &&
		(!c->lowres || !c->lowres[t]) &&
		cache_compose_tile_cells(c, j->d, t % c->tw, t / c->tw, mask))
		return;
	cache_compose_level_tile(c, j->d, t % c->tw, t / c->tw, j->level, NULL, 0);
}

static void compose_tile_band(void *ctx, int i) {
	ComposeJob *j = ctx;
	CompCache *c = j->c;
	int t = j->list[i / j->bands], b = i % j->bands;
	int th = (TILE_SIZE + (1 << j->level) - 1) >> j->level;
	int bh = (th + j->bands - 1) / j->bands;
	cache_compose_level_band(c, j->d, t % c->tw, t / c->tw, j->level, b * bh, bh);
}

static Rect update_tiled_view(CompCache *c, const Document *d, int L) {
	Rect vis = rect_isect(c->view_rect, rect_make(0, 0, c->w, c->h));
	/* nothing on screen (no view yet, headless): compose nothing; a whole giant document at a fine
	 * level would only churn the LRU */
	if (rect_is_empty(vis)) return vis;
	Rect lr = rect_isect(mip_rect_at_level(vis, L), rect_make(0, 0, c->lw[L], c->lh[L]));
	if (rect_is_empty(lr)) return lr;
	int tx0 = tile_of(lr.x0), tx1 = tile_of(lr.x1 - 1);
	int ty0 = tile_of(lr.y0), ty1 = tile_of(lr.y1 - 1);
	Rect changed = { 0, 0, 0, 0 };
	bool missed = false;
	for (int ty = ty0; ty <= ty1; ty++) {
		for (int tx = tx0; tx <= tx1; tx++) {
			if (!cache_has_tile(c, L, tx, ty)) {
				int slot = -1;
				uint8_t *buf = comp_tile_cache_put_pin(c, L, tx, ty, &slot);
				if (buf) {
					cache_compose_level_tile(c, d, tx, ty, L, buf, TILE_SIZE);
					comp_tile_cache_unpin(c, slot);
				} else {
					missed = true; /* every slot pinned: this tile is not composed */
				}
				changed = rect_union(changed, rect_make((tx * TILE_SIZE) << L, (ty * TILE_SIZE) << L,
					((tx + 1) * TILE_SIZE) << L, ((ty + 1) * TILE_SIZE) << L));
			}
		}
	}
	int vx0 = tile_of(vis.x0), vx1 = tile_of(vis.x1 - 1);
	int vy0 = tile_of(vis.y0), vy1 = tile_of(vis.y1 - 1);
	/* a tile that found no slot stays dirty, so the next update composes it */
	for (int ty = vy0; ty <= vy1 && !missed; ty++)
		for (int tx = vx0; tx <= vx1; tx++)
			c->dirty[ty * c->tw + tx] = 0;
	if (!rect_is_empty(changed)) c->generation++;
	return rect_isect(changed, rect_make(0, 0, c->w, c->h));
}

Rect cache_update(CompCache *c, const Document *d) {
	cache_validate_identity(c, d); doc_hot_settle(d); /* no doc_layer_mut write pending at a compose */
	/* Harvest completed background refine rects without stalling the worker when no foreground work
	 * is needed (WM_TIMER repaints every tick, so waiting unconditionally would block on the worker). */
	Rect extra = cache_async_take_refined(c);
	if (!cache_async_busy(c)) { extra = rect_union(extra, c->refined); c->refined = rect_make(0, 0, 0, 0); }
	c->slice_pending = false;
	int disp_L = iclamp(c->preview_level, 0, c->levels - 1);
	if (c->dense_from > 0 && disp_L < c->dense_from) {
		cache_async_wait(c);
		extra = rect_union(extra, rect_union(cache_async_take_refined(c), c->refined));
		c->refined = rect_make(0, 0, 0, 0);
		cache_ensure_index(c, d);
		return rect_union(update_tiled_view(c, d, disp_L), extra);
	}
	bool prog = c->progressive && c->pending && c->dense_from == 0;
	if (c->coarse_kept && (c->edit_active || disp_L != c->coarse_kept_level)) c->coarse_kept = false;
	bool need_pending = false;
	if (prog && !c->coarse_kept)
		for (int t = 0; t < c->tw * c->th; t++)
			if (c->pending[t] > disp_L && tile_in_view(c, t)) { need_pending = true; break; }
	bool bd_vis_only = c->edit_active && !rect_is_empty(rect_isect(c->view_rect, rect_make(0, 0, c->w, c->h)));
	int count = 0;
	for (int i = 0; i < c->tw * c->th; i++)
		if (c->dirty[i] && (!bd_vis_only || tile_in_view(c, i))) count++;
	if (!count && !need_pending) return extra;
	cache_async_wait(c);
	extra = rect_union(extra, rect_union(cache_async_take_refined(c), c->refined));
	c->refined = rect_make(0, 0, 0, 0);
	cache_ensure_index(c, d);
	if (prog && !c->coarse_kept) pending_to_dirty(c, disp_L);
	count = 0;
	for (int i = 0; i < c->tw * c->th; i++)
		if (c->dirty[i] && (!bd_vis_only || tile_in_view(c, i))) count++;
	if (!count) return extra;
	PC_ZONE_BEGIN("compose.update", CAT_CPU);
	spill_frame_begin();
	int *list = c->list;
	int in_view_count = 0;
	count = 0;
	for (int pass = 0; pass < (bd_vis_only ? 1 : 2); pass++) {
		for (int i = 0; i < c->tw * c->th; i++) {
			if (!c->dirty[i] || tile_in_view(c, i) != (pass == 0)) continue;
			list[count++] = i;
			c->dirty[i] = 0;
		}
		if (pass == 0) in_view_count = count;
	}
	if (!cache_keep_ready(c, d, list, &count, &in_view_count)) { PC_ZONE_END(); return extra; }
	int L = c->dense_from;
	if (c->edit_active && c->edit_hi < d->nlayers)
		L = imax(c->edit_level, c->dense_from);
	else if (c->dense_from > 0 && disp_L > c->dense_from)
		L = disp_L;
	/* zoomed out, the canvas shows level disp_L only: compose the tiles there (1/4^L of the work)
	 * and leave the full resolution to cache_refine_step */
	bool fast = prog && !c->edit_active && L == 0 && disp_L >= 1;
	if (fast) L = imin(disp_L, PROG_MAX_LEVEL);
	if (prog && !c->edit_active && c->tile_ms > 0.0f && in_view_count >= 1) {
		double est = c->tile_ms * in_view_count * pow(0.5, L - c->tile_ms_level);
		int cap = imin(imin(c->levels - 1, PROG_MAX_LEVEL), disp_L + 2);
		while (est > 16.0 && L < cap) { L++; est *= 0.5; fast = true; }
		if (L > disp_L) { c->coarse_kept = true; c->coarse_kept_level = disp_L; }
	}
	PC_ZONE_NOTE("%d dirty tiles at level %d, %d layers%s", count, L, d->nlayers, c->edit_active ? ", cached tree split" : fast ? ", preview (refined later)" : "");
	if (!c->preview_seeded && !c->edit_active && c->slice_ms > 0.0f && count == c->tw * c->th) { cache_seed_preview(c, d); if (c->preview_seeded) extra = rect_make(0, 0, c->w, c->h); }
	if (!c->edit_active && c->slice_ms > 0.0f && L == 0 && c->band_done && c->lvl[0] && d->nlayers >= 32) {
		uint64_t t0 = plat_ticks(), budget = (uint64_t)(c->slice_ms * (double)plat_tick_freq() / 1000.0);
		int done = cache_slice_bands_run(c, d, list, count, t0, budget);
		if (done < count) { c->slice_pending = true; count = done; }
	} else if (!c->edit_active && c->slice_ms > 0.0f && count > 16) {
		uint64_t t0 = plat_ticks(), budget = (uint64_t)(c->slice_ms * (double)plat_tick_freq() / 1000.0);
		uint64_t in_budget = (uint64_t)(fmax(32.0, c->slice_ms * 4.0) * (double)plat_tick_freq() / 1000.0);
		int done = 0;
		while (done < count) {
			int batch = imin(16, count - done);
			ComposeJob job = { c, d, list + done, L };
			par_for(batch, compose_tile, &job);
			done += batch;
			if (done < count && plat_ticks() - t0 >= (done >= in_view_count ? budget : in_budget)) break;
		}
		if (done >= 8) { c->tile_ms = (float)((double)(plat_ticks() - t0) * 1000.0 / (double)plat_tick_freq() / done); c->tile_ms_level = L; }
		if (done < count) {
			for (int j = done; j < count; j++) c->dirty[list[j]] = 1;
			c->slice_pending = true;
			count = done;
		}
	} else {
		uint64_t t0 = plat_ticks();
		bool any_cell = false;
		if (L == 0 && c->cell_dirty)
			for (int k = 0; k < count; k++) if (c->cell_dirty[list[k]] && c->cell_dirty[list[k]] != 0xFFFFu) { any_cell = true; break; }
		int bands = (!c->edit_active && !any_cell && L == 0 && count > 0 && count <= 4 && count < par_threads() && d->nlayers >= 128 &&
			(c->nchunks == 0 || c->tree.count > 0) && compose_tile_bands_enabled() && c->lvl[L])
			? iclamp(par_threads() / count, 1, 16) : 1;
		ComposeJob job = { c, d, list, L, bands };
		if (bands > 1) {
			if (c->cell_dirty) for (int k = 0; k < count; k++) c->cell_dirty[list[k]] = 0;
			par_for(count * bands, compose_tile_band, &job); PC_COUNT(C_TILES_COMPOSED, count);
		} else par_for(count, compose_tile, &job);
		if (!c->edit_active && count >= 8) {
			c->tile_ms = (float)((double)(plat_ticks() - t0) * 1000.0 / (double)plat_tick_freq() / count);
			c->tile_ms_level = L;
		}
	}
	Rect changed = { 0, 0, 0, 0 };
	for (int i = 0; i < count; i++) {
		int idx = list[i];
		changed = rect_union(changed, tile_rect(idx % c->tw, idx / c->tw));
		if (prog && !c->edit_active) c->pending[idx] = (uint8_t)L;
	}
	changed = rect_isect(changed, rect_make(0, 0, c->w, c->h));
	cache_refresh_mips(c, L, changed); c->generation++; PC_ZONE_END();
	return rect_union(changed, extra);
}
