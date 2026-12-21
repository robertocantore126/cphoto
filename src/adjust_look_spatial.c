/* Spatial passes for ADJ_PHOTO_LOOK (L0): Optics (Distortion, Lateral CA, Optical Vignette),
 * Detail (Hot-Pixel Removal, Bilateral Luminance/Color NR, Unsharp Mask), Lens Blur (Bokeh),
 * and Effects (Post-Crop Vignette + Film Grain).
 *
 * Distortion, CA, Detail and Lens Blur read pixels other than the one they write, so a tile needs
 * the backdrop around (or, distorted, away from) itself: adj_look_source_rect says which, the
 * compositor supplies it (compose_look.c). Every position is computed from absolute document
 * coordinates, so a pixel comes out the same whatever rect it is rendered in. At pyramid level
 * shift, level pixel X stands for document pixel X << shift, as in every stepped read. */
#define PC_MEM_TAG MEM_SCRATCH
#include "adjust.h"
#include "trace/trace.h"
#include <math.h>
#include <string.h>

static float smooth01(float x) { x = fclamp(x, 0.0f, 1.0f); return x * x * (3.0f - 2.0f * x); }
static float luma(const float *p) { return 0.299f * p[0] + 0.587f * p[1] + 0.114f * p[2]; }

typedef struct { float *px; Rect r; } Area; /* straight RGBA over r */

static float *area_at(const Area *s, int x, int y) {
	return s->px + ((size_t)(y - s->r.y0) * rect_w(s->r) + (x - s->r.x0)) * 4;
}

static const float *area_clamped(const Area *s, int x, int y) {
	return area_at(s, iclamp(x, s->r.x0, s->r.x1 - 1), iclamp(y, s->r.y0, s->r.y1 - 1));
}

static void area_copy(const Area *dst, const Area *src) {
	for (int y = dst->r.y0; y < dst->r.y1; y++)
		memcpy(area_at(dst, dst->r.x0, y), area_at(src, dst->r.x0, y), (size_t)rect_w(dst->r) * 4 * sizeof(float));
}

/* ---- what is on, and how far it reaches ---- */

static bool optics_moves(const Adjust *a) {
	return a->look_opt_ca || a->look_opt_lens || fabsf(a->look_opt_dist) > 1e-3f ||
		fabsf(a->look_ca_red) > 1e-3f || fabsf(a->look_ca_blue) > 1e-3f;
}
static bool optics_on(const Adjust *a) { return optics_moves(a) || fabsf(a->look_opt_vig) > 1e-3f; }
static bool detail_on(const Adjust *a) {
	return a->look_sharp_amt > 1e-3f || a->look_nr_lum > 1e-3f || a->look_nr_color > 1e-3f || a->look_nr_outliers;
}
static bool blur_on(const Adjust *a) { return a->look_lb_enabled && a->look_lb_amount > 1e-3f; }

static int sharpen_step(const Adjust *a, int shift) {
	return imax(1, (int)lroundf(fclamp(a->look_sharp_rad, 0.5f, 20.0f)) >> shift);
}
static float blur_radius(const Adjust *a, int shift) { /* 30 document pixels at most */
	return fclamp(a->look_lb_amount * 0.12f, 0.0f, 30.0f) / (float)(1 << shift);
}

static void optics_gains(const Adjust *a, float *k, float *ca_r, float *ca_b) {
	*k = (a->look_opt_dist * 0.0022f) + (a->look_opt_lens ? 0.04f : 0.0f);
	*ca_r = a->look_ca_red * 0.00025f + (a->look_opt_ca ? -0.004f : 0.0f);
	*ca_b = a->look_ca_blue * 0.00025f + (a->look_opt_ca ? 0.004f : 0.0f);
}

static Rect level_bounds(int shift, int doc_w, int doc_h) {
	int m = (1 << shift) - 1;
	return rect_make(0, 0, (doc_w + m) >> shift, (doc_h + m) >> shift);
}

static Rect grown(Rect r, int by, Rect bounds) {
	return rect_isect(rect_make(r.x0 - by, r.y0 - by, r.x1 + by, r.y1 + by), bounds);
}

/* What the pass before Detail / before Lens Blur has to cover for r to come out right. */
static Rect blur_input(const Adjust *a, Rect r, int shift, Rect b) {
	return blur_on(a) ? grown(r, (int)ceilf(blur_radius(a, shift)), b) : r;
}
static Rect detail_input(const Adjust *a, Rect r, int shift, Rect b) {
	return detail_on(a) ? grown(r, sharpen_step(a, shift), b) : r;
}

