/* Liquify displacement field and bicubic warp resampling (FX8, CPHOTO_FILTERS_EX).
 * Port of photocraft-algo's liquify.rs: regular inverse-displacement node grid + Catmull-Rom
 * full-res resample + fast bilinear proxy renderer for the interactive dialog. */
#define PC_MEM_TAG MEM_SCRATCH
#include "filters.h"
#include <math.h>
#include <string.h>

static double lf_clampd(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }
static float lf_clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
static int lf_clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static double lf_auto_cell(int w, int h) {
	double side = (double)(w > h ? w : h);
	double c = ceil(side / 256.0);
	return c < 4.0 ? 4.0 : c > 32.0 ? 32.0 : c;
}

bool liq_field_init(LiqField *lf, int bx0, int by0, int bw, int bh) {
	memset(lf, 0, sizeof *lf);
	if (bw <= 0 || bh <= 0) return false;
	lf->bx0 = bx0; lf->by0 = by0; lf->bw = bw; lf->bh = bh;
	lf->cell = lf_auto_cell(bw, bh);
	lf->gw = (int)ceil((double)bw / lf->cell) + 1;
	lf->gh = (int)ceil((double)bh / lf->cell) + 1;
	if (lf->gw < 2) lf->gw = 2;
	if (lf->gh < 2) lf->gh = 2;
	size_t n = (size_t)lf->gw * (size_t)lf->gh;
	lf->d = xmalloc(n * 2 * sizeof(float));
	lf->freeze = xmalloc(n * sizeof(float));
	memset(lf->d, 0, n * 2 * sizeof(float));
	memset(lf->freeze, 0, n * sizeof(float));
	return true;
}

void liq_field_free(LiqField *lf) {
	if (!lf) return;
	xfree(lf->d); lf->d = NULL;
	xfree(lf->freeze); lf->freeze = NULL;
	lf->gw = lf->gh = 0;
}

static void lf_bilin_d(const float *grid, int gw, int gh, double gx, double gy, double out[2]) {
	double x = lf_clampd(gx, 0.0, (double)(gw - 1)), y = lf_clampd(gy, 0.0, (double)(gh - 1));
	int x0 = (int)floor(x), y0 = (int)floor(y);
	int x1 = x0 + 1 < gw ? x0 + 1 : x0, y1 = y0 + 1 < gh ? y0 + 1 : y0;
	double tx = x - (double)x0, ty = y - (double)y0;
	const float *p00 = grid + ((size_t)y0 * (size_t)gw + (size_t)x0) * 2;
	const float *p10 = grid + ((size_t)y0 * (size_t)gw + (size_t)x1) * 2;
	const float *p01 = grid + ((size_t)y1 * (size_t)gw + (size_t)x0) * 2;
	const float *p11 = grid + ((size_t)y1 * (size_t)gw + (size_t)x1) * 2;
	for (int c = 0; c < 2; c++) {
		double top = p00[c] + (p10[c] - p00[c]) * tx;
		double bot = p01[c] + (p11[c] - p01[c]) * tx;
		out[c] = top + (bot - top) * ty;
	}
}

static double lf_falloff(double t2, double density) {
	if (t2 >= 1.0) return 0.0;
	double soft = 1.0 - t2, d = lf_clampd(density, 0.0, 1.0);
	if (d >= 0.999) return soft;
	double r = 1.0 - d * 0.85, core = r * r;
	if (t2 <= core) return 1.0;
	double u = (t2 - core) / fmax(1.0 - core, 1e-6);
	return 1.0 - u * u * (3.0 - 2.0 * u);
}

