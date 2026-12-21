/* .pcc 06 tile records (see io_tiles.h). */
#define PC_MEM_TAG MEM_IO
#include "io_tiles.h"
#include "lz4.h"
#include "trace/trace.h"
#include <wchar.h>

static bool wr(FILE *f, const void *p, size_t n) { return fwrite(p, 1, n, f) == n; }
static bool rd(FILE *f, void *p, size_t n) { return fread(p, 1, n, f) == n; }

static void prepare(TileCodec *c, const Surface *s) {
	size_t len = surface_tile_bytes(s), slot = lz4_bound(len);
	c->len = len;
	c->bpp = pf_bpp(s->fmt);
	c->lazy = !cphoto_env_on("CPHOTO_NO_LAZY_TILES");
	if (c->slot < slot) {
		xfree(c->buf);
		c->buf = xmalloc(slot * CODEC_BATCH);
		c->slot = slot;
	}
}

void codec_free(TileCodec *c) {
	xfree(c->buf);
	memset(c, 0, sizeof *c);
}

static void encode_item(void *ctx, int i) {
	TileCodec *c = ctx;
	uint8_t *out = c->buf + (size_t)i * c->slot;
	Tile *t = c->tiles[i];
	uint8_t uni = *(volatile uint8_t *)&t->is_uniform; plat_barrier(); /* pairs with the evictor's: the value is set before the flag */
	if (uni) { /* R4.2: uniform tile: write its one pixel without expanding it */
		uint32_t uv = *(volatile uint32_t *)&t->uniform_px;
		c->kind[i] = 1; c->n[i] = (uint32_t)c->bpp; memset(out, 0, c->bpp);
		memcpy(out, &uv, c->bpp < 4 ? c->bpp : 4);
		c->crc[i] = crc32_ieee(out, c->n[i]);
		return;
	}
	const uint8_t *d = tile_pin(t);
	if (tile_bytes_uniform(d, c->bpp)) {
		c->kind[i] = 1;
		c->n[i] = (uint32_t)c->bpp;
		memcpy(out, d, c->bpp);
	} else {
		size_t n = lz4_compress(d, c->len, out);
		if (n < c->len) {
			c->kind[i] = 2;
			c->n[i] = (uint32_t)n;
		} else { /* incompressible: store it as it is */
			c->kind[i] = 0;
			c->n[i] = (uint32_t)c->len;
			memcpy(out, d, c->len);
		}
	}
	tile_unpin(c->tiles[i]);
	c->crc[i] = crc32_ieee(out, c->n[i]);
}

static int g_stream_save_override = -1;
void pcc_set_stream_save_override(int mode) { g_stream_save_override = mode; }

static bool stream_save_on(void) {
	if (g_stream_save_override >= 0) return g_stream_save_override != 0;
	return true;
}

static bool write_batch(FILE *f, const TileCodec *c, const uint8_t *buf, const int32_t (*xy)[2],
	const uint8_t *kind, const uint32_t *n, const uint32_t *crc, int nb, TileCodec *stats) {
	bool ok = true;
	for (int i = 0; ok && i < nb; i++) {
		ok = wr(f, xy[i], 8) && wr(f, &kind[i], 1) && wr(f, &n[i], 4) && wr(f, &crc[i], 4) && wr(f, buf + (size_t)i * c->slot, n[i]);
		if (kind[i] == 0) stats->raw++;
		else if (kind[i] == 1) stats->uniform++;
		else stats->packed++;
	}
	return ok;
}

static bool flush_write(FILE *f, TileCodec *c, int nb, bool par) {
	if (par) par_for(nb, encode_item, c);
	else for (int i = 0; i < nb; i++) encode_item(c, i);
	return write_batch(f, c, c->buf, c->xy, c->kind, c->n, c->crc, nb, c);
}

typedef struct {
	uint8_t *buf;
	int32_t xy[CODEC_BATCH][2];
	uint8_t kind[CODEC_BATCH];
	uint32_t n[CODEC_BATCH], crc[CODEC_BATCH];
	int nb;
} StreamSlot;

