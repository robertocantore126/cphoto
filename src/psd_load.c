/* PSD / PSB pixels into a cphoto document (see psd.h). Each layer's channel bytes are read once,
 * in file order; bands of 256 document rows are decoded on the worker pool straight into the
 * layer's tiles. Tiles of one value become shared tiles (E2), fully transparent ones are dropped. */
#define PC_MEM_TAG MEM_IO
#include "psd.h"
#include "io.h"
#include "psd_fx.h"
#include "plat.h"
#include "trace/trace.h"

bool packbits_row(const uint8_t *src, size_t srclen, uint8_t *out, size_t n) {
	size_t i = 0, o = 0;
	while (o < n) {
		if (i >= srclen) return false;
		int h = (int8_t)src[i++];
		if (h >= 0) {
			size_t len = (size_t)h + 1;
			if (i + len > srclen || len > n - o) return false;
			memcpy(out + o, src + i, len);
			i += len;
			o += len;
		} else if (h != -128) {
			size_t len = (size_t)(1 - h);
			if (i >= srclen || len > n - o) return false;
			memset(out + o, src[i++], len);
			o += len;
		}
	}
	return true;
}

/* One decoded plane source: a channel's bytes in memory, with where each row starts. */
typedef struct {
	const uint8_t *data;
	size_t len;
	int comp;          /* 0 raw, 1 RLE, 2 ZIP, 3 ZIP+prediction */
	Rect r;            /* document rect the plane covers */
	size_t *row;       /* rows + 1 offsets into data */
	uint8_t *zip_buf;  /* inflated pixels when comp is 2 or 3 */
} Plane;

typedef struct {
	Plane *planes[4];  /* per component of the target pixel: NULL = 255 (opaque alpha) */
	int n;             /* components: 4 RGBA or 1 mask */
	Rect r;            /* target rect (layer or mask) */
	Surface *s;
	Tile **tiles;      /* the rect's tile grid, created before the parallel pass */
	uint8_t *uniform;  /* per tile: 1 when it came out one value */
	int tx0, ty0, tw, th;
	volatile long bad;
} Job;

typedef struct { uint8_t *buf; size_t cap; } Scratch;
static Scratch g_scratch[PAR_MAX_THREADS];

static uint8_t *scratch(size_t n) {
	Scratch *s = &g_scratch[par_worker_index()];
	if (s->cap < n) { xfree(s->buf); s->buf = xmalloc(n); s->cap = n; }
	return s->buf;
}

static bool decode_row(const Plane *p, int y, uint8_t *out) {
	int w = rect_w(p->r);
	int row = y - p->r.y0;
	if (p->zip_buf) { memcpy(out, p->zip_buf + p->row[row], (size_t)w); return true; }
	const uint8_t *src = p->data + p->row[row];
	size_t n = p->row[row + 1] - p->row[row];
	if (p->comp == 0) { if (n < (size_t)w) return false; memcpy(out, src, w); return true; }
	return packbits_row(src, n, out, (size_t)w);
}

/* Band i = tile row ty0 + i: decode the planes' rows, then write every tile of the row. */
static void band(void *ctx, int i) {
	Job *j = ctx;
	int ty = j->ty0 + i, w = rect_w(j->r);
	Rect br = rect_isect(rect_make(j->r.x0, ty * TILE_SIZE, j->r.x1, (ty + 1) * TILE_SIZE), j->r);
	int rows = rect_h(br);
	uint8_t *planes = scratch((size_t)w * rows * j->n);
	for (int c = 0; c < j->n; c++) {
		uint8_t *pl = planes + (size_t)c * w * rows;
		const Plane *p = j->planes[c];
		for (int y = br.y0; y < br.y1; y++) {
			uint8_t *o = pl + (size_t)(y - br.y0) * w;
			if (!p) { memset(o, 255, w); continue; }
			if (!decode_row(p, y, o)) { plat_inc(&j->bad); memset(o, 0, w); }
		}
	}
	for (int k = 0; k < j->tw; k++) {
		int idx = i * j->tw + k;
		Tile *t = j->tiles[idx];
		Rect tr = rect_isect(tile_rect(j->tx0 + k, ty), br);
		uint8_t *d = tile_pin_mut(t);
		for (int y = tr.y0; y < tr.y1; y++) {
			uint8_t *o = d + ((size_t)(y & (TILE_SIZE - 1)) * TILE_SIZE + (tr.x0 & (TILE_SIZE - 1))) * j->n;
			size_t at = (size_t)(y - br.y0) * w + (tr.x0 - j->r.x0);
			if (j->n == 1) { memcpy(o, planes + at, rect_w(tr)); continue; }
			const uint8_t *R = planes + at, *G = R + (size_t)w * rows, *B = G + (size_t)w * rows, *A = B + (size_t)w * rows;
			for (int x = 0; x < rect_w(tr); x++, o += 4) { o[0] = R[x]; o[1] = G[x]; o[2] = B[x]; o[3] = A[x]; }
		}
		j->uniform[idx] = tile_bytes_uniform(d, j->n);
		tile_unpin_mut(t);
	}
}

