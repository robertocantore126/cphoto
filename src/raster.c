#define PC_MEM_TAG MEM_TILE
#include "raster.h"
#include "plat.h"
#include "trace/trace.h"
#include <emmintrin.h>

static inline uint32_t hash_xy(int x, int y) {
	uint32_t h = (uint32_t)x * 0x9E3779B1u ^ ((uint32_t)y * 0x85EBCA77u + 0x632BE5ABu);
	h ^= h >> 16;
	h *= 0x7FEB352Du;
	h ^= h >> 15;
	return h;
}
/* Read view of a tile (NULL = default pixel). Regions peek: packed tiles decode, not promote (10240² warp 1.1 vs 1.7 s); pixels pin (0.13 vs 286 us). */
typedef struct { Tile *t; const uint8_t *p; bool pinned; } Pin;
static inline Pin pin_at(const Surface *s, int tx, int ty) {
	Pin p = { surface_tile_get(s, tx, ty), NULL, false }; if (p.t) p.p = tile_peek_ro(p.t, &p.pinned); return p;
}
static inline Pin pin_px(const Surface *s, int tx, int ty) { Pin p = { surface_tile_get(s, tx, ty), NULL, true }; if (p.t) p.p = tile_pin(p.t); return p; }
static inline void unpin(Pin p) { if (p.t && p.pinned) tile_unpin(p.t); }

static volatile int64_t g_surface_ver = 1;
static uint64_t next_surface_ver(void) { return (uint64_t)plat_add64(&g_surface_ver, 1); }

void surface_init(Surface *s, PixelFormat fmt, const float *def) {
	memset(s, 0, sizeof *s);
	s->fmt = fmt;
	s->ver = next_surface_ver();
	int n = pf_channels(fmt);
	for (int c = 0; c < n; c++) {
		s->def[c] = def ? def[c] : 0.0f;
		write_sample(s->defbytes, fmt.sample, c, s->def[c]);
	}
}
/* A slot table and its copy-on-write refcount are one allocation: the count lives in a header slot
 * before the table (a separate 8-byte block per surface was one more allocation for every layer a
 * command builds). slot_refs always points into the block that s->slots belongs to. */
static TileSlot *slots_alloc(int cap, bool zero, volatile long **refs) {
	TileSlot *b = zero ? xcalloc((size_t)cap + 1, sizeof(TileSlot)) : xmalloc(sizeof(TileSlot) * ((size_t)cap + 1));
	*refs = (volatile long *)(void *)b;
	**refs = 1;
	return b + 1;
}
static void slots_free(TileSlot *slots) {
	if (slots) xfree(slots - 1);
}

static void surface_drop_slots(Surface *s) {
	if (s->slot_refs && plat_dec(s->slot_refs) > 0) {
		s->slots = NULL; s->slot_refs = NULL; s->cap = s->count = 0;
		return;
	}
	for (int i = 0; i < s->cap; i++) if (s->slots[i].t) tile_release(s->slots[i].t);
	slots_free(s->slots);
	s->slots = NULL; s->slot_refs = NULL; s->cap = s->count = 0;
}

static void surface_detach(Surface *s) {
	if (!s->slots || !s->slot_refs || *s->slot_refs <= 1) return;
	volatile long *nr;
	TileSlot *ns = slots_alloc(s->cap, false, &nr);
	memcpy(ns, s->slots, sizeof(TileSlot) * s->cap);
	for (int i = 0; i < s->cap; i++) if (ns[i].t) tile_retain(ns[i].t);
	if (plat_dec(s->slot_refs) <= 0) {
		for (int i = 0; i < s->cap; i++) if (s->slots[i].t) tile_release(s->slots[i].t);
		slots_free(s->slots);
	}
	s->slots = ns;
	s->slot_refs = nr;
}

void surface_free(Surface *s) {
	surface_pyr_release(s->pyr); s->pyr = NULL;
	surface_drop_slots(s);
}

void surface_clear(Surface *s) {
	s->ver = next_surface_ver();
	surface_pyr_release(s->pyr); s->pyr = NULL;
	if (s->slot_refs && *s->slot_refs > 1) {
		/* shared with history: leave that table to it, and keep the size here */
		int cap = s->cap;
		surface_drop_slots(s);
		s->slots = slots_alloc(cap, true, &s->slot_refs); s->cap = cap;
		return;
	}
	for (int i = 0; i < s->cap; i++) if (s->slots[i].t) { tile_release(s->slots[i].t); s->slots[i].t = NULL; }
	s->count = 0;
}

