/* Smart Objects & non-destructive Smart Filters (EN4, CPHOTO_SMART_OBJECTS). */
#define PC_MEM_TAG MEM_DOC
#include "engine.h"
#include "filters.h"
#include "compose.h"
#include "plat.h"
#include "psd.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(sizeof(FilterExParams) <= SMART_PARAM_BYTES, "SMART_PARAM_BYTES must hold FilterExParams");
_Static_assert(sizeof(SmartGalleryBlob) <= SMART_PARAM_BYTES, "SMART_PARAM_BYTES must hold SmartGalleryBlob");

static void apply_one_smart_filter(const Document *d, const SmartData *sd, Surface *res, const SmartFilterEntry *fe, bool *out_clipped) {
	FilterKind k = (FilterKind)fe->kind;
	FilterExParams p;
	GalleryStack gst;
	bool full = false;
	int grow = 0;
	if (k == FILTER_GALLERY) {
		SmartGalleryBlob blob;
		memcpy(&blob, fe->params, sizeof blob);
		fg_smart_unpack(&blob, &gst);
		full = fg_stack_is_global(&gst);
		grow = fg_stack_reach(&gst);
	} else {
		memcpy(&p, fe->params, sizeof p);
		p.map_rgba = NULL; p.map_w = p.map_h = 0;
		p.base.kind = k;
		full = filter_ex_needs_full(k);
		grow = filter_ex_halo(&p);
	}
	Rect dom = doc_bounds(d);
	Rect content = surface_content_bounds(res);
	if (rect_is_empty(content)) content = dom;
	int pad = imin(grow, 64);
	Rect ur = full ? dom : rect_make(content.x0 - pad, content.y0 - pad, content.x1 + pad, content.y1 + pad);
	Rect r = full ? dom : rect_isect(ur, dom);
	if (full || r.x0 != ur.x0 || r.y0 != ur.y0 || r.x1 != ur.x1 || r.y1 != ur.y1) *out_clipped = true;
	if (rect_is_empty(r)) return;
	Rect ug = full ? dom : rect_make(r.x0 - grow, r.y0 - grow, r.x1 + grow, r.y1 + grow);
	Rect g = full ? dom : rect_isect(ug, dom);
	if (g.x0 != ug.x0 || g.y0 != ug.y0 || g.x1 != ug.x1 || g.y1 != ug.y1) *out_clipped = true;
	size_t n = (size_t)rect_w(g) * (size_t)rect_h(g), m = (size_t)rect_w(r) * (size_t)rect_h(r);
	bool use_fm = (sd->has_filter_mask && sd->filter_mask_enabled) || (fe->has_mask && fe->mask_enabled);
	int64_t ws_need = (int64_t)((n * 8 + m * (use_fm ? 5 : 4)) * sizeof(float));
	if (!spill_reserve_op(ws_need, NULL, 0)) return;
	float *in = xmalloc_try(n * 4 * sizeof(float)), *out = xmalloc_try(n * 4 * sizeof(float));
	float *wb = xmalloc_try(m * 4 * sizeof(float));
	float *fmask = use_fm ? xmalloc_try(m * sizeof(float)) : NULL;
	if (!in || !out || !wb || (use_fm && !fmask)) {
		xfree(fmask); xfree(wb); xfree(out); xfree(in);
		spill_release(ws_need);
		return;
	}
	surface_read_rgba_region(res, g, in);
	if (fmask) {
		if (sd->has_filter_mask && sd->filter_mask_enabled) surface_read_mask_region(&sd->filter_mask, r, fmask);
		else for (size_t i = 0; i < m; i++) fmask[i] = 1.0f;
		if (fe->has_mask && fe->mask_enabled) {
			float *pm = xmalloc_try(m * sizeof(float));
			if (pm) { surface_read_mask_region(&fe->mask, r, pm); for (size_t i = 0; i < m; i++) fmask[i] *= pm[i]; xfree(pm); }
		}
	}
	FilterPass fp = { in, out, rect_w(g), rect_h(g), g.x0, g.y0, r.x0 - g.x0, r.y0 - g.y0, rect_w(r), rect_h(r) };
	if (k == FILTER_GALLERY) fg_apply_stack(&gst, &fp, dom.x0, dom.y0, rect_w(dom), rect_h(dom));
	else filter_ex_apply(&p, &fp, rect_w(dom), rect_h(dom), dom.x0, dom.y0);
	size_t rw = (size_t)rect_w(r);
	float op = fclamp(fe->opacity, 0.0f, 1.0f);
	for (int y = 0; y < rect_h(r); y++) {
		for (int x = 0; x < rect_w(r); x++) {
			size_t si = ((size_t)(fp.ry + y) * (size_t)fp.w + (size_t)(fp.rx + x)) * 4;
			size_t di = ((size_t)y * rw + (size_t)x) * 4;
			float cov = op * (fmask ? fclamp(fmask[(size_t)y * rw + (size_t)x], 0.0f, 1.0f) : 1.0f);
			float src_px[4] = { out[si], out[si + 1], out[si + 2], out[si + 3] };
			if (fe->blend == BLEND_NORMAL) {
				for (int c = 0; c < 3; c++) wb[di + c] = in[si + c] + (src_px[c] - in[si + c]) * cov;
				wb[di + 3] = in[si + 3] + (src_px[3] - in[si + 3]) * cov;
			} else {
				float blended[4];
				composite(fe->blend, in + si, src_px, cov, blended);
				memcpy(wb + di, blended, 16);
			}
		}
	}
	surface_write_rgba_region(res, r, wb);
	xfree(fmask); xfree(wb); xfree(out); xfree(in);
	spill_release(ws_need);
}

