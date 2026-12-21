/* Lazy .pcc layer backing store and parallel batch loader (see io_tiles.h). */
#define PC_MEM_TAG MEM_IO
#include "io_tiles.h"
#include "lz4.h"
#include "trace/trace.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

struct PccLazyFile {
	volatile long refs;
	PlatRw lock;
	wchar_t path[520];
	PlatRoFile *ro;
};

static PccLazyFile *pcc_lazy_file_open(const wchar_t *path) {
	PccLazyFile *pf = xcalloc(1, sizeof *pf);
	pf->refs = 1;
	if (path) wcsncpy(pf->path, path, 519);
	pf->ro = plat_ro_open(pf->path);
	return pf;
}

static PccLazyFile *pcc_lazy_file_retain(PccLazyFile *pf) {
	if (pf) plat_inc(&pf->refs);
	return pf;
}

void pcc_lazy_file_release(PccLazyFile *pf) {
	if (!pf || plat_dec(&pf->refs) > 0) return;
	if (pf->ro) plat_ro_close(pf->ro);
	xfree(pf);
}

static void pcc_lazy_file_close_handle(PccLazyFile *pf) {
	if (!pf) return;
	plat_rw_exclusive(&pf->lock);
	if (pf->ro) { plat_ro_close(pf->ro); pf->ro = NULL; }
	plat_rw_exclusive_done(&pf->lock);
}

static PlatRoFile *pcc_lazy_file_acquire(PccLazyFile *pf) {
	for (int tries = 0; tries < 4; tries++) {
		plat_rw_shared(&pf->lock);
		if (pf->ro) return pf->ro;
		plat_rw_shared_done(&pf->lock);
		plat_rw_exclusive(&pf->lock);
		if (!pf->ro) pf->ro = plat_ro_open(pf->path);
		bool have = pf->ro != NULL;
		plat_rw_exclusive_done(&pf->lock);
		if (!have) return NULL;
	}
	return NULL;
}

static bool pcc_read_lazy_tiles_ro(PlatRoFile *f, Surface *s, const PccLazyTile *recs, int n) {
	if (!f || !s || !recs || n <= 0) return n <= 0;
	size_t len = surface_tile_bytes(s), slot_max = lz4_bound(len);
	int bpp = pf_bpp(s->fmt);
	uint8_t *buf = xmalloc(slot_max);
	bool ok = true;
	for (int t = 0; ok && t < n; t++) {
		const PccLazyTile *r = &recs[t];
		bool fits = (r->kind == 0 && r->n == len) || (r->kind == 1 && r->n == (uint32_t)bpp && r->n <= len) || (r->kind == 2 && r->n > 0 && r->n <= slot_max);
		if (!fits || r->off < 0 || !plat_ro_read_at(f, (uint64_t)r->off, buf, r->n) || crc32_ieee(buf, r->n) != r->crc) { ok = false; break; }
		Tile *tile = NULL;
		if (r->kind == 1) {
			tile = tile_new(len);
			uint8_t *d = tile_pin_mut(tile);
			for (size_t p = 0; p < len; p += (size_t)bpp) memcpy(d + p, buf, (size_t)bpp);
			tile_unpin_mut(tile);
		} else if (r->kind == 2) {
			tile = tile_new_packed(len, buf, r->n);
		} else {
			tile = tile_new(len);
			memcpy(tile_pin_mut(tile), buf, len);
			tile_unpin_mut(tile);
		}
		if (!tile) { ok = false; break; }
		surface_put_tile_raw(s, r->x, r->y, tile);
	}
	xfree(buf);
	return ok;
}

typedef struct {
	PccLazyFile *file;
	PccLazyTile *px, *mask;
	int npx, nmask;
} PccLazyCtx;

static void pcc_lazy_close(void *ctx) {
	PccLazyCtx *c = (PccLazyCtx *)ctx;
	if (c && c->file) pcc_lazy_file_close_handle(c->file);
}

static void pcc_lazy_free(void *ctx) {
	PccLazyCtx *c = (PccLazyCtx *)ctx;
	if (!c) return;
	pcc_lazy_file_release(c->file);
	xfree(c->px);
	xfree(c->mask);
	xfree(c);
}

