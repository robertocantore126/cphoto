/* Copy Color Grade (Lab transfer), Match Palette (k-means++ Lab palette), and Lab CDF Histogram Match. */
#define PC_MEM_TAG MEM_SCRATCH
#include "ops.h"
#include "color.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static float srgb_lin(float c) { return c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f); }
static float lin_srgb(float c) { return c <= 0.0031308f ? 12.92f * c : 1.055f * powf(fmaxf(c, 0.0f), 1.0f / 2.4f) - 0.055f; }

static void srgb_to_lab(const float rgb[3], float lab[3]) {
	static const float M[3][3] = {
		{ 0.436074f, 0.385064f, 0.143080f },
		{ 0.222504f, 0.716878f, 0.060618f },
		{ 0.013932f, 0.097104f, 0.714173f }
	};
	static const float D50[3] = { 0.96422f, 1.0f, 0.82521f };
	float lin[3] = { srgb_lin(fmaxf(rgb[0], 0.0f)), srgb_lin(fmaxf(rgb[1], 0.0f)), srgb_lin(fmaxf(rgb[2], 0.0f)) };
	float f[3];
	const float eps = (6.0f / 29.0f) * (6.0f / 29.0f) * (6.0f / 29.0f);
	const float k3 = 3.0f * (6.0f / 29.0f) * (6.0f / 29.0f);
	for (int i = 0; i < 3; i++) {
		float t = (M[i][0] * lin[0] + M[i][1] * lin[1] + M[i][2] * lin[2]) / D50[i];
		f[i] = t > eps ? cbrtf(t) : t / k3 + 4.0f / 29.0f;
	}
	lab[0] = 116.0f * f[1] - 16.0f;
	lab[1] = 500.0f * (f[0] - f[1]);
	lab[2] = 200.0f * (f[1] - f[2]);
}

static void lab_to_srgb(const float lab[3], float rgb[3]) {
	static const float M[3][3] = {
		{  3.133856f, -1.616867f, -0.490615f },
		{ -0.978768f,  1.916142f,  0.033454f },
		{  0.071945f, -0.228991f,  1.405243f }
	};
	static const float D50[3] = { 0.96422f, 1.0f, 0.82521f };
	const float k3 = 3.0f * (6.0f / 29.0f) * (6.0f / 29.0f);
	float fy = (lab[0] + 16.0f) / 116.0f, fx = fy + lab[1] / 500.0f, fz = fy - lab[2] / 200.0f;
	float f[3] = { fx, fy, fz }, xyz[3];
	for (int i = 0; i < 3; i++) {
		float t = f[i];
		xyz[i] = (t > 6.0f / 29.0f ? t * t * t : k3 * (t - 4.0f / 29.0f)) * D50[i];
	}
	for (int i = 0; i < 3; i++)
		rgb[i] = fclamp(lin_srgb(M[i][0] * xyz[0] + M[i][1] * xyz[1] + M[i][2] * xyz[2]), 0.0f, 1.0f);
}

static int lab_to_bin(int ch, float v) {
	float norm = (ch == 0) ? (v / 100.0f) : ((v + 128.0f) / 255.0f);
	return iclamp((int)(norm * 255.0f + 0.5f), 0, 255);
}

static float bin_to_lab(int ch, float bin) {
	float norm = bin / 255.0f;
	return (ch == 0) ? (norm * 100.0f) : (norm * 255.0f - 128.0f);
}

static float cdf_invert(const float cdf[256], float p) {
	int lo = 0, hi = 255;
	while (lo < hi) {
		int mid = (lo + hi) >> 1;
		if (cdf[mid] < p) lo = mid + 1;
		else hi = mid;
	}
	if (lo > 0 && cdf[lo] > cdf[lo - 1]) {
		float t = (p - cdf[lo - 1]) / (cdf[lo] - cdf[lo - 1]);
		return (float)(lo - 1) + fclamp(t, 0.0f, 1.0f);
	}
	return (float)lo;
}

