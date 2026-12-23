/* SAI colour-mixing brushes: the engine (see paint_sai.h), a port of Lossy Layers' src/core/sai/engine.ts. */
#define PC_MEM_TAG MEM_STROKE
#include "paint_sai.h"
#include "trace/trace.h"
#include <math.h>
#include <string.h>

/* ---------------------------------------------------------------- tip tables (0x538bc8) */
/* Spacing, as a fraction of the dab diameter in 1/256, by the size it is drawn at (max size in px). */
typedef struct { float max; int frac; } SpacingRow;
#define INF_PX 1e30f
static const SpacingRow SPACING_ROUND[4][6] = {
	{ { 10, 0x30 }, { 20, 0x20 }, { INF_PX, 0x20 } },
	{ { 10, 0x30 }, { 20, 0x20 }, { INF_PX, 0x18 } },
	{ { 10, 0x30 }, { 20, 0x20 }, { 30, 0x10 }, { 100, 0x0c }, { INF_PX, 0x08 } },
	{ { 10, 0x30 }, { 20, 0x20 }, { 30, 0x10 }, { 100, 0x08 }, { INF_PX, 0x06 } },
};
static const SpacingRow SPACING_FORM[4][6] = {
	{ { 10, 0x30 }, { INF_PX, 0x20 } },
	{ { 10, 0x30 }, { 20, 0x20 }, { INF_PX, 0x18 } },
	{ { 10, 0x30 }, { 20, 0x20 }, { INF_PX, 0x10 } },
	{ { 10, 0x30 }, { 20, 0x20 }, { 30, 0x10 }, { INF_PX, 0x0c } },
};
/* The soft ramp per tip button, in 1/256 of the radius (0x538c18). */
static const float RAMP[4] = { 256, 128, 32, 0 };
/* Edge-map windows per tip button (0x47bf3c): cone amplitude, window low, window high. */
static const float FORM_WINDOW[4][3] = {
	{ 0x1600, 0x300, 0xaff }, { 0x1200, 0x300, 0x6ff }, { 0xc00, 0x100, 0x1ff }, { 0x1800, 0x300, 0x12ff },
};

void sai_defaults(SaiParams *p, SaiKind kind) {
	memset(p, 0, sizeof *p);
	p->kind = kind;
	p->size = 30; p->min_size = 0.5f; p->density = 1; p->min_density = 0; p->max_density_prs = 1;
	p->edge = 0; p->hardness = 0; p->form_strength = 0.5f; p->texture_strength = 0.95f;
	p->blending = 0.5f; p->dilution = kind == SAI_WATER ? 0.5f : 0; p->persistence = 0.8f;
	p->keep_opacity = kind == SAI_WATER; p->smoothing = kind == SAI_WATER ? 0.5f : 0;
	p->pressure_size = true; p->pressure_density = true; p->pressure_blend = kind != SAI_MARKER;
}

static float spacing_fraction(const SaiParams *p, float diameter) {
	const SpacingRow *rows = (p->form ? SPACING_FORM : SPACING_ROUND)[iclamp(p->edge, 0, 3)];
	int i = 0;
	for (; i < 6 && rows[i].frac; i++)
		if (diameter <= rows[i].max) return (float)rows[i].frac / 256.0f;
	return (float)rows[i - 1].frac / 256.0f;
}

static inline float profile_round(float t) { float c = (1.0f + cosf(3.14159265f * t)) * 0.5f; return c * c; }

static int wrap(int x, int n) { x %= n; return x < 0 ? x + n : x; }
static const float *gray_row(const SaiGray *g, int y) { return g->data + (size_t)wrap(y, g->h) * g->w; }

void sai_stroke_begin(SaiStroke *st, const SaiParams *p) {
	memset(st, 0, sizeof *st);
	st->p = *p;
	st->keep = (1.0f - p->blending) * (1.0f - p->blending);
	st->dilute = 1.0f - (1.0f - p->dilution) * (1.0f - p->dilution);
	st->persist_base = 1.0f - (1.0f - p->persistence) * (1.0f - p->persistence);
}

void sai_stroke_end(SaiStroke *st) {
	xfree(st->mask);
	xfree(st->blur);
	st->mask = st->blur = NULL;
	st->mask_cap = st->blur_cap = 0;
}