void surface_clone(Surface *dst, const Surface *src) {
	*dst = *src;
	dst->pyr = surface_pyr_retain(src->pyr);
	if (!src->cap || !src->slots) {
		dst->slots = NULL;
		dst->slot_refs = NULL;
		return;
	}
	if (src->slot_refs) {
		plat_inc(src->slot_refs);
		return;
	}
	dst->slots = slots_alloc(src->cap, false, &dst->slot_refs);
	memcpy(dst->slots, src->slots, sizeof(TileSlot) * src->cap);
	for (int i = 0; i < src->cap; i++) if (dst->slots[i].t) tile_retain(dst->slots[i].t);
}

void surface_assign(Surface *dst, const Surface *src) {
	if (dst == src) return;
	if (dst->slots == src->slots && dst->slot_refs == src->slot_refs && dst->slots != NULL) return;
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
	volatile long *nr; /* a table only grows after surface_detach: never shared, its count is 1 */
	TileSlot *ns = slots_alloc(ncap, true, &nr);
	uint32_t m = (uint32_t)ncap - 1;
	for (int i = 0; i < s->cap; i++) {
		TileSlot e = s->slots[i];
		if (!e.t) continue;
		uint32_t j = hash_xy(e.x, e.y) & m;
		while (ns[j].t) j = (j + 1) & m;
		ns[j] = e;
	}
	slots_free(s->slots);
	s->slots = ns;
	s->slot_refs = nr;
	s->cap = ncap;
}

/* The tile takes the kind of small copy its surface wants. */
static Tile *own_mini(const Surface *s, Tile *t) {
	uint8_t how = s->fmt.mode == MODE_RGB && s->fmt.sample == SAMPLE_U8 && s->fmt.alpha ? MINI_AVERAGE : MINI_FIRST;
	if (t && t->mini_how != how) t->mini_how = how;
	return t;
}

static void insert_tile(Surface *s, int x, int y, Tile *t) {
	if ((s->count + 1) * 4 >= s->cap * 3) grow(s);
	uint32_t m = (uint32_t)s->cap - 1;
	uint32_t j = hash_xy(x, y) & m;
	while (s->slots[j].t) j = (j + 1) & m;
	s->slots[j].x = x;
	s->slots[j].y = y;
	s->slots[j].t = own_mini(s, t);
	s->count++;
}

Tile *surface_tile_get(const Surface *s, int tx, int ty) {
	int i = find_slot(s, tx, ty);
	return i < 0 ? NULL : s->slots[i].t;
}

