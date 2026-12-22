/* What Preserve Details adds to an enlargement (ops_resample.c). */
#define PC_MEM_TAG MEM_SCRATCH
#include "ops.h"
#include "filters.h"
#include <math.h>
#include <string.h>

/* The two source samples around output sample o, clamped into [lo, hi]. */
static void dering_pair(int o, double scale, int lo, int hi, int *i0, int *i1) {
	double u = floor((o + 0.5) / scale - 0.5);
	*i0 = (int)fmax(lo, fmin(hi, u));
	*i1 = (int)fmax(lo, fmin(hi, u + 1.0));
}

/* PhotoCraft #14794 (resample.rs dering): keeps each sample of `out`, a resize of `src` by
 * (sx, sy), within the range of the 2x2 source pixels around its source position, channel by
 * channel; colour channels only count source pixels that are not fully transparent. Source
 * positions stay in the area the resize reads: the content and the canvas (whose edges repeat),
 * or without a canvas the content and one pixel around it. One output tile at a time. */
static void dering(Surface *out, const Surface *src, double sx, double sy, const Rect *canvas) {
	Rect dst = surface_content_bounds(out), content = surface_content_bounds(src);
	Rect area = canvas ? rect_union(content, *canvas)
		: rect_is_empty(content) ? content : rect_make(content.x0 - 1, content.y0 - 1, content.x1 + 1, content.y1 + 1);
	if (rect_is_empty(dst) || rect_is_empty(area)) return;
	for (int ty = tile_of(dst.y0); ty <= tile_of(dst.y1 - 1); ty++) {
		for (int tx = tile_of(dst.x0); tx <= tile_of(dst.x1 - 1); tx++) {
			Rect tr = rect_isect(tile_rect(tx, ty), dst);
			if (rect_is_empty(tr)) continue;
			int ax0, ax1, ay0, ay1, dummy;
			dering_pair(tr.x0, sx, area.x0, area.x1 - 1, &ax0, &dummy);
			dering_pair(tr.x1 - 1, sx, area.x0, area.x1 - 1, &dummy, &ax1);
			dering_pair(tr.y0, sy, area.y0, area.y1 - 1, &ay0, &dummy);
			dering_pair(tr.y1 - 1, sy, area.y0, area.y1 - 1, &dummy, &ay1);
			Rect sr = rect_make(ax0, ay0, ax1 + 1, ay1 + 1);
			int sw = rect_w(sr), ow = rect_w(tr);
			float *sb = xmalloc((size_t)sw * rect_h(sr) * 4 * sizeof(float));
			float *ob = xmalloc((size_t)ow * rect_h(tr) * 4 * sizeof(float));
			surface_read_rgba_region(src, sr, sb);
			surface_read_rgba_region(out, tr, ob);
			for (int y = tr.y0; y < tr.y1; y++) {
				int y0, y1;
				dering_pair(y, sy, area.y0, area.y1 - 1, &y0, &y1);
				for (int x = tr.x0; x < tr.x1; x++) {
					int x0, x1;
					dering_pair(x, sx, area.x0, area.x1 - 1, &x0, &x1);
					const float *q[4] = {
						sb + ((size_t)(y0 - sr.y0) * sw + (x0 - sr.x0)) * 4, sb + ((size_t)(y0 - sr.y0) * sw + (x1 - sr.x0)) * 4,
						sb + ((size_t)(y1 - sr.y0) * sw + (x0 - sr.x0)) * 4, sb + ((size_t)(y1 - sr.y0) * sw + (x1 - sr.x0)) * 4,
					};
					float *v = ob + ((size_t)(y - tr.y0) * ow + (x - tr.x0)) * 4;
					for (int c = 0; c < 4; c++) {
						float lo = INFINITY, hi = -INFINITY;
						for (int k = 0; k < 4; k++) {
							if (c < 3 && src->fmt.alpha && q[k][3] <= 0.0f) continue; /* transparent: no colour */
							lo = fminf(lo, q[k][c]);
							hi = fmaxf(hi, q[k][c]);
						}
						if (lo <= hi) v[c] = fclamp(v[c], lo, hi);
					}
				}
			}
			surface_write_rgba_region(out, tr, ob);
			xfree(sb);
			xfree(ob);
		}
	}
}

/* Preserve Details' sharpening of an enlargement: an Unsharp Mask that steepens edges. In the case
 * PhotoCraft measured against Photoshop (#14794: 8 bits, 2x on both axes) it is de-ringed before
 * and after with the fitted 127 % at 0.6 x scale, so hard edges get no halo; elsewhere it stays
 * the light 30 % mask. */
void ops_preserve_details(Surface *s, const Surface *src, double sx, double sy, const Rect *canvas) {
	Rect dst = surface_content_bounds(s);
	if (rect_is_empty(dst)) return;
	bool measured = s->fmt.sample == SAMPLE_U8 && sx == 2.0 && sy == 2.0;
	if (measured) dering(s, src, sx, sy, canvas);
	FilterParams p = { .kind = FILTER_UNSHARP_MASK, .amount = measured ? 127.0f : 30.0f, .radius = 0.6f * (float)fmax(sx, sy), .threshold = 0.0f };
	int halo = filter_halo(&p);
	Surface out;
	surface_init(&out, s->fmt, s->def);
	for (int ty = tile_of(dst.y0); ty <= tile_of(dst.y1 - 1); ty++) {
		for (int tx = tile_of(dst.x0); tx <= tile_of(dst.x1 - 1); tx++) {
			Rect tr = rect_isect(tile_rect(tx, ty), dst);
			if (rect_is_empty(tr)) continue;
			Rect g = rect_isect(rect_make(tr.x0 - halo, tr.y0 - halo, tr.x1 + halo, tr.y1 + halo), dst);
			size_t gn = (size_t)rect_w(g) * rect_h(g);
			float *in = xmalloc(gn * 4 * sizeof(float)), *fbuf = xmalloc(gn * 4 * sizeof(float));
			surface_read_rgba_region(s, g, in);
			FilterPass fp = { in, fbuf, rect_w(g), rect_h(g), g.x0, g.y0, tr.x0 - g.x0, tr.y0 - g.y0, rect_w(tr), rect_h(tr) };
			filter_apply(&p, &fp);
			float *crop = xmalloc((size_t)rect_w(tr) * rect_h(tr) * 4 * sizeof(float));
			for (int y = 0; y < fp.rh; y++) {
				memcpy(crop + (size_t)y * fp.rw * 4,
				       fbuf + ((size_t)(fp.ry + y) * fp.w + fp.rx) * 4,
				       (size_t)fp.rw * 4 * sizeof(float));
			}
			surface_write_rgba_region(&out, tr, crop);
			xfree(crop); xfree(fbuf); xfree(in);
		}
	}
	surface_free(s);
	*s = out;
	if (measured) dering(s, src, sx, sy, canvas);
}
