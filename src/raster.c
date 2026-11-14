#define PC_MEM_TAG MEM_TILE
#include "raster.h"
#include "plat.h"
#include "trace/trace.h"

static inline uint32_t hash_xy(int x, int y) {
	uint32_t h = (uint32_t)x * 0x9E3779B1u ^ ((uint32_t)y * 0x85EBCA77u + 0x632BE5ABu);
	h ^= h >> 16;
	h *= 0x7FEB352Du;
	h ^= h >> 15;
	return h;
}

static Tile *tile_alloc(size_t bytes) {
	Tile *t = xmalloc(sizeof(Tile) + bytes);
	t->refs = 1;
	t->pad = 0;
	PC_COUNT(C_TILE_CREATED, 1);
	return t;
}
static inline void tile_retain(Tile *t) { plat_inc(&t->refs); }
static inline void tile_release(Tile *t) {
	if (plat_dec(&t->refs) == 0) {
		PC_COUNT(C_TILE_FREED, 1);
		xfree(t);
	}
}

void surface_init(Surface *s, PixelFormat fmt, const float *def) {
	memset(s, 0, sizeof *s);
	s->fmt = fmt;
	int n = pf_channels(fmt);
	for (int c = 0; c < n; c++) {
		s->def[c] = def ? def[c] : 0.0f;
		write_sample(s->defbytes, fmt.sample, c, s->def[c]);
	}
}

void surface_free(Surface *s) {
	for (int i = 0; i < s->cap; i++) if (s->slots[i].t) tile_release(s->slots[i].t);
	xfree(s->slots);
	s->slots = NULL;
	s->cap = s->count = 0;
}

void surface_clear(Surface *s) {
	for (int i = 0; i < s->cap; i++) if (s->slots[i].t) { tile_release(s->slots[i].t); s->slots[i].t = NULL; }
	s->count = 0;
}

void surface_clone(Surface *dst, const Surface *src) {
	*dst = *src;
	if (src->cap) {
		dst->slots = xmalloc(sizeof(TileSlot) * src->cap);
		memcpy(dst->slots, src->slots, sizeof(TileSlot) * src->cap);
		for (int i = 0; i < src->cap; i++) if (dst->slots[i].t) tile_retain(dst->slots[i].t);
	}
}

void surface_assign(Surface *dst, const Surface *src) {
	if (dst == src) return;
	Surface tmp;
	surface_clone(&tmp, src);
	surface_free(dst);
	*dst = tmp;
}

static int find_slot(const Surface *s, int x, int y) {
	if (!s->cap) return -1;
	uint32_t m = (uint32_t)s->cap - 1;
	for (uint32_t i = hash_xy(x, y) & m;; i = (i + 1) & m) {
		const TileSlot *e = &s->slots[i];
		if (!e->t) return -1;
		if (e->x == x && e->y == y) return (int)i;
	}
}

static void grow(Surface *s) {
	int ncap = s->cap ? s->cap * 2 : 64;
	TileSlot *ns = xcalloc(ncap, sizeof(TileSlot));
	uint32_t m = (uint32_t)ncap - 1;
	for (int i = 0; i < s->cap; i++) {
		TileSlot e = s->slots[i];
		if (!e.t) continue;
		uint32_t j = hash_xy(e.x, e.y) & m;
		while (ns[j].t) j = (j + 1) & m;
		ns[j] = e;
	}
	xfree(s->slots);
	s->slots = ns;
	s->cap = ncap;
}

static void insert_tile(Surface *s, int x, int y, Tile *t) {
	if ((s->count + 1) * 4 >= s->cap * 3) grow(s);
	uint32_t m = (uint32_t)s->cap - 1;
	uint32_t j = hash_xy(x, y) & m;
	while (s->slots[j].t) j = (j + 1) & m;
	s->slots[j].x = x;
	s->slots[j].y = y;
	s->slots[j].t = t;
	s->count++;
}

const uint8_t *surface_tile(const Surface *s, int tx, int ty) {
	int i = find_slot(s, tx, ty);
	return i < 0 ? NULL : s->slots[i].t->data;
}

bool surface_tile_shared(const Surface *a, const Surface *b, int tx, int ty) {
	int i = find_slot(a, tx, ty), j = find_slot(b, tx, ty);
	if (i < 0 && j < 0) return true;
	if (i < 0 || j < 0) return false;
	return a->slots[i].t == b->slots[j].t;
}

static void fill_default(const Surface *s, uint8_t *data) {
	int bpp = pf_bpp(s->fmt);
	size_t n = (size_t)TILE_SIZE * TILE_SIZE;
	bool zero = true;
	for (int i = 0; i < bpp; i++) if (s->defbytes[i]) zero = false;
	if (zero) { memset(data, 0, n * bpp); return; }
	for (size_t p = 0; p < n; p++) memcpy(data + p * bpp, s->defbytes, bpp);
}