typedef struct {
	FILE *f;
	TileCodec *c;
	StreamSlot slots[2];
	void *ev_ready[2], *ev_free[2], *ev_exit;
	volatile long stop;
	bool ok;
} StreamWriter;

static void stream_writer_fn(void *ctx) {
	StreamWriter *sw = ctx;
	int idx = 0;
	for (;;) {
		plat_event_wait(sw->ev_ready[idx], 0xFFFFFFFFu);
		if (sw->slots[idx].nb < 0) break;
		if (sw->ok && sw->slots[idx].nb > 0)
			sw->ok = write_batch(sw->f, sw->c, sw->slots[idx].buf, sw->slots[idx].xy,
				sw->slots[idx].kind, sw->slots[idx].n, sw->slots[idx].crc, sw->slots[idx].nb, sw->c);
		plat_event_set(sw->ev_free[idx]);
		idx ^= 1;
	}
	plat_event_set(sw->ev_exit);
}

static bool pcc_write_tiles_stream(FILE *f, const Surface *s, TileCodec *c) {
	StreamWriter sw;
	memset(&sw, 0, sizeof sw);
	sw.f = f;
	sw.c = c;
	sw.ok = true;
	sw.slots[0].buf = c->buf;
	sw.slots[1].buf = xmalloc(c->slot * CODEC_BATCH);
	for (int j = 0; j < 2; j++) {
		sw.ev_ready[j] = plat_event_create();
		sw.ev_free[j] = plat_event_create();
		plat_event_set(sw.ev_free[j]);
	}
	sw.ev_exit = plat_event_create();
	bool started = sw.ev_exit && sw.ev_ready[0] && sw.ev_ready[1] && sw.ev_free[0] && sw.ev_free[1] &&
		plat_thread_start(stream_writer_fn, &sw, "pcc_save");
	if (!started) {
		xfree(sw.slots[1].buf);
		for (int j = 0; j < 2; j++) {
			if (sw.ev_ready[j]) plat_event_destroy(sw.ev_ready[j]);
			if (sw.ev_free[j]) plat_event_destroy(sw.ev_free[j]);
		}
		if (sw.ev_exit) plat_event_destroy(sw.ev_exit);
		return false;
	}
	int idx = 0, nb = 0;
	uint8_t *orig_buf = c->buf;
	plat_event_wait(sw.ev_free[idx], 0xFFFFFFFFu);
	c->buf = sw.slots[idx].buf;
	for (int k = 0; k < s->cap; k++) {
		if (!s->slots[k].t) continue;
		c->tiles[nb] = s->slots[k].t;
		c->xy[nb][0] = s->slots[k].x;
		c->xy[nb][1] = s->slots[k].y;
		if (++nb == CODEC_BATCH) {
			par_for(nb, encode_item, c);
			memcpy(sw.slots[idx].xy, c->xy, (size_t)nb * sizeof(c->xy[0]));
			memcpy(sw.slots[idx].kind, c->kind, (size_t)nb);
			memcpy(sw.slots[idx].n, c->n, (size_t)nb * sizeof(uint32_t));
			memcpy(sw.slots[idx].crc, c->crc, (size_t)nb * sizeof(uint32_t));
			sw.slots[idx].nb = nb;
			plat_event_set(sw.ev_ready[idx]);
			idx ^= 1;
			nb = 0;
			plat_event_wait(sw.ev_free[idx], 0xFFFFFFFFu);
			c->buf = sw.slots[idx].buf;
		}
	}
	if (nb > 0) {
		par_for(nb, encode_item, c);
		memcpy(sw.slots[idx].xy, c->xy, (size_t)nb * sizeof(c->xy[0]));
		memcpy(sw.slots[idx].kind, c->kind, (size_t)nb);
		memcpy(sw.slots[idx].n, c->n, (size_t)nb * sizeof(uint32_t));
		memcpy(sw.slots[idx].crc, c->crc, (size_t)nb * sizeof(uint32_t));
		sw.slots[idx].nb = nb;
		plat_event_set(sw.ev_ready[idx]);
		idx ^= 1;
		plat_event_wait(sw.ev_free[idx], 0xFFFFFFFFu);
	}
	sw.slots[idx].nb = -1;
	plat_event_set(sw.ev_ready[idx]);
	plat_event_wait(sw.ev_exit, 0xFFFFFFFFu);
	c->buf = orig_buf;
	xfree(sw.slots[1].buf);
	for (int j = 0; j < 2; j++) {
		plat_event_destroy(sw.ev_ready[j]);
		plat_event_destroy(sw.ev_free[j]);
	}
	plat_event_destroy(sw.ev_exit);
	return sw.ok;
}