static void extract_palette_kmeans(const float *samples_lab, int ns, ColorGrade *out) {
	int K = imin(COLOR_GRADE_PALETTE_MAX, ns);
	if (K <= 0) { out->npalette = 0; return; }
	float cen[COLOR_GRADE_PALETTE_MAX][3];
	/* Deterministic farthest-point seeding (k-means++ style without RNG jitter) */
	memcpy(cen[0], samples_lab, 3 * sizeof(float));
	for (int k = 1; k < K; k++) {
		int best_i = 0;
		float best_d = -1.0f;
		for (int i = 0; i < ns; i++) {
			const float *p = samples_lab + i * 3;
			float md = 1e30f;
			for (int j = 0; j < k; j++) {
				float d0 = p[0] - cen[j][0], d1 = p[1] - cen[j][1], d2 = p[2] - cen[j][2];
				float d = d0 * d0 + d1 * d1 + d2 * d2;
				if (d < md) md = d;
			}
			if (md > best_d) { best_d = md; best_i = i; }
		}
		memcpy(cen[k], samples_lab + best_i * 3, 3 * sizeof(float));
	}
	for (int it = 0; it < 8; it++) {
		double sum[COLOR_GRADE_PALETTE_MAX][3] = { { 0 } };
		int cnt[COLOR_GRADE_PALETTE_MAX] = { 0 };
		for (int i = 0; i < ns; i++) {
			const float *p = samples_lab + i * 3;
			int best_k = 0;
			float best_d = 1e30f;
			for (int k = 0; k < K; k++) {
				float d0 = p[0] - cen[k][0], d1 = p[1] - cen[k][1], d2 = p[2] - cen[k][2];
				float d = d0 * d0 + d1 * d1 + d2 * d2;
				if (d < best_d) { best_d = d; best_k = k; }
			}
			sum[best_k][0] += p[0]; sum[best_k][1] += p[1]; sum[best_k][2] += p[2];
			cnt[best_k]++;
		}
		for (int k = 0; k < K; k++) {
			if (cnt[k] > 0) {
				cen[k][0] = (float)(sum[k][0] / cnt[k]);
				cen[k][1] = (float)(sum[k][1] / cnt[k]);
				cen[k][2] = (float)(sum[k][2] / cnt[k]);
			}
		}
	}
	/* Sort palette dark -> light for a clean swatch strip */
	for (int i = 0; i < K; i++) {
		for (int j = i + 1; j < K; j++) {
			if (cen[j][0] < cen[i][0]) {
				float tmp[3];
				memcpy(tmp, cen[i], sizeof tmp);
				memcpy(cen[i], cen[j], sizeof tmp);
				memcpy(cen[j], tmp, sizeof tmp);
			}
		}
	}
	out->npalette = K;
	for (int k = 0; k < K; k++) {
		memcpy(out->palette_lab[k], cen[k], 3 * sizeof(float));
		lab_to_srgb(cen[k], out->palette_rgb[k]);
		for (int c = 0; c < 3; c++) out->palette_rgb[k][c] = fclamp(out->palette_rgb[k][c], 0.0f, 1.0f);
	}
}

