/* Per-tile Smart Filter evaluation with LRU tile stage cache (CPHOTO_SMART_TILES).
 * Evaluates local/halo smart filters tile-by-tile in parallel and caches each stage's
 * tiles keyed by (stage_key, tx, ty) with hit/miss/eviction counters (RULES 2.4). */
#define PC_MEM_TAG MEM_CACHE
#include "engine.h"
#include "filters.h"
#include "compose.h"
#include "job.h"
#include "trace/trace.h"
#include <string.h>

#define SMART_TILE_CACHE_SLOTS 2048

typedef struct {
	uint64_t stage_key;
	int tx, ty;
	uint64_t lru;
	Tile *tile;
	bool valid;
} SmartTileSlot;

static PlatRw g_st_lock;
static SmartTileSlot g_st_cache[SMART_TILE_CACHE_SLOTS];
static uint64_t g_st_lru;
static int64_t g_st_hits, g_st_misses, g_st_evicts, g_st_fallbacks;

void smart_tile_cache_clear(void) {
	plat_rw_exclusive(&g_st_lock);
	for (int i = 0; i < SMART_TILE_CACHE_SLOTS; i++) {
		if (g_st_cache[i].valid && g_st_cache[i].tile) tile_release(g_st_cache[i].tile);
		g_st_cache[i].tile = NULL;
		g_st_cache[i].valid = false;
	}
	g_st_hits = g_st_misses = g_st_evicts = g_st_fallbacks = 0;
	plat_rw_exclusive_done(&g_st_lock);
}

void smart_tile_cache_stats(int64_t *hits, int64_t *misses, int64_t *evicts, int64_t *fallbacks) {
	plat_rw_shared(&g_st_lock);
	if (hits) *hits = g_st_hits;
	if (misses) *misses = g_st_misses;
	if (evicts) *evicts = g_st_evicts;
	if (fallbacks) *fallbacks = g_st_fallbacks;
	plat_rw_shared_done(&g_st_lock);
}

static Tile *st_cache_get(uint64_t key, int tx, int ty) {
	plat_rw_exclusive(&g_st_lock);
	for (int i = 0; i < SMART_TILE_CACHE_SLOTS; i++) {
		if (g_st_cache[i].valid && g_st_cache[i].stage_key == key &&
		    g_st_cache[i].tx == tx && g_st_cache[i].ty == ty) {
			g_st_cache[i].lru = ++g_st_lru;
			Tile *t = g_st_cache[i].tile;
			if (t) tile_retain(t);
			g_st_hits++;
			plat_rw_exclusive_done(&g_st_lock);
			PC_COUNT(C_SMART_TILE_HIT, 1);
			return t;
		}
	}
	g_st_misses++;
	plat_rw_exclusive_done(&g_st_lock);
	PC_COUNT(C_SMART_TILE_MISS, 1);
	return NULL;
}

static void st_cache_put(uint64_t key, int tx, int ty, Tile *t) {
	if (!t) return;
	plat_rw_exclusive(&g_st_lock);
	int pick = 0;
	for (int i = 0; i < SMART_TILE_CACHE_SLOTS; i++) {
		if (g_st_cache[i].valid && g_st_cache[i].stage_key == key &&
		    g_st_cache[i].tx == tx && g_st_cache[i].ty == ty) { pick = i; break; }
		if (!g_st_cache[i].valid) { pick = i; break; }
		if (g_st_cache[i].lru < g_st_cache[pick].lru) pick = i;
	}
	if (g_st_cache[pick].valid) {
		if (g_st_cache[pick].stage_key != key || g_st_cache[pick].tx != tx || g_st_cache[pick].ty != ty) {
			g_st_evicts++;
			PC_COUNT(C_SMART_TILE_EVICT, 1);
		}
		if (g_st_cache[pick].tile) tile_release(g_st_cache[pick].tile);
	}
	tile_retain(t);
	g_st_cache[pick].stage_key = key;
	g_st_cache[pick].tx = tx;
	g_st_cache[pick].ty = ty;
	g_st_cache[pick].tile = t;
	g_st_cache[pick].lru = ++g_st_lru;
	g_st_cache[pick].valid = true;
	plat_rw_exclusive_done(&g_st_lock);
}

typedef struct {
	const Document *d;
	const SmartData *sd;
	const Surface *src_sf;
	const SmartFilterEntry *fe;
	FilterExParams params;
	GalleryStack gst;
	bool is_gallery, use_fm;
	int grow;
	Rect dom, r;
	int tx0, ty0, tw;
	uint64_t stage_key;
	Tile **out_tiles;
	volatile long failed;
} SmartTileJob;

