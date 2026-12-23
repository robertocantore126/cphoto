/* The closed shape around a point: what lines drawn on any layer shut in. Unlike the Magic Wand it says when the shape is
 * open, it steps over the small gaps a pencil leaves in its line, and it goes a little way under a soft line, so that
 * color laid in it leaves no pale rim. */
#define PC_MEM_TAG MEM_DOC
#include "ops.h"
#include "trace/trace.h"
#include <string.h>

enum { INK = 1, NEAR = 2, IN = 4, SIDE = TILE_SIZE, AREA = SIDE * SIDE, MAX_TILES = 1400 /* 9500 x 9500 px */ };

typedef struct { uint8_t f[AREA], ink[AREA]; bool clean; } Cell; /* flags; how far the color is from the one clicked; no line in it or near */
typedef struct { int x, y; } Pt;
typedef struct { Pt *v; int n, cap; } Pts;

typedef struct {
	const Document *d;
	const Layer *l;
	uint8_t seed[4];
	float tol;
	int reach, tw, th, made; /* reach: pixels a gap is closed from each side */
	Cell **cells;
	bool too_big;
} Area;

static void pts_add(Pts *p, int x, int y) {
	if (p->n == p->cap) p->v = xrealloc(p->v, (size_t)(p->cap = p->cap ? p->cap * 2 : 1024) * sizeof *p->v);
	p->v[p->n++] = (Pt){ x, y };
}

static int far_from(const uint8_t *a, const uint8_t *b) {
	int m = 0;
	for (int i = 0; i < 4; i++) m = imax(m, a[i] > b[i] ? a[i] - b[i] : b[i] - a[i]);
	return m;
}

/* near: within reach of ink. w x h, across and then down. */
static void widen(uint8_t *m, int w, int h, int reach) {
	for (int pass = 0; pass < 2; pass++) {
		int lines = pass ? w : h, n = pass ? h : w, step = pass ? w : 1, next = pass ? 1 : w;
		for (int k = 0; k < lines; k++) {
			uint8_t *p = m + (size_t)k * next;
			int last = -1000000;
			for (int i = 0; i < n; i++) { if (p[(size_t)i * step] & 1) last = i; else if (i - last <= reach) p[(size_t)i * step] |= 2; }
			last = 1000000;
			for (int i = n - 1; i >= 0; i--) { if (p[(size_t)i * step] & 1) last = i; else if (last - i <= reach) p[(size_t)i * step] |= 2; }
			for (int i = 0; i < n; i++) if (p[(size_t)i * step]) p[(size_t)i * step] = 1;
		}
	}
}

typedef struct { Area *a; int t[25], n; } Batch;

static void cell_fn(void *ctx, int job) {
	const Batch *b = ctx;
	const Area *a = b->a;
	Cell *c = a->cells[b->t[job]];
	int tx = b->t[job] % a->tw, ty = b->t[job] / a->tw;
	Rect t = rect_xywh(tx * SIDE, ty * SIDE, SIDE, SIDE), doc = doc_bounds(a->d);
	Rect r = rect_isect(rect_make(t.x0 - a->reach, t.y0 - a->reach, t.x1 + a->reach, t.y1 + a->reach), doc);
	int w = rect_w(r), h = rect_h(r), any = 0;
	uint8_t *src = xmalloc((size_t)w * h * 5), *near_ = src + (size_t)w * h * 4;
	op_read_source_region_u8(a->d, a->l, r, true, src);
	Rect in = rect_isect(t, doc);
	for (int i = 0; i < w * h; i++) any |= near_[i] = far_from(src + (size_t)i * 4, a->seed) > a->tol;
	c->clean = !any;
	if (any) for (int y = in.y0; y < in.y1; y++) for (int x = in.x0; x < in.x1; x++) {
		size_t from = (size_t)(y - r.y0) * w + (x - r.x0), to = (size_t)(y - t.y0) * SIDE + (x - t.x0);
		c->ink[to] = (uint8_t)far_from(src + from * 4, a->seed);
		c->f[to] = near_[from] ? INK : 0;
	}
	if (any && a->reach) widen(near_, w, h, a->reach);
	if (any) for (int y = in.y0; y < in.y1; y++) for (int x = in.x0; x < in.x1; x++)
		if (near_[(size_t)(y - r.y0) * w + (x - r.x0)]) c->f[(y - t.y0) * SIDE + (x - t.x0)] |= NEAR;
	xfree(src);
}

