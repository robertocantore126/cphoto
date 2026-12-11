/* Blur Gallery: port of PhotoCraft crates/algo/src/gallery.rs (+ gallery/spin_plan.rs). Field,
 * Iris and Tilt-Shift blur with a per-pixel sigma, interpolated between a stack of Gaussian
 * levels (sigma 0 and a geometric series up to the maximum, each a box cascade, so the cost
 * follows the level count, not the blur size); Spin blurs along arcs inside ellipses; Path
 * along the direction of the nearest path segments. Whole buffer = bounds; par_for over rows. */
#define PC_MEM_TAG MEM_SCRATCH
#include "filters.h"
#include "filters_port.h"
#include <math.h>
#include <string.h>

#define LEVELS 6

static float sigma_of(float blur) { return fp_clampf(blur, 0.0f, 500.0f) * 0.6f; }
static float short_side(int w, int h) { return fmaxf((float)(w < h ? w : h), 1.0f); }

/* ---- variable blur ---- */

typedef float (*SigmaFn)(const void *ctx, float x, float y);

typedef struct {
	const float *in;
	float *out, *p, *level, *acc, *sig;
	int w, h;
	float lv[LEVELS + 1];
	int k;
	float smax;
	SigmaFn fn;
	const void *fctx;
} VarJob;

/* hat-function weight of level k for sigma s */
static float level_weight(const float *lv, int k, float s) {
	float c = lv[k];
	if (k > 0 && s >= lv[k - 1] && s <= c) return (s - lv[k - 1]) / fmaxf(c - lv[k - 1], 1e-6f);
	if (k + 1 < LEVELS + 1 && s >= c && s <= lv[k + 1]) return (lv[k + 1] - s) / fmaxf(lv[k + 1] - c, 1e-6f);
	if (k + 1 == LEVELS + 1 && s >= c) return 1.0f;
	return 0.0f;
}

static void var_prep_row(void *ctx, int y) {
	VarJob *j = ctx;
	for (int x = 0; x < j->w; x++) {
		size_t i = (size_t)y * j->w + x;
		const float *s = j->in + i * 4;
		for (int c = 0; c < 3; c++) j->p[i * 4 + c] = s[c] * s[3];
		j->p[i * 4 + 3] = s[3];
		j->sig[i] = fp_clampf(j->fn(j->fctx, (float)x + 0.5f, (float)y + 0.5f), 0.0f, j->smax);
	}
}

static void var_acc_row(void *ctx, int y) {
	VarJob *j = ctx;
	for (int x = 0; x < j->w; x++) {
		size_t i = (size_t)y * j->w + x;
		float wk = level_weight(j->lv, j->k, j->sig[i]);
		if (wk <= 0.0f) continue;
		for (int c = 0; c < 4; c++) j->acc[i * 4 + c] += j->level[i * 4 + c] * wk;
	}
}

static void var_out_row(void *ctx, int y) {
	VarJob *j = ctx;
	for (int x = 0; x < j->w; x++) {
		size_t i = (size_t)y * j->w + x;
		float *a = j->acc + i * 4, *o = j->out + i * 4;
		for (int c = 0; c < 3; c++) o[c] = a[3] > 1e-7f ? fp_clampf(a[c] / a[3], 0.0f, 1.0f) : 0.0f;
		o[3] = fp_clampf(a[3], 0.0f, 1.0f);
	}
}

static void variable_blur(const float *in, float *out, int w, int h, float smax, SigmaFn fn, const void *fctx) {
	size_t n = (size_t)w * h;
	if (smax < 0.3f) { memcpy(out, in, n * 4 * sizeof(float)); return; }
	VarJob j;
	memset(&j, 0, sizeof j);
	j.in = in; j.out = out; j.w = w; j.h = h; j.smax = smax; j.fn = fn; j.fctx = fctx;
	j.lv[0] = 0.0f;   /* 0, then smax / 2^(LEVELS-1) ... smax */
	for (int k = 0; k < LEVELS; k++) j.lv[k + 1] = smax / powf(2.0f, (float)(LEVELS - 1 - k));
	j.p = xmalloc(n * 4 * sizeof(float));
	j.sig = xmalloc(n * sizeof(float));
	j.acc = xcalloc(n * 4, sizeof(float));
	par_for(h, var_prep_row, &j);
	float *buf = NULL;
	for (int k = 0; k <= LEVELS; k++) {
		bool used = false;
		for (size_t i = 0; i < n && !used; i++) used = level_weight(j.lv, k, j.sig[i]) > 0.0f;
		if (!used) continue;
		if (k == 0) j.level = j.p;
		else {
			if (!buf) buf = xmalloc(n * 4 * sizeof(float));
			memcpy(buf, j.p, n * 4 * sizeof(float));
			fp_gauss_blur_n(buf, (size_t)w, (size_t)h, 4, j.lv[k]);
			j.level = buf;
		}
		j.k = k;
		par_for(h, var_acc_row, &j);
	}
	par_for(h, var_out_row, &j);
	xfree(buf); xfree(j.p); xfree(j.sig); xfree(j.acc);
}