static bool smart_quad_is_translation(const SmartData *sd, int *dx, int *dy) {
	double x0 = sd->quad[0][0], y0 = sd->quad[0][1];
	double w = (double)sd->src_w, h = (double)sd->src_h;
	if (fabs(sd->quad[1][0] - (x0 + w)) > 1e-3 || fabs(sd->quad[1][1] - y0) > 1e-3) return false;
	if (fabs(sd->quad[2][0] - (x0 + w)) > 1e-3 || fabs(sd->quad[2][1] - (y0 + h)) > 1e-3) return false;
	if (fabs(sd->quad[3][0] - x0) > 1e-3 || fabs(sd->quad[3][1] - (y0 + h)) > 1e-3) return false;
	if (fabs(x0 - floor(x0 + 0.5)) > 1e-3 || fabs(y0 - floor(y0 + 0.5)) > 1e-3) return false;
	*dx = (int)llround(x0); *dy = (int)llround(y0);
	return true;
}

static void smart_warp_source(const Document *d, const SmartData *sd, Surface *res) {
	int idx = 0, idy = 0;
	if (sd->src_w <= 0 || sd->src_h <= 0) {
		surface_init(res, doc_layer_format(d), NULL);
	} else if (smart_quad_is_translation(sd, &idx, &idy)) {
		surface_translated(res, &sd->source, idx, idy);
	} else {
		double sr[4] = { 0.0, 0.0, (double)sd->src_w, (double)sd->src_h };
		Homography h;
		if (homography_rect_to_quad(sr, sd->quad, &h))
			op_warp_surface(res, &sd->source, rect_make(0, 0, sd->src_w, sd->src_h), &h, INTERP_BICUBIC);
		else
			surface_init(res, doc_layer_format(d), NULL);
	}
}

/* Bounded LRU stage cache (placed surface + per-filter outputs, CoW tiles).
 * Matches PhotoCraft's smart_cmds/stack_cache so editing a later filter, toggling a filter,
 * or scrubbing live previews starts from the deepest unchanged stage instead of re-warping. */
#define SMART_STAGE_SLOTS 24
typedef struct {
	uint64_t key, lru;
	bool valid, clipped;
	Surface surface;
} SmartStageSlot;
static SmartStageSlot g_smart_cache[SMART_STAGE_SLOTS];
static uint64_t g_smart_lru = 1;
static PlatRw g_smart_cache_lock;

static uint64_t sm_fnv(uint64_t h, const void *p, size_t n) {
	const uint8_t *b = (const uint8_t *)p;
	for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 0x100000001b3ULL;
	return h;
}

static uint64_t smart_placed_key(const Document *d, const SmartData *sd) {
	PixelFormat fmt = doc_layer_format(d);
	uint64_t h = 0xcbf29ce484222325ULL;
	h = sm_fnv(h, &sd->source.ver, sizeof sd->source.ver);
	h = sm_fnv(h, &sd->src_w, sizeof sd->src_w);
	h = sm_fnv(h, &sd->src_h, sizeof sd->src_h);
	h = sm_fnv(h, sd->quad, sizeof sd->quad);
	h = sm_fnv(h, &fmt, sizeof fmt);
	return h ? h : 1ULL;
}

static uint64_t smart_filter_key(uint64_t prev, const Document *d, const SmartData *sd, const SmartFilterEntry *fe) {
	uint64_t h = prev;
	uint64_t fm_ver = (sd->has_filter_mask && sd->filter_mask_enabled) ? sd->filter_mask.ver : 0ULL;
	uint64_t em_ver = (fe->has_mask && fe->mask_enabled) ? fe->mask.ver : 0ULL;
	h = sm_fnv(h, &d->w, sizeof d->w);
	h = sm_fnv(h, &d->h, sizeof d->h);
	h = sm_fnv(h, &fe->kind, sizeof fe->kind);
	h = sm_fnv(h, &fe->opacity, sizeof fe->opacity);
	h = sm_fnv(h, &fe->blend, sizeof fe->blend);
	h = sm_fnv(h, fe->params, SMART_PARAM_BYTES);
	h = sm_fnv(h, &fe->has_region, sizeof fe->has_region);
	if (fe->has_region) h = sm_fnv(h, &fe->region, sizeof fe->region);
	h = sm_fnv(h, &fm_ver, sizeof fm_ver);
	h = sm_fnv(h, &em_ver, sizeof em_ver);
	return h ? h : 1ULL;
}

static bool smart_cache_get(uint64_t key, Surface *out, bool *out_clipped) {
	plat_rw_exclusive(&g_smart_cache_lock);
	for (int i = 0; i < SMART_STAGE_SLOTS; i++) {
		if (g_smart_cache[i].valid && g_smart_cache[i].key == key) {
			g_smart_cache[i].lru = ++g_smart_lru;
			surface_clone(out, &g_smart_cache[i].surface);
			if (out_clipped) *out_clipped = g_smart_cache[i].clipped;
			plat_rw_exclusive_done(&g_smart_cache_lock);
			return true;
		}
	}
	plat_rw_exclusive_done(&g_smart_cache_lock);
	return false;
}

