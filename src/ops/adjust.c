/* Adjustment evaluation: Photoshop's tone curves and Hue/Saturation, ported from
 * photocraft-compose (`adjust/tone.rs`, `adjust/color.rs`). Every constant below comes from those
 * files, not from an approximation of ours. */
#include "adjust.h"
#include "trace/trace.h"
#include <float.h>

/* ---------------- modern Brightness/Contrast (tone.rs) ---------------- */

/* Output level of the Brightness curve's knee. */
#define BRIGHTNESS_KNEE (126.0f / 255.0f)
/* Exponent of the shadow toe in levels_gamma. */
#define LEVELS_TOE_POWER 2.2f

typedef struct {
	bool raise_it;
	float s, e, x0, alpha;
	bool hermite;
} Brightness;

/* The curve raised: a line of slope s up to the knee, then a monotone roll-off to (1, 1). */
static float brightness_raised(const Brightness *b, float x) {
	float y0 = BRIGHTNESS_KNEE;
	if (x <= b->x0) return fmin2(y0, b->s * x);
	float h = fmax2(1.0f - b->x0, 1e-6f);
	float t = fclamp((x - b->x0) / h, 0, 1);
	float y;
	if (b->hermite) {
		float t2 = t * t, t3 = t2 * t;
		y = (2 * t3 - 3 * t2 + 1) * y0 + (t3 - 2 * t2 + t) * h * b->s + (-2 * t3 + 3 * t2) + (t3 - t2) * h * b->e;
	} else {
		y = 1.0f - (1.0f - y0) * powf(1.0f - t, b->alpha);
	}
	return fclamp(y, 0, 1);
}

static Brightness brightness_new(float brightness) {
	Brightness b;
	float v = fabsf(brightness);
	b.raise_it = brightness > 0;
	b.s = powf(1.375f, v / 50.0f);
	b.e = 1.0f / (1.0f + 0.084f * v);
	b.x0 = fmin2(BRIGHTNESS_KNEE / b.s, 1.0f);
	float secant = (1.0f - BRIGHTNESS_KNEE) / fmax2(1.0f - b.x0, 1e-6f);
	float alpha = b.s / secant, beta = b.e / secant;
	b.alpha = alpha;
	b.hermite = alpha * alpha + beta * beta <= 9.0f;
	return b;
}

/* Raised is the curve; lowered is its inverse (monotone on [0,1]), by bisection. */
static float brightness_eval(const Brightness *b, float v) {
	v = fclamp(v, 0, 1);
	if (b->raise_it) return brightness_raised(b, v);
	if (v <= 0.0f || v >= 1.0f) return v;
	float lo = 0.0f, hi = 1.0f;
	for (int i = 0; i < 32; i++) {
		float mid = 0.5f * (lo + hi);
		if (brightness_raised(b, mid) < v) lo = mid;
		else hi = mid;
	}
	return 0.5f * (lo + hi);
}

/* Modern Contrast: a symmetric cubic Hermite S-curve pivoting at 0.5, pinning 0, 0.5 and 1. */
static float modern_contrast(float v, float contrast) {
	if (contrast == 0.0f) return v;
	float k = contrast / 128.0f;
	float end = 1.0f - k, mid = 1.0f + k;
	v = fclamp(v, 0, 1);
	float t = v <= 0.5f ? v / 0.5f : (1.0f - v) / 0.5f;
	float half = end * 0.5f * (t * t * t - 2 * t * t + t) + (-2 * t * t * t + 3 * t * t) * 0.5f + mid * 0.5f * (t * t * t - t * t);
	return v <= 0.5f ? half : 1.0f - half;
}

/* ---------------- Levels (tone.rs) ---------------- */

/* Levels' midtone gamma on u in 0..1: u^(1/g), except that above 1 Photoshop starts along a toe
 * a*u - b*u^q that joins the power curve with the same value and slope. */
static float levels_gamma(float u, float g) {
	float c = 1.0f / g;
	if (g <= 1.0f) return powf(u, c);
	float a = powf(2.0f, g), q = LEVELS_TOE_POWER;
	float u1 = powf((1.0f - c / q) / (a * (1.0f - 1.0f / q)), 1.0f / (1.0f - c));
	if (u >= u1 || u1 <= 0.0f) return powf(u, c);
	float b = (a * u1 - powf(u1, c)) / powf(u1, q);
	if (!isfinite(b)) return powf(u, c);
	return a * u - b * powf(u, q);
}

static float whole_level(float x, float q) { return q > 0.0f ? floorf(x * q + 0.5f) / q : x; }

/* Photoshop works on whole levels in three rounds (input stretch, gamma, output range) when the
 * document is 8- or 16-bit; a float document keeps the unrounded curve. */
static float levels_eval(const LevelsChannel *ch, float v, float q) {
	float range = fmax2(ch->in_white - ch->in_black, 1e-6f);
	float g = fmax2(ch->gamma, 0.01f);
	float u;
	if (q > 0.0f) {
		float rv = roundf(v * q) / q;
		u = floorf(fclamp((rv - ch->in_black) / range, 0, 1) * q + 0.5f + 1e-3f) / q;
	} else {
		u = fclamp((v - ch->in_black) / range, 0, 1);
	}
	float t = whole_level(levels_gamma(u, g), q);
	return whole_level(ch->out_black + t * (ch->out_white - ch->out_black), q);
}

static bool is_hdr(int quantum) { return quantum == 0; }

/* ---------------- Hue/Saturation (color.rs) ---------------- */

/* A 32-bit Colorize scales the saturation by 1 - |lightness| (colorize_saturation); 8- and
 * 16-bit documents keep the full saturation. */
static float colorize_saturation(float s, float lightness, bool colorize, int quantum) {
	if (colorize && is_hdr(quantum)) return fclamp(s, -1, 1) * (1.0f - fminf(fabsf(lightness), 1.0f));
	return s;
}

