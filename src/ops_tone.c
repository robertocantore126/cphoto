/* Destructive tonal & color adjustments ported from PhotoCraft crates/algo/src/tone.rs
 * and tone/shadows_highlights.rs (FX9). */
#define PC_MEM_TAG MEM_SCRATCH
#include "ops.h"
#include "raster_defer.h"
#include "trace/arena.h"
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

/* ---- blurs ---- */

typedef struct { const float *src; float *dst; const float *k; int w, h, r; } GaussJob;
enum { GAUSS_ROWS = 16, GAUSS_STRIP = 1024 };

/* Sample pairs from the middle out, a strip of pixels at a time. */
static void gauss_rows(void *vp, int part) {
	const GaussJob *j = vp;
	int w = j->w, r = j->r;
	for (int y = part * GAUSS_ROWS; y < imin((part + 1) * GAUSS_ROWS, j->h); y++) {
		const float *row = j->src + (size_t)y * w;
		float *dst = j->dst + (size_t)y * w;
		for (int x = 0; x < w; x++) {
			if (x == r && w > 2 * r) x = w - r; /* the inner ones: below */
			if (x >= w) break;
			float sum = row[x] * j->k[0];
			for (int d = 1; d <= r; d++) sum += (row[iclamp(x - d, 0, w - 1)] + row[iclamp(x + d, 0, w - 1)]) * j->k[d];
			dst[x] = sum;
		}
		for (int a = r; a < w - r; a += GAUSS_STRIP) {
			int n = imin(GAUSS_STRIP, w - r - a);
			float *o = dst + a;
			for (int i = 0; i < n; i++) o[i] = row[a + i] * j->k[0];
			for (int d = 1; d <= r; d++) {
				const float *p = row + a - d, *q = row + a + d;
				float f = j->k[d];
				for (int i = 0; i < n; i++) o[i] += (p[i] + q[i]) * f;
			}
		}
	}
}

static void gauss_cols(void *vp, int part) {
	const GaussJob *j = vp;
	int w = j->w;
	for (int a = 0; a < w; a += GAUSS_STRIP)
		for (int y = part * GAUSS_ROWS; y < imin((part + 1) * GAUSS_ROWS, j->h); y++) {
			int n = imin(GAUSS_STRIP, w - a);
			const float *m = j->src + (size_t)y * w + a;
			float *o = j->dst + (size_t)y * w + a;
			for (int i = 0; i < n; i++) o[i] = m[i] * j->k[0];
			for (int d = 1; d <= j->r; d++) {
				const float *p = j->src + (size_t)iclamp(y - d, 0, j->h - 1) * w + a, *q = j->src + (size_t)iclamp(y + d, 0, j->h - 1) * w + a;
				float f = j->k[d];
				for (int i = 0; i < n; i++) o[i] += (p[i] + q[i]) * f;
			}
		}
}

/* tmp: w x h */
static void gauss_blur_1f(float *buf, float *tmp, int w, int h, float sigma) {
	if (sigma <= 0.1f || w <= 0 || h <= 0) return;
	float k[257];
	int r = iclamp((int)ceilf(sigma * 2.5f), 1, 256);
	float s2 = 2.0f * sigma * sigma, ksum = 1.0f;
	k[0] = 1.0f;
	for (int i = 1; i <= r; i++) { k[i] = expf(-(float)(i * i) / s2); ksum += 2.0f * k[i]; }
	for (int i = 0; i <= r; i++) k[i] /= ksum;
	GaussJob j = { buf, tmp, k, w, h, r };
	par_for((h + GAUSS_ROWS - 1) / GAUSS_ROWS, gauss_rows, &j);
	j.src = tmp; j.dst = buf;
	par_for((h + GAUSS_ROWS - 1) / GAUSS_ROWS, gauss_cols, &j);
}

enum { BILAT_LEVELS = 17, BILAT_PART = 1 << 16 };
typedef struct { const float *luma; float *num, *den, *num_i, *den_i, *base; size_t n; float lv, inv_2sr2; } BilatJob;