bool surface_tile_shared(const Surface *a, const Surface *b, int tx, int ty) {
	if (a->slots == b->slots) return true;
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

Tile *surface_tile_claim(Surface *s, int tx, int ty, TileFill *fill) {
	s->ver = next_surface_ver();
	surface_pyr_inval_tile(s, tx, ty);
	surface_detach(s);
	int i = find_slot(s, tx, ty);
	*fill = (TileFill){ NULL, false };
	if (i >= 0 && s->slots[i].t->refs == 1) return s->slots[i].t;
	Tile *c = tile_new(surface_tile_bytes(s));
	fill->todo = true;
	if (i >= 0) { fill->from = s->slots[i].t; s->slots[i].t = own_mini(s, c); }
	else insert_tile(s, tx, ty, c);
	return c;
}

void surface_tile_fill(const Surface *s, Tile *t, TileFill *fill) {
	if (!fill->todo) return;
	uint8_t *d = tile_pin_mut(t);
	if (fill->from) {
		memcpy(d, tile_pin(fill->from), surface_tile_bytes(s));
		tile_unpin(fill->from);
		PC_COUNT(C_TILE_COW_COPY, 1);
		tile_mark_cold(fill->from); /* only the history holds the old bytes now: first to go to disk */
		tile_release(fill->from);
	} else fill_default(s, d);
	tile_unpin_mut(t);
	*fill = (TileFill){ NULL, false };
}

Tile *surface_tile_mut(Surface *s, int tx, int ty) {
	TileFill fill;
	Tile *t = surface_tile_claim(s, tx, ty, &fill);
	surface_tile_fill(s, t, &fill);
	return t;
}

void surface_drop_tile(Surface *s, int tx, int ty) {
	s->ver = next_surface_ver();
	if (s->pyr) { surface_pyr_release(s->pyr); s->pyr = NULL; }
	surface_detach(s);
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
	Pin t = pin_px(s, tile_of(x), tile_of(y));
	if (!t.p) { memcpy(px, s->def, n * sizeof(float)); return; }
	size_t base = ((size_t)(y & (TILE_SIZE - 1)) * TILE_SIZE + (x & (TILE_SIZE - 1))) * n;
	for (int c = 0; c < n; c++) px[c] = read_sample(t.p, s->fmt.sample, base + c);
	unpin(t);
}

void surface_write_pixel(Surface *s, int x, int y, const float *px) {
	int n = pf_channels(s->fmt);
	Tile *tt = surface_tile_mut(s, tile_of(x), tile_of(y));
	uint8_t *t = tile_pin_mut(tt);
	size_t base = ((size_t)(y & (TILE_SIZE - 1)) * TILE_SIZE + (x & (TILE_SIZE - 1))) * n;
	for (int c = 0; c < n; c++) write_sample(t, s->fmt.sample, base + c, px[c]);
	tile_unpin_mut(tt);
}

void surface_read_rgba(const Surface *s, int x, int y, float rgba[4]) {
	float px[MAX_CHANNELS];
	surface_read_pixel(s, x, y, px);
	pf_to_rgba(s->fmt, px, rgba);
}

float surface_sample0(const Surface *s, int x, int y) {
	Pin t = pin_px(s, tile_of(x), tile_of(y));
	if (!t.p) return s->def[0];
	int n = pf_channels(s->fmt);
	size_t base = ((size_t)(y & (TILE_SIZE - 1)) * TILE_SIZE + (x & (TILE_SIZE - 1))) * n;
	float v = read_sample(t.p, s->fmt.sample, base);
	unpin(t);
	return v;
}

static bool is_rgba8(PixelFormat f) { return f.mode == MODE_RGB && f.sample == SAMPLE_U8 && f.alpha; }

void surface_read_rgba_region(const Surface *s, Rect r, float *out) {
	if (rect_is_empty(r)) return;
	int w = rect_w(r), n = pf_channels(s->fmt), bpp = pf_bpp(s->fmt);
	RasterRowToRgbaFn row_fn = is_rgba8(s->fmt) ? NULL : raster_row_to_rgba_fn(s->fmt);
	float defrgba[4];
	pf_to_rgba(s->fmt, s->def, defrgba);
	for (int ty = tile_of(r.y0); ty <= tile_of(r.y1 - 1); ty++) {
		for (int tx = tile_of(r.x0); tx <= tile_of(r.x1 - 1); tx++) {
			Rect tr = rect_isect(tile_rect(tx, ty), r);
			if (rect_is_empty(tr)) continue;
			Pin pin = pin_at(s, tx, ty);
			const uint8_t *t = pin.p;
			for (int y = tr.y0; y < tr.y1; y++) {
				float *o = out + ((size_t)(y - r.y0) * w + (tr.x0 - r.x0)) * 4;
				if (!t) {
					for (int x = tr.x0; x < tr.x1; x++, o += 4) memcpy(o, defrgba, sizeof defrgba);
					continue;
				}
				size_t base = ((size_t)(y & (TILE_SIZE - 1)) * TILE_SIZE + (tr.x0 & (TILE_SIZE - 1))) * n;
				if (is_rgba8(s->fmt)) {
					const uint8_t *p = t + base;
					int x = tr.x0, nx = tr.x1;
					if (cpu_has_avx2() && nx - x >= 8) {
						raster_unpack_rgba8_avx2(o, p, nx - x);
						continue;
					}
					const __m128 inv = _mm_set1_ps(1.0f / 255); const __m128i z = _mm_setzero_si128();
					for (; x + 4 <= nx; x += 4, o += 16, p += 16) {
						__m128i raw = _mm_loadu_si128((const __m128i *)p), v16 = _mm_unpacklo_epi8(raw, z), v16h = _mm_unpackhi_epi8(raw, z);
						_mm_storeu_ps(o, _mm_mul_ps(_mm_cvtepi32_ps(_mm_unpacklo_epi16(v16, z)), inv));
						_mm_storeu_ps(o + 4, _mm_mul_ps(_mm_cvtepi32_ps(_mm_unpackhi_epi16(v16, z)), inv));
						_mm_storeu_ps(o + 8, _mm_mul_ps(_mm_cvtepi32_ps(_mm_unpacklo_epi16(v16h, z)), inv));
						_mm_storeu_ps(o + 12, _mm_mul_ps(_mm_cvtepi32_ps(_mm_unpackhi_epi16(v16h, z)), inv));
					}
					for (; x < nx; x++, o += 4, p += 4) { o[0] = p[0] * (1.0f / 255); o[1] = p[1] * (1.0f / 255); o[2] = p[2] * (1.0f / 255); o[3] = p[3] * (1.0f / 255); }
				} else if (row_fn) row_fn(o, t + ((size_t)(y & (TILE_SIZE - 1)) * TILE_SIZE + (tr.x0 & (TILE_SIZE - 1))) * (size_t)bpp, tr.x1 - tr.x0);
				else {
					float px[MAX_CHANNELS];
					for (int x = tr.x0; x < tr.x1; x++, o += 4, base += n) {
						for (int c = 0; c < n; c++) px[c] = read_sample(t, s->fmt.sample, base + c);
						pf_to_rgba(s->fmt, px, o);
					}
				}
			}
			unpin(pin);
		}
	}
}

void surface_write_rgba_region(Surface *s, Rect r, const float *in) {
	int w = rect_w(r), n = pf_channels(s->fmt), bpp = pf_bpp(s->fmt);
	RasterRowFromRgbaFn row_fn = is_rgba8(s->fmt) ? NULL : raster_row_from_rgba_fn(s->fmt);
	for (int ty = tile_of(r.y0); ty <= tile_of(r.y1 - 1); ty++) {
		for (int tx = tile_of(r.x0); tx <= tile_of(r.x1 - 1); tx++) {
			Rect tr = rect_isect(tile_rect(tx, ty), r);
			if (rect_is_empty(tr)) continue;
			Tile *tt = surface_tile_mut(s, tx, ty);
			uint8_t *t = (rect_w(tr) == TILE_SIZE && rect_h(tr) == TILE_SIZE) ? tile_pin_mut_discard(tt) : tile_pin_mut(tt);
			for (int y = tr.y0; y < tr.y1; y++) {
				const float *i = in + ((size_t)(y - r.y0) * w + (tr.x0 - r.x0)) * 4;
				size_t base = ((size_t)(y & (TILE_SIZE - 1)) * TILE_SIZE + (tr.x0 & (TILE_SIZE - 1))) * n;
				if (is_rgba8(s->fmt)) raster_pack_rgba8_simd(t + base, i, tr.x1 - tr.x0);
				else if (row_fn) row_fn(t + ((size_t)(y & (TILE_SIZE - 1)) * TILE_SIZE + (tr.x0 & (TILE_SIZE - 1))) * (size_t)bpp, i, tr.x1 - tr.x0);
				else {
					float px[MAX_CHANNELS];
					for (int x = tr.x0; x < tr.x1; x++, i += 4, base += n) {
						pf_from_rgba(s->fmt, i, px);
						for (int c = 0; c < n; c++) write_sample(t, s->fmt.sample, base + c, px[c]);
					}
				}
			}
			tile_unpin_mut(tt);
		}
	}
}

void surface_read_mask_region(const Surface *s, Rect r, float *out) {
	int w = rect_w(r), n = pf_channels(s->fmt);
	bool g8 = (s->fmt.sample == SAMPLE_U8 && n == 1);
	__m128 inv = _mm_set1_ps(1.0f / 255.0f), zero = _mm_setzero_ps();
	for (int ty = tile_of(r.y0); ty <= tile_of(r.y1 - 1); ty++) {
		for (int tx = tile_of(r.x0); tx <= tile_of(r.x1 - 1); tx++) {
			Rect tr = rect_isect(tile_rect(tx, ty), r);
			if (rect_is_empty(tr)) continue;
			Pin pin = pin_at(s, tx, ty);
			const uint8_t *t = pin.p;
			int rw = rect_w(tr);
			for (int y = tr.y0; y < tr.y1; y++) {
				float *o = out + (size_t)(y - r.y0) * w + (tr.x0 - r.x0);
				if (!t) { for (int x = 0; x < rw; x++) o[x] = s->def[0]; continue; }
				size_t base = ((size_t)(y & (TILE_SIZE - 1)) * TILE_SIZE + (tr.x0 & (TILE_SIZE - 1))) * n;
				if (g8) {
					const uint8_t *p = t + base; int x = 0;
					for (; x + 8 <= rw; x += 8) {
						__m128i b = _mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i *)(p + x)), _mm_castps_si128(zero));
						_mm_storeu_ps(o + x, _mm_mul_ps(_mm_cvtepi32_ps(_mm_unpacklo_epi16(b, _mm_castps_si128(zero))), inv));
						_mm_storeu_ps(o + x + 4, _mm_mul_ps(_mm_cvtepi32_ps(_mm_unpackhi_epi16(b, _mm_castps_si128(zero))), inv));
					}
					for (; x < rw; x++) o[x] = p[x] * (1.0f / 255.0f);
				} else for (int x = 0; x < rw; x++, base += n) o[x] = read_sample(t, s->fmt.sample, base);
			}
			unpin(pin);
		}
	}
}
void surface_write_mask_region(Surface *s, Rect r, const float *in) {
	int w = rect_w(r), n = pf_channels(s->fmt); bool g8 = (s->fmt.sample == SAMPLE_U8 && n == 1);
	__m128 v255 = _mm_set1_ps(255.0f), half = _mm_set1_ps(0.5f), z0 = _mm_setzero_ps(), one = _mm_set1_ps(1.0f);
	for (int ty = tile_of(r.y0); ty <= tile_of(r.y1 - 1); ty++) {
		for (int tx = tile_of(r.x0); tx <= tile_of(r.x1 - 1); tx++) {
			Rect tr = rect_isect(tile_rect(tx, ty), r);
			if (rect_is_empty(tr)) continue;
			Tile *tt = surface_tile_mut(s, tx, ty); uint8_t *t = (rect_w(tr) == TILE_SIZE && rect_h(tr) == TILE_SIZE) ? tile_pin_mut_discard(tt) : tile_pin_mut(tt); int rw = rect_w(tr);
			for (int y = tr.y0; y < tr.y1; y++) {
				const float *i = in + (size_t)(y - r.y0) * w + (tr.x0 - r.x0);
				size_t base = ((size_t)(y & (TILE_SIZE - 1)) * TILE_SIZE + (tr.x0 & (TILE_SIZE - 1))) * n;
				if (g8) {
					uint8_t *p = t + base; int x = 0;
					for (; x + 8 <= rw; x += 8) {
						__m128 a = _mm_add_ps(_mm_mul_ps(_mm_min_ps(_mm_max_ps(_mm_loadu_ps(i + x), z0), one), v255), half);
						__m128 b = _mm_add_ps(_mm_mul_ps(_mm_min_ps(_mm_max_ps(_mm_loadu_ps(i + x + 4), z0), one), v255), half);
						__m128i w16 = _mm_packs_epi32(_mm_cvttps_epi32(a), _mm_cvttps_epi32(b));
						_mm_storel_epi64((__m128i *)(p + x), _mm_packus_epi16(w16, w16));
					}
					for (; x < rw; x++) p[x] = (uint8_t)(fclamp(i[x], 0.0f, 1.0f) * 255.0f + 0.5f);
				} else for (int x = 0; x < rw; x++, base += n) write_sample(t, s->fmt.sample, base, i[x]);
			}
			tile_unpin_mut(tt);
		}
	}
}

