/* Destructive tonal & color adjustments ported from PhotoCraft crates/algo/src/tone.rs
 * and tone/shadows_highlights.rs (FX9). */
#define PC_MEM_TAG MEM_SCRATCH
#include "ops.h"
#include <math.h>
#include <string.h>

static float srgb_lin(float v) {
	return v <= 0.04045f ? v / 12.92f : powf((v + 0.055f) / 1.055f, 2.4f);
}

static float lin_srgb(float v) {
	v = fmaxf(v, 0.0f);
	return v <= 0.0031308f ? v * 12.92f : 1.055f * powf(v, 1.0f / 2.4f) - 0.055f;
}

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

static void gauss_blur_1f(float *buf, int w, int h, float sigma) {
	if (sigma <= 0.1f || w <= 0 || h <= 0) return;
	int r = iclamp((int)ceilf(sigma * 2.5f), 1, 256);
	float *k = xmalloc((size_t)(r + 1) * sizeof(float));
	float *tmp = xmalloc((size_t)w * h * sizeof(float));
	float s2 = 2.0f * sigma * sigma, ksum = 1.0f;
	k[0] = 1.0f;
	for (int i = 1; i <= r; i++) { k[i] = expf(-(float)(i * i) / s2); ksum += 2.0f * k[i]; }
	for (int i = 0; i <= r; i++) k[i] /= ksum;
	for (int y = 0; y < h; y++) {
		const float *row = buf + (size_t)y * w;
		float *dst = tmp + (size_t)y * w;
		for (int x = 0; x < w; x++) {
			float sum = row[x] * k[0];
			for (int d = 1; d <= r; d++) {
				int x0 = iclamp(x - d, 0, w - 1), x1 = iclamp(x + d, 0, w - 1);
				sum += (row[x0] + row[x1]) * k[d];
			}
			dst[x] = sum;
		}
	}
	for (int y = 0; y < h; y++) {
		float *dst = buf + (size_t)y * w;
		for (int x = 0; x < w; x++) {
			float sum = tmp[(size_t)y * w + x] * k[0];
			for (int d = 1; d <= r; d++) {
				int y0 = iclamp(y - d, 0, h - 1), y1 = iclamp(y + d, 0, h - 1);
				sum += (tmp[(size_t)y0 * w + x] + tmp[(size_t)y1 * w + x]) * k[d];
			}
			dst[x] = sum;
		}
	}
	xfree(k);
	xfree(tmp);
}

static void bilateral_base_luma(const float *luma, int w, int h, float radius, float sigma_r, float *out_base) {
	const int levels = 17;
	size_t n = (size_t)w * h;
	float *num = xcalloc(n, sizeof(float));
	float *den = xcalloc(n, sizeof(float));
	float *num_i = xmalloc(n * sizeof(float));
	float *den_i = xmalloc(n * sizeof(float));
	float sigma_s = fmaxf(radius * 1.1424f, 0.5f);
	float sr = fmaxf(sigma_r, 0.04f);
	float inv_2sr2 = 0.5f / (sr * sr);
	for (int l = 0; l < levels; l++) {
		float lv = (float)l / (float)(levels - 1);
		for (size_t i = 0; i < n; i++) {
			float dl = luma[i] - lv;
			float gw = expf(-dl * dl * inv_2sr2);
			den_i[i] = gw;
			num_i[i] = gw * luma[i];
		}
		gauss_blur_1f(num_i, w, h, sigma_s);
		gauss_blur_1f(den_i, w, h, sigma_s);
		for (size_t i = 0; i < n; i++) {
			float d = fabsf(luma[i] - lv) * (float)(levels - 1);
			if (d < 1.0f) {
				float it = 1.0f - d;
				num[i] += it * num_i[i];
				den[i] += it * den_i[i];
			}
		}
	}
	for (size_t i = 0; i < n; i++)
		out_base[i] = den[i] > 1e-6f ? num[i] / den[i] : luma[i];
	xfree(num); xfree(den); xfree(num_i); xfree(den_i);
}

static float *read_layer_region_and_mask(const Document *d, const Layer *l, Rect *out_r, float **out_px, float **out_sel) {
	Rect r = d->has_selection ? rect_isect(sel_bounds(d), doc_bounds(d)) : doc_bounds(d);
	if (rect_is_empty(r)) { *out_r = r; return NULL; }
	Rect lr = rect_make(r.x0 - l->ox, r.y0 - l->oy, r.x1 - l->ox, r.y1 - l->oy);
	int w = rect_w(r), h = rect_h(r);
	float *px = xmalloc((size_t)w * h * 4 * sizeof(float));
	surface_read_rgba_region(&l->pixels, lr, px);
	float *sel = NULL;
	if (d->has_selection) {
		sel = xmalloc((size_t)w * h * sizeof(float));
		surface_read_mask_region(&d->selection, r, sel);
	}
	*out_r = r;
	*out_px = px;
	if (out_sel) *out_sel = sel;
	return px;
}

