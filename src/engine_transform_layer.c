/* Free Transform, one layer at a time (engine_transform.c runs them): pixels, mask, smart object,
 * text and shape through a homography. Nothing here touches the session, so a job can call it. */
#define PC_MEM_TAG MEM_DOC
#include "engine.h"
#include "raster_defer.h"
#include "ops_vector.h"
#include "ops_warp.h"
#include "doc_recipe.h"
#include <stdio.h>
#include <math.h>
#include <string.h>

void engine_transform_ensure_alpha(const Document *d, Layer *l) {
	if (!l->is_background) return;
	l->is_background = false;
	l->locks.position = false;
	l->locks.transparent = false;
	snprintf(l->name, sizeof l->name, "Layer 0");
	if (!l->pixels.fmt.alpha) {
		Surface conv;
		surface_convert_format(&conv, &l->pixels, pf_make(d->mode, d->depth, true));
		surface_free(&l->pixels);
		l->pixels = conv;
	}
}

void engine_transform_split_selected(const Surface *src, const Surface *sel, Surface *lifted, Surface *rest) {
	PixelFormat lfmt = pf_make(src->fmt.mode, src->fmt.sample, true);
	float zero[4] = { 0, 0, 0, 0 };
	surface_init(lifted, lfmt, zero);
	surface_init(rest, src->fmt, src->def);
	surface_assign(rest, src);
	Rect area = surface_content_bounds(sel);
	if (rect_is_empty(area)) return;
	for (int ty = tile_of(area.y0); ty <= tile_of(area.y1 - 1); ty++) {
		for (int tx = tile_of(area.x0); tx <= tile_of(area.x1 - 1); tx++) {
			Rect tr = rect_isect(tile_rect(tx, ty), area);
			if (rect_is_empty(tr)) continue;
			int np = rect_w(tr) * rect_h(tr);
			float *rgba = xmalloc((size_t)np * 4 * sizeof(float));
			float *lpx = xmalloc((size_t)np * 4 * sizeof(float));
			float *mask = xmalloc((size_t)np * sizeof(float));
			surface_read_rgba_region(src, tr, rgba);
			surface_read_mask_region(sel, tr, mask);
			for (int i = 0; i < np; i++) {
				float k = fclamp(mask[i], 0.0f, 1.0f);
				lpx[i * 4 + 0] = rgba[i * 4 + 0];
				lpx[i * 4 + 1] = rgba[i * 4 + 1];
				lpx[i * 4 + 2] = rgba[i * 4 + 2];
				lpx[i * 4 + 3] = rgba[i * 4 + 3] * k;
				rgba[i * 4 + 3] *= (1.0f - k);
			}
			surface_write_rgba_region(lifted, tr, lpx);
			surface_write_rgba_region(rest, tr, rgba);
			xfree(mask);
			xfree(lpx);
			xfree(rgba);
		}
	}
	surface_prune(lifted);
	surface_prune(rest);
}

static void composite_over_surface(Surface *dst, const Surface *src) {
	Rect b = surface_tile_bounds(src);
	if (rect_is_empty(b)) return;
	for (int ty = tile_of(b.y0); ty <= tile_of(b.y1 - 1); ty++) {
		for (int tx = tile_of(b.x0); tx <= tile_of(b.x1 - 1); tx++) {
			Rect tr = rect_isect(tile_rect(tx, ty), b);
			if (rect_is_empty(tr) || !surface_has_tiles_in(src, tr)) continue;
			int np = rect_w(tr) * rect_h(tr);
			float *spx = xmalloc((size_t)np * 4 * sizeof(float));
			float *dpx = xmalloc((size_t)np * 4 * sizeof(float));
			surface_read_rgba_region(src, tr, spx);
			surface_read_rgba_region(dst, tr, dpx);
			for (int i = 0; i < np; i++) {
				float out[4];
				composite(BLEND_NORMAL, dpx + i * 4, spx + i * 4, 1.0f, out);
				memcpy(dpx + i * 4, out, 4 * sizeof(float));
			}
			surface_write_rgba_region(dst, tr, dpx);
			xfree(dpx);
			xfree(spx);
		}
	}
	surface_prune(dst);
}

