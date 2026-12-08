/* Perspective Crop exact bilinear footprint sampling (port of photocraft-algo transform.rs). */
#define PC_MEM_TAG MEM_SCRATCH
#include "ops.h"
#include <math.h>
#include <stdint.h>
#include <string.h>

typedef struct {
	double pts[12][2];
	int len;
} CropPolygon;

static bool poly_clip(CropPolygon *poly, int axis, double bound, bool greater) {
	if (poly->len <= 0) return true;
	double prev[2] = { poly->pts[poly->len - 1][0], poly->pts[poly->len - 1][1] };
	double sgn = greater ? 1.0 : -1.0;
	double prev_d = ((axis == 0 ? prev[0] : prev[1]) - bound) * sgn;
	CropPolygon out = { .len = 0 };
	for (int i = 0; i < poly->len; i++) {
		double cur[2] = { poly->pts[i][0], poly->pts[i][1] };
		double cur_d = ((axis == 0 ? cur[0] : cur[1]) - bound) * sgn;
		if ((prev_d >= 0.0) != (cur_d >= 0.0)) {
			if (out.len >= 12) return false;
			double t = prev_d / (prev_d - cur_d);
			double px = (axis == 0) ? bound : (prev[0] + (cur[0] - prev[0]) * t);
			double py = (axis == 1) ? bound : (prev[1] + (cur[1] - prev[1]) * t);
			out.pts[out.len][0] = px;
			out.pts[out.len][1] = py;
			out.len++;
		}
		if (cur_d >= 0.0) {
			if (out.len >= 12) return false;
			out.pts[out.len][0] = cur[0];
			out.pts[out.len][1] = cur[1];
			out.len++;
		}
		prev[0] = cur[0]; prev[1] = cur[1];
		prev_d = cur_d;
	}
	*poly = out;
	return true;
}

static bool poly_area(const CropPolygon *poly, double *out_area) {
	if (poly->len < 2) { *out_area = 0.0; return true; }
	double x = poly->pts[0][0], y = poly->pts[0][1];
	double twice = 0.0;
	for (int i = 0; i + 1 < poly->len; i++) {
		double x0 = poly->pts[i][0] - x, y0 = poly->pts[i][1] - y;
		double x1 = poly->pts[i + 1][0] - x, y1 = poly->pts[i + 1][1] - y;
		twice += x0 * y1 - y0 * x1;
	}
	double area = fabs(twice) * 0.5;
	if (!isfinite(area)) return false;
	*out_area = area;
	return true;
}

static double clamp_d(double v, double lo, double hi) {
	return v < lo ? lo : v > hi ? hi : v;
}

int op_crop_bilinear_plan(const Homography *inv, int x, int y, Rect src, CropBilinearPlan *plan) {
	double fx = (double)x, fy = (double)y;
	double corners[4][2] = { { fx, fy }, { fx + 1.0, fy }, { fx + 1.0, fy + 1.0 }, { fx, fy + 1.0 } };
	const double limit = (double)(INT64_MAX / 4);
	if (rect_is_empty(src)) return -1;
	for (int i = 0; i < 4; i++) {
		homography_apply(inv, corners[i][0], corners[i][1], &plan->points[i][0], &plan->points[i][1]);
		if (!isfinite(plan->points[i][0]) || !isfinite(plan->points[i][1]) ||
			fabs(plan->points[i][0]) > limit || fabs(plan->points[i][1]) > limit)
			return -1;
	}
	double lo0 = 1e300, lo1 = 1e300, hi0 = -1e300, hi1 = -1e300;
	for (int i = 0; i < 4; i++) {
		if (plan->points[i][0] < lo0) lo0 = plan->points[i][0];
		if (plan->points[i][1] < lo1) lo1 = plan->points[i][1];
		if (plan->points[i][0] > hi0) hi0 = plan->points[i][0];
		if (plan->points[i][1] > hi1) hi1 = plan->points[i][1];
	}
	plan->lo[0] = lo0; plan->lo[1] = lo1;
	plan->hi[0] = hi0; plan->hi[1] = hi1;
	if (hi0 - lo0 <= 2.0 + 1e-9 && hi1 - lo1 <= 2.0 + 1e-9) return 0;
	bool all_pos = true, all_neg = true;
	for (int i = 0; i < 4; i++) {
		double w = homography_w(inv, corners[i][0], corners[i][1]);
		if (!isfinite(w)) return -1;
		if (w <= 0.0) all_pos = false;
		if (w >= 0.0) all_neg = false;
	}
	if (!all_pos && !all_neg) return -1;
	CropPolygon q = { .len = 4 };
	memcpy(q.pts, plan->points, sizeof plan->points);
	double area = 0.0;
	if (!poly_area(&q, &area) || area <= 0.0 || !isfinite(1.0 / area)) return -1;
	plan->inverse_area = 1.0 / area;
	plan->bounds = rect_make(
		(int)clamp_d(floor(lo0), (double)src.x0, (double)src.x1),
		(int)clamp_d(floor(lo1), (double)src.y0, (double)src.y1),
		(int)clamp_d(ceil(hi0), (double)src.x0, (double)src.x1),
		(int)clamp_d(ceil(hi1), (double)src.y0, (double)src.y1)
	);
	size_t bw = (size_t)imax(0, rect_w(plan->bounds));
	size_t bh = (size_t)imax(0, rect_h(plan->bounds));
	if (bh > 0 && bw > SIZE_MAX / bh) return -1;
	plan->samples = bw * bh;
	plan->axis_aligned = true;
	for (int i = 0; i < 4; i++) {
		int j = (i + 1) & 3;
		if (plan->points[i][0] != plan->points[j][0] && plan->points[i][1] != plan->points[j][1]) {
			plan->axis_aligned = false;
			break;
		}
	}
	if (!plan->axis_aligned) {
		const double (*pt)[2] = plan->points;
		double signed_a = (pt[1][0] - pt[0][0]) * (pt[2][1] - pt[0][1]) - (pt[1][1] - pt[0][1]) * (pt[2][0] - pt[0][0])
			+ (pt[2][0] - pt[0][0]) * (pt[3][1] - pt[0][1]) - (pt[2][1] - pt[0][1]) * (pt[3][0] - pt[0][0]);
		double winding = signed_a >= 0.0 ? 1.0 : -1.0;
		for (int i = 0; i < 4; i++) {
			int j = (i + 1) & 3;
			double nx = (pt[i][1] - pt[j][1]) * winding;
			double ny = (pt[j][0] - pt[i][0]) * winding;
			plan->planes[i][0] = nx;
			plan->planes[i][1] = ny;
			plan->planes[i][2] = nx * (pt[0][0] - pt[i][0]) + ny * (pt[0][1] - pt[i][1]);
		}
	}
	return 1;
}