static void smart_cache_put(uint64_t key, const Surface *sf, bool clipped) {
	plat_rw_exclusive(&g_smart_cache_lock);
	int pick = 0;
	for (int i = 0; i < SMART_STAGE_SLOTS; i++) {
		if (g_smart_cache[i].valid && g_smart_cache[i].key == key) { pick = i; break; }
		if (!g_smart_cache[i].valid) { pick = i; break; }
		if (g_smart_cache[i].lru < g_smart_cache[pick].lru) pick = i;
	}
	if (g_smart_cache[pick].valid) surface_free(&g_smart_cache[pick].surface);
	surface_clone(&g_smart_cache[pick].surface, sf);
	g_smart_cache[pick].key = key;
	g_smart_cache[pick].clipped = clipped;
	g_smart_cache[pick].lru = ++g_smart_lru;
	g_smart_cache[pick].valid = true;
	plat_rw_exclusive_done(&g_smart_cache_lock);
}

static void smart_eval_stages(const Document *d, const SmartData *sd, int limit, Surface *out, bool *out_clipped) {
	int act[SMART_MAX_FILTERS], na = 0;
	if (sd->filters_enabled && limit > 0) {
		int lim = limit < sd->n_filters ? limit : sd->n_filters;
		for (int i = 0; i < lim; i++)
			if (sd->filters[i].enabled && sd->filters[i].opacity > 0.0f) act[na++] = i;
	}
	uint64_t keys[SMART_MAX_FILTERS + 1];
	keys[0] = smart_placed_key(d, sd);
	for (int k = 0; k < na; k++) keys[k + 1] = smart_filter_key(keys[k], d, sd, &sd->filters[act[k]]);
	int start = -1;
	bool clipped = false;
	for (int k = na; k >= 0; k--) {
		if (smart_cache_get(keys[k], out, &clipped)) { start = k; break; }
	}
	if (start < 0) {
		smart_warp_source(d, sd, out);
		surface_prune(out);
		if (!interrupt_cancelled(ops_get_interrupt())) smart_cache_put(keys[0], out, false); /* a cancelled warp is incomplete */
		start = 0;
	}
	for (int k = start; k < na; k++) {
		if (interrupt_cancelled(ops_get_interrupt())) break;
		if (!smart_apply_filter_tiled(d, sd, out, &sd->filters[act[k]], keys[k + 1], NULL, &clipped))
			apply_one_smart_filter(d, sd, out, &sd->filters[act[k]], &clipped);
		if (interrupt_cancelled(ops_get_interrupt())) break;
		surface_prune(out);
		smart_cache_put(keys[k + 1], out, clipped);
	}
	if (out_clipped) *out_clipped = clipped;
}

void smart_rebuild_layer_force(const Document *d, Layer *l) {
	if (!d || !l || l->kind != LAYER_SMART || !l->smart) return;
	l->smart_dirty = false;
	const SmartData *sd = l->smart;
	Surface res;
	bool clipped = false;
	smart_eval_stages(d, sd, sd->n_filters, &res, &clipped);
	if (l->smart->filters_clipped != clipped)
		layer_smart_mut(l)->filters_clipped = clipped;
	surface_free(&l->pixels);
	l->pixels = res;
}

void smart_rebuild_layer(const Document *d, Layer *l) {
	if (!d || !l || l->kind != LAYER_SMART || !l->smart) return;
	if (!l->visible || l->opacity <= 0.0f) { l->smart_dirty = true; return; }
	smart_rebuild_layer_force(d, l);
}

static Rect tile_align_rect(Rect r, Rect dom) {
	if (rect_is_empty(r)) return r;
	return rect_isect(rect_make(tile_of(r.x0) * TILE_SIZE, tile_of(r.y0) * TILE_SIZE, (tile_of(r.x1 - 1) + 1) * TILE_SIZE, (tile_of(r.y1 - 1) + 1) * TILE_SIZE), dom);
}

/* GEGL-style ROI rebuild (source changed inside dirty_roi). Forward: the output that changes grows by
 * each halo; its tiles replace l->pixels'. Backward: stage k runs on every tile stage k+1 reads (need[k]
 * = need[k+1] + halo, tile-aligned) from the source, so whole tiles equal the full rebuild's (and the
 * stage cache stays valid). Global filters fall back to a full rebuild. */
bool smart_rebuild_layer_roi(const Document *d, Layer *l, Rect dirty_roi) {
	if (!d || !l || l->kind != LAYER_SMART || !l->smart) return false;
	if (rect_is_empty(dirty_roi)) return true;
	const SmartData *sd = l->smart;
	int act[SMART_MAX_FILTERS], na = 0, grow[SMART_MAX_FILTERS];
	if (sd->filters_enabled) {
		for (int i = 0; i < sd->n_filters; i++)
			if (sd->filters[i].enabled && sd->filters[i].opacity > 0.0f) act[na++] = i;
	}
	if (na == 0) { smart_rebuild_layer_force(d, l); return true; }
	for (int k = 0; k < na; k++) {
		const SmartFilterEntry *fe = &sd->filters[act[k]];
		if (fe->kind == FILTER_GALLERY) {
			SmartGalleryBlob blob; memcpy(&blob, fe->params, sizeof blob);
			GalleryStack gst; fg_smart_unpack(&blob, &gst);
			if (fg_stack_is_global(&gst)) { smart_rebuild_layer_force(d, l); return true; }
			grow[k] = fg_stack_reach(&gst);
		} else {
			FilterExParams p; memcpy(&p, fe->params, sizeof p); p.base.kind = (FilterKind)fe->kind;
			if (filter_ex_needs_full(p.base.kind)) { smart_rebuild_layer_force(d, l); return true; }
			grow[k] = filter_ex_halo(&p);
		}
	}
	Rect dom = doc_bounds(d), out = rect_isect(dirty_roi, dom);
	for (int k = 0; k < na; k++) out = rect_isect(rect_make(out.x0 - grow[k], out.y0 - grow[k], out.x1 + grow[k], out.y1 + grow[k]), dom);
	out = tile_align_rect(out, dom);
	if (rect_is_empty(out)) return true;
	Rect need[SMART_MAX_FILTERS]; need[na - 1] = out;
	for (int k = na - 2; k >= 0; k--) { Rect n = need[k + 1]; int g = grow[k + 1]; need[k] = tile_align_rect(rect_make(n.x0 - g, n.y0 - g, n.x1 + g, n.y1 + g), dom); }
	uint64_t keys[SMART_MAX_FILTERS + 1];
	keys[0] = smart_placed_key(d, sd);
	for (int k = 0; k < na; k++) keys[k + 1] = smart_filter_key(keys[k], d, sd, &sd->filters[act[k]]);
	Surface base;
	if (!smart_cache_get(keys[0], &base, NULL)) {
		smart_warp_source(d, sd, &base);
		surface_prune(&base);
		smart_cache_put(keys[0], &base, false);
	}
	bool clipped = false;
	for (int k = 0; k < na; k++) {
		if (!smart_apply_filter_tiled(d, sd, &base, &sd->filters[act[k]], keys[k + 1], &need[k], &clipped)) {
			surface_free(&base); smart_rebuild_layer_force(d, l); return true;
		}
	}
	for (int ty = tile_of(out.y0); ty <= tile_of(out.y1 - 1); ty++)
		for (int tx = tile_of(out.x0); tx <= tile_of(out.x1 - 1); tx++) {
			Tile *t = surface_tile_get(&base, tx, ty);
			if (t) { tile_retain(t); surface_put_tile(&l->pixels, tx, ty, t); }
			else surface_drop_tile(&l->pixels, tx, ty); /* the result there is now empty */
		}
	surface_free(&base);
	l->smart_dirty = false;
	return true;
}

