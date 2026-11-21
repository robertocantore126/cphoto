#define PC_MEM_TAG MEM_SCRATCH
#include "ops.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
	int w, h;
	float *buf;
} BufShapeCtx;

static void buf_shape_fn(void *ctx, Rect r, float *out) {
	const BufShapeCtx *c = (const BufShapeCtx *)ctx;
	int rw = rect_w(r), rh = rect_h(r);
	for (int y = 0; y < rh; y++)
		memcpy(out + (size_t)y * rw, c->buf + (size_t)(r.y0 + y) * c->w + r.x0, (size_t)rw * sizeof(float));
}

static float color_dist_max4(const uint8_t a[4], const uint8_t b[4]) {
	int d0 = abs((int)a[0] - (int)b[0]), d1 = abs((int)a[1] - (int)b[1]);
	int d2 = abs((int)a[2] - (int)b[2]), d3 = abs((int)a[3] - (int)b[3]);
	return (float)imax(imax(d0, d1), imax(d2, d3));
}

static float wand_alpha(float dist, float tol, bool aa) {
	if (dist <= tol) return 1.0f;
	if (!aa) return 0.0f;
	float fringe = fmax2(1.0f, tol * 0.25f);
	if (dist < tol + fringe) return 1.0f - (dist - tol) / fringe;
	return 0.0f;
}

Rect op_magic_wand(Document *d, const Layer *l, int sx, int sy, const WandOptions *o, SelOp op) {
	if (!d || !o || sx < 0 || sy < 0 || sx >= d->w || sy >= d->h) return rect_make(0, 0, 0, 0);
	if (!cphoto_env_on("CPHOTO_WAND")) return rect_make(0, 0, 0, 0);
	int w = d->w, h = d->h;
	uint8_t *src = xmalloc_try((size_t)w * h * 4); /* document-sized: out of memory does nothing */
	if (!src) return rect_make(0, 0, 0, 0);
	op_read_source_region_u8(d, l, doc_bounds(d), o->all_layers, src);
	float *mask = xmalloc_try((size_t)w * h * sizeof(float));
	if (!mask) { xfree(src); return rect_make(0, 0, 0, 0); }
	memset(mask, 0, (size_t)w * h * sizeof(float));
	uint8_t seed[4];
	memcpy(seed, src + ((size_t)sy * w + sx) * 4, 4);
	float tol = fclamp(o->tolerance, 0.0f, 255.0f);
	if (o->contiguous) {
		uint8_t *vis = xcalloc((size_t)w * h, 1);
		int *q = xmalloc((size_t)w * h * sizeof(int));
		int head = 0, tail = 0;
		int sidx = sy * w + sx;
		vis[sidx] = 1;
		mask[sidx] = 1.0f;
		q[tail++] = sidx;
		static const int dx[4] = { 1, -1, 0, 0 }, dy[4] = { 0, 0, 1, -1 };
		while (head < tail) {
			int idx = q[head++], cx = idx % w, cy = idx / w;
			for (int k = 0; k < 4; k++) {
				int nx = cx + dx[k], ny = cy + dy[k];
				if (nx < 0 || ny < 0 || nx >= w || ny >= h) continue;
				int nidx = ny * w + nx;
				if (vis[nidx]) continue;
				vis[nidx] = 1;
				float dist = color_dist_max4(src + (size_t)nidx * 4, seed);
				float a = wand_alpha(dist, tol, o->anti_aliased);
				if (a > 0.0f) {
					mask[nidx] = a;
					if (dist <= tol) q[tail++] = nidx;
				}
			}
		}
		xfree(q);
		xfree(vis);
	} else {
		for (int i = 0; i < w * h; i++) {
			float dist = color_dist_max4(src + (size_t)i * 4, seed);
			mask[i] = wand_alpha(dist, tol, o->anti_aliased);
		}
	}
	BufShapeCtx ctx = { w, h, mask };
	Rect r = sel_apply_shape(d, doc_bounds(d), buf_shape_fn, &ctx, op);
	xfree(mask);
	xfree(src);
	return r;
}

