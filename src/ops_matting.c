/* Select and Mask / Refine Edge (PhotoCraft matting pipeline). */
#define PC_MEM_TAG MEM_SCRATCH
#include "ops.h"
#include "trace/trace.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
	const float *src;
	float *dst, *tmp;
	int w, h, r;
} MatBoxCtx;

static void box_f_row(void *ctx, int y) {
	MatBoxCtx *mc = (MatBoxCtx *)ctx;
	int w = mc->w, r = mc->r;
	float inv = 1.0f / (float)(2 * r + 1);
	const float *row = mc->src + (size_t)y * w;
	float *trow = mc->tmp + (size_t)y * w;
	float acc = row[0] * (float)(r + 1);
	for (int k = 1; k <= r; k++) acc += row[imin(k, w - 1)];
	for (int x = 0; x < w; x++) {
		trow[x] = acc * inv;
		acc += row[imin(x + r + 1, w - 1)] - row[imax(x - r, 0)];
	}
}

static void box_f_col_strip(void *ctx, int strip) {
	MatBoxCtx *mc = (MatBoxCtx *)ctx;
	int w = mc->w, h = mc->h, r = mc->r;
	float inv = 1.0f / (float)(2 * r + 1);
	int x0 = strip * 32, x1 = imin(x0 + 32, w);
	for (int x = x0; x < x1; x++) {
		float acc = mc->tmp[x] * (float)(r + 1);
		for (int k = 1; k <= r; k++) acc += mc->tmp[(size_t)imin(k, h - 1) * w + x];
		for (int y = 0; y < h; y++) {
			mc->dst[(size_t)y * w + x] = acc * inv;
			acc += mc->tmp[(size_t)imin(y + r + 1, h - 1) * w + x] - mc->tmp[(size_t)imax(y - r, 0) * w + x];
		}
	}
}

static void box_filter_f(const float *src, float *dst, float *tmp, int w, int h, int r) {
	if (r <= 0) { memcpy(dst, src, (size_t)w * h * sizeof(float)); return; }
	MatBoxCtx mc = { src, dst, tmp, w, h, r };
	par_for(h, box_f_row, &mc);
	par_for((w + 31) / 32, box_f_col_strip, &mc);
}

static void gauss_blur_f(float *buf, float *tmp, int w, int h, float sigma) {
	if (sigma <= 0.1f) return;
	int r = iclamp((int)ceilf(3.0f * sigma), 1, 64);
	float *ker = xmalloc((size_t)(2 * r + 1) * sizeof(float));
	float sum = 0.0f, inv2 = 1.0f / (2.0f * sigma * sigma);
	for (int i = -r; i <= r; i++) {
		ker[i + r] = expf(-(float)(i * i) * inv2);
		sum += ker[i + r];
	}
	for (int i = 0; i <= 2 * r; i++) ker[i] /= sum;
	for (int y = 0; y < h; y++) {
		const float *row = buf + (size_t)y * w;
		float *trow = tmp + (size_t)y * w;
		for (int x = 0; x < w; x++) {
			float s = 0.0f;
			for (int k = -r; k <= r; k++) s += row[iclamp(x + k, 0, w - 1)] * ker[k + r];
			trow[x] = s;
		}
	}
	for (int y = 0; y < h; y++) {
		for (int x = 0; x < w; x++) {
			float s = 0.0f;
			for (int k = -r; k <= r; k++) s += tmp[(size_t)iclamp(y + k, 0, h - 1) * w + x] * ker[k + r];
			buf[(size_t)y * w + x] = fclamp(s, 0.0f, 1.0f);
		}
	}
	xfree(ker);
}

static void guided_edge_band(const uint8_t *rgb, float *alpha, int w, int h, int rad, bool smart) {
	size_t n = (size_t)w * h;
	float *gray = xmalloc(n * sizeof(float));
	float *mean_i = xmalloc(n * sizeof(float));
	float *mean_p = xmalloc(n * sizeof(float));
	float *ii = xmalloc(n * sizeof(float));
	float *ip = xmalloc(n * sizeof(float));
	float *corr_ii = xmalloc(n * sizeof(float));
	float *corr_ip = xmalloc(n * sizeof(float));
	float *a = xmalloc(n * sizeof(float));
	float *b = xmalloc(n * sizeof(float));
	float *tmp = xmalloc(n * sizeof(float));
	for (size_t i = 0; i < n; i++) {
		float g = (0.299f * rgb[i * 4] + 0.587f * rgb[i * 4 + 1] + 0.114f * rgb[i * 4 + 2]) * (1.0f / 255.0f);
		gray[i] = g;
		ii[i] = g * g;
		ip[i] = g * alpha[i];
	}
	box_filter_f(gray, mean_i, tmp, w, h, rad);
	box_filter_f(alpha, mean_p, tmp, w, h, rad);
	box_filter_f(ii, corr_ii, tmp, w, h, rad);
	box_filter_f(ip, corr_ip, tmp, w, h, rad);
	for (size_t i = 0; i < n; i++) {
		float var_i = corr_ii[i] - mean_i[i] * mean_i[i];
		float cov_ip = corr_ip[i] - mean_i[i] * mean_p[i];
		a[i] = cov_ip / (var_i + 1e-4f);
		b[i] = mean_p[i] - a[i] * mean_i[i];
	}
	box_filter_f(a, corr_ii, tmp, w, h, rad);
	box_filter_f(b, corr_ip, tmp, w, h, rad);
	for (size_t i = 0; i < n; i++) {
		float mp = mean_p[i];
		float edge_w = 4.0f * mp * (1.0f - mp);
		if (smart) edge_w = fclamp(edge_w * 1.35f, 0.0f, 1.0f);
		if (edge_w > 0.01f) {
			float q = fclamp(corr_ii[i] * gray[i] + corr_ip[i], 0.0f, 1.0f);
			alpha[i] = alpha[i] * (1.0f - edge_w) + q * edge_w;
		}
	}
	xfree(gray); xfree(mean_i); xfree(mean_p); xfree(ii); xfree(ip);
	xfree(corr_ii); xfree(corr_ip); xfree(a); xfree(b); xfree(tmp);
}

