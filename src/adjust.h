/* Adjustment parameters and their evaluation (port of the parts of photocraft-compose's `adjust`
 * module this build uses). Data plus pure math on straight RGBA floats, so doc.h (L1) can hold an
 * adjustment layer without depending on the compositor. */
#ifndef PC_ADJUST_H
#define PC_ADJUST_H

#include "base.h"

typedef enum {
	ADJ_NONE = 0,
	ADJ_INVERT, ADJ_DESATURATE,
	ADJ_BRIGHTNESS_CONTRAST, ADJ_LEVELS, ADJ_HUE_SATURATION,
	/* appended: the stored kind numbers of older .pcc files stay valid */
	ADJ_EXPOSURE, ADJ_VIBRANCE, ADJ_COLOR_BALANCE, ADJ_BLACK_WHITE, ADJ_POSTERIZE, ADJ_THRESHOLD,
	/* appended again: the kind numbers written by older .pcc files keep their meaning */
	ADJ_CURVES, ADJ_PHOTO_FILTER, ADJ_CHANNEL_MIXER, ADJ_SELECTIVE_COLOR, ADJ_GRADIENT_MAP,
	/* appended for FX9 (PCCDOC10): */
	ADJ_COLOR_LOOKUP, ADJ_EQUALIZE,
	/* Lightcraft / Storytold unified non-destructive Photo Look adjustment layer: */
	ADJ_PHOTO_LOOK,
	ADJ_KIND_COUNT
} AdjustKind;

/* Photoshop's Levels, per channel: input black/white, midtone gamma, output black/white. */
typedef struct { float in_black, in_white, gamma, out_black, out_white; } LevelsChannel;

/* One of Hue/Saturation's six colour ranges (reds, yellows, greens, cyans, blues, magentas): a
 * hue shift in degrees and a saturation and lightness change in percent. They keep Photoshop's
 * default extent for the range, because the panel has no range bar yet. */
typedef struct { float hue, saturation, lightness; } HueRangePara;

/* Curves: per channel (master, then red, green, blue) a list of points in 0..1, at most 16
 * (photocraft-doc `CurvePoint`); the identity is the two end points. */
#define ADJ_CURVE_MAX 16
typedef struct { float input, output; bool corner; } CurvePoint;
typedef struct { int n; CurvePoint p[ADJ_CURVE_MAX]; } CurveChannel;

/* One curve's natural cubic spline, its points sorted and de-duplicated (photocraft-compose
 * `curve_samples`), with the tridiagonal solve done once instead of once per sample. */
typedef struct { int n; double x[ADJ_CURVE_MAX], y[ADJ_CURVE_MAX], m2[ADJ_CURVE_MAX]; } CurveSpline;

/* Small pure functions the editor (app_props_curves.c) and the table build share, so they live
 * here rather than in one of the two translation units that call them. */
static inline void curve_identity(CurveChannel *c) {
	c->n = 2;
	c->p[0] = (CurvePoint){ 0.0f, 0.0f };
	c->p[1] = (CurvePoint){ 1.0f, 1.0f };
}

static inline bool curve_is_identity(const CurveChannel *c) {
	if (c->n == 2) return c->p[0].input == 0.0f && c->p[0].output == 0.0f && c->p[1].input == 1.0f && c->p[1].output == 1.0f;
	return c->n < 2;
}

static inline bool curve_equal(const CurveChannel *a, const CurveChannel *b) {
	if (a->n != b->n) return false;
	for (int i = 0; i < a->n && i < ADJ_CURVE_MAX; i++)
		if (a->p[i].input != b->p[i].input || a->p[i].output != b->p[i].output || a->p[i].corner != b->p[i].corner) return false;
	return true;
}

static inline int curve_point_cmp(const void *x, const void *y) {
	const CurvePoint *a = x, *b = y;
	return a->input < b->input ? -1 : a->input > b->input ? 1 : 0;
}

/* Sort by input, drop points closer than 1e-6 (an input can hold one output) and the second
 * derivatives of the natural spline: the same tridiagonal solve as `curve_samples`. */