static void combine_smart_tile(const FilterPass *fp, const float *fmask, Rect tr, float op, BlendMode blend, float *wb) {
	size_t rw = (size_t)rect_w(tr);
	for (int y = 0; y < rect_h(tr); y++) {
		for (int x = 0; x < rect_w(tr); x++) {
			size_t si = ((size_t)(fp->ry + y) * (size_t)fp->w + (size_t)(fp->rx + x)) * 4;
			size_t di = ((size_t)y * rw + (size_t)x) * 4;
			float cov = op * (fmask ? fclamp(fmask[(size_t)y * rw + (size_t)x], 0.0f, 1.0f) : 1.0f);
			float src_px[4] = { fp->out[si], fp->out[si + 1], fp->out[si + 2], fp->out[si + 3] };
			if (blend == BLEND_NORMAL) {
				for (int c = 0; c < 4; c++) wb[di + c] = fp->in[si + c] + (src_px[c] - fp->in[si + c]) * cov;
			} else {
				float blended[4];
				composite(blend, fp->in + si, src_px, cov, blended);
				memcpy(wb + di, blended, 16);
			}
		}
	}
}

static void smart_tile_worker(void *ctx, int idx) {
	SmartTileJob *j = (SmartTileJob *)ctx;
	if (j->failed) return;
	int tx = j->tx0 + (idx % j->tw), ty = j->ty0 + (idx / j->tw);
	Rect tr = rect_isect(tile_rect(tx, ty), j->r);
	if (rect_is_empty(tr)) return;

	Tile *cached = st_cache_get(j->stage_key, tx, ty);
	if (cached) { j->out_tiles[idx] = cached; return; }

	Rect g = rect_isect(rect_make(tr.x0 - j->grow, tr.y0 - j->grow, tr.x1 + j->grow, tr.y1 + j->grow), j->dom);
	size_t ng = (size_t)rect_w(g) * (size_t)rect_h(g);
	size_t nm = (size_t)rect_w(tr) * (size_t)rect_h(tr);
	size_t mark = job_arena_mark();
	size_t bytes_in = ng * 4 * sizeof(float), bytes_wb = nm * 4 * sizeof(float), bytes_fm = j->use_fm ? nm * sizeof(float) : 0;
	bool heap = false;
	float *in = (float *)job_arena_alloc(bytes_in);
	float *out = in ? (float *)job_arena_alloc(bytes_in) : NULL;
	float *wb = out ? (float *)job_arena_alloc(bytes_wb) : NULL;
	float *fmask = (wb && bytes_fm) ? (float *)job_arena_alloc(bytes_fm) : NULL;
	if (!in || !out || !wb || (bytes_fm && !fmask)) {
		job_arena_reset(mark);
		heap = true;
		in = xmalloc_try(bytes_in); out = xmalloc_try(bytes_in);
		wb = xmalloc_try(bytes_wb); fmask = bytes_fm ? xmalloc_try(bytes_fm) : NULL;
		if (!in || !out || !wb || (bytes_fm && !fmask)) {
			xfree(fmask); xfree(wb); xfree(out); xfree(in);
			plat_xchg(&j->failed, 1);
			return;
		}
	}
	surface_read_rgba_region(j->src_sf, g, in);
	if (fmask) {
		if (j->sd->has_filter_mask && j->sd->filter_mask_enabled) surface_read_mask_region(&j->sd->filter_mask, tr, fmask);
		else for (size_t i = 0; i < nm; i++) fmask[i] = 1.0f;
		if (j->fe->has_mask && j->fe->mask_enabled) {
			float *pm = xmalloc_try(nm * sizeof(float));
			if (pm) { surface_read_mask_region(&j->fe->mask, tr, pm); for (size_t i = 0; i < nm; i++) fmask[i] *= pm[i]; xfree(pm); }
		}
	}
	FilterPass fp = { in, out, rect_w(g), rect_h(g), g.x0, g.y0, tr.x0 - g.x0, tr.y0 - g.y0, rect_w(tr), rect_h(tr) };
	par_serial_nested_begin();
	if (j->is_gallery) fg_apply_stack(&j->gst, &fp, j->dom.x0, j->dom.y0, rect_w(j->dom), rect_h(j->dom));
	else filter_ex_apply(&j->params, &fp, rect_w(j->dom), rect_h(j->dom), j->dom.x0, j->dom.y0);
	par_serial_nested_end();
	combine_smart_tile(&fp, fmask, tr, fclamp(j->fe->opacity, 0.0f, 1.0f), j->fe->blend, wb);

	/* Encode tr into a standalone Tile matching src_sf->fmt (preserving pixels outside tr if partial tile) */
	Surface one;
	float def_rgba[4]; pf_to_rgba(j->src_sf->fmt, j->src_sf->def, def_rgba);
	surface_init(&one, j->src_sf->fmt, def_rgba);
	Tile *orig = surface_tile_get(j->src_sf, tx, ty);
	if (orig && (rect_w(tr) < TILE_SIZE || rect_h(tr) < TILE_SIZE)) {
		tile_retain(orig);
		surface_put_tile(&one, tx, ty, orig);
	}
	surface_write_rgba_region(&one, tr, wb);
	Tile *res_t = surface_tile_get(&one, tx, ty);
	if (res_t) { tile_retain(res_t); st_cache_put(j->stage_key, tx, ty, res_t); }
	surface_free(&one);
	j->out_tiles[idx] = res_t;
	if (heap) { xfree(fmask); xfree(wb); xfree(out); xfree(in); }
	else job_arena_reset(mark);
}