bool smart_render_below_filter(const Document *d, const Layer *l, int f_idx, Surface *out) {
	if (!d || !l || l->kind != LAYER_SMART || !l->smart || !out) return false;
	smart_eval_stages(d, l->smart, f_idx > 0 ? f_idx : 0, out, NULL);
	return true;
}

void layer_smart_offset(Layer *l, int dx, int dy) {
	if (!l || l->kind != LAYER_SMART || !l->smart || (!dx && !dy)) return;
	SmartData *sd = layer_smart_mut(l);
	for (int i = 0; i < 4; i++) { sd->quad[i][0] += dx; sd->quad[i][1] += dy; }
	if (sd->has_filter_mask) {
		Surface m; surface_translated(&m, &sd->filter_mask, dx, dy);
		surface_free(&sd->filter_mask); sd->filter_mask = m;
	}
}

bool layer_smart_after_move(const Document *d, Layer *l) {
	if (!d || !l || l->kind != LAYER_SMART || !l->smart) return false;
	const SmartData *sd = l->smart;
	if (!sd->filters_enabled || sd->n_filters <= 0) return false;
	bool any = false, any_full = false;
	int max_reach = 0;
	for (int i = 0; i < sd->n_filters; i++) {
		const SmartFilterEntry *fe = &sd->filters[i];
		if (!fe->enabled || fe->opacity <= 0.0f) continue;
		any = true;
		FilterKind k = (FilterKind)fe->kind;
		int grow = 0;
		if (k == FILTER_GALLERY) {
			SmartGalleryBlob blob; GalleryStack gst;
			memcpy(&blob, fe->params, sizeof blob);
			fg_smart_unpack(&blob, &gst);
			if (fg_stack_is_global(&gst)) any_full = true;
			grow = fg_stack_reach(&gst);
		} else {
			if (filter_ex_needs_full(k)) any_full = true;
			FilterExParams p;
			memcpy(&p, fe->params, sizeof p);
			p.base.kind = k;
			grow = filter_ex_halo(&p);
		}
		max_reach = imax(max_reach, imin(grow, 64) + grow);
	}
	if (!any) return false;
	if (sd->filters_clipped || any_full) {
		smart_rebuild_layer(d, l);
		return true;
	}
	Rect dom = doc_bounds(d), content = surface_content_bounds(&l->pixels);
	if (!rect_is_empty(content)) {
		if (content.x0 - max_reach < dom.x0 || content.y0 - max_reach < dom.y0 ||
			content.x1 + max_reach > dom.x1 || content.y1 + max_reach > dom.y1)
			layer_smart_mut(l)->filters_clipped = true;
	}
	return false;
}

void layer_smart_warp(const Document *d, Layer *l, const Homography *h, InterpMode interp) {
	if (!d || !l || l->kind != LAYER_SMART || !l->smart) return;
	SmartData *sd = layer_smart_mut(l);
	for (int i = 0; i < 4; i++) {
		double nx = 0.0, ny = 0.0;
		homography_apply(h, sd->quad[i][0], sd->quad[i][1], &nx, &ny);
		sd->quad[i][0] = nx; sd->quad[i][1] = ny;
	}
	if (sd->has_filter_mask) engine_warp_mask_preserve(&sd->filter_mask, h, interp);
	smart_rebuild_layer(d, l);
}

bool layer_smart_transform_quad_ex(Session *s, Layer *l, const double src_rect[4], const double quad[4][2], InterpMode interp) {
	if (!s || !s->doc || !l || l->kind != LAYER_SMART || !l->smart) return false;
	Homography h;
	if (!homography_rect_to_quad(src_rect, quad, &h)) return false;
	layer_smart_warp(s->doc, l, &h, interp);
	return true;
}

bool layer_smart_transform_quad(Session *s, Layer *l, const double src_rect[4], const double quad[4][2]) {
	return layer_smart_transform_quad_ex(s, l, src_rect, quad, INTERP_BICUBIC);
}