uint8_t *surface_tile_mut(Surface *s, int tx, int ty) {
	size_t bytes = surface_tile_bytes(s);
	int i = find_slot(s, tx, ty);
	if (i >= 0) {
		Tile *t = s->slots[i].t;
		if (t->refs == 1) return t->data;
		Tile *c = tile_alloc(bytes);
		memcpy(c->data, t->data, bytes);
		PC_COUNT(C_TILE_COW_COPY, 1);
		s->slots[i].t = c;
		tile_release(t);
		return c->data;
	}
	Tile *t = tile_alloc(bytes);
	fill_default(s, t->data);
	insert_tile(s, tx, ty, t);
	return t->data;
}

void surface_drop_tile(Surface *s, int tx, int ty) {
	int i = find_slot(s, tx, ty);
	if (i < 0) return;
	tile_release(s->slots[i].t);
	s->slots[i].t = NULL;
	s->count--;
	/* backward-shift deletion keeps probe chains intact */
	uint32_t m = (uint32_t)s->cap - 1;
	uint32_t hole = (uint32_t)i;
	for (uint32_t j = (hole + 1) & m; s->slots[j].t; j = (j + 1) & m) {
		uint32_t home = hash_xy(s->slots[j].x, s->slots[j].y) & m;
		bool move = (j > hole) ? (home <= hole || home > j) : (home <= hole && home > j);
		if (move) {
			s->slots[hole] = s->slots[j];
			s->slots[j].t = NULL;
			hole = j;
		}
	}
}

/* ---- pixel access ---- */

void surface_read_pixel(const Surface *s, int x, int y, float *px) {
	int n = pf_channels(s->fmt);
	const uint8_t *t = surface_tile(s, tile_of(x), tile_of(y));
	if (!t) { memcpy(px, s->def, n * sizeof(float)); return; }
	size_t base = ((size_t)(y & (TILE_SIZE - 1)) * TILE_SIZE + (x & (TILE_SIZE - 1))) * n;
	for (int c = 0; c < n; c++) px[c] = read_sample(t, s->fmt.sample, base + c);
}

void surface_write_pixel(Surface *s, int x, int y, const float *px) {
	int n = pf_channels(s->fmt);
	uint8_t *t = surface_tile_mut(s, tile_of(x), tile_of(y));
	size_t base = ((size_t)(y & (TILE_SIZE - 1)) * TILE_SIZE + (x & (TILE_SIZE - 1))) * n;
	for (int c = 0; c < n; c++) write_sample(t, s->fmt.sample, base + c, px[c]);
}

void surface_read_rgba(const Surface *s, int x, int y, float rgba[4]) {
	float px[MAX_CHANNELS];
	surface_read_pixel(s, x, y, px);
	pf_to_rgba(s->fmt, px, rgba);
}

float surface_sample0(const Surface *s, int x, int y) {
	const uint8_t *t = surface_tile(s, tile_of(x), tile_of(y));
	if (!t) return s->def[0];
	int n = pf_channels(s->fmt);
	size_t base = ((size_t)(y & (TILE_SIZE - 1)) * TILE_SIZE + (x & (TILE_SIZE - 1))) * n;
	return read_sample(t, s->fmt.sample, base);
}

static bool is_rgba8(PixelFormat f) { return f.mode == MODE_RGB && f.sample == SAMPLE_U8 && f.alpha; }

void surface_read_rgba_region(const Surface *s, Rect r, float *out) {
	int w = rect_w(r);
	int n = pf_channels(s->fmt);
	float defrgba[4];
	pf_to_rgba(s->fmt, s->def, defrgba);
	for (int ty = tile_of(r.y0); ty <= tile_of(r.y1 - 1); ty++) {
		for (int tx = tile_of(r.x0); tx <= tile_of(r.x1 - 1); tx++) {
			Rect tr = rect_isect(tile_rect(tx, ty), r);
			if (rect_is_empty(tr)) continue;
			const uint8_t *t = surface_tile(s, tx, ty);
			for (int y = tr.y0; y < tr.y1; y++) {
				float *o = out + ((size_t)(y - r.y0) * w + (tr.x0 - r.x0)) * 4;
				if (!t) {
					for (int x = tr.x0; x < tr.x1; x++, o += 4) memcpy(o, defrgba, sizeof defrgba);
					continue;
				}
				size_t base = ((size_t)(y & (TILE_SIZE - 1)) * TILE_SIZE + (tr.x0 & (TILE_SIZE - 1))) * n;
				if (is_rgba8(s->fmt)) {
					const uint8_t *p = t + base;
					for (int x = tr.x0; x < tr.x1; x++, o += 4, p += 4) {
						o[0] = p[0] * (1.0f / 255); o[1] = p[1] * (1.0f / 255); o[2] = p[2] * (1.0f / 255); o[3] = p[3] * (1.0f / 255);
					}
				} else {
					float px[MAX_CHANNELS];
					for (int x = tr.x0; x < tr.x1; x++, o += 4, base += n) {
						for (int c = 0; c < n; c++) px[c] = read_sample(t, s->fmt.sample, base + c);
						pf_to_rgba(s->fmt, px, o);
					}
				}
			}
		}
	}
}

