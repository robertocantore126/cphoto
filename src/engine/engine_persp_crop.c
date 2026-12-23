/* Perspective Crop command (port of photocraft-engine perspective_crop_cmds.rs). */
#define PC_MEM_TAG MEM_DOC
#include "engine.h"
#include "ops_vector.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define PCROP_MAX_SIDE 300000
#define PCROP_MAX_COORD 1e7
#define PCROP_MAX_RES 29999.999

static const char ERR_UNSUPPORTED[] =
	"Could not use the perspective crop tool because the image contains unsupported layers types.";

const char *engine_persp_crop_refusal(const Document *d) {
	if (!d) return NULL;
	for (int i = 0; i < d->nlayers; i++) {
		LayerKind k = d->layers[i]->kind;
		if (k == LAYER_TEXT || k == LAYER_SMART) return ERR_UNSUPPORTED;
	}
	return NULL;
}

static bool is_rectangle_quad(const double q[4][2]) {
	const double *tl = q[0], *tr = q[1], *br = q[2], *bl = q[3];
	double ux = tr[0] - tl[0], uy = tr[1] - tl[1];
	double vx = bl[0] - tl[0], vy = bl[1] - tl[1];
	double lu = fmax(hypot(ux, uy), 1e-9), lv = fmax(hypot(vx, vy), 1e-9);
	double max_c = 1.0;
	for (int i = 0; i < 4; i++)
		for (int a = 0; a < 2; a++)
			if (fabs(q[i][a]) > max_c) max_c = fabs(q[i][a]);
	double ulp = max_c * 2.2204460492503131e-16;
	double closure = hypot(tl[0] + br[0] - tr[0] - bl[0], tl[1] + br[1] - tr[1] - bl[1]);
	bool parallelogram = closure <= 1e-9 * fmin(lu, lv) + 16.0 * ulp;
	double tol = 1e-9 + 4.0 * ulp * (1.0 / lu + 1.0 / lv);
	return parallelogram && fabs((ux * vx + uy * vy) / (lu * lv)) < tol;
}

static double quad_stroke_scale(const double q[4][2], double w, double h) {
	double lu = hypot(q[1][0] - q[0][0], q[1][1] - q[0][1]);
	double lv = hypot(q[3][0] - q[0][0], q[3][1] - q[0][1]);
	return (lu > 0.0 && lv > 0.0) ? (w / lu + h / lv) * 0.5 : 1.0;
}

static void nearest_affine(const double q[4][2], double w, double h, double m[6]) {
	double ux = (q[1][0] - q[0][0] + q[2][0] - q[3][0]) * 0.5;
	double uy = (q[1][1] - q[0][1] + q[2][1] - q[3][1]) * 0.5;
	double vx = (q[3][0] - q[0][0] + q[2][0] - q[1][0]) * 0.5;
	double vy = (q[3][1] - q[0][1] + q[2][1] - q[1][1]) * 0.5;
	double det = ux * vy - vx * uy;
	if (!isfinite(det) || fabs(det) < 1e-12) {
		m[0] = 1; m[1] = 0; m[2] = 0; m[3] = 1; m[4] = 0; m[5] = 0;
		return;
	}
	double m00 = w * vy / det, m01 = -w * vx / det;
	double m10 = -h * uy / det, m11 = h * ux / det;
	double cx = (q[0][0] + q[1][0] + q[2][0] + q[3][0]) * 0.25;
	double cy = (q[0][1] + q[1][1] + q[2][1] + q[3][1]) * 0.25;
	m[0] = m00; m[1] = m10; m[2] = m01; m[3] = m11;
	m[4] = w * 0.5 - (m00 * cx + m01 * cy);
	m[5] = h * 0.5 - (m10 * cx + m11 * cy);
}

