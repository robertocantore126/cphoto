#define PC_MEM_TAG MEM_MISC
#include "color.h"

const char *mode_name(ColorMode m) {
	static const char *n[] = { "Bitmap", "Grayscale", "Indexed Color", "RGB Color", "CMYK Color", "Lab Color", "Multichannel", "Duotone" };
	return n[m];
}
const char *sample_name(SampleType s) { return s == SAMPLE_U8 ? "8 bit" : s == SAMPLE_U16 ? "16 bit" : "32 bit"; }

static inline float rgb_to_gray(const float c[3]) { return 0.299f * c[0] + 0.587f * c[1] + 0.114f * c[2]; }

void pf_to_rgba(PixelFormat f, const float *px, float rgba[4]) {
	int n = mode_color_channels(f.mode);
	float a = f.alpha ? px[n] : 1.0f;
	if (n == 1) {
		rgba[0] = rgba[1] = rgba[2] = px[0];
	} else if (f.mode == MODE_CMYK) {
		/* naive CMYK -> RGB; ICC-managed conversion is not part of this port yet */
		rgba[0] = (1 - px[0]) * (1 - px[3]);
		rgba[1] = (1 - px[1]) * (1 - px[3]);
		rgba[2] = (1 - px[2]) * (1 - px[3]);
	} else {
		rgba[0] = px[0]; rgba[1] = px[1]; rgba[2] = px[2];
	}
	rgba[3] = a;
}

void pf_from_rgba(PixelFormat f, const float rgba[4], float *px) {
	int n = mode_color_channels(f.mode);
	if (n == 1) {
		px[0] = rgb_to_gray(rgba);
	} else if (f.mode == MODE_CMYK) {
		float k = 1 - fmax2(rgba[0], fmax2(rgba[1], rgba[2]));
		float d = 1 - k;
		px[0] = d > 0 ? (1 - rgba[0] - k) / d : 0;
		px[1] = d > 0 ? (1 - rgba[1] - k) / d : 0;
		px[2] = d > 0 ? (1 - rgba[2] - k) / d : 0;
		px[3] = k;
	} else {
		px[0] = rgba[0]; px[1] = rgba[1]; px[2] = rgba[2];
	}
	if (f.alpha) px[n] = rgba[3];
}

const char *blend_name(BlendMode m) {
	static const char *n[BLEND_COUNT] = {
		"Pass Through", "Normal", "Dissolve",
		"Darken", "Multiply", "Color Burn", "Linear Burn", "Darker Color",
		"Lighten", "Screen", "Color Dodge", "Linear Dodge (Add)", "Lighter Color",
		"Overlay", "Soft Light", "Hard Light", "Vivid Light", "Linear Light", "Pin Light", "Hard Mix",
		"Difference", "Exclusion", "Subtract", "Divide",
		"Hue", "Saturation", "Color", "Luminosity",
		"Grain Extract", "Grain Merge",
		"HSV Hue", "HSV Saturation", "HSV Value", "HSL Color",
		"LCh Hue", "LCh Chroma", "LCh Color", "LCh Lightness",
		"Color Erase", "Erase", "Behind", "Merge", "Split",
	};
	return (unsigned)m < BLEND_COUNT ? n[m] : "?";
}

bool blend_group_start(BlendMode m) {
	return m == BLEND_DARKEN || m == BLEND_LIGHTEN || m == BLEND_OVERLAY || m == BLEND_DIFFERENCE || m == BLEND_HUE ||
		m == BLEND_GRAIN_EXTRACT || m == BLEND_HSV_HUE || m == BLEND_LCH_HUE || m == BLEND_COLOR_ERASE;
}

bool blend_is_separable(BlendMode m) {
	if (m == BLEND_GRAIN_EXTRACT || m == BLEND_GRAIN_MERGE) return true;
	if (m >= BLEND_HSV_HUE) return false;
	return !(m == BLEND_HUE || m == BLEND_SATURATION || m == BLEND_COLOR || m == BLEND_LUMINOSITY ||
		m == BLEND_DARKER_COLOR || m == BLEND_LIGHTER_COLOR);
}

/* ---- separable modes (photocraft-color blend.rs, same branches and constants) ---- */