void surface_write_rgba_region(Surface *s, Rect r, const float *in) {
	int w = rect_w(r);
	int n = pf_channels(s->fmt);
	for (int ty = tile_of(r.y0); ty <= tile_of(r.y1 - 1); ty++) {
		for (int tx = tile_of(r.x0); tx <= tile_of(r.x1 - 1); tx++) {
			Rect tr = rect_isect(tile_rect(tx, ty), r);
			if (rect_is_empty(tr)) continue;
			uint8_t *t = surface_tile_mut(s, tx, ty);
			for (int y = tr.y0; y < tr.y1; y++) {
				const float *i = in + ((size_t)(y - r.y0) * w + (tr.x0 - r.x0)) * 4;
				size_t base = ((size_t)(y & (TILE_SIZE - 1)) * TILE_SIZE + (tr.x0 & (TILE_SIZE - 1))) * n;
				if (is_rgba8(s->fmt)) {
					uint8_t *p = t + base;
					for (int x = tr.x0; x < tr.x1; x++, i += 4, p += 4)
						for (int c = 0; c < 4; c++) p[c] = (uint8_t)(fclamp(i[c], 0, 1) * 255.0f + 0.5f);
				} else {
					float px[MAX_CHANNELS];
					for (int x = tr.x0; x < tr.x1; x++, i += 4, base += n) {
						pf_from_rgba(s->fmt, i, px);
						for (int c = 0; c < n; c++) write_sample(t, s->fmt.sample, base + c, px[c]);
					}
				}
			}
		}
	}
}

void surface_read_mask_region(const Surface *s, Rect r, float *out) {
	int w = rect_w(r);
	int n = pf_channels(s->fmt);
	for (int ty = tile_of(r.y0); ty <= tile_of(r.y1 - 1); ty++) {
		for (int tx = tile_of(r.x0); tx <= tile_of(r.x1 - 1); tx++) {
			Rect tr = rect_isect(tile_rect(tx, ty), r);
			if (rect_is_empty(tr)) continue;
			const uint8_t *t = surface_tile(s, tx, ty);
			for (int y = tr.y0; y < tr.y1; y++) {
				float *o = out + (size_t)(y - r.y0) * w + (tr.x0 - r.x0);
				if (!t) { for (int x = tr.x0; x < tr.x1; x++) *o++ = s->def[0]; continue; }
				size_t base = ((size_t)(y & (TILE_SIZE - 1)) * TILE_SIZE + (tr.x0 & (TILE_SIZE - 1))) * n;
				for (int x = tr.x0; x < tr.x1; x++, base += n) *o++ = read_sample(t, s->fmt.sample, base);
			}
		}
	}
}

void surface_write_mask_region(Surface *s, Rect r, const float *in) {
	int w = rect_w(r);
	int n = pf_channels(s->fmt);
	for (int ty = tile_of(r.y0); ty <= tile_of(r.y1 - 1); ty++) {
		for (int tx = tile_of(r.x0); tx <= tile_of(r.x1 - 1); tx++) {
			Rect tr = rect_isect(tile_rect(tx, ty), r);
			if (rect_is_empty(tr)) continue;
			uint8_t *t = surface_tile_mut(s, tx, ty);
			for (int y = tr.y0; y < tr.y1; y++) {
				const float *i = in + (size_t)(y - r.y0) * w + (tr.x0 - r.x0);
				size_t base = ((size_t)(y & (TILE_SIZE - 1)) * TILE_SIZE + (tr.x0 & (TILE_SIZE - 1))) * n;
				for (int x = tr.x0; x < tr.x1; x++, base += n) write_sample(t, s->fmt.sample, base, *i++);
			}
		}
	}
}