float sai_diameter(const SaiStroke *st, float pressure) {
	const SaiParams *p = &st->p;
	float base = fmax2(p->size, 0.5f);
	float ramp = p->form ? 256.0f : RAMP[iclamp(p->edge, 0, 3)];
	if (base < 6) ramp += (1024.0f - fmax2(base * 256.0f - 512.0f, 0.0f)) * (0xc0 - ramp) / 1024.0f;
	float d = base * (1.0f + ramp / 512.0f);
	d -= fmin2(fmax2(d - 2.0f, 0.0f) / 2.0f, 0.5f);
	float ps = p->pressure_size ? pressure : 1.0f;
	d *= p->min_size + (1.0f - p->min_size) * ps;
	return fmax2(1.0f, fmin2(d, 999.0f) - p->hardness);
}

Rect sai_dab_reach(const SaiStroke *st, double x, double y, float pressure) {
	float d = sai_diameter(st, pressure);
	int r = (int)ceilf(d / 2.0f) + 2;
	int blur = st->p.kind == SAI_WATER ? (int)ceilf(d / 4.0f) + 2 : 0;
	int x0 = (int)floor(x) - r - blur, y0 = (int)floor(y) - r - blur;
	return rect_xywh(x0, y0, 2 * (r + blur) + 1, 2 * (r + blur) + 1);
}

void sai_stroke_walk(SaiStroke *st, double x, double y, float pressure, SaiDabFn dab, void *user) {
	if (!st->has_last) {
		st->has_last = true;
		st->lx = x; st->ly = y; st->lp = pressure;
		dab(user, x, y, pressure);
		return;
	}
	double ax = st->lx, ay = st->ly;
	float ap = st->lp;
	double len = hypot(x - ax, y - ay), t = 0;
	for (int guard = 0; guard < 1000000; guard++) {
		float p_at = ap + (pressure - ap) * (float)(len > 0 ? t / len : 1);
		float dm = sai_diameter(st, p_at);
		double step = fmax(0.5, dm * spacing_fraction(&st->p, dm));
		double need = step - st->carry;
		if (t + need > len) { st->carry += len - t; break; }
		t += need;
		st->carry = 0;
		double f = len > 0 ? t / len : 1;
		dab(user, ax + (x - ax) * f, ay + (y - ay) * f, ap + (pressure - ap) * (float)f);
	}
	st->lx = x; st->ly = y; st->lp = pressure;
}

/* Per-dab coverage so that the dabs overlapping one point reach the density (0x471ee0). */
static float dab_density(const SaiStroke *st, float pressure, float diameter) {
	const SaiParams *p = &st->p;
	float overlap = fmax2(1.0f, 1.0f / spacing_fraction(p, diameter));
	float target = p->density;
	if (p->pressure_density)
		target *= p->min_density + (1.0f - p->min_density) * fmin2(1.0f, pressure / fmax2(p->max_density_prs, 1e-3f));
	target = fmin2(target, 0.9999f);
	/* 0x4734d0 doubles the solved per-dab alpha (min(2a, 1)); SAI then sums dabs into the stroke buffer. */
	float a = fmin2(1.0f, 2.0f * (1.0f - powf(1.0f - target, 1.0f / overlap)));
	if (diameter <= 1.375f) a *= diameter / 1.375f;
	return a;
}

static float *grow(float **buf, size_t *cap, size_t n) {
	if (n > *cap) {
		xfree(*buf);
		*cap = n + n / 2;
		*buf = xmalloc(*cap * sizeof(float));
	}
	return *buf;
}

/* The dab's coverage over the box (bw x bh at x0, y0): the round tip or an edge-map form, times
 * the density, minus the texture. Returns whether any pixel is covered. */