static bool pcc_lazy_decode(Layer *l, void *ctx) {
	PccLazyCtx *c = (PccLazyCtx *)ctx;
	if (!l || !c || !c->file) return false;
	bool has_px = c->npx > 0, has_mask = l->has_mask && c->nmask > 0;
	if (!has_px && !has_mask) return true;
	PlatRoFile *ro = pcc_lazy_file_acquire(c->file);
	if (!ro) return false;
	bool ok = true;
	Surface tmp_px = { 0 }, tmp_mask = { 0 };
	if (has_px) {
		surface_init(&tmp_px, l->pixels.fmt, NULL);
		memcpy(tmp_px.defbytes, l->pixels.defbytes, sizeof tmp_px.defbytes);
		ok = pcc_read_lazy_tiles_ro(ro, &tmp_px, c->px, c->npx);
	}
	if (ok && has_mask) {
		surface_init(&tmp_mask, l->mask.fmt, NULL);
		memcpy(tmp_mask.defbytes, l->mask.defbytes, sizeof tmp_mask.defbytes);
		ok = pcc_read_lazy_tiles_ro(ro, &tmp_mask, c->mask, c->nmask);
	}
	plat_rw_shared_done(&c->file->lock);
	if (!ok) {
		if (has_px) surface_free(&tmp_px);
		if (has_mask) surface_free(&tmp_mask);
		pcc_lazy_file_close_handle(c->file);
		return false;
	}
	if (has_px) { uint64_t v = l->pixels.ver; surface_free(&l->pixels); tmp_px.ver = v + 1; l->pixels = tmp_px; }
	if (has_mask) { uint64_t v = l->mask.ver; surface_free(&l->mask); tmp_mask.ver = v + 1; l->mask = tmp_mask; }
	return true;
}

void pcc_lazy_attach(Layer *l, const wchar_t *path, PccLazyFile **shared, PccLazyTile *px, int npx, PccLazyTile *mask, int nmask) {
	if (!l) { xfree(px); xfree(mask); return; }
	if (!px) npx = 0;
	if (!mask) nmask = 0;
	PccLazyFile *pf = (shared && *shared) ? *shared : pcc_lazy_file_open(path);
	if (shared && !*shared) *shared = pf;
	PccLazyCtx *c = xcalloc(1, sizeof *c);
	c->file = pcc_lazy_file_retain(pf);
	c->px = px; c->npx = npx; c->mask = mask; c->nmask = nmask;
	LayerLazy *lz = xcalloc(1, sizeof *lz);
	lz->refs = 1;
	lz->decode = pcc_lazy_decode; lz->close_handle = pcc_lazy_close; lz->free_ctx = pcc_lazy_free; lz->ctx = c;
	Rect b = rect_make(0, 0, 0, 0);
	for (int t = 0; t < npx; t++) b = rect_union(b, tile_rect(px[t].x, px[t].y));
	for (int t = 0; t < nmask; t++) b = rect_union(b, tile_rect(mask[t].x, mask[t].y));
	lz->bounds = b; lz->has_bounds = !rect_is_empty(b);
	l->lazy = lz;
	l->lazy_state = 0;
}

typedef struct {
	int64_t off;
	uint32_t n, crc;
	uint8_t kind;
	size_t len;
	int bpp;
	Surface *dst;
	int32_t x, y;
} LazyBatchRec;

static int cmp_lazy_rec(const void *a, const void *b) {
	int64_t oa = ((const LazyBatchRec *)a)->off, ob = ((const LazyBatchRec *)b)->off;
	return oa < ob ? -1 : oa > ob ? 1 : 0;
}

static void push_lazy_recs(LazyBatchRec *out, int *at, Surface *dst, const PccLazyTile *src, int n) {
	size_t len = surface_tile_bytes(dst);
	int bpp = pf_bpp(dst->fmt);
	for (int t = 0; t < n; t++) {
		LazyBatchRec *d = &out[(*at)++];
		d->off = src[t].off; d->n = src[t].n; d->crc = src[t].crc; d->kind = src[t].kind;
		d->len = len; d->bpp = bpp; d->dst = dst; d->x = src[t].x; d->y = src[t].y;
	}
}