static double crop_bilinear_weight(const CropBilinearPlan *plan, int ix, int iy) {
	double x = (double)ix, y = (double)iy;
	if (plan->axis_aligned) {
		double w = fmax(fmin(plan->hi[0], x + 1.0) - fmax(plan->lo[0], x), 0.0);
		double h = fmax(fmin(plan->hi[1], y + 1.0) - fmax(plan->lo[1], y), 0.0);
		return w * h * plan->inverse_area;
	}
	double dx = x - plan->points[0][0], dy = y - plan->points[0][1];
	bool whole = true;
	for (int i = 0; i < 4; i++) {
		double nx = plan->planes[i][0], ny = plan->planes[i][1], off = plan->planes[i][2];
		double dist = nx * dx + ny * dy + off;
		if (dist + fmax(nx, 0.0) + fmax(ny, 0.0) <= 0.0) return 0.0;
		if (dist + fmin(nx, 0.0) + fmin(ny, 0.0) < 0.0) whole = false;
	}
	if (whole) return plan->inverse_area;
	CropPolygon poly = { .len = 4 };
	for (int i = 0; i < 4; i++) {
		poly.pts[i][0] = plan->points[i][0] - x;
		poly.pts[i][1] = plan->points[i][1] - y;
	}
	static const int axes[4] = { 0, 0, 1, 1 };
	static const double bnds[4] = { 0.0, 1.0, 0.0, 1.0 };
	static const bool grt[4] = { true, false, true, false };
	for (int i = 0; i < 4; i++) {
		if (!poly_clip(&poly, axes[i], bnds[i], grt[i]) || poly.len < 3) return 0.0;
	}
	double area = 0.0;
	if (!poly_area(&poly, &area)) return 0.0;
	return fmin(area, 1.0) * plan->inverse_area;
}

typedef struct {
	bool dense;
	const Surface *src;
	Rect foot;
	const float *px;
	int n, a, fw;
	int cx, cy;
	bool has_c;
	float cpx[MAX_CHANNELS];
} CropSampler;

static void crop_sample_at(CropSampler *s, int x, int y, double weight, double acc[MAX_CHANNELS]) {
	const float *sp = NULL;
	if (!s->dense) {
		if (!s->has_c || s->cx != x || s->cy != y) {
			surface_read_pixel(s->src, x, y, s->cpx);
			float al = s->cpx[s->a];
			for (int c = 0; c < s->a; c++) s->cpx[c] *= al;
			s->cx = x; s->cy = y; s->has_c = true;
		}
		sp = s->cpx;
	} else if (x >= s->foot.x0 && y >= s->foot.y0 && x < s->foot.x1 && y < s->foot.y1) {
		sp = s->px + ((size_t)(y - s->foot.y0) * s->fw + (x - s->foot.x0)) * s->n;
	}
	if (!sp) return;
	for (int c = 0; c < s->n; c++) acc[c] += (double)sp[c] * weight;
}

bool op_crop_bilinear_sample(const CropBilinearPlan *plan, const Surface *src, Rect foot, const float *px,
	bool dense, int n, int a, double acc[MAX_CHANNELS]) {
	CropSampler cs = { dense, src, foot, px, n, a, rect_w(foot), 0, 0, false, { 0 } };
	for (int y = plan->bounds.y0; y < plan->bounds.y1; y++) {
		for (int x = plan->bounds.x0; x < plan->bounds.x1; x++) {
			double w = crop_bilinear_weight(plan, x, y);
			if (w > 0.0) crop_sample_at(&cs, x, y, w, acc);
		}
	}
	return true;
}