void liq_field_dab(LiqField *lf, LiqTool tool, double cx, double cy, double dx, double dy,
                   float size, float density, float pressure, float rate) {
	if (!lf || !lf->d || lf->gw <= 0 || lf->gh <= 0) return;
	double r = fmax(size * 0.5, 0.5);
	double strength = lf_clampd(pressure / 100.0, 0.0, 1.0);
	double rt = lf_clampd(rate / 100.0, 0.0, 1.0), dn = lf_clampd(density / 100.0, 0.0, 1.0);
	if (strength <= 0.0) return;
	double inv_c = 1.0 / lf->cell;
	int i0 = lf_clampi((int)floor((cx - r - lf->bx0) * inv_c), 0, lf->gw - 1);
	int j0 = lf_clampi((int)floor((cy - r - lf->by0) * inv_c), 0, lf->gh - 1);
	int i1 = lf_clampi((int)ceil((cx + r - lf->bx0) * inv_c), 0, lf->gw - 1);
	int j1 = lf_clampi((int)ceil((cy + r - lf->by0) * inv_c), 0, lf->gh - 1);
	int pad = (int)ceil((fabs(dx) + fabs(dy) + r * 0.2) * inv_c) + 2;
	int si0 = imax(0, i0 - pad), sj0 = imax(0, j0 - pad);
	int si1 = imin(lf->gw - 1, i1 + pad), sj1 = imin(lf->gh - 1, j1 + pad);
	int sw = si1 - si0 + 1, sh = sj1 - sj0 + 1;
	float *snap = xmalloc((size_t)sw * (size_t)sh * 2 * sizeof(float));
	for (int j = sj0; j <= sj1; j++)
		memcpy(snap + (size_t)(j - sj0) * (size_t)sw * 2, lf->d + ((size_t)j * (size_t)lf->gw + (size_t)si0) * 2, (size_t)sw * 2 * sizeof(float));
	for (int j = j0; j <= j1; j++) {
		double py = (double)lf->by0 + (double)j * lf->cell;
		for (int i = i0; i <= i1; i++) {
			double px = (double)lf->bx0 + (double)i * lf->cell;
			double ux = px - cx, uy = py - cy, t2 = (ux * ux + uy * uy) / (r * r);
			if (t2 >= 1.0) continue;
			double k_raw = strength * lf_falloff(t2, dn);
			size_t idx = (size_t)j * (size_t)lf->gw + (size_t)i;
			if (tool == LIQ_FREEZE || tool == LIQ_THAW) {
				lf->freeze[idx] = (float)(tool == LIQ_FREEZE ? fmin(1.0, lf->freeze[idx] + k_raw) : fmax(0.0, lf->freeze[idx] - k_raw));
				continue;
			}
			double k = k_raw * (1.0 - (double)lf->freeze[idx]);
			if (k <= 0.0) continue;
			float *cur = lf->d + idx * 2;
			if (tool == LIQ_RECONSTRUCT) {
				float a = (float)(1.0 - k * (0.1 + 0.4 * rt));
				cur[0] *= a; cur[1] *= a;
			} else if (tool == LIQ_SMOOTH) {
				static const int ox[8] = { -1, 1, 0, 0, -1, 1, -1, 1 }, oy[8] = { 0, 0, -1, 1, -1, -1, 1, 1 };
				double mx = 0.0, my = 0.0;
				for (int t = 0; t < 8; t++) {
					int sx = lf_clampi(i - si0 + ox[t], 0, sw - 1), sy = lf_clampi(j - sj0 + oy[t], 0, sh - 1);
					const float *sv = snap + ((size_t)sy * (size_t)sw + (size_t)sx) * 2;
					mx += sv[0] / 8.0; my += sv[1] / 8.0;
				}
				float a = (float)(k * (0.1 + 0.4 * rt));
				cur[0] += (float)((mx - cur[0]) * a); cur[1] += (float)((my - cur[1]) * a);
			} else {
				double qx = px, qy = py;
				if (tool == LIQ_FORWARD_WARP) { qx = px - k * dx; qy = py - k * dy; }
				else if (tool == LIQ_PUSH_LEFT) { qx = px - k * dy; qy = py + k * dx; }
				else if (tool == LIQ_TWIRL_CW || tool == LIQ_TWIRL_CCW) {
					double th = k * (0.04 + 0.14 * rt) * (tool == LIQ_TWIRL_CW ? 1.0 : -1.0);
					double sn = sin(-th), cs = cos(-th);
					qx = cx + ux * cs - uy * sn; qy = cy + ux * sn + uy * cs;
				} else if (tool == LIQ_PUCKER) {
					double a = 1.0 + k * (0.03 + 0.08 * rt);
					qx = cx + ux * a; qy = cy + uy * a;
				} else if (tool == LIQ_BLOAT) {
					double a = 1.0 - k * (0.03 + 0.08 * rt);
					qx = cx + ux * a; qy = cy + uy * a;
				}
				double dxy[2];
				lf_bilin_d(snap, sw, sh, (qx - lf->bx0) * inv_c - (double)si0, (qy - lf->by0) * inv_c - (double)sj0, dxy);
				cur[0] = (float)(qx + dxy[0] - px);
				cur[1] = (float)(qy + dxy[1] - py);
			}
		}
	}
	xfree(snap);
}

