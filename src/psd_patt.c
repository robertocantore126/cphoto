/* Patterns: the global Patt block of an 8-bit document, read into the document's pattern store and
 * written back from it. Port of photocraft-psd patterns.rs (the public "Patterns" and "Virtual
 * Memory Array List" layouts):
 *
 *   pattern  := version u32 (1), mode u32, height u16, width u16, name (u32 count + UTF-16),
 *               id (Pascal string, unpadded), [indexed: 768-byte palette], VMA list
 *   VMA list := version u32 (3), length u32, rect (top, left, bottom, right), channel count u32,
 *               then count + 2 arrays (user mask, sheet mask)
 *   array    := written u32 (0 = absent), length u32 (0 = absent), depth u32, rect, depth u16,
 *               compression u8 (0 raw, 1 PackBits with u16 row counts), data
 *
 * In the block each pattern is prefixed by its u32 length and padded to 4 bytes. Photoshop takes
 * the first written arrays as the colour channels and the next one as transparency, which it keeps
 * in the sheet mask slot. Only 8-bit patterns are read: cphoto opens 8-bit documents only. */
#define PC_MEM_TAG MEM_IO
#include "psd.h"
#include "plat.h"
#include <stdio.h>
#include <string.h>

#define PATT_MAX_EDGE 30000
#define PATT_MAX_BYTES ((size_t)512 << 20) /* decoded bytes over one block */

typedef struct { const uint8_t *b; size_t n, p; bool ok; } Cur;

static bool need(Cur *c, size_t k) { if (!c->ok || k > c->n - c->p) c->ok = false; return c->ok; }
static uint32_t u32(Cur *c) {
	if (!need(c, 4)) return 0;
	const uint8_t *q = c->b + c->p;
	c->p += 4;
	return (uint32_t)q[0] << 24 | (uint32_t)q[1] << 16 | (uint32_t)q[2] << 8 | q[3];
}
static uint16_t u16(Cur *c) {
	if (!need(c, 2)) return 0;
	const uint8_t *q = c->b + c->p;
	c->p += 2;
	return (uint16_t)(q[0] << 8 | q[1]);
}
static uint8_t u8(Cur *c) { return need(c, 1) ? c->b[c->p++] : 0; }
static const uint8_t *take(Cur *c, size_t k) {
	if (!need(c, k)) return NULL;
	const uint8_t *q = c->b + c->p;
	c->p += k;
	return q;
}

/* One array's plane, placed into a w x h plane at its own rectangle; NULL when malformed. */
static uint8_t *read_plane(const uint8_t *data, size_t len, int comp, int cw, int ch, int x, int y, int w, int h) {
	uint8_t *plane = xcalloc((size_t)w * h, 1);
	if (comp == 0) {
		if (len < (size_t)cw * ch) { xfree(plane); return NULL; }
		for (int r = 0; r < ch; r++) memcpy(plane + (size_t)(y + r) * w + x, data + (size_t)r * cw, (size_t)cw);
		return plane;
	}
	if (comp != 1 || len < (size_t)ch * 2) { xfree(plane); return NULL; }
	size_t at = (size_t)ch * 2;
	for (int r = 0; r < ch; r++) {
		size_t rl = (size_t)(data[r * 2] << 8 | data[r * 2 + 1]);
		if (at + rl > len || !packbits_row(data + at, rl, plane + (size_t)(y + r) * w + x, (size_t)cw)) { xfree(plane); return NULL; }
		at += rl;
	}
	return plane;
}