bool pcc_write_tiles(FILE *f, const Surface *s, TileCodec *c) {
	PC_ZONE_BEGIN("io.pcc.write_tiles", CAT_IO);
	prepare(c, s);
	bool stream = stream_save_on();
	bool ok = true;
	if (stream && s->count > CODEC_BATCH) {
		ok = pcc_write_tiles_stream(f, s, c);
	} else {
		int nb = 0;
		for (int k = 0; ok && k < s->cap; k++) {
			if (!s->slots[k].t) continue;
			c->tiles[nb] = s->slots[k].t;
			c->xy[nb][0] = s->slots[k].x;
			c->xy[nb][1] = s->slots[k].y;
			if (++nb == CODEC_BATCH) { ok = flush_write(f, c, nb, stream); nb = 0; }
		}
		if (ok && nb) ok = flush_write(f, c, nb, stream);
	}
	PC_LOG(PC_LOG_PCC, "write_tiles count=%d stream=%d ok=%d", s->count, stream ? 1 : 0, ok ? 1 : 0);
	PC_ZONE_END();
	return ok;
}

static void decode_item(void *ctx, int i) {
	TileCodec *c = ctx;
	const uint8_t *in = c->buf + (size_t)i * c->slot;
	c->ok[i] = crc32_ieee(in, c->n[i]) == c->crc[i];
	if (c->kind[i] == 1 || !c->ok[i]) return;
	if (c->kind[i] == 2 && c->lazy) {
		if (c->n[i] == 0) { c->ok[i] = false; return; }
		c->tiles[i] = tile_new_packed(c->len, in, c->n[i]);
		return;
	}
	uint8_t *d = tile_pin_mut_discard(c->tiles[i]);
	if (c->kind[i] == 0) {
		memcpy(d, in, c->len);
	} else {
		c->ok[i] = lz4_decompress(in, c->n[i], d, c->len) == c->len;
	}
	tile_unpin_mut(c->tiles[i]);
}

/* One record: header checked against the tile size before its bytes are read. */
static bool read_record(FILE *f, TileCodec *c, int i) {
	if (!rd(f, c->xy[i], 8) || !rd(f, &c->kind[i], 1) || !rd(f, &c->n[i], 4) || !rd(f, &c->crc[i], 4)) return false;
	uint32_t n = c->n[i];
	bool fits = (c->kind[i] == 0 && n == c->len) || (c->kind[i] == 1 && n == (uint32_t)c->bpp) ||
		(c->kind[i] == 2 && n > 0 && n <= c->slot);
	return fits && rd(f, c->buf + (size_t)i * c->slot, n);
}

bool pcc_read_tiles(FILE *f, Surface *s, int count, TileCodec *c, TileInterner *in) {
	if (count < 0 || count > (1 << 24)) return false;
	prepare(c, s);
	bool ok = true;
	for (int done = 0; ok && done < count;) {
		int nb = imin(CODEC_BATCH, count - done);
		for (int i = 0; ok && i < nb; i++) {
			ok = read_record(f, c, i);
			if (!ok) break;
			if (c->kind[i] == 1) {
				surface_put_tile(s, c->xy[i][0], c->xy[i][1], interner_tile(in, s, c->buf + (size_t)i * c->slot));
				c->uniform++;
			} else if (c->kind[i] == 2 && c->lazy) {
				c->tiles[i] = NULL;
				c->packed++;
			} else {
				c->tiles[i] = surface_tile_mut(s, c->xy[i][0], c->xy[i][1]);
				if (c->kind[i] == 0) c->raw++;
				else c->packed++;
			}
		}
		if (!ok) break;
		par_for(nb, decode_item, c);
		for (int i = 0; i < nb; i++) {
			ok = ok && c->ok[i];
			if (c->kind[i] == 2 && c->lazy && c->tiles[i])
				surface_put_tile(s, c->xy[i][0], c->xy[i][1], c->tiles[i]);
		}
		done += nb;
	}
	return ok;
}