/* The tile at (tx, ty). The ones around it are made with it, all at once: the search goes there next. */
static Cell *cell_at(Area *a, int tx, int ty) {
	Cell **c = &a->cells[ty * a->tw + tx];
	if (*c) return *c;
	Batch b = { a, { 0 }, 0 };
	int far_ = a->made < 9 ? 1 : 2;
	for (int y = imax(ty - far_, 0); y <= imin(ty + far_, a->th - 1); y++) for (int x = imax(tx - far_, 0); x <= imin(tx + far_, a->tw - 1); x++) {
		int t = y * a->tw + x;
		if (a->cells[t]) continue;
		a->cells[t] = xcalloc(1, sizeof(Cell));
		b.t[b.n++] = t;
	}
	par_for(b.n, cell_fn, &b);
	a->made += b.n;
	return *c;
}

/* The pixel's flags; NULL outside the document. */
static uint8_t *at(Area *a, int x, int y) {
	if (x < 0 || y < 0 || x >= a->d->w || y >= a->d->h) return NULL;
	return &cell_at(a, x / SIDE, y / SIDE)->f[(y % SIDE) * SIDE + x % SIDE];
}

/* The start of every stretch without a line near, n pixels along a row or down a column of one tile. */
static void open_runs(Area *a, Pts *st, int x, int y, int n, bool down) {
	const uint8_t *f = at(a, x, y);
	bool run = false;
	for (int k = 0; f && k < n; k++) {
		bool open = !(f[(size_t)k * (down ? SIDE : 1)] & (IN | NEAR));
		if (open && !run) pts_add(st, down ? x : x + k, down ? y + k : y);
		run = open;
	}
}

/* From (x, y) as far as no line is near, a tile at a time. False: it reached the edge of the document. */
static bool flood(Area *a, int x, int y, Pts *st) {
	pts_add(st, x, y);
	while (st->n) {
		Pt p = st->v[--st->n];
		Cell *c = cell_at(a, p.x / SIDE, p.y / SIDE);
		int ox = p.x / SIDE * SIDE, oy = p.y / SIDE * SIDE, w = imin(SIDE, a->d->w - ox), h = imin(SIDE, a->d->h - oy);
		uint8_t *row = c->f + (size_t)(p.y - oy) * SIDE;
		int x0 = p.x - ox, x1 = x0, y0 = p.y, y1 = p.y;
		if (row[x0] & (IN | NEAR)) continue;
		if (c->clean) { x0 = 0; x1 = w - 1; y0 = oy; y1 = oy + h - 1; }
		while (x0 > 0 && !(row[x0 - 1] & (IN | NEAR))) x0--;
		while (x1 < w - 1 && !(row[x1 + 1] & (IN | NEAR))) x1++;
		a->too_big = a->made > MAX_TILES;
		if (a->too_big || !(ox + x0) || !y0 || ox + x1 == a->d->w - 1 || y1 == a->d->h - 1) return false;
		if (c->clean) memset(c->f, IN, sizeof c->f); else memset(row + x0, IN, (size_t)(x1 - x0 + 1));
		if (!x0) open_runs(a, st, ox - 1, y0, y1 - y0 + 1, true);
		if (x1 == SIDE - 1) open_runs(a, st, ox + SIDE, y0, y1 - y0 + 1, true);
		open_runs(a, st, ox + x0, y0 - 1, x1 - x0 + 1, false);
		open_runs(a, st, ox + x0, y1 + 1, x1 - x0 + 1, false);
	}
	return true;
}

static const Pt SIDES[4] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };

static void rim(Area *a, Pts *out) {
	for (int t = 0; t < a->tw * a->th; t++) {
		if (!a->cells[t]) continue;
		const uint8_t *f = a->cells[t]->f;
		bool clean = a->cells[t]->clean;
		int ox = t % a->tw * SIDE, oy = t / a->tw * SIDE;
		if (clean && !(f[0] & IN)) continue;
		for (int y = 0; y < SIDE; y++) for (int x = 0; x < SIDE; x += clean && y && y < SIDE - 1 ? SIDE - 1 : 1) {
			if (!(f[y * SIDE + x] & IN)) continue;
			bool inner = x && y && x < SIDE - 1 && y < SIDE - 1 && (f[y * SIDE + x - 1] & f[y * SIDE + x + 1] & f[(y - 1) * SIDE + x] & f[(y + 1) * SIDE + x] & IN);
			if (!inner) pts_add(out, ox + x, oy + y);
		}
	}
}

static int ink_at(Area *a, int x, int y) { return a->cells[(y / SIDE) * a->tw + x / SIDE]->ink[(y % SIDE) * SIDE + x % SIDE]; }

/* One pixel further on every side: over clean paper, or (under) up to the darkest part of the line. */
static void grow(Area *a, Pts *front, bool under) {
	Pts next = { 0 };
	for (int i = 0; i < front->n; i++) for (int k = 0; k < 4; k++) {
		int x = front->v[i].x + SIDES[k].x, y = front->v[i].y + SIDES[k].y;
		uint8_t *f = at(a, x, y);
		if (!f || (*f & IN) || (!under && (*f & INK))) continue;
		if (under && ink_at(a, x, y) < ink_at(a, front->v[i].x, front->v[i].y)) continue;
		*f |= IN;
		pts_add(&next, x, y);
	}
	xfree(front->v);
	*front = next;
}

