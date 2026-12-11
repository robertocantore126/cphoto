/* Warp Text's fifteen Photoshop styles as one bicubic Bezier patch over the text's box. Port of
 * PhotoCraft crates/geom/src/warp.rs (StyleWarp::new / apply, preset_grid, arc_grid, edge_arc,
 * blend_rows): grids measured on Photoshop 27.11 renders, within 1 px median. PhotoCraft bends
 * glyph outlines forward; cphoto's text is a bitmap, so style_warp_invert solves the patch for
 * each output pixel by Newton's method (L2). */
#define PC_MEM_TAG MEM_MISC
#include "ops.h"
#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

typedef double Row[4][2];

static void rest_grid(double g[4][4][2]) {
	for (int j = 0; j < 4; j++)
		for (int i = 0; i < 4; i++) { g[j][i][0] = i / 3.0; g[j][i][1] = j / 3.0; }
}

/* warp.rs edge_arc: a horizontal edge at height y bent into a circular arc of |b|*pi that keeps
 * its chord, bowing up when up == (b > 0); h = box height / width */
static void edge_arc(double y, double b, bool up, double h, Row out) {
	if (fabs(b) < 1e-9) {
		for (int i = 0; i < 4; i++) { out[i][0] = i / 3.0; out[i][1] = y; }
		return;
	}
	double th = fabs(b) * M_PI;
	double k = 4.0 / 3.0 * tan(th / 4.0) * 0.5 / sin(th / 2.0);
	double s = ((b > 0.0) == up) ? -1.0 : 1.0;
	double c = cos(th / 2.0), n = sin(th / 2.0);
	double dy = s * k * n / h;
	double pts[4][2] = { { 0.0, y }, { k * c, y + dy }, { 1.0 - k * c, y + dy }, { 1.0, y } };
	memcpy(out, pts, sizeof pts);
}

/* warp.rs arc_grid: every row a circular arc of |b|*pi round one centre */
static void arc_grid(double b, double h, double g[4][4][2]) {
	if (fabs(b) < 1e-9) { rest_grid(g); return; }
	bool up = b > 0.0;
	double th = fabs(b) * M_PI;
	double r = 0.5 / sin(th / 2.0);
	double k = 4.0 / 3.0 * tan(th / 4.0);
	double s = up ? -1.0 : 1.0;
	double cy = up ? h + r * cos(th / 2.0) : -r * cos(th / 2.0);
	for (int j = 0; j < 4; j++) {
		double v = j / 3.0;
		double big = r + h * (up ? 1.0 - v : v);
		double a0 = -th / 2.0, a1 = th / 2.0;
		double p0[2] = { 0.5 + big * sin(a0), cy + s * big * cos(a0) };
		double p3[2] = { 0.5 + big * sin(a1), cy + s * big * cos(a1) };
		double t0[2] = { cos(a0), -s * sin(a0) }, t1[2] = { cos(a1), -s * sin(a1) };
		double l = k * big;
		double pts[4][2] = { { p0[0], p0[1] }, { p0[0] + l * t0[0], p0[1] + l * t0[1] },
			{ p3[0] - l * t1[0], p3[1] - l * t1[1] }, { p3[0], p3[1] } };
		for (int i = 0; i < 4; i++) { g[j][i][0] = pts[i][0]; g[j][i][1] = pts[i][1] / h; }
	}
}

static void blend_rows(Row top, Row bottom, double g[4][4][2]) {
	for (int j = 0; j < 4; j++) {
		double t = j / 3.0;
		for (int i = 0; i < 4; i++)
			for (int c = 0; c < 2; c++) g[j][i][c] = top[i][c] + (bottom[i][c] - top[i][c]) * t;
	}
}

static void inner4(double g[4][4][2], double sx, double sy) { /* the four inner points out by (sx, sy) */
	static const int J[4] = { 1, 1, 2, 2 }, I[4] = { 1, 2, 1, 2 };
	static const double DX[4] = { -1, 1, -1, 1 }, DY[4] = { -1, -1, 1, 1 };
	for (int k = 0; k < 4; k++) { g[J[k]][I[k]][0] += DX[k] * sx; g[J[k]][I[k]][1] += DY[k] * sy; }
}