bool pcc_write_preview(FILE *f, const Surface *s, TileCodec *c) {
	if (!s || s->count <= 0) {
		uint8_t has = 0;
		return wr(f, &has, 1);
	}
	Surface lvl1;
	surface_pyr_build_lvl1(s, &lvl1);
	uint8_t has = lvl1.count > 0 ? 1 : 0;
	bool ok = wr(f, &has, 1);
	if (ok && has) {
		int32_t cnt = lvl1.count;
		ok = wr(f, &cnt, 4) && pcc_write_tiles(f, &lvl1, c);
	}
	surface_free(&lvl1);
	return ok;
}

bool pcc_read_preview(FILE *f, Surface *s, TileCodec *c, TileInterner *in) {
	uint8_t has = 0;
	if (!rd(f, &has, 1)) return false;
	if (!has) return true;
	int32_t cnt = 0;
	if (!rd(f, &cnt, 4) || cnt < 0 || cnt > (1 << 24)) return false;
	float def_rgba[4];
	pf_to_rgba(s->fmt, s->def, def_rgba);
	Surface lvl1;
	surface_init(&lvl1, pf_make(MODE_RGB, SAMPLE_U8, true), def_rgba);
	bool ok = pcc_read_tiles(f, &lvl1, cnt, c, in);
	if (ok) surface_pyr_set_lvl1(s, &lvl1);
	else surface_free(&lvl1);
	return ok;
}

static void batch_decode_worker(void *ctx, int i) {
	PC_ZONE_BEGIN("io.pcc.decode_batch", CAT_WORKER);
	TileDecodeChunk *ch = (TileDecodeChunk *)ctx;
	TileDecodeItem *it = &ch->items[i];
	const uint8_t *in = ch->buf + it->off;
	if (crc32_ieee(in, it->n) != it->crc) {
		plat_xchg(&ch->failed, 1);
		PC_ZONE_END();
		return;
	}
	if (it->kind == 2 && ch->lazy) {
		if (it->n == 0) plat_xchg(&ch->failed, 1);
		else it->tile = tile_new_packed(it->len, in, it->n);
		PC_ZONE_END();
		return;
	}
	Tile *t = tile_new(it->len);
	uint8_t *d = tile_pin_mut(t);
	bool ok = (it->kind == 0) ? (memcpy(d, in, it->len), true) : (lz4_decompress(in, it->n, d, it->len) == it->len);
	tile_unpin_mut(t);
	if (ok) it->tile = t;
	else {
		tile_release(t);
		plat_xchg(&ch->failed, 1);
	}
	PC_ZONE_END();
}

static bool finish_chunk(TileReadBatch *b, int slot) {
	TileDecodeChunk *ch = &b->chunks[slot];
	job_wait(ch->jh);
	ch->jh = JOB_HANDLE_NONE;
	bool ok = ch->failed == 0;
	for (int i = 0; i < ch->count; i++) {
		TileDecodeItem *it = &ch->items[i];
		if (ok && it->tile) surface_put_tile_raw(it->s, it->x, it->y, it->tile);
		else if (it->tile) tile_release(it->tile);
		it->tile = NULL;
	}
	ch->count = 0;
	ch->buf_used = 0;
	ch->failed = 0;
	return ok;
}