/* ---- Tilt-Shift ---- */

typedef struct { float cx, cy, nx, ny, ss, f0, f1, smax; } TiltCtx;

static float tilt_sigma(const void *c, float x, float y) {
	const TiltCtx *t = c;
	float d = fabsf((x - t->cx) * t->nx + (y - t->cy) * t->ny) / t->ss;
	return t->smax * fp_smoothstep(t->f0, t->f1, d);
}

static void tilt_shift(const float *in, float *out, int w, int h, const float *m) {
	/* m: blur, centre x, centre y, focus, transition, angle (fractions of the shorter side) */
	TiltCtx t;
	t.ss = short_side(w, h);
	t.cx = m[1] * (float)w; t.cy = m[2] * (float)h;
	float a = m[5] * (float)M_PI / 180.0f;
	t.nx = sinf(a); t.ny = cosf(a);
	t.smax = fmaxf(sigma_of(m[0]), 0.0f);
	t.f0 = fmaxf(m[3], 0.0f); t.f1 = fmaxf(m[3], 0.0f) + fmaxf(m[4], 1e-3f);
	variable_blur(in, out, w, h, t.smax, tilt_sigma, &t);
}

/* ---- Iris ---- */

typedef struct { float cx, cy, rx, ry, sn, cs, exponent, feather, blur; } IrisCtx;

static float iris_sigma(const void *c, float x, float y) {
	const IrisCtx *p = c;
	float dx = x - p->cx, dy = y - p->cy;
	float u = (dx * p->cs + dy * p->sn) / p->rx, v = (-dx * p->sn + dy * p->cs) / p->ry;
	float e;
	if (fabsf(u) >= 1.0f || fabsf(v) >= 1.0f) e = INFINITY;
	else if (fabsf(p->exponent - 2.0f) < 1e-3f) e = sqrtf(u * u + v * v);
	else e = powf(powf(fabsf(u), p->exponent) + powf(fabsf(v), p->exponent), 1.0f / p->exponent);
	if (!isfinite(e)) e = INFINITY;
	return p->blur * fp_smoothstep(p->feather, 1.0f, e);
}

static void iris(const float *in, float *out, int w, int h, const float *m) {
	/* m: blur, x, y, radius x, radius y, angle, feather, roundness */
	float ss = short_side(w, h), a = isfinite(m[5]) ? m[5] * (float)M_PI / 180.0f : 0.0f;
	IrisCtx p = { m[1] * (float)w, m[2] * (float)h, fmaxf(m[3], 1e-3f) * ss, fmaxf(m[4], 1e-3f) * ss, sinf(a), cosf(a),
		2.0f + fp_clampf(m[7], 0.0f, 100.0f) / 100.0f * 6.0f, fp_clampf(m[6], 0.0f, 0.999f), sigma_of(m[0]) };
	variable_blur(in, out, w, h, p.blur, iris_sigma, &p);
}

/* ---- Field ---- */

typedef struct { int n; float pts[BLUR_FIELD_MAX_PINS][3]; } FieldCtx;

static float field_sigma(const void *c, float x, float y) {
	const FieldCtx *f = c;
	float ws = 0.0f, s = 0.0f;
	for (int i = 0; i < f->n; i++) {
		float wv = 1.0f / ((x - f->pts[i][0]) * (x - f->pts[i][0]) + (y - f->pts[i][1]) * (y - f->pts[i][1]) + 1.0f);
		ws += wv; s += wv * f->pts[i][2];
	}
	return s / ws;
}

static void field(const float *in, float *out, int w, int h, int npins, const float *pins) {
	FieldCtx f;
	f.n = fp_clampi(npins, 1, BLUR_FIELD_MAX_PINS);
	float smax = 0.0f;
	for (int i = 0; i < f.n; i++) {
		f.pts[i][0] = pins[i * 3] * (float)w; f.pts[i][1] = pins[i * 3 + 1] * (float)h;
		f.pts[i][2] = sigma_of(pins[i * 3 + 2]);
		smax = fmaxf(smax, f.pts[i][2]);
	}
	variable_blur(in, out, w, h, smax, field_sigma, &f);
}