static void edt_1d(const float *f, int n, float *d, int *v, float *z) {
	int k = 0;
	v[0] = 0;
	z[0] = -1e30f;
	z[1] = 1e30f;
	for (int q = 1; q < n; q++) {
		float s;
		for (;;) {
			int r = v[k];
			s = ((f[q] + (float)q * q) - (f[r] + (float)r * r)) / (2.0f * (q - r));
			if (s > z[k]) break;
			k--;
		}
		k++;
		v[k] = q;
		z[k] = s;
		z[k + 1] = 1e30f;
	}
	k = 0;
	for (int q = 0; q < n; q++) {
		while (z[k + 1] < (float)q) k++;
		float diff = (float)(q - v[k]);
		d[q] = diff * diff + f[v[k]];
	}
}

void edt_2d(float *d, int w, int h) {
	if (!d || w <= 0 || h <= 0) return;
	int m = imax(w, h);
	float *f = xmalloc((size_t)m * sizeof(float));
	float *out = xmalloc((size_t)m * sizeof(float));
	int *v = xmalloc((size_t)m * sizeof(int));
	float *z = xmalloc((size_t)(m + 1) * sizeof(float));
	for (int x = 0; x < w; x++) {
		for (int y = 0; y < h; y++) f[y] = d[(size_t)y * w + x];
		edt_1d(f, h, out, v, z);
		for (int y = 0; y < h; y++) d[(size_t)y * w + x] = out[y];
	}
	for (int y = 0; y < h; y++) {
		edt_1d(d + (size_t)y * w, w, out, v, z);
		for (int x = 0; x < w; x++) d[(size_t)y * w + x] = sqrtf(fmax2(0.0f, out[x]));
	}
	xfree(f); xfree(out); xfree(v); xfree(z);
}

static Rect sel_work_rect(const Document *d, int pad) {
	Rect b = rect_isect(surface_tile_bounds(&d->selection), doc_bounds(d));
	b.x0 -= pad; b.y0 -= pad; b.x1 += pad; b.y1 += pad;
	return rect_isect(b, doc_bounds(d));
}

Rect op_select_expand(Document *d, float radius) {
	if (!d || !d->has_selection || radius <= 0.0f) return rect_make(0, 0, 0, 0);
	if (!cphoto_env_on("CPHOTO_SELECT_OPS")) return rect_make(0, 0, 0, 0);
	int pad = (int)ceilf(radius) + 3;
	Rect r = sel_work_rect(d, pad);
	if (rect_is_empty(r)) return rect_make(0, 0, 0, 0);
	int w = rect_w(r), h = rect_h(r);
	float *mask = xmalloc_try((size_t)w * h * sizeof(float));
	if (!mask) return rect_make(0, 0, 0, 0);
	float *dt = xmalloc((size_t)w * h * sizeof(float));
	surface_read_mask_region(&d->selection, r, mask);
	for (int i = 0; i < w * h; i++) dt[i] = mask[i] >= 0.5f ? 0.0f : 1e20f;
	edt_2d(dt, w, h);
	for (int i = 0; i < w * h; i++) {
		float dist = dt[i];
		float nv = dist <= radius - 0.5f ? 1.0f : (dist < radius + 0.5f ? radius + 0.5f - dist : 0.0f);
		if (nv > mask[i]) mask[i] = nv;
	}
	surface_write_mask_region(&d->selection, r, mask);
	sel_normalize(d);
	xfree(mask); xfree(dt);
	return r;
}

