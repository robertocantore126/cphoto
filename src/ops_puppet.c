/* Puppet Warp (Moving Least Squares: Rigid / Normal / Distort) and 4x4 Bezier Mesh Warp. */
#define PC_MEM_TAG MEM_SCRATCH
#include "ops.h"
#include "job.h"
#include "trace/trace.h"
#include <math.h>
#include <string.h>

#define PW_GRID 28

static void sample_bilinear_f32(const float *src, int w, int h, float fx, float fy, float out[4]) {
	if (fx < -0.5f || fy < -0.5f || fx > (float)w - 0.5f || fy > (float)h - 0.5f) {
		out[0] = out[1] = out[2] = out[3] = 0.0f;
		return;
	}
	int x0 = (int)floorf(fx), y0 = (int)floorf(fy);
	float tx = fx - (float)x0, ty = fy - (float)y0;
	int ix0 = iclamp(x0, 0, w - 1), ix1 = iclamp(x0 + 1, 0, w - 1);
	int iy0 = iclamp(y0, 0, h - 1), iy1 = iclamp(y0 + 1, 0, h - 1);
	const float *p00 = src + ((size_t)iy0 * w + ix0) * 4;
	const float *p10 = src + ((size_t)iy0 * w + ix1) * 4;
	const float *p01 = src + ((size_t)iy1 * w + ix0) * 4;
	const float *p11 = src + ((size_t)iy1 * w + ix1) * 4;
	float w00 = (1.0f - tx) * (1.0f - ty), w10 = tx * (1.0f - ty);
	float w01 = (1.0f - tx) * ty, w11 = tx * ty;
	for (int c = 0; c < 4; c++)
		out[c] = p00[c] * w00 + p10[c] * w10 + p01[c] * w01 + p11[c] * w11;
}

static void apply_pin_rotations(const PuppetPin *pins, int npins, bool inverse,
	float x, float y, float *rx, float *ry) {
	double wsum = 0.0, dx_sum = 0.0, dy_sum = 0.0;
	bool any = false;
	for (int i = 0; i < npins; i++) {
		if (fabsf(pins[i].rotation) > 1e-4f) any = true;
	}
	if (!any) { *rx = x; *ry = y; return; }
	for (int i = 0; i < npins; i++) {
		float px = inverse ? pins[i].dst_x : pins[i].src_x;
		float py = inverse ? pins[i].dst_y : pins[i].src_y;
		double vx = x - px, vy = y - py;
		double d2 = vx * vx + vy * vy + 16.0;
		double w = (pins[i].weight > 0.0f ? pins[i].weight : 1.0) / d2;
		double ang = inverse ? -pins[i].rotation : pins[i].rotation;
		double cs = cos(ang), sn = sin(ang);
		dx_sum += w * ((vx * cs - vy * sn) - vx);
		dy_sum += w * ((vx * sn + vy * cs) - vy);
		wsum += w;
	}
	*rx = x + (float)(dx_sum / fmax(wsum, 1e-9));
	*ry = y + (float)(dy_sum / fmax(wsum, 1e-9));
}

