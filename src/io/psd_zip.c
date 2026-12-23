/* Pure-C RFC 1951 DEFLATE/zlib inflate, deflate, and PSD horizontal prediction (EN6). */
#define PC_MEM_TAG MEM_IO
#include "psd.h"
#include <string.h>

typedef struct {
	const uint8_t *p, *end;
	uint32_t acc;
	int nbits;
	bool err;
} BitRd;

typedef struct {
	int counts[16];
	int syms[288];
} Huff;

static uint32_t rdbits(BitRd *b, int k) {
	while (b->nbits < k) {
		if (b->p >= b->end) { b->err = true; return 0; }
		b->acc |= (uint32_t)(*b->p++) << b->nbits;
		b->nbits += 8;
	}
	uint32_t v = b->acc & ((1u << k) - 1u);
	b->acc >>= k;
	b->nbits -= k;
	return v;
}

static void rd_align(BitRd *b) {
	b->acc >>= (b->nbits & 7);
	b->nbits &= ~7;
}

static bool huff_build(Huff *h, const int *lens, int n) {
	int offs[16];
	memset(h->counts, 0, sizeof h->counts);
	for (int i = 0; i < n; i++) {
		if (lens[i] < 0 || lens[i] > 15) return false;
		h->counts[lens[i]]++;
	}
	h->counts[0] = 0;
	int left = 1;
	for (int len = 1; len <= 15; len++) {
		left <<= 1;
		left -= h->counts[len];
		if (left < 0) return false;
	}
	offs[1] = 0;
	for (int len = 1; len < 15; len++) offs[len + 1] = offs[len] + h->counts[len];
	for (int i = 0; i < n; i++) if (lens[i]) h->syms[offs[lens[i]]++] = i;
	return true;
}

static int huff_dec(BitRd *b, const Huff *h) {
	int code = 0, first = 0, index = 0;
	for (int len = 1; len <= 15; len++) {
		code |= (int)rdbits(b, 1);
		if (b->err) return -1;
		int count = h->counts[len];
		if (code - count < first) return h->syms[index + (code - first)];
		index += count;
		first = (first + count) << 1;
		code <<= 1;
	}
	b->err = true;
	return -1;
}

static bool build_fixed_trees(Huff *lit, Huff *dist) {
	int ll[288], dl[30];
	for (int i = 0; i <= 143; i++) ll[i] = 8;
	for (int i = 144; i <= 255; i++) ll[i] = 9;
	for (int i = 256; i <= 279; i++) ll[i] = 7;
	for (int i = 280; i <= 287; i++) ll[i] = 8;
	for (int i = 0; i < 30; i++) dl[i] = 5;
	return huff_build(lit, ll, 288) && huff_build(dist, dl, 30);
}