static bool dab_mask(const SaiStroke *st, float *mask, int x0, int y0, int bw, int bh, double cx, double cy, float R, float D) {
	const SaiParams *p = &st->p;
	int edge = iclamp(p->edge, 0, 3);
	float ramp = p->form ? 256.0f : RAMP[edge];
	float ramp_w = fmin2(255.0f, fmax2(fmax2(ramp, (edge == 3 ? 1.75f : 2.0f) / R * 256.0f), 1.0f));
	float core = 255.0f - ramp_w;
	float hard = (p->hardness * 256.0f + 16.0f) / 16.0f;
	const float *win = FORM_WINDOW[edge];
	bool any = false;
	memset(mask, 0, (size_t)bw * bh * sizeof *mask);
	for (int y = 0; y < bh; y++) {
		float dy = (float)(y0 + y + 0.5 - cy), wide = R * R - dy * dy;
		if (wide <= 0) continue;
		int from = imax(0, (int)floor(cx - sqrtf(wide) - x0 - 0.5)), to = imin(bw, (int)ceil(cx + sqrtf(wide) - x0 - 0.5) + 1);
		const float *form = p->form ? gray_row(p->form, y0 + y) : NULL, *tex = p->texture ? gray_row(p->texture, y0 + y) : NULL;
		int fx = form ? wrap(x0 + from, p->form->w) : 0, tx = tex ? wrap(x0 + from, p->texture->w) : 0;
		for (int x = from; x < to; x++) {
			float dx = (float)(x0 + x + 0.5 - cx), r = sqrtf(dx * dx + dy * dy) / R, m;
			float fv = form ? form[fx] : 0, tv = tex ? tex[tx] : 0;
			if (form && ++fx == p->form->w) fx = 0;
			if (tex && ++tx == p->texture->w) tx = 0;
			if (r >= 1) continue;
			if (p->form) {
				/* a linear cone minus the canvas-anchored bitmap, kept inside the button's window */
				float cone = win[0] * (1.0f - r);
				float bmp = fv * 255.0f * (p->form_strength * 256.0f) / 16.0f;
				m = (fmin2(fmax2(cone - bmp, win[1]), win[2]) - win[1]) / (win[2] - win[1]);
			} else {
				float i = r * 256.0f;
				m = i < core ? 1.0f : i >= 255.0f ? 0.0f : fmin2(1.0f, profile_round((i - core) / ramp_w) * hard);
			}
			m *= D;
			if (p->texture) m = fmax2(0.0f, m - tv * p->texture_strength * D);
			if (m > 0) { mask[y * bw + x] = m; any = true; }
		}
	}
	return any;
}

/* The dab colour (0x479330 / 0x47a450 / 0x47ab70), premultiplied, into out[4]. */
static void dab_colour(SaiStroke *st, const SaiRegion *rg, const float *mask, int x0, int y0, int bw, int bh, float pressure, float out[4]) {
	const SaiParams *p = &st->p;
	int n = 0, painted = 0;
	float sr = 0, sg = 0, sb = 0, sa = 0;
	for (int y = 0; y < bh; y++)
		for (int x = 0; x < bw; x++) {
			if (mask[y * bw + x] <= 0) continue;
			n++;
			const float *o = rg->data + ((size_t)(y0 + y - rg->y) * rg->w + (x0 + x - rg->x)) * 4;
			if (o[3] >= 1.0f / 255.0f) { painted++; sr += o[0]; sg += o[1]; sb += o[2]; sa += o[3]; }
		}
	float div = (float)imax(1, p->keep_opacity ? painted : n);
	float ar = sr / div, ag = sg / div, ab = sb / div, aa = sa / div;
	const float *bc = p->color;
	float cr, cg, cb, mr = 0, mg = 0, mb = 0;
	if (aa < 1.0f / 255.0f) { cr = bc[0]; cg = bc[1]; cb = bc[2]; }
	else { cr = fmin2(ar / aa, 1); cg = fmin2(ag / aa, 1); cb = fmin2(ab / aa, 1); mr = ar; mg = ag; mb = ab; }
	/* the brush colour, through the drawing mode */
	float kr = bc[0], kg = bc[1], kb = bc[2];
	if (p->multiply) {
		float qr = bc[0] * cr, qg = bc[1] * cg, qb = bc[2] * cb, t = 1 - aa;
		kr = qr + (bc[0] - qr) * t; kg = qg + (bc[1] - qg) * t; kb = qb + (bc[2] - qb) * t;
	}
	float t = st->dilute;
	float pick_a = 1 + (aa - 1) * t;
	float pr = cr + (mr - cr) * t, pg = cg + (mg - cg) * t, pb = cb + (mb - cb) * t;
	float f = st->keep * (p->pressure_blend ? pressure : 1.0f);
	if (p->kind == SAI_WATER) {
		/* 0x47a893: early dabs on empty canvas carry more colour; canvas alpha takes some of the blend away */
		float e = p->pressure_blend ? pressure : 1.0f;
		if (st->dabs < 16) e = fmin2(1.0f, e + (1 - aa) / 32.0f * (float)(16 - st->dabs));
		float s = fmin2(p->blending * aa, 0.5f);
		f = st->keep * fmax2(0.0f, e - s);
	}
	out[0] = pr + (fmin2(kr * pick_a, 1) - pr) * f;
	out[1] = pg + (fmin2(kg * pick_a, 1) - pg) * f;
	out[2] = pb + (fmin2(kb * pick_a, 1) - pb) * f;
	out[3] = pick_a;
	if (st->has_prev && st->dabs > 0)
		for (int i = 0; i < 4; i++) out[i] += (st->prev[i] - out[i]) * st->persist_base;
	memcpy(st->prev, out, sizeof st->prev);
	st->has_prev = true;
	st->dabs = imin(st->dabs + 1, 1000);
}