/* Hue shift in degrees, saturation and lightness in -1..1, in an 8/16-bit document: lighten
 * first, then rotate the hue and scale the saturation of the result. */
static void hue_saturation(float c[3], float hue, float s, float l) {
	float lighten = l > 0.0f ? l : 0.0f;
	float lc[3];
	for (int i = 0; i < 3; i++) lc[i] = lighten > 0 ? c[i] + (1.0f - c[i]) * lighten : c[i] * (1.0f + l);
	Hsl hsl = rgb_to_hsl(lc);
	float hh = hsl.h + hue / 360.0f;
	hh -= floorf(hh);
	float ss = s > 0.0f ? hsl.s / fmax2(1.0f - s, 1.0f / 512.0f) : hsl.s * (1.0f + s);
	hsl_to_rgb(hh, fclamp(ss, 0, 1), hsl.l, c);
}

/* ---------------- tone transfer (adjust.rs Transfer, color convert.rs) ---------------- */

static float srgb_decode(float v) { v = fmaxf(v, 0); return v <= 0.04045f ? v / 12.92f : powf((v + 0.055f) / 1.055f, 2.4f); }
static float srgb_encode(float v) { v = fmaxf(v, 0); return v <= 0.0031308f ? v * 12.92f : 1.055f * powf(v, 1.0f / 2.4f) - 0.055f; }

/* quantum 0 is a 32-bit document: its samples are linear light already and are not clipped. */
/* ---------------- Exposure (adjust.rs) ---------------- */

/* In linear light: (lin * 2^exposure + offset)^(1/gamma). RGB documents linearise through a pure
 * 2.2 power for Exposure (Transfer::for_exposure), not the sRGB curve. */
static float exposure_eval(float v, const Adjust *a, int quantum) {
	float m = powf(2.0f, a->exposure), g = fmaxf(a->exposure_gamma, 0.01f);
	if (is_hdr(quantum)) {
		float lin = v * m + a->exposure_offset;
		return g == 1.0f ? lin : copysignf(powf(fabsf(lin), 1.0f / g), lin);
	}
	float lin = fmaxf(powf(fmaxf(v, 0), 2.2f) * m + a->exposure_offset, 0.0f);
	if (g != 1.0f) lin = powf(lin, 1.0f / g);
	return fclamp(powf(fmaxf(lin, 0), 1.0f / 2.2f), 0, 1);
}

/* ---------------- Vibrance (color.rs vibrance_px, vibrance_lin) ---------------- */

static const float VIBRANCE_GREY[2] = { 0.288f, 0.712f };
static const float VIBRANCE_BOOST[7] = { 0.5001f, 0.0887f, 0.4374f, 0.7573f, -0.8113f, 0.5154f, 2.8026f };

static float hsv_hue(const float c[3], float mx, float mn) {
	float d = mx - mn, h;
	if (mx == c[0]) { h = fmodf((c[1] - c[2]) / d, 6.0f); if (h < 0) h += 6.0f; }
	else if (mx == c[1]) h = (c[2] - c[0]) / d + 2.0f;
	else h = (c[0] - c[1]) / d + 4.0f;
	return h * 60.0f;
}

static float vibrance_skin(float h) {
	if (h <= 30.0f) return 1.0f;
	if (h < 45.0f) return (45.0f - h) / 15.0f;
	if (h < 300.0f) return 0.0f;
	return (h - 300.0f) / 60.0f;
}

static void vibrance_lin(float c[3], float v) {
	float mx = fmaxf(c[0], fmaxf(c[1], c[2])), mn = fminf(c[0], fminf(c[1], c[2]));
	if (mx <= 0.0f || mx - mn <= 1e-9f) return;
	float t = 1.0f - mn / mx;
	float shape = t * (1.0f - t) * (2.0f - t + t * t) * mx * fmaxf(1.0f - mx, 0.0f);
	float t2, v2;
	if (v < 0.0f) {
		float a = -v;
		t2 = t * (1.0f - a / 4.0f) * (1.0f - a + a * t * (1.0f + t) / 2.0f);
		v2 = mx - a * shape;
	} else {
		const float *k = VIBRANCE_BOOST;
		float w = vibrance_skin(hsv_hue(c, mx, mn));
		float a = v * (1.0f - w) + 0.64f * powf(v, 1.6f) * w;
		float boost = (k[0] * a + k[1] * a * a) * powf(t, k[2]) * powf(1.0f - t, k[3]) * expf((k[4] + k[5] * a + k[6] * (1.0f - t)) * fmaxf(1.0f - mx, 0.0f));
		t2 = fminf(t * (1.0f + boost), 1.0f);
		v2 = mx + v / 4.0f * shape;
	}
	float m2 = v2 * (1.0f - t2), s = (v2 - m2) / (mx - mn);
	for (int i = 0; i < 3; i++) c[i] = m2 + (c[i] - mn) * s;
}

/* Vibrance then Saturation, both in linear light through the document's tone curve (sRGB). */
static void vibrance_px(float c[3], const Adjust *a, int quantum) {
	bool hdr = is_hdr(quantum);
	float hi = hdr ? INFINITY : 1.0f, v = a->vibrance / 100.0f, s = a->vibrance_saturation / 100.0f;
	float l[3];
	for (int i = 0; i < 3; i++) l[i] = hdr ? fmaxf(c[i], 0) : srgb_decode(c[i]);
	if (v != 0.0f) vibrance_lin(l, v);
	if (s != 0.0f) {
		float g = VIBRANCE_GREY[0] * l[0] + VIBRANCE_GREY[1] * l[1];
		for (int i = 0; i < 3; i++) l[i] = fclamp(g + (1.0f + s) * (l[i] - g), 0, hi);
	}
	for (int i = 0; i < 3; i++) {
		float x = fclamp(l[i], 0, hi);
		c[i] = hdr ? x : srgb_encode(x);
	}
}