typedef struct { Surface sel; Homography h; InterpMode interp; } SelWarp;
enum { SEL_NOW = 512 * 512 };
static void sel_warp_free(void *vp) { surface_free(&((SelWarp *)vp)->sel); }

/* Lifts the selected pixels of s, moves them by h and puts them back over the rest. */
static void sel_warp_run(Surface *s, void *vp) {
	SelWarp *o = vp;
	Surface lifted, rest, moved;
	engine_transform_split_selected(s, &o->sel, &lifted, &rest);
	op_warp_surface(&moved, &lifted, surface_content_bounds(&lifted), &o->h, o->interp);
	composite_over_surface(&rest, &moved);
	surface_free(&lifted);
	surface_free(&moved);
	surface_free(s);
	*s = rest;
}

static void sel_warp(const Document *d, Surface *s, const Homography *h, InterpMode interp) {
	SelWarp o = { .h = *h, .interp = interp };
	Rect b = rect_isect(surface_bounds_outer(&d->selection), surface_bounds_outer(s)), to;
	double c[4][2] = { { b.x0, b.y0 }, { b.x1, b.y0 }, { b.x1, b.y1 }, { b.x0, b.y1 } };
	bool front = true;
	if (rect_is_empty(b)) return;
	for (int i = 0; i < 4; i++) {
		front = front && homography_w(h, c[i][0], c[i][1]) * homography_w(h, b.x0, b.y0) > 0.0;
		homography_apply(h, c[i][0], c[i][1], &c[i][0], &c[i][1]);
	}
	surface_clone(&o.sel, &d->selection);
	if (rect_area(b) <= SEL_NOW || !front || !ops_corner_bounds(c, &to) || rect_area(to) > 8 * rect_area(b) + SEL_NOW) { sel_warp_run(s, &o); sel_warp_free(&o); return; }
	surface_defer_whole(s, rect_union(b, rect_make(to.x0 - 4, to.y0 - 4, to.x1 + 4, to.y1 + 4)),
		&(WholeOp){ .fn = sel_warp_run, .params = &o, .psize = sizeof o, .free_params = sel_warp_free, .all_tiles = true });
}

/* What warping the pixels of sb by h is, for the card. False: the picture crosses the horizon. */
static bool warp_node(const Homography *h, Rect sb, InterpMode interp, RecipeNode *n) {
	Homography inv;
	double c[4][2] = { { sb.x0, sb.y0 }, { sb.x1, sb.y0 }, { sb.x1, sb.y1 }, { sb.x0, sb.y1 } }, w[4];
	if (rect_is_empty(sb) || !homography_inverse(h, &inv)) return false;
	for (int i = 0; i < 4; i++) {
		w[i] = homography_w(h, c[i][0], c[i][1]);
		if (w[i] * w[0] <= 0.0) return false;
		homography_apply(h, c[i][0], c[i][1], &c[i][0], &c[i][1]);
	}
	*n = (RecipeNode){ .kind = RECIPE_TRANSFORM, .interp = (int)interp, .src_bb = sb };
	n->front = homography_w(&inv, c[0][0], c[0][1]) < 0.0 ? -1.0f : 1.0f;
	memcpy(n->inv, inv.m, sizeof n->inv);
	return ops_corner_bounds(c, &n->area);
}

/* One layer through h: its pixels (only the selected ones when sel), mask, smart object, text or
 * shape; the caller rebuilds the effects. A text layer's glyphs come in as text (see
 * engine_transform_text_prepare). Returns the area it covered before and after. */