static void bilat_weigh(void *vp, int part) {
	const BilatJob *j = vp;
	for (size_t i = (size_t)part * BILAT_PART, e = i + BILAT_PART < j->n ? i + BILAT_PART : j->n; i < e; i++) {
		float dl = j->luma[i] - j->lv, gw = expf(-dl * dl * j->inv_2sr2);
		j->den_i[i] = gw;
		j->num_i[i] = gw * j->luma[i];
	}
}

static void bilat_add(void *vp, int part) {
	const BilatJob *j = vp;
	for (size_t i = (size_t)part * BILAT_PART, e = i + BILAT_PART < j->n ? i + BILAT_PART : j->n; i < e; i++) {
		float d = fabsf(j->luma[i] - j->lv) * (float)(BILAT_LEVELS - 1);
		if (d >= 1.0f) continue;
		float it = 1.0f - d;
		j->num[i] += it * j->num_i[i];
		j->den[i] += it * j->den_i[i];
	}
}

static bool bilateral_base_luma(const float *luma, int w, int h, float radius, float sigma_r, float *out_base) {
	size_t n = (size_t)w * h;
	int parts = (int)((n + BILAT_PART - 1) / BILAT_PART);
	Arena a = { 0 };
	float *tmp = arena_floats(&a, n);
	BilatJob j = { luma, arena_try_zero(&a, n * sizeof(float)), arena_try_zero(&a, n * sizeof(float)), arena_floats(&a, n), arena_floats(&a, n), out_base, n, 0.0f, 0.0f };
	if (!tmp || !j.num || !j.den || !j.num_i || !j.den_i) { arena_free(&a); return false; }
	float sigma_s = fmaxf(radius * 1.1424f, 0.5f), sr = fmaxf(sigma_r, 0.04f);
	j.inv_2sr2 = 0.5f / (sr * sr);
	for (int l = 0; l < BILAT_LEVELS; l++) {
		j.lv = (float)l / (float)(BILAT_LEVELS - 1);
		par_for(parts, bilat_weigh, &j);
		gauss_blur_1f(j.num_i, tmp, w, h, sigma_s);
		gauss_blur_1f(j.den_i, tmp, w, h, sigma_s);
		par_for(parts, bilat_add, &j);
	}
	for (size_t i = 0; i < n; i++) out_base[i] = j.den[i] > 1e-6f ? j.num[i] / j.den[i] : luma[i];
	arena_free(&a);
	return true;
}

/* ---- one command: at once on a small area, else in the background (surface_defer_whole) ---- */

typedef struct ToneOp {
	bool (*fn)(const struct ToneOp *o, float *px, const float *sel, int w, int h, Arena *a); /* false: no memory */
	Rect r, lr;            /* in the document, in the layer */
	bool has_sel, has_from;
	Surface sel, from;     /* from: Match Color's other layer, its lr in from_r */
	Rect from_r;
	union { ShadowsHighlightsParams sh; HdrToningParams hdr; MatchColorParams mc; } u;
} ToneOp;

enum { TONE_NOW = 256 * 256 };

static void tone_free(void *vp) {
	ToneOp *o = vp;
	if (o->has_sel) surface_free(&o->sel);
	if (o->has_from) surface_free(&o->from);
}

typedef struct { const Surface *s; Rect r; float *px; } RectJob;
static void rect_rows(void *vp, int i) {
	const RectJob *j = vp;
	int y0 = tile_of(j->r.y0) * TILE_SIZE + i * TILE_SIZE;
	Rect b = rect_isect(rect_make(j->r.x0, y0, j->r.x1, y0 + TILE_SIZE), j->r);
	if (!rect_is_empty(b)) surface_read_rgba_region(j->s, b, j->px + (size_t)(b.y0 - j->r.y0) * rect_w(j->r) * 4);
}
static void read_rect(const Surface *s, Rect r, float *px) {
	RectJob j = { s, r, px };
	par_for(tile_of(r.y1 - 1) - tile_of(r.y0) + 1, rect_rows, &j);
}