static bool submit_chunk(TileReadBatch *b) {
	TileDecodeChunk *ch = &b->chunks[b->cur];
	if (ch->count == 0) return true;
	int next = b->cur ^ 1;
	if (!finish_chunk(b, next)) return false;
	ch->lazy = b->lazy;
	ch->failed = 0;
	PC_COUNT(C_IO_DECODE_BATCHES, 1);
	JobDesc jd = { JOB_PRIO_COMMIT, ch->count, batch_decode_worker, NULL, ch, 0, NULL };
	ch->jh = job_submit(&jd);
	b->cur = next;
	return true;
}

void pcc_batch_init(TileReadBatch *b) {
	memset(b, 0, sizeof *b);
	b->lazy = !cphoto_env_on("CPHOTO_NO_LAZY_TILES");
}

bool pcc_batch_flush(TileReadBatch *b) {
	if (!b) return true;
	bool ok0 = finish_chunk(b, b->cur ^ 1);
	if (!ok0) { finish_chunk(b, b->cur); return false; }
	if (!submit_chunk(b)) return false;
	return finish_chunk(b, b->cur ^ 1);
}

static void abort_chunk(TileReadBatch *b, int slot) {
	TileDecodeChunk *ch = &b->chunks[slot];
	job_wait(ch->jh);
	ch->jh = JOB_HANDLE_NONE;
	for (int i = 0; i < ch->count; i++) {
		if (ch->items[i].tile) tile_release(ch->items[i].tile);
		ch->items[i].tile = NULL;
	}
	ch->count = 0;
	ch->buf_used = 0;
	ch->failed = 0;
}

void pcc_batch_free(TileReadBatch *b) {
	if (!b) return;
	for (int k = 0; k < 2; k++) {
		abort_chunk(b, k);
		xfree(b->chunks[k].buf);
	}
	memset(b, 0, sizeof *b);
}

bool pcc_skip_tiles(FILE *f, Surface *s, int count, PccLazyTile **out, int *out_n) {
	if (out) *out = NULL;
	if (out_n) *out_n = 0;
	if (!f || !s || count < 0) return false;
	if (count == 0) return true;
	PccLazyTile *r = xmalloc_try((size_t)count * sizeof *r);
	if (!r) return false;
	size_t len = surface_tile_bytes(s), slot_max = lz4_bound(len);
	int bpp = pf_bpp(s->fmt);
	bool ok = true;
	for (int t = 0; ok && t < count; t++) {
		int32_t xy[2];
		uint8_t kind = 0;
		uint32_t n = 0, crc = 0;
		ok = rd(f, xy, 8) && rd(f, &kind, 1) && rd(f, &n, 4) && rd(f, &crc, 4);
		if (!ok) break;
		bool fits = (kind == 0 && n == len) || (kind == 1 && n == (uint32_t)bpp && n <= MAX_CHANNELS * 4u) || (kind == 2 && n > 0 && n <= slot_max);
		if (!fits) { ok = false; break; }
		r[t].x = xy[0]; r[t].y = xy[1]; r[t].kind = kind; r[t].n = n; r[t].crc = crc;
		r[t].off = _ftelli64(f);
		if (r[t].off < 0 || _fseeki64(f, (long long)n, SEEK_CUR) != 0) { ok = false; break; }
	}
	if (!ok) { xfree(r); return false; }
	if (out) *out = r; else xfree(r);
	if (out_n) *out_n = count;
	return true;
}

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

bool pcc_prepare_save_layers(const Document *d, char *err, size_t errcap) {
	for (int i = 0; i < d->nlayers; i++) {
		if (!layer_retry_load((Layer *)d->layers[i])) {
			if (err && errcap) snprintf(err, errcap, "Could not save: layer \"%s\" could not be read from disk.", d->layers[i]->name);
			return false;
		}
	}
	return true;
}