Rect engine_transform_warp_layer(const Document *d, Layer *l, const Homography *h, InterpMode interp, bool sel, TextBitmap *text) {
	Rect old_b = layer_tile_bounds(l);
	engine_transform_ensure_alpha(d, l);
	engine_bake_offset(d, l);
	if (l->kind == LAYER_RASTER) {
		if (sel) {
			sel_warp(d, &l->pixels, h, interp);
		} else {
			Rect sb = surface_bounds_outer(&l->pixels);
			Surface moved;
			RecipeNode node;
			LayerRecipe *draft = layer_recipe_draft(l);
			op_warp_surface_deferred(&moved, &l->pixels, h, interp);
			surface_free(&l->pixels);
			l->pixels = moved;
			layer_recipe_note(l, draft, draft && warp_node(h, sb, interp, &node) ? &node : NULL);
		}
	} else if (l->kind == LAYER_SMART) {
		layer_smart_warp(d, l, h, interp);
	} else if (l->kind == LAYER_TEXT && l->text && text) {
		layer_text_write(l, text);
	} else if (l->kind == LAYER_SHAPE && l->shape) {
		shape_transform(layer_shape_mut(l), h, true);
		layer_shape_rebuild(d, l);
	} else if (l->kind == LAYER_FILL) {
		layer_fill_transform(l, h);
	}
	if (l->has_mask) op_warp_mask_deferred(&l->mask, h, interp);
	return rect_union(old_b, layer_tile_bounds(l));
}

/* Transforms a text layer's data and draws its glyphs. UI thread only: Direct2D's factory here is
 * single threaded. The pixels are written by engine_transform_warp_layer, on any thread. */
void engine_transform_text_prepare(Session *s, Layer *l, const Homography *h, TextBitmap *out) {
	memset(out, 0, sizeof *out);
	if (l->kind != LAYER_TEXT || !l->text) return;
	engine_bake_offset(s->doc, l);
	text_apply_homography(layer_text_mut(l), h);
	layer_text_draw(s, l->text, out);
}

/* Working memory of one layer's warp: the float copies of what it reads and writes when the GPU
 * takes it. The batches of a background commit are cut by it. */
uint64_t engine_transform_warp_cost(const Layer *l, const Homography *h) {
	Rect b = surface_bounds_outer(&l->pixels);
	if (l->has_mask) b = rect_union(b, surface_bounds_outer(&l->mask));
	if (rect_is_empty(b)) return 0;
	double c[4][2] = { { b.x0, b.y0 }, { b.x1, b.y0 }, { b.x1, b.y1 }, { b.x0, b.y1 } };
	double x0 = 1e30, y0 = 1e30, x1 = -1e30, y1 = -1e30;
	for (int i = 0; i < 4; i++) {
		double x, y;
		homography_apply(h, c[i][0], c[i][1], &x, &y);
		x0 = fmin(x0, x); y0 = fmin(y0, y); x1 = fmax(x1, x); y1 = fmax(y1, y);
	}
	const double most = 32.0 * 1048576.0; /* the GPU warp refuses more, the CPU one works by tile */
	double src = fmin((double)rect_w(b) * rect_h(b), most), dst = (x1 - x0) * (y1 - y0);
	if (!(dst < most)) dst = most;
	return (uint64_t)((src + dst) * 4.0 * sizeof(float));
}

typedef struct { const Surface **v; } WarmJob;
static void warm_one(void *p, int i) { surface_content_bounds(((WarmJob *)p)->v[i]); }

/* A command on the whole canvas asks for every layer's bounds, one by one: read them on every core first. */
void engine_warm_bounds(const Document *d) {
	WarmJob j = { xmalloc(sizeof *j.v * (size_t)imax(1, d->nlayers * 2)) };
	int n = 0;
	Rect b;
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		if (layer_is_pending(l)) continue;
		if (l->pixels.count && !surface_bounds_known(&l->pixels, &b) && !surface_waits(&l->pixels)) j.v[n++] = &l->pixels;
		if (l->has_mask && l->mask.count && !surface_bounds_known(&l->mask, &b) && !surface_waits(&l->mask)) j.v[n++] = &l->mask;
	}
	par_for(n, warm_one, &j);
	xfree(j.v);
}