static bool build_dynamic_trees(BitRd *b, Huff *lit, Huff *dist) {
	static const int ORD[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
	int hlit = (int)rdbits(b, 5) + 257;
	int hdist = (int)rdbits(b, 5) + 1;
	int hclen = (int)rdbits(b, 4) + 4;
	if (b->err || hlit > 286 || hdist > 30) return false;
	int cl[19] = { 0 };
	for (int i = 0; i < hclen; i++) cl[ORD[i]] = (int)rdbits(b, 3);
	Huff ct;
	if (b->err || !huff_build(&ct, cl, 19)) return false;
	int lens[286 + 30], i = 0, total = hlit + hdist;
	while (i < total) {
		int sym = huff_dec(b, &ct);
		if (sym < 0) return false;
		if (sym < 16) {
			lens[i++] = sym;
		} else {
			int rep = 0, val = 0;
			if (sym == 16) { if (i == 0) return false; val = lens[i - 1]; rep = 3 + (int)rdbits(b, 2); }
			else if (sym == 17) rep = 3 + (int)rdbits(b, 3);
			else rep = 11 + (int)rdbits(b, 7);
			if (b->err || i + rep > total) return false;
			while (rep--) lens[i++] = val;
		}
	}
	return huff_build(lit, lens, hlit) && huff_build(dist, lens + hlit, hdist);
}

static bool inflate_codes(BitRd *b, const Huff *lit, const Huff *dist, uint8_t *dst, size_t dstlen, size_t *out) {
	static const int LBASE[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
	static const int LEXT[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
	static const int DBASE[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
	static const int DEXT[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };
	for (;;) {
		int sym = huff_dec(b, lit);
		if (sym < 0) return false;
		if (sym < 256) {
			if (*out >= dstlen) return false;
			dst[(*out)++] = (uint8_t)sym;
			continue;
		}
		if (sym == 256) return true;
		if (sym > 285) return false;
		int li = sym - 257;
		size_t len = (size_t)LBASE[li] + (size_t)rdbits(b, LEXT[li]);
		int dsym = huff_dec(b, dist);
		if (b->err || dsym < 0 || dsym >= 30) return false;
		size_t d = (size_t)DBASE[dsym] + (size_t)rdbits(b, DEXT[dsym]);
		if (b->err || d == 0 || d > *out || *out + len > dstlen) return false;
		for (size_t k = 0; k < len; k++) { dst[*out] = dst[*out - d]; (*out)++; }
	}
}

static uint32_t calc_adler32(const uint8_t *p, size_t n) {
	uint32_t s1 = 1, s2 = 0;
	for (size_t i = 0; i < n; i++) {
		s1 = (s1 + p[i]) % 65521u;
		s2 = (s2 + s1) % 65521u;
	}
	return (s2 << 16) | s1;
}

bool psd_zlib_inflate(const uint8_t *src, size_t srclen, uint8_t *dst, size_t dstlen) {
	if (!src || srclen < 6) return false;
	uint8_t cmf = src[0], flg = src[1];
	if ((cmf & 0x0F) != 8 || (cmf >> 4) > 7 || (((cmf << 8) | flg) % 31) != 0 || (flg & 0x20)) return false;
	BitRd b = { src + 2, src + srclen, 0, 0, false };
	size_t out = 0;
	for (;;) {
		uint32_t bfinal = rdbits(&b, 1), btype = rdbits(&b, 2);
		if (b.err) return false;
		if (btype == 0) {
			rd_align(&b);
			uint16_t len = (uint16_t)rdbits(&b, 16);
			uint16_t nlen = (uint16_t)rdbits(&b, 16);
			if (b.err || (uint16_t)(len ^ 0xFFFFu) != nlen || b.nbits != 0) return false;
			if (b.p + len > b.end || out + len > dstlen) return false;
			memcpy(dst + out, b.p, len);
			b.p += len;
			out += len;
		} else if (btype == 1 || btype == 2) {
			Huff lit, dist;
			bool ok = btype == 1 ? build_fixed_trees(&lit, &dist) : build_dynamic_trees(&b, &lit, &dist);
			if (!ok || !inflate_codes(&b, &lit, &dist, dst, dstlen, &out)) return false;
		} else {
			return false;
		}
		if (bfinal) break;
	}
	if (out != dstlen) return false;
	rd_align(&b);
	uint32_t want = ((uint32_t)rdbits(&b, 8) << 24) | ((uint32_t)rdbits(&b, 8) << 16) |
	                ((uint32_t)rdbits(&b, 8) << 8) | (uint32_t)rdbits(&b, 8);
	if (b.err) return false;
	return want == calc_adler32(dst, dstlen);
}

typedef struct { uint8_t *buf; size_t len, cap; uint32_t acc; int nbits; } BitWr;

static void bw_byte(BitWr *w, uint8_t v) {
	if (w->len == w->cap) { w->cap = w->cap ? w->cap * 2 : 4096; w->buf = xrealloc(w->buf, w->cap); }
	w->buf[w->len++] = v;
}

static void bw_bits(BitWr *w, uint32_t v, int n) {
	w->acc |= v << w->nbits;
	w->nbits += n;
	while (w->nbits >= 8) { bw_byte(w, (uint8_t)w->acc); w->acc >>= 8; w->nbits -= 8; }
}

static void bw_huff(BitWr *w, uint32_t code, int n) {
	uint32_t rev = 0;
	for (int i = 0; i < n; i++) { rev = (rev << 1) | (code & 1u); code >>= 1; }
	bw_bits(w, rev, n);
}

static void bw_fixed_lit(BitWr *w, int sym) {
	if (sym <= 143) bw_huff(w, 0x30u + (uint32_t)sym, 8);
	else if (sym <= 255) bw_huff(w, 0x190u + (uint32_t)(sym - 144), 9);
	else if (sym <= 279) bw_huff(w, (uint32_t)(sym - 256), 7);
	else bw_huff(w, 0xC0u + (uint32_t)(sym - 280), 8);
}

static void bw_match(BitWr *w, int len, int dist) {
	static const int LB[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
	static const int LE[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
	static const int DB[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
	static const int DE[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };
	int li = 28;
	while (li > 0 && len < LB[li]) li--;
	bw_fixed_lit(w, 257 + li);
	if (LE[li]) bw_bits(w, (uint32_t)(len - LB[li]), LE[li]);
	int di = 29;
	while (di > 0 && dist < DB[di]) di--;
	bw_huff(w, (uint32_t)di, 5);
	if (DE[di]) bw_bits(w, (uint32_t)(dist - DB[di]), DE[di]);
}

static uint8_t *deflate_stored(const uint8_t *src, size_t srclen, size_t *out_len) {
	size_t nb = srclen ? (srclen + 65534) / 65535 : 1;
	size_t total = 2 + nb * 5 + srclen + 4;
	uint8_t *out = xmalloc(total);
	size_t p = 0, at = 0;
	out[p++] = 0x78; out[p++] = 0x01;
	for (size_t b = 0; b < nb; b++) {
		size_t chunk = srclen - at > 65535 ? 65535 : srclen - at;
		out[p++] = (b + 1 == nb) ? 1 : 0;
		out[p++] = (uint8_t)(chunk & 0xFF); out[p++] = (uint8_t)(chunk >> 8);
		out[p++] = (uint8_t)((~chunk) & 0xFF); out[p++] = (uint8_t)((~chunk >> 8) & 0xFF);
		if (chunk) memcpy(out + p, src + at, chunk);
		p += chunk; at += chunk;
	}
	uint32_t ad = calc_adler32(src, srclen);
	out[p++] = (uint8_t)(ad >> 24); out[p++] = (uint8_t)(ad >> 16);
	out[p++] = (uint8_t)(ad >> 8); out[p++] = (uint8_t)ad;
	*out_len = p;
	return out;
}

uint8_t *psd_zlib_deflate(const uint8_t *src, size_t srclen, size_t *out_len) {
	if (!srclen) return deflate_stored(src, 0, out_len);
	enum { HTAB = 1 << 15 };
	int *head = xmalloc(sizeof(int) * HTAB);
	for (int i = 0; i < HTAB; i++) head[i] = -1;
	BitWr w = { NULL, 0, srclen + 64 < 4096 ? 4096 : srclen + 64, 0, 0 };
	w.buf = xmalloc(w.cap);
	bw_byte(&w, 0x78); bw_byte(&w, 0x01);
	bw_bits(&w, 1, 1); /* BFINAL=1 */
	bw_bits(&w, 1, 2); /* BTYPE=01 (fixed Huffman) */
	for (size_t i = 0; i < srclen; ) {
		int best_len = 0, best_dist = 0;
		if (i + 3 <= srclen) {
			uint32_t h = (((uint32_t)src[i] << 10) ^ ((uint32_t)src[i + 1] << 5) ^ src[i + 2]) & (HTAB - 1);
			int prev = head[h];
			head[h] = (int)i;
			if (prev >= 0 && i - (size_t)prev <= 32768) {
				size_t d = i - (size_t)prev, ml = srclen - i;
				if (ml > 258) ml = 258;
				size_t k = 0;
				while (k < ml && src[(size_t)prev + k] == src[i + k]) k++;
				if (k >= 3) { best_len = (int)k; best_dist = (int)d; }
			}
		}
		if (best_len >= 3) {
			bw_match(&w, best_len, best_dist);
			for (size_t j = 1; j < (size_t)best_len && i + j + 2 < srclen; j++) {
				uint32_t h2 = (((uint32_t)src[i + j] << 10) ^ ((uint32_t)src[i + j + 1] << 5) ^ src[i + j + 2]) & (HTAB - 1);
				head[h2] = (int)(i + j);
			}
			i += (size_t)best_len;
		} else {
			bw_fixed_lit(&w, src[i++]);
		}
	}
	bw_fixed_lit(&w, 256);
	if (w.nbits) { bw_byte(&w, (uint8_t)w.acc); w.acc = 0; w.nbits = 0; }
	uint32_t ad = calc_adler32(src, srclen);
	bw_byte(&w, (uint8_t)(ad >> 24)); bw_byte(&w, (uint8_t)(ad >> 16));
	bw_byte(&w, (uint8_t)(ad >> 8)); bw_byte(&w, (uint8_t)ad);
	xfree(head);
	if (w.len > srclen + (srclen / 65535 + 1) * 5 + 12) {
		xfree(w.buf);
		return deflate_stored(src, srclen, out_len);
	}
	*out_len = w.len;
	return w.buf;
}

void psd_zip_unpredict(uint8_t *buf, int w, int h) {
	if (!buf || w <= 1 || h <= 0) return;
	for (int y = 0; y < h; y++) {
		uint8_t *row = buf + (size_t)y * w;
		for (int x = 1; x < w; x++) row[x] = (uint8_t)(row[x] + row[x - 1]);
	}
}

void psd_zip_predict(uint8_t *buf, int w, int h) {
	if (!buf || w <= 1 || h <= 0) return;
	for (int y = 0; y < h; y++) {
		uint8_t *row = buf + (size_t)y * w;
		for (int x = w - 1; x >= 1; x--) row[x] = (uint8_t)(row[x] - row[x - 1]);
	}
}