static inline float color_burn(float cb, float cs) {
	if (cb >= 1.0f) return 1.0f;
	if (cs <= 0.0f) return 0.0f;
	return 1.0f - fmin2((1.0f - cb) / cs, 1.0f);
}
static inline float color_dodge(float cb, float cs) {
	if (cb <= 0.0f) return 0.0f;
	if (cs >= 1.0f) return 1.0f;
	return fmin2(cb / (1.0f - cs), 1.0f);
}
static inline float hard_light(float cb, float cs) {
	if (cs <= 0.5f) return cb * 2.0f * cs;
	float s = 2.0f * cs - 1.0f;
	return cb + s - cb * s;
}
/* Photoshop's Soft Light: the W3C/PDF curve, with the cubic D(cb) below a quarter. */
static inline float soft_light_ps(float cb, float cs) {
	if (cs <= 0.5f) return 2.0f * cb * cs + cb * cb * (1.0f - 2.0f * cs);
	float b = fmax2(cb, 0.0f);
	float d = b <= 0.25f ? ((16.0f * b - 12.0f) * b + 4.0f) * b : sqrtf(b);
	return 2.0f * cb * (1.0f - cs) + d * (2.0f * cs - 1.0f);
}
static inline float vivid_light_hard_mix(float cb, float cs) {
	const float EDGE = 1e-4f;
	if (cs <= 0.5f) {
		if (cb >= 1.0f - EDGE) return 1.0f;
		if (cs <= 0.0f) return 0.0f;
		return 1.0f - fmin2((1.0f - cb) / (2.0f * cs), 1.0f);
	}
	if (cb <= EDGE) return 0.0f;
	if (cs >= 1.0f) return 1.0f;
	return fmin2(cb / (2.0f * (1.0f - cs)), 1.0f);
}

float blend_channel(BlendMode m, float cb, float cs) {
	const float hi = 1.0f;
	switch (m) {
	case BLEND_NORMAL: case BLEND_DISSOLVE: case BLEND_PASS_THROUGH: return cs;
	case BLEND_DARKEN: return fmin2(cb, cs);
	case BLEND_MULTIPLY: return cb * cs;
	case BLEND_COLOR_BURN: return color_burn(cb, cs);
	case BLEND_LINEAR_BURN: return fmax2(cb + cs - 1.0f, 0.0f);
	case BLEND_LIGHTEN: return fmax2(cb, cs);
	case BLEND_SCREEN: return cb + cs - cb * cs;
	case BLEND_COLOR_DODGE: return color_dodge(cb, cs);
	case BLEND_LINEAR_DODGE: return fmin2(cb + cs, hi);
	case BLEND_OVERLAY: return hard_light(cs, cb);
	case BLEND_SOFT_LIGHT: return soft_light_ps(cb, cs);
	case BLEND_HARD_LIGHT: return hard_light(cb, cs);
	case BLEND_VIVID_LIGHT:
		if (cs <= 0.0f) return 0.0f;
		if (cs >= 1.0f) return 1.0f;
		return cs <= 0.5f ? color_burn(cb, 2.0f * cs) : color_dodge(cb, 2.0f * (cs - 0.5f));
	case BLEND_LINEAR_LIGHT: return fclamp(cb + 2.0f * cs - 1.0f, 0.0f, 1.0f);
	case BLEND_PIN_LIGHT: return cs <= 0.5f ? fmin2(cb, 2.0f * cs) : fmax2(cb, 2.0f * cs - 1.0f);
	case BLEND_HARD_MIX: return vivid_light_hard_mix(cb, cs) >= 0.5f - 1e-6f ? 1.0f : 0.0f;
	case BLEND_DIFFERENCE: return fabsf(cb - cs);
	case BLEND_EXCLUSION: return cb + cs - 2.0f * cb * cs;
	case BLEND_SUBTRACT: return fmax2(cb - cs, 0.0f);
	case BLEND_DIVIDE:
		if (cs <= 0.0f) return cb <= 0.0f ? 0.0f : 1.0f;
		return fmin2(cb / cs, hi);
	case BLEND_GRAIN_EXTRACT: return fclamp(cb - cs + 0.5f, 0.0f, 1.0f);
	case BLEND_GRAIN_MERGE: return fclamp(cb + cs - 0.5f, 0.0f, 1.0f);
	default: return cs; /* non-separable: handled by blend_rgb */
	}
}

/* ---- non-separable helpers (W3C Compositing Level 1) ---- */