static void write_layer_region_and_free(const Document *d, Layer *l, Rect r, const float *orig, float *edited, float *sel) {
	int w = rect_w(r), h = rect_h(r);
	size_t n = (size_t)w * h;
	if (sel && orig) {
		for (size_t i = 0; i < n; i++) {
			float m = sel[i];
			for (int k = 0; k < 4; k++)
				edited[i * 4 + k] = orig[i * 4 + k] + (edited[i * 4 + k] - orig[i * 4 + k]) * m;
		}
	}
	Rect lr = rect_make(r.x0 - l->ox, r.y0 - l->oy, r.x1 - l->ox, r.y1 - l->oy);
	surface_write_rgba_region(&l->pixels, lr, edited);
	xfree(edited);
	xfree(sel);
}

ShadowsHighlightsParams op_shadows_highlights_default(void) {
	ShadowsHighlightsParams p = { 35.0f, 50.0f, 30.0f, 0.0f, 50.0f, 30.0f, 20.0f, 0.0f, 0.01f, 0.01f };
	return p;
}

HdrToningParams op_hdr_toning_default(void) {
	HdrToningParams p = { 30.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
	return p;
}

MatchColorParams op_match_color_default(void) {
	MatchColorParams p = { 100.0f, 100.0f, 0.0f, false, -1, false, false };
	return p;
}

ReplaceColorParams op_replace_color_default(void) {
	ReplaceColorParams p = { { 0.3f, 0.4f, 0.8f }, 40.0f, 0.0f, 0.0f, 0.0f, false, 100.0f, 0.0f, 0.0f };
	return p;
}

static void sh_clip_levels(float *luma, size_t n, float black_clip, float white_clip) {
	if (black_clip <= 0.0f && white_clip <= 0.0f) return;
	uint32_t hist[1024] = { 0 };
	for (size_t i = 0; i < n; i++) hist[iclamp((int)(fclamp(luma[i], 0.0f, 1.0f) * 1023.0f + 0.5f), 0, 1023)]++;
	double bcut = (double)n * (black_clip * 0.01), wcut = (double)n * (white_clip * 0.01);
	double acc = 0.0;
	int lo = 0, hi = 1023;
	while (lo < 1023 && acc + hist[lo] <= bcut) { acc += hist[lo]; lo++; }
	acc = 0.0;
	while (hi > lo + 1 && acc + hist[hi] <= wcut) { acc += hist[hi]; hi--; }
	float flo = lo / 1023.0f, span = fmaxf((hi - lo) / 1023.0f, 1e-4f);
	for (size_t i = 0; i < n; i++) luma[i] = fclamp((luma[i] - flo) / span, 0.0f, 1.0f);
}

Rect op_shadows_highlights(Document *d, Layer *l, const ShadowsHighlightsParams *p) {
	if (!d || !l || !p || l->kind != LAYER_RASTER || !doc_ptr_can(d, l, LOCK_ACT_PAINT)) return rect_make(0, 0, 0, 0);
	Rect r; float *px = NULL, *sel = NULL;
	if (!read_layer_region_and_mask(d, l, &r, &px, &sel)) return r;
	int w = rect_w(r), h = rect_h(r);
	size_t n = (size_t)w * h;
	float *orig = sel ? memcpy(xmalloc(n * 4 * sizeof(float)), px, n * 4 * sizeof(float)) : NULL;
	float *luma = xmalloc(n * sizeof(float)), *sh_base = xmalloc(n * sizeof(float)), *hi_base = xmalloc(n * sizeof(float));
	for (size_t i = 0; i < n; i++)
		luma[i] = fclamp(0.299f * px[i * 4] + 0.587f * px[i * 4 + 1] + 0.114f * px[i * 4 + 2], 0.0f, 1.0f);
	sh_clip_levels(luma, n, p->black_clip, p->white_clip);
	bilateral_base_luma(luma, w, h, p->shadow_radius, 0.25f, sh_base);
	if (fabsf(p->highlight_radius - p->shadow_radius) > 0.5f) bilateral_base_luma(luma, w, h, p->highlight_radius, 0.25f, hi_base);
	else memcpy(hi_base, sh_base, n * sizeof(float));
	float sa = p->shadow_amount * 0.01f, st = fmaxf(p->shadow_tone * 0.01f, 0.05f);
	float ha = p->highlight_amount * 0.01f, ht = fmaxf(p->highlight_tone * 0.01f, 0.05f);
	float mt = p->midtone * 0.01f, col = 1.0f + p->color * 0.01f * 0.6f;
	for (size_t i = 0; i < n; i++) {
		float *q = px + i * 4;
		if (q[3] <= 0.0f) continue;
		float L = fmaxf(0.299f * q[0] + 0.587f * q[1] + 0.114f * q[2], 1e-4f);
		float sw = fmaxf(0.0f, 1.0f - sh_base[i] / fmaxf(st * 1.35f, 1e-3f));
		sw = sw * sw * (3.0f - 2.0f * sw);
		float hw = fmaxf(0.0f, 1.0f - (1.0f - hi_base[i]) / fmaxf(ht * 1.35f, 1e-3f));
		hw = hw * hw * (3.0f - 2.0f * hw);
		float gain = (1.0f + sa * sw * 1.4f) / (1.0f + ha * hw * 1.15f);
		float nl = fclamp(L * gain, 0.0f, 1.0f);
		if (mt != 0.0f) nl = fclamp(nl + mt * 0.35f * sinf(nl * 3.14159265f) * (nl - 0.5f), 0.0f, 1.0f);
		float k = nl / L, mg = fminf(fabsf(gain - 1.0f), 1.0f);
		float sat_k = 1.0f + (col - 1.0f) * mg;
		for (int c = 0; c < 3; c++) {
			float v = q[c] * k;
			v = nl + (v - nl) * sat_k;
			q[c] = fclamp(v, 0.0f, 1.0f);
		}
	}
	xfree(luma); xfree(sh_base); xfree(hi_base);
	write_layer_region_and_free(d, l, r, orig, px, sel);
	xfree(orig);
	return r;
}

Rect op_hdr_toning(Document *d, const HdrToningParams *p) {
	if (!d || !p || d->nlayers <= 0) return rect_make(0, 0, 0, 0);
	Layer *l = doc_active_mut(d);
	if (!l || l->kind != LAYER_RASTER || !doc_ptr_can(d, l, LOCK_ACT_PAINT)) return rect_make(0, 0, 0, 0);
	Rect r = doc_bounds(d);
	int w = rect_w(r), h = rect_h(r);
	size_t n = (size_t)w * h;
	float *px = xmalloc(n * 4 * sizeof(float));
	surface_read_rgba_region(&l->pixels, rect_make(r.x0 - l->ox, r.y0 - l->oy, r.x1 - l->ox, r.y1 - l->oy), px);
	float *logL = xmalloc(n * sizeof(float)), *normL = xmalloc(n * sizeof(float)), *base = xmalloc(n * sizeof(float));
	float log_min = 1e9f, log_max = -1e9f;
	for (size_t i = 0; i < n; i++) {
		float *q = px + i * 4;
		float lum = 0.2126f * srgb_lin(q[0]) + 0.7152f * srgb_lin(q[1]) + 0.0722f * srgb_lin(q[2]);
		float lv = logf(fmaxf(lum, 1e-4f));
		logL[i] = lv;
		if (lv < log_min) log_min = lv;
		if (lv > log_max) log_max = lv;
	}
	float log_span = fmaxf(log_max - log_min, 1e-4f);
	for (size_t i = 0; i < n; i++) normL[i] = (logL[i] - log_min) / log_span;
	bilateral_base_luma(normL, w, h, p->radius, 0.6f / log_span, base); /* 0.6 is in log units, normL is not */
	for (size_t i = 0; i < n; i++) base[i] = log_min + base[i] * log_span;
	xfree(normL);
	float comp = 1.0f / fmaxf(p->strength, 0.1f), exp_s = powf(2.0f, p->exposure);
	float det = 1.0f + p->detail * 0.01f, gam = 1.0f / fmaxf(p->gamma, 0.1f);
	float sh = p->shadow * 0.01f, hi = p->highlight * 0.01f, sat = 1.0f + p->saturation * 0.01f, vib = p->vibrance * 0.01f;
	for (size_t i = 0; i < n; i++) {
		float *q = px + i * 4;
		if (q[3] <= 0.0f) continue;
		float lin[3] = { srgb_lin(q[0]), srgb_lin(q[1]), srgb_lin(q[2]) };
		float lum = fmaxf(0.2126f * lin[0] + 0.7152f * lin[1] + 0.0722f * lin[2], 1e-4f);
		float dlog = (logL[i] - base[i]) * det;
		float blog = base[i] * comp;
		float nl = fclamp(expf(blog + dlog) * exp_s, 0.0f, 16.0f);
		nl = powf(nl, gam);
		if (sh != 0.0f) nl += sh * 0.25f * fmaxf(0.0f, 0.5f - nl);
		if (hi != 0.0f) nl += hi * 0.25f * fmaxf(0.0f, nl - 0.5f);
		float k = fmaxf(nl, 0.0f) / lum;
		float out_s[3];
		for (int c = 0; c < 3; c++) out_s[c] = fclamp(lin_srgb(lin[c] * k), 0.0f, 1.0f);
		if (sat != 1.0f || vib != 0.0f) {
			float g = 0.299f * out_s[0] + 0.587f * out_s[1] + 0.114f * out_s[2];
			float mx = fmax2(out_s[0], fmax2(out_s[1], out_s[2])), mn = fmin2(out_s[0], fmin2(out_s[1], out_s[2]));
			float vs = sat + vib * (1.0f - (mx > 0.0f ? (mx - mn) / mx : 0.0f)) * 0.5f;
			for (int c = 0; c < 3; c++) out_s[c] = fclamp(g + (out_s[c] - g) * vs, 0.0f, 1.0f);
		}
		memcpy(q, out_s, 3 * sizeof(float));
	}
	xfree(logL); xfree(base);
	surface_write_rgba_region(&l->pixels, rect_make(r.x0 - l->ox, r.y0 - l->oy, r.x1 - l->ox, r.y1 - l->oy), px);
	xfree(px);
	return r;
}

typedef struct { double mean[3], std[3]; bool valid; } LabStats;

static LabStats compute_lab_stats(const float *px, const float *mask, size_t n) {
	LabStats st = { { 0 }, { 0 }, false };
	double wsum = 0.0;
	for (size_t i = 0; i < n; i++) {
		float w = px[i * 4 + 3] * (mask ? mask[i] : 1.0f);
		if (w <= 0.01f) continue;
		float lab[3]; srgb_to_lab(px + i * 4, lab);
		for (int c = 0; c < 3; c++) st.mean[c] += lab[c] * w;
		wsum += w;
	}
	if (wsum <= 0.0) return st;
	for (int c = 0; c < 3; c++) st.mean[c] /= wsum;
	for (size_t i = 0; i < n; i++) {
		float w = px[i * 4 + 3] * (mask ? mask[i] : 1.0f);
		if (w <= 0.01f) continue;
		float lab[3]; srgb_to_lab(px + i * 4, lab);
		for (int c = 0; c < 3; c++) { double d = lab[c] - st.mean[c]; st.std[c] += d * d * w; }
	}
	for (int c = 0; c < 3; c++) st.std[c] = sqrt(st.std[c] / wsum);
	st.valid = true;
	return st;
}

Rect op_match_color(Document *d, Layer *l, const MatchColorParams *p) {
	if (!d || !l || !p || l->kind != LAYER_RASTER || !doc_ptr_can(d, l, LOCK_ACT_PAINT)) return rect_make(0, 0, 0, 0);
	Rect r; float *px = NULL, *sel = NULL;
	if (!read_layer_region_and_mask(d, l, &r, &px, &sel)) return r;
	int w = rect_w(r), h = rect_h(r);
	size_t n = (size_t)w * h;
	float *orig = sel ? memcpy(xmalloc(n * 4 * sizeof(float)), px, n * 4 * sizeof(float)) : NULL;
	LabStats dst = compute_lab_stats(px, p->use_sel_target ? sel : NULL, n);
	LabStats src = dst;
	if (p->source_layer >= 0 && p->source_layer < d->nlayers && d->layers[p->source_layer]->kind == LAYER_RASTER) {
		const Layer *sl = d->layers[p->source_layer];
		float *spx = xmalloc(n * 4 * sizeof(float));
		Rect sr = rect_make(r.x0 - sl->ox, r.y0 - sl->oy, r.x1 - sl->ox, r.y1 - sl->oy);
		surface_read_rgba_region(&sl->pixels, sr, spx);
		src = compute_lab_stats(spx, p->use_sel_source ? sel : NULL, n);
		xfree(spx);
	}
	if (dst.valid && src.valid) {
		float lm = p->luminance * 0.01f, im = p->intensity * 0.01f, blend = 1.0f - fclamp(p->fade * 0.01f, 0.0f, 1.0f);
		for (size_t i = 0; i < n; i++) {
			float *q = px + i * 4;
			if (q[3] <= 0.0f) continue;
			float lab[3]; srgb_to_lab(q, lab);
			float nl[3];
			double lscale = dst.std[0] > 1e-4 ? src.std[0] / dst.std[0] : 1.0;
			nl[0] = fclamp((float)((src.mean[0] + (lab[0] - dst.mean[0]) * lscale) * lm), 0.0f, 100.0f);
			for (int c = 1; c < 3; c++) {
				double ascale = dst.std[c] > 1e-4 ? src.std[c] / dst.std[c] : 1.0;
				double tgt = p->neutralize ? 0.0 : src.mean[c];
				nl[c] = (float)((tgt + (lab[c] - dst.mean[c]) * ascale) * im);
			}
			float mapped[3]; lab_to_srgb(nl, mapped);
			for (int c = 0; c < 3; c++) q[c] = fclamp(q[c] + (mapped[c] - q[c]) * blend, 0.0f, 1.0f);
		}
	}
	write_layer_region_and_free(d, l, r, orig, px, sel);
	xfree(orig);
	return r;
}

Rect op_replace_color(Document *d, Layer *l, const ReplaceColorParams *p) {
	if (!d || !l || !p || l->kind != LAYER_RASTER || !doc_ptr_can(d, l, LOCK_ACT_PAINT)) return rect_make(0, 0, 0, 0);
	Rect r; float *px = NULL, *sel = NULL;
	if (!read_layer_region_and_mask(d, l, &r, &px, &sel)) return r;
	int w = rect_w(r), h = rect_h(r);
	size_t n = (size_t)w * h;
	float *orig = sel ? memcpy(xmalloc(n * 4 * sizeof(float)), px, n * 4 * sizeof(float)) : NULL;
	float max_d = fmaxf((p->fuzziness / 200.0f) * 1.73205f, 1e-4f);
	float loc_rad = fmaxf((p->range * 0.01f) * (float)imax(d->w, d->h), 1.0f);
	float s_adj = p->saturation * 0.01f, l_adj = p->lightness * 0.01f;
	for (int y = 0; y < h; y++) {
		for (int x = 0; x < w; x++) {
			float *q = px + ((size_t)y * w + x) * 4;
			if (q[3] <= 0.0f) continue;
			float dr = q[0] - p->color[0], dg = q[1] - p->color[1], db = q[2] - p->color[2];
			float dist = sqrtf(dr * dr + dg * dg + db * db);
			float m = fclamp(1.0f - (dist - max_d * 0.2f) / fmaxf(max_d * 0.8f, 1e-4f), 0.0f, 1.0f);
			if (p->localized && m > 0.0f) {
				float sd = hypotf((float)(r.x0 + x) - p->pick_x, (float)(r.y0 + y) - p->pick_y);
				m *= fclamp(1.0f - sd / loc_rad, 0.0f, 1.0f);
			}
			if (m <= 0.0f) continue;
			float o[3] = { q[0], q[1], q[2] };
			Hsl hsl = rgb_to_hsl(o);
			float nh = hsl.h + p->hue / 360.0f; nh -= floorf(nh);
			float ns = fclamp(s_adj > 0.0f ? hsl.s + (1.0f - hsl.s) * s_adj : hsl.s * (1.0f + s_adj), 0.0f, 1.0f);
			float nl = fclamp(l_adj > 0.0f ? hsl.l + (1.0f - hsl.l) * l_adj : hsl.l * (1.0f + l_adj), 0.0f, 1.0f);
			hsl_to_rgb(nh, ns, nl, o);
			for (int c = 0; c < 3; c++) q[c] = q[c] + (o[c] - q[c]) * m;
		}
	}
	write_layer_region_and_free(d, l, r, orig, px, sel);
	xfree(orig);
	return r;
}

Rect op_equalize(Document *d, Layer *l) {
	if (!d || !l || l->kind != LAYER_RASTER || !doc_ptr_can(d, l, LOCK_ACT_PAINT)) return rect_make(0, 0, 0, 0);
	Rect r; float *px = NULL, *sel = NULL;
	if (!read_layer_region_and_mask(d, l, &r, &px, &sel)) return r;
	int w = rect_w(r), h = rect_h(r);
	float *orig = sel ? memcpy(xmalloc((size_t)w * h * 4 * sizeof(float)), px, (size_t)w * h * 4 * sizeof(float)) : NULL;
	adj_equalize_buf(px, w * h, 1.0f, NULL);
	write_layer_region_and_free(d, l, r, orig, px, sel);
	xfree(orig);
	return r;
}