typedef struct { float lo, hi; } Span;
static Span span_mul(Span a, Span b) {
	float p = a.lo * b.lo, q = a.lo * b.hi, r = a.hi * b.lo, s = a.hi * b.hi;
	return (Span){ fminf(fminf(p, q), fminf(r, s)), fmaxf(fmaxf(p, q), fmaxf(r, s)) };
}
static Span span_sq(Span a) {
	float p = a.lo * a.lo, q = a.hi * a.hi;
	return (Span){ a.lo <= 0.0f && a.hi >= 0.0f ? 0.0f : fminf(p, q), fmaxf(p, q) };
}

/* The level pixels [lo, hi) a bilinear sample anywhere in the document span n (-1..1) can touch. */
static void span_to_px(Span n, float half, int shift, int size, int *lo, int *hi) {
	float inv = 1.0f / (float)(1 << shift);
	*lo = iclamp((int)floorf(fclamp((n.lo * half + half - 0.5f) * inv, 0.0f, (float)size)) - 1, 0, size - 1);
	*hi = iclamp((int)floorf(fclamp((n.hi * half + half - 0.5f) * inv, 0.0f, (float)size)) + 3, *lo + 1, size);
}

/* Bounds of where Optics samples from for every pixel of r, by interval arithmetic. */
static Rect optics_source(const Adjust *a, Rect r, int shift, int doc_w, int doc_h, Rect b) {
	float k, ca_r, ca_b, hw = 0.5f * (float)doc_w, hh = 0.5f * (float)doc_h;
	optics_gains(a, &k, &ca_r, &ca_b);
	Span nx = { ((float)(r.x0 << shift) + 0.5f - hw) / hw, ((float)((r.x1 - 1) << shift) + 0.5f - hw) / hw };
	Span ny = { ((float)(r.y0 << shift) + 0.5f - hh) / hh, ((float)((r.y1 - 1) << shift) + 0.5f - hh) / hh };
	Span xx = span_sq(nx), yy = span_sq(ny), r2 = { xx.lo + yy.lo, xx.hi + yy.hi };
	Span g = span_mul((Span){ k, k }, r2), s = { 1.0f + g.lo, 1.0f + g.hi };
	Rect out = { 0, 0, 0, 0 };
	const float ca[3] = { 0.0f, ca_r, ca_b };
	for (int c = 0; c < 3; c++) {
		Span q = span_mul((Span){ ca[c], ca[c] }, r2), t = span_mul(s, (Span){ 1.0f + q.lo, 1.0f + q.hi });
		Rect o;
		span_to_px(span_mul(nx, t), hw, shift, b.x1, &o.x0, &o.x1);
		span_to_px(span_mul(ny, t), hh, shift, b.y1, &o.y0, &o.y1);
		out = rect_union(out, o);
	}
	return out;
}

bool adj_look_needs_area(const Adjust *a) {
	if (!a || a->kind != ADJ_PHOTO_LOOK || a->look_intensity <= 0.001f) return false;
	Adjust eff;
	adj_look_effective(a, &eff);
	return optics_moves(&eff) || detail_on(&eff) || blur_on(&eff);
}

Rect adj_look_source_rect(const Adjust *in_a, Rect r, int shift, int doc_w, int doc_h) {
	Adjust eff;
	adj_look_effective(in_a, &eff);
	Rect b = level_bounds(shift, doc_w, doc_h), rr = rect_isect(r, b);
	if (rect_is_empty(rr)) return rr;
	Rect er = detail_input(&eff, blur_input(&eff, rr, shift, b), shift, b);
	return optics_moves(&eff) ? optics_source(&eff, er, shift, doc_w, doc_h, b) : er;
}

/* ---- the passes ---- */

/* Bilinear at level position (fx, fy), colour weighted by alpha: a transparent pixel's colour means
 * nothing and must not darken its neighbours. False where everything under the sample is clear. */