/* fxutil.rs add_sample_premul: bilinear, pixel centres at .5, clamped to the buffer */
static void add_sample_premul(const float *in, int w, int h, float x, float y, float *acc) {
	if (!isfinite(x) || !isfinite(y)) return;
	float fx = fp_clampf(x - 0.5f, 0.0f, (float)(w - 1)), fy = fp_clampf(y - 0.5f, 0.0f, (float)(h - 1));
	int x0 = (int)floorf(fx), y0 = (int)floorf(fy);
	int x1 = x0 + 1 < w ? x0 + 1 : w - 1, y1 = y0 + 1 < h ? y0 + 1 : h - 1;
	float ax = fx - (float)x0, ay = fy - (float)y0;
	const int X[4] = { x0, x1, x0, x1 }, Y[4] = { y0, y0, y1, y1 };
	const float K[4] = { (1 - ax) * (1 - ay), ax * (1 - ay), (1 - ax) * ay, ax * ay };
	for (int t = 0; t < 4; t++) {
		if (K[t] <= 0.0f) continue;
		const float *p = in + ((size_t)Y[t] * w + X[t]) * 4;
		float a = p[3] * K[t];
		for (int c = 0; c < 3; c++) acc[c] += p[c] * a;
		acc[3] += a;
	}
}

static void unpremul(float *acc) {
	for (int c = 0; c < 3; c++) acc[c] = acc[3] > 1e-7f ? acc[c] / acc[3] : 0.0f;
}

/* ---- Spin ---- */

typedef struct {
	const float *in;
	float *out;
	int w, h, n;
	float ss;
	float pin[BLUR_SPIN_MAX_PINS][6];   /* x, y, radius x, radius y, angle, blur angle */
} SpinJob;

static bool spin_px(const SpinJob *j, const float *p, float fx, float fy, float *px) {
	float cx = p[0] * (float)j->w, cy = p[1] * (float)j->h;
	float ang = isfinite(p[4]) ? p[4] * (float)M_PI / 180.0f : 0.0f, sa = sinf(ang), ca = cosf(ang);
	float dx = fx - cx, dy = fy - cy;
	float u = (dx * ca + dy * sa) / (fmaxf(p[2], 1e-3f) * j->ss), v = (-dx * sa + dy * ca) / (fmaxf(p[3], 1e-3f) * j->ss);
	float e = sqrtf(u * u + v * v);
	if (!isfinite(e) || e >= 1.0f) return false;
	float theta = fp_clampf(p[5], 0.0f, 360.0f) * (float)M_PI / 180.0f;
	float rpx = fmaxf(e * fmaxf(p[2], p[3]) * j->ss, 0.0f);
	int m = isfinite(rpx) && isfinite(theta) ? fp_clampi((int)ceilf(theta * rpx / 2.0f), 2, 64) : 2;
	float acc[4] = { 0, 0, 0, 0 };
	for (int k = 0; k < m; k++) {   /* rotate in the ellipse's normalised space, then map back */
		float phi = theta * ((float)k / (float)(m - 1) - 0.5f), sp = sinf(phi), cp = cosf(phi);
		float ru = u * cp - v * sp, rv = u * sp + v * cp;
		float lu = ru * p[2] * j->ss, lv = rv * p[3] * j->ss;
		add_sample_premul(j->in, j->w, j->h, cx + lu * ca - lv * sa, cy + lu * sa + lv * ca, acc);
	}
	for (int c = 0; c < 4; c++) acc[c] /= (float)m;
	unpremul(acc);
	float kk = 1.0f - fp_smoothstep(0.85f, 1.0f, e);
	for (int c = 0; c < 4; c++) px[c] += (acc[c] - px[c]) * kk;
	return true;
}

static void spin_row(void *ctx, int y) {
	SpinJob *j = ctx;
	for (int x = 0; x < j->w; x++) {
		float *px = j->out + ((size_t)y * j->w + x) * 4;
		memcpy(px, j->in + ((size_t)y * j->w + x) * 4, 4 * sizeof(float));
		for (int i = 0; i < j->n; i++)
			if (spin_px(j, j->pin[i], (float)x + 0.5f, (float)y + 0.5f, px)) break;
	}
}