static inline void curve_spline_init(CurveSpline *s, const CurveChannel *c) {
	CurvePoint pts[ADJ_CURVE_MAX];
	int n = 0;
	for (int i = 0; i < c->n && i < ADJ_CURVE_MAX; i++)
		if (isfinite(c->p[i].input) && isfinite(c->p[i].output)) pts[n++] = c->p[i];
	qsort(pts, (size_t)n, sizeof pts[0], curve_point_cmp);
	int k = 0;
	for (int i = 0; i < n; i++)
		if (k == 0 || fabsf(pts[i].input - pts[k - 1].input) >= 1e-6f) pts[k++] = pts[i];
	s->n = n = k;
	for (int i = 0; i < n; i++) { s->x[i] = pts[i].input; s->y[i] = pts[i].output; s->m2[i] = 0.0; }
	if (n < 3) return; /* two points are the straight line the zero second derivatives make */
	/* Solve each smooth sub-chain between corner points independently (corner cuts neighbor tangent). */
	int seg0 = 0;
	while (seg0 < n - 1) {
		int seg1 = seg0 + 1;
		while (seg1 < n - 1 && !pts[seg1].corner) seg1++;
		int m = seg1 - seg0 + 1;
		if (m >= 3) {
			double cc[ADJ_CURVE_MAX] = { 0 }, d[ADJ_CURVE_MAX] = { 0 };
			for (int k = 1; k < m - 1; k++) {
				int i = seg0 + k;
				double h0 = s->x[i] - s->x[i - 1], h1 = s->x[i + 1] - s->x[i];
				double a = h0 / 6.0, b = (h0 + h1) / 3.0, g = h1 / 6.0;
				double r = (s->y[i + 1] - s->y[i]) / h1 - (s->y[i] - s->y[i - 1]) / h0;
				double denom = b - a * cc[k - 1];
				cc[k] = g / denom;
				d[k] = (r - a * d[k - 1]) / denom;
			}
			for (int k = m - 2; k >= 1; k--) s->m2[seg0 + k] = d[k] - cc[k] * s->m2[seg0 + k + 1];
		}
		seg0 = seg1;
	}
}

/* The spline at v: constant outside the first and last points, like Photoshop's curve. */
static inline float curve_spline_at(const CurveSpline *s, float v) {
	if (s->n < 2) return fclamp(v, 0, 1);
	if (v <= s->x[0]) return fclamp((float)s->y[0], 0, 1);
	if (v >= s->x[s->n - 1]) return fclamp((float)s->y[s->n - 1], 0, 1);
	int i = 0;
	while (i + 2 < s->n && v > s->x[i + 1]) i++;
	double x0 = s->x[i], x1 = s->x[i + 1], h = x1 - x0, t = v;
	double a = (x1 - t) / h, b = (t - x0) / h;
	double y = a * s->y[i] + b * s->y[i + 1] + ((a * a * a - a) * s->m2[i] + (b * b * b - b) * s->m2[i + 1]) * h * h / 6.0;
	return fclamp((float)y, 0, 1);
}

/* Parameter ranges are PhotoCraft's (crates/engine/src/adjust_params.rs). Every field the
 * evaluation reads must also be in adjust_equal and in io.c's record. */