static void style_shape(WarpKind style, double b, double h, double g[4][4][2]) {
	double a[4][4][2];
	Row e0, e1;
	rest_grid(g);
	switch (style) {
	case WARP_ARC: arc_grid(b, h, g); break;
	case WARP_ARCH: for (int j = 0; j < 4; j++) edge_arc(j / 3.0, b, true, h, g[j]); break;
	case WARP_BULGE: edge_arc(0.0, b, true, h, e0); edge_arc(1.0, b, false, h, e1); blend_rows(e0, e1, g); break;
	case WARP_ARC_LOWER: memcpy(e0, g[0], sizeof e0); edge_arc(1.0, b, false, h, e1); blend_rows(e0, e1, g); break;
	case WARP_ARC_UPPER: edge_arc(0.0, b, true, h, e0); memcpy(e1, g[3], sizeof e1); blend_rows(e0, e1, g); break;
	case WARP_SHELL_LOWER:
		arc_grid(-b, h, a);
		memcpy(g[3], a[3], sizeof g[3]);
		memcpy(g[2][0], a[2][0], sizeof g[2][0]); memcpy(g[2][3], a[2][3], sizeof g[2][3]);
		break;
	case WARP_SHELL_UPPER:
		arc_grid(b, h, a);
		memcpy(g[0], a[0], sizeof g[0]);
		memcpy(g[1][0], a[1][0], sizeof g[1][0]); memcpy(g[1][3], a[1][3], sizeof g[1][3]);
		break;
	case WARP_FLAG: for (int j = 0; j < 4; j++) { g[j][1][1] -= 2.0 * b; g[j][2][1] += 2.0 * b; } break;
	case WARP_WAVE: for (int j = 1; j < 3; j++) { g[j][1][1] += 4.0 / 3.0 * b; g[j][2][1] -= 4.0 / 3.0 * b; } break;
	case WARP_FISH: {
		static const double F[4] = { -2.0, -2.0 / 3.0, 2.0 / 3.0, 2.0 };
		for (int j = 0; j < 4; j++) { g[j][1][1] += F[j] * b; g[j][2][1] -= F[j] * b; }
		break;
	}
	case WARP_RISE: for (int j = 0; j < 4; j++) { g[j][0][1] += 2.0 * b; g[j][1][1] += 2.0 * b; } break;
	case WARP_FISHEYE: inner4(g, 2.0 / 3.0 * b, 2.0 / 3.0 * b); break;
	case WARP_INFLATE: case WARP_SQUEEZE: {
		double s = style == WARP_INFLATE ? 1.0 : -1.0;
		g[0][1][1] -= b / 3.0; g[0][2][1] -= b / 3.0;
		g[3][1][1] += b / 3.0; g[3][2][1] += b / 3.0;
		for (int j = 1; j < 3; j++) { g[j][0][0] -= s * b / 3.0; g[j][3][0] += s * b / 3.0; }
		inner4(g, s * b / 9.0, b / 9.0);
		break;
	}
	case WARP_TWIST: {
		double t = fabs(b);
		if (b >= 0.0) { g[1][1][0] += t; g[1][2][1] += t; g[2][1][1] -= t; g[2][2][0] -= t; }
		else { g[1][1][1] += t; g[1][2][0] -= t; g[2][1][0] += t; g[2][2][1] -= t; }
		break;
	}
	default: break;
	}
}

/* warp.rs preset_grid: the style, then vertical and horizontal distortion, then orientation */
static void preset_grid(WarpKind style, double b, double hd, double vd, bool vertical, double aspect, double g[4][4][2]) {
	double h = vertical ? 1.0 / aspect : aspect;
	if (vertical) { double t = hd; hd = vd; vd = t; }
	style_shape(style, b, h, g);
	if (vd != 0.0) {
		double d[2][4][2];
		for (int e = 0; e < 2; e++) {
			const int j = e ? 3 : 0;
			double s = e ? 1.0 + vd : 1.0 - vd;
			double m[2] = { (g[j][0][0] + g[j][3][0]) / 2.0, (g[j][0][1] + g[j][3][1]) / 2.0 };
			for (int i = 0; i < 4; i++)
				for (int c = 0; c < 2; c++) d[e][i][c] = m[c] + (g[j][i][c] - m[c]) * s - g[j][i][c];
		}
		for (int j = 0; j < 4; j++)
			for (int i = 0; i < 4; i++)
				for (int c = 0; c < 2; c++) g[j][i][c] += d[0][i][c] + (d[1][i][c] - d[0][i][c]) * (j / 3.0);
	}
	if (hd != 0.0)
		for (int i = 0; i < 4; i++) {
			double s = 1.0 + hd * (2.0 * i / 3.0 - 1.0);
			double m[2] = { (g[0][i][0] + g[3][i][0]) / 2.0, (g[0][i][1] + g[3][i][1]) / 2.0 };
			for (int j = 0; j < 4; j++)
				for (int c = 0; c < 2; c++) g[j][i][c] = m[c] + (g[j][i][c] - m[c]) * s;
		}
	if (vertical) {
		double t[4][4][2];
		for (int j = 0; j < 4; j++)
			for (int i = 0; i < 4; i++) { t[j][i][0] = g[i][j][1]; t[j][i][1] = g[i][j][0]; }
		memcpy(g, t, sizeof t);
	}
}

bool style_warp_init(StyleWarp *w, WarpKind style, double bend, double h_dist, double v_dist, bool vertical,
	double x0, double y0, double x1, double y1) {
	double hw = (x1 - x0) / 2.0, hh = (y1 - y0) / 2.0;
	if (style <= WARP_NONE || style > WARP_TWIST || !(hw > 0.0 && hh > 0.0)) return false;
	double b = fmax(-1.0, fmin(1.0, bend)), hd = fmax(-1.0, fmin(1.0, h_dist)), vd = fmax(-1.0, fmin(1.0, v_dist));
	if (b == 0.0 && hd == 0.0 && vd == 0.0) return false;
	preset_grid(style, b, hd, vd, vertical, hh / hw, w->g);
	w->ox = x0; w->oy = y0; w->sw = 2.0 * hw; w->sh = 2.0 * hh;
	return true;
}