/* One pattern record into the store; false when it is malformed or not 8-bit. */
static bool read_pattern(Cur *c, Document *d, size_t *budget) {
	if (u32(c) != 1) return false;
	uint32_t mode = u32(c);
	u16(c); u16(c); /* height, width: the VMA rectangle is authoritative */
	uint32_t nn = u32(c);
	if (nn > 65536 || !need(c, (size_t)nn * 2)) return false;
	wchar_t wname[64];
	uint32_t k = 0;
	for (uint32_t i = 0; i < nn; i++) {
		uint16_t ch = (uint16_t)(c->b[c->p + i * 2] << 8 | c->b[c->p + i * 2 + 1]);
		if (ch && k < 63) wname[k++] = (wchar_t)ch;
	}
	wname[k] = 0;
	c->p += (size_t)nn * 2;
	char name[64], id[FX_PAT_ID];
	plat_utf16_to_utf8(wname, name, sizeof name);
	uint8_t idl = u8(c);
	const uint8_t *idp = take(c, idl);
	if (!idp) return false;
	snprintf(id, sizeof id, "%.*s", (int)(idl < FX_PAT_ID - 1 ? idl : FX_PAT_ID - 1), (const char *)idp);
	const uint8_t *palette = NULL;
	if (mode == 2) {
		palette = take(c, 768);
		/* some writers follow the palette with 4 extra bytes (ag-psd skips them) */
		if (palette && c->p + 4 <= c->n && memcmp(c->b + c->p, "\0\0\0\3", 4) != 0) c->p += 4;
	}
	if (mode != 1 && mode != 2 && mode != 3) return false;
	if (u32(c) != 3) return false;
	uint32_t vlen = u32(c);
	const uint8_t *vb = take(c, vlen);
	if (!vb) return false;
	Cur v = { vb, vlen, 0, true };
	int top = (int32_t)u32(&v), left = (int32_t)u32(&v), bottom = (int32_t)u32(&v), right = (int32_t)u32(&v);
	int w = right - left, h = bottom - top;
	if (!v.ok || w <= 0 || h <= 0 || w > PATT_MAX_EDGE || h > PATT_MAX_EDGE) return false;
	size_t plane_bytes = (size_t)w * h;
	uint32_t count = u32(&v);
	if (count > 64) return false;
	int nc = mode == 3 ? 3 : 1;
	uint8_t *planes[5] = { 0 };
	int np = 0;
	bool ok = v.ok;
	for (uint32_t a = 0; ok && a < count + 2 && v.p < v.n; a++) {
		if (u32(&v) == 0) continue;
		uint32_t alen = u32(&v);
		if (alen == 0) continue;
		if (alen < 23) { ok = false; break; }
		uint32_t d32 = u32(&v);
		int ct = (int32_t)u32(&v), cl = (int32_t)u32(&v), cb = (int32_t)u32(&v), cr = (int32_t)u32(&v);
		uint16_t d16 = u16(&v);
		uint8_t comp = u8(&v);
		const uint8_t *data = take(&v, alen - 23);
		int depth = (d16 == 1 || d16 == 8 || d16 == 16 || d16 == 32) ? d16 : (int)d32;
		if (!data || depth != 8 || ct < top || cl < left || cb > bottom || cr > right || cb < ct || cr < cl) { ok = false; break; }
		if (np >= nc + 1) continue; /* past the colour channels and transparency */
		if (plane_bytes > *budget) { ok = false; break; }
		*budget -= plane_bytes;
		planes[np] = read_plane(data, alen - 23, comp, cr - cl, cb - ct, cl - left, ct - top, w, h);
		if (!planes[np]) { ok = false; break; }
		np++;
	}
	ok = ok && np >= nc;
	uint8_t *rgba = NULL;
	if (ok) {
		rgba = xmalloc(plane_bytes * 4);
		for (size_t i = 0; i < plane_bytes; i++) {
			uint8_t *o = rgba + i * 4;
			if (mode == 3) { o[0] = planes[0][i]; o[1] = planes[1][i]; o[2] = planes[2][i]; }
			else if (mode == 2 && palette) { int e = planes[0][i]; o[0] = palette[e]; o[1] = palette[256 + e]; o[2] = palette[512 + e]; }
			else { o[0] = o[1] = o[2] = planes[0][i]; }
			o[3] = np > nc ? planes[nc][i] : 255;
		}
	}
	for (int i = 0; i < np; i++) xfree(planes[i]);
	if (!ok) return false;
	doc_pattern_add(d, id, name, w, h, rgba); /* takes rgba; a duplicate id keeps the first */
	return true;
}