/* Row offsets of one channel; false when its bytes do not hold the rows they announce. */
static bool plane_rows(Plane *p, bool psb) {
	int h = rect_h(p->r), w = rect_w(p->r);
	if (p->len < 2) return false;
	p->comp = p->data[0] << 8 | p->data[1];
	if (p->comp == 0) {
		if (p->len < 2 + (size_t)w * h) return false;
		for (int y = 0; y <= h; y++) p->row[y] = 2 + (size_t)y * w;
		return true;
	}
	p->zip_buf = NULL;
	if (p->comp == 2 || p->comp == 3) {
		size_t total = (size_t)w * h;
		if (total > ((size_t)1 << 30)) return false;
		p->zip_buf = xmalloc(total ? total : 1);
		if (!psd_zlib_inflate(p->data + 2, p->len - 2, p->zip_buf, total)) {
			xfree(p->zip_buf); p->zip_buf = NULL; return false;
		}
		if (p->comp == 3) psd_zip_unpredict(p->zip_buf, w, h);
		for (int y = 0; y <= h; y++) p->row[y] = (size_t)y * w;
		return true;
	}
	if (p->comp != 1) return false;
	size_t cs = psb ? 4 : 2, at = 2 + cs * h;
	if (p->len < at) return false;
	for (int y = 0; y < h; y++) {
		const uint8_t *c = p->data + 2 + cs * y;
		size_t n = psb ? ((size_t)c[0] << 24 | c[1] << 16 | c[2] << 8 | c[3]) : ((size_t)c[0] << 8 | c[1]);
		p->row[y] = at;
		at += n;
	}
	p->row[h] = at;
	return at <= p->len;
}

/* Decodes planes into s over r; shares uniform tiles and drops the ones equal to the default. */
static bool fill_surface(Surface *s, Rect r, Plane **planes, int n, TileInterner *in) {
	if (rect_is_empty(r)) return true;
	Job j = { { planes[0], n > 1 ? planes[1] : NULL, n > 1 ? planes[2] : NULL, n > 1 ? planes[3] : NULL }, n, r, s };
	j.tx0 = tile_of(r.x0); j.ty0 = tile_of(r.y0);
	j.tw = tile_of(r.x1 - 1) - j.tx0 + 1; j.th = tile_of(r.y1 - 1) - j.ty0 + 1;
	size_t nt = (size_t)j.tw * j.th;
	j.tiles = xmalloc(sizeof(Tile *) * nt);
	j.uniform = xmalloc(nt);
	for (int y = 0; y < j.th; y++)
		for (int x = 0; x < j.tw; x++) j.tiles[y * j.tw + x] = surface_tile_mut(s, j.tx0 + x, j.ty0 + y);
	par_for(j.th, band, &j);
	int bpp = pf_bpp(s->fmt);
	for (size_t i = 0; i < nt; i++) {
		if (!j.uniform[i]) continue;
		int tx = j.tx0 + (int)(i % j.tw), ty = j.ty0 + (int)(i / j.tw);
		uint8_t px[MAX_CHANNELS * 4];
		memcpy(px, tile_pin(j.tiles[i]), bpp);
		tile_unpin(j.tiles[i]);
		if (memcmp(px, s->defbytes, bpp) == 0) surface_drop_tile(s, tx, ty);
		else surface_put_tile(s, tx, ty, interner_tile(in, s, px));
	}
	xfree(j.tiles);
	xfree(j.uniform);
	return j.bad == 0;
}

typedef struct { uint8_t *buf; size_t cap; size_t *rows; size_t rcap; } LoadBuf;

static bool read_channels(PsdFile *p, const PsdLayer *pl, LoadBuf *b) {
	if (!pl->nch) return true;
	uint64_t n = pl->ch[pl->nch - 1].off + pl->ch[pl->nch - 1].len - pl->ch[0].off;
	if (n > ((uint64_t)1 << 40)) return false;
	if (b->cap < n) { xfree(b->buf); b->buf = xmalloc((size_t)n); b->cap = (size_t)n; }
	return _fseeki64(p->f, (long long)pl->ch[0].off, SEEK_SET) == 0 && fread(b->buf, 1, (size_t)n, p->f) == n;
}