static void put_tile_no_inval(Surface *s, int tx, int ty, Tile *t) {
	surface_detach(s);
	s->ver = next_surface_ver();
	int i = find_slot(s, tx, ty);
	if (i >= 0) { Tile *old = s->slots[i].t; s->slots[i].t = own_mini(s, t); tile_release(old); return; }
	insert_tile(s, tx, ty, t);
}
void surface_put_tile_raw(Surface *s, int tx, int ty, Tile *t) { put_tile_no_inval(s, tx, ty, t); }
void surface_put_tile(Surface *s, int tx, int ty, Tile *t) { surface_pyr_inval_tile(s, tx, ty); put_tile_no_inval(s, tx, ty, t); }

static Tile *filled_tile(const Surface *s, const uint8_t *px) {
	size_t bytes = surface_tile_bytes(s);
	int bpp = pf_bpp(s->fmt);
	Tile *t = tile_new(bytes);
	uint8_t *d = tile_pin_mut(t);
	for (size_t p = 0; p < (size_t)TILE_SIZE * TILE_SIZE; p++) memcpy(d + p * bpp, px, bpp);
	tile_unpin_mut(t);
	return t;
}

void surface_fill_rect(Surface *s, Rect r, const float *px) {
	if (rect_is_empty(r)) return;
	int n = pf_channels(s->fmt), bpp = pf_bpp(s->fmt);
	uint8_t bytes[MAX_CHANNELS * 4];
	for (int c = 0; c < n; c++) write_sample(bytes, s->fmt.sample, c, px[c]);
	Tile *full = NULL; /* one tile shared by every fully covered position */
	for (int ty = tile_of(r.y0); ty <= tile_of(r.y1 - 1); ty++) {
		for (int tx = tile_of(r.x0); tx <= tile_of(r.x1 - 1); tx++) {
			Rect tr = rect_isect(tile_rect(tx, ty), r);
			if (rect_is_empty(tr)) continue;
			if (rect_w(tr) == TILE_SIZE && rect_h(tr) == TILE_SIZE) {
				if (!full) full = filled_tile(s, bytes);
				tile_retain(full);
				surface_put_tile(s, tx, ty, full);
				continue;
			}
			Tile *tt = surface_tile_mut(s, tx, ty);
			uint8_t *t = (rect_w(tr) == TILE_SIZE && rect_h(tr) == TILE_SIZE) ? tile_pin_mut_discard(tt) : tile_pin_mut(tt);
			for (int y = tr.y0; y < tr.y1; y++) {
				uint8_t *p = t + ((size_t)(y & (TILE_SIZE - 1)) * TILE_SIZE + (tr.x0 & (TILE_SIZE - 1))) * bpp;
				for (int x = tr.x0; x < tr.x1; x++, p += bpp) memcpy(p, bytes, bpp);
			}
			tile_unpin_mut(tt);
		}
	}
	if (full) tile_release(full);
}

