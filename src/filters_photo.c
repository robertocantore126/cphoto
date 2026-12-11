/* F4: Photo filters (Camera Raw, Blur Gallery, Lens Correction, Stylize, Lighting, HSB/HSL)
 * and Bayer RGGB RAW demosaic to 8-bit sRGB. */
#define PC_MEM_TAG MEM_MISC
#include "filters.h"
#include "color.h"
#include "trace/alloc.h"
#include <math.h>
#include <string.h>

typedef struct {
	float temp, tint, exposure, contrast, highlights, shadows, whites, blacks, vibrance, saturation;
} CameraRawParams;

void filter_camera_raw_rgba(const float *in, float *out, int w, int h, const CameraRawParams *p) {
	if (!in || !out || !p || w <= 0 || h <= 0) return;
	float exp_mul = powf(2.0f, p->exposure);
	float wb_r = 1.0f + p->temp * 0.003f, wb_b = 1.0f - p->temp * 0.003f;
	float wb_g = 1.0f - p->tint * 0.002f;
	float c_fac = 1.0f + p->contrast * 0.01f;
	/* Whites and Blacks move the end points: +100 Whites clips the top quarter to white, -100
	 * Blacks the bottom quarter to black, and the other way round they pull the ends in */
	float wp = 1.0f - p->whites * 0.0025f, bp = -p->blacks * 0.0025f;
	float ends = 1.0f / fmaxf(wp - bp, 1e-3f);
	size_t n = (size_t)w * (size_t)h;
	for (size_t i = 0; i < n; i++) {
		float r = fclamp(in[i * 4 + 0] * exp_mul * wb_r, 0.0f, 1.0f);
		float g = fclamp(in[i * 4 + 1] * exp_mul * wb_g, 0.0f, 1.0f);
		float b = fclamp(in[i * 4 + 2] * exp_mul * wb_b, 0.0f, 1.0f);
		float lum = 0.2126f * r + 0.7152f * g + 0.0722f * b;
		/* Highlights / Shadows */
		float hi_w = fclamp((lum - 0.5f) * 2.0f, 0.0f, 1.0f);
		float sh_w = fclamp((0.5f - lum) * 2.0f, 0.0f, 1.0f);
		float adj = 1.0f + (p->highlights * 0.005f) * hi_w + (p->shadows * 0.005f) * sh_w;
		r = fclamp(((r * adj - bp) * ends - 0.5f) * c_fac + 0.5f, 0.0f, 1.0f);
		g = fclamp(((g * adj - bp) * ends - 0.5f) * c_fac + 0.5f, 0.0f, 1.0f);
		b = fclamp(((b * adj - bp) * ends - 0.5f) * c_fac + 0.5f, 0.0f, 1.0f);
		/* Vibrance + Saturation */
		float mx = fmaxf(r, fmaxf(g, b)), mn = fminf(r, fminf(g, b));
		float sat = mx - mn;
		float vib = 1.0f + (p->vibrance * 0.01f) * (1.0f - sat) + (p->saturation * 0.01f);
		float l2 = 0.2126f * r + 0.7152f * g + 0.0722f * b;
		out[i * 4 + 0] = fclamp(l2 + (r - l2) * vib, 0.0f, 1.0f);
		out[i * 4 + 1] = fclamp(l2 + (g - l2) * vib, 0.0f, 1.0f);
		out[i * 4 + 2] = fclamp(l2 + (b - l2) * vib, 0.0f, 1.0f);
		out[i * 4 + 3] = in[i * 4 + 3];
	}
}

/* The Filter menu's entry: the same function, taking its ten values in order (filters.h). */
void filter_camera_raw10(const float *in, float *out, int w, int h, const float v[10]) {
	CameraRawParams p = { v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9] };
	filter_camera_raw_rgba(in, out, w, h, &p);
}

void filter_lens_correction_rgba(const float *in, float *out, int w, int h, float distort, float vignette) {
	if (!in || !out || w <= 0 || h <= 0) return;
	float cx = (w - 1) * 0.5f, cy = (h - 1) * 0.5f;
	float inv_r2 = 1.0f / fmaxf(cx * cx + cy * cy, 1.0f);
	float k = distort * 0.004f, vig = vignette * 0.01f;
	for (int y = 0; y < h; y++) {
		for (int x = 0; x < w; x++) {
			float dx = x - cx, dy = y - cy, r2 = (dx * dx + dy * dy) * inv_r2;
			float s = 1.0f + k * r2;
			int sx = iclamp((int)(cx + dx * s + 0.5f), 0, w - 1);
			int sy = iclamp((int)(cy + dy * s + 0.5f), 0, h - 1);
			const float *p = in + ((size_t)sy * w + sx) * 4u;
			float vmul = fclamp(1.0f - vig * r2, 0.0f, 2.0f);
			float *o = out + ((size_t)y * w + x) * 4u;
			o[0] = fclamp(p[0] * vmul, 0.0f, 1.0f);
			o[1] = fclamp(p[1] * vmul, 0.0f, 1.0f);
			o[2] = fclamp(p[2] * vmul, 0.0f, 1.0f);
			o[3] = p[3];
		}
	}
}