Rect op_select_contract(Document *d, float radius, bool canvas_bounds) {
	if (!d || !d->has_selection || radius <= 0.0f) return rect_make(0, 0, 0, 0);
	if (!cphoto_env_on("CPHOTO_SELECT_OPS")) return rect_make(0, 0, 0, 0);
	Rect r = sel_work_rect(d, 2);
	if (rect_is_empty(r)) return rect_make(0, 0, 0, 0);
	int w = rect_w(r), h = rect_h(r);
	int pw = w + 2, ph = h + 2;
	float *mask = xmalloc_try((size_t)w * h * sizeof(float));
	if (!mask) return rect_make(0, 0, 0, 0);
	float *dt = xmalloc((size_t)pw * ph * sizeof(float));
	surface_read_mask_region(&d->selection, r, mask);
	for (int i = 0; i < pw * ph; i++) dt[i] = 1e20f;
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++)
			if (mask[(size_t)y * w + x] < 0.5f) dt[(size_t)(y + 1) * pw + (x + 1)] = 0.0f;
	for (int x = 0; x < pw; x++) {
		bool top_zero = canvas_bounds ? (r.y0 == 0) : false;
		bool bot_zero = canvas_bounds ? (r.y1 == d->h) : false;
		if (top_zero) dt[x] = 0.0f;
		if (bot_zero) dt[(size_t)(ph - 1) * pw + x] = 0.0f;
	}
	for (int y = 0; y < ph; y++) {
		if (canvas_bounds && r.x0 == 0) dt[(size_t)y * pw] = 0.0f;
		if (canvas_bounds && r.x1 == d->w) dt[(size_t)y * pw + (pw - 1)] = 0.0f;
	}
	edt_2d(dt, pw, ph);
	for (int y = 0; y < h; y++) {
		for (int x = 0; x < w; x++) {
			float dist = dt[(size_t)(y + 1) * pw + (x + 1)];
			float keep = dist >= radius + 0.5f ? 1.0f : (dist > radius - 0.5f ? dist - (radius - 0.5f) : 0.0f);
			mask[(size_t)y * w + x] = fmin2(mask[(size_t)y * w + x], keep);
		}
	}
	surface_write_mask_region(&d->selection, r, mask);
	sel_normalize(d);
	xfree(mask); xfree(dt);
	return r;
}

Rect op_select_border(Document *d, float width) {
	if (!d || !d->has_selection || width <= 0.0f) return rect_make(0, 0, 0, 0);
	if (!cphoto_env_on("CPHOTO_SELECT_OPS")) return rect_make(0, 0, 0, 0);
	int pad = (int)ceilf(width * 0.5f) + 3;
	Rect r = sel_work_rect(d, pad);
	if (rect_is_empty(r)) return rect_make(0, 0, 0, 0);
	int w = rect_w(r), h = rect_h(r);
	float *mask = xmalloc_try((size_t)w * h * sizeof(float));
	if (!mask) return rect_make(0, 0, 0, 0);
	float *d_in = xmalloc((size_t)w * h * sizeof(float));
	float *d_out = xmalloc((size_t)w * h * sizeof(float));
	surface_read_mask_region(&d->selection, r, mask);
	for (int i = 0; i < w * h; i++) {
		d_in[i] = mask[i] < 0.5f ? 0.0f : 1e20f;
		d_out[i] = mask[i] >= 0.5f ? 0.0f : 1e20f;
	}
	edt_2d(d_in, w, h);
	edt_2d(d_out, w, h);
	float hw = width * 0.5f;
	for (int i = 0; i < w * h; i++) {
		float sd = d_in[i] > 0.0f ? d_in[i] - 0.5f : 0.5f - d_out[i];
		mask[i] = fclamp(hw + 0.5f - fabsf(sd), 0.0f, 1.0f);
	}
	surface_write_mask_region(&d->selection, r, mask);
	sel_normalize(d);
	xfree(mask); xfree(d_in); xfree(d_out);
	return r;
}

static void box_blur_h(const float *src, float *dst, int w, int h, int rad, bool zero_pad) {
	float inv = 1.0f / (float)(2 * rad + 1);
	for (int y = 0; y < h; y++) {
		const float *row = src + (size_t)y * w;
		float *out = dst + (size_t)y * w;
		float acc = 0.0f;
		for (int i = -rad; i <= rad; i++) {
			int ix = zero_pad ? i : iclamp(i, 0, w - 1);
			if (ix >= 0 && ix < w) acc += row[ix];
		}
		out[0] = acc * inv;
		for (int x = 1; x < w; x++) {
			int add = x + rad, rem = x - rad - 1;
			if (zero_pad) {
				if (add < w) acc += row[add];
				if (rem >= 0) acc -= row[rem];
			} else {
				acc += row[iclamp(add, 0, w - 1)] - row[iclamp(rem, 0, w - 1)];
			}
			out[x] = acc * inv;
		}
	}
}