/* 0x475820: pixel += (dab - pixel) * mask; colour clamped to <= alpha. */
static void stamp_brush(SaiRegion *rg, const float *mask, int x0, int y0, int bw, int bh, const float c[4]) {
	for (int y = 0; y < bh; y++)
		for (int x = 0; x < bw; x++) {
			float m = mask[y * bw + x];
			if (m <= 0) continue;
			float *o = rg->data + ((size_t)(y0 + y - rg->y) * rg->w + (x0 + x - rg->x)) * 4;
			float a = o[3] + (c[3] - o[3]) * m;
			o[3] = a;
			for (int i = 0; i < 3; i++) o[i] = fmin2(o[i] + (c[i] - o[i]) * m, a);
		}
}

/* 0x475fe0: the lerp is taken only where it raises alpha, then the colour is pulled to brush*alpha.
 * In double: "raises alpha" is a threshold, and near alpha 1 float32 rounding decides it (the
 * TS engine computes in double; in float the two disagreed on 2 px of a 700 px Marker stroke). */
static void stamp_marker(SaiRegion *rg, const float *mask, int x0, int y0, int bw, int bh, const float c[4], const float brush[3]) {
	for (int y = 0; y < bh; y++)
		for (int x = 0; x < bw; x++) {
			double m = mask[y * bw + x];
			if (m <= 0) continue;
			float *o = rg->data + ((size_t)(y0 + y - rg->y) * rg->w + (x0 + x - rg->x)) * 4;
			double qa = (double)o[3] + ((double)c[3] - o[3]) * m;
			if (qa <= o[3]) continue;
			o[3] = (float)qa;
			for (int i = 0; i < 3; i++) {
				double q = (double)o[i] + ((double)c[i] - o[i]) * m;
				o[i] = (float)fmin(q + (brush[i] * qa - q) * m, qa);
			}
		}
}

/* One line of a box blur (half-width half): n pixels, step floats apart; at the ends the window shrinks. */
static void blur_line(const float *src, float *dst, int n, size_t step, int half) {
	float s[4] = { 0, 0, 0, 0 };
	int lo = 0, hi = -1;
	for (int x = 0; x < n; x++) {
		for (; hi < imin(n - 1, x + half); ) { const float *q = src + (size_t)++hi * step; for (int i = 0; i < 4; i++) s[i] += q[i]; }
		for (; lo < x - half; lo++) { const float *q = src + (size_t)lo * step; for (int i = 0; i < 4; i++) s[i] -= q[i]; }
		float *d = dst + (size_t)x * step, k = 1.0f / (float)(hi - lo + 1);
		for (int i = 0; i < 4; i++) d[i] = fmax2(s[i] * k, 0.0f);
	}
}

/* Box blur of src (ew x eh RGBA), across and then down. */
static void box_blur(const float *src, float *tmp, float *wet, int ew, int eh, int half) {
	for (int y = 0; y < eh; y++) blur_line(src + (size_t)y * ew * 4, tmp + (size_t)y * ew * 4, ew, 4, half);
	for (int x = 0; x < ew; x++) blur_line(tmp + (size_t)x * 4, wet + (size_t)x * 4, eh, (size_t)ew * 4, half);
}

/* 0x475cc0 with the wet buffer of 0x479f80: the target is a box blur of the canvas under the dab,
 * moved toward the dab colour by k, which ramps from the Smoothing pressure up. With Dilution 0
 * the blur ignores transparency and is opaque (the manual's "different algorithm"). */