typedef struct { Plane *pls; bool psb; volatile long bad; } PlaneDecJob;
static void decode_plane_item(void *v, int i) {
	PlaneDecJob *j = (PlaneDecJob *)v;
	if (!plane_rows(&j->pls[i], j->psb)) plat_inc(&j->bad);
}
static bool decode_planes_par(Plane *pls, int used, bool psb) {
	if (used <= 0) return true;
	if (used == 1) return plane_rows(&pls[0], psb);
	PlaneDecJob j = { pls, psb, 0 };
	par_for(used, decode_plane_item, &j);
	return j.bad == 0;
}

/* The pixels (channels 0, 1, 2, -1) and the user mask (-2) of one layer. */
static bool load_layer(PsdFile *p, const PsdLayer *pl, Layer *l, LoadBuf *b, TileInterner *in, bool pixels) {
	if (!read_channels(p, pl, b)) return false;
	if ((int64_t)pl->right - (int64_t)pl->left > 300000 || (int64_t)pl->bottom - (int64_t)pl->top > 300000 ||
		(int64_t)pl->mright - (int64_t)pl->mleft > 300000 || (int64_t)pl->mbottom - (int64_t)pl->mtop > 300000) return false;
	Rect lr = rect_make(pl->left, pl->top, pl->right, pl->bottom);
	Rect mr = rect_make(pl->mleft, pl->mtop, pl->mright, pl->mbottom);
	int maxh = imax(rect_h(lr), rect_h(mr)) + 1;
	int maxw = imax(rect_w(lr), rect_w(mr));
	if (maxh <= 0 || maxh > 300001 || maxw < 0 || maxw > 300000) return false;
	size_t need = (size_t)maxh * 5;
	if (b->rcap < need) { xfree(b->rows); b->rows = xmalloc(sizeof(size_t) * need); b->rcap = need; }
	Plane pls[5] = { 0 };
	Plane *rgba[4] = { NULL, NULL, NULL, NULL }, *mask = NULL;
	int used = 0;
	bool ok = true;
	for (int c = 0; ok && c < pl->nch; c++) {
		int id = pl->ch[c].id;
		bool is_mask = id == -2;
		if (!(is_mask || (id >= -1 && id <= 2))) continue;
		if (!is_mask && !pixels) continue;
		if (is_mask ? mask != NULL : rgba[id < 0 ? 3 : id] != NULL) continue;
		if (used >= 5) { ok = false; break; }
		Plane *q = &pls[used];
		q->data = b->buf + (pl->ch[c].off - pl->ch[0].off);
		q->len = (size_t)pl->ch[c].len;
		q->r = is_mask ? mr : lr;
		q->row = b->rows + (size_t)used * maxh;
		if (rect_is_empty(q->r)) continue;
		used++;
		if (is_mask) mask = q;
		else rgba[id < 0 ? 3 : id] = q;
	}
	if (ok) ok = decode_planes_par(pls, used, p->psb);
	if (ok && pixels && rgba[0] && rgba[1] && rgba[2]) ok = fill_surface(&l->pixels, lr, rgba, 4, in);
	if (ok && mask && pl->has_mask) ok = fill_surface(&l->mask, mr, &mask, 1, in);
	for (int i = 0; i < used; i++) xfree(pls[i].zip_buf);
	return ok;
}

typedef struct {
	volatile long refs;
	PlatMmap *mmap;
	const uint8_t *base;
	uint64_t size;
	bool psb;
} PsdBacking;

typedef struct {
	PsdBacking *backing;
	Rect lr, mr;
	int nch;
	PsdChannel ch[PSD_MAX_CHANNELS];
	bool pixels;
	bool has_mask;
} LazyLayerCtx;

static void backing_release(PsdBacking *b) {
	if (!b || plat_dec(&b->refs) > 0) return;
	plat_mmap_close(b->mmap);
	xfree(b);
}

static void lazy_free_ctx(void *vctx) {
	LazyLayerCtx *c = (LazyLayerCtx *)vctx;
	if (!c) return;
	backing_release(c->backing);
	xfree(c);
}