static void refresh_and_inval(Session *s, Layer *l, Rect old_b, const char *hist) {
	session_refresh_layer_fx(s, l);
	Rect nb = layer_tile_bounds(l);
	session_invalidate(s, rect_isect(rect_union(old_b, nb), doc_bounds(s->doc)));
	if (hist) history_push(s, hist);
}

bool layer_convert_to_smart(Session *s, int idx) {
	if (!s || !s->doc) return false;
	Document *d = s->doc;
	if (idx < 0 || idx >= d->nlayers) return false;
	Layer *l = doc_layer_mut(d, idx);
	if (l->kind == LAYER_SMART || (l->kind != LAYER_RASTER && l->kind != LAYER_FILL && l->kind != LAYER_TEXT && l->kind != LAYER_SHAPE)) return false;
	if (!doc_layer_can(d, idx, LOCK_ACT_STYLE, false)) return false;
	engine_bake_offset(d, l);
	Rect old_b = layer_tile_bounds(l);
	if (!doc_layer_init_smart(d, l)) return false;
	s->mask_edit = false;
	refresh_and_inval(s, l, old_b, "Convert to Smart Object");
	return true;
}

bool layer_new_smart_via_copy(Session *s, int idx) {
	if (!s || !s->doc) return false;
	Document *d = s->doc;
	if (idx < 0 || idx >= d->nlayers) return false;
	Layer *src = doc_layer_mut(d, idx);
	if (src->kind != LAYER_SMART || !src->smart) return false;
	Layer copy; layer_clone(&copy, src);
	copy.id = next_id();
	snprintf(copy.name, sizeof copy.name, "%s copy", src->name);
	layer_smart_mut(&copy); /* unlink refs so copy owns an independent SmartData */
	int ins = idx + 1;
	while (copy.parent_id != 0) {
		int pg = doc_find_layer_by_id(d, copy.parent_id);
		if (pg < 0 || doc_layer_can(d, pg, LOCK_ACT_STYLE, false)) break;
		ins = pg + 1;
		copy.parent_id = d->layers[pg]->parent_id;
	}
	memset(&copy.locks, 0, sizeof copy.locks);
	d->active = doc_insert_layer(d, ins, &copy);
	session_invalidate_layer(s, d->layers[d->active]);
	history_push(s, "New Smart Object via Copy");
	return true;
}

bool layer_smart_reset_transform(Session *s, int idx) {
	if (!s || !s->doc) return false;
	Document *d = s->doc;
	if (idx < 0 || idx >= d->nlayers) return false;
	Layer *l = doc_layer_mut(d, idx);
	if (l->kind != LAYER_SMART || !l->smart || !doc_layer_can(d, idx, LOCK_ACT_MOVE, false)) return false;
	engine_bake_offset(d, l);
	Rect old_b = layer_tile_bounds(l);
	SmartData *sd = layer_smart_mut(l);
	double cx = 0.0, cy = 0.0;
	for (int i = 0; i < 4; i++) { cx += sd->quad[i][0]; cy += sd->quad[i][1]; }
	cx *= 0.25; cy *= 0.25;
	double x0 = floor(cx - sd->src_w * 0.5 + 0.5), y0 = floor(cy - sd->src_h * 0.5 + 0.5);
	double x1 = x0 + sd->src_w, y1 = y0 + sd->src_h;
	double nq[4][2] = { { x0, y0 }, { x1, y0 }, { x1, y1 }, { x0, y1 } };
	if (sd->has_filter_mask && sd->src_w > 0 && sd->src_h > 0) {
		double sr[4] = { 0.0, 0.0, (double)sd->src_w, (double)sd->src_h };
		Homography q2s, s2n;
		if (homography_quad_to_rect(sd->quad, sd->src_w, sd->src_h, &q2s) && homography_rect_to_quad(sr, nq, &s2n)) {
			Homography delta = homography_mul(&s2n, &q2s);
			engine_warp_mask_preserve(&sd->filter_mask, &delta, INTERP_BILINEAR);
		}
	}
	memcpy(sd->quad, nq, sizeof sd->quad);
	smart_rebuild_layer(d, l);
	refresh_and_inval(s, l, old_b, "Reset Smart Object Transform");
	return true;
}

bool layer_rasterize_smart(Session *s, int idx) {
	if (!s || !s->doc) return false;
	Document *d = s->doc;
	if (idx < 0 || idx >= d->nlayers) return false;
	Layer *l = doc_layer_mut(d, idx);
	if (l->kind != LAYER_SMART) return false;
	if (l->smart_dirty) smart_rebuild_layer_force(d, l);
	engine_bake_offset(d, l);
	Rect old_b = layer_tile_bounds(l);
	smart_release(l->smart);
	l->smart = NULL;
	l->kind = LAYER_RASTER;
	refresh_and_inval(s, l, old_b, "Rasterize Smart Object");
	return true;
}

bool session_can_auto_rasterize(const Session *s) {
	const Document *d = s ? s->doc : NULL;
	if (!d || d->active < 0 || d->active >= d->nlayers) return false;
	const Layer *l = d->layers[d->active];
	if (l->kind != LAYER_SMART || session_paints_mask(s, l) || l->locks.pixels) return false;
	if (!doc_layer_can((Document *)d, d->active, LOCK_ACT_STYLE, false)) return false;
	uint64_t pid = l->parent_id;
	for (int hop = 0; hop < 32 && pid != 0; hop++) { /* a group's pixel lock covers its layers */
		int p = doc_find_layer_by_id(d, pid);
		if (p < 0) break;
		if (d->layers[p]->locks.pixels) return false;
		pid = d->layers[p]->parent_id;
	}
	return true;
}