void surface_fill_rect(Surface *s, Rect r, const float *px) {
	if (rect_is_empty(r)) return;
	int n = pf_channels(s->fmt), bpp = pf_bpp(s->fmt);
	uint8_t bytes[MAX_CHANNELS * 4];
	for (int c = 0; c < n; c++) write_sample(bytes, s->fmt.sample, c, px[c]);
	for (int ty = tile_of(r.y0); ty <= tile_of(r.y1 - 1); ty++) {
		for (int tx = tile_of(r.x0); tx <= tile_of(r.x1 - 1); tx++) {
			Rect tr = rect_isect(tile_rect(tx, ty), r);
			if (rect_is_empty(tr)) continue;
			uint8_t *t = surface_tile_mut(s, tx, ty);
			for (int y = tr.y0; y < tr.y1; y++) {
				uint8_t *p = t + ((size_t)(y & (TILE_SIZE - 1)) * TILE_SIZE + (tr.x0 & (TILE_SIZE - 1))) * bpp;
				for (int x = tr.x0; x < tr.x1; x++, p += bpp) memcpy(p, bytes, bpp);
			}
		}
	}
}

Rect surface_tile_bounds(const Surface *s) {
	Rect b = { 0, 0, 0, 0 };
	for (int i = 0; i < s->cap; i++) if (s->slots[i].t) b = rect_union(b, tile_rect(s->slots[i].x, s->slots[i].y));
	return b;
}

Rect surface_content_bounds(const Surface *s) {
	Rect b = { 0, 0, 0, 0 };
	int bpp = pf_bpp(s->fmt);
	for (int i = 0; i < s->cap; i++) {
		if (!s->slots[i].t) continue;
		const uint8_t *d = s->slots[i].t->data;
		int x0 = TILE_SIZE, y0 = TILE_SIZE, x1 = -1, y1 = -1;
		for (int y = 0; y < TILE_SIZE; y++) {
			const uint8_t *row = d + (size_t)y * TILE_SIZE * bpp;
			for (int x = 0; x < TILE_SIZE; x++) {
				if (memcmp(row + (size_t)x * bpp, s->defbytes, bpp) != 0) {
					if (x < x0) x0 = x;
					if (x > x1) x1 = x;
					if (y < y0) y0 = y;
					y1 = y;
				}
			}
		}
		if (x1 >= 0) {
			int ox = s->slots[i].x * TILE_SIZE, oy = s->slots[i].y * TILE_SIZE;
			b = rect_union(b, rect_make(ox + x0, oy + y0, ox + x1 + 1, oy + y1 + 1));
		}
	}
	return b;
}

void surface_prune(Surface *s) {
	int bpp = pf_bpp(s->fmt);
	size_t n = (size_t)TILE_SIZE * TILE_SIZE;
	for (int i = 0; i < s->cap; i++) {
		if (!s->slots[i].t) continue;
		const uint8_t *d = s->slots[i].t->data;
		bool uniform = true;
		for (size_t p = 0; p < n && uniform; p++) if (memcmp(d + p * bpp, s->defbytes, bpp) != 0) uniform = false;
		if (uniform) {
			surface_drop_tile(s, s->slots[i].x, s->slots[i].y);
			i = -1; /* table was reshuffled: rescan (rare, only uniform tiles) */
		}
	}
}

void surface_translated(Surface *dst, const Surface *src, int dx, int dy) {
	surface_init(dst, src->fmt, src->def);
	if ((dx & (TILE_SIZE - 1)) == 0 && (dy & (TILE_SIZE - 1)) == 0) {
		for (int i = 0; i < src->cap; i++) {
			Tile *t = src->slots[i].t;
			if (!t) continue;
			tile_retain(t);
			insert_tile(dst, src->slots[i].x + dx / TILE_SIZE, src->slots[i].y + dy / TILE_SIZE, t);
		}
		return;
	}
	int bpp = pf_bpp(src->fmt);
	for (int i = 0; i < src->cap; i++) {
		Tile *t = src->slots[i].t;
		if (!t) continue;
		Rect sr = tile_rect(src->slots[i].x, src->slots[i].y);
		Rect dr = rect_make(sr.x0 + dx, sr.y0 + dy, sr.x1 + dx, sr.y1 + dy);
		for (int ty = tile_of(dr.y0); ty <= tile_of(dr.y1 - 1); ty++) {
			for (int tx = tile_of(dr.x0); tx <= tile_of(dr.x1 - 1); tx++) {
				Rect part = rect_isect(tile_rect(tx, ty), dr);
				if (rect_is_empty(part)) continue;
				uint8_t *d = surface_tile_mut(dst, tx, ty);
				int w = rect_w(part);
				for (int y = part.y0; y < part.y1; y++) {
					const uint8_t *sp = t->data + ((size_t)((y - dy) & (TILE_SIZE - 1)) * TILE_SIZE + ((part.x0 - dx) & (TILE_SIZE - 1))) * bpp;
					uint8_t *dp = d + ((size_t)(y & (TILE_SIZE - 1)) * TILE_SIZE + (part.x0 & (TILE_SIZE - 1))) * bpp;
					memcpy(dp, sp, (size_t)w * bpp);
				}
			}
		}
	}
}