/* ---------------- luminosity and W3C SetLum/ClipColor (color/blend.rs) ---------------- */

static float lum(const float c[3]) { return 0.3f * c[0] + 0.59f * c[1] + 0.11f * c[2]; }

/* ClipColor: moves c towards its grey until every channel is inside 0..top, keeping the
 * luminosity. A colour whose luminosity is itself out of range becomes its grey: the plain
 * formula turned such colours inside out, and for a grey it divided by rounding noise. */
static void clip_color(float c[3], float top) {
	float l = lum(c), n = fminf(fminf(c[0], c[1]), c[2]), x = fmaxf(fmaxf(c[0], c[1]), c[2]);
	if (n < 0.0f) {
		float d = l - n;
		for (int i = 0; i < 3; i++) c[i] = (l > 0.0f && d > 0.0f) ? l + (c[i] - l) * l / d : l;
	}
	if (x > top) {
		float d = x - l;
		for (int i = 0; i < 3; i++) c[i] = (l < top && d > 0.0f) ? l + (c[i] - l) * (top - l) / d : l;
	}
}

/* c with its luminosity moved to l, clipped back into gamut towards grey (SetLum). */
static void set_lum_top(float c[3], float l, float top) {
	float d = l - lum(c);
	c[0] += d;
	c[1] += d;
	c[2] += d;
	clip_color(c, top);
}

static void set_lum(float c[3], float l) { set_lum_top(c, l, 1.0f); }

/* ---------------- Color Balance (color.rs BalanceCurve) ---------------- */

typedef struct { float b, w, e; bool knee; float u0, s0, p, d; } BalanceCurve;

static BalanceCurve balance_curve(const float tones[3][3], bool preserve, int ch) {
	float t[3][3];
	for (int i = 0; i < 3; i++)
		for (int j = 0; j < 3; j++) t[i][j] = isfinite(tones[i][j]) ? fclamp(tones[i][j], -100, 100) : 0.0f;
	float black, white, m;
	if (preserve) {
		float smax = fmaxf(t[0][0], fmaxf(t[0][1], t[0][2]));
		float hmin = fminf(t[2][0], fminf(t[2][1], t[2][2]));
		float mmax = fmaxf(t[1][0], fmaxf(t[1][1], t[1][2])), mmin = fminf(t[1][0], fminf(t[1][1], t[1][2]));
		black = smax - t[0][ch];
		white = t[2][ch] - hmin;
		m = t[1][ch] - (mmax + mmin) / 2.0f;
	} else {
		black = fmaxf(-t[0][ch], 0.0f);
		white = fmaxf(t[2][ch], 0.0f);
		m = t[1][ch] + (t[0][ch] + t[2][ch]) / 2.0f;
	}
	BalanceCurve c = { black / 255.0f, 1.0f - white / 255.0f, 0, false, 0, 0, 0, 0 };
	float gamma = powf(2.0f, m / 100.0f);
	c.e = 1.0f / fmaxf(gamma, 0.01f);
	if (gamma > 1.0f) { /* start at slope 2^gamma and join the power curve in a cubic Hermite */
		float s0 = powf(2.0f, gamma);
		float u0 = fminf(2.0f * powf(s0, 1.0f / (c.e - 1.0f)), 1.0f);
		if (!isnan(u0) && u0 > 0.0f) {
			c.knee = true;
			c.u0 = u0; c.s0 = s0; c.p = powf(u0, c.e); c.d = c.e * powf(u0, c.e - 1.0f);
		}
	}
	return c;
}

static float balance_eval(const BalanceCurve *c, float v) {
	v = isfinite(v) ? fclamp(v, 0, 1) : 0.0f;
	if (v >= c->w) return 1.0f;
	if (v <= c->b) return 0.0f;
	float u = (v - c->b) / (c->w - c->b);
	if (c->knee && u < c->u0) {
		float t = u / c->u0, t2 = t * t, t3 = t2 * t;
		return fclamp((t3 - 2 * t2 + t) * c->u0 * c->s0 + (3 * t2 - 2 * t3) * c->p + (t3 - t2) * c->u0 * c->d, 0, 1);
	}
	return powf(u, c->e);
}

/* ---------------- Black & White, Posterize, Threshold ---------------- */

/* Grey = smallest channel + the secondary part (middle - smallest) and the primary part
 * (largest - middle) weighted by their sliders (color.rs black_white_gray). */
static float black_white_gray(const float c[3], const float w[6]) {
	float r = c[0], g = c[1], b = c[2];
	float mx = fmaxf(r, fmaxf(g, b)), mn = fminf(r, fminf(g, b)), mid = r + g + b - mx - mn;
	int primary = (r >= g && r >= b) ? 0 : (g >= b ? 2 : 4);
	int secondary = (b <= r && b <= g) ? 1 : (r <= g ? 3 : 5);
	return mn + (mid - mn) * w[secondary] / 100.0f + (mx - mid) * w[primary] / 100.0f;
}

/* Photoshop posterize (tone.rs posterize_in): n equal bins over the sample range. 16-bit
 * documents bin the 16-bit sample and land on 8-bit levels through a 16-bit step. */
static float posterize_in(float v, float levels, int quantum) {
	double n = fmin(fmax(floor(levels + 0.5), 2.0), 255.0);
	if (quantum == 65535) {
		double x = floor(fmin(fmax(v, 0.0), 1.0) * 32768.0 + 0.5);
		double bin = fmin(floor(x * n / 32768.0), n - 1.0);
		double step = floor(bin * 32768.0 / (n - 1.0));
		return (float)(floor((step * 255.0 + 16384.0) / 32768.0) / 255.0);
	}
	float x = floorf(fclamp(v, 0, 1) * 255.0f + 0.5f);
	float bin = fminf(floorf(x * (float)n / 256.0f), (float)n - 1.0f);
	return floorf(bin * 255.0f / ((float)n - 1.0f)) / 255.0f;
}