/* ---- uniform tiles ---- */

bool tile_bytes_uniform(const uint8_t *d, int bpp) {
	size_t row = (size_t)TILE_SIZE * bpp;
	for (int p = 1; p < TILE_SIZE; p++) if (memcmp(d + (size_t)p * bpp, d, bpp) != 0) return false; /* first row */
	for (int y = 1; y < TILE_SIZE; y++) if (memcmp(d + (size_t)y * row, d, row) != 0) return false;
	return true;
}

static int interner_find(const TileInterner *in, uint32_t len, const uint8_t *px, int bpp, uint32_t *out_slot) {
	uint32_t h = len * 2654435761u;
	for (int k = 0; k < bpp; k++) h = (h ^ px[k]) * 16777619u;
	uint32_t slot = h & 127u;
	while (in->ht[slot]) {
		int i = in->ht[slot] - 1;
		PC_COUNT(C_INTERN_MEMCMP, 1);
		if (in->e[i].len == len && memcmp(in->e[i].px, px, bpp) == 0) { if (out_slot) *out_slot = slot; return i; }
		slot = (slot + 1u) & 127u;
	}
	if (out_slot) *out_slot = slot;
	return -1;
}

Tile *interner_tile(TileInterner *in, const Surface *s, const uint8_t *px) {
	uint32_t len = (uint32_t)surface_tile_bytes(s), slot = 0;
	int bpp = pf_bpp(s->fmt);
	int hit = interner_find(in, len, px, bpp, &slot);
	if (hit >= 0) { tile_retain(in->e[hit].t); return in->e[hit].t; }
	Tile *t = filled_tile(s, px);
	if (in->n < INTERN_MAX) {
		in->e[in->n].len = len; memcpy(in->e[in->n].px, px, bpp); in->e[in->n].t = t;
		tile_retain(t); in->ht[slot] = (uint8_t)(++in->n);
	}
	return t;
}

