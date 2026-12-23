/* Composite-aware source sampling for L2 ops (L3): keeps ops.c free of compose.h. */
#define PC_MEM_TAG MEM_SCRATCH
#include "compose.h"
#include "ops.h"
#include "job.h"

void op_sample(const Document *d, const Layer *l, int x, int y, bool all_layers, float rgba[4]) {
	x = iclamp(x, 0, d->w - 1);
	y = iclamp(y, 0, d->h - 1);
	if (all_layers || !l) compose_region(d, rect_make(x, y, x + 1, y + 1), rgba);
	else surface_read_rgba(&l->pixels, x - l->ox, y - l->oy, rgba);
}

typedef struct { const Document *d; const Layer *l; Rect r; bool all; uint8_t *out; } SrcJob;

static void read_band(void *ctx, int i) {
	SrcJob *j = ctx;
	int y0 = j->r.y0 + i * TILE_SIZE, y1 = imin(y0 + TILE_SIZE, j->r.y1);
	Rect b = rect_make(j->r.x0, y0, j->r.x1, y1);
	size_t n = (size_t)rect_w(b) * rect_h(b);
	float *buf = xmalloc(n * 4 * sizeof(float));
	if (j->all || !j->l) compose_region(j->d, b, buf);
	else surface_read_rgba_region(&j->l->pixels, rect_make(b.x0 - j->l->ox, b.y0 - j->l->oy, b.x1 - j->l->ox, b.y1 - j->l->oy), buf);
	uint8_t *o = j->out + (size_t)(y0 - j->r.y0) * rect_w(j->r) * 4;
	for (size_t k = 0; k < n * 4; k++) o[k] = (uint8_t)(fclamp(buf[k], 0, 1) * 255.0f + 0.5f);
	xfree(buf);
}

void op_read_source_region_u8(const Document *d, const Layer *l, Rect r, bool all_layers, uint8_t *out) {
	if (!d || !out || rect_is_empty(r)) return;
	SrcJob job = { d, l, r, all_layers || !l, out };
	par_for((rect_h(r) + TILE_SIZE - 1) / TILE_SIZE, read_band, &job);
}