static bool sample_bilerp(const Area *s, Rect b, float fx, float fy, float out[4]) {
	fx = fclamp(fx, 0.0f, (float)(b.x1 - 1));
	fy = fclamp(fy, 0.0f, (float)(b.y1 - 1));
	int x0 = (int)fx, y0 = (int)fy;
	float tx = fx - (float)x0, ty = fy - (float)y0;
	const float *p[4] = { area_clamped(s, x0, y0), area_clamped(s, imin(x0 + 1, b.x1 - 1), y0),
		area_clamped(s, x0, imin(y0 + 1, b.y1 - 1)), area_clamped(s, imin(x0 + 1, b.x1 - 1), imin(y0 + 1, b.y1 - 1)) };
	if (p[0][3] >= 1.0f && p[1][3] >= 1.0f && p[2][3] >= 1.0f && p[3][3] >= 1.0f) {
		for (int c = 0; c < 3; c++) {
			float u = p[0][c] + (p[1][c] - p[0][c]) * tx, v = p[2][c] + (p[3][c] - p[2][c]) * tx;
			out[c] = u + (v - u) * ty;
		}
		out[3] = 1.0f;
		return true;
	}
	const float w[4] = { (1.0f - tx) * (1.0f - ty), tx * (1.0f - ty), (1.0f - tx) * ty, tx * ty };
	float acc[4] = { 0, 0, 0, 0 };
	for (int i = 0; i < 4; i++) {
		float wa = w[i] * fmaxf(p[i][3], 0.0f);
		for (int c = 0; c < 3; c++) acc[c] += p[i][c] * wa;
		acc[3] += wa;
	}
	if (acc[3] <= 1e-5f) { out[0] = out[1] = out[2] = out[3] = 0.0f; return false; }
	for (int c = 0; c < 3; c++) out[c] = acc[c] / acc[3];
	out[3] = acc[3];
	return true;
}

/* dst's alpha becomes the sampled coverage: 0 where the moved image has nothing to show. */
static void pass_optics(const Area *dst, const Area *src, int shift, int doc_w, int doc_h, const Adjust *a) {
	float k_dist, ca_r, ca_b;
	optics_gains(a, &k_dist, &ca_r, &ca_b);
	bool moves = optics_moves(a), split = fabsf(ca_r) > 1e-7f || fabsf(ca_b) > 1e-7f;
	float vig = (a->look_opt_vig * 0.01f) + (a->look_opt_lens ? 0.14f : 0.0f);
	float vmid = 0.25f + fclamp(a->look_opt_vig_mid * 0.01f, 0.0f, 1.0f) * 0.85f;
	float hw = 0.5f * (float)doc_w, hh = 0.5f * (float)doc_h, inv = 1.0f / (float)(1 << shift);
	Rect b = level_bounds(shift, doc_w, doc_h);

	for (int y = dst->r.y0; y < dst->r.y1; y++) {
		float ny = ((float)(y << shift) + 0.5f - hh) / hh;
		for (int x = dst->r.x0; x < dst->r.x1; x++) {
			float nx = ((float)(x << shift) + 0.5f - hw) / hw;
			float r2 = nx * nx + ny * ny;
			float *q = area_at(dst, x, y);
			if (moves) {
				float s_g = 1.0f + k_dist * r2, cg[4];
				sample_bilerp(src, b, (nx * s_g * hw + hw - 0.5f) * inv, (ny * s_g * hh + hh - 0.5f) * inv, cg);
				if (split && cg[3] > 0.0f) {
					float s_r = s_g * (1.0f + ca_r * r2), s_b = s_g * (1.0f + ca_b * r2), t[4];
					if (sample_bilerp(src, b, (nx * s_r * hw + hw - 0.5f) * inv, (ny * s_r * hh + hh - 0.5f) * inv, t)) cg[0] = t[0];
					if (sample_bilerp(src, b, (nx * s_b * hw + hw - 0.5f) * inv, (ny * s_b * hh + hh - 0.5f) * inv, t)) cg[2] = t[2];
				}
				memcpy(q, cg, sizeof cg);
			}
			if (fabsf(vig) > 1e-4f) {
				float vf = smooth01((sqrtf(r2) - (vmid - 0.35f)) / 0.70f);
				float mul = fmaxf(0.0f, 1.0f + vig * vf * 0.75f);
				for (int c = 0; c < 3; c++) q[c] = fclamp(q[c] * mul, 0.0f, 1.0f);
			}
		}
	}
}

typedef struct { float lum, color, inv_2sig_l2, inv_2sig_c2, keep, kcol; bool outliers; } NoiseParams;

