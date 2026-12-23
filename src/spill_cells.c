/* A tile that is mostly one colour, kept as the 32 x 32 cells that are not (L0): a layer with a few strokes or
 * a line of text costs what it shows, not whole tiles. Lossless, for any pixel size; made and undone in
 * about 10 us, so nobody notices that a tile nobody was reading had become one. */
#define PC_MEM_TAG MEM_TILE
#include "spill.h"
#include <string.h>

enum { CELL = 32, ACROSS = TILE_SIZE / CELL, NCELLS = ACROSS * ACROSS, MOST = NCELLS * 3 / 4, FILL_MAX = 16 };
typedef struct { uint64_t kept; uint32_t bpp, pad; uint8_t fill[FILL_MAX]; } CellHead;

static const uint8_t *cell_at(const uint8_t *px, int c, size_t bpp) {
	return px + ((size_t)(c / ACROSS) * CELL * TILE_SIZE + (size_t)(c % ACROSS) * CELL) * bpp;
}

/* Every pixel of the cell is its first one. */
static bool plain(const uint8_t *cell, size_t bpp) {
	size_t row = CELL * bpp;
	if (memcmp(cell, cell + bpp, row - bpp) != 0) return false; /* each byte equals the one a pixel before it */
	for (int y = 1; y < CELL; y++) if (memcmp(cell, cell + (size_t)y * TILE_SIZE * bpp, row) != 0) return false;
	return true;
}

size_t cells_most(size_t len) { return sizeof(CellHead) + len / NCELLS * MOST; }

size_t cells_pack(const uint8_t *px, size_t len, uint8_t *out) {
	size_t bpp = len / ((size_t)TILE_SIZE * TILE_SIZE);
	if (bpp == 0 || bpp > FILL_MAX || bpp * TILE_SIZE * TILE_SIZE != len) return 0;
	const uint8_t *same[NCELLS];
	int n = 0, best = -1, votes = 0;
	for (int c = 0; c < NCELLS; c++) {
		const uint8_t *p = cell_at(px, c, bpp);
		if (plain(p, bpp)) same[n++] = p;
		if (n + (NCELLS - 1 - c) < NCELLS - MOST) return 0; /* cannot be a quarter plain any more */
	}
	for (int i = 0; i < n && votes < n - i; i++) {
		int v = 0;
		for (int k = i; k < n; k++) v += memcmp(same[i], same[k], bpp) == 0;
		if (v > votes) { votes = v; best = i; }
	}
	if (NCELLS - votes > MOST) return 0;
	CellHead h = { .bpp = (uint32_t)bpp };
	memcpy(h.fill, same[best], bpp);
	size_t at = sizeof h, row = CELL * bpp;
	for (int c = 0, i = 0; c < NCELLS; c++) {
		const uint8_t *p = cell_at(px, c, bpp);
		if (i < n && same[i] == p) { i++; if (memcmp(p, h.fill, bpp) == 0) continue; }
		h.kept |= 1ull << c;
		for (int y = 0; y < CELL; y++, at += row) memcpy(out + at, p + (size_t)y * TILE_SIZE * bpp, row);
	}
	memcpy(out, &h, sizeof h);
	return at;
}

bool cells_unpack(const uint8_t *in, size_t n, uint8_t *out, size_t len) {
	CellHead h;
	if (n < sizeof h) return false;
	memcpy(&h, in, sizeof h);
	size_t bpp = h.bpp, row = CELL * bpp, at = sizeof h;
	int kept = 0;
	for (uint64_t m = h.kept; m; m &= m - 1) kept++;
	if (bpp == 0 || bpp > FILL_MAX || bpp * TILE_SIZE * TILE_SIZE != len || n != at + (size_t)kept * CELL * row) return false;
	uint8_t blank[CELL * FILL_MAX];
	for (int x = 0; x < CELL; x++) memcpy(blank + (size_t)x * bpp, h.fill, bpp);
	for (int cy = 0; cy < ACROSS; cy++) {
		const uint8_t *from[ACROSS];
		for (int cx = 0; cx < ACROSS; cx++) {
			bool k = h.kept >> (cy * ACROSS + cx) & 1;
			from[cx] = k ? in + at : NULL;
			if (k) at += CELL * row;
		}
		for (int y = 0; y < CELL; y++)
			for (int cx = 0; cx < ACROSS; cx++, out += row) memcpy(out, from[cx] ? from[cx] + (size_t)y * row : blank, row);
	}
	return true;
}

bool cells_uniform(const uint8_t *in, uint32_t *px) {
	CellHead h;
	memcpy(&h, in, sizeof h);
	memcpy(px, h.fill, sizeof *px);
	return h.kept == 0 && h.bpp == sizeof *px;
}