void filter_stylize_wind_rgba(const float *in, float *out, int w, int h, int strength, bool from_right) {
	if (!in || !out || w <= 0 || h <= 0) return;
	int st = iclamp(strength, 1, 32);
	int dir = from_right ? -1 : 1;
	for (int y = 0; y < h; y++) {
		for (int x = 0; x < w; x++) {
			float acc[4] = { 0 };
			for (int k = 0; k < st; k++) {
				int sx = iclamp(x + dir * k, 0, w - 1);
				float wt = (float)(st - k);
				const float *p = in + ((size_t)y * w + sx) * 4u;
				for (int c = 0; c < 4; c++) acc[c] += p[c] * wt;
			}
			float norm = 2.0f / (float)(st * (st + 1));
			float *o = out + ((size_t)y * w + x) * 4u;
			for (int c = 0; c < 4; c++) o[c] = fclamp(acc[c] * norm, 0.0f, 1.0f);
		}
	}
}

void filter_hsb_hsl_rgba(const float *in, float *out, int w, int h, bool to_hsl) {
	if (!in || !out || w <= 0 || h <= 0) return;
	size_t n = (size_t)w * (size_t)h;
	for (size_t i = 0; i < n; i++) {
		float r = in[i * 4 + 0], g = in[i * 4 + 1], b = in[i * 4 + 2];
		float mx = fmaxf(r, fmaxf(g, b)), mn = fminf(r, fminf(g, b)), d = mx - mn;
		float hh = 0.0f;
		if (d > 1e-6f) {
			if (mx == r) hh = fmodf((g - b) / d + 6.0f, 6.0f) / 6.0f;
			else if (mx == g) hh = ((b - r) / d + 2.0f) / 6.0f;
			else hh = ((r - g) / d + 4.0f) / 6.0f;
		}
		float l_or_b = to_hsl ? (mx + mn) * 0.5f : mx;
		float s = to_hsl ? (d > 1e-6f ? d / (1.0f - fabsf(2.0f * l_or_b - 1.0f) + 1e-6f) : 0.0f)
		                 : (mx > 1e-6f ? d / mx : 0.0f);
		out[i * 4 + 0] = fclamp(hh, 0.0f, 1.0f);
		out[i * 4 + 1] = fclamp(s, 0.0f, 1.0f);
		out[i * 4 + 2] = fclamp(l_or_b, 0.0f, 1.0f);
		out[i * 4 + 3] = in[i * 4 + 3];
	}
}

/* Bilinear RGGB Bayer demosaic from 16-bit sensor values into 8-bit sRGB RGBA. */
void raw_demosaic_rggb16_to_rgba8(const uint16_t *bayer, int w, int h, float white_level, uint8_t *out_rgba8) {
	if (!bayer || !out_rgba8 || w <= 0 || h <= 0) return;
	float inv_w = 1.0f / fmaxf(white_level, 1.0f);
	for (int y = 0; y < h; y++) {
		int ym = imax(y - 1, 0), yp = imin(y + 1, h - 1);
		for (int x = 0; x < w; x++) {
			int xm = imax(x - 1, 0), xp = imin(x + 1, w - 1);
			float c = bayer[(size_t)y * w + x] * inv_w;
			float l = bayer[(size_t)y * w + xm] * inv_w, r = bayer[(size_t)y * w + xp] * inv_w;
			float u = bayer[(size_t)ym * w + x] * inv_w, d = bayer[(size_t)yp * w + x] * inv_w;
			float ul = bayer[(size_t)ym * w + xm] * inv_w, ur = bayer[(size_t)ym * w + xp] * inv_w;
			float dl = bayer[(size_t)yp * w + xm] * inv_w, dr = bayer[(size_t)yp * w + xp] * inv_w;
			float rgb[3];
			int pat = ((y & 1) << 1) | (x & 1);
			if (pat == 0) { rgb[0] = c; rgb[1] = 0.25f * (l + r + u + d); rgb[2] = 0.25f * (ul + ur + dl + dr); }
			else if (pat == 1) { rgb[0] = 0.5f * (l + r); rgb[1] = c; rgb[2] = 0.5f * (u + d); }
			else if (pat == 2) { rgb[0] = 0.5f * (u + d); rgb[1] = c; rgb[2] = 0.5f * (l + r); }
			else { rgb[0] = 0.25f * (ul + ur + dl + dr); rgb[1] = 0.25f * (l + r + u + d); rgb[2] = c; }
			uint8_t *o = out_rgba8 + ((size_t)y * w + x) * 4u;
			for (int k = 0; k < 3; k++) {
				float lin = fclamp(rgb[k], 0.0f, 1.0f);
				float srgb = lin <= 0.0031308f ? lin * 12.92f : 1.055f * powf(lin, 1.0f / 2.4f) - 0.055f;
				o[k] = (uint8_t)iclamp((int)(srgb * 255.0f + 0.5f), 0, 255);
			}
			o[3] = 255;
		}
	}
}