static void reduce_noise(const Area *src, int x, int y, const NoiseParams *np, float c[3]) {
	const float *p = area_at(src, x, y);
	float L0 = luma(p), sum[3] = { 0, 0, 0 }, wsum = 0.0f, csum[3] = { 0, 0, 0 }, cwsum = 0.0f;
	float avg[3] = { 0, 0, 0 };
	bool do_l = np->lum > 1e-4f, do_c = np->color > 1e-4f, do_o = np->outliers;
	for (int dy = -1; dy <= 1; dy++) {
		for (int dx = -1; dx <= 1; dx++) {
			const float *nb = area_clamped(src, x + dx, y + dy);
			if (nb[3] <= 0.0f) nb = p; /* nothing there */
			float Ln = luma(nb);
			if (do_o) { avg[0] += nb[0] * (1.0f / 9.0f); avg[1] += nb[1] * (1.0f / 9.0f); avg[2] += nb[2] * (1.0f / 9.0f); }
			if (do_l) {
				float dl = Ln - L0, wl = expf(-(dl * dl) * np->inv_2sig_l2);
				sum[0] += nb[0] * wl; sum[1] += nb[1] * wl; sum[2] += nb[2] * wl; wsum += wl;
			}
			if (do_c) {
				float e0 = (nb[0] - Ln) - (p[0] - L0), e1 = (nb[1] - Ln) - (p[1] - L0), e2 = (nb[2] - Ln) - (p[2] - L0);
				float wc = expf(-(e0 * e0 + e1 * e1 + e2 * e2) * np->inv_2sig_c2);
				csum[0] += nb[0] * wc; csum[1] += nb[1] * wc; csum[2] += nb[2] * wc; cwsum += wc;
			}
		}
	}
	if (do_o && fabsf(L0 - luma(avg)) > 0.28f) memcpy(c, avg, sizeof avg);
	if (do_l) {
		float bl[3] = { sum[0] / wsum, sum[1] / wsum, sum[2] / wsum };
		float d = (luma(bl) - L0) * np->lum * np->keep;
		for (int k = 0; k < 3; k++) c[k] = fclamp(c[k] + d, 0.0f, 1.0f);
	}
	if (do_c) {
		float m[3] = { csum[0] / cwsum, csum[1] / cwsum, csum[2] / cwsum };
		float Lm = luma(m), Lc = luma(c);
		for (int k = 0; k < 3; k++) c[k] = fclamp(Lc + ((c[k] - Lc) * (1.0f - np->kcol) + (m[k] - Lm) * np->kcol), 0.0f, 1.0f);
	}
}

static void pass_detail(const Area *dst, const Area *src, int shift, const Adjust *a) {
	float sig_l = 0.04f + (1.0f - fclamp(a->look_nr_detail * 0.01f, 0.0f, 1.0f)) * 0.22f;
	float sig_c = 0.05f / powf(fclamp(a->look_nr_color_detail * 0.01f, 0.1f, 1.0f), 4.0f);
	NoiseParams np = { .lum = fclamp(a->look_nr_lum * 0.01f, 0.0f, 3.0f), .color = fclamp(a->look_nr_color * 0.01f, 0.0f, 3.0f),
		.inv_2sig_l2 = 1.0f / (2.0f * sig_l * sig_l), .inv_2sig_c2 = 1.0f / (2.0f * sig_c * sig_c),
		.keep = 1.0f - fclamp(a->look_nr_contrast * 0.005f, 0.0f, 0.5f), .outliers = a->look_nr_outliers };
	np.kcol = np.color * (0.5f + fclamp(a->look_nr_color_smooth * 0.005f, 0.0f, 0.5f));
	bool noise = np.lum > 1e-4f || np.color > 1e-4f || np.outliers;
	float sh_amt = fclamp(a->look_sharp_amt * 0.012f, 0.0f, 12.0f);
	float sh_det = 0.35f + fclamp(a->look_sharp_detail * 0.01f, 0.0f, 3.0f) * 0.65f;
	float sh_msk = fclamp(a->look_sharp_mask * 0.0025f, 0.0f, 0.25f);
	int step = sharpen_step(a, shift);
	static const int DX[4] = { -1, 1, 0, 0 }, DY[4] = { 0, 0, -1, 1 };

	for (int y = dst->r.y0; y < dst->r.y1; y++) {
		for (int x = dst->r.x0; x < dst->r.x1; x++) {
			const float *p = area_at(src, x, y);
			float *q = area_at(dst, x, y), c[3] = { p[0], p[1], p[2] };
			q[3] = p[3];
			if (p[3] <= 0.0f) continue;
			if (noise) reduce_noise(src, x, y, &np, c);
			if (sh_amt > 1e-4f) {
				float L0 = luma(p), blurL = 0.0f;
				for (int k = 0; k < 4; k++) {
					const float *nb = area_clamped(src, x + DX[k] * step, y + DY[k] * step);
					blurL += 0.25f * (nb[3] > 0.0f ? luma(nb) : L0);
				}
				float diff = L0 - blurL;
				if (fabsf(diff) > sh_msk) {
					float d = diff * sh_amt * sh_det;
					for (int k = 0; k < 3; k++) c[k] = fclamp(c[k] + d, 0.0f, 1.0f);
				}
			}
			memcpy(q, c, sizeof c);
		}
	}
}