bool op_color_grade_extract_buf(const float *rgba, const float *mask, size_t n, const char *name, ColorGrade *out) {
	if (!rgba || n == 0 || !out) return false;
	PC_ZONE_BEGIN("op.color_grade_extract", CAT_CPU);
	memset(out, 0, sizeof *out);
	snprintf(out->source_name, sizeof out->source_name, "%s", (name && name[0]) ? name : "Layer");
	double wsum = 0.0;
	double hist[3][256] = { { 0 } };
	for (size_t i = 0; i < n; i++) {
		float w = rgba[i * 4 + 3] * (mask ? mask[i] : 1.0f);
		if (w <= 0.01f) continue;
		float lab[3]; srgb_to_lab(rgba + i * 4, lab);
		for (int c = 0; c < 3; c++) {
			out->mean[c] += lab[c] * w;
			hist[c][lab_to_bin(c, lab[c])] += w;
		}
		wsum += w;
	}
	if (wsum <= 0.0) { PC_ZONE_END(); return false; }
	for (int c = 0; c < 3; c++) {
		out->mean[c] /= wsum;
		double acc = 0.0;
		for (int b = 0; b < 256; b++) { acc += hist[c][b]; out->cdf[c][b] = (float)(acc / wsum); }
	}
	/* Second pass: std + collect up to 2048 strided samples for k-means palette */
	size_t stride = n > 2048 ? n / 2048 : 1;
	float *samples = xmalloc(2048 * 3 * sizeof(float));
	int ns = 0;
	for (size_t i = 0; i < n; i++) {
		float w = rgba[i * 4 + 3] * (mask ? mask[i] : 1.0f);
		if (w <= 0.01f) continue;
		float lab[3]; srgb_to_lab(rgba + i * 4, lab);
		for (int c = 0; c < 3; c++) { double d = lab[c] - out->mean[c]; out->std[c] += d * d * w; }
		if ((i % stride) == 0 && ns < 2048) {
			memcpy(samples + ns * 3, lab, 3 * sizeof(float));
			ns++;
		}
	}
	for (int c = 0; c < 3; c++) out->std[c] = sqrt(out->std[c] / wsum);
	extract_palette_kmeans(samples, ns, out);
	xfree(samples);
	out->valid = true;
	PC_ZONE_END();
	return true;
}

bool op_color_grade_extract_layer(const Document *d, const Layer *l, bool use_selection, ColorGrade *out) {
	if (!d || !l || l->kind != LAYER_RASTER || !out) return false;
	Rect r = doc_bounds(d);
	if (use_selection && d->has_selection) {
		Rect sb = rect_isect(surface_content_bounds(&d->selection), r);
		if (!rect_is_empty(sb)) r = sb;
	}
	int w = rect_w(r), h = rect_h(r);
	if (w <= 0 || h <= 0) return false;
	size_t n = (size_t)w * h;
	float *px = xmalloc(n * 4 * sizeof(float));
	surface_read_rgba_region(&l->pixels, rect_make(r.x0 - l->ox, r.y0 - l->oy, r.x1 - l->ox, r.y1 - l->oy), px);
	float *sel = NULL;
	if (use_selection && d->has_selection) {
		sel = xmalloc(n * sizeof(float));
		surface_read_mask_region(&d->selection, r, sel);
	}
	bool ok = op_color_grade_extract_buf(px, sel, n, l->name, out);
	xfree(px);
	xfree(sel);
	return ok;
}