static void tone_run(Surface *s, void *vp) {
	const ToneOp *o = vp;
	int w = rect_w(o->r), h = rect_h(o->r);
	size_t n = (size_t)w * h;
	Arena a = { 0 };
	float *px = arena_floats(&a, n * 4), *orig = o->has_sel ? arena_floats(&a, n * 4) : NULL, *sel = o->has_sel ? arena_floats(&a, n) : NULL;
	bool ok = px && (!o->has_sel || (orig && sel));
	if (ok) {
		read_rect(s, o->lr, px);
		if (sel) {
			memcpy(orig, px, n * 4 * sizeof(float));
			surface_read_mask_region(&o->sel, o->r, sel);
		}
		ok = o->fn(o, px, sel, w, h, &a);
	}
	if (ok) {
		for (size_t i = 0; sel && i < n; i++)
			for (int k = 0; k < 4; k++) px[i * 4 + k] = orig[i * 4 + k] + (px[i * 4 + k] - orig[i * 4 + k]) * sel[i];
		surface_write_rgba_region(s, o->lr, px);
	} else defer_whole_failed();
	arena_free(&a);
}

/* Takes o. */
static Rect tone_apply(const Document *d, Layer *l, ToneOp *o, bool in_sel) {
	o->r = in_sel && d->has_selection ? rect_isect(sel_bounds(d), doc_bounds(d)) : doc_bounds(d);
	if (rect_is_empty(o->r)) { tone_free(o); return o->r; }
	o->lr = rect_make(o->r.x0 - l->ox, o->r.y0 - l->oy, o->r.x1 - l->ox, o->r.y1 - l->oy);
	if ((o->has_sel = in_sel && d->has_selection)) surface_clone(&o->sel, &d->selection);
	if ((int64_t)rect_w(o->r) * rect_h(o->r) <= TONE_NOW) { tone_run(&l->pixels, o); tone_free(o); }
	else surface_defer_whole(&l->pixels, o->lr, &(WholeOp){ .fn = tone_run, .params = o, .psize = sizeof *o, .free_params = tone_free,
		.all_tiles = !l->pixels.fmt.alpha || l->pixels.def[pf_channels(l->pixels.fmt) - 1] > 0.0f });
	return o->r;
}

static bool tone_layer_ok(const Document *d, const Layer *l) { return d && l && l->kind == LAYER_RASTER && doc_ptr_can(d, l, LOCK_ACT_PAINT); }

/* A function over the rows of px, on every core. */
typedef struct ToneRows { void (*fn)(const struct ToneRows *t, size_t i0, size_t i1); const ToneOp *o; float *px; int w, h; const float *a, *b; float *lo, *hi; const void *more; } ToneRows;
static void tone_row(void *vp, int y) { const ToneRows *t = vp; t->fn(t, (size_t)y * t->w, (size_t)(y + 1) * t->w); }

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

