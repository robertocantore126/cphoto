/* Fotox non-classic erasers: Feather Eraser (swept Max + Gaussian feather + Breakup)
 * and Blend Eraser (luminance-threshold dissolve + Softness + Grain). */
#define PC_MEM_TAG MEM_STROKE
#include "paint.h"
#include "job.h"
#include "trace/trace.h"
#include <math.h>

#define FEATHER_BAND 16
#define FEATHER_LUT_N 512
#define FEATHER_LUT_MAX 1.5f

static float g_feather_lut[FEATHER_LUT_N + 1];
static volatile long g_feather_lut_ready;

static void feather_lut_ensure(void) {
	if (g_feather_lut_ready == 2) return;
	if (plat_cas(&g_feather_lut_ready, 1, 0) == 0) {
		for (int i = 0; i <= FEATHER_LUT_N; i++) {
			float t = (float)i * (FEATHER_LUT_MAX / (float)FEATHER_LUT_N);
			float x = 2.5f * t;
			float v = expf(-0.5f * x * x);
			g_feather_lut[i] = v < (1.0f / 1024.0f) ? 0.0f : v;
		}
		plat_xchg(&g_feather_lut_ready, 2);
	} else {
		while (g_feather_lut_ready != 2) {}
	}
}

static inline float feather_gauss_lut(float t) {
	if (t <= 0.0f) return 1.0f;
	if (t >= FEATHER_LUT_MAX) return 0.0f;
	float f = t * ((float)FEATHER_LUT_N / FEATHER_LUT_MAX);
	int i = (int)f;
	if (i >= FEATHER_LUT_N) return g_feather_lut[FEATHER_LUT_N];
	return g_feather_lut[i] + (g_feather_lut[i + 1] - g_feather_lut[i]) * (f - (float)i);
}

float paint_fotox_noise(int x, int y, uint32_t seed) {
	uint32_t h = ((uint32_t)x * 0x8da6b343u) ^ ((uint32_t)y * 0xd8163841u) ^ (seed * 0xcb1ab31fu);
	h ^= h >> 16;
	h *= 0x7feb352du;
	h ^= h >> 15;
	h *= 0x846ca68bu;
	h ^= h >> 16;
	return (float)(h >> 8) / (float)(1u << 24);
}

static inline float quintic(float t) { return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f); }

static float value_noise(int x, int y, float cell, uint32_t seed) {
	float fx = ((float)x + 0.5f) / cell;
	float fy = ((float)y + 0.5f) / cell;
	int ix = (int)floorf(fx);
	int iy = (int)floorf(fy);
	float sx = quintic(fx - (float)ix);
	float sy = quintic(fy - (float)iy);
	float a = paint_fotox_noise(ix, iy, seed);
	float b = paint_fotox_noise(ix + 1, iy, seed);
	float c = paint_fotox_noise(ix, iy + 1, seed);
	float d = paint_fotox_noise(ix + 1, iy + 1, seed);
	float ab = a + (b - a) * sx;
	float cd = c + (d - c) * sx;
	return ab + (cd - ab) * sy;
}

static void feather_params(float core_d, float feather_px, float *core_r, float *soft_w, float *eff_r, float *eff_hard) {
	float cd = fmax2(core_d, 0.5f);
	float f = fclamp(feather_px, 0.0f, 2500.0f);
	float eff_d = fmin2(cd + 2.0f * f, 5000.0f);
	*eff_r = fmax2(eff_d * 0.5f, 0.5f);
	*eff_hard = fclamp(cd / fmax2(eff_d, 1e-6f), 0.0f, 1.0f);
	*core_r = (*eff_hard) * (*eff_r);
	*soft_w = (*eff_r) - (*core_r);
}

float paint_feather_tip(float d, float core_r, float soft_w, float eff_r, float eff_hard) {
	if (eff_hard >= 1.0f || soft_w <= 1e-6f)
		return fclamp(eff_r - d + 0.5f, 0.0f, 1.0f);
	float t = (d - core_r) / soft_w;
	if (t <= 0.0f) return 1.0f;
	float x = 2.5f * t;
	float v = expf(-0.5f * x * x);
	return v < (1.0f / 1024.0f) ? 0.0f : v;
}