static bool lazy_decode_layer(Layer *l, void *vctx) {
	LazyLayerCtx *c = (LazyLayerCtx *)vctx;
	if (!c || !c->backing || !c->backing->base) return false;
	int maxh = imax(rect_h(c->lr), rect_h(c->mr)) + 1;
	if (maxh <= 0 || maxh > 300001) return false;
	size_t *rows = xmalloc(sizeof(size_t) * (size_t)maxh * 5);
	Plane pls[5] = { 0 };
	Plane *rgba[4] = { NULL, NULL, NULL, NULL }, *mask = NULL;
	int used = 0;
	bool ok = true;
	for (int i = 0; ok && i < c->nch; i++) {
		int id = c->ch[i].id;
		bool is_mask = id == -2;
		if (!(is_mask || (id >= -1 && id <= 2))) continue;
		if (!is_mask && !c->pixels) continue;
		if (is_mask ? mask != NULL : rgba[id < 0 ? 3 : id] != NULL) continue;
		if (used >= 5) { ok = false; break; }
		if (c->ch[i].off > c->backing->size || c->ch[i].len > c->backing->size - c->ch[i].off) { ok = false; break; }
		Plane *q = &pls[used];
		q->data = c->backing->base + c->ch[i].off;
		q->len = (size_t)c->ch[i].len;
		q->r = is_mask ? c->mr : c->lr;
		q->row = rows + (size_t)used * maxh;
		if (rect_is_empty(q->r)) continue;
		used++;
		if (is_mask) mask = q;
		else rgba[id < 0 ? 3 : id] = q;
	}
	if (ok) ok = decode_planes_par(pls, used, c->backing->psb);
	if (ok) {
		TileInterner in = { 0 };
		if (c->pixels && rgba[0] && rgba[1] && rgba[2]) fill_surface(&l->pixels, c->lr, rgba, 4, &in);
		if (c->has_mask && mask) fill_surface(&l->mask, c->mr, &mask, 1, &in);
		interner_free(&in);
	}
	for (int i = 0; i < used; i++) xfree(pls[i].zip_buf);
	xfree(rows);
	return ok;
}

static void attach_lazy_layer(Layer *l, PsdBacking *backing, const PsdLayer *pl, bool pixels) {
	LazyLayerCtx *c = xcalloc(1, sizeof *c);
	plat_inc(&backing->refs);
	c->backing = backing;
	c->lr = rect_make(pl->left, pl->top, pl->right, pl->bottom);
	c->mr = rect_make(pl->mleft, pl->mtop, pl->mright, pl->mbottom);
	c->nch = pl->nch;
	memcpy(c->ch, pl->ch, (size_t)pl->nch * sizeof(PsdChannel));
	c->pixels = pixels;
	c->has_mask = pl->has_mask;
	LayerLazy *lz = xcalloc(1, sizeof *lz);
	lz->refs = 1;
	lz->decode = lazy_decode_layer;
	lz->free_ctx = lazy_free_ctx;
	lz->ctx = c;
	lz->bounds = pl->has_mask ? rect_union(c->lr, c->mr) : c->lr;
	lz->has_bounds = true;
	l->lazy = lz;
	l->lazy_state = 0;
}

static BlendMode map_blend(const char k[4]) {
	static const struct { const char *key; BlendMode m; } T[] = {
		{ "pass", BLEND_PASS_THROUGH }, { "norm", BLEND_NORMAL }, { "diss", BLEND_DISSOLVE }, { "dark", BLEND_DARKEN },
		{ "mul ", BLEND_MULTIPLY }, { "idiv", BLEND_COLOR_BURN }, { "lbrn", BLEND_LINEAR_BURN }, { "dkCl", BLEND_DARKER_COLOR },
		{ "lite", BLEND_LIGHTEN }, { "scrn", BLEND_SCREEN }, { "div ", BLEND_COLOR_DODGE }, { "lddg", BLEND_LINEAR_DODGE },
		{ "lgCl", BLEND_LIGHTER_COLOR }, { "over", BLEND_OVERLAY }, { "sLit", BLEND_SOFT_LIGHT }, { "hLit", BLEND_HARD_LIGHT },
		{ "vLit", BLEND_VIVID_LIGHT }, { "lLit", BLEND_LINEAR_LIGHT }, { "pLit", BLEND_PIN_LIGHT }, { "hMix", BLEND_HARD_MIX },
		{ "diff", BLEND_DIFFERENCE }, { "smud", BLEND_EXCLUSION }, { "fsub", BLEND_SUBTRACT }, { "fdiv", BLEND_DIVIDE },
		{ "hue ", BLEND_HUE }, { "sat ", BLEND_SATURATION }, { "colr", BLEND_COLOR }, { "lum ", BLEND_LUMINOSITY },
	};
	for (size_t i = 0; i < sizeof T / sizeof *T; i++) if (memcmp(k, T[i].key, 4) == 0) return T[i].m;
	return BLEND_NORMAL;
}

/* Groups, top down: a layer inside a hidden group is hidden. cphoto has no groups yet (E3.6), so
 * they are flattened; that is exact for a visible pass-through group at 100%, and approximate for
 * any other, which the report counts. */