Rect op_color_grade_apply(Document *d, Layer *l, const ColorGrade *grade, ColorMatchMode mode,
	float luminance, float intensity, float fade, float palette_smooth, bool neutralize) {
	if (!d || !l || !grade || !grade->valid || l->kind != LAYER_RASTER || !doc_ptr_can(d, l, LOCK_ACT_PAINT))
		return rect_make(0, 0, 0, 0);
	PC_ZONE_BEGIN("op.color_grade_apply", CAT_CPU);
	Rect r = doc_bounds(d);
	if (d->has_selection) {
		Rect sb = rect_isect(surface_content_bounds(&d->selection), r);
		if (!rect_is_empty(sb)) r = sb;
	}
	int w = rect_w(r), h = rect_h(r);
	if (w <= 0 || h <= 0) { PC_ZONE_END(); return rect_make(0, 0, 0, 0); }
	size_t n = (size_t)w * h;
	float *px = xmalloc(n * 4 * sizeof(float));
	surface_read_rgba_region(&l->pixels, rect_make(r.x0 - l->ox, r.y0 - l->oy, r.x1 - l->ox, r.y1 - l->oy), px);
	float *sel = NULL;
	if (d->has_selection) {
		sel = xmalloc(n * sizeof(float));
		surface_read_mask_region(&d->selection, r, sel);
	}
	ColorGrade dst;
	if (!op_color_grade_extract_buf(px, sel, n, l->name, &dst)) {
		xfree(px); xfree(sel); PC_ZONE_END(); return rect_make(0, 0, 0, 0);
	}
	float lm = luminance * 0.01f, im = intensity * 0.01f;
	float blend = 1.0f - fclamp(fade * 0.01f, 0.0f, 1.0f);
	float sigma = fmaxf(4.0f, palette_smooth * 0.65f);
	float inv_2s2 = 1.0f / (2.0f * sigma * sigma);
	for (size_t i = 0; i < n; i++) {
		float *q = px + i * 4;
		float m = sel ? sel[i] : 1.0f;
		if (q[3] <= 0.0f || m <= 0.0f) continue;
		float lab[3], nl[3];
		srgb_to_lab(q, lab);
		if (mode == COLOR_MATCH_PALETTE && grade->npalette > 0) {
			double wsum = 0.0, acc[3] = { 0, 0, 0 };
			for (int k = 0; k < grade->npalette; k++) {
				float dl = (lab[0] - grade->palette_lab[k][0]) * 0.85f;
				float da = lab[1] - grade->palette_lab[k][1];
				float db = lab[2] - grade->palette_lab[k][2];
				double wt = exp(-(dl * dl + da * da + db * db) * inv_2s2);
				acc[0] += grade->palette_lab[k][0] * wt;
				acc[1] += grade->palette_lab[k][1] * wt;
				acc[2] += grade->palette_lab[k][2] * wt;
				wsum += wt;
			}
			if (wsum > 1e-12) {
				float pl = (float)(acc[0] / wsum), pa = (float)(acc[1] / wsum), pb = (float)(acc[2] / wsum);
				nl[0] = lab[0] + (pl - lab[0]) * fclamp(lm * 0.5f, 0.0f, 1.0f);
				nl[1] = lab[1] + (pa - lab[1]) * fclamp(im, 0.0f, 1.5f);
				nl[2] = lab[2] + (pb - lab[2]) * fclamp(im, 0.0f, 1.5f);
			} else {
				memcpy(nl, lab, sizeof nl);
			}
		} else if (mode == COLOR_MATCH_HISTOGRAM) {
			for (int c = 0; c < 3; c++) {
				float p = dst.cdf[c][lab_to_bin(c, lab[c])];
				float mapped_v = bin_to_lab(c, cdf_invert(grade->cdf[c], p));
				float k = (c == 0) ? fclamp(lm, 0.0f, 1.5f) : fclamp(im, 0.0f, 1.5f);
				nl[c] = lab[c] + (mapped_v - lab[c]) * k;
			}
		} else {
			double lscale = dst.std[0] > 1e-4 ? grade->std[0] / dst.std[0] : 1.0;
			nl[0] = fclamp((float)((grade->mean[0] + (lab[0] - dst.mean[0]) * lscale) * lm), 0.0f, 100.0f);
			for (int c = 1; c < 3; c++) {
				double ascale = dst.std[c] > 1e-4 ? grade->std[c] / dst.std[c] : 1.0;
				double tgt = neutralize ? 0.0 : grade->mean[c];
				nl[c] = (float)((tgt + (lab[c] - dst.mean[c]) * ascale) * im);
			}
		}
		float mapped[3];
		lab_to_srgb(nl, mapped);
		float b = blend * m;
		for (int c = 0; c < 3; c++) q[c] = fclamp(q[c] + (mapped[c] - q[c]) * b, 0.0f, 1.0f);
	}
	surface_write_rgba_region(&l->pixels, rect_make(r.x0 - l->ox, r.y0 - l->oy, r.x1 - l->ox, r.y1 - l->oy), px);
	xfree(px);
	xfree(sel);
	PC_ZONE_END();
	return r;
}
