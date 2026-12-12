/* Retouch & gradient-domain kernels (port of photocraft-algo poisson.rs + retouch.rs). */
#define PC_MEM_TAG MEM_STROKE
#include "paint.h"
#include "color.h"
#include "trace/trace.h"
#include <math.h>
#include <string.h>

#define POISSON_TOL 2e-5f
#define FINE_ITERS 30
#define FINE_OMEGA 1.7f

static void sor_solve(int w, int h, const uint8_t *unknown, float *v, int max_iter, float omega) {
	int n = w * h, count = 0;
	for (int i = 0; i < n; i++) if (unknown[i]) count++;
	if (!count) return;
	uint32_t *idx = xmalloc((size_t)count * sizeof(uint32_t));
	uint8_t *mask = xmalloc((size_t)count);
	int k = 0;
	for (int y = 0; y < h; y++) {
		for (int x = 0; x < w; x++) {
			int i = y * w + x;
			if (!unknown[i]) continue;
			idx[k] = (uint32_t)i;
			mask[k] = (uint8_t)((x > 0) | ((x + 1 < w) << 1) | ((y > 0) << 2) | ((y + 1 < h) << 3));
			k++;
		}
	}
	for (int it = 0; it < max_iter; it++) {
		float max_d = 0.0f;
		for (int c = 0; c < count; c++) {
			int i = (int)idx[c];
			uint8_t m = mask[c];
			float s, nb;
			if (m == 0x0F) {
				s = v[i - 1] + v[i + 1] + v[i - w] + v[i + w];
				nb = 4.0f;
			} else {
				s = 0.0f; nb = 0.0f;
				if (m & 1) { s += v[i - 1]; nb += 1.0f; }
				if (m & 2) { s += v[i + 1]; nb += 1.0f; }
				if (m & 4) { s += v[i - w]; nb += 1.0f; }
				if (m & 8) { s += v[i + w]; nb += 1.0f; }
				if (nb == 0.0f) continue;
			}
			float d = omega * (s / nb - v[i]);
			v[i] += d;
			float ad = fabsf(d);
			if (ad > max_d) max_d = ad;
		}
		if (max_d < POISSON_TOL) break;
	}
	xfree(idx);
	xfree(mask);
}

static void solve_rec(int w, int h, const uint8_t *unknown, float *v, int depth) {
	int n = w * h, n_unknown = 0, n_known = 0;
	double sum_known = 0.0;
	for (int i = 0; i < n; i++) {
		if (unknown[i]) n_unknown++;
		else { sum_known += v[i]; n_known++; }
	}
	if (n_unknown == 0 || n_known == 0) return;
	if (w >= 8 && h >= 8 && n_unknown > 64 && depth < 16) {
		int cw = (w + 1) / 2, ch = (h + 1) / 2;
		uint8_t *cu = xmalloc((size_t)cw * ch);
		float *cv = xcalloc((size_t)cw * ch, sizeof(float));
		memset(cu, 1, (size_t)cw * ch);
		for (int cy = 0; cy < ch; cy++) {
			for (int cx = 0; cx < cw; cx++) {
				float s = 0.0f; int cnt = 0;
				for (int dy = 0; dy < 2; dy++) {
					for (int dx = 0; dx < 2; dx++) {
						int x = cx * 2 + dx, y = cy * 2 + dy;
						if (x < w && y < h && !unknown[y * w + x]) { s += v[y * w + x]; cnt++; }
					}
				}
				if (cnt > 0) { cu[cy * cw + cx] = 0; cv[cy * cw + cx] = s / (float)cnt; }
			}
		}
		solve_rec(cw, ch, cu, cv, depth + 1);
		for (int y = 0; y < h; y++) {
			float fy = fclamp(((float)y + 0.5f) * 0.5f - 0.5f, 0.0f, (float)(ch - 1));
			int y0 = (int)floorf(fy), y1 = imin(y0 + 1, ch - 1);
			float ty = fy - (float)y0;
			for (int x = 0; x < w; x++) {
				if (!unknown[y * w + x]) continue;
				float fx = fclamp(((float)x + 0.5f) * 0.5f - 0.5f, 0.0f, (float)(cw - 1));
				int x0 = (int)floorf(fx), x1 = imin(x0 + 1, cw - 1);
				float tx = fx - (float)x0;
				float a = cv[y0 * cw + x0] + (cv[y0 * cw + x1] - cv[y0 * cw + x0]) * tx;
				float b = cv[y1 * cw + x0] + (cv[y1 * cw + x1] - cv[y1 * cw + x0]) * tx;
				v[y * w + x] = a + (b - a) * ty;
			}
		}
		xfree(cu);
		xfree(cv);
		sor_solve(w, h, unknown, v, FINE_ITERS, FINE_OMEGA);
	} else {
		float mean = (float)(sum_known / (double)n_known);
		for (int i = 0; i < n; i++) if (unknown[i]) v[i] = mean;
		sor_solve(w, h, unknown, v, 2000, 1.85f);
	}
}