typedef struct {
	AdjustKind kind;
	float brightness, contrast;       /* -150..150 and -50..100 (Photoshop's modern curves) */
	LevelsChannel levels[4];          /* [0] composite (RGB), [1..3] red, green, blue */
	CurveChannel curve[4];            /* Curves: [0] master (RGB), [1..3] red, green, blue */
	float hue, saturation, lightness; /* degrees; -100..100; -100..100 */
	float exposure, exposure_offset, exposure_gamma; /* stops -20..20; -0.5..0.5; 0.01..9.99 */
	float vibrance, vibrance_saturation;             /* -100..100 each */
	float balance[3][3];  /* shadows, midtones, highlights x cyan-red, magenta-green, yellow-blue, -100..100 */
	float bw[6];          /* Black & White: reds, yellows, greens, cyans, blues, magentas in percent, -200..300 */
	float posterize;      /* levels, whole, 2..255 */
	float threshold;      /* level / 255, whole levels 1..255 */
	bool balance_preserve; /* Color Balance's Preserve Luminosity */
	/* Photo Filter (color.rs photo_filter_matrix): the filter colour, its density 0..1 and
	 * Preserve Luminosity (on by default) */
	float filter_color[3];
	float filter_density;
	bool filter_preserve;
	/* Channel Mixer: for each output channel a row of red, green and blue source percentages
	 * (fractions) and a constant; Monochrome mixes all three outputs with the first row */
	float mixer[3][4];
	bool mixer_mono;
	/* Black & White's Tint: a colour applied like the Color blend mode, off by default */
	float bw_tint[3];
	bool bw_tint_on;
	/* Hue/Saturation's Colorize and its six ranges */
	bool hs_colorize;
	HueRangePara hs_range[6];
	/* Selective Color: cyan, magenta, yellow and black for each of the nine ranges (reds,
	 * yellows, greens, cyans, blues, magentas, whites, neutrals, blacks), and Relative */
	float sel[9][4];
	bool sel_relative;
	/* Gradient Map: the stop at the shadow end and the one at the highlight end, Reverse, Dither */
	float grad_stop[2][3];
	bool grad_reverse, grad_dither;
	/* EN5: N-stop Gradient Map + interpolation method + baked LUT */
	int grad_n;
	float grad_stops[16][3];
	float grad_pos[16];
	float grad_mid[16];
	float grad_smooth;
	int grad_method;
	int grad_baked_n;
	float grad_baked_pos[97];
	float grad_baked_rgb[97][3];
	/* Color Lookup (FX9): 0=None, 1..8=built-in look, 9=custom .cube/.3dl file */
	int lut_preset;
	bool lut_tetrahedral, lut_dither;
	float lut_strength;
	char lut_path[260];
	/* Photo Look / Lightcraft (storytold/lightcraft DevelopSettings, adjust_look.c) */
	int look_preset;          /* 0 = Custom, 1..11 = curated film/cinematic looks, above: a custom profile's id */
	bool look_bw;             /* Treatment: Color (false) vs B&W (true) */
	float look_intensity;     /* 0..200% profile/look amount (default 100) */
	/* White Balance + Light */
	float look_temp, look_tint;           /* -100..100 */
	float look_exposure, look_contrast;   /* -5..+5 EV; -100..100 */
	float look_highlights, look_shadows;  /* -100..100 */
	float look_whites, look_blacks;       /* -100..100 */
	/* Parametric Tone Curve + Matte Fade */
	float look_tc_hi, look_tc_lights, look_tc_darks, look_tc_sh; /* -100..100 */
	float look_fade;                      /* 0..100% matte black lift */
	/* Color */
	float look_vibrance, look_saturation; /* -100..100 */
	/* 8-Band Color Mixer (Red, Orange, Yellow, Green, Aqua, Blue, Purple, Magenta) [band][H,S,L] */
	float look_mixer[8][3];               /* -100..100 each; Lum acts as B&W Mix when look_bw */
	/* 4-Wheel Color Grading: [0=Shadows, 1=Midtones, 2=Highlights, 3=Global][0=Hue, 1=Sat, 2=Lum] */
	float look_grade[4][3];
	float look_blending, look_balance;    /* 0..100 (def 50), -100..100 (def 0) */
	/* Effects + Post-Crop Vignette + Film Grain */
	float look_texture, look_clarity, look_dehaze; /* -100..100 */
	float look_vig_amount, look_vig_mid, look_vig_round, look_vig_feather, look_vig_hi;
	float look_grain_amount, look_grain_size, look_grain_rough;
	/* Camera Calibration: shadows tint + RGB primary hue/sat (-100..100) */
	float look_cal_sh_tint;
	float look_cal_r_hue, look_cal_r_sat;
	float look_cal_g_hue, look_cal_g_sat;
	float look_cal_b_hue, look_cal_b_sat;
	int look_vig_style;       /* 0 Highlight Priority, 1 Color Priority, 2 Paint Overlay */
	int look_off;             /* LOOK_SEC_* bitmask: a section switched off keeps its values but renders none */
	/* White Balance mode + Curve Refine Saturation */
	int look_wb_mode;         /* 0 As Shot .. 8 Custom */
	float look_tc_refine_sat; /* 0..100 (def 100) */
	/* Detail: Sharpening + Noise Reduction */
	float look_sharp_amt, look_sharp_rad, look_sharp_detail, look_sharp_mask;
	float look_nr_lum, look_nr_detail, look_nr_contrast;
	float look_nr_color, look_nr_color_detail, look_nr_color_smooth;
	bool look_nr_outliers;
	/* Optics + Defringe */
	bool look_opt_ca, look_opt_lens;
	float look_opt_dist, look_opt_vig, look_opt_vig_mid;
	float look_def_purple, look_def_purple_lo, look_def_purple_hi;
	float look_def_green, look_def_green_lo, look_def_green_hi;
	float look_ca_red, look_ca_blue;
	/* Lens Blur */
	bool look_lb_enabled;
	int look_lb_focus, look_lb_shape;
	float look_lb_amount, look_lb_boost, look_lb_trans;
	/* Channel Mixer: [out R,G,B][in R,G,B] in -200..200 (default identity 100) */
	float look_chmix[3][3];
} Adjust;