static inline float lum(const float c[3]) { return 0.3f * c[0] + 0.59f * c[1] + 0.11f * c[2]; }

static void clip_color(float c[3], float top) {
	float l = lum(c);
	float n = fmin2(c[0], fmin2(c[1], c[2]));
	float x = fmax2(c[0], fmax2(c[1], c[2]));
	if (n < 0.0f) {
		float d = l - n;
		for (int i = 0; i < 3; i++) c[i] = (l > 0.0f && d > 0.0f) ? l + (c[i] - l) * l / d : l;
	}
	if (x > top) {
		float d = x - l;
		for (int i = 0; i < 3; i++) c[i] = (l < top && d > 0.0f) ? l + (c[i] - l) * (top - l) / d : l;
	}
}
static void set_lum(const float c[3], float l, float out[3]) {
	float d = l - lum(c);
	out[0] = c[0] + d; out[1] = c[1] + d; out[2] = c[2] + d;
	clip_color(out, 1.0f);
}
static float sat(const float c[3]) { return fmax2(c[0], fmax2(c[1], c[2])) - fmin2(c[0], fmin2(c[1], c[2])); }
static void set_sat(const float c[3], float s, float out[3]) {
	int idx[3] = { 0, 1, 2 };
	/* stable sort of three indices by value */
	for (int i = 1; i < 3; i++)
		for (int j = i; j > 0 && c[idx[j - 1]] > c[idx[j]]; j--) { int t = idx[j]; idx[j] = idx[j - 1]; idx[j - 1] = t; }
	int imn = idx[0], imd = idx[1], imx = idx[2];
	out[0] = out[1] = out[2] = 0.0f;
	if (c[imx] > c[imn]) {
		out[imd] = (c[imd] - c[imn]) * s / (c[imx] - c[imn]);
		out[imx] = s;
	}
	out[imn] = 0.0f;
}

/* ---- GIMP HSV / HSL / CIE LCh helpers (gimpoperationlayermode-blend.c) ---- */

static void blend_hsv_hue(const float cb[3], const float cs[3], float out[3]) {
	float smin = fmin2(cs[0], fmin2(cs[1], cs[2])), smax = fmax2(cs[0], fmax2(cs[1], cs[2]));
	float sd = smax - smin;
	if (sd > 1e-6f) {
		float dmin = fmin2(cb[0], fmin2(cb[1], cb[2])), dmax = fmax2(cb[0], fmax2(cb[1], cb[2]));
		float ds = dmax > 0.0f ? (dmax - dmin) / dmax : 0.0f;
		float ratio = ds * dmax / sd, off = dmax - smax * ratio;
		for (int i = 0; i < 3; i++) out[i] = fclamp(cs[i] * ratio + off, 0.0f, 1.0f);
	} else {
		out[0] = cb[0]; out[1] = cb[1]; out[2] = cb[2];
	}
}

static void blend_hsv_sat(const float cb[3], const float cs[3], float out[3]) {
	float dmin = fmin2(cb[0], fmin2(cb[1], cb[2])), dmax = fmax2(cb[0], fmax2(cb[1], cb[2]));
	float dd = dmax - dmin;
	if (dd > 1e-6f) {
		float smin = fmin2(cs[0], fmin2(cs[1], cs[2])), smax = fmax2(cs[0], fmax2(cs[1], cs[2]));
		float ss = smax > 0.0f ? (smax - smin) / smax : 0.0f;
		float ratio = ss * dmax / dd, off = (1.0f - ratio) * dmax;
		for (int i = 0; i < 3; i++) out[i] = fclamp(cb[i] * ratio + off, 0.0f, 1.0f);
	} else {
		out[0] = dmax; out[1] = dmax; out[2] = dmax;
	}
}

static void blend_hsv_val(const float cb[3], const float cs[3], float out[3]) {
	float dv = fmax2(cb[0], fmax2(cb[1], cb[2])), sv = fmax2(cs[0], fmax2(cs[1], cs[2]));
	if (fabsf(dv) > 1e-6f) {
		float ratio = sv / dv;
		for (int i = 0; i < 3; i++) out[i] = fclamp(cb[i] * ratio, 0.0f, 1.0f);
	} else {
		out[0] = sv; out[1] = sv; out[2] = sv;
	}
}