void ops_refine_mask(const uint8_t *guide_rgba, float *alpha, int w, int h, const RefineParams *p) {
	PC_ZONE_BEGIN("ops.refine_mask", CAT_CPU);
	if (!alpha || !p || w <= 0 || h <= 0) { PC_ZONE_END(); return; }
	size_t n = (size_t)w * h;
	if (p->radius > 0.0f && guide_rgba) {
		int r = iclamp((int)ceilf(p->radius), 1, 64);
		guided_edge_band(guide_rgba, alpha, w, h, r, p->smart_radius);
	}
	float *tmp = xmalloc(n * sizeof(float));
	if (p->smooth > 0.0f) gauss_blur_f(alpha, tmp, w, h, fclamp(p->smooth, 0.0f, 100.0f) / 100.0f * 4.0f);
	if (p->feather > 0.0f) gauss_blur_f(alpha, tmp, w, h, fmax2(0.0f, p->feather) * 0.5f);
	xfree(tmp);
	if (p->contrast > 0.0f) {
		float c = fclamp(p->contrast, 0.0f, 100.0f) / 100.0f;
		float gain = 1.0f + c * 9.0f;
		for (size_t i = 0; i < n; i++)
			alpha[i] = fclamp(0.5f + (alpha[i] - 0.5f) * gain, 0.0f, 1.0f);
	}
	if (fabsf(p->shift_edge) > 0.01f) {
		float s = fclamp(p->shift_edge, -100.0f, 100.0f) / 100.0f;
		float mul = powf(49.0f, s);
		for (size_t i = 0; i < n; i++) {
			float a = alpha[i];
			if (a > 0.0f && a < 1.0f)
				alpha[i] = fclamp((a * mul) / ((1.0f - a) + a * mul), 0.0f, 1.0f);
		}
	}
	PC_ZONE_END();
}

void ops_decontaminate_rgba(uint8_t *rgba, const float *alpha, int w, int h, float amount_pct) {
	float amt = fclamp(amount_pct, 0.0f, 100.0f) * 0.01f;
	if (!rgba || !alpha || amt <= 0.0f) return;
	uint8_t *orig = xmalloc((size_t)w * h * 4);
	memcpy(orig, rgba, (size_t)w * h * 4);
	for (int y = 0; y < h; y++) {
		for (int x = 0; x < w; x++) {
			size_t i = (size_t)y * w + x;
			float a = alpha[i];
			if (a <= 0.01f || a >= 0.98f) continue;
			float sr = 0, sg = 0, sb = 0, sw = 0;
			for (int dy = -6; dy <= 6; dy++) {
				int yy = y + dy;
				if ((unsigned)yy >= (unsigned)h) continue;
				for (int dx = -6; dx <= 6; dx++) {
					int xx = x + dx;
					if ((unsigned)xx >= (unsigned)w) continue;
					size_t j = (size_t)yy * w + xx;
					if (alpha[j] < 0.95f) continue;
					float wgt = 1.0f / (1.0f + (float)(dx * dx + dy * dy));
					sr += orig[j * 4 + 0] * wgt;
					sg += orig[j * 4 + 1] * wgt;
					sb += orig[j * 4 + 2] * wgt;
					sw += wgt;
				}
			}
			if (sw > 0.0f) {
				float blend = amt * (1.0f - a);
				for (int c = 0; c < 3; c++) {
					float fg = (c == 0 ? sr : c == 1 ? sg : sb) / sw;
					float v = orig[i * 4 + c] * (1.0f - blend) + fg * blend;
					rgba[i * 4 + c] = (uint8_t)iclamp((int)lroundf(v), 0, 255);
				}
			}
		}
	}
	xfree(orig);
}