/* Threshold splits on the luminosity 0.30 R + 0.59 G + 0.11 B of whole samples
 * (channels.rs threshold_white). */
static bool threshold_white(const float c[3], float level, int quantum) {
	float t = floorf(level * 255.0f + 0.5f);
	if (is_hdr(quantum)) return (0.3f * c[0] + 0.59f * c[1] + 0.11f * c[2]) * 255.0f >= t;
	float q = quantum == 65535 ? 32768.0f : 255.0f, sum = 0;
	const float wt[3] = { 30, 59, 11 };
	for (int i = 0; i < 3; i++) sum += wt[i] * floorf(fclamp(c[i], 0, 1) * q + 0.5f);
	if (quantum == 65535) return sum >= 100.0f * floorf(t * 32768.0f / 255.0f + 0.5f);
	return sum > 100.0f * t - 50.0f;
}

/* ---------------- Photo Filter (color.rs photo_filter_matrix) ---------------- */

/* D50 white and the Bradford-adapted sRGB <-> D50 XYZ matrices (color/convert.rs). */
static const float D50[3] = { 0.96422f, 1.0f, 0.82521f };
static const float SRGB_TO_XYZ_D50[3][3] = {
	{ 0.436074f, 0.385064f, 0.143080f },
	{ 0.222504f, 0.716878f, 0.060618f },
	{ 0.013932f, 0.097104f, 0.714173f },
};
static const float XYZ_D50_TO_SRGB[3][3] = {
	{ 3.133856f, -1.616867f, -0.490615f },
	{ -0.978768f, 1.916142f, 0.033454f },
	{ 0.071945f, -0.228991f, 1.405243f },
};

static void mat3_mul(const float m[3][3], const float v[3], float out[3]) {
	for (int r = 0; r < 3; r++) out[r] = m[r][0] * v[0] + m[r][1] * v[1] + m[r][2] * v[2];
}

/* Photoshop multiplies the pixel's D50 XYZ, relative to white, by the filter colour's, mixed in
 * by the density: a fixed linear map, so it is folded into one matrix. normalize_y keeps the
 * luminance Y (32-bit Preserve Luminosity); 8/16-bit documents instead restore the encoded
 * luminosity afterwards, like the Luminosity blend mode. */
static void photo_filter_matrix(const float color[3], float density, bool normalize_y, float m[3][3]) {
	float d = isfinite(density) ? fclamp(density, 0, 1) : 0.0f;
	float lin[3] = { srgb_decode(fclamp(color[0], 0, 1)), srgb_decode(fclamp(color[1], 0, 1)), srgb_decode(fclamp(color[2], 0, 1)) };
	float xyz[3], s[3];
	mat3_mul(SRGB_TO_XYZ_D50, lin, xyz);
	for (int i = 0; i < 3; i++) s[i] = 1.0f - d + d * xyz[i] / D50[i];
	float y = s[1];
	if (normalize_y && y > 1e-6f) for (int i = 0; i < 3; i++) s[i] /= y;
	for (int r = 0; r < 3; r++)
		for (int c = 0; c < 3; c++)
			m[r][c] = XYZ_D50_TO_SRGB[r][0] * s[0] * SRGB_TO_XYZ_D50[0][c] + XYZ_D50_TO_SRGB[r][1] * s[1] * SRGB_TO_XYZ_D50[1][c] +
				XYZ_D50_TO_SRGB[r][2] * s[2] * SRGB_TO_XYZ_D50[2][c];
}

/* ---------------- the public table ---------------- */

const char *adjust_name(AdjustKind k) {
	switch (k) {
	case ADJ_INVERT: return "Invert";
	case ADJ_DESATURATE: return "Desaturate";
	case ADJ_BRIGHTNESS_CONTRAST: return "Brightness/Contrast";
	case ADJ_LEVELS: return "Levels";
	case ADJ_HUE_SATURATION: return "Hue/Saturation";
	case ADJ_EXPOSURE: return "Exposure";
	case ADJ_VIBRANCE: return "Vibrance";
	case ADJ_COLOR_BALANCE: return "Color Balance";
	case ADJ_BLACK_WHITE: return "Black & White";
	case ADJ_POSTERIZE: return "Posterize";
	case ADJ_THRESHOLD: return "Threshold";
	case ADJ_CURVES: return "Curves";
	case ADJ_PHOTO_FILTER: return "Photo Filter";
	case ADJ_CHANNEL_MIXER: return "Channel Mixer";
	case ADJ_SELECTIVE_COLOR: return "Selective Color";
	case ADJ_GRADIENT_MAP: return "Gradient Map";
	case ADJ_COLOR_LOOKUP: return "Color Lookup";
	case ADJ_EQUALIZE: return "Equalize";
	case ADJ_PHOTO_LOOK: return "Photo Look";
	default: return "";
	}
}

bool adjust_has_params(AdjustKind k) {
	return k != ADJ_NONE && k != ADJ_INVERT && k != ADJ_DESATURATE && k != ADJ_EQUALIZE && k < ADJ_KIND_COUNT;
}

/* Per-channel tone curves go through the memoised table; Posterize and Threshold stay per pixel
 * because a table interpolated between entries would blur their steps. */
bool adjust_needs_lut(AdjustKind k) {
	return k == ADJ_INVERT || k == ADJ_BRIGHTNESS_CONTRAST || k == ADJ_LEVELS || k == ADJ_COLOR_BALANCE || k == ADJ_CURVES || k == ADJ_EXPOSURE;
}

static LevelsChannel levels_identity(void) {
	LevelsChannel c = { 0.0f, 1.0f, 1.0f, 0.0f, 1.0f };
	return c;
}