/* ---- Path ---- */

typedef struct {
	const float *in;
	float *out;
	int w, h, nseg;
	float seg[BLUR_PATH_MAX_POINTS][6];   /* ax, ay, bx, by, t0, t1 */
	float speed, taper;
} PathJob;

static void path_row(void *ctx, int y) {
	PathJob *j = ctx;
	for (int x = 0; x < j->w; x++) {
		float *px = j->out + ((size_t)y * j->w + x) * 4;
		memcpy(px, j->in + ((size_t)y * j->w + x) * 4, 4 * sizeof(float));
		float fx = (float)x + 0.5f, fy = (float)y + 0.5f, dx = 0, dy = 0, len = 0, ws = 0;
		for (int s = 0; s < j->nseg; s++) {
			const float *g = j->seg[s];
			float sx = g[2] - g[0], sy = g[3] - g[1], l2 = fmaxf(sx * sx + sy * sy, 1e-6f);
			float t = fp_clampf(((fx - g[0]) * sx + (fy - g[1]) * sy) / l2, 0.0f, 1.0f);
			float ex = fx - g[0] - sx * t, ey = fy - g[1] - sy * t;
			float wv = 1.0f / (ex * ex + ey * ey + 1.0f), l = sqrtf(l2), along = g[4] + (g[5] - g[4]) * t;
			dx += wv * sx / l; dy += wv * sy / l;
			len += wv * fabsf(j->speed) * (1.0f - fp_clampf(j->taper, 0.0f, 100.0f) / 100.0f * along);
			ws += wv;
		}
		float m = sqrtf(dx * dx + dy * dy);
		len /= ws;
		if (m < 1e-6f || len < 0.5f) continue;
		float ux = dx / m, uy = dy / m, acc[4] = { 0, 0, 0, 0 };
		int steps = fp_clampi((int)ceilf(len / 1.5f) + 1, 2, 64);   /* ~1.5 px apart */
		for (int k = 0; k < steps; k++) {
			float o = len * ((float)k / (float)(steps - 1) - 0.5f);
			add_sample_premul(j->in, j->w, j->h, fx + ux * o, fy + uy * o, acc);
		}
		for (int c = 0; c < 4; c++) acc[c] /= (float)steps;
		unpremul(acc);
		memcpy(px, acc, sizeof acc);
	}
}

void filter_blur_gallery_rgba(const float *in, float *out, int w, int h, int kind, const float m[8], int count,
	const float pins[25]) {
	if (w <= 0 || h <= 0) return;
	if (kind == BLUR_GALLERY_TILT) { tilt_shift(in, out, w, h, m); return; }
	if (kind == BLUR_GALLERY_IRIS) { iris(in, out, w, h, m); return; }
	if (kind == BLUR_GALLERY_FIELD) { field(in, out, w, h, count, pins); return; }
	if (kind == BLUR_GALLERY_SPIN) {
		SpinJob j;
		memset(&j, 0, sizeof j);
		j.in = in; j.out = out; j.w = w; j.h = h; j.ss = short_side(w, h);
		j.n = fp_clampi(count, 1, BLUR_SPIN_MAX_PINS);
		memcpy(j.pin, pins, sizeof(float) * 6 * (size_t)j.n);
		par_for(h, spin_row, &j);
		return;
	}
	PathJob j;   /* BLUR_GALLERY_PATH: one path of count points, m[0] speed, m[1] taper */
	memset(&j, 0, sizeof j);
	j.in = in; j.out = out; j.w = w; j.h = h; j.speed = m[0]; j.taper = m[1];
	int np = fp_clampi(count, 2, BLUR_PATH_MAX_POINTS);
	float total = 0.0f, run = 0.0f;
	for (int i = 0; i + 1 < np; i++)
		total += hypotf((pins[2 * i + 2] - pins[2 * i]) * (float)w, (pins[2 * i + 3] - pins[2 * i + 1]) * (float)h);
	total = fmaxf(total, 1e-3f);
	for (int i = 0; i + 1 < np; i++) {
		float *g = j.seg[j.nseg++];
		g[0] = pins[2 * i] * (float)w; g[1] = pins[2 * i + 1] * (float)h;
		g[2] = pins[2 * i + 2] * (float)w; g[3] = pins[2 * i + 3] * (float)h;
		float l = hypotf(g[2] - g[0], g[3] - g[1]);
		g[4] = run / total; g[5] = (run + l) / total;
		run += l;
	}
	par_for(h, path_row, &j);
}