static void group_state(const PsdFile *p, bool *hidden, PsdReport *rep) {
	enum { MAXD = 64 };
	bool vis[MAXD];
	int depth = 0;
	for (int i = p->nlayers - 1; i >= 0; i--) {
		const PsdLayer *pl = &p->layers[i];
		bool parent = depth == 0 || vis[depth - 1];
		hidden[i] = !parent;
		if (pl->section == 1 || pl->section == 2) {
			rep->groups++;
			bool pass = memcmp(pl->blend, "pass", 4) == 0 || memcmp(pl->section_blend, "pass", 4) == 0;
			if (!pass || pl->opacity != 255 || pl->fill != 255 || pl->has_mask) rep->approx_groups++;
			if (depth < MAXD) vis[depth++] = parent && !(pl->flags & 2);
		} else if (pl->section == 3 && depth > 0) {
			depth--;
		}
	}
}

static void common(Layer *l, const PsdLayer *pl, bool group_hidden, bool as_group) {
	l->visible = !(pl->flags & 2) && !group_hidden;
	l->blend = map_blend(pl->blend);
	/* a group's mode is its lsct key when it has one: the record itself says norm for pass-through */
	if (as_group && pl->section_blend[0]) l->blend = map_blend(pl->section_blend);
	if (l->blend == BLEND_PASS_THROUGH && !as_group) l->blend = BLEND_NORMAL; /* only groups pass through */
	l->opacity = pl->opacity / 255.0f;
	l->fill_opacity = pl->fill / 255.0f;
	l->clipped = pl->clipping != 0;
	l->locks.transparent = (pl->lspf & 1u) != 0;
	l->locks.pixels = (pl->lspf & 2u) != 0;
	l->locks.position = (pl->lspf & 4u) != 0;
	l->locks.all = (pl->lspf & 0x80000000u) != 0;
	if (pl->has_mask) {
		float def = pl->mdefault / 255.0f;
		surface_free(&l->mask);
		surface_init(&l->mask, pf_make(MODE_GRAYSCALE, SAMPLE_U8, false), &def);
		l->has_mask = true;
		l->mask_enabled = !(pl->mflags & 2);
	}
}

static void left_out(PsdReport *rep, const char *why) {
	rep->unsupported_adjust++;
	for (int i = 0; i < 6; i++) {
		if (!rep->why[i][0]) snprintf(rep->why[i], sizeof rep->why[i], "%s", why);
		if (strcmp(rep->why[i], why) == 0) { rep->why_count[i]++; return; }
	}
}

/* The effects of one layer: their counts, and why any were left out. */
static void merge_fx(PsdReport *rep, const FxStats *st) {
	rep->fx_applied += st->applied;
	rep->fx_skipped += st->skipped;
	for (int i = 0; i < 3; i++) {
		int slot = -1;
		if (!st->why[i][0]) continue;
		for (int k = 0; k < 3; k++) {
			if (!strcmp(rep->fx_why[k], st->why[i])) { rep->fx_why_n[k] += st->why_n[i]; slot = -2; break; }
			if (!rep->fx_why[k][0] && slot == -1) slot = k;
		}
		if (slot >= 0) {
			snprintf(rep->fx_why[slot], sizeof rep->fx_why[slot], "%s", st->why[i]);
			rep->fx_why_n[slot] = st->why_n[i];
		}
	}
}

static void note(PsdReport *rep, const char *what, int n) {
	if (!n) return;
	size_t at = strlen(rep->notes);
	snprintf(rep->notes + at, sizeof rep->notes - at, "%s%d %s", at ? ", " : "", n, what);
}

/* A file without layers: its composite is the document. */
static bool flat_layer(PsdFile *p, Document *d, TileInterner *in, char *err, size_t cap) {
	size_t bytes = (size_t)p->w * (size_t)p->h * 4u;
	uint8_t *rgba = xmalloc_try(bytes);
	if (!rgba) { snprintf(err, cap, "Not enough memory for a flat %dx%d Photoshop document.", p->w, p->h); return false; }
	bool ok = psd_read_merged(p, rgba, err, cap);
	if (ok) {
		Layer l;
		layer_init(&l, d, "Background");
		Rect r = doc_bounds(d);
		for (int ty = 0; ty <= tile_of(r.y1 - 1); ty++)
			for (int tx = 0; tx <= tile_of(r.x1 - 1); tx++) {
				Tile *t = surface_tile_mut(&l.pixels, tx, ty);
				uint8_t *o = tile_pin_mut(t);
				Rect tr = rect_isect(tile_rect(tx, ty), r);
				for (int y = tr.y0; y < tr.y1; y++)
					memcpy(o + ((size_t)(y & 255) * TILE_SIZE + (tr.x0 & 255)) * 4, rgba + ((size_t)y * p->w + tr.x0) * 4, (size_t)rect_w(tr) * 4);
				tile_unpin_mut(t);
			}
		surface_share_uniform(&l.pixels, in);
		doc_insert_layer(d, 0, &l);
	}
	xfree(rgba);
	return ok;
}