static bool batch_read_group(PccLazyFile *pf, LazyBatchRec *recs, int nrecs, bool low_prio) {
	if (nrecs <= 0) return true;
	qsort(recs, (size_t)nrecs, sizeof *recs, cmp_lazy_rec);
	PlatRoFile *ro = pcc_lazy_file_acquire(pf);
	if (!ro) return false;
	TileReadBatch batch;
	pcc_batch_init(&batch);
	batch.prio = low_prio ? JOB_PRIO_PREFETCH : JOB_PRIO_COMMIT;
	bool ok = true;
	for (int i = 0; ok && i < nrecs; i++) {
		const LazyBatchRec *r = &recs[i];
		size_t slot_max = lz4_bound(r->len);
		bool fits = (r->kind == 0 && r->n == r->len) || (r->kind == 1 && r->n == (uint32_t)r->bpp && r->n <= r->len) || (r->kind == 2 && r->n > 0 && r->n <= slot_max);
		if (!fits || r->off < 0) { ok = false; break; }
		if (r->kind == 1) {
			uint8_t px[MAX_CHANNELS * 4] = { 0 };
			if (!plat_ro_read_at(ro, (uint64_t)r->off, px, r->n) || crc32_ieee(px, r->n) != r->crc) { ok = false; break; }
			Tile *tile = tile_new(r->len);
			uint8_t *d = tile_pin_mut(tile);
			for (size_t p = 0; p < r->len; p += (size_t)r->bpp) memcpy(d + p, px, (size_t)r->bpp);
			tile_unpin_mut(tile);
			surface_put_tile_raw(r->dst, r->x, r->y, tile);
			continue;
		}
		TileDecodeChunk *ch = &batch.chunks[batch.cur];
		if (ch->buf_used + r->n > ch->buf_cap) {
			size_t nc = ch->buf_cap ? ch->buf_cap * 2 : ((size_t)IO_DECODE_BATCH * (64u << 10));
			while (nc < ch->buf_used + r->n) nc *= 2;
			ch->buf = xrealloc(ch->buf, nc);
			ch->buf_cap = nc;
		}
		if (!plat_ro_read_at(ro, (uint64_t)r->off, ch->buf + ch->buf_used, r->n)) { ok = false; break; }
		TileDecodeItem *it = &ch->items[ch->count++];
		it->s = r->dst; it->tile = NULL; it->x = r->x; it->y = r->y;
		it->kind = r->kind; it->n = r->n; it->crc = r->crc; it->len = r->len; it->off = ch->buf_used;
		ch->buf_used += r->n;
		if (ch->count == IO_DECODE_BATCH && !pcc_submit_chunk(&batch)) ok = false;
	}
	if (ok) ok = pcc_batch_flush(&batch);
	pcc_batch_free(&batch);
	plat_rw_shared_done(&pf->lock);
	return ok;
}

typedef struct { Layer *l; Surface px, mask; bool has_px, has_mask; } LazyBatchLayer;

/* A claimed layer on its own: from another holder of its LayerLazy, else from the file. */
static bool finish_alone(Layer *l) {
	bool ok = layer_lazy_take(l);
	if (!ok && (ok = pcc_lazy_decode(l, l->lazy->ctx))) layer_lazy_share(l);
	if (!ok) layer_lazy_note_failure(l);
	plat_barrier(); plat_xchg(&l->lazy_state, ok ? 2 : 3);
	return ok;
}

static bool load_pcc_file_group(PccLazyFile *pf, Layer **ls, int n, bool low_prio) {
	LazyBatchLayer *bl = xcalloc((size_t)n, sizeof *bl);
	int total = 0;
	for (int k = 0; k < n; k++) {
		Layer *l = ls[k];
		PccLazyCtx *c = (PccLazyCtx *)l->lazy->ctx;
		bl[k].l = l;
		bl[k].has_px = c->npx > 0;
		bl[k].has_mask = l->has_mask && c->nmask > 0;
		if (bl[k].has_px) { surface_init(&bl[k].px, l->pixels.fmt, NULL); memcpy(bl[k].px.defbytes, l->pixels.defbytes, sizeof bl[k].px.defbytes); total += c->npx; }
		if (bl[k].has_mask) { surface_init(&bl[k].mask, l->mask.fmt, NULL); memcpy(bl[k].mask.defbytes, l->mask.defbytes, sizeof bl[k].mask.defbytes); total += c->nmask; }
	}
	LazyBatchRec *recs = total > 0 ? xmalloc(sizeof *recs * (size_t)total) : NULL;
	int at = 0;
	for (int k = 0; k < n; k++) {
		PccLazyCtx *c = (PccLazyCtx *)bl[k].l->lazy->ctx;
		if (bl[k].has_px) push_lazy_recs(recs, &at, &bl[k].px, c->px, c->npx);
		if (bl[k].has_mask) push_lazy_recs(recs, &at, &bl[k].mask, c->mask, c->nmask);
	}
	bool ok = batch_read_group(pf, recs, at, low_prio);
	xfree(recs);
	if (ok) {
		for (int k = 0; k < n; k++) {
			Layer *l = bl[k].l;
			if (bl[k].has_px) { uint64_t v = l->pixels.ver; surface_free(&l->pixels); bl[k].px.ver = v + 1; l->pixels = bl[k].px; }
			if (bl[k].has_mask) { uint64_t v = l->mask.ver; surface_free(&l->mask); bl[k].mask.ver = v + 1; l->mask = bl[k].mask; }
			layer_lazy_share(l);
			plat_barrier(); plat_xchg(&l->lazy_state, 2);
		}
		xfree(bl);
		return true;
	}
	for (int k = 0; k < n; k++) {
		if (bl[k].has_px) surface_free(&bl[k].px);
		if (bl[k].has_mask) surface_free(&bl[k].mask);
	}
	xfree(bl);
	pcc_lazy_file_close_handle(pf);
	bool all_ok = true;
	for (int k = 0; k < n; k++) {
		Layer *l = ls[k];
		if (!finish_alone(l)) all_ok = false;
	}
	return all_ok;
}