void interner_free(TileInterner *in) {
	for (int i = 0; i < in->n; i++) tile_release(in->e[i].t);
	in->n = 0; memset(in->ht, 0, sizeof in->ht);
}

int surface_share_uniform(Surface *s, TileInterner *in) {
	return surface_share_uniform_in(s, rect_make(INT32_MIN / 2, INT32_MIN / 2, INT32_MAX / 2, INT32_MAX / 2), in);
}

int surface_share_uniform_in(Surface *s, Rect r, TileInterner *in) {
	int bpp = pf_bpp(s->fmt), shared = 0;
	uint32_t len = (uint32_t)surface_tile_bytes(s);
	for (int i = 0; i < s->cap; i++) {
		Tile *t = s->slots[i].t;
		if (!t || rect_is_empty(rect_isect(tile_rect(s->slots[i].x, s->slots[i].y), r))) continue;
		bool known = false;
		for (int k = 0; k < in->n && !known; k++) known = in->e[k].t == t;
		if (known) continue;
		const uint8_t *d = tile_pin(t);
		bool uni = tile_bytes_uniform(d, bpp);
		uint8_t px[MAX_CHANNELS * 4];
		memcpy(px, d, bpp);
		tile_unpin(t);
		if (!uni) continue;
		uint32_t slot = 0;
		int k = interner_find(in, len, px, bpp, &slot);
		if (k < 0) {
			if (in->n == INTERN_MAX) continue;
			in->e[in->n].len = len; /* this tile becomes the shared one for its value */
			memcpy(in->e[in->n].px, px, bpp);
			in->e[in->n].t = t;
			tile_retain(t);
			in->ht[slot] = (uint8_t)(++in->n);
			continue;
		}
		surface_detach(s);
		tile_retain(in->e[k].t);
		s->slots[i].t = own_mini(s, in->e[k].t);
		tile_release(t);
		shared++;
	}
	return shared;
}