Adjust adjust_default(AdjustKind k) {
	Adjust a;
	memset(&a, 0, sizeof a);
	a.kind = k;
	for (int i = 0; i < 4; i++) { a.levels[i] = levels_identity(); curve_identity(&a.curve[i]); }
	/* PhotoCraft's defaults (adjust_params.rs) */
	a.exposure_gamma = 1.0f;
	static const float BW_DEFAULTS[6] = { 40, 60, 40, 60, 20, 80 };
	memcpy(a.bw, BW_DEFAULTS, sizeof a.bw);
	a.posterize = 4;
	a.threshold = 128.0f / 255.0f;
	a.balance_preserve = true;
	/* PhotoCraft's defaults (adjust_params.rs): Warming Filter (85) at 25 %, Preserve Luminosity */
	a.filter_color[0] = 236.0f / 255.0f;
	a.filter_color[1] = 138.0f / 255.0f;
	a.filter_color[2] = 0.0f;
	a.filter_density = 0.25f;
	a.filter_preserve = true;
	for (int i = 0; i < 3; i++) a.mixer[i][i] = 1.0f; /* the identity matrix */
	/* Photoshop's default tint is a light sepia (adjust_params.rs), off until Tint is ticked */
	a.bw_tint[0] = 0.882f;
	a.bw_tint[1] = 0.827f;
	a.bw_tint[2] = 0.702f;
	a.sel_relative = true; /* Photoshop's default method */
	/* Gradient Map's default stops are black to white (adjust_params.rs gradientMap) */
	a.grad_stop[1][0] = a.grad_stop[1][1] = a.grad_stop[1][2] = 1.0f;
	a.lut_strength = 1.0f; adj_look_init_defaults(&a); if (k == ADJ_PHOTO_LOOK) adj_look_apply_preset(&a, 1);
	return a;
}

static bool levels_identity_p(const LevelsChannel *c) {
	LevelsChannel d = levels_identity();
	return c->in_black == d.in_black && c->in_white == d.in_white && c->gamma == d.gamma &&
		c->out_black == d.out_black && c->out_white == d.out_white;
}

bool adjust_is_identity(const Adjust *a) {
	if (!a || a->kind == ADJ_NONE) return true;
	switch (a->kind) {
	case ADJ_INVERT: case ADJ_DESATURATE: return false;
	case ADJ_BRIGHTNESS_CONTRAST: return a->brightness == 0 && a->contrast == 0;
	case ADJ_LEVELS:
		for (int i = 0; i < 4; i++) if (!levels_identity_p(&a->levels[i])) return false;
		return true;
	case ADJ_HUE_SATURATION:
		if (a->hs_colorize) return false; /* Colorize paints the hue and saturation */
		for (int i = 0; i < 6; i++)
			if (a->hs_range[i].hue != 0 || a->hs_range[i].saturation != 0 || a->hs_range[i].lightness != 0) return false;
		return a->hue == 0 && a->saturation == 0 && a->lightness == 0;
	case ADJ_EXPOSURE: return a->exposure == 0 && a->exposure_offset == 0 && a->exposure_gamma == 1;
	case ADJ_VIBRANCE: return a->vibrance == 0 && a->vibrance_saturation == 0;
	case ADJ_COLOR_BALANCE:
		for (int i = 0; i < 3; i++)
			for (int j = 0; j < 3; j++) if (a->balance[i][j] != 0) return false;
		return true;
	case ADJ_CURVES:
		for (int i = 0; i < 4; i++) if (!curve_is_identity(&a->curve[i])) return false;
		return true;
	case ADJ_PHOTO_FILTER: return a->filter_density == 0.0f; /* no filter colour mixed in */
	case ADJ_CHANNEL_MIXER:
		if (a->mixer_mono) return false; /* grey from one row is a change whatever the row */
		for (int i = 0; i < 3; i++)
			for (int j = 0; j < 4; j++) if (a->mixer[i][j] != (i == j ? 1.0f : 0.0f)) return false;
		return true;
	case ADJ_SELECTIVE_COLOR: /* every range at zero leaves the pixel alone, whatever the method */
		for (int i = 0; i < 9; i++)
			for (int j = 0; j < 4; j++) if (a->sel[i][j] != 0) return false;
		return true;
	case ADJ_GRADIENT_MAP:
		/* black to white is grey, not the pixel: only a plain foreground-to-background map
		 * that reads the pixel back unchanged counts as identity */
		return false;
	case ADJ_COLOR_LOOKUP:
		if (a->lut_strength <= 0.0f) return true;
		return a->lut_preset <= 0 && !a->lut_path[0];
	case ADJ_EQUALIZE: return false;
	case ADJ_PHOTO_LOOK: return adj_look_is_identity(a);
	default: return false; /* Black & White, Posterize, Threshold always change something */
	}
}