bool session_auto_rasterize(Session *s) {
	if (!session_can_auto_rasterize(s)) return false;
	int pos = s->hist_pos;
	bool was_modified = s->modified;
	if (!layer_rasterize_smart(s, s->doc->active)) return false;
	/* the rasterize is a step of its own; the caller settles it when the action ends, because an
	 * action that never happens (cancelled stroke, refused command) must take it back */
	s->auto_raster_pos = pos;
	s->auto_raster_was_modified = was_modified;
	return true;
}

bool smart_load_image(const wchar_t *path, const Document *ref_doc, SmartData **out_sd) {
	int w = 0, h = 0; uint8_t *rgba = NULL;
	char psd_err[256] = "";
	if (psd_is_path(path)) {
		PsdFile *p = psd_open(path, psd_err, sizeof psd_err);
		if (!p) return false;
		w = p->w; h = p->h;
		rgba = xmalloc((size_t)w * h * 4);
		bool ok = psd_read_merged(p, rgba, psd_err, sizeof psd_err);
		psd_close(p);
		if (!ok) { xfree(rgba); return false; }
	} else if (!plat_image_decode(path, &w, &h, &rgba) || !rgba) {
		return false;
	}
	SmartData *sd = xcalloc(1, sizeof *sd);
	sd->refs = 1; sd->src_w = w; sd->src_h = h;
	sd->filters_enabled = true; sd->filters_expanded = true; sd->filter_mask_enabled = true;
	PixelFormat fmt = ref_doc ? doc_layer_format(ref_doc) : pf_make(MODE_RGB, SAMPLE_U8, true);
	surface_init(&sd->source, fmt, NULL);
	float zero[1] = { 1.0f }; surface_init(&sd->filter_mask, pf_make(MODE_GRAYSCALE, SAMPLE_U8, false), zero);
	int band = h > 0 ? imin(256, h) : 0; float *fpx = band > 0 ? xmalloc((size_t)w * band * 4 * sizeof(float)) : NULL;
	for (int y = 0; y < h && fpx; y += 256) {
		int bh = imin(256, h - y); size_t n = (size_t)w * bh * 4, off = (size_t)y * w * 4;
		for (size_t i = 0; i < n; i++) fpx[i] = rgba[off + i] / 255.0f;
		surface_write_rgba_region(&sd->source, rect_make(0, y, w, y + bh), fpx);
	}
	xfree(fpx); xfree(rgba);
	FILE *f = _wfopen(path, L"rb");
	if (f) {
		_fseeki64(f, 0, SEEK_END); long long sz = _ftelli64(f); _fseeki64(f, 0, SEEK_SET);
		if (sz > 0 && sz <= SMART_RAW_MAX) {
			uint8_t *raw = xmalloc((size_t)sz);
			if (fread(raw, 1, (size_t)sz, f) == (size_t)sz) smart_set_raw(sd, raw, (size_t)sz);
			else xfree(raw);
		}
		fclose(f);
	}
	const wchar_t *dot = wcsrchr(path, L'.');
	if (dot) plat_utf16_to_utf8(dot + 1, sd->ext, sizeof sd->ext);
	sd->quad[0][0] = 0; sd->quad[0][1] = 0; sd->quad[1][0] = w; sd->quad[1][1] = 0;
	sd->quad[2][0] = w; sd->quad[2][1] = h; sd->quad[3][0] = 0; sd->quad[3][1] = h;
	*out_sd = sd;
	return true;
}

bool session_open_as_smart_object(Session *s, const wchar_t *path) {
	if (!s || !path || !path[0]) return false;
	SmartData *sd = NULL;
	if (!smart_load_contents(path, NULL, &sd)) return false;
	char name[96] = "Smart Object";
	const wchar_t *sl = wcsrchr(path, L'\\');
	plat_utf16_to_utf8(sl ? sl + 1 : path, name, sizeof name);
	float bg[4] = { 0, 0, 0, 0 };
	Document *d = doc_new(sd->src_w, sd->src_h, MODE_RGB, SAMPLE_U8, bg, name);
	doc_remove_layer(d, 0);
	Layer l; layer_init(&l, d, name);
	l.kind = LAYER_SMART; l.smart = sd;
	smart_rebuild_layer(d, &l);
	doc_insert_layer(d, 0, &l);
	d->active = 0;
	session_set_document(s, d, "Open as Smart Object");
	if (!sd->raw) snprintf(s->status, sizeof s->status, "Opened as Smart Object without original file (over 1 GB or unreadable)");
	return true;
}

/* layer_smart_replace_contents: engine_smart_contents.c (it keeps the transform) */

bool layer_smart_export_contents(Session *s, int idx, const wchar_t *path) {
	if (!s || !s->doc || !path) return false;
	Document *d = s->doc;
	if (idx < 0 || idx >= d->nlayers) return false;
	const Layer *l = d->layers[idx];
	if (l->kind != LAYER_SMART || !l->smart) return false;
	const SmartData *sd = l->smart;
	int w = sd->src_w, h = sd->src_h;
	if (w <= 0 || h <= 0) return false;
	float *fpx = xmalloc((size_t)w * h * 4 * sizeof(float));
	uint8_t *rgba = xmalloc((size_t)w * h * 4);
	surface_read_rgba_region(&sd->source, rect_make(0, 0, w, h), fpx);
	for (size_t i = 0; i < (size_t)w * h * 4; i++) {
		int v = (int)lroundf(fclamp(fpx[i], 0.0f, 1.0f) * 255.0f);
		rgba[i] = (uint8_t)iclamp(v, 0, 255);
	}
	const wchar_t *dot = wcsrchr(path, L'.');
	bool jpeg = dot && (_wcsicmp(dot, L".jpg") == 0 || _wcsicmp(dot, L".jpeg") == 0);
	bool ok = plat_image_encode(path, w, h, rgba, jpeg, 95);
	xfree(rgba); xfree(fpx);
	return ok;
}