static void box_blur_v(const float *src, float *dst, int w, int h, int rad, bool zero_pad) {
	float inv = 1.0f / (float)(2 * rad + 1);
	for (int x = 0; x < w; x++) {
		float acc = 0.0f;
		for (int i = -rad; i <= rad; i++) {
			int iy = zero_pad ? i : iclamp(i, 0, h - 1);
			if (iy >= 0 && iy < h) acc += src[(size_t)iy * w + x];
		}
		dst[x] = acc * inv;
		for (int y = 1; y < h; y++) {
			int add = y + rad, rem = y - rad - 1;
			if (zero_pad) {
				if (add < h) acc += src[(size_t)add * w + x];
				if (rem >= 0) acc -= src[(size_t)rem * w + x];
			} else {
				acc += src[(size_t)iclamp(add, 0, h - 1) * w + x] - src[(size_t)iclamp(rem, 0, h - 1) * w + x];
			}
			dst[(size_t)y * w + x] = acc * inv;
		}
	}
}

static void blur_mask_buf(float *buf, int w, int h, float radius, bool zero_pad) {
	int rad = iclamp((int)(radius + 0.5f), 1, 250);
	float *tmp = xmalloc((size_t)w * h * sizeof(float));
	for (int pass = 0; pass < 3; pass++) {
		box_blur_h(buf, tmp, w, h, rad, zero_pad);
		box_blur_v(tmp, buf, w, h, rad, zero_pad);
	}
	xfree(tmp);
}

Rect op_select_smooth(Document *d, float radius) {
	if (!d || !d->has_selection || radius <= 0.0f) return rect_make(0, 0, 0, 0);
	if (!cphoto_env_on("CPHOTO_SELECT_OPS")) return rect_make(0, 0, 0, 0);
	int pad = (int)ceilf(radius * 3.0f) + 2;
	Rect r = sel_work_rect(d, pad);
	if (rect_is_empty(r)) return rect_make(0, 0, 0, 0);
	int w = rect_w(r), h = rect_h(r);
	float *mask = xmalloc_try((size_t)w * h * sizeof(float));
	if (!mask) return rect_make(0, 0, 0, 0);
	surface_read_mask_region(&d->selection, r, mask);
	blur_mask_buf(mask, w, h, radius, true);
	for (int i = 0; i < w * h; i++) mask[i] = fclamp((mask[i] - 0.5f) * 8.0f + 0.5f, 0.0f, 1.0f);
	surface_write_mask_region(&d->selection, r, mask);
	sel_normalize(d);
	xfree(mask);
	return r;
}

Rect op_select_feather(Document *d, float radius, bool canvas_bounds) {
	if (!d || !d->has_selection || radius <= 0.0f) return rect_make(0, 0, 0, 0);
	if (!cphoto_env_on("CPHOTO_SELECT_OPS")) return rect_make(0, 0, 0, 0);
	int pad = (int)ceilf(radius * 3.0f) + 2;
	Rect r = sel_work_rect(d, pad);
	if (rect_is_empty(r)) return rect_make(0, 0, 0, 0);
	int w = rect_w(r), h = rect_h(r);
	float *mask = xmalloc_try((size_t)w * h * sizeof(float));
	if (!mask) return rect_make(0, 0, 0, 0);
	surface_read_mask_region(&d->selection, r, mask);
	blur_mask_buf(mask, w, h, radius, canvas_bounds);
	surface_write_mask_region(&d->selection, r, mask);
	sel_normalize(d);
	xfree(mask);
	return r;
}