bool adjust_equal(const Adjust *a, const Adjust *b) {
	if (a->kind != b->kind) return false;
	if (a->brightness != b->brightness || a->contrast != b->contrast) return false;
	if (a->hue != b->hue || a->saturation != b->saturation || a->lightness != b->lightness) return false;
	for (int i = 0; i < 4; i++) {
		const LevelsChannel *x = &a->levels[i], *y = &b->levels[i];
		if (x->in_black != y->in_black || x->in_white != y->in_white || x->gamma != y->gamma ||
			x->out_black != y->out_black || x->out_white != y->out_white) return false;
	}
	if (a->exposure != b->exposure || a->exposure_offset != b->exposure_offset || a->exposure_gamma != b->exposure_gamma) return false;
	if (a->vibrance != b->vibrance || a->vibrance_saturation != b->vibrance_saturation) return false;
	if (memcmp(a->balance, b->balance, sizeof a->balance) || a->balance_preserve != b->balance_preserve) return false;
	if (memcmp(a->bw, b->bw, sizeof a->bw)) return false;
	for (int i = 0; i < 4; i++) if (!curve_equal(&a->curve[i], &b->curve[i])) return false;
	if (memcmp(a->filter_color, b->filter_color, sizeof a->filter_color) || a->filter_density != b->filter_density ||
		a->filter_preserve != b->filter_preserve) return false;
	if (memcmp(a->mixer, b->mixer, sizeof a->mixer) || a->mixer_mono != b->mixer_mono) return false;
	if (memcmp(a->bw_tint, b->bw_tint, sizeof a->bw_tint) || a->bw_tint_on != b->bw_tint_on) return false;
	if (a->hs_colorize != b->hs_colorize || memcmp(a->hs_range, b->hs_range, sizeof a->hs_range)) return false;
	if (memcmp(a->sel, b->sel, sizeof a->sel) || a->sel_relative != b->sel_relative) return false;
	if (memcmp(a->grad_stop, b->grad_stop, sizeof a->grad_stop) ||
		a->grad_reverse != b->grad_reverse || a->grad_dither != b->grad_dither || a->grad_n != b->grad_n) return false;
	if (a->grad_n > 0 && (a->grad_method != b->grad_method || a->grad_smooth != b->grad_smooth ||
		memcmp(a->grad_stops, b->grad_stops, (size_t)a->grad_n * 12) ||
		memcmp(a->grad_pos, b->grad_pos, (size_t)a->grad_n * 4) ||
		memcmp(a->grad_mid, b->grad_mid, (size_t)a->grad_n * 4))) return false;
	if (a->lut_preset != b->lut_preset || a->lut_tetrahedral != b->lut_tetrahedral ||
		a->lut_dither != b->lut_dither || a->lut_strength != b->lut_strength ||
		strcmp(a->lut_path, b->lut_path) != 0 || !adj_look_equal(a, b)) return false;
	return a->posterize == b->posterize && a->threshold == b->threshold;
}

uint64_t adjust_fingerprint(const Adjust *a) {
	const uint32_t *w = (const uint32_t *)a;
	uint64_t h = 1469598103934665603ull;
	for (size_t i = 0; i < sizeof *a / sizeof *w; i++) { h ^= w[i]; h *= 1099511628211ull; }
	return h;
}

bool adjust_lut_build(AdjustLut *t, const Adjust *a, int quantum) {
	if (!a || !adjust_needs_lut(a->kind)) return false;
	float q = quantum > 1 ? (float)quantum : 0.0f;
	Brightness br;
	if (a->kind == ADJ_BRIGHTNESS_CONTRAST && a->brightness != 0.0f) br = brightness_new(a->brightness);
	CurveSpline cs[4]; /* the spline solve once per channel, not once per sample */
	if (a->kind == ADJ_CURVES) for (int i = 0; i < 4; i++) curve_spline_init(&cs[i], &a->curve[i]);
	for (int ch = 0; ch < 3; ch++) {
		BalanceCurve bc = { 0 };
		if (a->kind == ADJ_COLOR_BALANCE) bc = balance_curve(a->balance, a->balance_preserve, ch);
		for (int k = 0; k < ADJ_LUT_SIZE; k++) {
			float v = (float)k / (float)(ADJ_LUT_SIZE - 1), o;
			switch (a->kind) {
			case ADJ_INVERT: o = 1.0f - v; break;
			case ADJ_EXPOSURE: o = exposure_eval(v, a, quantum); break;
			case ADJ_COLOR_BALANCE: o = balance_eval(&bc, v); break;
			case ADJ_BRIGHTNESS_CONTRAST:
				o = a->brightness == 0.0f ? v : brightness_eval(&br, v);
				o = modern_contrast(o, a->contrast);
				break;
			case ADJ_CURVES: /* the channel's own curve, then the master (tone.rs tone_luts) */
				o = curve_spline_at(&cs[ch + 1], v);
				o = curve_spline_at(&cs[0], o);
				break;
			default: /* ADJ_LEVELS: the channel's own curve, then the composite channel */
				o = levels_eval(&a->levels[ch + 1], v, q);
				o = levels_eval(&a->levels[0], o, q);
				break;
			}
			t->ch[ch][k] = fclamp(o, 0, 1);
		}
	}
	return true;
}

float adjust_lut_at(const AdjustLut *t, int channel, float v) {
	float x = fclamp(isfinite(v) ? v : 0.0f, 0, 1) * (float)(ADJ_LUT_SIZE - 1);
	int i = (int)x, j = imin(i + 1, ADJ_LUT_SIZE - 1);
	return t->ch[channel][i] * (1.0f - (x - (float)i)) + t->ch[channel][j] * (x - (float)i);
}

/* The curve tables, memoised per worker (keyed on every field the table reads). */
#define ADJ_MEMO_SLOTS 32
typedef struct { uint64_t fp; int quantum; uint32_t stamp; bool valid; AdjustLut lut; } AdjustMemo;
static AdjustMemo g_memo[PAR_MAX_THREADS][ADJ_MEMO_SLOTS];
static uint32_t g_memo_clock[PAR_MAX_THREADS];

static const AdjustLut *lut_for(const Adjust *a, int quantum) {
	int wi = par_worker_index();
	int w = (wi >= 0 && wi < PAR_MAX_THREADS) ? wi : 0;
	AdjustMemo *slots = g_memo[w];
	uint64_t fp = adjust_fingerprint(a);
	int victim = 0;
	for (int s = 0; s < ADJ_MEMO_SLOTS; s++) {
		if (slots[s].valid && slots[s].fp == fp && slots[s].quantum == quantum) {
			slots[s].stamp = ++g_memo_clock[w];
			PC_COUNT(C_ADJ_LUT_HIT, 1);
			return &slots[s].lut;
		}
		if (!slots[s].valid || (slots[victim].valid && slots[s].stamp < slots[victim].stamp)) victim = s;
	}
	PC_COUNT(C_ADJ_LUT_MISS, 1);
	AdjustMemo *m = &slots[victim];
	m->valid = adjust_lut_build(&m->lut, a, quantum);
	m->fp = fp; m->quantum = quantum; m->stamp = ++g_memo_clock[w];
	return m->valid ? &m->lut : NULL;
}