void poisson_solve_membrane(int w, int h, const uint8_t *unknown, float *v) {
	if (w <= 0 || h <= 0 || !unknown || !v) return;
	solve_rec(w, h, unknown, v, 0);
}

void poisson_seamless_clone(int w, int h, int ch, const float *src, const float *dst, const uint8_t *mask, float *out) {
	if (w <= 0 || h <= 0 || ch <= 0 || !src || !dst || !mask || !out) return;
	PC_ZONE_BEGIN("paint.poisson_clone", CAT_CPU);
	int n = w * h;
	float *hv = xmalloc((size_t)n * sizeof(float));
	memcpy(out, dst, (size_t)n * (size_t)ch * sizeof(float));
	for (int c = 0; c < ch; c++) {
		for (int i = 0; i < n; i++)
			hv[i] = mask[i] ? 0.0f : (dst[i * ch + c] - src[i * ch + c]);
		poisson_solve_membrane(w, h, mask, hv);
		for (int i = 0; i < n; i++)
			if (mask[i]) out[i * ch + c] = src[i * ch + c] + hv[i];
	}
	xfree(hv);
	PC_ZONE_END();
}

void poisson_membrane_fill(int w, int h, int ch, const float *img, const uint8_t *hole, float *out) {
	if (w <= 0 || h <= 0 || ch <= 0 || !img || !hole || !out) return;
	PC_ZONE_BEGIN("paint.poisson_fill", CAT_CPU);
	int n = w * h;
	float *v = xmalloc((size_t)n * sizeof(float));
	for (int c = 0; c < ch; c++) {
		for (int i = 0; i < n; i++) v[i] = hole[i] ? 0.0f : img[i * ch + c];
		poisson_solve_membrane(w, h, hole, v);
		for (int i = 0; i < n; i++) out[i * ch + c] = v[i];
	}
	xfree(v);
	PC_ZONE_END();
}

static inline float rgb_luma(const float c[3]) {
	return 0.299f * c[0] + 0.587f * c[1] + 0.114f * c[2];
}

static float tone_curve(float v, float e, ToneRange range, bool burn) {
	v = fmax2(v, 0.0f);
	e = fclamp(e, 0.0f, 1.0f);
	float vc = fmin2(v, 1.0f);
	if (range == TONE_MIDTONES) {
		float w = fclamp(4.0f * v * (1.0f - v), 0.0f, 1.0f);
		float p = burn ? powf(vc, 1.0f + e) : powf(vc, 1.0f / (1.0f + e));
		return v + w * (p - v);
	} else if (range == TONE_SHADOWS) {
		float w = (1.0f - vc) * (1.0f - vc);
		return burn ? (v - e * w * v) : (v + e * w * (1.0f - vc));
	} else {
		float w = vc * vc;
		return burn ? (v - e * w * v) : (v + e * w * (1.0f - vc));
	}
}

static void compress_gamut(const float c[3], float l, float out[3]) {
	l = fclamp(l, 0.0f, 1.0f);
	float lo = fmin2(c[0], fmin2(c[1], c[2]));
	float hi = fmax2(c[0], fmax2(c[1], c[2]));
	float t = 1.0f;
	if (hi > 1.0f && hi - l > 1e-9f) t = fmin2(t, (1.0f - l) / (hi - l));
	if (lo < 0.0f && l - lo > 1e-9f) t = fmin2(t, l / (l - lo));
	for (int k = 0; k < 3; k++) out[k] = l + (c[k] - l) * t;
}