/* Distance to the edge of the aperture at angle th, for a unit circle (0) or a 5/6/8-blade iris. */
static float iris_edge(int shape, float th) {
	static const int BLADES[4] = { 0, 5, 6, 8 };
	int n = BLADES[iclamp(shape, 0, 3)];
	if (!n) return 1.0f;
	float seg = 6.2831853f / (float)n, t = th + 1.5707963f;
	t -= floorf(t / seg) * seg;
	return cosf(0.5f * seg) / cosf(t - 0.5f * seg);
}

static void pass_lens_blur(const Area *dst, const Area *src, int shift, int doc_w, int doc_h, const Adjust *a) {
	float max_r = blur_radius(a, shift), min_r = 0.35f;
	float boost = fclamp(a->look_lb_boost * 0.025f, 0.0f, 7.5f);
	float trans = 0.15f + fclamp(a->look_lb_trans * 0.01f, 0.0f, 1.0f) * 0.70f;
	float inv_w = 1.0f / (float)doc_w, inv_h = 1.0f / (float)doc_h;
	float off[12][2];
	for (int k = 0; k < 12; k++) { /* eight taps on the rim, four half way */
		float th = k < 8 ? (float)k * 0.78539816f : (float)(k - 8) * 1.5707963f;
		float e = iris_edge(a->look_lb_shape, th) * (k < 8 ? 1.0f : 0.5f);
		off[k][0] = cosf(th) * e; off[k][1] = sinf(th) * e;
	}

	for (int y = dst->r.y0; y < dst->r.y1; y++) {
		float vy = ((float)(y << shift) + 0.5f) * inv_h;
		for (int x = dst->r.x0; x < dst->r.x1; x++) {
			float vx = ((float)(x << shift) + 0.5f) * inv_w, dist;
			if (a->look_lb_focus == 0) dist = sqrtf((vx - 0.5f) * (vx - 0.5f) + (vy - 0.5f) * (vy - 0.5f)) * 1.8f;
			else if (a->look_lb_focus == 1) dist = fabsf(vy - 0.25f) * 1.6f;
			else if (a->look_lb_focus == 2) dist = fabsf(vy - 0.75f) * 1.6f;
			else dist = fabsf(vy - 0.5f) * 2.0f;
			float r = max_r * smooth01((dist - 0.22f) / trans);
			if (r < min_r) continue;
			float acc[3] = { 0, 0, 0 }, wsum = 0.0f;
			for (int k = 0; k < 12; k++) {
				const float *nb = area_clamped(src, x + (int)lroundf(off[k][0] * r), y + (int)lroundf(off[k][1] * r));
				float L = luma(nb);
				float w = fclamp(nb[3], 0.0f, 1.0f) * (1.0f + (L > 0.72f ? (L - 0.72f) * 3.5f * boost : 0.0f));
				for (int c = 0; c < 3; c++) acc[c] += nb[c] * w;
				wsum += w;
			}
			if (wsum <= 1e-5f) continue;
			float *q = area_at(dst, x, y);
			for (int c = 0; c < 3; c++) q[c] = fclamp(acc[c] / wsum, 0.0f, 1.0f);
		}
	}
}

static float grain_hash(int x, int y) {
	uint32_t h = (uint32_t)x * 374761393u + (uint32_t)y * 668265263u + 1442695041u;
	h = (h ^ (h >> 13)) * 1274126177u;
	h ^= (h >> 16);
	return (float)(h & 0xFFFFu) * (1.0f / 32767.5f) - 1.0f;
}