/* The Edit panel's eight sections (docs/PLAN-EDIT-PANEL-PARITY.md): the eye on a bar sets its bit. */
typedef enum {
	LOOK_SEC_LIGHT, LOOK_SEC_COLOR, LOOK_SEC_EFFECTS, LOOK_SEC_DETAIL,
	LOOK_SEC_OPTICS, LOOK_SEC_LENS_BLUR, LOOK_SEC_CHANNEL_MIXER, LOOK_SEC_CALIBRATION, LOOK_SEC_COUNT
} LookSection;

#define ADJ_LUT_SIZE 4096
#define ADJ_GRAD_MAX_STOPS 16
#define ADJ_GRAD_BAKED_MAX 97

typedef enum {
	GRAD_M_CLASSIC = 0,
	GRAD_M_PERCEPTUAL,
	GRAD_M_LINEAR,
	GRAD_M_SMOOTH
} GradMethod;

typedef struct { float ch[3][ADJ_LUT_SIZE]; } AdjustLut;

const char *adjust_name(AdjustKind k);
bool adjust_has_params(AdjustKind k);  /* the dialog has something to edit */
bool adjust_needs_lut(AdjustKind k);   /* a per-channel tone curve, not a per-pixel colour op */
Adjust adjust_default(AdjustKind k);
bool adjust_is_identity(const Adjust *a);
bool adjust_equal(const Adjust *a, const Adjust *b);
uint64_t adjust_fingerprint(const Adjust *a); /* for caches: every field the result reads */

/* Per-channel lookup table; false when the adjustment is not a per-channel curve. quantum > 1
 * rounds to whole levels like Photoshop on a document of that depth (8-bit: 255); 0 keeps float
 * samples unrounded, as Photoshop's 32-bit path does. */
bool adjust_lut_build(AdjustLut *t, const Adjust *a, int quantum);
float adjust_lut_at(const AdjustLut *t, int channel, float v);

/* Apply to n straight RGBA pixels in place. mix (0..1) blends the result with the input;
 * coverage (n floats, or NULL) scales the mix per pixel (a clipping base's alpha). Alpha is
 * left alone, and a fully transparent pixel is skipped (photocraft-compose `map_rgb`). */
void adjust_apply(float *rgba, int n, const Adjust *a, float mix, const float *coverage, int quantum);

/* 3D LUT / Equalize helpers (adjust_lut.c). */
int adj_lut_preset_count(void);
const char *adj_lut_preset_name(int idx);
bool adj_lut_load_file(const char *path);
void adj_lut_prepare(const Adjust *a);
void adj_lut3d_px(const Adjust *a, float c[3], float dither);
void adj_equalize_buf(float *rgba, int n, float mix, const float *coverage);
/* Gradient Map N-stop baking (adjust_lut.c). */
int adj_grad_bake_stops(int n, const float (*rgb)[3], const float *pos, const float *mid,
	float smooth, int method, float *out_pos, float (*out_rgb)[3]);