void op_puppet_eval(const PuppetPin *pins, int npins, PuppetMode mode, bool inverse,
	float x, float y, float *ox, float *oy) {
	if (!pins || npins <= 0) { *ox = x; *oy = y; return; }
	if (npins == 1) {
		float px = inverse ? pins[0].dst_x : pins[0].src_x;
		float py = inverse ? pins[0].dst_y : pins[0].src_y;
		float qx = inverse ? pins[0].src_x : pins[0].dst_x;
		float qy = inverse ? pins[0].src_y : pins[0].dst_y;
		double vx = x - px, vy = y - py;
		double ang = inverse ? -pins[0].rotation : pins[0].rotation;
		double cs = cos(ang), sn = sin(ang);
		*ox = qx + (float)(vx * cs - vy * sn);
		*oy = qy + (float)(vx * sn + vy * cs);
		return;
	}
	float rx, ry;
	apply_pin_rotations(pins, npins, inverse, x, y, &rx, &ry);
	double wsum = 0.0, psx = 0.0, psy = 0.0, qsx = 0.0, qsy = 0.0;
	for (int i = 0; i < npins; i++) {
		float px = inverse ? pins[i].dst_x : pins[i].src_x;
		float py = inverse ? pins[i].dst_y : pins[i].src_y;
		float qx = inverse ? pins[i].src_x : pins[i].dst_x;
		float qy = inverse ? pins[i].src_y : pins[i].dst_y;
		double dx = rx - px, dy = ry - py;
		double d2 = dx * dx + dy * dy;
		if (d2 < 1e-6) { *ox = qx; *oy = qy; return; }
		double w = (pins[i].weight > 0.0f ? pins[i].weight : 1.0) / d2;
		wsum += w; psx += w * px; psy += w * py; qsx += w * qx; qsy += w * qy;
	}
	double pstar_x = psx / wsum, pstar_y = psy / wsum;
	double qstar_x = qsx / wsum, qstar_y = qsy / wsum;
	double vx = rx - pstar_x, vy = ry - pstar_y;
	if (mode == PUPPET_DISTORT) {
		double a00 = 0, a01 = 0, a11 = 0, b00 = 0, b01 = 0, b10 = 0, b11 = 0;
		for (int i = 0; i < npins; i++) {
			float px = inverse ? pins[i].dst_x : pins[i].src_x;
			float py = inverse ? pins[i].dst_y : pins[i].src_y;
			float qx = inverse ? pins[i].src_x : pins[i].dst_x;
			float qy = inverse ? pins[i].src_y : pins[i].dst_y;
			double d2 = (rx - px) * (rx - px) + (ry - py) * (ry - py);
			double w = (pins[i].weight > 0.0f ? pins[i].weight : 1.0) / fmax(d2, 1e-6);
			double phx = px - pstar_x, phy = py - pstar_y;
			double qhx = qx - qstar_x, qhy = qy - qstar_y;
			a00 += w * phx * phx; a01 += w * phx * phy; a11 += w * phy * phy;
			b00 += w * phx * qhx; b01 += w * phx * qhy;
			b10 += w * phy * qhx; b11 += w * phy * qhy;
		}
		double det = a00 * a11 - a01 * a01;
		if (fabs(det) > 1e-9) {
			double ia00 = a11 / det, ia01 = -a01 / det, ia11 = a00 / det;
			double tx = vx * ia00 + vy * ia01, ty = vx * ia01 + vy * ia11;
			*ox = (float)(tx * b00 + ty * b10 + qstar_x);
			*oy = (float)(tx * b01 + ty * b11 + qstar_y);
			return;
		}
	}
	/* Rigid or Similarity (Normal) MLS */
	double mu = 0.0, fx = 0.0, fy = 0.0;
	for (int i = 0; i < npins; i++) {
		float px = inverse ? pins[i].dst_x : pins[i].src_x;
		float py = inverse ? pins[i].dst_y : pins[i].src_y;
		float qx = inverse ? pins[i].src_x : pins[i].dst_x;
		float qy = inverse ? pins[i].src_y : pins[i].dst_y;
		double d2 = (rx - px) * (rx - px) + (ry - py) * (ry - py);
		double w = (pins[i].weight > 0.0f ? pins[i].weight : 1.0) / fmax(d2, 1e-6);
		double phx = px - pstar_x, phy = py - pstar_y;
		double qhx = qx - qstar_x, qhy = qy - qstar_y;
		mu += w * (phx * phx + phy * phy);
		double a = phx * vx + phy * vy;
		double b = phx * vy - phy * vx;
		fx += w * (qhx * a - qhy * b);
		fy += w * (qhy * a + qhx * b);
	}
	if (mode == PUPPET_RIGID) {
		double flen = hypot(fx, fy), vlen = hypot(vx, vy);
		if (flen > 1e-9) { fx *= vlen / flen; fy *= vlen / flen; }
		else { fx = vx; fy = vy; }
	} else {
		double inv_mu = mu > 1e-9 ? 1.0 / mu : 1.0;
		fx *= inv_mu; fy *= inv_mu;
	}
	*ox = (float)(fx + qstar_x);
	*oy = (float)(fy + qstar_y);
}

typedef struct {
	const float *src;
	int sw, sh;
	float sx0, sy0;
	float *dst;
	int dw, dh;
	float dx0, dy0, scale;
	const float *gx, *gy;
	int gw, gh;
} GridWarpJob;