static void attach_psd_fx(const PsdLayer *pl, const Document *d, Layer *l, PsdReport *rep) {
	Fx fx = { 0 };
	FxStats st = { 0 };
	bool has_fx = pl->fx_len && psd_fx_parse(pl, &fx, &st);
	if (!pl->fx_len && pl->lrfx_len) has_fx = psd_fx_parse_legacy(pl->lrfx, pl->lrfx_len, &fx, &st);
	if (has_fx) {
		/* A pattern effect paints the file's own pattern (Patt block, by id). One whose pattern is
		 * not in the file is left out and reported, never painted with a stand-in. */
		for (int i = 0; i < fx.n; i++) {
			FxEffect *e = &fx.e[i];
			bool needs = e->kind == FX_PATTERN_OVERLAY || (e->kind == FX_STROKE && e->fill_type == 2);
			const char *why = NULL;
			if (needs && !doc_pattern_find(d, e->pat_id)) why = e->kind == FX_STROKE ? "a pattern stroke whose pattern is not in the file" : "a pattern overlay whose pattern is not in the file";
			else if (e->kind == FX_BEVEL && e->bevel_tex && !doc_pattern_find(d, e->tex_id)) why = "a bevel texture whose pattern is not in the file";
			if (!why) continue;
			fx_skipped_add(&st, why);
			memmove(&fx.e[i], &fx.e[i + 1], sizeof fx.e[0] * (size_t)(fx.n - i - 1));
			fx.n--;
			i--;
		}
		fx.has_ref = pl->has_fxrp;
		fx.ref[0] = pl->fxrp[0];
		fx.ref[1] = pl->fxrp[1];
		layer_fx_assign(l, &fx);
		l->fx_expanded = l->fx->n > 0;
		if (!l->visible || l->opacity <= 0.0f) {
			l->fx_dirty = l->fx->on && l->fx->n > 0;
			merge_fx(rep, &st);
			return;
		}
		char ferr[128] = "";
		FxStack *fst = layer_fx_stack_mut(l);
		if (!psd_fx_build(l, l->fx, d, fst, &st, ferr, sizeof ferr)) {
			l->fx_skipped = true;
			fx_skipped_add(&st, ferr[0] ? ferr : "an effect that could not be built");
			fx_stack_release(l->fx_stack);
			l->fx_stack = NULL;
		} else if (fst->next == 0 && fst->nover == 0) {
			fx_stack_release(l->fx_stack);
			l->fx_stack = NULL;
		} else {
			rep->fx_layers += fst->next + fst->nover;
		}
		merge_fx(rep, &st);
	} else if (pl->effects && !pl->adj[0]) {
		rep->fx_none++;
	}
}

static void preload_lazy_worker(void *vctx, int i) {
	const Layer * const *ls = (const Layer * const *)vctx;
	layer_ensure_loaded(ls[i]);
}

static void preload_visible_lazy(Document *d) {
	if (!d || !io_has_progress()) return;
	const Layer **todo = xmalloc((size_t)imax(d->nlayers, 1) * sizeof(const Layer *));
	int ntodo = 0;
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		if (l->lazy && l->lazy_state != 2 && l->visible && doc_layer_ancestors_visible(d, i))
			todo[ntodo++] = l;
	}
	if (ntodo >= 16) {
		io_progress(0.35f, "Loading layers");
		for (int off = 0; off < ntodo; off += 64) {
			int cnt = imin(64, ntodo - off);
			par_for(cnt, preload_lazy_worker, (void *)(todo + off));
			io_progress(0.35f + 0.50f * ((float)(off + cnt) / (float)ntodo), "Loading layers");
		}
	}
	xfree(todo);
}

