/* Oil Paint: port of PhotoCraft crates/algo/src/oil.rs (+ oil/round.rs). The structure tensor of
 * the luminance gives a stroke direction field; a line integral convolution smears colour along
 * it, the same convolution of white noise makes the bristle streaks, and the smoothed luminance
 * plus the streaks form a height map lit by a directional light. RGBA straight float in and out,
 * whole image as the window; the tensor and the convolution run as par_for over rows. */
#define PC_MEM_TAG MEM_SCRATCH
#include "filters.h"
#include "filters_port.h"
#include <math.h>
#include <string.h>

static float stroke_len(float stylization) { return 1.5f + fp_clampf(stylization, 0.1f, 10.0f) * 2.0f; }
static float tensor_sigma(float scale) { return 0.8f + fp_clampf(scale, 0.1f, 10.0f) * 0.6f; }

/* oil/round.rs: f32::round (half away from zero) as an integer, the sum taken in double */
static int round_i32(float v) {
	double d = (double)v;
	if (d != d) return 0;
	d += d < 0.0 ? -0.5 : 0.5;
	return d >= 2147483647.0 ? 2147483647 : d <= -2147483648.0 ? (-2147483647 - 1) : (int)d;
}

static int round_index(float v, int n) {
	int r = round_i32(v);
	return r < 0 ? 0 : r > n - 1 ? n - 1 : r;
}

typedef struct {
	const float *in;
	int w, h;
	const float *p;      /* premultiplied, cleaned colour, 4 per pixel */
	const float *lum;
	float *efg;          /* structure tensor E, F, G */
	float *tan;          /* stroke direction, 2 per pixel */
	float *col;          /* convolved premultiplied colour */
	float *bristle;
	float len, hstep;
	int steps;
	float *out;
	float light[3], half[3], amp, shine, flat_spec;
	bool lighting;
} OilJob;

static void tensor_row(void *ctx, int y) {
	OilJob *j = ctx;
	const int ww = j->w;
	if (y < 1 || y >= j->h - 1) return;
	for (int x = 1; x < ww - 1; x++) {
#define L(dx, dy) j->lum[(size_t)(y + (dy)) * ww + (x + (dx))]
		float gx = (L(1, -1) + 2.0f * L(1, 0) + L(1, 1)) - (L(-1, -1) + 2.0f * L(-1, 0) + L(-1, 1));
		float gy = (L(-1, 1) + 2.0f * L(0, 1) + L(1, 1)) - (L(-1, -1) + 2.0f * L(0, -1) + L(1, -1));
#undef L
		float *o = j->efg + ((size_t)y * ww + x) * 3;
		o[0] = gx * gx; o[1] = gx * gy; o[2] = gy * gy;
	}
}

/* Stroke direction = the tensor's minor eigenvector (along edges); flat areas stroke diagonally. */
static void tangent_row(void *ctx, int y) {
	OilJob *j = ctx;
	for (int x = 0; x < j->w; x++) {
		size_t i = (size_t)y * j->w + x;
		const float *t = j->efg + i * 3;
		float e = t[0], f = t[1], g = t[2];
		float l1 = 0.5f * (e + g + sqrtf((e - g) * (e - g) + 4.0f * f * f));
		float tx = l1 - e, ty = -f;
		float m = sqrtf(tx * tx + ty * ty);
		if (m < 1e-6f || (l1 - (e + g - l1)) < 1e-6f) { j->tan[i * 2] = 0.70710678f; j->tan[i * 2 + 1] = 0.70710678f; }
		else { j->tan[i * 2] = tx / m; j->tan[i * 2 + 1] = ty / m; }
	}
}