float paint_feather_reach(float core_d, float feather_px) {
	float core_r, soft_w, eff_r, eff_hard;
	feather_params(core_d, feather_px, &core_r, &soft_w, &eff_r, &eff_hard);
	if (eff_hard >= 1.0f || soft_w <= 1e-6f) return eff_r + 1.0f;
	return core_r + 1.49f * soft_w + 1.0f;
}

float paint_feather_erased(float k, float breakup_pct, float feather_px, int x, int y) {
	float e = fclamp(k, 0.0f, 1.0f);
	float breakup = fclamp(breakup_pct * 0.01f, 0.0f, 1.0f);
	if (breakup > 0.0f && e > 0.0f && e < 1.0f) {
		float cell = fmax2(feather_px * 0.5f, 8.0f);
		float n = 0.65f * value_noise(x, y, cell, 3u) + 0.35f * value_noise(x, y, cell * 0.37f, 4u) - 0.5f;
		e = fclamp(e + breakup * 4.0f * n * e * (1.0f - e) * 2.0f, 0.0f, 1.0f);
	}
	if (e > 0.0f && e < 1.0f)
		e = fclamp(e + (paint_fotox_noise(x, y, 2u) - 0.5f) * (1.0f / 255.0f), 0.0f, 1.0f);
	return e;
}

float paint_blend_erased(float k, float luma, uint8_t tone, float softness_pct, float grain_pct, int x, int y) {
	k = fclamp(k, 0.0f, 1.0f);
	if (k <= 0.0f) return 0.0f;
	float t = (tone == BLEND_TONE_SHADOWS) ? luma : (tone == BLEND_TONE_HIGHLIGHTS) ? (1.0f - luma) : 0.5f;
	float grain = fclamp(grain_pct * 0.01f, 0.0f, 1.0f);
	if (grain > 0.0f)
		t = fclamp(t + grain * (paint_fotox_noise(x, y, 1u) - 0.5f), 0.0f, 1.0f);
	float soft = fclamp(softness_pct * 0.01f, 0.02f, 1.0f);
	float u = fclamp((k * (1.0f + soft) - t) / soft, 0.0f, 1.0f);
	float e = u * u * (3.0f - 2.0f * u);
	if (e > 0.0f && e < 1.0f)
		e = fclamp(e + (paint_fotox_noise(x, y, 2u) - 0.5f) * (1.0f / 255.0f), 0.0f, 1.0f);
	return e;
}

float paint_eraser_eval(const BrushSettings *b, float k, const float *rgb, float mask_v, bool is_mask, int x, int y) {
	if (!b->erase || b->eraser_kind == ERASE_CLASSIC) return fclamp(k, 0.0f, 1.0f);
	if (b->eraser_kind == ERASE_FEATHER) return paint_feather_erased(k, b->breakup, b->feather, x, y);
	if (b->eraser_kind == ERASE_BLEND) {
		float luma = is_mask ? fclamp(mask_v, 0.0f, 1.0f)
		                     : fclamp(0.2126f * rgb[0] + 0.7152f * rgb[1] + 0.0722f * rgb[2], 0.0f, 1.0f);
		return paint_blend_erased(k, luma, b->blend_tone, b->blend_softness, b->blend_grain, x, y);
	}
	return fclamp(k, 0.0f, 1.0f);
}

typedef struct {
	StrokeRenderer *s;
	Rect r;
	float ax, ay, dx, dy, inv_len2;
	float core_a, soft_a, er_a, eh_a, st_a;
	float core_b, soft_b, er_b, eh_b, st_b;
	bool has_seg;
} FeatherSweepJob;