int psd_patterns_load(const uint8_t *data, size_t len, Document *d) {
	if (!data || !d) return 0;
	Cur c = { data, len, 0, true };
	size_t budget = PATT_MAX_BYTES;
	int n = 0;
	while (c.ok && c.p + 4 <= len) {
		uint32_t plen = u32(&c);
		if (plen == 0 || plen > len - c.p) break;
		Cur one = { data + c.p, plen, 0, true };
		if (read_pattern(&one, d, &budget)) n++;
		c.p += plen;
		c.p += (4 - plen % 4) % 4;
	}
	return n;
}

/* ---- writer ---- */

typedef struct { uint8_t *b; size_t n, cap; } Buf;

static void put(Buf *o, const void *p, size_t k) {
	if (o->n + k > o->cap) {
		size_t c = o->cap ? o->cap * 2 : 4096;
		while (c < o->n + k) c *= 2;
		o->b = xrealloc(o->b, c);
		o->cap = c;
	}
	memcpy(o->b + o->n, p, k);
	o->n += k;
}
static void put32(Buf *o, uint32_t v) { uint8_t b[4] = { (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v }; put(o, b, 4); }
static void put16(Buf *o, uint16_t v) { uint8_t b[2] = { (uint8_t)(v >> 8), (uint8_t)v }; put(o, b, 2); }
static void put8(Buf *o, uint8_t v) { put(o, &v, 1); }

/* One raw array of the VMA list: channel c of the RGBA tile. */
static void put_array(Buf *o, const DocPattern *p, int c) {
	size_t n = (size_t)p->w * p->h;
	put32(o, 1);
	put32(o, (uint32_t)(23 + n));
	put32(o, 8);
	put32(o, 0); put32(o, 0); put32(o, (uint32_t)p->h); put32(o, (uint32_t)p->w);
	put16(o, 8);
	put8(o, 0); /* raw */
	uint8_t *row = xmalloc(n);
	for (size_t i = 0; i < n; i++) row[i] = p->rgba[i * 4 + c];
	put(o, row, n);
	xfree(row);
}

static void put_pattern(Buf *o, const DocPattern *p) {
	Buf rec = { 0 };
	put32(&rec, 1);
	put32(&rec, 3); /* RGB */
	put16(&rec, (uint16_t)p->h);
	put16(&rec, (uint16_t)p->w);
	size_t nl = strlen(p->name);
	put32(&rec, (uint32_t)(nl + 1));
	for (size_t i = 0; i < nl; i++) put16(&rec, (uint8_t)p->name[i]); /* names are kept as read; ASCII here */
	put16(&rec, 0);
	size_t il = strlen(p->id);
	put8(&rec, (uint8_t)il);
	put(&rec, p->id, il);
	Buf body = { 0 };
	put32(&body, 0); put32(&body, 0); put32(&body, (uint32_t)p->h); put32(&body, (uint32_t)p->w);
	put32(&body, 24); /* Photoshop writes 24 slots and marks the real channels as written */
	for (int c = 0; c < 3; c++) put_array(&body, p, c);
	for (int s = 3; s < 24; s++) put32(&body, 0);
	put32(&body, 0); /* user mask: unused */
	put_array(&body, p, 3); /* sheet mask: the transparency, where Photoshop keeps it */
	put32(&rec, 3);
	put32(&rec, (uint32_t)body.n);
	put(&rec, body.b, body.n);
	xfree(body.b);
	put32(o, (uint32_t)rec.n);
	put(o, rec.b, rec.n);
	static const uint8_t zero[4] = { 0 };
	put(o, zero, (4 - rec.n % 4) % 4);
	xfree(rec.b);
}

uint8_t *psd_patterns_write(const Document *d, size_t *out_len) {
	*out_len = 0;
	if (!d || d->npatterns <= 0) return NULL;
	Buf o = { 0 };
	for (int i = 0; i < d->npatterns; i++) put_pattern(&o, d->patterns[i]);
	*out_len = o.n;
	return o.b;
}