static void sh_rows(const ToneRows *t, size_t i0, size_t i1) {
	const ShadowsHighlightsParams *p = &t->o->u.sh;
	float sa = p->shadow_amount * 0.01f, st = fmaxf(p->shadow_tone * 0.01f, 0.05f);
	float ha = p->highlight_amount * 0.01f, ht = fmaxf(p->highlight_tone * 0.01f, 0.05f);
	float mt = p->midtone * 0.01f, col = 1.0f + p->color * 0.01f * 0.6f;
	for (size_t i = i0; i < i1; i++) {
		float *q = t->px + i * 4;
		if (q[3] <= 0.0f) continue;
		float L = fmaxf(0.299f * q[0] + 0.587f * q[1] + 0.114f * q[2], 1e-4f);
		float sw = fmaxf(0.0f, 1.0f - t->a[i] / fmaxf(st * 1.35f, 1e-3f));
		sw = sw * sw * (3.0f - 2.0f * sw);
		float hw = fmaxf(0.0f, 1.0f - (1.0f - t->b[i]) / fmaxf(ht * 1.35f, 1e-3f));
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
}

static bool sh_run(const ToneOp *o, float *px, const float *sel, int w, int h, Arena *a) {
	(void)sel;
	const ShadowsHighlightsParams *p = &o->u.sh;
	size_t n = (size_t)w * h;
	float *luma = arena_floats(a, n), *sh_base = arena_floats(a, n), *hi_base = arena_floats(a, n);
	if (!luma || !sh_base || !hi_base) return false;
	for (size_t i = 0; i < n; i++)
		luma[i] = fclamp(0.299f * px[i * 4] + 0.587f * px[i * 4 + 1] + 0.114f * px[i * 4 + 2], 0.0f, 1.0f);
	sh_clip_levels(luma, n, p->black_clip, p->white_clip);
	if (!bilateral_base_luma(luma, w, h, p->shadow_radius, 0.25f, sh_base)) return false;
	if (fabsf(p->highlight_radius - p->shadow_radius) <= 0.5f) hi_base = sh_base;
	else if (!bilateral_base_luma(luma, w, h, p->highlight_radius, 0.25f, hi_base)) return false;
	ToneRows t = { .fn = sh_rows, .o = o, .px = px, .w = w, .h = h, .a = sh_base, .b = hi_base };
	par_for(h, tone_row, &t);
	return true;
}

Rect op_shadows_highlights(Document *d, Layer *l, const ShadowsHighlightsParams *p) {
	if (!p || !tone_layer_ok(d, l)) return rect_make(0, 0, 0, 0);
	return tone_apply(d, l, &(ToneOp){ .fn = sh_run, .u.sh = *p }, true);
}

static void hdr_log_rows(const ToneRows *t, size_t i0, size_t i1) {
	float lo = 1e9f, hi = -1e9f, *logL = (float *)t->more;
	for (size_t i = i0; i < i1; i++) {
		const float *q = t->px + i * 4;
		float lum = 0.2126f * srgb_lin(q[0]) + 0.7152f * srgb_lin(q[1]) + 0.0722f * srgb_lin(q[2]);
		float lv = logf(fmaxf(lum, 1e-4f));
		logL[i] = lv;
		if (lv < lo) lo = lv;
		if (lv > hi) hi = lv;
	}
	t->lo[i0 / t->w] = lo; t->hi[i0 / t->w] = hi;
}

static void hdr_rows(const ToneRows *t, size_t i0, size_t i1) {
	const HdrToningParams *p = &t->o->u.hdr;
	float comp = 1.0f / fmaxf(p->strength, 0.1f), exp_s = powf(2.0f, p->exposure);
	float det = 1.0f + p->detail * 0.01f, gam = 1.0f / fmaxf(p->gamma, 0.1f);
	float sh = p->shadow * 0.01f, hi = p->highlight * 0.01f, sat = 1.0f + p->saturation * 0.01f, vib = p->vibrance * 0.01f;
	const float *logL = t->a, *base = t->b;
	for (size_t i = i0; i < i1; i++) {
		float *q = t->px + i * 4;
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
}

static bool hdr_run(const ToneOp *o, float *px, const float *sel, int w, int h, Arena *a) {
	(void)sel;
	size_t n = (size_t)w * h;
	float *logL = arena_floats(a, n), *normL = arena_floats(a, n), *base = arena_floats(a, n), *lo = arena_floats(a, (size_t)h), *hi = arena_floats(a, (size_t)h);
	if (!logL || !normL || !base || !lo || !hi) return false;
	ToneRows t = { .fn = hdr_log_rows, .o = o, .px = px, .w = w, .h = h, .lo = lo, .hi = hi, .more = logL };
	par_for(h, tone_row, &t);
	float log_min = 1e9f, log_max = -1e9f;
	for (int y = 0; y < h; y++) { if (lo[y] < log_min) log_min = lo[y]; if (hi[y] > log_max) log_max = hi[y]; }
	float log_span = fmaxf(log_max - log_min, 1e-4f);
	for (size_t i = 0; i < n; i++) normL[i] = (logL[i] - log_min) / log_span;
	if (!bilateral_base_luma(normL, w, h, o->u.hdr.radius, 0.6f / log_span, base)) return false; /* 0.6 is in log units, normL is not */
	for (size_t i = 0; i < n; i++) base[i] = log_min + base[i] * log_span;
	t = (ToneRows){ .fn = hdr_rows, .o = o, .px = px, .w = w, .h = h, .a = logL, .b = base };
	par_for(h, tone_row, &t);
	return true;
}

Rect op_hdr_toning(Document *d, const HdrToningParams *p) {
	Layer *l = d && d->nlayers > 0 ? doc_active_mut(d) : NULL;
	if (!p || !tone_layer_ok(d, l)) return rect_make(0, 0, 0, 0);
	return tone_apply(d, l, &(ToneOp){ .fn = hdr_run, .u.hdr = *p }, false);
}

typedef struct { double mean[3], std[3]; bool valid; } LabStats;

enum { LAB_ROWS = 64 };
typedef struct { const float *px, *mask; float *lab; int w; } LabJob;
static void lab_row(void *vp, int y) {
	const LabJob *j = vp;
	for (size_t i = (size_t)y * j->w; i < (size_t)(y + 1) * j->w; i++)
		if (j->px[i * 4 + 3] * (j->mask ? j->mask[i] : 1.0f) > 0.01f) srgb_to_lab(j->px + i * 4, j->lab + i * 3);
}

/* The colours on every core, some rows at a time; the sums in the picture's order. lab: LAB_ROWS rows of 3. */
static LabStats compute_lab_stats(const float *px, const float *mask, int w, int h, float *lab) {
	LabStats st = { { 0 }, { 0 }, false };
	double wsum = 0.0;
	for (int pass = 0; pass < 2; pass++) {
		for (int y = 0; y < h; y += LAB_ROWS) {
			int rows = imin(LAB_ROWS, h - y);
			size_t at = (size_t)y * w, n = (size_t)rows * w;
			LabJob j = { px + at * 4, mask ? mask + at : NULL, lab, w };
			par_for(rows, lab_row, &j);
			for (size_t i = 0; i < n; i++) {
				float wt = j.px[i * 4 + 3] * (j.mask ? j.mask[i] : 1.0f);
				if (wt <= 0.01f) continue;
				if (pass) for (int c = 0; c < 3; c++) { double d = lab[i * 3 + c] - st.mean[c]; st.std[c] += d * d * wt; }
				else { for (int c = 0; c < 3; c++) st.mean[c] += lab[i * 3 + c] * wt; wsum += wt; }
			}
		}
		if (wsum <= 0.0) return st;
		for (int c = 0; c < 3; c++) if (pass) st.std[c] = sqrt(st.std[c] / wsum); else st.mean[c] /= wsum;
	}
	st.valid = true;
	return st;
}

static void mc_rows(const ToneRows *t, size_t i0, size_t i1) {
	const MatchColorParams *p = &t->o->u.mc;
	const LabStats *st = t->more;
	LabStats dst = st[0], src = st[1];
	float lm = p->luminance * 0.01f, im = p->intensity * 0.01f, blend = 1.0f - fclamp(p->fade * 0.01f, 0.0f, 1.0f);
	for (size_t i = i0; i < i1; i++) {
		float *q = t->px + i * 4;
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

static bool mc_run(const ToneOp *o, float *px, const float *sel, int w, int h, Arena *a) {
	const MatchColorParams *p = &o->u.mc;
	float *lab = arena_floats(a, (size_t)w * LAB_ROWS * 3), *spx = o->has_from ? arena_floats(a, (size_t)w * h * 4) : NULL;
	if (!lab || (o->has_from && !spx)) return false;
	LabStats st[2];
	st[0] = st[1] = compute_lab_stats(px, p->use_sel_target ? sel : NULL, w, h, lab);
	if (o->has_from) {
		read_rect(&o->from, o->from_r, spx);
		st[1] = compute_lab_stats(spx, p->use_sel_source ? sel : NULL, w, h, lab);
	}
	if (!st[0].valid || !st[1].valid) return true;
	ToneRows t = { .fn = mc_rows, .o = o, .px = px, .w = w, .h = h, .more = st };
	par_for(h, tone_row, &t);
	return true;
}

Rect op_match_color(Document *d, Layer *l, const MatchColorParams *p) {
	if (!p || !tone_layer_ok(d, l)) return rect_make(0, 0, 0, 0);
	ToneOp o = { .fn = mc_run, .u.mc = *p };
	if (p->source_layer >= 0 && p->source_layer < d->nlayers && d->layers[p->source_layer]->kind == LAYER_RASTER) {
		const Layer *sl = d->layers[p->source_layer];
		Rect r = d->has_selection ? rect_isect(sel_bounds(d), doc_bounds(d)) : doc_bounds(d);
		layer_ensure_loaded(sl);
		o.has_from = true;
		surface_clone(&o.from, &sl->pixels);
		o.from_r = rect_make(r.x0 - sl->ox, r.y0 - sl->oy, r.x1 - sl->ox, r.y1 - sl->oy);
	}
	return tone_apply(d, l, &o, true);
}

/* ---- pixel by pixel ---- */

typedef struct { ReplaceColorParams p; float max_d, loc_rad; } ReplaceCtx;

static void replace_row(void *vp, int x0, int y, int w, float *px, const float *sel) {
	const ReplaceCtx *c = vp;
	const ReplaceColorParams *p = &c->p;
	float s_adj = p->saturation * 0.01f, l_adj = p->lightness * 0.01f;
	for (int x = 0; x < w; x++) {
		float *q = px + (size_t)x * 4;
		if (q[3] <= 0.0f) continue;
		float dr = q[0] - p->color[0], dg = q[1] - p->color[1], db = q[2] - p->color[2];
		float dist = sqrtf(dr * dr + dg * dg + db * db);
		float m = fclamp(1.0f - (dist - c->max_d * 0.2f) / fmaxf(c->max_d * 0.8f, 1e-4f), 0.0f, 1.0f);
		if (p->localized && m > 0.0f) {
			float sd = hypotf((float)(x0 + x) - p->pick_x, (float)y - p->pick_y);
			m *= fclamp(1.0f - sd / c->loc_rad, 0.0f, 1.0f);
		}
		if (m <= 0.0f) continue;
		float o[3] = { q[0], q[1], q[2] };
		Hsl hsl = rgb_to_hsl(o);
		float nh = hsl.h + p->hue / 360.0f; nh -= floorf(nh);
		float ns = fclamp(s_adj > 0.0f ? hsl.s + (1.0f - hsl.s) * s_adj : hsl.s * (1.0f + s_adj), 0.0f, 1.0f);
		float nl = fclamp(l_adj > 0.0f ? hsl.l + (1.0f - hsl.l) * l_adj : hsl.l * (1.0f + l_adj), 0.0f, 1.0f);
		hsl_to_rgb(nh, ns, nl, o);
		for (int k = 0; k < 3; k++) {
			float e = q[k] + (o[k] - q[k]) * m;
			q[k] = sel ? q[k] + (e - q[k]) * sel[x] : e;
		}
	}
}

Rect op_replace_color(Document *d, Layer *l, const ReplaceColorParams *p) {
	if (!p || !tone_layer_ok(d, l)) return rect_make(0, 0, 0, 0);
	Rect r = d->has_selection ? rect_isect(sel_bounds(d), doc_bounds(d)) : doc_bounds(d);
	if (rect_is_empty(r)) return r;
	ReplaceCtx c = { *p, fmaxf((p->fuzziness / 200.0f) * 1.73205f, 1e-4f), fmaxf((p->range * 0.01f) * (float)imax(d->w, d->h), 1.0f) };
	ops_map_pixels_later(d, l, r, replace_row, &c, sizeof c, NULL, true);
	return r;
}

static bool eq_run(const ToneOp *o, float *px, const float *sel, int w, int h, Arena *a) {
	(void)o; (void)sel; (void)a;
	adj_equalize_buf(px, w * h, 1.0f, NULL);
	return true;
}

Rect op_equalize(Document *d, Layer *l) {
	if (!tone_layer_ok(d, l)) return rect_make(0, 0, 0, 0);
	return tone_apply(d, l, &(ToneOp){ .fn = eq_run }, true);
}