Document *psd_to_document(PsdFile *p, const char *name, PsdReport *rep, char *err, size_t cap) {
	PsdReport local;
	if (!rep) rep = &local;
	memset(rep, 0, sizeof *rep);
	PC_ZONE_BEGIN("psd.pixels", CAT_IO);
	Document *d = doc_new(p->w, p->h, MODE_RGB, SAMPLE_U8, NULL, name);
	doc_remove_layer(d, 0);
	if (p->patt) psd_patterns_load(p->patt, p->patt_len, d); /* before any layer: effects paint with them */
	bool real_groups = true;
	bool *hidden = xcalloc((size_t)imax(p->nlayers, 1), sizeof(bool));
	if (!real_groups) group_state(p, hidden, rep);
	LoadBuf b = { 0 };
	TileInterner in = { 0 };
	PsdBacking *backing = NULL;
	if (p->mmap && !CPHOTO_SW(CPHOTO_EAGER_PSD_OPEN)) {
		uint64_t msz = 0;
		const uint8_t *mbase = plat_mmap_data(p->mmap, &msz);
		if (mbase && msz > 0) {
			backing = xcalloc(1, sizeof *backing);
			backing->refs = 1;
			backing->mmap = p->mmap;
			backing->base = mbase;
			backing->size = msz;
			backing->psb = p->psb;
			p->mmap = NULL; /* PsdBacking now owns the mmap */
		}
	}
	int grp_start[64];
	int grp_depth = 0;
	bool ok = true;
	for (int i = 0; ok && i < p->nlayers; i++) {
		io_progress((backing && io_has_progress() ? 0.35f : 1.0f) * ((float)i / (float)p->nlayers), "Reading layers");
		const PsdLayer *pl = &p->layers[i];
		if (pl->section == 3) {
			if (real_groups && grp_depth < 64) grp_start[grp_depth++] = d->nlayers;
			continue;
		}
		if (pl->section == 1 || pl->section == 2) {
			if (!real_groups) continue;
			rep->groups++;
			int start = (grp_depth > 0) ? grp_start[--grp_depth] : d->nlayers;
			Layer l;
			layer_init(&l, d, pl->name[0] ? pl->name : "Group");
			l.kind = LAYER_GROUP;
			l.expanded = (pl->section == 1);
			common(&l, pl, false, true);
			ok = load_layer(p, pl, &l, &b, &in, false);
			if (!ok) { layer_free(&l); break; }
			int gidx = doc_insert_layer(d, d->nlayers, &l);
			for (int k = start; k < gidx; k++)
				if (d->layers[k]->parent_id == 0) doc_set_parent(d, k, d->layers[gidx]->id);
			if ((pl->fx || pl->lrfx) && d->layers[gidx]->visible && d->layers[gidx]->opacity > 0.0f) {
				for (int k = start; k < gidx; k++)
					if (d->layers[k]->visible && d->layers[k]->opacity > 0.0f)
						layer_ensure_loaded(doc_layer_mut(d, k));
			}
			attach_psd_fx(pl, d, doc_layer_mut(d, gidx), rep);
			continue;
		}
		if (pl->section != 0) continue;
		rep->layers++;
		Layer l;
		layer_init(&l, d, pl->name[0] ? pl->name : "Layer");
		common(&l, pl, real_groups ? false : hidden[i], false);
		bool pixels = true;
		if (pl->adj[0]) {
			rep->adjustments++;
			char why[64];
			if (!psd_map_adjust(pl, &l.adjust, why, sizeof why)) { left_out(rep, why); layer_free(&l); continue; }
			l.kind = LAYER_ADJUSTMENT;
			pixels = false;
		} else {
			rep->pixel_layers++;
			rep->effects += pl->effects;
			rep->smart += pl->smart;
			rep->text += pl->text;
			rep->fill_layers += pl->fill_layer;
		}
		if (backing && pl->nch > 0) attach_lazy_layer(&l, backing, pl, pixels);
		else ok = load_layer(p, pl, &l, &b, &in, pixels);
		if (!ok) { snprintf(err, cap, "The pixels of layer %d (\"%s\") are damaged or use ZIP compression, which is not read yet.", i, pl->name); layer_free(&l); break; }
		if (pl->smart) { layer_ensure_loaded(&l); doc_layer_init_smart(d, &l); }
		if ((pl->fx || pl->lrfx) && l.visible) layer_ensure_loaded(&l);
		attach_psd_fx(pl, d, &l, rep);
		doc_insert_layer(d, d->nlayers, &l);
	}
	xfree(b.buf);
	xfree(b.rows);
	xfree(hidden);
	backing_release(backing);
	if (ok && d->nlayers == 0) ok = flat_layer(p, d, &in, err, cap);
	interner_free(&in);
	note(rep, "groups flattened approximately", rep->approx_groups);
	note(rep, "adjustment layers not computed (left out)", rep->unsupported_adjust);
	for (int k = 0; k < 6 && rep->why[k][0]; k++) note(rep, rep->why[k], rep->why_count[k]);
	note(rep, "layers with effects", rep->effects);
	note(rep, "layer effects drawn as planes", rep->fx_applied);
	note(rep, "layers whose layer effects are all switched off", rep->fx_none);
	for (int k = 0; k < 3 && rep->fx_why[k][0]; k++) note(rep, rep->fx_why[k], rep->fx_why_n[k]);
	note(rep, "smart objects, text or fill layers (shown as stored pixels)", rep->smart + rep->text + rep->fill_layers);
	PC_ZONE_END();
	if (!ok) { doc_free(d); return NULL; }
	if (p->icc_data && p->icc_size > 0) {
		char pname[64] = "";
		plat_icc_profile_name(p->icc_data, p->icc_size, pname, sizeof pname);
		/* kept with the pixels as stored, so a PSD round trip is exact at any depth; Edit >
		 * Convert to Profile converts on request */
		doc_set_icc(d, p->icc_data, p->icc_size, pname);
	}
	d->active = imax(0, d->nlayers - 1);
	preload_visible_lazy(d);
	return d;
}

