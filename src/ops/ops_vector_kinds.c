/* Flower, ring, spiral and wave as paths, and a path turned around a point (L2). */
#define PC_MEM_TAG MEM_DOC
#include "ops_vector_poly.h"
#include <math.h>

#define PI 3.14159265358979323846
#define ARC 0.55228475f /* handle of a quarter circle */

/* Round petals: from the notch straight out, over the tip along the circle, down to the next notch. */
static void flower(const ShapeData *sd, float cx, float cy, float rx, float ry, PathSubpath *sp) {
	int n = iclamp(sd->sides, 3, 48);
	float notch = fclamp(sd->inner_ratio, 0.1f, 0.97f);
	double half = PI / n;
	float side = fminf((float)tan(half) * ARC, 0.32f), out = (1.0f - notch) * ARC;
	sp->closed = true;
	sp->n = n * 2;
	for (int i = 0; i < n; i++) {
		double tip = -PI * 0.5 + 2.0 * half * i, at = tip + half;
		float c = (float)cos(tip), s = (float)sin(tip), nc = (float)cos(at), ns = (float)sin(at);
		vec_anchor(&sp->pts[i * 2], cx + c * rx, cy + s * ry, cx + (c + s * side) * rx, cy + (s - c * side) * ry,
			cx + (c - s * side) * rx, cy + (s + c * side) * ry, true, true, true);
		float hx = cx + nc * (notch + out) * rx, hy = cy + ns * (notch + out) * ry;
		vec_anchor(&sp->pts[i * 2 + 1], cx + nc * notch * rx, cy + ns * notch * ry, hx, hy, hx, hy, true, true, false);
	}
}

static void ellipse(float cx, float cy, float rx, float ry, PathSubpath *sp) {
	float kx = ARC * rx, ky = ARC * ry;
	sp->closed = true;
	sp->n = 4;
	vec_anchor(&sp->pts[0], cx, cy - ry, cx - kx, cy - ry, cx + kx, cy - ry, true, true, true);
	vec_anchor(&sp->pts[1], cx + rx, cy, cx + rx, cy - ky, cx + rx, cy + ky, true, true, true);
	vec_anchor(&sp->pts[2], cx, cy + ry, cx + kx, cy + ry, cx - kx, cy + ry, true, true, true);
	vec_anchor(&sp->pts[3], cx - rx, cy, cx - rx, cy + ky, cx - rx, cy - ky, true, true, true);
}

/* Eight points a turn, each with the curve's own direction: the line has no corners. */
static void spiral(const ShapeData *sd, float cx, float cy, float rx, float ry, PathSubpath *sp) {
	int turns = iclamp(sd->sides, 1, 20), n = turns * 8;
	double r0 = fclamp(sd->inner_ratio, 0.0f, 0.95f), step = PI * 0.25, grow = (1.0 - r0) / (turns * 2.0 * PI);
	sp->closed = false;
	sp->n = n + 1;
	for (int i = 0; i <= n; i++) {
		double a = step * i, r = r0 + grow * a, c = cos(a - PI * 0.5), s = sin(a - PI * 0.5);
		double tx = (grow * c - r * s) * step / 3.0, ty = (grow * s + r * c) * step / 3.0;
		vec_anchor(&sp->pts[i], cx + (float)(r * c) * rx, cy + (float)(r * s) * ry, cx + (float)(r * c - tx) * rx, cy + (float)(r * s - ty) * ry,
			cx + (float)(r * c + tx) * rx, cy + (float)(r * s + ty) * ry, i > 0, i < n, true);
	}
}

static void wave(const ShapeData *sd, float cx, float cy, float rx, float ry, PathSubpath *sp) {
	int n = iclamp(sd->sides, 1, 60) * 2; /* half waves */
	float dx = 2.0f * rx / n, h = dx * 0.3642f; /* the handle that comes closest to a sine */
	sp->closed = false;
	sp->n = n + 1;
	for (int i = 0; i <= n; i++) {
		float x = cx - rx + dx * i, y = cy + (i & 1 ? -ry : ry);
		vec_anchor(&sp->pts[i], x, y, x - h, y, x + h, y, i > 0, i < n, true);
	}
}

bool vec_kind_path(const ShapeData *sd, float cx, float cy, float rx, float ry, PathData *out) {
	switch (sd->kind) {
	case SHAPE_FLOWER: flower(sd, cx, cy, rx, ry, &out->subs[0]); return true;
	case SHAPE_SPIRAL: spiral(sd, cx, cy, rx, ry, &out->subs[0]); return true;
	case SHAPE_WAVE: wave(sd, cx, cy, rx, ry, &out->subs[0]); return true;
	case SHAPE_RING: {
		float hole = fclamp(sd->inner_ratio, 0.02f, 0.99f);
		ellipse(cx, cy, rx, ry, &out->subs[0]);
		ellipse(cx, cy, rx * hole, ry * hole, &out->subs[1]);
		out->subs[1].op = PATH_OP_JOIN;
		out->nsub = 2;
		return true;
	}
	default: return false;
	}
}

void vec_path_turn(PathData *pd, float cx, float cy, float rad) {
	float c = cosf(rad), s = sinf(rad);
	for (int k = 0; k < pd->nsub; k++)
		for (int i = 0; i < pd->subs[k].n; i++) {
			PathAnchor *a = &pd->subs[k].pts[i];
			float *v[3][2] = { { &a->ax, &a->ay }, { &a->ix, &a->iy }, { &a->ox, &a->oy } };
			for (int j = 0; j < 3; j++) {
				float x = *v[j][0] - cx, y = *v[j][1] - cy;
				*v[j][0] = cx + x * c - y * s;
				*v[j][1] = cy + x * s + y * c;
			}
		}
}