static void feather_sweep_row(const FeatherSweepJob *j, int py) {
	StrokeRenderer *s = j->s;
	float cy = (float)py + 0.5f;
	int ly = py - s->clip.y0, ty = ly / COV_TILE, row_off = (ly % COV_TILE) * COV_TILE;
	int lx = j->r.x0 - s->clip.x0, end = j->r.x1 - s->clip.x0;
	float * const *cov_row = &s->cov[ty * s->ctw];
	while (lx < end) {
		int tx = lx / COV_TILE, tx0 = tx * COV_TILE, x_end = imin(end, tx0 + COV_TILE);
		float *tile = cov_row[tx];
		if (tile) {
			float *row = tile + row_off;
			int cx0 = lx - tx0, cx1 = x_end - tx0;
			for (int cxi = cx0, px = s->clip.x0 + lx; cxi < cx1; cxi++, px++) {
				float cx = (float)px + 0.5f;
				float u = j->has_seg ? fclamp(((cx - j->ax) * j->dx + (cy - j->ay) * j->dy) * j->inv_len2, 0.0f, 1.0f) : 0.0f;
				float st = j->st_a + (j->st_b - j->st_a) * u;
				if (st <= row[cxi]) continue;
				float qx = j->ax + j->dx * u, qy = j->ay + j->dy * u;
				float rx = cx - qx, ry = cy - qy, dist2 = rx * rx + ry * ry;
				float core_r = j->core_a + (j->core_b - j->core_a) * u;
				float soft_w = j->soft_a + (j->soft_b - j->soft_a) * u;
				float max_r = core_r + 1.49f * soft_w + 1.0f;
				if (dist2 > max_r * max_r) continue;
				float v;
				if (dist2 <= core_r * core_r) {
					v = st;
				} else {
					float dist = sqrtf(dist2);
					float er = j->er_a + (j->er_b - j->er_a) * u;
					float eh = j->eh_a + (j->eh_b - j->eh_a) * u;
					if (eh >= 1.0f || soft_w <= 1e-6f) v = st * fclamp(er - dist + 0.5f, 0.0f, 1.0f);
					else v = st * feather_gauss_lut((dist - core_r) / soft_w);
				}
				if (v > row[cxi]) row[cxi] = v;
			}
		}
		lx = x_end;
	}
}

static void feather_rows_worker(void *ctx, int band) {
	const FeatherSweepJob *j = ctx;
	int y0 = j->r.y0 + band * FEATHER_BAND;
	int y1 = imin(y0 + FEATHER_BAND, j->r.y1);
	for (int py = y0; py < y1; py++) feather_sweep_row(j, py);
}

Rect paint_feather_sweep_segment(StrokeRenderer *s, StrokePoint a, StrokePoint b) {
	float pa = fclamp(a.pressure, 0.0f, 1.0f), pb = fclamp(b.pressure, 0.0f, 1.0f);
	float da = s->b.pressure_size ? fmax2(s->b.size * pa, 0.5f) : fmax2(s->b.size, 0.5f);
	float db = s->b.pressure_size ? fmax2(s->b.size * pb, 0.5f) : fmax2(s->b.size, 0.5f);
	float fl = fclamp(s->b.flow, 0.0f, 1.0f);
	float st_a = fl * (s->b.pressure_opacity ? pa : 1.0f);
	float st_b = fl * (s->b.pressure_opacity ? pb : 1.0f);
	if (st_a <= 0.0f && st_b <= 0.0f) return rect_make(0, 0, 0, 0);

	FeatherSweepJob job = {
		.s = s,
		.ax = (float)a.x, .ay = (float)a.y,
		.dx = (float)(b.x - a.x), .dy = (float)(b.y - a.y),
		.st_a = st_a, .st_b = st_b,
	};
	feather_params(da, s->b.feather, &job.core_a, &job.soft_a, &job.er_a, &job.eh_a);
	feather_params(db, s->b.feather, &job.core_b, &job.soft_b, &job.er_b, &job.eh_b);
	float reach_a = paint_feather_reach(da, s->b.feather);
	float reach_b = paint_feather_reach(db, s->b.feather);
	float len2 = job.dx * job.dx + job.dy * job.dy;
	job.has_seg = len2 > 1e-9f;
	job.inv_len2 = job.has_seg ? 1.0f / len2 : 0.0f;

	job.r = rect_make(
		(int)floor(fmin(a.x - reach_a, b.x - reach_b)),
		(int)floor(fmin(a.y - reach_a, b.y - reach_b)),
		(int)ceil(fmax(a.x + reach_a, b.x + reach_b)) + 1,
		(int)ceil(fmax(a.y + reach_a, b.y + reach_b)) + 1);
	job.r = rect_isect(job.r, s->clip);
	if (rect_is_empty(job.r)) return job.r;

	int ctx0 = (job.r.x0 - s->clip.x0) / COV_TILE, cty0 = (job.r.y0 - s->clip.y0) / COV_TILE;
	int ctx1 = (job.r.x1 - 1 - s->clip.x0) / COV_TILE, cty1 = (job.r.y1 - 1 - s->clip.y0) / COV_TILE;
	float lim = fmax2(reach_a, reach_b) + (float)COV_TILE * 0.72f + 2.0f;
	float lim2 = lim * lim;
	for (int ty = cty0; ty <= cty1; ty++) for (int tx = ctx0; tx <= ctx1; tx++) {
		float tcx = (float)(s->clip.x0 + tx * COV_TILE) + (float)COV_TILE * 0.5f;
		float tcy = (float)(s->clip.y0 + ty * COV_TILE) + (float)COV_TILE * 0.5f;
		float u = job.has_seg ? fclamp(((tcx - job.ax) * job.dx + (tcy - job.ay) * job.dy) * job.inv_len2, 0.0f, 1.0f) : 0.0f;
		float qx = job.ax + job.dx * u, qy = job.ay + job.dy * u;
		if ((tcx - qx) * (tcx - qx) + (tcy - qy) * (tcy - qy) <= lim2)
			paint_cov_tile(s, tx, ty, true);
	}

	feather_lut_ensure();
	int nb = (rect_h(job.r) + FEATHER_BAND - 1) / FEATHER_BAND;
	if (rect_h(job.r) >= 48) par_for(nb, feather_rows_worker, &job);
	else for (int i = 0; i < nb; i++) feather_rows_worker(&job, i);
	s->ndabs++;
	PC_COUNT(C_DABS, 1);
	return job.r;
}