void liq_field_stroke_seg(LiqField *lf, LiqTool tool, double x0, double y0, double x1, double y1,
                          float size, float density, float pressure, float rate, double *carry) {
	double r = fmax(size * 0.5, 0.5), spacing = fmax(1.5, r * 0.25);
	double dx = x1 - x0, dy = y1 - y0, len = hypot(dx, dy);
	bool stationary = tool != LIQ_FORWARD_WARP && tool != LIQ_PUSH_LEFT;
	if (len < 1e-6) {
		if (stationary) liq_field_dab(lf, tool, x1, y1, 0.0, 0.0, size, density, pressure, rate);
		return;
	}
	double dist = spacing - *carry;
	if (dist < 0.0) dist = 0.0;
	double px0 = x0, py0 = y0;
	while (dist <= len + 1e-6) {
		double t = lf_clampd(dist / len, 0.0, 1.0);
		double cx = x0 + dx * t, cy = y0 + dy * t;
		double ddx = cx - px0, ddy = cy - py0;
		liq_field_dab(lf, tool, stationary ? cx : px0, stationary ? cy : py0, ddx, ddy, size, density, pressure, rate);
		px0 = cx; py0 = cy;
		dist += spacing;
	}
	double last_d = dist - spacing;
	*carry = lf_clampd(len - last_d, 0.0, spacing);
}

void liq_field_reconstruct_all(LiqField *lf, float amount01) {
	if (!lf || !lf->d) return;
	float k = lf_clampf(amount01, 0.0f, 1.0f);
	size_t n = (size_t)lf->gw * (size_t)lf->gh;
	for (size_t i = 0; i < n; i++) {
		float m = 1.0f - k * (1.0f - lf->freeze[i]);
		lf->d[i * 2] *= m; lf->d[i * 2 + 1] *= m;
	}
}

void liq_field_freeze_op(LiqField *lf, int op) {
	if (!lf || !lf->freeze) return;
	size_t n = (size_t)lf->gw * (size_t)lf->gh;
	for (size_t i = 0; i < n; i++)
		lf->freeze[i] = op == 0 ? 0.0f : op == 1 ? 1.0f : 1.0f - lf->freeze[i];
}

static void lf_sample_bilin_rgba(const float *in, int w, int h, float fx, float fy, float out[4]) {
	float sx = fx - 0.5f, sy = fy - 0.5f;
	int x0 = (int)floorf(sx), y0 = (int)floorf(sy);
	float tx = sx - (float)x0, ty = sy - (float)y0;
	float w00 = (1.0f - tx) * (1.0f - ty), w10 = tx * (1.0f - ty), w01 = (1.0f - tx) * ty, w11 = tx * ty;
	int xs[2] = { lf_clampi(x0, 0, w - 1), lf_clampi(x0 + 1, 0, w - 1) };
	int ys[2] = { lf_clampi(y0, 0, h - 1), lf_clampi(y0 + 1, 0, h - 1) };
	const float *p00 = in + ((size_t)ys[0] * (size_t)w + (size_t)xs[0]) * 4;
	const float *p10 = in + ((size_t)ys[0] * (size_t)w + (size_t)xs[1]) * 4;
	const float *p01 = in + ((size_t)ys[1] * (size_t)w + (size_t)xs[0]) * 4;
	const float *p11 = in + ((size_t)ys[1] * (size_t)w + (size_t)xs[1]) * 4;
	float a00 = p00[3] * w00, a10 = p10[3] * w10, a01 = p01[3] * w01, a11 = p11[3] * w11;
	float a = a00 + a10 + a01 + a11;
	if (a > 1e-6f) {
		for (int c = 0; c < 3; c++) out[c] = (p00[c] * a00 + p10[c] * a10 + p01[c] * a01 + p11[c] * a11) / a;
	} else out[0] = out[1] = out[2] = 0.0f;
	out[3] = a;
}

typedef struct {
	const LiqField *lf;
	const float *src;
	float *dst;
	int sw, sh, dw, dh;
	bool show_mesh, show_mask;
	double inv_c;
} LiqProxyJob;

