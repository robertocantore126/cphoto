/* Incremental layer-index bit updates on single insert, remove, or reorder (Plan 2.6). */
#define PC_MEM_TAG MEM_CACHE
#include "compose.h"

static bool idx_fx(const Layer *l) {
	return l->fx && l->fx->on && l->opacity > 0.0f && l->fx_stack && (l->fx_stack->next > 0 || l->fx_stack->nover > 0);
}

static void bit_insert(uint64_t *dst, int words, int at) {
	int w0 = at >> 6, b0 = at & 63;
	uint64_t low = b0 ? ((1ULL << b0) - 1ULL) : 0ULL;
	for (int w = words - 1; w > w0; w--) dst[w] = (dst[w] << 1) | (dst[w - 1] >> 63);
	dst[w0] = (dst[w0] & low) | ((dst[w0] & ~low) << 1);
}

static void bit_remove(uint64_t *dst, int words, int at) {
	int w0 = at >> 6, b0 = at & 63;
	uint64_t low = b0 ? ((1ULL << b0) - 1ULL) : 0ULL;
	uint64_t carry = (w0 + 1 < words) ? (dst[w0 + 1] << 63) : 0ULL;
	dst[w0] = (dst[w0] & low) | ((dst[w0] >> 1) & ~low) | carry;
	for (int w = w0 + 1; w < words; w++) {
		carry = (w + 1 < words) ? (dst[w + 1] << 63) : 0ULL;
		dst[w] = (dst[w] >> 1) | carry;
	}
}

static void idx_mark_inserted(CompCache *c, const Layer *l, int words, size_t ntiles, int at) {
	if (!l->visible) return;
	bool local = l->kind == LAYER_RASTER && !idx_fx(l) && l->pixels.def[pf_channels(l->pixels.fmt) - 1] == 0.0f;
	uint64_t bit = 1ULL << (at & 63);
	int w = at >> 6;
	if (!local) {
		for (size_t t = 0; t < ntiles; t++) c->idx_tiles[t * (size_t)words + (size_t)w] |= bit;
		return;
	}
	layer_ensure_loaded(l);
	const Surface *s = &l->pixels;
	if (!s->slots || s->count == 0) return;
	for (int k = 0; k < s->cap; k++) {
		if (!s->slots[k].t) continue;
		int x0 = imax(0, s->slots[k].x * TILE_SIZE + l->ox), y0 = imax(0, s->slots[k].y * TILE_SIZE + l->oy);
		int x1 = imin(c->w, s->slots[k].x * TILE_SIZE + l->ox + TILE_SIZE), y1 = imin(c->h, s->slots[k].y * TILE_SIZE + l->oy + TILE_SIZE);
		if (x0 >= x1 || y0 >= y1) continue;
		for (int ty = tile_of(y0); ty <= tile_of(y1 - 1); ty++)
			for (int tx = tile_of(x0); tx <= tile_of(x1 - 1); tx++)
				c->idx_tiles[((size_t)ty * (size_t)c->tw + (size_t)tx) * (size_t)words + (size_t)w] |= bit;
	}
}

static bool idx_insert(CompCache *c, const Document *d, int old_n, int words, size_t ntiles) {
	int at = 0;
	while (at < old_n && c->id_snap[at].id == d->layers[at]->id && c->id_snap[at].parent_id == d->layers[at]->parent_id) at++;
	for (int k = at; k < old_n; k++)
		if (c->id_snap[k].id != d->layers[k + 1]->id || c->id_snap[k].parent_id != d->layers[k + 1]->parent_id) return false;
	const Layer *l = d->layers[at];
	if (l->parent_id != 0 || l->clipped) return false;
	if (at + 1 < d->nlayers && d->layers[at + 1]->clipped && d->layers[at + 1]->parent_id == 0) return false;
	for (size_t t = 0; t < ntiles; t++) bit_insert(c->idx_tiles + t * (size_t)words, words, at);
	idx_mark_inserted(c, l, words, ntiles, at);
	c->idx_nlayers = d->nlayers;
	return true;
}