bool surface_region_opaque(const Surface *s, Rect r) {
	if (!s->fmt.alpha || rect_is_empty(r)) return true;
	int n = pf_channels(s->fmt);
	for (int ty = tile_of(r.y0); ty <= tile_of(r.y1 - 1); ty++) {
		for (int tx = tile_of(r.x0); tx <= tile_of(r.x1 - 1); tx++) {
			Rect tr = rect_isect(tile_rect(tx, ty), r);
			if (rect_is_empty(tr)) continue;
			Tile *t = surface_tile_get(s, tx, ty);
			if (!t) { if (s->def[n - 1] < 1.0f) return false; continue; }
			if (is_rgba8(s->fmt)) {
				TileMeta tm;
				tile_meta_get(s, t, &tm);
				if (tm.opaque) continue;
				if (tm.nz_x1 <= tm.nz_x0 || (rect_w(tr) == TILE_SIZE && rect_h(tr) == TILE_SIZE)) return false;
			}
			const uint8_t *tp = tile_pin(t);
			bool ok = true;
			for (int y = tr.y0; ok && y < tr.y1; y++) {
				size_t base = ((size_t)(y & (TILE_SIZE - 1)) * TILE_SIZE + (tr.x0 & (TILE_SIZE - 1))) * n + n - 1;
				if (is_rgba8(s->fmt)) {
					const uint8_t *p = tp + base;
					for (int x = tr.x0; x < tr.x1; x++, p += 4) if (*p != 255) { ok = false; break; }
				} else {
					for (int x = tr.x0; x < tr.x1; x++, base += n) if (!(read_sample(tp, s->fmt.sample, base) >= 1.0f)) { ok = false; break; }
				}
			}
			tile_unpin(t);
			if (!ok) return false;
		}
	}
	return true;
}

Rect surface_tile_bounds(const Surface *s) {
	Rect b = { 0, 0, 0, 0 };
	for (int i = 0; i < s->cap; i++) if (s->slots[i].t) b = rect_union(b, tile_rect(s->slots[i].x, s->slots[i].y));
	return b;
}

void surface_prune(Surface *s) {
	uint64_t saved_ver = s->ver; int bpp = pf_bpp(s->fmt);
	bool use_meta = is_rgba8(s->fmt) || (s->fmt.mode == MODE_GRAYSCALE && s->fmt.sample == SAMPLE_U8 && !s->fmt.alpha);
	size_t n = (size_t)TILE_SIZE * TILE_SIZE;
	for (int i = 0; i < s->cap; i++) {
		if (!s->slots[i].t) continue;
		PC_COUNT(C_PRUNE_SCANNED, 1);
		bool uniform = true;
		if (use_meta) {
			TileMeta m;
			tile_meta_get(s, s->slots[i].t, &m);
			uniform = (m.nd_x1 <= m.nd_x0);
		} else {
			const uint8_t *d = tile_pin(s->slots[i].t);
			for (size_t p = 0; p < n && uniform; p++) if (memcmp(d + p * bpp, s->defbytes, bpp) != 0) uniform = false;
			tile_unpin(s->slots[i].t);
		}
		if (uniform) {
			surface_drop_tile(s, s->slots[i].x, s->slots[i].y);
			if (s->slots && i < s->cap && s->slots[i].t) i--;
		}
	}
	s->ver = saved_ver; }

void surface_insert_tile_raw(Surface *s, int tx, int ty, Tile *t) { insert_tile(s, tx, ty, t); }

static void surface_translated_serial(Surface *dst, const Surface *src, int dx, int dy) {
	surface_init(dst, src->fmt, src->def);
	if ((dx & (TILE_SIZE - 1)) == 0 && (dy & (TILE_SIZE - 1)) == 0) {
		for (int i = 0; i < src->cap; i++) if (src->slots[i].t) { tile_retain(src->slots[i].t); insert_tile(dst, src->slots[i].x + dx / TILE_SIZE, src->slots[i].y + dy / TILE_SIZE, src->slots[i].t); }
		return;
	}
	int bpp = pf_bpp(src->fmt);
	for (int i = 0; i < src->cap; i++) {
		Tile *t = src->slots[i].t;
		if (!t) continue;
		Rect sr = tile_rect(src->slots[i].x, src->slots[i].y), dr = rect_make(sr.x0 + dx, sr.y0 + dy, sr.x1 + dx, sr.y1 + dy);
		const uint8_t *td = tile_pin(t);
		for (int ty = tile_of(dr.y0); ty <= tile_of(dr.y1 - 1); ty++)
			for (int tx = tile_of(dr.x0); tx <= tile_of(dr.x1 - 1); tx++) {
				Rect part = rect_isect(tile_rect(tx, ty), dr);
				if (rect_is_empty(part)) continue;
				Tile *dt = surface_tile_mut(dst, tx, ty); uint8_t *d = (rect_w(part) == TILE_SIZE && rect_h(part) == TILE_SIZE) ? tile_pin_mut_discard(dt) : tile_pin_mut(dt); int w = rect_w(part);
				for (int y = part.y0; y < part.y1; y++)
					memcpy(d + ((size_t)(y & (TILE_SIZE - 1)) * TILE_SIZE + (part.x0 & (TILE_SIZE - 1))) * bpp,
						td + ((size_t)((y - dy) & (TILE_SIZE - 1)) * TILE_SIZE + ((part.x0 - dx) & (TILE_SIZE - 1))) * bpp, (size_t)w * bpp);
				tile_unpin_mut(dt);
			}
		tile_unpin(t);
	}
}