/* What one buffer's evaluation needs beyond its parameters: Photo Filter's folded matrix, worked
 * out once per buffer rather than once per pixel. */
typedef struct { const Adjust *a; int quantum; bool grad_ex, lut_ex; float photo[3][3]; float mixer[3][4]; } PixelCtx;

static void photo_filter_px(const PixelCtx *c, float px[3]);
static void channel_mixer_px(const PixelCtx *c, float px[3]);
static void selective_color_px(const Adjust *a, float c[3]);
static void gradient_map_px(const PixelCtx *c, float px[3], float dith);

static void pixel_ctx_init(PixelCtx *c, const Adjust *a, int quantum) {
	c->a = a; c->quantum = quantum;
	c->grad_ex = a->kind == ADJ_GRADIENT_MAP;
	c->lut_ex = a->kind == ADJ_COLOR_LOOKUP; /* once per buffer, not per pixel */
	if (a->kind == ADJ_PHOTO_FILTER)
		photo_filter_matrix(a->filter_color, a->filter_density, a->filter_preserve && is_hdr(quantum), c->photo);
	if (a->kind == ADJ_CHANNEL_MIXER)
		for (int ch = 0; ch < 3; ch++) {
			const float *m = a->mixer[a->mixer_mono ? 0 : ch];
			for (int k = 0; k < 3; k++) c->mixer[ch][k] = is_hdr(quantum) ? truncf(m[k] * 1024.0f) / 1024.0f : m[k];
			c->mixer[ch][3] = is_hdr(quantum) ? m[3] * 255.0f / 512.0f : m[3];
		}
}

static void adjust_pixel(float *p, const PixelCtx *c, float dither) {
	const Adjust *a = c->a;
	int quantum = c->quantum;
	switch (a->kind) {
	case ADJ_EXPOSURE:
		for (int c = 0; c < 3; c++) p[c] = exposure_eval(p[c], a, quantum);
		break;
	case ADJ_VIBRANCE:
		vibrance_px(p, a, quantum);
		break;
	case ADJ_PHOTO_FILTER:
		photo_filter_px(c, p);
		break;
	case ADJ_CHANNEL_MIXER:
		channel_mixer_px(c, p);
		break;
	case ADJ_SELECTIVE_COLOR:
		selective_color_px(a, p);
		break;
	case ADJ_GRADIENT_MAP:
		gradient_map_px(c, p, dither);
		break;
	case ADJ_COLOR_LOOKUP:
		if (c->lut_ex) adj_lut3d_px(a, p, dither);
		break;
	case ADJ_BLACK_WHITE: { /* 32-bit greys keep superwhites up to 16 (color.rs) */
		float g = fclamp(black_white_gray(p, a->bw), 0, is_hdr(quantum) ? 16.0f : 1.0f);
		if (!a->bw_tint_on) {
			p[0] = p[1] = p[2] = g;
			break;
		}
		/* Tinted like the Color blend mode: the tint's hue and saturation at the grey's
		 * luminosity (SetLum + ClipColor). 32-bit documents clip nothing, as the blend mode. */
		float t[3] = { a->bw_tint[0], a->bw_tint[1], a->bw_tint[2] };
		if (is_hdr(quantum)) set_lum_top(t, g, FLT_MAX);
		else {
			set_lum(t, g);
			for (int i = 0; i < 3; i++) t[i] = fclamp(t[i], 0, 1);
		}
		for (int i = 0; i < 3; i++) p[i] = t[i];
		break;
	}
	case ADJ_POSTERIZE:
		for (int c = 0; c < 3; c++) p[c] = posterize_in(p[c], a->posterize, quantum);
		break;
	case ADJ_THRESHOLD: {
		float v = threshold_white(p, a->threshold, quantum) ? 1.0f : 0.0f;
		p[0] = p[1] = p[2] = v;
		break;
	}
	case ADJ_DESATURATE: {
		float g = 0.299f * p[0] + 0.587f * p[1] + 0.114f * p[2];
		p[0] = p[1] = p[2] = g;
		break;
	}
	case ADJ_HUE_SATURATION: {
		float dh = 0.0f, ds = 0.0f, dl = 0.0f;
		if (!a->hs_colorize) { /* the ranges follow the pixel's original hue, however dull it is */
			Hsl hsl = rgb_to_hsl(p);
			float off[3];
			hue_range_offsets(a, hsl.h * 360.0f, off);
			dh = off[0];
			ds = off[1];
			dl = off[2];
		}
		float l = fclamp(a->lightness / 100.0f, -1, 1);
		float sat = colorize_saturation(fclamp(a->saturation / 100.0f + ds, -1, 1), l, a->hs_colorize, quantum);
		if (a->hs_colorize) hue_colorize(p, a->hue + dh, sat, l);
		else hue_saturation(p, a->hue + dh, sat, l);
		range_lightness(p, dl);
		break;
	}
	default: break;
	}
}

/* Photo Filter on one pixel: the folded matrix in linear light, then the encoded luminosity put
 * back in an 8/16-bit document; a 32-bit document keeps its linear samples unclipped. */
static void photo_filter_px(const PixelCtx *c, float px[3]) {
	float src[3] = { px[0], px[1], px[2] }, f[3];
	if (is_hdr(c->quantum)) {
		mat3_mul(c->photo, src, f);
	} else {
		float lin[3] = { srgb_decode(src[0]), srgb_decode(src[1]), srgb_decode(src[2]) };
		mat3_mul(c->photo, lin, f);
		for (int i = 0; i < 3; i++) f[i] = srgb_encode(f[i]);
		if (c->a->filter_preserve) set_lum(f, lum(src));
		for (int i = 0; i < 3; i++) f[i] = fclamp(f[i], 0, 1);
	}
	for (int i = 0; i < 3; i++) px[i] = f[i];
}

/* How much a colour belongs to each Selective Color range (color.rs selective_color_weights):
 * reds, yellows, greens, cyans, blues and magentas by chroma within the hue sector, then whites,
 * neutrals and blacks by lightness. */