static bool idx_remove(CompCache *c, const Document *d, int old_n, int words, size_t ntiles) {
	int at = 0;
	while (at < d->nlayers && c->id_snap[at].id == d->layers[at]->id && c->id_snap[at].parent_id == d->layers[at]->parent_id) at++;
	for (int k = at; k < d->nlayers; k++)
		if (c->id_snap[k + 1].id != d->layers[k]->id || c->id_snap[k + 1].parent_id != d->layers[k]->parent_id) return false;
	if (at < d->nlayers && d->layers[at]->clipped && d->layers[at]->parent_id == 0) return false;
	if (old_n <= 0) return false;
	for (size_t t = 0; t < ntiles; t++) bit_remove(c->idx_tiles + t * (size_t)words, words, at);
	c->idx_nlayers = d->nlayers;
	return true;
}

static bool same_layer_idx(const LayerIdent *o, const Layer *l) {
	return o->px_ver == l->pixels.ver && o->ox == l->ox && o->oy == l->oy &&
		((o->meta_hash != 0) ? (l->gen == o->gen) : true);
}

static bool idx_move(CompCache *c, const Document *d, int n, int words, size_t ntiles) {
	int lo = 0, hi = n - 1;
	while (lo < n && c->id_snap[lo].id == d->layers[lo]->id && c->id_snap[lo].parent_id == d->layers[lo]->parent_id) lo++;
	if (lo >= n) return true;
	while (hi > lo && c->id_snap[hi].id == d->layers[hi]->id && c->id_snap[hi].parent_id == d->layers[hi]->parent_id) hi--;
	int from = -1, to = -1;
	bool fwd = c->id_snap[lo].id == d->layers[hi]->id && c->id_snap[lo].parent_id == d->layers[hi]->parent_id;
	bool bwd = c->id_snap[hi].id == d->layers[lo]->id && c->id_snap[hi].parent_id == d->layers[lo]->parent_id;
	if (fwd) {
		for (int k = lo; k < hi; k++)
			if (c->id_snap[k + 1].id != d->layers[k]->id || c->id_snap[k + 1].parent_id != d->layers[k]->parent_id || !same_layer_idx(&c->id_snap[k + 1], d->layers[k])) { fwd = false; break; }
		if (fwd && same_layer_idx(&c->id_snap[lo], d->layers[hi])) { from = lo; to = hi; }
	}
	if (from < 0 && bwd) {
		for (int k = lo; k < hi; k++)
			if (c->id_snap[k].id != d->layers[k + 1]->id || c->id_snap[k].parent_id != d->layers[k + 1]->parent_id || !same_layer_idx(&c->id_snap[k], d->layers[k + 1])) { bwd = false; break; }
		if (bwd && same_layer_idx(&c->id_snap[hi], d->layers[lo])) { from = hi; to = lo; }
	}
	if (from < 0) return false;
	for (int k = lo; k <= hi; k++)
		if (d->layers[k]->parent_id != 0 || d->layers[k]->clipped) return false;
	int fw = from >> 6, fb = from & 63, tw = to >> 6;
	uint64_t tbit = 1ULL << (to & 63);
	for (size_t t = 0; t < ntiles; t++) {
		uint64_t *dst = c->idx_tiles + t * (size_t)words;
		uint64_t b = (dst[fw] >> fb) & 1ULL;
		bit_remove(dst, words, from);
		bit_insert(dst, words, to);
		if (b) dst[tw] |= tbit;
	}
	c->idx_nlayers = d->nlayers;
	return true;
}

bool cache_idx_try_struct(CompCache *c, const Document *d) {
	if (!c || !d || !c->idx_tiles || c->idx_dirty || c->idx_edit_dirty || !c->id_snap) return false;
	if (c->id_doc_id != d->id || c->id_w != d->w || c->id_h != d->h ||
	    c->id_mode != (int)d->mode || c->id_depth != (int)d->depth) return false;
	if (c->idx_tw != c->tw || c->idx_th != c->th || c->id_nlayers <= 0 || d->nlayers <= 0) return false;
	int words = (d->nlayers + 63) >> 6;
	if (words != c->idx_words || c->idx_nlayers != c->id_nlayers) return false;
	size_t ntiles = (size_t)c->tw * (size_t)c->th;
	if (d->nlayers == c->id_nlayers + 1) return idx_insert(c, d, c->id_nlayers, words, ntiles);
	if (d->nlayers == c->id_nlayers - 1) return idx_remove(c, d, c->id_nlayers, words, ntiles);
	if (d->nlayers == c->id_nlayers) return idx_move(c, d, d->nlayers, words, ntiles);
	return false;
}