void surface_translated(Surface *dst, const Surface *src, int dx, int dy) {
	if (src->count >= 4 && ((dx & (TILE_SIZE - 1)) != 0 || (dy & (TILE_SIZE - 1)) != 0)) surface_translated_par(dst, src, dx, dy);
	else surface_translated_serial(dst, src, dx, dy);
	surface_bounds_moved(dst, src, dx, dy);
}

void surface_translated_serial_for_test(Surface *dst, const Surface *src, int dx, int dy) {
	surface_translated_serial(dst, src, dx, dy);
}

bool surface_has_tiles_in(const Surface *s, Rect r) {
	if (rect_is_empty(r) || s->count == 0) return false;
	for (int ty = tile_of(r.y0); ty <= tile_of(r.y1 - 1); ty++)
		for (int tx = tile_of(r.x0); tx <= tile_of(r.x1 - 1); tx++)
			if (surface_tile_get(s, tx, ty)) return true;
	return false;
}

void surface_read_region(const Surface *s, Rect r, float *out) {
	if (rect_is_empty(r)) return;
	if (is_rgba8(s->fmt)) { surface_read_rgba_region(s, r, out); return; }
	int w = rect_w(r), n = pf_channels(s->fmt);
	for (int ty = tile_of(r.y0); ty <= tile_of(r.y1 - 1); ty++) {
		for (int tx = tile_of(r.x0); tx <= tile_of(r.x1 - 1); tx++) {
			Rect tr = rect_isect(tile_rect(tx, ty), r);
			if (rect_is_empty(tr)) continue;
			Pin pin = pin_at(s, tx, ty);
			const uint8_t *t = pin.p;
			for (int y = tr.y0; y < tr.y1; y++) {
				float *o = out + ((size_t)(y - r.y0) * w + (tr.x0 - r.x0)) * n;
				if (!t) {
					for (int x = tr.x0; x < tr.x1; x++, o += n) memcpy(o, s->def, (size_t)n * sizeof(float));
					continue;
				}
				size_t base = ((size_t)(y & (TILE_SIZE - 1)) * TILE_SIZE + (tr.x0 & (TILE_SIZE - 1))) * n;
				for (int x = tr.x0; x < tr.x1; x++, o += n, base += n)
					for (int c = 0; c < n; c++) o[c] = read_sample(t, s->fmt.sample, base + c);
			}
			unpin(pin);
		}
	}
}

void surface_write_region(Surface *s, Rect r, const float *in) {
	if (rect_is_empty(r)) return;
	if (is_rgba8(s->fmt)) { surface_write_rgba_region(s, r, in); return; }
	int w = rect_w(r), n = pf_channels(s->fmt);
	for (int ty = tile_of(r.y0); ty <= tile_of(r.y1 - 1); ty++) {
		for (int tx = tile_of(r.x0); tx <= tile_of(r.x1 - 1); tx++) {
			Rect tr = rect_isect(tile_rect(tx, ty), r);
			if (rect_is_empty(tr)) continue;
			Tile *tt = surface_tile_mut(s, tx, ty);
			uint8_t *t = (rect_w(tr) == TILE_SIZE && rect_h(tr) == TILE_SIZE) ? tile_pin_mut_discard(tt) : tile_pin_mut(tt);
			for (int y = tr.y0; y < tr.y1; y++) {
				const float *i = in + ((size_t)(y - r.y0) * w + (tr.x0 - r.x0)) * n;
				size_t base = ((size_t)(y & (TILE_SIZE - 1)) * TILE_SIZE + (tr.x0 & (TILE_SIZE - 1))) * n;
				for (int x = tr.x0; x < tr.x1; x++, i += n, base += n)
					for (int c = 0; c < n; c++) write_sample(t, s->fmt.sample, base + c, i[c]);
			}
			tile_unpin_mut(tt);
		}
	}
}

void surface_convert_format(Surface *dst, const Surface *src, PixelFormat fmt) {
	if (pf_eq(src->fmt, fmt)) { surface_clone(dst, src); return; }
	float rgba[4], def[MAX_CHANNELS] = { 0 };
	pf_to_rgba(src->fmt, src->def, rgba);
	pf_from_rgba(fmt, rgba, def);
	surface_init(dst, fmt, def);
	float *buf = xmalloc((size_t)TILE_SIZE * TILE_SIZE * 4 * sizeof(float));
	for (int i = 0; i < src->cap; i++) {
		if (!src->slots[i].t) continue;
		Rect tr = tile_rect(src->slots[i].x, src->slots[i].y);
		surface_read_rgba_region(src, tr, buf);
		surface_write_rgba_region(dst, tr, buf);
	}
	xfree(buf);
	surface_prune(dst);
}