bool smart_apply_filter_tiled(const Document *d, const SmartData *sd, Surface *res,
                              const SmartFilterEntry *fe, uint64_t stage_key, const Rect *dirty_roi, bool *out_clipped) {
	if (!cphoto_env_on("CPHOTO_SMART_TILES")) return false;
	FilterKind k = (FilterKind)fe->kind;
	SmartTileJob job;
	memset(&job, 0, sizeof job);
	bool full = false;
	if (k == FILTER_GALLERY) {
		SmartGalleryBlob blob; memcpy(&blob, fe->params, sizeof blob);
		fg_smart_unpack(&blob, &job.gst);
		full = fg_stack_is_global(&job.gst);
		job.grow = fg_stack_reach(&job.gst);
		job.is_gallery = true;
	} else {
		memcpy(&job.params, fe->params, sizeof job.params);
		job.params.map_rgba = NULL; job.params.map_w = job.params.map_h = 0;
		job.params.base.kind = k;
		full = filter_ex_needs_full(k);
		job.grow = filter_ex_halo(&job.params);
	}
	if (full) {
		plat_rw_exclusive(&g_st_lock); g_st_fallbacks++; plat_rw_exclusive_done(&g_st_lock);
		PC_COUNT(C_SMART_TILE_FALLBACK, 1);
		return false;
	}
	Rect dom = doc_bounds(d), content = surface_content_bounds(res);
	if (rect_is_empty(content)) content = dom;
	int pad = imin(job.grow, 64);
	Rect ur = rect_make(content.x0 - pad, content.y0 - pad, content.x1 + pad, content.y1 + pad);
	Rect r = rect_isect(ur, dom);
	if (fe->has_region) r = rect_isect(r, fe->region);
	if (dirty_roi && !rect_is_empty(*dirty_roi)) r = rect_isect(r, *dirty_roi);
	if (r.x0 != ur.x0 || r.y0 != ur.y0 || r.x1 != ur.x1 || r.y1 != ur.y1) *out_clipped = true;
	if (rect_is_empty(r)) return true;
	Rect ug = rect_make(r.x0 - job.grow, r.y0 - job.grow, r.x1 + job.grow, r.y1 + job.grow);
	Rect g = rect_isect(ug, dom);
	if (g.x0 != ug.x0 || g.y0 != ug.y0 || g.x1 != ug.x1 || g.y1 != ug.y1) *out_clipped = true;

	PC_ZONE_BEGIN("smart.filter_tiled", CAT_CPU);
	int tx0 = tile_of(r.x0), ty0 = tile_of(r.y0), tx1 = tile_of(r.x1 - 1), ty1 = tile_of(r.y1 - 1);
	int tw = tx1 - tx0 + 1, th = ty1 - ty0 + 1, nt = tw * th;
	Tile **out_tiles = xcalloc((size_t)nt, sizeof(Tile *));
	job.d = d; job.sd = sd; job.src_sf = res; job.fe = fe;
	job.use_fm = (sd->has_filter_mask && sd->filter_mask_enabled) || (fe->has_mask && fe->mask_enabled);
	job.dom = dom; job.r = r; job.tx0 = tx0; job.ty0 = ty0; job.tw = tw;
	job.stage_key = stage_key; job.out_tiles = out_tiles;
	par_for(nt, smart_tile_worker, &job);
	bool ok = (job.failed == 0);
	if (ok) {
		for (int i = 0; i < nt; i++) {
			if (out_tiles[i]) surface_put_tile(res, tx0 + (i % tw), ty0 + (i / tw), out_tiles[i]);
		}
	} else {
		for (int i = 0; i < nt; i++) if (out_tiles[i]) tile_release(out_tiles[i]);
	}
	xfree(out_tiles);
	PC_ZONE_END();
	return ok;
}