void retouch_dodge_burn(const float c[3], float e, ToneRange range, bool burn, bool protect_tones, float out[3]) {
	if (e <= 0.0f) { memcpy(out, c, 3 * sizeof(float)); return; }
	if (protect_tones) {
		float l = rgb_luma(c);
		float nl = tone_curve(l, e, range, burn);
		float sc[3];
		if (l > 1e-6f) {
			float r = nl / l;
			sc[0] = c[0] * r; sc[1] = c[1] * r; sc[2] = c[2] * r;
		} else {
			sc[0] = sc[1] = sc[2] = nl;
		}
		compress_gamut(sc, nl, out);
	} else {
		for (int k = 0; k < 3; k++) out[k] = fclamp(tone_curve(c[k], e, range, burn), 0.0f, 1.0f);
	}
}

void retouch_sponge(const float c[3], float amount, bool saturate, bool vibrance, float out[3]) {
	float a = fclamp(amount, 0.0f, 1.0f);
	if (a <= 0.0f) { memcpy(out, c, 3 * sizeof(float)); return; }
	float lo = fmin2(c[0], fmin2(c[1], c[2]));
	float hi = fmax2(c[0], fmax2(c[1], c[2]));
	float s = hi <= 1e-6f ? 0.0f : fclamp((hi - lo) / hi, 0.0f, 1.0f);
	if (vibrance) a *= saturate ? (1.0f - s) : (0.25f + 0.75f * s);
	float l = rgb_luma(c);
	float k = saturate ? (1.0f + a) : (1.0f - a);
	float sc[3] = { l + (c[0] - l) * k, l + (c[1] - l) * k, l + (c[2] - l) * k };
	compress_gamut(sc, l, out);
}

void retouch_local_blur(const float *data, int w, int h, int x0, int y0, int x1, int y1, float sigma, float *out) {
	int ow = x1 - x0, oh = y1 - y0;
	if (ow <= 0 || oh <= 0) return;
	int r = imax(1, (int)ceilf(sigma * 3.0f));
	int ks_len = 2 * r + 1;
	float *kern = xmalloc((size_t)ks_len * sizeof(float));
	float ksum = 0.0f, denom = fmax2(2.0f * sigma * sigma, 1e-6f);
	for (int i = -r; i <= r; i++) {
		float v = expf(-(float)(i * i) / denom);
		kern[i + r] = v; ksum += v;
	}
	for (int i = 0; i < ks_len; i++) kern[i] /= ksum;
	int th = oh + 2 * r;
	float *tmp = xcalloc((size_t)ow * th * 4, sizeof(float));
	float *row = xmalloc((size_t)(ow + 2 * r) * 4 * sizeof(float));
	for (int ty = 0; ty < th; ty++) {
		int y = iclamp(y0 + ty - r, 0, h - 1);
		for (int rx = 0; rx < ow + 2 * r; rx++) {
			int x = iclamp(x0 + rx - r, 0, w - 1);
			const float *sp = data + ((size_t)y * w + x) * 4;
			float a = sp[3], *dp = row + (size_t)rx * 4;
			dp[0] = sp[0] * a; dp[1] = sp[1] * a; dp[2] = sp[2] * a; dp[3] = a;
		}
		float *dst = tmp + (size_t)ty * ow * 4;
		for (int i = 0; i < ks_len; i++) {
			float kv = kern[i];
			const float *src = row + (size_t)i * 4;
			for (int j = 0; j < ow * 4; j++) dst[j] += src[j] * kv;
		}
	}
	memset(out, 0, (size_t)ow * oh * 4 * sizeof(float));
	for (int oy = 0; oy < oh; oy++) {
		float *dst = out + (size_t)oy * ow * 4;
		for (int i = 0; i < ks_len; i++) {
			float kv = kern[i];
			const float *src = tmp + (size_t)(oy + i) * ow * 4;
			for (int j = 0; j < ow * 4; j++) dst[j] += src[j] * kv;
		}
		const float *orig_row = data + ((size_t)(y0 + oy) * w + x0) * 4;
		for (int ox = 0; ox < ow; ox++) {
			float *dp = dst + ox * 4;
			float av = dp[3];
			for (int c = 0; c < 3; c++)
				dp[c] = av > 1e-6f ? fclamp(dp[c] / av, 0.0f, 1.0f) : orig_row[ox * 4 + c];
			dp[3] = fclamp(av, 0.0f, 1.0f);
		}
	}
	xfree(row);
	xfree(tmp);
	xfree(kern);
}