static void grid_warp_row(void *ctx, int y) {
	const GridWarpJob *j = ctx;
	float fv = j->dh > 1 ? (float)y / (float)(j->dh - 1) * (float)(j->gh - 1) : 0.0f;
	int gy0 = iclamp((int)fv, 0, j->gh - 2);
	float tv = fv - (float)gy0;
	for (int x = 0; x < j->dw; x++) {
		float fu = j->dw > 1 ? (float)x / (float)(j->dw - 1) * (float)(j->gw - 1) : 0.0f;
		int gx0 = iclamp((int)fu, 0, j->gw - 2);
		float tu = fu - (float)gx0;
		int i00 = gy0 * j->gw + gx0, i10 = i00 + 1;
		int i01 = i00 + j->gw, i11 = i01 + 1;
		float w00 = (1.0f - tu) * (1.0f - tv), w10 = tu * (1.0f - tv);
		float w01 = (1.0f - tu) * tv, w11 = tu * tv;
		float wx = j->gx[i00] * w00 + j->gx[i10] * w10 + j->gx[i01] * w01 + j->gx[i11] * w11;
		float wy = j->gy[i00] * w00 + j->gy[i10] * w10 + j->gy[i01] * w01 + j->gy[i11] * w11;
		float sfx = (wx - j->sx0) / j->scale - 0.5f;
		float sfy = (wy - j->sy0) / j->scale - 0.5f;
		sample_bilinear_f32(j->src, j->sw, j->sh, sfx, sfy, j->dst + ((size_t)y * j->dw + x) * 4);
	}
}