typedef struct { const Area *a; bool soft; int *t; Tile **tiles; Rect *in; } MaskJob;

static void mask_fn(void *ctx, int job) {
	const MaskJob *j = ctx;
	const Cell *c = j->a->cells[j->t[job]];
	uint8_t *m = tile_pin_mut_discard(j->tiles[job] = tile_new(AREA));
	Rect in = rect_make(SIDE, SIDE, 0, 0);
	for (int y = 0; y < SIDE; y++) {
		const uint8_t *f = c->f + (size_t)y * SIDE, *ink = c->ink + (size_t)y * SIDE;
		uint8_t *o = m + (size_t)y * SIDE;
		int x0 = SIDE, x1 = 0;
		for (int x = 0; x < SIDE; x++) {
			o[x] = !(f[x] & IN) ? 0 : j->soft && (f[x] & INK) ? (uint8_t)(255 - ink[x]) : 255;
			if (f[x] & IN) { x0 = imin(x0, x); x1 = x + 1; }
		}
		if (x1) in = rect_make(imin(in.x0, x0), imin(in.y0, y), imax(in.x1, x1), y + 1);
	}
	tile_unpin_mut(j->tiles[job]);
	int ox = j->t[job] % j->a->tw * SIDE, oy = j->t[job] / j->a->tw * SIDE;
	j->in[job] = in.x1 ? rect_make(in.x0 + ox, in.y0 + oy, in.x1 + ox, in.y1 + oy) : rect_make(0, 0, 0, 0);
}

static Rect write_mask(Area *a, bool soft, Surface *mask) {
	Rect all = { 0 };
	int n = 0;
	MaskJob j = { a, soft, xmalloc((size_t)a->made * sizeof *j.t), xmalloc((size_t)a->made * sizeof *j.tiles), xmalloc((size_t)a->made * sizeof *j.in) };
	for (int t = 0; t < a->tw * a->th; t++) if (a->cells[t]) j.t[n++] = t;
	par_for(n, mask_fn, &j);
	for (int i = 0; i < n; i++) {
		if (!j.in[i].x1) { tile_release(j.tiles[i]); continue; }
		surface_put_tile(mask, j.t[i] % a->tw, j.t[i] / a->tw, j.tiles[i]);
		all = rect_union(all, j.in[i]);
	}
	xfree(j.t); xfree(j.tiles); xfree(j.in);
	return all;
}

AreaFound op_closed_area(const Document *d, const Layer *l, int x, int y, const AreaOptions *o, Surface *mask, Rect *bounds) {
	if (x < 0 || y < 0 || x >= d->w || y >= d->h) return AREA_OPEN;
	PC_ZONE_BEGIN("ops.closed_area", CAT_CPU);
	Area a = { .d = d, .l = l, .tol = o->tolerance, .reach = iclamp((o->gap + 1) / 2, 0, 16), .tw = (d->w + SIDE - 1) / SIDE, .th = (d->h + SIDE - 1) / SIDE };
	a.cells = xcalloc((size_t)a.tw * a.th, sizeof *a.cells);
	op_read_source_region_u8(d, l, rect_xywh(x, y, 1, 1), true, a.seed);
	if (a.reach && (*at(&a, x, y) & NEAR)) { /* clicked right next to a line, or in a corner narrower than a gap: no gap is closed */
		for (int t = 0; t < a.tw * a.th; t++) { xfree(a.cells[t]); a.cells[t] = NULL; }
		a.reach = a.made = 0;
	}
	Pts p = { 0 };
	bool closed = flood(&a, x, y, &p);
	if (closed) {
		p.n = 0;
		rim(&a, &p);
		for (int k = 0; k < (a.reach ? a.reach + 2 : 0) && p.n; k++) grow(&a, &p, false);
		if (o->soft) {
			p.n = 0;
			rim(&a, &p);
			for (int k = 0; k < 3 && p.n; k++) grow(&a, &p, true);
		}
		static const float ZERO[1] = { 0 };
		surface_init(mask, pf_make(MODE_GRAYSCALE, SAMPLE_U8, false), ZERO);
		*bounds = write_mask(&a, o->soft, mask);
	}
	xfree(p.v);
	for (int t = 0; t < a.tw * a.th; t++) xfree(a.cells[t]);
	xfree(a.cells);
	PC_ZONE_END();
	return closed ? AREA_CLOSED : a.too_big ? AREA_TOO_BIG : AREA_OPEN;
}
