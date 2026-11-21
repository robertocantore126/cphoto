/* .pcc 06 tile records (see io_tiles.h). */
#define PC_MEM_TAG MEM_IO
#include "io_tiles.h"
#include "lz4.h"
#include "trace/trace.h"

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
	const uint8_t *d = tile_pin(c->tiles[i]);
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

static bool flush_write(FILE *f, TileCodec *c, int nb) {
	par_for(nb, encode_item, c);
	bool ok = true;
	for (int i = 0; ok && i < nb; i++) {
		ok = wr(f, c->xy[i], 8) && wr(f, &c->kind[i], 1) && wr(f, &c->n[i], 4) && wr(f, &c->crc[i], 4) && wr(f, c->buf + (size_t)i * c->slot, c->n[i]);
		if (c->kind[i] == 0) c->raw++;
		else if (c->kind[i] == 1) c->uniform++;
		else c->packed++;
	}
	return ok;
}

bool pcc_write_tiles(FILE *f, const Surface *s, TileCodec *c) {
	prepare(c, s);
	int nb = 0;
	bool ok = true;
	for (int k = 0; ok && k < s->cap; k++) {
		if (!s->slots[k].t) continue;
		c->tiles[nb] = s->slots[k].t;
		c->xy[nb][0] = s->slots[k].x;
		c->xy[nb][1] = s->slots[k].y;
		if (++nb == CODEC_BATCH) { ok = flush_write(f, c, nb); nb = 0; }
	}
	if (ok && nb) ok = flush_write(f, c, nb);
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
	uint8_t *d = tile_pin_mut(c->tiles[i]);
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
	prepare(c, s);
	bool ok = count >= 0;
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
	if (!rd(f, &cnt, 4) || cnt < 0) return false;
	float def_rgba[4];
	pf_to_rgba(s->fmt, s->def, def_rgba);
	Surface lvl1;
	surface_init(&lvl1, pf_make(MODE_RGB, SAMPLE_U8, true), def_rgba);
	bool ok = pcc_read_tiles(f, &lvl1, cnt, c, in);
	if (ok && cphoto_env_on("CPHOTO_PCC_PROGRESSIVE_OPEN")) surface_pyr_set_lvl1(s, &lvl1);
	else surface_free(&lvl1);
	return ok;
}