static void bern(double t, double o[4], double d[4]) {
	double s = 1.0 - t;
	o[0] = s * s * s; o[1] = 3.0 * s * s * t; o[2] = 3.0 * s * t * t; o[3] = t * t * t;
	if (d) { d[0] = -3.0 * s * s; d[1] = 3.0 * s * s - 6.0 * s * t; d[2] = 6.0 * s * t - 3.0 * t * t; d[3] = 3.0 * t * t; }
}

/* (u, v) in box units -> box units, with the partial derivatives when j is given */
static void patch(const StyleWarp *w, double u, double v, double p[2], double j[4]) {
	double bu[4], bv[4], du[4], dv[4];
	bern(u, bu, du); bern(v, bv, dv);
	p[0] = p[1] = 0.0;
	if (j) j[0] = j[1] = j[2] = j[3] = 0.0;
	for (int r = 0; r < 4; r++)
		for (int c = 0; c < 4; c++) {
			const double *q = w->g[r][c];
			p[0] += bu[c] * bv[r] * q[0]; p[1] += bu[c] * bv[r] * q[1];
			if (j) {
				j[0] += du[c] * bv[r] * q[0]; j[1] += bu[c] * dv[r] * q[0];
				j[2] += du[c] * bv[r] * q[1]; j[3] += bu[c] * dv[r] * q[1];
			}
		}
}

void style_warp_apply(const StyleWarp *w, double x, double y, double *ox, double *oy) {
	double p[2];
	patch(w, (x - w->ox) / w->sw, (y - w->oy) / w->sh, p, NULL);
	*ox = w->ox + p[0] * w->sw;
	*oy = w->oy + p[1] * w->sh;
}

static bool newton(const StyleWarp *w, double tx, double ty, double *pu, double *pv) {
	double u = *pu, v = *pv, p[2], jm[4];
	for (int it = 0; it < 16; it++) {
		patch(w, u, v, p, jm);
		double ex = p[0] - tx, ey = p[1] - ty;
		double det = jm[0] * jm[3] - jm[1] * jm[2];
		if (fabs(det) < 1e-12) break;
		double du = (jm[3] * ex - jm[1] * ey) / det, dv = (-jm[2] * ex + jm[0] * ey) / det;
		u -= du; v -= dv;
		u = fmax(-0.05, fmin(1.05, u)); v = fmax(-0.05, fmin(1.05, v));
		if (fabs(du) * w->sw < 1e-3 && fabs(dv) * w->sh < 1e-3) break;
	}
	patch(w, u, v, p, NULL);
	*pu = u; *pv = v;
	return fabs(p[0] - tx) * w->sw <= 1.0 / 64.0 && fabs(p[1] - ty) * w->sh <= 1.0 / 64.0;
}

/* The box point that lands on (x, y), by Newton's method: from uv (the neighbour's answer) when
 * given and valid, else from the best of a 9 x 9 forward sample. False when no box point maps
 * within 1/64 px of it (outside the warped text). uv receives the answer for the next pixel. */
bool style_warp_invert(const StyleWarp *w, double x, double y, double *sx, double *sy, double uv[3]) {
	double tx = (x - w->ox) / w->sw, ty = (y - w->oy) / w->sh, p[2];
	double u = 0.5, v = 0.5;
	bool ok = false;
	if (uv && uv[2] > 0.0) { u = uv[0]; v = uv[1]; ok = newton(w, tx, ty, &u, &v); }
	if (!ok) {
		double best = 1e300;
		for (int a = 0; a <= 8; a++)
			for (int b = 0; b <= 8; b++) {
				patch(w, a / 8.0, b / 8.0, p, NULL);
				double e = (p[0] - tx) * (p[0] - tx) * w->sw * w->sw + (p[1] - ty) * (p[1] - ty) * w->sh * w->sh;
				if (e < best) { best = e; u = a / 8.0; v = b / 8.0; }
			}
		ok = newton(w, tx, ty, &u, &v);
	}
	if (uv) { uv[0] = u; uv[1] = v; uv[2] = ok ? 1.0 : 0.0; }
	if (!ok || u < 0.0 || u > 1.0 || v < 0.0 || v > 1.0) return false;
	*sx = w->ox + u * w->sw;
	*sy = w->oy + v * w->sh;
	return true;
}

/* Bounds of the warped box (its edges sampled; the patch is inside its control hull anyway). */
void style_warp_bounds(const StyleWarp *w, double *x0, double *y0, double *x1, double *y1) {
	*x0 = *y0 = 1e300; *x1 = *y1 = -1e300;
	for (int j = 0; j < 4; j++)
		for (int i = 0; i < 4; i++) {
			double x = w->ox + w->g[j][i][0] * w->sw, y = w->oy + w->g[j][i][1] * w->sh;
			*x0 = fmin(*x0, x); *y0 = fmin(*y0, y); *x1 = fmax(*x1, x); *y1 = fmax(*y1, y);
		}
}