void retouch_local_sharpen(const float *data, int w, int h, int x0, int y0, int x1, int y1, float amount, bool protect_detail, float *out) {
	int ow = x1 - x0, oh = y1 - y0;
	if (ow <= 0 || oh <= 0) return;
	float *blur = xmalloc((size_t)ow * oh * 4 * sizeof(float));
	retouch_local_blur(data, w, h, x0, y0, x1, y1, 1.0f, blur);
	for (int oy = 0; oy < oh; oy++) {
		int y = y0 + oy;
		for (int ox = 0; ox < ow; ox++) {
			int x = x0 + ox;
			const float *sp = data + ((size_t)y * w + x) * 4;
			const float *bp = blur + ((size_t)oy * ow + ox) * 4;
			float *dp = out + ((size_t)oy * ow + ox) * 4;
			for (int c = 0; c < 3; c++) {
				float v = sp[c], s = v + amount * (v - bp[c]);
				if (protect_detail) {
					float lo = v, hi = v;
					for (int dy = -1; dy <= 1; dy++) {
						int ny = iclamp(y + dy, 0, h - 1);
						for (int dx = -1; dx <= 1; dx++) {
							int nx = iclamp(x + dx, 0, w - 1);
							float nv = data[((size_t)ny * w + nx) * 4 + c];
							if (nv < lo) lo = nv;
							if (nv > hi) hi = nv;
						}
					}
					s = fclamp(s, lo, hi);
				}
				dp[c] = fclamp(s, 0.0f, 1.0f);
			}
			dp[3] = sp[3];
		}
	}
	xfree(blur);
}

float paint_dab_reach(float diameter, float hardness) {
	float radius = fmax2(diameter * 0.5f, 0.25f), core = 0.0f, shoulder = 0.0f;
	tip_shape(radius, hardness, &core, &shoulder);
	return core + 2.6f * shoulder + 0.5f;
}

float paint_dab_coverage(float dx, float dy, float diameter, float hardness, float roundness, float cos_a, float sin_a, bool ellip) {
	float radius = fmax2(diameter * 0.5f, 0.25f);
	float rnd = roundness > 0.0f ? fclamp(roundness, 0.01f, 1.0f) : 1.0f;
	float inv_rnd = 1.0f / rnd;
	if (radius < 3.0f) {
		static const float SUB[4] = { -0.375f, -0.125f, 0.125f, 0.375f };
		float sum = 0.0f;
		for (int sy = 0; sy < 4; sy++)
			for (int sx = 0; sx < 4; sx++) {
				float ddx = dx + SUB[sx], ddy = dy + SUB[sy];
				float dist = ellip ? hypotf(ddx * cos_a - ddy * sin_a, (ddx * sin_a + ddy * cos_a) * inv_rnd) : sqrtf(ddx * ddx + ddy * ddy);
				sum += tip_coverage(dist, radius, hardness);
			}
		return sum * (1.0f / 16.0f);
	}
	float dist = ellip ? hypotf(dx * cos_a - dy * sin_a, (dx * sin_a + dy * cos_a) * inv_rnd) : sqrtf(dx * dx + dy * dy);
	return tip_coverage(dist, radius, hardness);
}

void paint_mix_premul(float *dst, const float *src, float k) {
	float da = dst[3], sa = src[3], oa = da + (sa - da) * k;
	for (int c = 0; c < 3; c++) {
		dst[c] = oa > 1e-6f ? (dst[c] * da + (src[c] * sa - dst[c] * da) * k) / oa : (dst[c] + (src[c] - dst[c]) * k);
	}
	dst[3] = oa;
}