bool layer_smart_add_filter(Session *s, int idx, int kind, const char *name, const void *params_ex, size_t params_sz) {
	if (!s || !s->doc || !params_ex || params_sz > SMART_PARAM_BYTES) return false;
	Document *d = s->doc;
	if (idx < 0 || idx >= d->nlayers) return false;
	Layer *l = doc_layer_mut(d, idx);
	if (l->kind != LAYER_SMART || !l->smart || l->smart->n_filters >= SMART_MAX_FILTERS) return false;
	engine_bake_offset(d, l);
	Rect old_b = layer_tile_bounds(l);
	SmartData *sd = layer_smart_mut(l);
	SmartFilterEntry *fe = &sd->filters[sd->n_filters++];
	memset(fe, 0, sizeof *fe);
	fe->kind = kind; fe->enabled = true; fe->opacity = 1.0f; fe->blend = BLEND_NORMAL;
	snprintf(fe->name, sizeof fe->name, "%s", name ? name : "Filter");
	memcpy(fe->params, params_ex, params_sz);
	sd->filters_enabled = true; sd->filters_expanded = true;
	smart_rebuild_layer(d, l);
	refresh_and_inval(s, l, old_b, fe->name);
	return true;
}

bool layer_smart_set_filter(Session *s, int idx, int f_idx, const void *params_ex, size_t params_sz) {
	if (!s || !s->doc || !params_ex || params_sz > SMART_PARAM_BYTES) return false;
	Document *d = s->doc;
	if (idx < 0 || idx >= d->nlayers) return false;
	Layer *l = doc_layer_mut(d, idx);
	if (l->kind != LAYER_SMART || !l->smart || f_idx < 0 || f_idx >= l->smart->n_filters) return false;
	engine_bake_offset(d, l);
	Rect old_b = layer_tile_bounds(l);
	SmartData *sd = layer_smart_mut(l);
	memcpy(sd->filters[f_idx].params, params_ex, params_sz);
	smart_rebuild_layer(d, l);
	refresh_and_inval(s, l, old_b, "Edit Smart Filter");
	return true;
}

bool layer_smart_set_filter_blend(Session *s, int idx, int f_idx, BlendMode blend, float opacity) {
	if (!s || !s->doc) return false;
	Document *d = s->doc;
	if (idx < 0 || idx >= d->nlayers) return false;
	Layer *l = doc_layer_mut(d, idx);
	if (l->kind != LAYER_SMART || !l->smart || f_idx < 0 || f_idx >= l->smart->n_filters) return false;
	Rect old_b = layer_tile_bounds(l);
	SmartData *sd = layer_smart_mut(l);
	sd->filters[f_idx].blend = blend;
	sd->filters[f_idx].opacity = fclamp(opacity, 0.0f, 1.0f);
	smart_rebuild_layer(d, l);
	refresh_and_inval(s, l, old_b, "Smart Filter Blending Options");
	return true;
}

bool layer_smart_toggle_filter(Session *s, int idx, int f_idx) {
	if (!s || !s->doc) return false;
	Document *d = s->doc;
	if (idx < 0 || idx >= d->nlayers) return false;
	Layer *l = doc_layer_mut(d, idx);
	if (l->kind != LAYER_SMART || !l->smart || f_idx < 0 || f_idx >= l->smart->n_filters) return false;
	Rect old_b = layer_tile_bounds(l);
	SmartData *sd = layer_smart_mut(l);
	sd->filters[f_idx].enabled = !sd->filters[f_idx].enabled;
	smart_rebuild_layer(d, l);
	refresh_and_inval(s, l, old_b, "Toggle Smart Filter");
	return true;
}

bool layer_smart_toggle_all_filters(Session *s, int idx) {
	if (!s || !s->doc) return false;
	Document *d = s->doc;
	if (idx < 0 || idx >= d->nlayers) return false;
	Layer *l = doc_layer_mut(d, idx);
	if (l->kind != LAYER_SMART || !l->smart) return false;
	Rect old_b = layer_tile_bounds(l);
	SmartData *sd = layer_smart_mut(l);
	sd->filters_enabled = !sd->filters_enabled;
	smart_rebuild_layer(d, l);
	refresh_and_inval(s, l, old_b, sd->filters_enabled ? "Enable Smart Filters" : "Disable Smart Filters");
	return true;
}

bool layer_smart_delete_filter(Session *s, int idx, int f_idx) {
	if (!s || !s->doc) return false;
	Document *d = s->doc;
	if (idx < 0 || idx >= d->nlayers) return false;
	Layer *l = doc_layer_mut(d, idx);
	if (l->kind != LAYER_SMART || !l->smart || f_idx < 0 || f_idx >= l->smart->n_filters) return false;
	Rect old_b = layer_tile_bounds(l);
	SmartData *sd = layer_smart_mut(l);
	if (sd->filters[f_idx].has_mask) surface_free(&sd->filters[f_idx].mask);
	for (int i = f_idx; i + 1 < sd->n_filters; i++) sd->filters[i] = sd->filters[i + 1];
	sd->n_filters--;
	smart_rebuild_layer(d, l);
	refresh_and_inval(s, l, old_b, "Delete Smart Filter");
	return true;
}