static void transform_paths_affine(Document *d, const double m[6]) {
	for (int p = 0; p < d->npaths; p++) {
		PathData *pd = doc_path_mut(d, p);
		if (!pd) continue;
		for (int s = 0; s < pd->nsub; s++) {
			for (int i = 0; i < pd->subs[s].n; i++) {
				PathAnchor *a = &pd->subs[s].pts[i];
				float ax = a->ax, ay = a->ay, ix = a->ix, iy = a->iy, ox = a->ox, oy = a->oy;
				a->ax = (float)(m[0] * ax + m[2] * ay + m[4]);
				a->ay = (float)(m[1] * ax + m[3] * ay + m[5]);
				a->ix = (float)(m[0] * ix + m[2] * iy + m[4]);
				a->iy = (float)(m[1] * ix + m[3] * iy + m[5]);
				a->ox = (float)(m[0] * ox + m[2] * oy + m[4]);
				a->oy = (float)(m[1] * ox + m[3] * oy + m[5]);
			}
		}
	}
}

static void warp_gray_clipped(const Surface *s, const Homography *h, InterpMode interp, Rect clip, Surface *out) {
	float def = s->def[0];
	surface_init(out, s->fmt, s->def);
	Rect src = surface_content_bounds(s);
	if (rect_is_empty(src)) return;
	Surface tmp, warped;
	float tmp_def[2] = { 0.0f, 0.0f };
	surface_init(&tmp, pf_make(s->fmt.mode, s->fmt.sample, true), tmp_def);
	float *gbuf = xmalloc((size_t)TILE_SIZE * TILE_SIZE * sizeof(float));
	float *lbuf = xmalloc((size_t)TILE_SIZE * TILE_SIZE * 2u * sizeof(float));
	for (int ty = tile_of(src.y0); ty <= tile_of(src.y1 - 1); ty++) {
		for (int tx = tile_of(src.x0); tx <= tile_of(src.x1 - 1); tx++) {
			Rect tr = rect_isect(tile_rect(tx, ty), src);
			if (rect_is_empty(tr)) continue;
			int np = rect_w(tr) * rect_h(tr);
			surface_read_region(s, tr, gbuf);
			for (int i = 0; i < np; i++) { lbuf[i * 2] = gbuf[i]; lbuf[i * 2 + 1] = 1.0f; }
			surface_write_region(&tmp, tr, lbuf);
		}
	}
	op_warp_surface_clipped_for_crop(&warped, &tmp, src, h, interp, clip);
	surface_free(&tmp);
	Rect b = rect_isect(surface_content_bounds(&warped), clip);
	for (int ty = tile_of(b.y0); ty <= tile_of(b.y1 - 1); ty++) {
		for (int tx = tile_of(b.x0); tx <= tile_of(b.x1 - 1); tx++) {
			Rect tr = rect_isect(tile_rect(tx, ty), b);
			if (rect_is_empty(tr)) continue;
			int np = rect_w(tr) * rect_h(tr);
			surface_read_region(&warped, tr, lbuf);
			for (int i = 0; i < np; i++)
				gbuf[i] = lbuf[i * 2] * lbuf[i * 2 + 1] + def * (1.0f - lbuf[i * 2 + 1]);
			surface_write_region(out, tr, gbuf);
		}
	}
	xfree(lbuf); xfree(gbuf);
	surface_free(&warped);
	surface_prune(out);
}

static void rasterize_fill_layer(const Document *d, Layer *l) {
	Surface sf;
	float zero[MAX_CHANNELS] = { 0 };
	surface_init(&sf, doc_layer_format(d), zero);
	Rect dom = doc_bounds(d);
	float *buf = xmalloc((size_t)TILE_SIZE * TILE_SIZE * 4u * sizeof(float));
	for (int ty = tile_of(dom.y0); ty <= tile_of(dom.y1 - 1); ty++) {
		for (int tx = tile_of(dom.x0); tx <= tile_of(dom.x1 - 1); tx++) {
			Rect tr = rect_isect(tile_rect(tx, ty), dom);
			if (rect_is_empty(tr)) continue;
			compose_fill_layer_step(l, d, tr.x0, tr.y0, rect_w(tr), rect_h(tr), 1, buf);
			surface_write_rgba_region(&sf, tr, buf);
		}
	}
	xfree(buf);
	surface_free(&l->pixels);
	l->pixels = sf;
	l->kind = LAYER_RASTER;
}