static void blend_hsl_color(const float cb[3], const float cs[3], float out[3]) {
	float dl = 0.5f * (fmin2(cb[0], fmin2(cb[1], cb[2])) + fmax2(cb[0], fmax2(cb[1], cb[2])));
	float sl = 0.5f * (fmin2(cs[0], fmin2(cs[1], cs[2])) + fmax2(cs[0], fmax2(cs[1], cs[2])));
	if (fabsf(sl) > 1e-6f && fabsf(1.0f - sl) > 1e-6f) {
		bool dh = dl > 0.5f, sh = sl > 0.5f;
		dl = fmin2(dl, 1.0f - dl);
		sl = fmin2(sl, 1.0f - sl);
		float ratio = dl / sl, off = 0.0f;
		if (dh) off += 1.0f - 2.0f * dl;
		if (sh) off += 2.0f * dl - ratio;
		for (int i = 0; i < 3; i++) out[i] = fclamp(cs[i] * ratio + off, 0.0f, 1.0f);
	} else {
		out[0] = dl; out[1] = dl; out[2] = dl;
	}
}

static inline float srgb_to_lin(float v) {
	v = fclamp(v, 0.0f, 1.0f);
	return v <= 0.04045f ? v / 12.92f : powf((v + 0.055f) / 1.055f, 2.4f);
}
static inline float lin_to_srgb(float v) {
	v = fclamp(v, 0.0f, 1.0f);
	return v <= 0.0031308f ? 12.92f * v : 1.055f * powf(v, 1.0f / 2.4f) - 0.055f;
}
static inline float lab_f(float t) { return t > 0.008856451679f ? cbrtf(t) : 7.787037037f * t + 16.0f / 116.0f; }
static inline float lab_finv(float t) { return t > 0.2068965517f ? t * t * t : (t - 16.0f / 116.0f) / 7.787037037f; }

void color_srgb_to_lab(const float c[3], float lab[3]) {
	float r = srgb_to_lin(c[0]), g = srgb_to_lin(c[1]), b = srgb_to_lin(c[2]);
	float x = (0.4124564f * r + 0.3575761f * g + 0.1804375f * b) / 0.95047f;
	float y = (0.2126729f * r + 0.7151522f * g + 0.0721750f * b);
	float z = (0.0193339f * r + 0.1191920f * g + 0.9503041f * b) / 1.08883f;
	float fx = lab_f(x), fy = lab_f(y), fz = lab_f(z);
	lab[0] = 116.0f * fy - 16.0f;
	lab[1] = 500.0f * (fx - fy);
	lab[2] = 200.0f * (fy - fz);
}

void color_lab_to_srgb(const float lab[3], float out[3]) {
	float fy = (lab[0] + 16.0f) / 116.0f;
	float x = 0.95047f * lab_finv(lab[1] / 500.0f + fy);
	float y = lab_finv(fy);
	float z = 1.08883f * lab_finv(fy - lab[2] / 200.0f);
	out[0] = lin_to_srgb( 3.2404542f * x - 1.5371385f * y - 0.4985314f * z);
	out[1] = lin_to_srgb(-0.9692660f * x + 1.8760108f * y + 0.0415560f * z);
	out[2] = lin_to_srgb( 0.0556434f * x - 0.2040259f * y + 1.0572252f * z);
}

static void blend_lch(BlendMode m, const float cb[3], const float cs[3], float out[3]) {
	float d[3], s[3], r[3];
	color_srgb_to_lab(cb, d);
	color_srgb_to_lab(cs, s);
	r[0] = d[0]; r[1] = d[1]; r[2] = d[2];
	if (m == BLEND_LCH_HUE) {
		float c2 = hypotf(s[1], s[2]);
		if (c2 > 1e-6f) { float c1 = hypotf(d[1], d[2]); r[1] = c1 * s[1] / c2; r[2] = c1 * s[2] / c2; }
	} else if (m == BLEND_LCH_CHROMA) {
		float c1 = hypotf(d[1], d[2]);
		if (c1 > 1e-6f) { float c2 = hypotf(s[1], s[2]); r[1] = c2 * d[1] / c1; r[2] = c2 * d[2] / c1; }
	} else if (m == BLEND_LCH_COLOR) {
		r[1] = s[1]; r[2] = s[2];
	} else {
		r[0] = s[0];
	}
	color_lab_to_srgb(r, out);
}