static void pass_effects_spatial(const Area *s, int shift, int doc_w, int doc_h, const Adjust *a) {
	float vig = a->look_vig_amount * 0.01f;
	float mid = 0.25f + fclamp(a->look_vig_mid * 0.01f, 0.0f, 1.0f) * 0.85f;
	float feath = 0.08f + fclamp(a->look_vig_feather * 0.01f, 0.0f, 1.0f) * 0.80f;
	float rnd = fclamp(a->look_vig_round * 0.01f, -1.0f, 1.0f);
	float vhi = fclamp(a->look_vig_hi * 0.01f, 0.0f, 1.0f);
	float g_amt = fclamp(a->look_grain_amount * 0.0018f, 0.0f, 1.0f);
	int g_step = imax(1, 1 + (int)(fclamp(a->look_grain_size * 0.01f, 0.0f, 1.0f) * 3.0f));
	float g_rough = 0.4f + fclamp(a->look_grain_rough * 0.01f, 0.0f, 1.0f) * 0.6f;
	float inv_hw = 2.0f / (float)imax(doc_w, 1), inv_hh = 2.0f / (float)imax(doc_h, 1);

	bool has_vig = fabsf(vig) > 1e-4f, has_grain = g_amt > 1e-5f;
	bool p_is_2 = rnd >= 0.0f;
	float p = p_is_2 ? 2.0f : (2.0f + (-rnd) * 2.5f);
	float inv_p = 1.0f / p;
	float vig_lo = mid - feath * 0.5f, inv_feath = 1.0f / fmaxf(feath, 0.05f);
	float g_w0 = (1.0f - g_rough * 0.5f) * g_amt, g_w1 = (g_rough * 0.5f) * g_amt;

	for (int y = s->r.y0; y < s->r.y1; y++) {
		int dy = y << shift, gy = dy / g_step;
		float ny = ((float)dy + 0.5f) * inv_hh - 1.0f;
		float ny_p = has_vig ? (p_is_2 ? ny * ny : powf(fabsf(ny), p)) : 0.0f;
		float *row = area_at(s, s->r.x0, y);
		for (int x = s->r.x0; x < s->r.x1; x++, row += 4) {
			if (row[3] <= 0.0f) continue;
			float c0 = row[0], c1 = row[1], c2 = row[2];
			if (has_vig) {
				int dx = x << shift;
				float nx = ((float)dx + 0.5f) * inv_hw - 1.0f;
				float rad = p_is_2 ? sqrtf(nx * nx + ny_p) : powf(powf(fabsf(nx), p) + ny_p, inv_p);
				float vf = smooth01((rad - vig_lo) * inv_feath);
				if (vig < 0.0f) {
					float L = 0.299f * c0 + 0.587f * c1 + 0.114f * c2;
					float prot = a->look_vig_style == 2 ? 1.0f : (1.0f - vhi * smooth01((L - 0.5f) * 2.0f));
					float mul = a->look_vig_style == 2 ? (1.0f - fclamp(-vig * vf, 0.0f, 1.0f)) : fmaxf(0.0f, 1.0f + vig * vf * prot);
					c0 *= mul; c1 *= mul; c2 *= mul;
				} else {
					float kv = vig * vf;
					c0 = fclamp(c0 + (1.0f - c0) * kv, 0.0f, 1.0f);
					c1 = fclamp(c1 + (1.0f - c1) * kv, 0.0f, 1.0f);
					c2 = fclamp(c2 + (1.0f - c2) * kv, 0.0f, 1.0f);
				}
			}
			if (has_grain) {
				int dx = x << shift, gx = dx / g_step;
				float gn = grain_hash(gx, gy) * g_w0 + grain_hash(dx, dy) * g_w1;
				float L = 0.299f * c0 + 0.587f * c1 + 0.114f * c2;
				float d = gn * (1.0f - fabsf(L * 2.0f - 1.0f) * 0.45f);
				c0 = fclamp(c0 + d, 0.0f, 1.0f);
				c1 = fclamp(c1 + d, 0.0f, 1.0f);
				c2 = fclamp(c2 + d, 0.0f, 1.0f);
			}
			row[0] = c0; row[1] = c1; row[2] = c2;
		}
	}
}