static bool sel_mean_color(const Document *d, const uint8_t *src, const float *cur, uint8_t mean[4]) {
	double s[4] = { 0, 0, 0, 0 }, wt = 0;
	int n = d->w * d->h;
	for (int i = 0; i < n; i++) {
		if (cur[i] >= 0.5f) {
			for (int c = 0; c < 4; c++) s[c] += src[i * 4 + c];
			wt += 1.0;
		}
	}
	if (wt <= 0.0) return false;
	for (int c = 0; c < 4; c++) mean[c] = (uint8_t)(s[c] / wt + 0.5);
	return true;
}

Rect op_select_grow(Document *d, const Layer *l, float tolerance, bool all_layers) {
	if (!d || !d->has_selection) return rect_make(0, 0, 0, 0);
	if (!cphoto_env_on("CPHOTO_SELECT_OPS")) return rect_make(0, 0, 0, 0);
	int w = d->w, h = d->h;
	uint8_t *src = xmalloc_try((size_t)w * h * 4); /* document-sized: out of memory does nothing */
	if (!src) return rect_make(0, 0, 0, 0);
	op_read_source_region_u8(d, l, doc_bounds(d), all_layers, src);
	float *mask = xmalloc_try((size_t)w * h * sizeof(float));
	if (!mask) { xfree(src); return rect_make(0, 0, 0, 0); }
	surface_read_mask_region(&d->selection, doc_bounds(d), mask);
	uint8_t mean[4];
	if (!sel_mean_color(d, src, mask, mean)) { xfree(src); xfree(mask); return rect_make(0, 0, 0, 0); }
	uint8_t *vis = xcalloc((size_t)w * h, 1);
	int *q = xmalloc((size_t)w * h * sizeof(int));
	int head = 0, tail = 0;
	for (int i = 0; i < w * h; i++) if (mask[i] >= 0.5f) { vis[i] = 1; q[tail++] = i; }
	static const int dx[4] = { 1, -1, 0, 0 }, dy[4] = { 0, 0, 1, -1 };
	float tol = fclamp(tolerance, 0.0f, 255.0f);
	while (head < tail) {
		int idx = q[head++], cx = idx % w, cy = idx / w;
		for (int k = 0; k < 4; k++) {
			int nx = cx + dx[k], ny = cy + dy[k];
			if (nx < 0 || ny < 0 || nx >= w || ny >= h) continue;
			int nidx = ny * w + nx;
			if (vis[nidx]) continue;
			vis[nidx] = 1;
			float dist = color_dist_max4(src + (size_t)nidx * 4, mean);
			float a = wand_alpha(dist, tol, true);
			if (a > 0.0f) {
				if (a > mask[nidx]) mask[nidx] = a;
				if (dist <= tol) q[tail++] = nidx;
			}
		}
	}
	surface_write_mask_region(&d->selection, doc_bounds(d), mask);
	sel_normalize(d);
	xfree(q); xfree(vis); xfree(mask); xfree(src);
	return doc_bounds(d);
}

Rect op_select_similar(Document *d, const Layer *l, float tolerance, bool all_layers) {
	if (!d || !d->has_selection) return rect_make(0, 0, 0, 0);
	if (!cphoto_env_on("CPHOTO_SELECT_OPS")) return rect_make(0, 0, 0, 0);
	int w = d->w, h = d->h;
	uint8_t *src = xmalloc_try((size_t)w * h * 4); /* document-sized: out of memory does nothing */
	if (!src) return rect_make(0, 0, 0, 0);
	op_read_source_region_u8(d, l, doc_bounds(d), all_layers, src);
	float *mask = xmalloc_try((size_t)w * h * sizeof(float));
	if (!mask) { xfree(src); return rect_make(0, 0, 0, 0); }
	surface_read_mask_region(&d->selection, doc_bounds(d), mask);
	uint8_t mean[4];
	if (!sel_mean_color(d, src, mask, mean)) { xfree(src); xfree(mask); return rect_make(0, 0, 0, 0); }
	float tol = fclamp(tolerance, 0.0f, 255.0f);
	for (int i = 0; i < w * h; i++) {
		float dist = color_dist_max4(src + (size_t)i * 4, mean);
		float a = wand_alpha(dist, tol, true);
		if (a > mask[i]) mask[i] = a;
	}
	surface_write_mask_region(&d->selection, doc_bounds(d), mask);
	sel_normalize(d);
	xfree(mask); xfree(src);
	return doc_bounds(d);
}