static void sample(const OilJob *j, float x, float y, float *acc, float k) {
	const int ww = j->w, wh = j->h;
	x = fp_clampf(x, 0.0f, (float)(ww - 1));
	y = fp_clampf(y, 0.0f, (float)(wh - 1));
	int x0 = (int)x, y0 = (int)y;
	int x1 = x0 + 1 < ww ? x0 + 1 : ww - 1, y1 = y0 + 1 < wh ? y0 + 1 : wh - 1;
	float ax = x - (float)x0, ay = y - (float)y0;
	float w00 = (1 - ax) * (1 - ay) * k, w10 = ax * (1 - ay) * k, w01 = (1 - ax) * ay * k, w11 = ax * ay * k;
	const float *p00 = j->p + ((size_t)y0 * ww + x0) * 4, *p10 = j->p + ((size_t)y0 * ww + x1) * 4;
	const float *p01 = j->p + ((size_t)y1 * ww + x0) * 4, *p11 = j->p + ((size_t)y1 * ww + x1) * 4;
	for (int c = 0; c < 4; c++) acc[c] += p00[c] * w00 + p10[c] * w10 + p01[c] * w01 + p11[c] * w11;
}

/* Step 5: line integral convolution of colour and of the bristle noise. */
static void lic_row(void *ctx, int y) {
	OilJob *j = ctx;
	const int ww = j->w, wh = j->h;
	for (int x = 0; x < ww; x++) {
		float dx = (float)x, dy = (float)y, acc[4] = { 0, 0, 0, 0 };
		float wsum = 1.0f, nsum = fp_hash01(x, y, 71, 0);
		sample(j, dx, dy, acc, 1.0f);
		for (int d = 0; d < 2; d++) {
			float dir = d ? -1.0f : 1.0f, qx = dx, qy = dy, px = 0.0f, py = 0.0f;
			for (int k = 1; k <= j->steps; k++) {
				size_t ti = (size_t)round_index(qy, wh) * ww + round_index(qx, ww);
				float tx = j->tan[ti * 2], ty = j->tan[ti * 2 + 1];
				if (k == 1) { tx *= dir; ty *= dir; }
				else if (tx * px + ty * py < 0.0f) { tx = -tx; ty = -ty; }
				px = tx; py = ty;
				qx += tx * j->hstep; qy += ty * j->hstep;
				float wk = 1.0f - (float)k / (float)(j->steps + 1);
				sample(j, qx, qy, acc, wk);
				wsum += wk;
				nsum += wk * fp_hash01(round_i32(qx), round_i32(qy), 71, 0);
			}
		}
		size_t o = (size_t)y * ww + x;
		for (int c = 0; c < 4; c++) j->col[o * 4 + c] = acc[c] / wsum;
		j->bristle[o] = nsum / wsum - 0.5f;
	}
}

static float height(const OilJob *j, int x, int y) {
	size_t o = (size_t)y * j->w + x;
	const float *c = j->col + o * 4;
	return (c[0] + c[1] + c[2]) / 3.0f * 2.0f + j->bristle[o] * j->amp * 6.0f;
}

/* Step 6: unpremultiply, keep the layer's own alpha, light the relief. */
static void shade_row(void *ctx, int y) {
	OilJob *j = ctx;
	const int rw = j->w, rh = j->h;
	for (int x = 0; x < rw; x++) {
		size_t o = (size_t)y * rw + x;
		float px[4];
		memcpy(px, j->col + o * 4, sizeof px);
		for (int c = 0; c < 3; c++) px[c] = px[3] > 1e-7f ? px[c] / px[3] : 0.0f;
		px[3] = j->in[o * 4 + 3];
		if (j->lighting) {
			float hx = height(j, x + 1 < rw ? x + 1 : rw - 1, y) - height(j, x > 0 ? x - 1 : 0, y);
			float hy = height(j, x, y + 1 < rh ? y + 1 : rh - 1) - height(j, x, y > 0 ? y - 1 : 0);
			float nv[3] = { -hx * 0.5f, -hy * 0.5f, 1.0f };
			float m = sqrtf(nv[0] * nv[0] + nv[1] * nv[1] + 1.0f);
			float ndl = (nv[0] * j->light[0] + nv[1] * j->light[1] + nv[2] * j->light[2]) / m;
			float ndh = fmaxf(0.0f, (nv[0] * j->half[0] + nv[1] * j->half[1] + nv[2] * j->half[2]) / m);
			float shade = 1.0f + (ndl - j->light[2]) * 1.2f;
			float spec = j->shine * fmaxf(0.0f, powf(ndh, 40.0f) - j->flat_spec) * 0.8f;
			for (int c = 0; c < 3; c++) px[c] = px[c] * shade + spec;
		}
		for (int c = 0; c < 4; c++) j->out[o * 4 + c] = fp_clampf(px[c], 0.0f, 1.0f);
	}
}