/* ---- the composite image the file carries ---- */

static bool merged_row(PsdFile *p, int comp, const uint8_t *k, size_t cs, uint8_t *src, size_t srccap, uint8_t *row, int w) {
	if (comp == 0) return fread(row, 1, (size_t)w, p->f) == (size_t)w;
	size_t n = cs == 4 ? ((size_t)k[0] << 24 | k[1] << 16 | k[2] << 8 | k[3]) : ((size_t)k[0] << 8 | k[1]);
	return n <= srccap && fread(src, 1, n, p->f) == n && packbits_row(src, n, row, (size_t)w);
}

bool psd_read_merged(PsdFile *p, uint8_t *rgba, char *err, size_t cap) {
	PC_ZONE_BEGIN("psd.merged", CAT_IO);
	int w = p->w, h = p->h, nc = imin(p->channels, 4);
	bool ok = _fseeki64(p->f, (long long)p->merged_off, SEEK_SET) == 0;
	uint8_t cw[2] = { 0, 0 };
	ok = ok && fread(cw, 1, 2, p->f) == 2;
	int comp = cw[0] << 8 | cw[1];
	if (p->channels <= 0 || p->channels > 64) {
		snprintf(err, cap, "The composite image in the file could not be read.");
		PC_ZONE_END();
		return false;
	}
	size_t cs = p->psb ? 4 : 2, rows = (size_t)p->channels * h, srccap = (size_t)w * 2 + 16;
	uint8_t *counts = NULL, *row = xmalloc((size_t)w), *src = xmalloc(srccap);
	if (ok && (comp == 2 || comp == 3)) {
		long long cur = _ftelli64(p->f);
		_fseeki64(p->f, 0, SEEK_END);
		long long end = _ftelli64(p->f);
		_fseeki64(p->f, cur, SEEK_SET);
		size_t slen = (end > cur) ? (size_t)(end - cur) : 0;
		size_t plane_n = (size_t)w * h, total = (size_t)p->channels * plane_n;
		uint8_t *zsrc = xmalloc(slen ? slen : 1), *raw = xmalloc(total ? total : 1);
		ok = fread(zsrc, 1, slen, p->f) == slen && psd_zlib_inflate(zsrc, slen, raw, total);
		if (ok && comp == 3) psd_zip_unpredict(raw, w, p->channels * h);
		if (ok) {
			if (nc < 4) for (size_t i = 0; i < plane_n; i++) rgba[i * 4 + 3] = 255;
			for (int c = 0; c < nc; c++) {
				const uint8_t *srcp = raw + (size_t)c * plane_n;
				for (size_t i = 0; i < plane_n; i++) rgba[i * 4 + c] = srcp[i];
			}
		}
		xfree(raw); xfree(zsrc); xfree(row); xfree(src);
		if (!ok) snprintf(err, cap, "The composite image in the file could not be read.");
		PC_ZONE_END();
		return ok;
	}
	if (ok && comp == 1) {
		counts = xmalloc(rows * cs);
		ok = fread(counts, 1, rows * cs, p->f) == rows * cs;
	} else if (ok && comp != 0) {
		ok = false;
	}
	if (nc < 4) for (size_t i = 0; i < (size_t)w * h; i++) rgba[i * 4 + 3] = 255;
	for (int c = 0; ok && c < nc; c++)
		for (int y = 0; ok && y < h; y++) {
			ok = merged_row(p, comp, counts ? counts + ((size_t)c * h + y) * cs : NULL, cs, src, srccap, row, w);
			uint8_t *o = rgba + (size_t)y * w * 4 + c;
			for (int x = 0; ok && x < w; x++, o += 4) *o = row[x];
		}
	xfree(counts);
	xfree(row);
	xfree(src);
	if (!ok) snprintf(err, cap, "The composite image in the file could not be read.");
	PC_ZONE_END();
	return ok;
}