void blend_rgb(BlendMode m, const float cb[3], const float cs[3], float out[3]) {
	float t[3];
	switch (m) {
	case BLEND_HUE: set_sat(cs, sat(cb), t); set_lum(t, lum(cb), out); return;
	case BLEND_SATURATION: set_sat(cb, sat(cs), t); set_lum(t, lum(cb), out); return;
	case BLEND_COLOR: set_lum(cs, lum(cb), out); return;
	case BLEND_LUMINOSITY: set_lum(cb, lum(cs), out); return;
	case BLEND_DARKER_COLOR: { const float *p = lum(cs) < lum(cb) ? cs : cb; out[0] = p[0]; out[1] = p[1]; out[2] = p[2]; return; }
	case BLEND_LIGHTER_COLOR: { const float *p = lum(cs) > lum(cb) ? cs : cb; out[0] = p[0]; out[1] = p[1]; out[2] = p[2]; return; }
	case BLEND_HSV_HUE: blend_hsv_hue(cb, cs, out); return;
	case BLEND_HSV_SATURATION: blend_hsv_sat(cb, cs, out); return;
	case BLEND_HSV_VALUE: blend_hsv_val(cb, cs, out); return;
	case BLEND_HSL_COLOR: blend_hsl_color(cb, cs, out); return;
	case BLEND_LCH_HUE: case BLEND_LCH_CHROMA: case BLEND_LCH_COLOR: case BLEND_LCH_LIGHTNESS:
		blend_lch(m, cb, cs, out); return;
	default:
		out[0] = blend_channel(m, cb[0], cs[0]);
		out[1] = blend_channel(m, cb[1], cs[1]);
		out[2] = blend_channel(m, cb[2], cs[2]);
	}
}

static void composite_color_erase(const float backdrop[4], const float source[4], float as, float out[4]) {
	float ab = backdrop[3];
	if (ab <= 0.0f) { memcpy(out, backdrop, 4 * sizeof(float)); return; }
	float comp_a = 0.0f, comp[3] = { 0.0f, 0.0f, 0.0f };
	for (int i = 0; i < 3; i++) {
		float col = fclamp(backdrop[i], 0.0f, 1.0f), bg = fclamp(source[i], 0.0f, 1.0f);
		if (fabsf(col - bg) > 1e-6f) {
			float a = col > bg ? (col - bg) / (1.0f - bg) : (bg - col) / bg;
			if (a > comp_a) comp_a = a;
		}
	}
	if (comp_a > 1e-6f) {
		float inv = 1.0f / comp_a;
		for (int i = 0; i < 3; i++) comp[i] = fclamp((backdrop[i] - source[i]) * inv + source[i], 0.0f, 1.0f);
	}
	float ca = comp_a * as, na = 1.0f - as + ca;
	if (ca <= 0.0f || na <= 0.0f) {
		out[0] = backdrop[0]; out[1] = backdrop[1]; out[2] = backdrop[2];
	} else {
		float ratio = ca / na;
		for (int i = 0; i < 3; i++) out[i] = comp[i] * ratio + backdrop[i] * (1.0f - ratio);
	}
	out[3] = na * ab;
}

static bool composite_special(BlendMode m, const float backdrop[4], const float source[4], float as, float out[4]) {
	float ab = backdrop[3];
	if (m == BLEND_COLOR_ERASE) { composite_color_erase(backdrop, source, as, out); return true; }
	if (m == BLEND_ERASE) {
		out[0] = backdrop[0]; out[1] = backdrop[1]; out[2] = backdrop[2]; out[3] = ab * (1.0f - as);
		return true;
	}
	if (m == BLEND_BEHIND) {
		float ao = as + (1.0f - as) * ab;
		if (ao <= 0.0f) { out[0] = out[1] = out[2] = out[3] = 0.0f; return true; }
		float r = ab / ao, cr = 1.0f - r;
		for (int i = 0; i < 3; i++) out[i] = backdrop[i] * r + source[i] * cr;
		out[3] = ao;
		return true;
	}
	if (m == BLEND_MERGE) {
		float ina = fmin2(ab, 1.0f - as), ao = ina + as;
		if (ao <= 0.0f) { memcpy(out, backdrop, 4 * sizeof(float)); return true; }
		float r = as / ao;
		for (int i = 0; i < 3; i++) out[i] = backdrop[i] + (source[i] - backdrop[i]) * r;
		out[3] = ao;
		return true;
	}
	if (m == BLEND_SPLIT) {
		out[0] = backdrop[0]; out[1] = backdrop[1]; out[2] = backdrop[2]; out[3] = fmax2(ab - as, 0.0f);
		return true;
	}
	return false;
}