bool pcc_batch_read_tiles(FILE *f, Surface *s, int count, TileReadBatch *b, TileInterner *in) {
	if (count < 0) return false;
	if (count == 0) return true;
	PC_ZONE_BEGIN("io.pcc.read_tiles", CAT_IO);
	size_t len = surface_tile_bytes(s), slot_max = lz4_bound(len);
	int bpp = pf_bpp(s->fmt);
	bool ok = true;
	for (int t = 0; ok && t < count; t++) {
		int32_t xy[2];
		uint8_t kind = 0;
		uint32_t n = 0, crc = 0;
		ok = rd(f, xy, 8) && rd(f, &kind, 1) && rd(f, &n, 4) && rd(f, &crc, 4);
		if (!ok) break;
		bool fits = (kind == 0 && n == len) || (kind == 1 && n == (uint32_t)bpp && n <= MAX_CHANNELS * 4u) || (kind == 2 && n > 0 && n <= slot_max);
		if (!fits) { ok = false; break; }
		if (kind == 1) {
			uint8_t px[MAX_CHANNELS * 4] = { 0 };
			if (!rd(f, px, n) || crc32_ieee(px, n) != crc) { ok = false; break; }
			surface_put_tile(s, xy[0], xy[1], interner_tile(in, s, px));
			b->uniform++;
			continue;
		}
		TileDecodeChunk *ch = &b->chunks[b->cur];
		if (ch->buf_used + n > ch->buf_cap) {
			size_t nc = ch->buf_cap ? ch->buf_cap * 2 : ((size_t)IO_DECODE_BATCH * (64u << 10));
			while (nc < ch->buf_used + n) nc *= 2;
			ch->buf = xrealloc(ch->buf, nc);
			ch->buf_cap = nc;
		}
		if (!rd(f, ch->buf + ch->buf_used, n)) { ok = false; break; }
		TileDecodeItem *it = &ch->items[ch->count++];
		it->s = s; it->tile = NULL; it->x = xy[0]; it->y = xy[1];
		it->kind = kind; it->n = n; it->crc = crc; it->len = len; it->off = ch->buf_used;
		ch->buf_used += n;
		if (kind == 0) b->raw++;
		else b->packed++;
		if (ch->count == IO_DECODE_BATCH && !submit_chunk(b)) ok = false;
	}
	PC_ZONE_END();
	return ok;
}

bool pcc_batch_read_preview(FILE *f, Surface *s, TileReadBatch *b, TileInterner *in) {
	uint8_t has = 0;
	if (!rd(f, &has, 1)) return false;
	if (!has) return true;
	int32_t cnt = 0;
	if (!rd(f, &cnt, 4) || cnt < 0 || cnt > (1 << 24)) return false;
	Surface *lvl1 = surface_pyr_alloc_lvl1(s);
	return pcc_batch_read_tiles(f, lvl1, cnt, b, in);
}

bool pcc_check_smart_raw_save(const Document *d, char *err, size_t errcap) {
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		if (!l->smart) continue;
		if (l->smart->raw_len > (size_t)SMART_RAW_MAX) {
			if (err && errcap) snprintf(err, errcap, "Could not save: Smart Object \"%s\" contents exceed 1 GB.", l->name);
			return false;
		}
		if (l->smart->raw_len > 0 && !l->smart->raw) {
			if (err && errcap) snprintf(err, errcap, "Could not save: Smart Object \"%s\" contents are missing.", l->name);
			return false;
		}
	}
	return true;
}

bool pcc_rd_smart_raw(FILE *f, SmartData *sm, int32_t raw_len, int64_t file_size, char *err, size_t errcap) {
	sm->raw_len = 0;
	if (raw_len < 0) {
		if (err && errcap) snprintf(err, errcap, "Invalid Smart Object contents length.");
		return false;
	}
	if ((int64_t)raw_len > SMART_RAW_MAX) {
		if (err && errcap) snprintf(err, errcap, "Smart Object contents exceed the 1 GB limit.");
		return false;
	}
	if (raw_len == 0) return true;
	int64_t pos = _ftelli64(f);
	if (pos < 0 || file_size < pos || (int64_t)raw_len > file_size - pos) {
		if (err && errcap) snprintf(err, errcap, "Smart Object contents are truncated.");
		return false;
	}
	sm->raw = xmalloc((size_t)raw_len);
	if (!rd(f, sm->raw, (size_t)raw_len)) {
		xfree(sm->raw);
		sm->raw = NULL;
		return false;
	}
	sm->raw_len = (size_t)raw_len;
	return true;
}