static void premul_row(void *ctx, int y) {
	OilJob *j = ctx;
	float *p = (float *)j->p;
	for (int x = 0; x < j->w; x++) {
		size_t o = (size_t)y * j->w + x;
		const float *s = j->in + o * 4;
		for (int c = 0; c < 3; c++) p[o * 4 + c] = s[c] * s[3];
		p[o * 4 + 3] = s[3];
	}
}

static void lum_row(void *ctx, int y) {
	OilJob *j = ctx;
	float *lum = (float *)j->lum;
	for (int x = 0; x < j->w; x++) {
		size_t o = (size_t)y * j->w + x;
		lum[o] = (j->p[o * 4] + j->p[o * 4 + 1] + j->p[o * 4 + 2]) / 3.0f;
	}
}

void filter_oil_paint_rgba(const float *in, float *out, int w, int h, float stylization, float cleanliness,
	float scale, float bristle, bool lighting, float angle_deg, float shine) {
	if (w <= 0 || h <= 0) return;
	size_t n = (size_t)w * h;
	OilJob j;
	memset(&j, 0, sizeof j);
	j.in = in; j.w = w; j.h = h; j.out = out; j.lighting = lighting;
	float *p = xmalloc(n * 4 * sizeof(float)), *lum = xmalloc(n * sizeof(float));
	j.p = p; j.lum = lum;
	par_for(h, premul_row, &j);                                     /* 1. premultiplied, cleaned */
	fp_gauss_blur_n(p, (size_t)w, (size_t)h, 4, fp_clampf(cleanliness, 0.0f, 10.0f) * 0.25f);
	par_for(h, lum_row, &j);                                        /* 2. intensity */
	j.efg = xcalloc(n * 3, sizeof(float));                          /* 3. smoothed tensor */
	par_for(h, tensor_row, &j);
	fp_gauss_blur_n(j.efg, (size_t)w, (size_t)h, 3, tensor_sigma(scale));
	j.tan = xmalloc(n * 2 * sizeof(float));                         /* 4. stroke direction */
	par_for(h, tangent_row, &j);
	xfree(j.efg);
	j.len = stroke_len(stylization);                                /* 5. convolution */
	j.hstep = fmaxf(j.len / 10.0f, 1.0f);
	j.steps = (int)ceilf(j.len / j.hstep);
	j.col = xmalloc(n * 4 * sizeof(float));
	j.bristle = xmalloc(n * sizeof(float));
	par_for(h, lic_row, &j);
	float a = angle_deg * (float)M_PI / 180.0f, elev = 45.0f * (float)M_PI / 180.0f; /* 6. relief */
	j.light[0] = cosf(a) * cosf(elev); j.light[1] = -sinf(a) * cosf(elev); j.light[2] = sinf(elev);
	float hv[3] = { j.light[0], j.light[1], j.light[2] + 1.0f };
	float hm = sqrtf(hv[0] * hv[0] + hv[1] * hv[1] + hv[2] * hv[2]);
	for (int c = 0; c < 3; c++) j.half[c] = hv[c] / hm;
	j.amp = fp_clampf(bristle, 0.0f, 10.0f) / 10.0f;
	j.shine = fp_clampf(shine, 0.0f, 10.0f) / 10.0f;
	j.flat_spec = powf(j.half[2], 40.0f);
	par_for(h, shade_row, &j);
	xfree(p); xfree(lum); xfree(j.tan); xfree(j.col); xfree(j.bristle);
}