static void composite_bg_over(Surface *bg_surf, const Surface *warped, Rect clip) {
	Rect wb = rect_isect(surface_content_bounds(warped), clip);
	if (rect_is_empty(wb)) return;
	float *wbuf = xmalloc((size_t)TILE_SIZE * TILE_SIZE * 4u * sizeof(float));
	float *bbuf = xmalloc((size_t)TILE_SIZE * TILE_SIZE * 4u * sizeof(float));
	for (int ty = tile_of(wb.y0); ty <= tile_of(wb.y1 - 1); ty++) {
		for (int tx = tile_of(wb.x0); tx <= tile_of(wb.x1 - 1); tx++) {
			Rect tr = rect_isect(tile_rect(tx, ty), wb);
			if (rect_is_empty(tr)) continue;
			int np = rect_w(tr) * rect_h(tr);
			surface_read_rgba_region(warped, tr, wbuf);
			surface_read_rgba_region(bg_surf, tr, bbuf);
			for (int i = 0; i < np; i++) {
				float a = fclamp(wbuf[i * 4 + 3], 0.0f, 1.0f);
				for (int c = 0; c < 3; c++)
					bbuf[i * 4 + c] = wbuf[i * 4 + c] * a + bbuf[i * 4 + c] * (1.0f - a);
				bbuf[i * 4 + 3] = 1.0f;
			}
			surface_write_rgba_region(bg_surf, tr, bbuf);
		}
	}
	xfree(bbuf); xfree(wbuf);
}

static bool compute_out_size(const double q[4][2], double cx, double cy, double opt_w, double opt_h, int *ow, int *oh) {
	double fw = 0.0, fh = 0.0;
	warp_quad_free_size(q, cx, cy, &fw, &fh);
	double w = fw, h = fh;
	if (opt_w > 0.0 && opt_h > 0.0) { w = opt_w; h = opt_h; }
	else if (opt_w > 0.0) { w = opt_w; h = opt_w * fh / fmax(fw, 1e-6); }
	else if (opt_h > 0.0) { h = opt_h; w = opt_h * fw / fmax(fh, 1e-6); }
	if (!isfinite(w) || !isfinite(h)) return false;
	long long rw = llround(fmax(w, 1.0)), rh = llround(fmax(h, 1.0));
	if (rw < 1 || rh < 1 || rw > PCROP_MAX_SIDE || rh > PCROP_MAX_SIDE) return false;
	*ow = (int)rw;
	*oh = (int)rh;
	return true;
}

static void warp_crop_layer(Document *d, Layer *l, const Homography *map, InterpMode interp,
	Rect clip, Rect old_canvas, const float bg_rgba[4], bool keeps_vectors, double st_scale) {
	if (l->kind == LAYER_RASTER) {
		Rect sb = surface_content_bounds(&l->pixels);
		bool in_canvas = !rect_is_empty(sb) && sb.x0 >= old_canvas.x0 && sb.y0 >= old_canvas.y0 &&
			sb.x1 <= old_canvas.x1 && sb.y1 <= old_canvas.y1;
		Surface warped;
		if (in_canvas) op_warp_surface_clipped_for_crop_in_canvas(&warped, &l->pixels, sb, map, interp, clip, old_canvas);
		else op_warp_surface_clipped_for_crop(&warped, &l->pixels, sb, map, interp, clip);
		if (l->is_background) {
			float bg_px[MAX_CHANNELS] = { 0 };
			pf_from_rgba(l->pixels.fmt, bg_rgba, bg_px);
			Surface base;
			surface_init(&base, l->pixels.fmt, NULL);
			surface_fill_rect(&base, clip, bg_px);
			composite_bg_over(&base, &warped, clip);
			surface_free(&warped);
			surface_prune(&base);
			surface_free(&l->pixels);
			l->pixels = base;
		} else {
			surface_free(&l->pixels);
			l->pixels = warped;
		}
	} else if (l->kind == LAYER_SHAPE && l->shape && keeps_vectors) {
		ShapeData *sd = layer_shape_mut(l);
		shape_transform(sd, map, false);
		for (int i = 0; i < shape_count(sd); i++) {
			ShapeData *it = i ? shape_own(&sd->more[i - 1]) : sd;
			if (it->stroke_kind > 0 && it->stroke_width > 0.0f) it->stroke_width = (float)fmax(0.0, (double)it->stroke_width * st_scale);
		}
	}
	if (l->has_mask) {
		Surface wm;
		warp_gray_clipped(&l->mask, map, interp, clip, &wm);
		surface_free(&l->mask);
		l->mask = wm;
	}
}