void op_puppet_warp_buf(const float *src, int sw, int sh, float sx0, float sy0,
	float *dst, int dw, int dh, float dx0, float dy0, float scale,
	const PuppetPin *pins, int npins, PuppetMode mode) {
	if (!src || !dst || sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;
	PC_ZONE_BEGIN("op.puppet_warp", CAT_CPU);
	int gw = PW_GRID, gh = PW_GRID;
	float gx[PW_GRID * PW_GRID], gy[PW_GRID * PW_GRID];
	for (int j = 0; j < gh; j++) {
		float wy = dy0 + ((float)j / (float)(gh - 1)) * (float)(dh - 1) * scale + 0.5f * scale;
		for (int i = 0; i < gw; i++) {
			float wx = dx0 + ((float)i / (float)(gw - 1)) * (float)(dw - 1) * scale + 0.5f * scale;
			op_puppet_eval(pins, npins, mode, true, wx, wy, &gx[j * gw + i], &gy[j * gw + i]);
		}
	}
	GridWarpJob job = { src, sw, sh, sx0, sy0, dst, dw, dh, dx0, dy0, scale, gx, gy, gw, gh };
	par_for(dh, grid_warp_row, &job);
	PC_ZONE_END();
}

static bool layer_content_rect(const Document *d, const Layer *l, Rect *out) {
	Rect b = surface_content_bounds(&l->pixels);
	if (rect_is_empty(b)) b = doc_bounds(d);
	else b = rect_make(b.x0 + l->ox, b.y0 + l->oy, b.x1 + l->ox, b.y1 + l->oy);
	b = rect_isect(b, doc_bounds(d));
	if (rect_is_empty(b)) return false;
	*out = b;
	return true;
}

Rect op_puppet_warp_layer(Document *d, Layer *l, const PuppetPin *pins, int npins, PuppetMode mode) {
	if (!d || !l || !pins || npins <= 0 || l->kind != LAYER_RASTER || !doc_ptr_can(d, l, LOCK_ACT_PAINT))
		return rect_make(0, 0, 0, 0);
	Rect src_r;
	if (!layer_content_rect(d, l, &src_r)) return rect_make(0, 0, 0, 0);
	/* Compute destination bounds by forwarding the source perimeter */
	float minx = (float)src_r.x0, miny = (float)src_r.y0, maxx = (float)src_r.x1, maxy = (float)src_r.y1;
	for (int k = 0; k <= 16; k++) {
		float t = (float)k / 16.0f;
		float pts[4][2] = {
			{ src_r.x0 + t * rect_w(src_r), (float)src_r.y0 },
			{ src_r.x0 + t * rect_w(src_r), (float)src_r.y1 },
			{ (float)src_r.x0, src_r.y0 + t * rect_h(src_r) },
			{ (float)src_r.x1, src_r.y0 + t * rect_h(src_r) },
		};
		for (int p = 0; p < 4; p++) {
			float fx, fy;
			op_puppet_eval(pins, npins, mode, false, pts[p][0], pts[p][1], &fx, &fy);
			minx = fminf(minx, fx); miny = fminf(miny, fy);
			maxx = fmaxf(maxx, fx); maxy = fmaxf(maxy, fy);
		}
	}
	Rect dst_r = rect_isect(rect_make((int)floorf(minx) - 2, (int)floorf(miny) - 2,
		(int)ceilf(maxx) + 2, (int)ceilf(maxy) + 2), doc_bounds(d));
	if (rect_is_empty(dst_r)) return rect_make(0, 0, 0, 0);
	int sw = rect_w(src_r), sh = rect_h(src_r), dw = rect_w(dst_r), dh = rect_h(dst_r);
	float *sbuf = xmalloc((size_t)sw * sh * 4 * sizeof(float));
	float *dbuf = xmalloc((size_t)dw * dh * 4 * sizeof(float));
	surface_read_rgba_region(&l->pixels, rect_make(src_r.x0 - l->ox, src_r.y0 - l->oy, src_r.x1 - l->ox, src_r.y1 - l->oy), sbuf);
	op_puppet_warp_buf(sbuf, sw, sh, (float)src_r.x0, (float)src_r.y0,
		dbuf, dw, dh, (float)dst_r.x0, (float)dst_r.y0, 1.0f, pins, npins, mode);
	Rect dirty = rect_union(src_r, dst_r);
	surface_clear(&l->pixels);
	surface_write_rgba_region(&l->pixels, rect_make(dst_r.x0 - l->ox, dst_r.y0 - l->oy, dst_r.x1 - l->ox, dst_r.y1 - l->oy), dbuf);
	xfree(sbuf);
	xfree(dbuf);
	return dirty;
}

/* ---------------- 4x4 Bezier Mesh Warp ---------------- */

static void bern3(float t, float b[4], float db[4]) {
	float it = 1.0f - t;
	b[0] = it * it * it; b[1] = 3.0f * t * it * it;
	b[2] = 3.0f * t * t * it; b[3] = t * t * t;
	if (db) {
		db[0] = -3.0f * it * it; db[1] = 3.0f * it * it - 6.0f * t * it;
		db[2] = 6.0f * t * it - 3.0f * t * t; db[3] = 3.0f * t * t;
	}
}

void op_mesh_warp_eval(const float cp[16][2], float u, float v, float *ox, float *oy) {
	float bu[4], bv[4];
	bern3(u, bu, NULL);
	bern3(v, bv, NULL);
	float x = 0.0f, y = 0.0f;
	for (int j = 0; j < 4; j++)
		for (int i = 0; i < 4; i++) {
			float wt = bu[i] * bv[j];
			x += cp[j * 4 + i][0] * wt;
			y += cp[j * 4 + i][1] * wt;
		}
	*ox = x; *oy = y;
}

void op_mesh_warp_preset_grid(WarpKind kind, float bend, float h_dist, float v_dist, Rect box, float cp[16][2]) {
	float w = (float)imax(rect_w(box), 1), h = (float)imax(rect_h(box), 1);
	for (int j = 0; j < 4; j++) {
		float v = (float)j / 3.0f;
		for (int i = 0; i < 4; i++) {
			float u = (float)i / 3.0f;
			float ou = u * 2.0f - 1.0f, ov = v * 2.0f - 1.0f;
			if (kind != WARP_NONE)
				ops_warp_eval_preset(kind, bend, h_dist, v_dist, ou, ov, &ou, &ov);
			cp[j * 4 + i][0] = box.x0 + (ou * 0.5f + 0.5f) * w;
			cp[j * 4 + i][1] = box.y0 + (ov * 0.5f + 0.5f) * h;
		}
	}
}

static bool mesh_invert(const float cp[16][2], float tx, float ty, float *ou, float *ov) {
	/* Coarse 8x8 search for best starting (u, v), then Newton-Raphson refinement */
	float best_u = 0.5f, best_v = 0.5f, best_d = 1e30f;
	for (int j = 0; j <= 8; j++) {
		float v = (float)j / 8.0f;
		for (int i = 0; i <= 8; i++) {
			float u = (float)i / 8.0f, px, py;
			op_mesh_warp_eval(cp, u, v, &px, &py);
			float d = (px - tx) * (px - tx) + (py - ty) * (py - ty);
			if (d < best_d) { best_d = d; best_u = u; best_v = v; }
		}
	}
	float u = best_u, v = best_v;
	for (int it = 0; it < 10; it++) {
		float bu[4], bv[4], dbu[4], dbv[4];
		bern3(u, bu, dbu); bern3(v, bv, dbv);
		float px = 0, py = 0, xu = 0, yu = 0, xv = 0, yv = 0;
		for (int j = 0; j < 4; j++)
			for (int i = 0; i < 4; i++) {
				float cx = cp[j * 4 + i][0], cy = cp[j * 4 + i][1];
				px += cx * bu[i] * bv[j]; py += cy * bu[i] * bv[j];
				xu += cx * dbu[i] * bv[j]; yu += cy * dbu[i] * bv[j];
				xv += cx * bu[i] * dbv[j]; yv += cy * bu[i] * dbv[j];
			}
		float ex = px - tx, ey = py - ty;
		if (ex * ex + ey * ey < 1e-4f) break;
		float det = xu * yv - xv * yu;
		if (fabsf(det) < 1e-7f) break;
		u = fclamp(u - (ex * yv - ey * xv) / det, -0.25f, 1.25f);
		v = fclamp(v - (xu * ey - yu * ex) / det, -0.25f, 1.25f);
	}
	*ou = u; *ov = v;
	return u >= -0.005f && u <= 1.005f && v >= -0.005f && v <= 1.005f;
}

void op_mesh_warp_buf(const float *src, int sw, int sh, float sx0, float sy0,
	float *dst, int dw, int dh, float dx0, float dy0, float scale, const float cp[16][2]) {
	if (!src || !dst || sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0 || !cp) return;
	PC_ZONE_BEGIN("op.mesh_warp", CAT_CPU);
	int gw = PW_GRID, gh = PW_GRID;
	float gx[PW_GRID * PW_GRID], gy[PW_GRID * PW_GRID];
	float box_w = (float)sw * scale, box_h = (float)sh * scale;
	for (int j = 0; j < gh; j++) {
		float wy = dy0 + ((float)j / (float)(gh - 1)) * (float)(dh - 1) * scale + 0.5f * scale;
		for (int i = 0; i < gw; i++) {
			float wx = dx0 + ((float)i / (float)(gw - 1)) * (float)(dw - 1) * scale + 0.5f * scale;
			float u, v;
			mesh_invert(cp, wx, wy, &u, &v);
			gx[j * gw + i] = sx0 + u * box_w;
			gy[j * gw + i] = sy0 + v * box_h;
		}
	}
	GridWarpJob job = { src, sw, sh, sx0, sy0, dst, dw, dh, dx0, dy0, scale, gx, gy, gw, gh };
	par_for(dh, grid_warp_row, &job);
	PC_ZONE_END();
}

Rect op_mesh_warp_layer(Document *d, Layer *l, const float cp[16][2]) {
	if (!d || !l || !cp || l->kind != LAYER_RASTER || !doc_ptr_can(d, l, LOCK_ACT_PAINT))
		return rect_make(0, 0, 0, 0);
	Rect src_r;
	if (!layer_content_rect(d, l, &src_r)) return rect_make(0, 0, 0, 0);
	float minx = cp[0][0], maxx = cp[0][0], miny = cp[0][1], maxy = cp[0][1];
	for (int k = 1; k < 16; k++) {
		minx = fminf(minx, cp[k][0]); maxx = fmaxf(maxx, cp[k][0]);
		miny = fminf(miny, cp[k][1]); maxy = fmaxf(maxy, cp[k][1]);
	}
	Rect dst_r = rect_isect(rect_make((int)floorf(minx) - 2, (int)floorf(miny) - 2,
		(int)ceilf(maxx) + 2, (int)ceilf(maxy) + 2), doc_bounds(d));
	if (rect_is_empty(dst_r)) return rect_make(0, 0, 0, 0);
	int sw = rect_w(src_r), sh = rect_h(src_r), dw = rect_w(dst_r), dh = rect_h(dst_r);
	float *sbuf = xmalloc((size_t)sw * sh * 4 * sizeof(float));
	float *dbuf = xmalloc((size_t)dw * dh * 4 * sizeof(float));
	surface_read_rgba_region(&l->pixels, rect_make(src_r.x0 - l->ox, src_r.y0 - l->oy, src_r.x1 - l->ox, src_r.y1 - l->oy), sbuf);
	op_mesh_warp_buf(sbuf, sw, sh, (float)src_r.x0, (float)src_r.y0,
		dbuf, dw, dh, (float)dst_r.x0, (float)dst_r.y0, 1.0f, cp);
	Rect dirty = rect_union(src_r, dst_r);
	surface_clear(&l->pixels);
	surface_write_rgba_region(&l->pixels, rect_make(dst_r.x0 - l->ox, dst_r.y0 - l->oy, dst_r.x1 - l->ox, dst_r.y1 - l->oy), dbuf);
	xfree(sbuf);
	xfree(dbuf);
	return dirty;
}