static void liq_proxy_rows(void *ctx, int y0, int y1) {
	LiqProxyJob *j = ctx;
	const LiqField *lf = j->lf;
	for (int y = y0; y < y1; y++) {
		double dy = lf->by0 + ((double)y + 0.5) * (double)lf->bh / (double)j->dh;
		for (int x = 0; x < j->dw; x++) {
			double dx = lf->bx0 + ((double)x + 0.5) * (double)lf->bw / (double)j->dw;
			double gx = (dx - lf->bx0) * j->inv_c, gy = (dy - lf->by0) * j->inv_c;
			double dxy[2] = { 0, 0 };
			if (lf->d) lf_bilin_d(lf->d, lf->gw, lf->gh, gx, gy, dxy);
			double sx = (dx + dxy[0] - lf->bx0) * (double)j->sw / (double)lf->bw;
			double sy = (dy + dxy[1] - lf->by0) * (double)j->sh / (double)lf->bh;
			float *o = j->dst + ((size_t)y * (size_t)j->dw + (size_t)x) * 4;
			lf_sample_bilin_rgba(j->src, j->sw, j->sh, (float)sx, (float)sy, o);
			if (j->show_mask && lf->freeze) {
				int ix = lf_clampi((int)lround(gx), 0, lf->gw - 1), iy = lf_clampi((int)lround(gy), 0, lf->gh - 1);
				float fr = lf->freeze[(size_t)iy * (size_t)lf->gw + (size_t)ix];
				if (fr > 0.02f) {
					float m = 0.45f * fr;
					o[0] = o[0] * (1.0f - m) + 0.9f * m;
					o[1] = o[1] * (1.0f - m) + 0.1f * m;
					o[2] = o[2] * (1.0f - m) + 0.1f * m;
				}
			}
			if (j->show_mesh && (((int)lround(dx) % 24 == 0) || ((int)lround(dy) % 24 == 0))) {
				o[0] = o[0] * 0.7f + 0.3f * 0.4f;
				o[1] = o[1] * 0.7f + 0.3f * 0.65f;
				o[2] = o[2] * 0.7f + 0.3f * 1.0f;
			}
		}
	}
}

void liq_field_render_proxy(const LiqField *lf, const float *src, int sw, int sh,
                            float *dst, int dw, int dh, bool show_mesh, bool show_mask) {
	if (!lf || !src || !dst || sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0 || lf->bw <= 0 || lf->bh <= 0) return;
	LiqProxyJob job = { lf, src, dst, sw, sh, dw, dh, show_mesh, show_mask, 1.0 / fmax(lf->cell, 1e-4) };
	filter_par_rows(dh, liq_proxy_rows, &job);
}

typedef struct { const LiqField *lf; const FilterPass *f; double inv_c; } LiqApplyJob;

static void liq_apply_rows(void *ctx, int y0, int y1) {
	LiqApplyJob *j = ctx;
	const LiqField *lf = j->lf;
	const FilterPass *f = j->f;
	for (int y = y0; y < y1; y++) {
		double dy = (double)(f->y0 + y) + 0.5;
		for (int x = 0; x < f->w; x++) {
			double dx = (double)(f->x0 + x) + 0.5;
			double dxy[2];
			lf_bilin_d(lf->d, lf->gw, lf->gh, (dx - lf->bx0) * j->inv_c, (dy - lf->by0) * j->inv_c, dxy);
			float *o = f->out + ((size_t)y * (size_t)f->w + (size_t)x) * 4;
			if (fabs(dxy[0]) < 1e-5 && fabs(dxy[1]) < 1e-5) {
				memcpy(o, f->in + ((size_t)y * (size_t)f->w + (size_t)x) * 4, 16);
			} else {
				lf_sample_bilin_rgba(f->in, f->w, f->h, (float)((dx + dxy[0]) - (double)f->x0), (float)((dy + dxy[1]) - (double)f->y0), o);
			}
		}
	}
}

void filter_liquify_apply(const LiqField *lf, const FilterPass *f) {
	if (!lf || !lf->d || !f || !f->in || !f->out) return;
	LiqApplyJob job = { lf, f, 1.0 / fmax(lf->cell, 1e-4) };
	filter_par_rows(f->h, liq_apply_rows, &job);
}
