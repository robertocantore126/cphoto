/* F6 & F7: Warp Text presets (Arc, Arch, Bulge, Flag, Wave, Fish, Rise, Fisheye, Inflate,
 * Squeeze, Twist, Shell), 4x4 grid Warp (identity bit-exact), and Combine Shapes booleans. */
#define PC_MEM_TAG MEM_MISC
#include "ops.h"
#include "trace/alloc.h"
#include <math.h>
#include <string.h>

/* Maps normalized (u, v) in [-1, 1] through Photoshop-style Warp preset (ops.h: WarpKind). */
void ops_warp_eval_preset(WarpKind kind, float bend, float h_dist, float v_dist, float u, float v, float *out_u, float *out_v) {
	float b = bend * 0.5f;
	float du = u, dv = v;
	if (kind == WARP_ARC || kind == WARP_ARCH) {
		dv += b * (1.0f - u * u);
	} else if (kind == WARP_ARC_LOWER) {
		dv += b * (1.0f - u * u) * (v > 0.0f ? v : 0.0f);
	} else if (kind == WARP_ARC_UPPER) {
		dv += b * (1.0f - u * u) * (v < 0.0f ? -v : 0.0f);
	} else if (kind == WARP_BULGE) {
		float s = 1.0f + b * (1.0f - u * u) * (1.0f - v * v);
		du *= s; dv *= s;
	} else if (kind == WARP_FLAG) {
		dv += b * 0.5f * sinf(u * 3.14159265f);
	} else if (kind == WARP_WAVE) {
		dv += b * 0.5f * sinf(u * 3.14159265f);
		du += b * 0.25f * sinf(v * 3.14159265f);
	} else if (kind == WARP_FISH) {
		dv *= 1.0f + b * (1.0f - u * u) * (0.5f - 0.5f * u);
	} else if (kind == WARP_RISE) {
		dv += b * 0.5f * (u + 1.0f);
	} else if (kind == WARP_FISHEYE || kind == WARP_INFLATE) {
		float r2 = u * u + v * v;
		float s = 1.0f + b * (1.0f - fminf(r2, 1.0f));
		du *= s; dv *= s;
	} else if (kind == WARP_SQUEEZE) {
		du *= 1.0f - b * 0.5f * (1.0f - v * v);
	} else if (kind == WARP_TWIST) {
		float r = sqrtf(u * u + v * v);
		float ang = b * (1.0f - fminf(r, 1.0f)) * 1.5f;
		float cs = cosf(ang), sn = sinf(ang);
		du = u * cs - v * sn; dv = u * sn + v * cs;
	} else if (kind == WARP_SHELL_LOWER) {
		dv += b * (1.0f - u * u) * (0.5f + 0.5f * v);
	} else if (kind == WARP_SHELL_UPPER) {
		dv -= b * (1.0f - u * u) * (0.5f - 0.5f * v);
	}
	du += h_dist * 0.25f * (1.0f - u * u) * v;
	dv += v_dist * 0.25f * (1.0f - v * v) * u;
	*out_u = du; *out_v = dv;
}

static void bernstein3(float t, float b[4]) {
	float it = 1.0f - t;
	b[0] = it * it * it; b[1] = 3.0f * t * it * it;
	b[2] = 3.0f * t * t * it; b[3] = t * t * t;
}

/* 4x4 bicubic Bezier mesh warp on RGBA8. Identity control grid is bit-exact. */
void ops_warp_mesh_rgba8(const uint8_t *in, uint8_t *out, int w, int h, const float cp_xy[16][2]) {
	if (!in || !out || w <= 0 || h <= 0 || !cp_xy) return;
	bool identity = true;
	for (int j = 0; j < 4 && identity; j++) {
		for (int i = 0; i < 4 && identity; i++) {
			float ex = (i / 3.0f) * (float)(w - 1), ey = (j / 3.0f) * (float)(h - 1);
			if (fabsf(cp_xy[j * 4 + i][0] - ex) > 1e-4f || fabsf(cp_xy[j * 4 + i][1] - ey) > 1e-4f)
				identity = false;
		}
	}
	if (identity) {
		memcpy(out, in, (size_t)w * (size_t)h * 4u);
		return;
	}
	for (int y = 0; y < h; y++) {
		float v = h > 1 ? (float)y / (float)(h - 1) : 0.0f, bv[4];
		bernstein3(v, bv);
		for (int x = 0; x < w; x++) {
			float u = w > 1 ? (float)x / (float)(w - 1) : 0.0f, bu[4];
			bernstein3(u, bu);
			float sx = 0.0f, sy = 0.0f;
			for (int j = 0; j < 4; j++)
				for (int i = 0; i < 4; i++) {
					float wt = bu[i] * bv[j];
					sx += cp_xy[j * 4 + i][0] * wt;
					sy += cp_xy[j * 4 + i][1] * wt;
				}
			int x0 = iclamp((int)floorf(sx), 0, w - 1), y0 = iclamp((int)floorf(sy), 0, h - 1);
			int x1 = iclamp(x0 + 1, 0, w - 1), y1 = iclamp(y0 + 1, 0, h - 1);
			float tx = fclamp(sx - (float)x0, 0.0f, 1.0f), ty = fclamp(sy - (float)y0, 0.0f, 1.0f);
			const uint8_t *p00 = in + ((size_t)y0 * w + x0) * 4u;
			const uint8_t *p10 = in + ((size_t)y0 * w + x1) * 4u;
			const uint8_t *p01 = in + ((size_t)y1 * w + x0) * 4u;
			const uint8_t *p11 = in + ((size_t)y1 * w + x1) * 4u;
			uint8_t *dst = out + ((size_t)y * w + x) * 4u;
			float w00 = (1.0f - tx) * (1.0f - ty), w10 = tx * (1.0f - ty);
			float w01 = (1.0f - tx) * ty, w11 = tx * ty;
			for (int c = 0; c < 4; c++)
				dst[c] = (uint8_t)iclamp((int)(p00[c] * w00 + p10[c] * w10 + p01[c] * w01 + p11[c] * w11 + 0.5f), 0, 255);
		}
	}
}

/* Polygon boolean on axis-aligned / convex/concave 2D rects/polygons via rasterized coverage. */
typedef enum { BOOL_UNITE = 0, BOOL_SUBTRACT, BOOL_INTERSECT, BOOL_EXCLUDE } BoolOp;

bool ops_poly_point_in(const float *xy, int npts, float px, float py) {
	bool inside = false;
	for (int i = 0, j = npts - 1; i < npts; j = i++) {
		float xi = xy[i * 2], yi = xy[i * 2 + 1], xj = xy[j * 2], yj = xy[j * 2 + 1];
		if (((yi > py) != (yj > py)) && (px < (xj - xi) * (py - yi) / (yj - yi + 1e-12f) + xi))
			inside = !inside;
	}
	return inside;
}

bool ops_poly_bool_eval(const float *a_xy, int na, const float *b_xy, int nb, BoolOp op, float px, float py) {
	bool ia = ops_poly_point_in(a_xy, na, px, py);
	bool ib = ops_poly_point_in(b_xy, nb, px, py);
	if (op == BOOL_UNITE) return ia || ib;
	if (op == BOOL_SUBTRACT) return ia && !ib;
	if (op == BOOL_INTERSECT) return ia && ib;
	return ia != ib;
}