int paint_symmetry_points(const SymmetryConfig *sym, double x, double y, float rot,
                          double *out_x, double *out_y, float *out_rot, int cap) {
	if (cap <= 0) return 0;
	out_x[0] = x; out_y[0] = y; out_rot[0] = rot;
	if (!sym || sym->mode == SYM_NONE) return 1;
	int n = 1;
	double dx = x - sym->cx, dy = y - sym->cy;
	if (sym->mode == SYM_MIRROR_X) {
		if (n < cap) { out_x[n] = sym->cx - dx; out_y[n] = y; out_rot[n] = -rot; n++; }
	} else if (sym->mode == SYM_MIRROR_Y) {
		if (n < cap) { out_x[n] = x; out_y[n] = sym->cy - dy; out_rot[n] = 180.0f - rot; n++; }
	} else if (sym->mode == SYM_MIRROR_XY) {
		if (n < cap) { out_x[n] = sym->cx - dx; out_y[n] = y; out_rot[n] = -rot; n++; }
		if (n < cap) { out_x[n] = x; out_y[n] = sym->cy - dy; out_rot[n] = 180.0f - rot; n++; }
		if (n < cap) { out_x[n] = sym->cx - dx; out_y[n] = sym->cy - dy; out_rot[n] = rot + 180.0f; n++; }
	} else if (sym->mode == SYM_MANDALA) {
		int k = iclamp(sym->mandala_n, 2, 16);
		double step = 6.28318530717958647692 / (double)k;
		for (int i = 1; i < k && n < cap; i++) {
			double a = step * (double)i, c = cos(a), s_ = sin(a);
			out_x[n] = sym->cx + dx * c - dy * s_;
			out_y[n] = sym->cy + dx * s_ + dy * c;
			out_rot[n] = rot + (float)(a * 57.29577951308232);
			n++;
		}
		if (sym->mandala_reflect) {
			for (int i = 0; i < k && n < cap; i++) {
				double a = step * (double)i, c = cos(a), s_ = sin(a);
				double rx = -dx, ry = dy;
				out_x[n] = sym->cx + rx * c - ry * s_;
				out_y[n] = sym->cy + rx * s_ + ry * c;
				out_rot[n] = -rot + (float)(a * 57.29577951308232);
				n++;
			}
		}
	}
	return n;
}

void stroke_set_symmetry(StrokeRenderer *s, SymmetryConfig sym) {
	if (s) s->sym = sym;
}