static void selective_weights(const float c[3], float w[9]) {
	float mx = fmaxf(c[0], fmaxf(c[1], c[2])), mn = fminf(c[0], fminf(c[1], c[2]));
	float mid = c[0] + c[1] + c[2] - mx - mn;
	float top[3], bottom[3];
	for (int i = 0; i < 3; i++) {
		top[i] = c[i] >= mx ? mx - mid : 0.0f;
		bottom[i] = c[i] <= mn ? mid - mn : 0.0f;
	}
	w[0] = top[0];    /* reds */
	w[1] = bottom[2]; /* yellows */
	w[2] = top[1];    /* greens */
	w[3] = bottom[0]; /* cyans */
	w[4] = top[2];    /* blues */
	w[5] = bottom[1]; /* magentas */
	w[6] = fmaxf((mn - 0.5f) * 2.0f, 0.0f);
	w[7] = fclamp(1.0f - fabsf(mx - 0.5f) - fabsf(mn - 0.5f), 0, 1);
	w[8] = fmaxf((0.5f - mx) * 2.0f, 0.0f);
}

/* Selective Color on one pixel (color.rs selective_color): each range shifts the cyan, magenta and
 * yellow ink (1 - R, G, B) by its percentage plus its black percentage, weighted by the pixel's
 * membership. Relative scales the shift by the ink present; Absolute by the room the ink has. */
static void selective_color_px(const Adjust *a, float c[3]) {
	float w[9], delta[3] = { 0, 0, 0 };
	selective_weights(c, w);
	for (int r = 0; r < 9; r++) {
		if (w[r] <= 0.0f) continue;
		for (int i = 0; i < 3; i++) {
			float ink = 1.0f - c[i], d = (a->sel[r][i] + a->sel[r][3]) / 100.0f;
			if (a->sel_relative) d *= ink;
			else if (d > 0.0f) d *= fminf(2.0f * (1.0f - ink), 1.0f);
			else d *= fminf(2.0f * ink, 1.0f);
			delta[i] += d * w[r];
		}
	}
	for (int i = 0; i < 3; i++) c[i] = fclamp(c[i] - delta[i], 0, 1);
}

/* Gradient Map on one pixel (adjust.rs GradientMap): the W3C luminosity picks the colour of the
 * two stops, Reverse flips it and Dither adds half a level of ordered noise. A 32-bit document
 * keeps a stop outside 0..1 as it is when it does not dither, as the reference does. */
static void gradient_map_px(const PixelCtx *ctx, float c[3], float dith) {
	const Adjust *a = ctx->a;
	float t = fclamp(lum(c), 0, 1), g[3];
	if (a->grad_reverse) t = 1.0f - t;
	if (ctx->grad_ex && a->grad_baked_n >= 2) adj_grad_eval(a, t, g);
	else for (int i = 0; i < 3; i++) g[i] = a->grad_stop[0][i] + (a->grad_stop[1][i] - a->grad_stop[0][i]) * t;
	for (int i = 0; i < 3; i++) c[i] = dith != 0.0f ? fclamp(g[i] + dith, 0, 1) : g[i];
}

/* The Channel Mixer on one pixel (adjust.rs): each output is its row's weighted sum and its
 * constant, clamped in an 8/16-bit document and unclipped at 32 bits. The rows are already cut
 * for the document's depth by pixel_ctx_init. */
static void channel_mixer_px(const PixelCtx *c, float px[3]) {
	float out[3];
	for (int ch = 0; ch < 3; ch++) { const float *m = c->mixer[ch]; out[ch] = m[0] * px[0] + m[1] * px[1] + m[2] * px[2] + m[3]; if (!is_hdr(c->quantum)) out[ch] = fclamp(out[ch], 0, 1); }
	for (int ch = 0; ch < 3; ch++) px[ch] = out[ch];
}
void adjust_apply(float *rgba, int n, const Adjust *a, float mix, const float *coverage, int quantum) {
	if (!a || a->kind == ADJ_NONE || mix <= 0.0f || adjust_is_identity(a)) return;
	if (a->kind == ADJ_EQUALIZE) { adj_equalize_buf(rgba, n, mix, coverage); return; }
	if (a->kind == ADJ_COLOR_LOOKUP) { adj_lut3d_buf(rgba, n, a, mix, coverage); PC_COUNT(C_ADJUST_PIXELS, n); return; }
	if (a->kind == ADJ_PHOTO_LOOK) { adj_look_buf(rgba, n, a, mix, coverage); return; }
	const AdjustLut *lut = (adjust_needs_lut(a->kind) && !(a->kind == ADJ_EXPOSURE && is_hdr(quantum))) ? lut_for(a, quantum) : NULL;
	if (lut) {
		for (int i = 0; i < n; i++) {
			float *p = rgba + (size_t)i * 4;
			if (p[3] <= 0.0f) continue;
			float m = coverage ? mix * coverage[i] : mix;
			if (m > 0.0f) for (int c = 0; c < 3; c++) p[c] += (adjust_lut_at(lut, c, p[c]) - p[c]) * m;
		}
	} else {
		PixelCtx ctx; pixel_ctx_init(&ctx, a, quantum);
		for (int i = 0; i < n; i++) {
			float *p = rgba + (size_t)i * 4;
			if (p[3] <= 0.0f) continue;
			float m = coverage ? mix * coverage[i] : mix;
			if (m > 0.0f) {
				float o[4] = { p[0], p[1], p[2], p[3] };
				float dith = a->kind == ADJ_GRADIENT_MAP && a->grad_dither ? bayer4(i & 3, (i >> 2) & 3) / 255.0f : 0.0f;
				adjust_pixel(o, &ctx, dith);
				for (int c = 0; c < 3; c++) p[c] += (o[c] - p[c]) * m;
			}
		}
	}
	PC_COUNT(C_ADJUST_PIXELS, n);
}