static float cr_sampled_score(const float rgb[3], float px, float py, int w, int h, float fuzz, const ColorRangeOptions *o) {
	float t_full = fuzz;
	float t_edge = fminf(1.0f, fuzz + fmaxf(0.06f, fuzz * 0.25f));
	float span = fmax2(t_edge - t_full, 1e-4f);
	float range_px = o->localized ? fmaxf(1.0f, (fclamp(o->range, 1.0f, 100.0f) / 100.0f) * hypotf((float)w, (float)h) * 0.5f) : 0.0f;
	int n = o->nsamples > 0 ? imin(o->nsamples, CR_MAX_SAMPLES) : 1;
	float best = 0.0f;
	for (int i = 0; i < n; i++) {
		const float *sr = o->nsamples > 0 ? o->samples[i].rgb : o->sampled_rgb;
		float d = fmax2(fabsf(rgb[0] - sr[0]), fmax2(fabsf(rgb[1] - sr[1]), fabsf(rgb[2] - sr[2])));
		float a_col = d <= t_full ? 1.0f : d >= t_edge ? 0.0f : (t_edge - d) / span;
		if (a_col <= 0.0f) continue;
		if (o->localized && o->nsamples > 0) {
			float sd = hypotf(px - o->samples[i].x, py - o->samples[i].y);
			if (sd >= range_px) continue;
			float a_sp = sd <= range_px * 0.5f ? 1.0f : 1.0f - (sd - range_px * 0.5f) / (range_px * 0.5f);
			a_col *= fclamp(a_sp, 0.0f, 1.0f);
		}
		if (a_col > best) best = a_col;
	}
	return best;
}

float op_color_range_pixel(const uint8_t p[4], float px, float py, int w, int h, const ColorRangeOptions *o) {
	float rgb[3] = { p[0] / 255.0f, p[1] / 255.0f, p[2] / 255.0f };
	float a = p[3] / 255.0f;
	float fuzz = fclamp(o->fuzziness, 0.0f, 200.0f) / 200.0f;
	float score = 0.0f;
	if (o->kind == CR_SAMPLED) {
		score = cr_sampled_score(rgb, px, py, w, h, fuzz, o) * a;
	} else if (o->kind >= CR_REDS && o->kind <= CR_MAGENTAS) {
		float hsv[3];
		rgb_to_hsv(rgb, hsv);
		static const float tgt[6] = { 0.0f, 60.0f, 120.0f, 180.0f, 240.0f, 300.0f };
		float diff = fabsf(hsv[0] - tgt[o->kind - CR_REDS]);
		if (diff > 180.0f) diff = 360.0f - diff;
		float rad = 30.0f + fuzz * 60.0f;
		score = fclamp(1.0f - diff / rad, 0.0f, 1.0f) * fclamp(hsv[1] * 2.0f, 0.0f, 1.0f) * a;
	} else if (o->kind == CR_SKIN_TONES) {
		float mx = fmax2(rgb[0], fmax2(rgb[1], rgb[2])), mn = fmin2(rgb[0], fmin2(rgb[1], rgb[2]));
		bool ok = rgb[0] > 0.37f && rgb[1] > 0.15f && rgb[2] > 0.08f && rgb[0] > rgb[1] && rgb[0] > rgb[2] && (mx - mn) > 0.06f && fabsf(rgb[0] - rgb[1]) > 0.06f;
		score = ok ? a : 0.0f;
	} else {
		float lum = 0.2126f * rgb[0] + 0.7152f * rgb[1] + 0.0722f * rgb[2];
		if (o->kind == CR_HIGHLIGHTS) score = fclamp((lum - 0.5f) / fmax2(0.15f, 0.5f - fuzz * 0.3f), 0.0f, 1.0f) * a;
		else if (o->kind == CR_SHADOWS) score = fclamp((0.5f - lum) / fmax2(0.15f, 0.5f - fuzz * 0.3f), 0.0f, 1.0f) * a;
		else if (o->kind == CR_MIDTONES) score = fclamp(1.0f - fabsf(lum - 0.5f) * (2.5f - fuzz), 0.0f, 1.0f) * a;
	}
	return o->invert ? 1.0f - score : score;
}