void adj_grad_bake(Adjust *a);
void adj_grad_eval(const Adjust *a, float t, float out[3]);

/* Lightcraft / Storytold Photo Look helpers (adjust_look.c). */
#define ADJ_LOOK_PRESET_COUNT 12
const char *adj_look_preset_name(int idx);
void adj_look_init_defaults(Adjust *a);
void adj_look_effective(const Adjust *a, Adjust *out); /* the values the render reads: sections that are off zeroed */
void adj_look_apply_preset(Adjust *a, int preset);
bool adj_look_is_identity(const Adjust *a);
bool adj_look_has_spatial(const Adjust *a);
bool adj_look_equal(const Adjust *a, const Adjust *b);
void adj_look_buf(float *rgba, int n, const Adjust *a, float mix, const float *coverage);
void adj_look_set_exact(bool on); /* P5.4: force exact math (skip 33^3 LUT) for export/flatten/merge */
/* Spatial part (adjust_look_spatial.c). Distortion, CA, Detail and Lens Blur read pixels around the
 * one they write (adj_look_needs_area): rendering r then takes the graded backdrop over
 * adj_look_source_rect(r). Rects are in pixels of pyramid level shift; doc_w, doc_h are not. */
bool adj_look_needs_area(const Adjust *a);
Rect adj_look_source_rect(const Adjust *a, Rect r, int shift, int doc_w, int doc_h);
size_t adj_look_work_floats(const Adjust *a, Rect r, int shift, int doc_w, int doc_h); /* size of work */
/* rgba: the graded backdrop over r, replaced by the finished look; src: the same over sr. */
void adj_look_spatial(float *rgba, Rect r, const float *src, Rect sr, int shift, int doc_w, int doc_h,
	const Adjust *a, float *work);
void adj_look_grade_full(float *rgba, int n, const Adjust *a); /* the per-pixel grade at full strength */
/* rgba moves towards the finished look by intensity x mix x coverage */
void adj_look_mix(float *rgba, const float *done, size_t n, const Adjust *a, float mix, const float *coverage);
/* One rect on its own, seeing nothing outside itself (a whole image, or tests). */
void adj_look_spatial_tile(float *rgba, int rx0, int ry0, int rw, int rh, int doc_w, int doc_h,
	const Adjust *a, float mix, const float *coverage);

/* ---- the pure colour math of the colour adjustments (this header's stated job: data and math
 * on straight floats). adjust.c keeps the tables and the pixel loops. ---- */

typedef struct { float h, s, l; } Hsl;

/* photocraft-compose color.rs rgb_to_hsl. */
static inline Hsl rgb_to_hsl(const float c[3]) {
	float max = fmax2(fmax2(c[0], c[1]), c[2]);
	float min = fmin2(fmin2(c[0], c[1]), c[2]);
	Hsl o;
	o.l = (max + min) / 2.0f;
	if (fabsf(max - min) < 1e-7f) { o.h = o.s = 0; return o; }
	float d = max - min;
	o.s = o.l > 0.5f ? d / fmax2(2.0f - max - min, 1e-6f) : d / fmax2(max + min, 1e-6f);
	float h;
	if (max == c[0]) h = fmodf((c[1] - c[2]) / d, 6.0f);
	else if (max == c[1]) h = (c[2] - c[0]) / d + 2.0f;
	else h = (c[0] - c[1]) / d + 4.0f;
	if (h < 0) h += 6.0f;
	o.h = h / 6.0f;
	return o;
}

/* The colour of hue h (0..1) with its smallest channel at p and its largest at q. */
static inline void hue_rgb(float h, float p, float q, float out[3]) {
	float t[3] = { h + 1.0f / 3.0f, h, h - 1.0f / 3.0f };
	for (int i = 0; i < 3; i++) {
		float x = t[i] - floorf(t[i]);
		if (x < 1.0f / 6.0f) out[i] = p + (q - p) * 6.0f * x;
		else if (x < 0.5f) out[i] = q;
		else if (x < 2.0f / 3.0f) out[i] = p + (q - p) * (2.0f / 3.0f - x) * 6.0f;
		else out[i] = p;
	}
}

