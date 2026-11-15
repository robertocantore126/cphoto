/* Free Transform & Edit > Transform engine operations (TO2). */
#define PC_MEM_TAG MEM_DOC
#include "engine.h"
#include <stdio.h>

static void ensure_alpha_layer(Document *d, Layer *l) {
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

Rect engine_transform_bounds(const Document *d, const Layer *l) {
	if (!d || !l) return rect_make(0, 0, 0, 0);
	bool is_smart = l->kind == LAYER_SMART && cphoto_env_on("CPHOTO_SMART_OBJECTS");
	Rect b = (l->kind == LAYER_RASTER || is_smart) ? surface_content_bounds(&l->pixels)
	         : l->has_mask                         ? surface_content_bounds(&l->mask)
	                                               : rect_make(0, 0, 0, 0);
	if (rect_is_empty(b) && l->has_mask) b = surface_content_bounds(&l->mask);
	if (rect_is_empty(b)) return rect_make(0, 0, 0, 0);
	b = rect_make(b.x0 + l->ox, b.y0 + l->oy, b.x1 + l->ox, b.y1 + l->oy);
	if (d->has_selection && !is_smart) b = rect_isect(b, sel_bounds(d));
	return b;
}

bool engine_transform_can_start(const Session *s, char *err, size_t err_cap) {
	if (!s || !s->doc) {
		if (err && err_cap) snprintf(err, err_cap, "No document open");
		return false;
	}
	const Document *d = s->doc;
	const Layer *l = (d->active >= 0 && d->active < d->nlayers) ? &d->layers[d->active] : NULL;
	if (!l) {
		if (err && err_cap) snprintf(err, err_cap, "No active layer");
		return false;
	}
	if (l->locks.all || (!l->is_background && l->locks.position)) {
		if (err && err_cap) snprintf(err, err_cap, "Layer is locked");
		return false;
	}
	if (l->kind == LAYER_ADJUSTMENT && !l->has_mask) {
		if (err && err_cap) snprintf(err, err_cap, "Adjustment layers have nothing to transform");
		return false;
	}
	Rect b = engine_transform_bounds(d, l);
	if (rect_is_empty(b)) {
		if (err && err_cap) snprintf(err, err_cap, "Could not transform: the layer or selection is empty");
		return false;
	}
	return true;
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

/* One layer through h: its pixels (only the selected ones when sel), mask, smart object, effects.
 * Returns the area it covered before and after. */
static Rect warp_layer(Session *s, Layer *l, const Homography *h, const double src_rect[4], const double quad[4][2],
	InterpMode interp, bool sel) {
	Document *d = s->doc;
	Rect old_b = layer_tile_bounds(l);
	ensure_alpha_layer(d, l);
	engine_bake_offset(l);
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
			op_warp_surface(&moved, &l->pixels, sb, h, interp);
			surface_free(&l->pixels);
			l->pixels = moved;
		}
	} else if (l->kind == LAYER_SMART && cphoto_env_on("CPHOTO_SMART_OBJECTS")) {
		layer_smart_transform_quad(s, l, src_rect, quad);
	}
	if (l->has_mask) warp_gray_preserve(&l->mask, h, interp);
	session_refresh_layer_fx(s, l);
	return rect_union(old_b, layer_tile_bounds(l));
}

/* Several layers through one quad (Move > transform controls on several selected): one history
 * step. The selection lifts pixels only when one layer is transformed, as Free Transform opened. */
bool engine_transform_apply_quad_layers(Session *s, const int *idx, int n, const double src_rect[4], const double quad[4][2],
	InterpMode interp, const char *label) {
	if (!cphoto_env_on("CPHOTO_TRANSFORM") || !s || !s->doc || n <= 0) return false;
	Document *d = s->doc;
	for (int i = 0; i < n; i++) {
		const Layer *l = &d->layers[idx[i]];
		if (l->locks.all || (!l->is_background && l->locks.position)) {
			snprintf(s->status, sizeof s->status, "Layer is locked");
			return false;
		}
	}
	Homography h;
	if (!homography_rect_to_quad(src_rect, quad, &h)) return false;
	if (homography_is_identity(&h)) return true;
	Rect touched = rect_make(0, 0, 0, 0);
	for (int i = 0; i < n; i++)
		touched = rect_union(touched, warp_layer(s, &d->layers[idx[i]], &h, src_rect, quad, interp, n == 1 && d->has_selection));
	session_invalidate(s, rect_isect(touched, doc_bounds(d)));
	history_push(s, label ? label : "Free Transform");
	return true;
}

bool engine_transform_apply_quad(Session *s, const double src_rect[4], const double quad[4][2], InterpMode interp, const char *label) {
	if (!cphoto_env_on("CPHOTO_TRANSFORM")) return false;
	char err[128];
	if (!engine_transform_can_start(s, err, sizeof err)) {
		if (s) snprintf(s->status, sizeof s->status, "%s", err);
		return false;
	}
	int one = s->doc->active;
	return engine_transform_apply_quad_layers(s, &one, 1, src_rect, quad, interp, label);
}

bool engine_transform_flip_rotate_layer(Session *s, bool flip_h, bool flip_v, double rot_deg_cw, const char *label) {
	if (!cphoto_env_on("CPHOTO_TRANSFORM")) return false;
	char err[128];
	if (!engine_transform_can_start(s, err, sizeof err)) {
		if (s) snprintf(s->status, sizeof s->status, "%s", err);
		return false;
	}
	Document *d = s->doc;
	Layer *l = doc_active(d);
	Rect b = engine_transform_bounds(d, l);
	double sr[4] = { (double)b.x0, (double)b.y0, (double)b.x1, (double)b.y1 };
	double cx = (sr[0] + sr[2]) * 0.5, cy = (sr[1] + sr[3]) * 0.5;
	double corners[4][2] = { {sr[0], sr[1]}, {sr[2], sr[1]}, {sr[2], sr[3]}, {sr[0], sr[3]} };
	double rad = rot_deg_cw * (3.14159265358979323846 / 180.0);
	double sn = sin(rad), cs = cos(rad);
	double quad[4][2];
	for (int i = 0; i < 4; i++) {
		double dx = corners[i][0] - cx, dy = corners[i][1] - cy;
		if (flip_h) dx = -dx;
		if (flip_v) dy = -dy;
		quad[i][0] = cx + cs * dx - sn * dy;
		quad[i][1] = cy + sn * dx + cs * dy;
	}
	return engine_transform_apply_quad(s, sr, quad, INTERP_BICUBIC, label);
}