/* Of the layers claimed for loading, keep one per LayerLazy: the others take its tiles afterwards.
 * Moves them to the end of ls and returns how many are left to read. */
static int split_shared(Layer **ls, int n) {
	int keep = 0;
	for (int i = 0; i < n; i++) {
		bool again = false;
		for (int j = 0; ls[i]->lazy->refs > 1 && !again && j < keep; j++) again = ls[j]->lazy == ls[i]->lazy;
		if (again) continue;
		Layer *t = ls[keep]; ls[keep++] = ls[i]; ls[i] = t;
	}
	return keep;
}

bool pcc_load_layers_batch(Layer *const *layers, int count, bool retry_failed, bool low_prio) {
	if (!layers || count <= 0) return true;
	Layer **claimed = xmalloc(sizeof(Layer *) * (size_t)count);
	int nc = 0;
	bool all_ok = true;
	for (int i = 0; i < count; i++) {
		Layer *l = layers[i];
		if (!l || !l->lazy || l->lazy_state == 2) continue;
		if (l->lazy->decode != pcc_lazy_decode) {
			if (retry_failed) all_ok = layer_retry_load(l) && all_ok;
			else { layer_ensure_loaded(l); if (l->lazy_state != 2) all_ok = false; }
			continue;
		}
		if (retry_failed && l->lazy_state == 3) { pcc_lazy_close(l->lazy->ctx); plat_cas(&l->lazy_state, 0, 3); }
		if (plat_cas(&l->lazy_state, 1, 0) == 0) {
			if (layer_lazy_take(l)) { plat_barrier(); plat_xchg(&l->lazy_state, 2); }
			else claimed[nc++] = l;
		}
		else if (retry_failed) { layer_ensure_loaded_slow(l); if (l->lazy_state != 2) all_ok = false; }
	}
	int nall = nc;
	nc = split_shared(claimed, nc);
	if (nc > 0) {
		PC_ZONE_BEGIN("io.pcc.lazy_batch", CAT_IO);
		bool *done = xcalloc((size_t)nc, 1);
		Layer **grp = xmalloc(sizeof(Layer *) * (size_t)nc);
		for (int i = 0; i < nc; i++) {
			if (done[i]) continue;
			PccLazyFile *pf = ((PccLazyCtx *)claimed[i]->lazy->ctx)->file;
			int ng = 0;
			for (int j = i; j < nc; j++) {
				if (!done[j] && ((PccLazyCtx *)claimed[j]->lazy->ctx)->file == pf) { grp[ng++] = claimed[j]; done[j] = 1; }
			}
			if (!load_pcc_file_group(pf, grp, ng, low_prio)) all_ok = false;
		}
		xfree(grp); xfree(done);
		PC_ZONE_END();
	}
	for (int i = nc; i < nall; i++) if (!finish_alone(claimed[i])) all_ok = false;
	xfree(claimed);
	return all_ok;
}

bool pcc_prepare_save_layers(const Document *d, char *err, size_t errcap) {
	pcc_load_layers_batch((Layer *const *)d->layers, d->nlayers, true, false);
	for (int i = 0; i < d->nlayers; i++) {
		if (!layer_retry_load((Layer *)d->layers[i])) {
			if (err && errcap) snprintf(err, errcap, "Could not save: layer \"%s\" could not be read from disk.", d->layers[i]->name);
			return false;
		}
	}
	return true;
}

void pcc_set_io_error(char *err, size_t errcap, int err_no, const char *fallback) {
	if (!err || !errcap || err[0]) return;
	if (err_no == ENOSPC) snprintf(err, errcap, "Could not write the document: the disk is full.");
	else if (err_no == EACCES || err_no == EPERM) snprintf(err, errcap, "Could not write the document: access denied.");
	else if (err_no == EROFS) snprintf(err, errcap, "Could not write the document: the disk is read-only.");
	else if (err_no == ENOENT) snprintf(err, errcap, "Could not write the document: the folder does not exist.");
	else snprintf(err, errcap, "%s", fallback);
}
