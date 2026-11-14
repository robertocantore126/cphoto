/* Adjustment evaluation: Photoshop's tone curves and Hue/Saturation, ported from
 * photocraft-compose (`adjust/tone.rs`, `adjust/color.rs`). Every constant below comes from those
 * files, not from an approximation of ours. */
#include "adjust.h"
#include "trace/trace.h"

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

/* ---------------- Hue/Saturation (color.rs) ---------------- */

typedef struct { float h, s, l; } Hsl;

static Hsl rgb_to_hsl(const float c[3]) {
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
static void hue_rgb(float h, float p, float q, float out[3]) {
	float t[3] = { h + 1.0f / 3.0f, h, h - 1.0f / 3.0f };
	for (int i = 0; i < 3; i++) {
		float x = t[i] - floorf(t[i]);
		if (x < 1.0f / 6.0f) out[i] = p + (q - p) * 6.0f * x;
		else if (x < 0.5f) out[i] = q;
		else if (x < 2.0f / 3.0f) out[i] = p + (q - p) * (2.0f / 3.0f - x) * 6.0f;
		else out[i] = p;
	}
}

static void hsl_to_rgb(float h, float s, float l, float out[3]) {
	if (s <= 0.0f) { out[0] = out[1] = out[2] = l; return; }
	float q = l < 0.5f ? l * (1.0f + s) : l + s - l * s;
	hue_rgb(h, 2.0f * l - q, q, out);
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

/* ---------------- the public table ---------------- */

const char *adjust_name(AdjustKind k) {
	switch (k) {
	case ADJ_INVERT: return "Invert";
	case ADJ_DESATURATE: return "Desaturate";
	case ADJ_BRIGHTNESS_CONTRAST: return "Brightness/Contrast";
	case ADJ_LEVELS: return "Levels";
	case ADJ_HUE_SATURATION: return "Hue/Saturation";
	default: return "";
	}
}

bool adjust_has_params(AdjustKind k) {
	return k == ADJ_BRIGHTNESS_CONTRAST || k == ADJ_LEVELS || k == ADJ_HUE_SATURATION;
}

bool adjust_needs_lut(AdjustKind k) {
	return k == ADJ_INVERT || k == ADJ_BRIGHTNESS_CONTRAST || k == ADJ_LEVELS;
}

static LevelsChannel levels_identity(void) {
	LevelsChannel c = { 0.0f, 1.0f, 1.0f, 0.0f, 1.0f };
	return c;
}

Adjust adjust_default(AdjustKind k) {
	Adjust a;
	memset(&a, 0, sizeof a);
	a.kind = k;
	for (int i = 0; i < 4; i++) a.levels[i] = levels_identity();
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
	case ADJ_HUE_SATURATION: return a->hue == 0 && a->saturation == 0 && a->lightness == 0;
	default: return true;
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
	return true;
}

uint64_t adjust_fingerprint(const Adjust *a) {
	/* Every field the evaluation reads, and nothing else: the engine's change check and the LUT
	 * memo both key on this (RULES 5.5). */
	const uint32_t *w = (const uint32_t *)a;
	uint64_t h = 1469598103934665603ull;
	for (size_t i = 0; i < sizeof *a / sizeof *w; i++) {
		h ^= w[i];
		h *= 1099511628211ull;
	}
	return h;
}

bool adjust_lut_build(AdjustLut *t, const Adjust *a, int quantum) {
	if (!a || !adjust_needs_lut(a->kind)) return false;
	float q = quantum > 1 ? (float)quantum : 0.0f;
	Brightness br;
	if (a->kind == ADJ_BRIGHTNESS_CONTRAST && a->brightness != 0.0f) br = brightness_new(a->brightness);
	for (int ch = 0; ch < 3; ch++) {
		for (int k = 0; k < ADJ_LUT_SIZE; k++) {
			float v = (float)k / (float)(ADJ_LUT_SIZE - 1), o;
			switch (a->kind) {
			case ADJ_INVERT: o = 1.0f - v; break;
			case ADJ_BRIGHTNESS_CONTRAST:
				o = a->brightness == 0.0f ? v : brightness_eval(&br, v);
				o = modern_contrast(o, a->contrast);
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
	float x = fclamp(v, 0, 1) * (float)(ADJ_LUT_SIZE - 1);
	int i = (int)x, j = imin(i + 1, ADJ_LUT_SIZE - 1);
	float f = x - (float)i;
	return t->ch[channel][i] * (1.0f - f) + t->ch[channel][j] * f;
}

/* The curve tables, memoised per worker: a drag or a scroll recomposes tile after tile with the
 * same parameters, so the table is built once per change and worker, not once per tile. Keyed on
 * every field the table reads (RULES 5.4/5.5) and counted like every other cache (RULES 2.4). */
typedef struct { uint64_t fp; int quantum; bool valid; AdjustLut lut; } AdjustMemo;
static AdjustMemo g_memo[PAR_MAX_THREADS];

static const AdjustLut *lut_for(const Adjust *a, int quantum) {
	int i = par_worker_index();
	AdjustMemo *m = &g_memo[i >= 0 && i < PAR_MAX_THREADS ? i : 0];
	uint64_t fp = adjust_fingerprint(a);
	if (m->valid && m->fp == fp && m->quantum == quantum) {
		PC_COUNT(C_ADJ_LUT_HIT, 1);
		return &m->lut;
	}
	PC_COUNT(C_ADJ_LUT_MISS, 1);
	m->valid = adjust_lut_build(&m->lut, a, quantum);
	m->fp = fp;
	m->quantum = quantum;
	return m->valid ? &m->lut : NULL;
}

static void adjust_pixel(float *p, const Adjust *a) {
	switch (a->kind) {
	case ADJ_DESATURATE: {
		float g = 0.299f * p[0] + 0.587f * p[1] + 0.114f * p[2];
		p[0] = p[1] = p[2] = g;
		break;
	}
	case ADJ_HUE_SATURATION:
		hue_saturation(p, a->hue, a->saturation / 100.0f, a->lightness / 100.0f);
		break;
	default: break;
	}
}

void adjust_apply(float *rgba, int n, const Adjust *a, float mix, const float *coverage, int quantum) {
	if (!a || a->kind == ADJ_NONE || mix <= 0.0f || adjust_is_identity(a)) return;
	const AdjustLut *lut = adjust_needs_lut(a->kind) ? lut_for(a, quantum) : NULL;
	for (int i = 0; i < n; i++) {
		float *p = rgba + (size_t)i * 4;
		if (p[3] <= 0.0f) continue;
		float m = coverage ? mix * coverage[i] : mix;
		if (m <= 0.0f) continue;
		if (lut) {
			for (int c = 0; c < 3; c++) p[c] += (adjust_lut_at(lut, c, p[c]) - p[c]) * m;
		} else {
			float o[4] = { p[0], p[1], p[2], p[3] };
			adjust_pixel(o, a);
			for (int c = 0; c < 3; c++) p[c] += (o[c] - p[c]) * m;
		}
	}
	PC_COUNT(C_ADJUST_PIXELS, n);
}