bool layer_smart_clear_filters(Session *s, int idx) {
	if (!s || !s->doc) return false;
	Document *d = s->doc;
	if (idx < 0 || idx >= d->nlayers) return false;
	Layer *l = doc_layer_mut(d, idx);
	if (l->kind != LAYER_SMART || !l->smart || l->smart->n_filters <= 0) return false;
	Rect old_b = layer_tile_bounds(l);
	SmartData *sd = layer_smart_mut(l);
	for (int i = 0; i < sd->n_filters; i++) if (sd->filters[i].has_mask) surface_free(&sd->filters[i].mask);
	sd->n_filters = 0;
	smart_rebuild_layer(d, l);
	refresh_and_inval(s, l, old_b, "Clear Smart Filters");
	return true;
}

bool layer_smart_set_filter_mask(Session *s, int idx, int f_idx, const Surface *mask) {
	if (!s || !s->doc) return false;
	Document *d = s->doc;
	if (idx < 0 || idx >= d->nlayers) return false;
	Layer *l = doc_layer_mut(d, idx);
	if (l->kind != LAYER_SMART || !l->smart || f_idx < 0 || f_idx >= l->smart->n_filters) return false;
	Rect old_b = layer_tile_bounds(l);
	SmartData *sd = layer_smart_mut(l);
	SmartFilterEntry *fe = &sd->filters[f_idx];
	if (fe->has_mask) surface_free(&fe->mask);
	if (mask) { surface_clone(&fe->mask, mask); fe->has_mask = true; fe->mask_enabled = true; }
	else { fe->has_mask = false; fe->mask_enabled = false; }
	smart_rebuild_layer(d, l);
	refresh_and_inval(s, l, old_b, mask ? "Set Smart Filter Mask" : "Clear Smart Filter Mask");
	return true;
}

bool layer_smart_delete_filter_mask(Session *s, int idx) {
	if (!s || !s->doc) return false;
	Document *d = s->doc;
	if (idx < 0 || idx >= d->nlayers) return false;
	Layer *l = doc_layer_mut(d, idx);
	if (l->kind != LAYER_SMART || !l->smart || !l->smart->has_filter_mask) return false;
	Rect old_b = layer_tile_bounds(l);
	SmartData *sd = layer_smart_mut(l);
	sd->has_filter_mask = false; sd->filter_mask_enabled = false;
	surface_clear(&sd->filter_mask);
	smart_rebuild_layer(d, l);
	refresh_and_inval(s, l, old_b, "Delete Filter Mask");
	return true;
}

bool layer_smart_toggle_filter_mask(Session *s, int idx) {
	if (!s || !s->doc) return false;
	Document *d = s->doc;
	if (idx < 0 || idx >= d->nlayers) return false;
	Layer *l = doc_layer_mut(d, idx);
	if (l->kind != LAYER_SMART || !l->smart || !l->smart->has_filter_mask) return false;
	Rect old_b = layer_tile_bounds(l);
	SmartData *sd = layer_smart_mut(l);
	sd->filter_mask_enabled = !sd->filter_mask_enabled;
	smart_rebuild_layer(d, l);
	refresh_and_inval(s, l, old_b, sd->filter_mask_enabled ? "Enable Filter Mask" : "Disable Filter Mask");
	return true;
}

bool layer_smart_preview_filter(Session *s, int idx, int *f_idx_io, int kind, const char *name, const void *params_ex, size_t params_sz) {
	if (!s || !s->doc || !f_idx_io || !params_ex || params_sz > SMART_PARAM_BYTES) return false;
	Document *d = s->doc;
	if (idx < 0 || idx >= d->nlayers) return false;
	Layer *l = doc_layer_mut(d, idx);
	if (l->kind != LAYER_SMART || !l->smart) return false;
	engine_bake_offset(d, l);
	Rect old_b = layer_tile_bounds(l);
	SmartData *sd = layer_smart_mut(l);
	int fi = *f_idx_io;
	if (fi < 0 || fi >= sd->n_filters) {
		if (sd->n_filters >= SMART_MAX_FILTERS) return false;
		fi = sd->n_filters++;
		SmartFilterEntry *fe = &sd->filters[fi];
		memset(fe, 0, sizeof *fe);
		fe->kind = kind; fe->enabled = true; fe->opacity = 1.0f; fe->blend = BLEND_NORMAL;
		snprintf(fe->name, sizeof fe->name, "%s", name ? name : "Filter");
		*f_idx_io = fi;
	}
	memcpy(sd->filters[fi].params, params_ex, params_sz);
	sd->filters_enabled = true;
	sd->filters_expanded = true;
	smart_rebuild_layer(d, l);
	refresh_and_inval(s, l, old_b, NULL);
	return true;
}

void layer_smart_preview_cancel(Session *s, int idx, int f_idx, bool is_new, const void *restore_params, size_t params_sz) {
	if (!s || !s->doc || idx < 0 || idx >= s->doc->nlayers) return;
	Layer *l = doc_layer_mut(s->doc, idx);
	if (l->kind != LAYER_SMART || !l->smart || f_idx < 0 || f_idx >= l->smart->n_filters) return;
	Rect old_b = layer_tile_bounds(l);
	SmartData *sd = layer_smart_mut(l);
	if (is_new) {
		for (int i = f_idx; i + 1 < sd->n_filters; i++) sd->filters[i] = sd->filters[i + 1];
		sd->n_filters--;
	} else if (restore_params && params_sz <= SMART_PARAM_BYTES) {
		memcpy(sd->filters[f_idx].params, restore_params, params_sz);
	}
	smart_rebuild_layer(s->doc, l);
	refresh_and_inval(s, l, old_b, NULL);
}