static void stamp_water(SaiStroke *st, SaiRegion *rg, const float *mask, int x0, int y0, int bw, int bh, const float c[4],
	float pressure, float diameter) {
	const SaiParams *p = &st->p;
	float s = p->smoothing;
	float k = s >= 1 ? 0.0f : fmin2(1.0f, fmax2(0.0f, pressure - s) / (1 - s));
	int box = imax(3, imin(255, ((int)floorf(diameter / 4.0f) | 1)));
	int half = box >> 1;
	int ex0 = imax(rg->x, x0 - half), ey0 = imax(rg->y, y0 - half);
	int ex1 = imin(rg->x + rg->w, x0 + bw + half), ey1 = imin(rg->y + rg->h, y0 + bh + half);
	int ew = ex1 - ex0, eh = ey1 - ey0;
	size_t n = (size_t)ew * eh * 4;
	float *all = grow(&st->blur, &st->blur_cap, n * 3);
	float *src = all, *tmp = all + n, *wet = all + 2 * n;
	bool opaque = p->dilution <= 0;
	float ca = fmax2(c[3], 1e-6f);
	for (int y = 0; y < eh; y++)
		for (int x = 0; x < ew; x++) {
			const float *o = rg->data + ((size_t)(ey0 + y - rg->y) * rg->w + (ex0 + x - rg->x)) * 4;
			float *d = src + ((size_t)y * ew + x) * 4;
			if (opaque && o[3] < 1.0f / 255.0f) { /* Dilution 0: an empty pixel joins the blur as the paint colour (0x47a0c6) */
				d[0] = c[0] / ca; d[1] = c[1] / ca; d[2] = c[2] / ca; d[3] = 1;
			} else if (opaque) {
				d[0] = o[0] / o[3]; d[1] = o[1] / o[3]; d[2] = o[2] / o[3]; d[3] = 1;
			} else memcpy(d, o, 4 * sizeof(float));
		}
	box_blur(src, tmp, wet, ew, eh, half);
	for (int y = 0; y < bh; y++)
		for (int x = 0; x < bw; x++) {
			float m = mask[y * bw + x];
			if (m <= 0) continue;
			float *o = rg->data + ((size_t)(y0 + y - rg->y) * rg->w + (x0 + x - rg->x)) * 4;
			const float *w = wet + ((size_t)(y0 + y - ey0) * ew + (x0 + x - ex0)) * 4;
			float wr = w[0], wg = w[1], wb = w[2], wa = w[3];
			if (opaque) { wr *= wa; wg *= wa; wb *= wa; }
			float tr = wr + (c[0] - wr) * k, tg = wg + (c[1] - wg) * k, tb = wb + (c[2] - wb) * k, ta = wa + (c[3] - wa) * k;
			float a = o[3] + (ta - o[3]) * m;
			o[3] = a;
			o[0] = fmin2(o[0] + (tr - o[0]) * m, a);
			o[1] = fmin2(o[1] + (tg - o[1]) * m, a);
			o[2] = fmin2(o[2] + (tb - o[2]) * m, a);
		}
}

const float *sai_stroke_mask(SaiStroke *st, double cx, double cy, float pressure, Rect clip, Rect *box) {
	float d = sai_diameter(st, pressure);
	float R = (d + 1.0f) / 2.0f;
	float D = dab_density(st, pressure, d);
	int x0 = imax(clip.x0, (int)floor(cx - R - 1)), y0 = imax(clip.y0, (int)floor(cy - R - 1));
	int x1 = imin(clip.x1, (int)ceil(cx + R + 1)), y1 = imin(clip.y1, (int)ceil(cy + R + 1));
	*box = rect_make(0, 0, 0, 0);
	if (x1 <= x0 || y1 <= y0) return NULL;
	int bw = x1 - x0, bh = y1 - y0;
	float *mask = grow(&st->mask, &st->mask_cap, (size_t)bw * bh);
	if (!dab_mask(st, mask, x0, y0, bw, bh, cx, cy, R, D)) return NULL;
	*box = rect_make(x0, y0, x1, y1);
	return mask;
}

Rect sai_stroke_dab(SaiStroke *st, double cx, double cy, float pressure, SaiRegion *rg) {
	Rect b;
	float *mask = (float *)sai_stroke_mask(st, cx, cy, pressure, rect_xywh(rg->x, rg->y, rg->w, rg->h), &b);
	if (!mask) return b;
	int x0 = b.x0, y0 = b.y0, x1 = b.x1, y1 = b.y1, bw = x1 - x0, bh = y1 - y0;
	float d = sai_diameter(st, pressure), c[4];
	dab_colour(st, rg, mask, x0, y0, bw, bh, pressure, c);
	if (st->p.kind == SAI_MARKER) stamp_marker(rg, mask, x0, y0, bw, bh, c, st->p.color);
	else if (st->p.kind == SAI_WATER) stamp_water(st, rg, mask, x0, y0, bw, bh, c, pressure, d);
	else stamp_brush(rg, mask, x0, y0, bw, bh, c);
	return rect_make(x0, y0, x1, y1);
}