static inline void hsl_to_rgb(float h, float s, float l, float out[3]) {
	if (s <= 0.0f) { out[0] = out[1] = out[2] = l; return; }
	float q = l < 0.5f ? l * (1.0f + s) : l + s - l * s;
	hue_rgb(h, 2.0f * l - q, q, out);
}

/* Colorize builds the colour at the lightened (or darkened) lightness instead of shifting the
 * pixel's hue: black with Lightness +30 becomes a 30 % lightness colour, not grey. */
static inline void hue_colorize(float c[3], float hue_deg, float s, float l) {
	Hsl hsl = rgb_to_hsl(c);
	float lighten = l > 0.0f ? hsl.l + (1.0f - hsl.l) * l : hsl.l * (1.0f + l);
	float h = hue_deg / 360.0f;
	h -= floorf(h);
	hsl_to_rgb(h, fminf(fabsf(s), 1.0f), fclamp(lighten, 0, 1), c);
}

static inline float rem360(float x) {
	if (!isfinite(x)) return 0.0f;
	float r = fmodf(x, 360.0f);
	return r < 0.0f ? r + 360.0f : r;
}

/* How much a hue belongs to the range centred on `centre` (photocraft-doc adjust.rs
 * HueRange::weight on Photoshop's default bounds: fully on within 15 degrees of the centre,
 * fading out to 45). */
static inline float hue_range_weight(float deg, float centre) {
	float a = centre - 45.0f;
	float b1 = rem360(centre - 15.0f - a);
	float b2 = fmax2(rem360(centre + 15.0f - a), b1), b3 = fmax2(rem360(centre + 45.0f - a), b2);
	float h = rem360(deg - a);
	if (h <= b1) return b1 <= 0.0f ? 1.0f : h / b1;
	if (h <= b2) return 1.0f;
	if (h <= b3) return b3 <= b2 ? 1.0f : (b3 - h) / (b3 - b2);
	return 0.0f;
}

/* hue_range_tables at one hue: the six ranges' edits added up where they overlap, as a hue shift
 * in degrees and saturation and lightness as fractions. cphoto sums them per pixel rather than
 * sampling a 4096-entry table per channel: the same sum. */
static inline void hue_range_offsets(const Adjust *a, float deg, float out[3]) {
	out[0] = out[1] = out[2] = 0.0f;
	for (int i = 0; i < 6; i++) {
		const HueRangePara *r = &a->hs_range[i];
		if (r->hue == 0.0f && r->saturation == 0.0f && r->lightness == 0.0f) continue;
		float w = hue_range_weight(deg, 60.0f * (float)i);
		out[0] += w * r->hue;
		out[1] += w * r->saturation / 100.0f;
		out[2] += w * r->lightness / 100.0f;
	}
}

/* Ordered-dither offset in -0.5..0.5 (4x4 Bayer matrix) for document pixel (x, y)
 * (photocraft-compose color.rs bayer4). */
static inline float bayer4(int x, int y) {
	static const float M[16] = { 0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5 };
	return (M[(y & 3) * 4 + (x & 3)] + 0.5f) / 16.0f - 0.5f;
}

/* A range's Lightness, applied after the master edits: it moves each channel towards the pixel's
 * brightest channel when raised and towards its darkest when lowered, not towards white or
 * black (measured in Photoshop 27.11). */
static inline void range_lightness(float c[3], float l) {
	l = fclamp(l, -1, 1);
	if (l == 0.0f) return;
	float target = l > 0.0f ? fmaxf(fmaxf(c[0], c[1]), c[2]) : fminf(fminf(c[0], c[1]), c[2]);
	for (int i = 0; i < 3; i++) c[i] += (target - c[i]) * fabsf(l);
}

void adj_lut3d_buf(float *rgba, int n, const Adjust *a, float mix, const float *coverage);

#endif
