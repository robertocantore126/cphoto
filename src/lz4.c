/* LZ4 block codec: greedy single-hash matcher (LZ4's fast mode, acceleration 1) and a bounds-
 * checked decoder. The block rules: the last 5 bytes are always literals, and a match may not
 * start within the last 12 bytes. */
#define PC_MEM_TAG MEM_SCRATCH
#include "lz4.h"
#include <string.h>

#define MINMATCH 4
#define LASTLITERALS 5
#define MFLIMIT 12
#define HASH_LOG 14

static inline uint32_t read32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static inline uint32_t hash4(uint32_t v) { return (v * 2654435761u) >> (32 - HASH_LOG); }

static uint8_t *put_len(uint8_t *op, size_t len) {
	for (; len >= 255; len -= 255) *op++ = 255;
	*op++ = (uint8_t)len;
	return op;
}

static uint8_t *emit(uint8_t *op, const uint8_t *lit, size_t nlit, size_t offset, size_t mlen, int has_match) {
	uint8_t *token = op++;
	*token = (uint8_t)((nlit >= 15 ? 15 : nlit) << 4);
	if (nlit >= 15) op = put_len(op, nlit - 15);
	memcpy(op, lit, nlit);
	op += nlit;
	if (!has_match) return op;
	*op++ = (uint8_t)offset;
	*op++ = (uint8_t)(offset >> 8);
	size_t ml = mlen - MINMATCH;
	*token |= (uint8_t)(ml >= 15 ? 15 : ml);
	if (ml >= 15) op = put_len(op, ml - 15);
	return op;
}

size_t lz4_compress(const uint8_t *src, size_t n, uint8_t *dst) {
	uint8_t *op = dst;
	const uint8_t *anchor = src;
	if (n >= MFLIMIT + 1) {
		uint32_t table[1 << HASH_LOG];
		memset(table, 0xFF, sizeof table); /* 0xFFFFFFFF = empty */
		const uint8_t *ip = src;
		const uint8_t *mlimit = src + n - MFLIMIT;   /* last position a match may start */
		const uint8_t *matchend = src + n - LASTLITERALS;
		uint32_t search_match_nb = 1u << 6;
		while (ip < mlimit) {
			uint32_t seq = read32(ip);
			uint32_t h = hash4(seq);
			uint32_t cand = table[h];
			table[h] = (uint32_t)(ip - src);
			if (cand == 0xFFFFFFFFu || (size_t)(ip - src) - cand > 65535 || read32(src + cand) != seq) {
				ip += (size_t)(search_match_nb++ >> 6);
				continue;
			}
			search_match_nb = 1u << 6;
			const uint8_t *m = src + cand;
			const uint8_t *e = ip + MINMATCH, *me = m + MINMATCH;
			while (e < matchend && *e == *me) { e++; me++; }
			op = emit(op, anchor, (size_t)(ip - anchor), (size_t)(ip - m), (size_t)(e - ip), 1);
			ip = anchor = e;
		}
	}
	op = emit(op, anchor, (size_t)(src + n - anchor), 0, 0, 0);
	return (size_t)(op - dst);
}

static int get_len(const uint8_t **ip, const uint8_t *end, size_t *len) {
	for (;;) {
		if (*ip >= end) return 0;
		uint8_t b = *(*ip)++;
		*len += b;
		if (b != 255) return 1;
	}
}

size_t lz4_decompress(const uint8_t *src, size_t n, uint8_t *dst, size_t cap) {
	const uint8_t *ip = src, *iend = src + n;
	uint8_t *op = dst, *oend = dst + cap;
	while (ip < iend) {
		uint8_t token = *ip++;
		size_t nlit = token >> 4;
		if (nlit == 15 && !get_len(&ip, iend, &nlit)) return (size_t)-1;
		if (nlit > (size_t)(iend - ip) || nlit > (size_t)(oend - op)) return (size_t)-1;
		memcpy(op, ip, nlit);
		op += nlit;
		ip += nlit;
		if (ip == iend) break; /* the last sequence has literals only */
		if (iend - ip < 2) return (size_t)-1;
		size_t offset = ip[0] | ((size_t)ip[1] << 8);
		ip += 2;
		if (offset == 0 || offset > (size_t)(op - dst)) return (size_t)-1;
		size_t mlen = token & 15;
		if (mlen == 15 && !get_len(&ip, iend, &mlen)) return (size_t)-1;
		mlen += MINMATCH;
		if (mlen > (size_t)(oend - op)) return (size_t)-1;
		const uint8_t *m = op - offset;
		if (offset >= 8) {
			while (mlen >= 8) { memcpy(op, m, 8); op += 8; m += 8; mlen -= 8; }
		}
		for (size_t i = 0; i < mlen; i++) op[i] = m[i]; /* overlapping copies repeat the pattern */
		op += mlen;
	}
	return (size_t)(op - dst);
}

uint32_t crc32_ieee(const uint8_t *p, size_t n) {
	static uint32_t table[256];
	static volatile int ready;
	if (!ready) { /* idempotent: racing threads compute the same table */
		for (uint32_t i = 0; i < 256; i++) {
			uint32_t c = i;
			for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
			table[i] = c;
		}
		ready = 1;
	}
	uint32_t c = 0xFFFFFFFFu;
	for (size_t i = 0; i < n; i++) c = table[(c ^ p[i]) & 0xFF] ^ (c >> 8);
	return c ^ 0xFFFFFFFFu;
}