size_t adj_look_work_floats(const Adjust *in_a, Rect r, int shift, int doc_w, int doc_h) {
	Adjust eff;
	adj_look_effective(in_a, &eff);
	Rect b = level_bounds(shift, doc_w, doc_h), rr = rect_isect(r, b);
	if (rect_is_empty(rr)) return 0;
	Rect er = detail_input(&eff, blur_input(&eff, rr, shift, b), shift, b);
	return (size_t)rect_w(er) * rect_h(er) * 4 * 2;
}

void adj_look_spatial(float *rgba, Rect r, const float *src, Rect sr, int shift, int doc_w, int doc_h,
	const Adjust *in_a, float *work) {
	if (!rgba || !src || !work || doc_w <= 0 || doc_h <= 0 || !in_a) return;
	Adjust eff;
	adj_look_effective(in_a, &eff);
	const Adjust *a = &eff;
	Rect b = level_bounds(shift, doc_w, doc_h), rr = rect_isect(r, b);
	if (rect_is_empty(rr) || rect_is_empty(sr)) return;
	if (optics_on(a) || detail_on(a) || blur_on(a)) {
		Rect br = blur_input(a, rr, shift, b), er = detail_input(a, br, shift, b);
		size_t half = (size_t)rect_w(er) * rect_h(er) * 4;
		Area in = { (float *)src, sr }, out = { rgba, r }, cur = { work, er }, next = { work + half, er };
		if (!optics_moves(a)) {
			for (int y = er.y0; y < er.y1; y++)
				for (int x = er.x0; x < er.x1; x++) memcpy(area_at(&cur, x, y), area_clamped(&in, x, y), 4 * sizeof(float));
		}
		if (optics_on(a)) pass_optics(&cur, &in, shift, doc_w, doc_h, a);
		if (detail_on(a)) {
			next.r = br;
			pass_detail(&next, &cur, shift, a);
			Area t = cur; cur = next; next = t;
		}
		if (blur_on(a)) {
			next.r = rr;
			area_copy(&next, &cur);
			pass_lens_blur(&next, &cur, shift, doc_w, doc_h, a);
			Area t = cur; cur = next; next = t;
		}
		for (int y = rr.y0; y < rr.y1; y++) {
			for (int x = rr.x0; x < rr.x1; x++) {
				const float *c = area_at(&cur, x, y);
				if (c[3] > 0.0f) memcpy(area_at(&out, x, y), c, 3 * sizeof(float)); /* alpha stays the backdrop's */
			}
		}
	}
	if (fabsf(a->look_vig_amount) > 1e-3f || a->look_grain_amount > 1e-3f) {
		Area fx = { rgba, r };
		pass_effects_spatial(&fx, shift, doc_w, doc_h, a);
	}
}

void adj_look_mix(float *rgba, const float *done, size_t n, const Adjust *a, float mix, const float *coverage) {
	float str = fclamp(a->look_intensity * 0.01f, 0.0f, 1.0f) * fclamp(mix, 0.0f, 1.0f);
	for (size_t i = 0; i < n; i++) {
		if (rgba[i * 4 + 3] <= 0.0f) continue;
		float m = coverage ? str * coverage[i] : str;
		for (int c = 0; c < 3; c++) rgba[i * 4 + c] += (done[i * 4 + c] - rgba[i * 4 + c]) * m;
	}
}

void adj_look_grade_full(float *rgba, int n, const Adjust *a) {
	Adjust full = *a;
	if (full.look_intensity < 100.0f) full.look_intensity = 100.0f; /* below 100 % the strength is adj_look_mix's */
	adj_look_buf(rgba, n, &full, 1.0f, NULL);
}

void adj_look_spatial_tile(float *rgba, int rx0, int ry0, int rw, int rh, int doc_w, int doc_h,
	const Adjust *a, float mix, const float *coverage) {
	if (!rgba || rw <= 0 || rh <= 0 || doc_w <= 0 || doc_h <= 0 || !a || !adj_look_has_spatial(a)) return;
	Rect r = rect_xywh(rx0, ry0, rw, rh);
	size_t n = (size_t)rw * rh;
	float *done = xmalloc(n * 4 * sizeof(float)), *work = xmalloc((adj_look_work_floats(a, r, 0, doc_w, doc_h) + 1) * sizeof(float));
	memcpy(done, rgba, n * 4 * sizeof(float));
	adj_look_spatial(done, r, rgba, r, 0, doc_w, doc_h, a, work);
	adj_look_mix(rgba, done, n, a, mix, coverage);
	xfree(work); xfree(done);
}