bool engine_perspective_crop(Session *s, const double corners[4][2], double opt_w, double opt_h,
	float opt_dpi, InterpMode interp, char *err, size_t err_cap) {
	if (err && err_cap) err[0] = 0;
	if (!s || !s->doc || !corners) return false;
	Document *d = s->doc;
	const char *ref = engine_persp_crop_refusal(d);
	if (ref) { if (err && err_cap) snprintf(err, err_cap, "%s", ref); return false; }
	for (int i = 0; i < 4; i++) {
		if (!isfinite(corners[i][0]) || !isfinite(corners[i][1]) ||
			fabs(corners[i][0]) > PCROP_MAX_COORD || fabs(corners[i][1]) > PCROP_MAX_COORD) {
			if (err && err_cap) snprintf(err, err_cap, "Corner coordinates are out of range.");
			return false;
		}
	}
	if (!warp_convex_quad_any_winding(corners)) {
		if (err && err_cap) snprintf(err, err_cap, "The corners must form a convex quadrilateral.");
		return false;
	}
	if (opt_dpi > 0.0f && (!isfinite(opt_dpi) || opt_dpi < 1.0f || opt_dpi > (float)PCROP_MAX_RES)) {
		if (err && err_cap) snprintf(err, err_cap, "Resolution must be between 1 and 29999.999 ppi.");
		return false;
	}
	int nw = 0, nh = 0;
	if (!compute_out_size(corners, d->w * 0.5, d->h * 0.5, opt_w, opt_h, &nw, &nh)) {
		if (err && err_cap) snprintf(err, err_cap, "Invalid output dimensions (1..300000 px).");
		return false;
	}
	Homography map;
	if (!homography_quad_to_rect(corners, (double)nw, (double)nh, &map)) {
		if (err && err_cap) snprintf(err, err_cap, "The corners do not define a valid perspective.");
		return false;
	}
	int64_t ws_need = (int64_t)nw * (int64_t)nh * 16LL;
	if (!spill_reserve_op(ws_need, err, err_cap)) return false;
	PC_ZONE_BEGIN("engine.perspectiveCrop", CAT_CPU);
	bool keeps_vectors = is_rectangle_quad(corners);
	double st_scale = quad_stroke_scale(corners, (double)nw, (double)nh);
	Rect old_canvas = doc_bounds(d), clip = rect_make(0, 0, nw, nh);
	float bg_rgba[4] = { s->bg[0], s->bg[1], s->bg[2], 1.0f };
	for (int i = 0; i < d->nlayers; i++) {
		Layer *l = doc_layer_mut(d, i);
		engine_bake_offset(d, l);
		if (l->kind == LAYER_SHAPE && (!keeps_vectors || !l->shape || (l->shape->kind != SHAPE_RECT && !l->shape->nmore))) {
			shape_release(l->shape);
			l->shape = NULL;
			l->kind = LAYER_RASTER;
		} else if (l->kind == LAYER_FILL && (!keeps_vectors || l->fill_kind != FILL_SOLID)) {
			rasterize_fill_layer(d, l);
		}
		warp_crop_layer(d, l, &map, interp, clip, old_canvas, bg_rgba, keeps_vectors, st_scale);
	}
	double aff[6];
	nearest_affine(corners, (double)nw, (double)nh, aff);
	transform_paths_affine(d, aff);
	for (int i = 0; i < d->nchannels; i++) { /* saved channels follow the pixels */
		Surface wc;
		warp_gray_clipped(&d->channels[i].data, &map, interp, clip, &wc);
		surface_free(&d->channels[i].data);
		d->channels[i].data = wc;
	}
	sel_none(d);
	s->sel_changed = true;
	d->w = nw;
	d->h = nh;
	if (opt_dpi > 0.0f) d->dpi = opt_dpi;
	for (int i = 0; i < d->nlayers; i++) {
		Layer *l = doc_layer_mut(d, i);
		if (l->kind == LAYER_SHAPE && l->shape) layer_shape_rebuild(d, l);
	}
	session_refresh_all_fx(s);
	session_resize_cache(s);
	history_push(s, "Perspective Crop");
	spill_release(ws_need);
	PC_ZONE_END();
	return true;
}
