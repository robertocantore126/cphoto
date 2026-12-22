/* Free Transform, one layer at a time (engine_transform.c runs them): pixels, mask, smart object,
 * text and shape through a homography. Nothing here touches the session, so a job can call it. */
#define PC_MEM_TAG MEM_DOC
#include "engine.h"
#include "ops_vector.h"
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

static void warp_gray_preserve(Surface *sf, const Homography *h, InterpMode interp) {
	Rect sb = surface_content_bounds(sf);
	if (rect_is_empty(sb)) return;
	PixelFormat ga = pf_make(MODE_GRAYSCALE, sf->fmt.sample, true);
	float zero[4] = { 0, 0, 0, 0 };
	Surface tmp, warped, out;
	surface_init(&tmp, ga, zero);
	for (int ty = tile_of(sb.y0); ty <= tile_of(sb.y1 - 1); ty++) {
		for (int tx = tile_of(sb.x0); tx <= tile_of(sb.x1 - 1); tx++) {
			Rect tr = rect_isect(tile_rect(tx, ty), sb);
			if (rect_is_empty(tr)) continue;
			int np = rect_w(tr) * rect_h(tr);
			float *m = xmalloc((size_t)np * sizeof(float));
			float *px = xmalloc((size_t)np * 2 * sizeof(float));
			surface_read_mask_region(sf, tr, m);
			for (int i = 0; i < np; i++) { px[i * 2 + 0] = m[i]; px[i * 2 + 1] = 1.0f; }
			surface_write_region(&tmp, tr, px);
			xfree(px);
			xfree(m);
		}
	}
	op_warp_surface(&warped, &tmp, sb, h, interp);
	surface_free(&tmp);
	surface_init(&out, sf->fmt, sf->def);
	Rect wb = surface_tile_bounds(&warped);
	if (!rect_is_empty(wb)) {
		for (int ty = tile_of(wb.y0); ty <= tile_of(wb.y1 - 1); ty++) {
			for (int tx = tile_of(wb.x0); tx <= tile_of(wb.x1 - 1); tx++) {
				Rect tr = rect_isect(tile_rect(tx, ty), wb);
				if (rect_is_empty(tr) || !surface_has_tiles_in(&warped, tr)) continue;
				int np = rect_w(tr) * rect_h(tr);
				float *px = xmalloc((size_t)np * 2 * sizeof(float));
				float *m = xmalloc((size_t)np * sizeof(float));
				surface_read_region(&warped, tr, px);
				for (int i = 0; i < np; i++) m[i] = px[i * 2] * px[i * 2 + 1] + sf->def[0] * (1.0f - px[i * 2 + 1]);
				surface_write_mask_region(&out, tr, m);
				xfree(m);
				xfree(px);
			}
		}
	}
	surface_free(&warped);
	surface_prune(&out);
	surface_free(sf);
	*sf = out;
}

void engine_warp_mask_preserve(Surface *sf, const Homography *h, InterpMode interp) {
	warp_gray_preserve(sf, h, interp);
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
			Surface lifted, rest, moved;
			engine_transform_split_selected(&l->pixels, &d->selection, &lifted, &rest);
			Rect lsb = surface_content_bounds(&lifted);
			op_warp_surface(&moved, &lifted, lsb, h, interp);
			composite_over_surface(&rest, &moved);
			surface_free(&lifted);
			surface_free(&moved);
			surface_free(&l->pixels);
			l->pixels = rest;
		} else {
			Rect sb = surface_content_bounds(&l->pixels);
			Surface moved;
			op_warp_surface_deferred(&moved, &l->pixels, sb, h, interp);
			surface_free(&l->pixels);
			l->pixels = moved;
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
	if (l->has_mask) warp_gray_preserve(&l->mask, h, interp);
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
	Rect b = surface_content_bounds(&l->pixels);
	if (l->has_mask) b = rect_union(b, surface_content_bounds(&l->mask));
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