Rect op_color_range(Document *d, const Layer *l, const ColorRangeOptions *o, SelOp op) {
	if (!d || !o) return rect_make(0, 0, 0, 0);
	if (!cphoto_env_on("CPHOTO_SELECT_OPS")) return rect_make(0, 0, 0, 0);
	int w = d->w, h = d->h;
	uint8_t *src = xmalloc_try((size_t)w * h * 4); /* document-sized: out of memory does nothing */
	if (!src) return rect_make(0, 0, 0, 0);
	const Layer *src_l = (l && l->kind == LAYER_RASTER) ? l : NULL;
	op_read_source_region_u8(d, src_l, doc_bounds(d), src_l == NULL, src);
	float *mask = xmalloc_try((size_t)w * h * sizeof(float));
	if (!mask) { xfree(src); return rect_make(0, 0, 0, 0); }
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++) {
			size_t i = (size_t)y * w + x;
			mask[i] = op_color_range_pixel(src + i * 4, (float)x, (float)y, w, h, o);
		}
	BufShapeCtx ctx = { w, h, mask };
	Rect r = sel_apply_shape(d, doc_bounds(d), buf_shape_fn, &ctx, op);
	xfree(mask); xfree(src);
	return r;
}

Rect op_stroke_selection(Document *d, Layer *l, float width, int position, const float rgba[4], BlendMode mode, float opacity, bool preserve_alpha) {
	if (!d || !l || !d->has_selection || layer_pixels_locked(l) || width <= 0.0f) return rect_make(0, 0, 0, 0);
	if (!cphoto_env_on("CPHOTO_EDIT_OPS")) return rect_make(0, 0, 0, 0);
	int pad = (int)ceilf(width) + 3;
	Rect r = sel_work_rect(d, pad);
	if (rect_is_empty(r)) return rect_make(0, 0, 0, 0);
	int w = rect_w(r), h = rect_h(r);
	float *mask = xmalloc_try((size_t)w * h * sizeof(float));
	if (!mask) return rect_make(0, 0, 0, 0);
	float *d_in = xmalloc((size_t)w * h * sizeof(float));
	float *d_out = xmalloc((size_t)w * h * sizeof(float));
	float *dst = xmalloc((size_t)w * h * 4 * sizeof(float));
	surface_read_mask_region(&d->selection, r, mask);
	for (int i = 0; i < w * h; i++) {
		d_in[i] = mask[i] < 0.5f ? 0.0f : 1e20f;
		d_out[i] = mask[i] >= 0.5f ? 0.0f : 1e20f;
	}
	edt_2d(d_in, w, h);
	edt_2d(d_out, w, h);
	surface_read_rgba_region(&l->pixels, r, dst);
	bool atop = preserve_alpha || layer_alpha_locked(l);
	float hw = width * 0.5f;
	for (int i = 0; i < w * h; i++) {
		float sd = d_in[i] > 0.0f ? d_in[i] - 0.5f : 0.5f - d_out[i];
		float cov = position == 0 ? fclamp(fmin2(sd + 0.5f, width + 0.5f - sd), 0.0f, 1.0f)
		          : position == 2 ? fclamp(fmin2(-sd + 0.5f, width + 0.5f + sd), 0.0f, 1.0f)
		          : fclamp(hw + 0.5f - fabsf(sd), 0.0f, 1.0f);
		float eff = cov * opacity;
		if (eff <= 0.0f) continue;
		float out[4];
		if (atop) composite_atop(mode, dst + i * 4, rgba, eff, out);
		else composite(mode, dst + i * 4, rgba, eff, out);
		memcpy(dst + i * 4, out, sizeof out);
	}
	surface_write_rgba_region(&l->pixels, r, dst);
	xfree(dst); xfree(d_out); xfree(d_in); xfree(mask);
	return r;
}