void composite(BlendMode m, const float backdrop[4], const float source[4], float opacity, float out[4]) {
	float ab = backdrop[3];
	float as = source[3] * opacity;
	if (as <= 0.0f) { memcpy(out, backdrop, 4 * sizeof(float)); return; }
	if (m >= BLEND_COLOR_ERASE && composite_special(m, backdrop, source, as, out)) return;
	float ao = as + ab * (1.0f - as);
	if (ao <= 0.0f) { out[0] = out[1] = out[2] = out[3] = 0.0f; return; }
	if (ab <= 0.0f) { /* nothing below: the source colour as is (B is never used) */
		out[0] = source[0]; out[1] = source[1]; out[2] = source[2]; out[3] = ao; return;
	}
	float b[3];
	if (m == BLEND_NORMAL || m == BLEND_DISSOLVE || m == BLEND_PASS_THROUGH) { b[0] = source[0]; b[1] = source[1]; b[2] = source[2]; }
	else blend_rgb(m, backdrop, source, b);
	float inv = 1.0f / ao;
	for (int i = 0; i < 3; i++) {
		float premul = (1.0f - as) * ab * backdrop[i] + (1.0f - ab) * as * source[i] + as * ab * b[i];
		out[i] = premul * inv;
	}
	out[3] = ao;
}

void composite_atop(BlendMode m, const float backdrop[4], const float source[4], float opacity, float out[4]) {
	float as = source[3] * opacity;
	if (as <= 0.0f) { memcpy(out, backdrop, 4 * sizeof(float)); return; }
	if (m == BLEND_ERASE || m == BLEND_SPLIT || m == BLEND_BEHIND) { memcpy(out, backdrop, 4 * sizeof(float)); return; }
	if (m == BLEND_COLOR_ERASE) {
		float tmp[4];
		composite_color_erase(backdrop, source, as, tmp);
		out[0] = tmp[0]; out[1] = tmp[1]; out[2] = tmp[2]; out[3] = backdrop[3];
		return;
	}
	float b[3];
	if (m == BLEND_NORMAL || m == BLEND_MERGE) { b[0] = source[0]; b[1] = source[1]; b[2] = source[2]; }
	else blend_rgb(m, backdrop, source, b);
	for (int i = 0; i < 3; i++) out[i] = (1.0f - as) * backdrop[i] + as * b[i];
	out[3] = backdrop[3];
}

void rgb_to_hsv(const float c[3], float hsv[3]) {
	float mx = fmax2(c[0], fmax2(c[1], c[2])), mn = fmin2(c[0], fmin2(c[1], c[2]));
	float d = mx - mn, h = 0;
	if (d > 0) {
		if (mx == c[0]) h = fmodf((c[1] - c[2]) / d, 6.0f);
		else if (mx == c[1]) h = (c[2] - c[0]) / d + 2.0f;
		else h = (c[0] - c[1]) / d + 4.0f;
		h /= 6.0f;
		if (h < 0) h += 1.0f;
	}
	hsv[0] = h;
	hsv[1] = mx > 0 ? d / mx : 0;
	hsv[2] = mx;
}

void hsv_to_rgb(const float hsv[3], float c[3]) {
	float h = hsv[0] * 6.0f, s = hsv[1], v = hsv[2];
	int i = (int)floorf(h);
	float f = h - i, p = v * (1 - s), q = v * (1 - s * f), t = v * (1 - s * (1 - f));
	switch (((i % 6) + 6) % 6) {
	case 0: c[0] = v; c[1] = t; c[2] = p; break;
	case 1: c[0] = q; c[1] = v; c[2] = p; break;
	case 2: c[0] = p; c[1] = v; c[2] = t; break;
	case 3: c[0] = p; c[1] = q; c[2] = v; break;
	case 4: c[0] = t; c[1] = p; c[2] = v; break;
	default: c[0] = v; c[1] = p; c[2] = q; break;
	}
}
