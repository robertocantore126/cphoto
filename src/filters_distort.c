/* Extended filters Part 2: Pixelate, Distort, Render, Stylize, Other (FX8, CPHOTO_FILTERS_EX).
 * Port of photocraft-algo's pixelate.rs, distort.rs, distort2.rs, render.rs, stylize.rs, other.rs. */
#define PC_MEM_TAG MEM_SCRATCH
#include "filters.h"
#include "plat.h"
#include <math.h>
#include <string.h>

#ifndef FEX_PI
#define FEX_PI 3.14159265358979323846f
#define FEX_TAU (2.0f * FEX_PI)
#endif

static float fd_clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
static int fd_clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static int fd_euclid(int a, int b) { int r = a % b; return r < 0 ? r + b : r; }
static float fd_euclidf(float a, float b) { float r = fmodf(a, b); return r < 0.0f ? r + b : r; }
static float fd_smoothstep(float e0, float e1, float x) {
	float t = fd_clampf((x - e0) / fmaxf(e1 - e0, 1e-6f), 0.0f, 1.0f);
	return t * t * (3.0f - 2.0f * t);
}

static float fd_hash01(int x, int y, unsigned c, unsigned seed) {
	unsigned h = (unsigned)x * 0x8da6b343u ^ (unsigned)y * 0xd8163841u ^ c * 0xcb1ab31fu ^ seed * 0x9e3779b9u;
	h ^= h >> 16; h *= 0x7feb352du; h ^= h >> 15; h *= 0x846ca68bu; h ^= h >> 16;
	return (float)(h >> 8) / (float)(1u << 24);
}

static void fd_get_in(const float *buf, int stride, int w, int h, int x, int y, int edge, float out[4]) {
	if (edge == 0) { x = fd_euclid(x, w); y = fd_euclid(y, h); }
	else if (edge == 1) { x = fd_clampi(x, 0, w - 1); y = fd_clampi(y, 0, h - 1); }
	else if (x < 0 || y < 0 || x >= w || y >= h) { memset(out, 0, 16); return; }
	memcpy(out, buf + ((ptrdiff_t)y * stride + x) * 4, 16);
}
static void fd_get(const float *buf, int w, int h, int x, int y, int edge, float out[4]) { fd_get_in(buf, w, w, h, x, y, edge, out); }

static void fd_sample_bilin(const float *buf, int stride, int w, int h, float fx, float fy, int edge, float out[4]) {
	float sx = fx - 0.5f, sy = fy - 0.5f;
	int x0 = (int)floorf(sx), y0 = (int)floorf(sy);
	float tx = sx - (float)x0, ty = sy - (float)y0;
	float w00 = (1.0f - tx) * (1.0f - ty), w10 = tx * (1.0f - ty), w01 = (1.0f - tx) * ty, w11 = tx * ty;
	float c00[4], c10[4], c01[4], c11[4];
	fd_get_in(buf, stride, w, h, x0, y0, edge, c00);
	fd_get_in(buf, stride, w, h, x0 + 1, y0, edge, c10);
	fd_get_in(buf, stride, w, h, x0, y0 + 1, edge, c01);
	fd_get_in(buf, stride, w, h, x0 + 1, y0 + 1, edge, c11);
	float a00 = c00[3] * w00, a10 = c10[3] * w10, a01 = c01[3] * w01, a11 = c11[3] * w11;
	float a = a00 + a10 + a01 + a11;
	if (a > 1e-6f) {
		for (int c = 0; c < 3; c++) out[c] = (c00[c] * a00 + c10[c] * a10 + c01[c] * a01 + c11[c] * a11) / a;
	} else out[0] = out[1] = out[2] = 0.0f;
	out[3] = a;
}

/* ---------------- Pixelate ---------------- */

static void pix_mosaic(const FilterExParams *p, const FilterPass *f, int bx0, int by0, int ry0, int ry1) {
	int cs = fd_clampi((int)lroundf(p->cell), 2, 200);
	for (int y = ry0; y < ry1;) {
		int y_doc = f->y0 + y, cy = (y_doc - by0) - fd_euclid(y_doc - by0, cs) + by0;
		int by = fd_clampi(cy - f->y0, 0, f->h - 1);
		int ey = fd_clampi(cy + cs - f->y0, y + 1, f->h);
		int wy1 = imin(ey, ry1);
		for (int x = 0; x < f->w;) {
			int x_doc = f->x0 + x, cx = (x_doc - bx0) - fd_euclid(x_doc - bx0, cs) + bx0;
			int bx = fd_clampi(cx - f->x0, 0, f->w - 1);
			int ex = fd_clampi(cx + cs - f->x0, x + 1, f->w);
			float acc[4] = { 0, 0, 0, 0 }; int cnt = 0;
			for (int yy = by; yy < ey; yy++) {
				for (int xx = bx; xx < ex; xx++) {
					const float *s = f->in + ((size_t)yy * (size_t)f->w + (size_t)xx) * 4;
					acc[0] += s[0] * s[3]; acc[1] += s[1] * s[3]; acc[2] += s[2] * s[3]; acc[3] += s[3]; cnt++;
				}
			}
			float col[4] = { 0, 0, 0, 0 };
			if (cnt > 0) {
				col[3] = acc[3] / (float)cnt;
				if (acc[3] > 1e-6f) { col[0] = acc[0] / acc[3]; col[1] = acc[1] / acc[3]; col[2] = acc[2] / acc[3]; }
			}
			for (int yy = y; yy < wy1; yy++)
				for (int xx = x; xx < ex; xx++)
					memcpy(f->out + ((size_t)yy * (size_t)f->w + (size_t)xx) * 4, col, 16);
			x = ex;
		}
		y = wy1;
	}
}

static void cell_pt(int gx, int gy, float cell, unsigned seed, float ox, float oy, float *px, float *py) {
	*px = ox + ((float)gx + 0.1f + 0.8f * fd_hash01(gx, gy, 1, seed)) * cell;
	*py = oy + ((float)gy + 0.1f + 0.8f * fd_hash01(gx, gy, 2, seed)) * cell;
}

static void pix_crystallize_or_pointillize(const FilterExParams *p, const FilterPass *f, int bx0, int by0, bool point, int y0, int y1) {
	float cell = fmaxf(p->cell, 2.0f), ox = (float)bx0, oy = (float)by0;
	for (int y = y0; y < y1; y++) {
		float fy = (float)(f->y0 + y) + 0.5f;
		int cy = (int)floorf((fy - oy) / cell);
		for (int x = 0; x < f->w; x++) {
			float fx = (float)(f->x0 + x) + 0.5f;
			int cx = (int)floorf((fx - ox) / cell);
			float best_val = point ? -0.5f : 1e30f, bx = fx, by = fy;
			int bgx = cx, bgy = cy; bool hit = false;
			for (int dy = -1; dy <= 1; dy++) {
				for (int dx = -1; dx <= 1; dx++) {
					float px, py; cell_pt(cx + dx, cy + dy, cell, p->base.seed, ox, oy, &px, &py);
					float d = sqrtf((px - fx) * (px - fx) + (py - fy) * (py - fy));
					if (!point && d < best_val) { best_val = d; bx = px; by = py; hit = true; }
					else if (point) {
						float rad = cell * (0.45f + 0.35f * fd_hash01(cx + dx, cy + dy, 13, p->base.seed));
						float depth = rad - d;
						if (depth > best_val) { best_val = depth; bx = px; by = py; bgx = cx + dx; bgy = cy + dy; hit = true; }
					}
				}
			}
			float *d = f->out + ((size_t)y * (size_t)f->w + (size_t)x) * 4;
			const float *orig = f->in + ((size_t)y * (size_t)f->w + (size_t)x) * 4;
			if (!point) {
				int sx = fd_clampi((int)floorf(bx) - f->x0, 0, f->w - 1);
				int sy = fd_clampi((int)floorf(by) - f->y0, 0, f->h - 1);
				memcpy(d, f->in + ((size_t)sy * (size_t)f->w + (size_t)sx) * 4, 16);
			} else {
				float c[4] = { p->bg[0], p->bg[1], p->bg[2], orig[3] };
				if (hit) {
					int sx = fd_clampi((int)floorf(bx) - f->x0, 0, f->w - 1);
					int sy = fd_clampi((int)floorf(by) - f->y0, 0, f->h - 1);
					const float *dot = f->in + ((size_t)sy * (size_t)f->w + (size_t)sx) * 4;
					float j = (fd_hash01(bgx, bgy, 17, p->base.seed) - 0.5f) * 0.08f;
					float k = fd_clampf(best_val + 0.5f, 0.0f, 1.0f);
					for (int kch = 0; kch < 3; kch++) c[kch] += (fd_clampf(dot[kch] + j, 0.0f, 1.0f) - c[kch]) * k;
					c[3] = orig[3] + (dot[3] - orig[3]) * k;
				}
				memcpy(d, c, 16);
			}
		}
	}
}

static void pix_color_halftone(const FilterExParams *p, const FilterPass *f, int bx0, int by0, int y0, int y1) {
	float rmax = fmaxf(p->cell, 2.0f), cell = rmax * 1.41421356f;
	const float deg[3] = { p->angle, p->angle + 30.0f, p->angle + 60.0f };
	float sn[3], cs[3];
	for (int c = 0; c < 3; c++) { sn[c] = sinf(deg[c] * FEX_PI / 180.0f); cs[c] = cosf(deg[c] * FEX_PI / 180.0f); }
	for (int y = y0; y < y1; y++) {
		float fy = (float)(f->y0 + y) + 0.5f - (float)by0;
		for (int x = 0; x < f->w; x++) {
			float fx = (float)(f->x0 + x) + 0.5f - (float)bx0;
			const float *orig = f->in + ((size_t)y * (size_t)f->w + (size_t)x) * 4;
			float *dst = f->out + ((size_t)y * (size_t)f->w + (size_t)x) * 4;
			for (int c = 0; c < 3; c++) {
				float u = fx * cs[c] + fy * sn[c], v = -fx * sn[c] + fy * cs[c];
				float cu = floorf(u / cell), cv = floorf(v / cell), cov = 0.0f;
				for (int dj = -1; dj <= 1; dj++) {
					for (int di = -1; di <= 1; di++) {
						float mu = (cu + (float)di + 0.5f) * cell, mv = (cv + (float)dj + 0.5f) * cell;
						float dist = hypotf(u - mu, v - mv);
						if (dist >= rmax + 0.5f) continue;
						float sx = mu * cs[c] - mv * sn[c] + (float)bx0, sy = mu * sn[c] + mv * cs[c] + (float)by0;
						int ix = fd_clampi((int)floorf(sx) - f->x0, 0, f->w - 1);
						int iy = fd_clampi((int)floorf(sy) - f->y0, 0, f->h - 1);
						float ink = 1.0f - fd_clampf(f->in[((size_t)iy * (size_t)f->w + (size_t)ix) * 4 + c], 0.0f, 1.0f);
						float dot_r = ink <= 0.785398f ? cell * sqrtf(ink / FEX_PI)
							: cell * (0.5f + (ink - 0.785398f) / (1.0f - 0.785398f) * (0.70710678f - 0.5f));
						float k = fd_clampf(dot_r - dist + 0.5f, 0.0f, 1.0f);
						if (k > cov) cov = k;
					}
				}
				dst[c] = 1.0f - cov;
			}
			dst[3] = orig[3];
		}
	}
}

static void pix_mezzotint(const FilterExParams *p, const FilterPass *f, int y0, int y1) {
	int kind = fd_clampi(p->mezzo, 0, 9);
	for (int y = y0; y < y1; y++) {
		int dy = f->y0 + y;
		for (int x = 0; x < f->w; x++) {
			int dx = f->x0 + x;
			const float *s = f->in + ((size_t)y * (size_t)f->w + (size_t)x) * 4;
			float *d = f->out + ((size_t)y * (size_t)f->w + (size_t)x) * 4;
			for (int c = 0; c < 3; c++) {
				float th = 0.5f;
				if (kind == 0) th = fd_hash01(dx, dy, (unsigned)c, p->base.seed);
				else if (kind == 1) th = fd_hash01(dx / 2, dy / 2, (unsigned)c, p->base.seed);
				else if (kind == 2) th = 0.5f * fd_hash01(dx, dy, (unsigned)c, p->base.seed) + 0.5f * fd_hash01(dx / 3, dy / 3, (unsigned)c + 7, p->base.seed);
				else if (kind == 3) th = fd_hash01(dx / 3, dy / 3, (unsigned)c, p->base.seed);
				else if (kind <= 6) {
					int len = kind == 4 ? 6 : kind == 5 ? 14 : 32;
					int ph = (int)(fd_hash01(0, dy, (unsigned)c + 40, p->base.seed) * (float)len);
					th = fd_hash01((dx + ph) / len, dy, (unsigned)c, p->base.seed);
				} else {
					int len = kind == 7 ? 5 : kind == 8 ? 10 : 20, diag = dx - dy;
					int ph = (int)(fd_hash01(diag, 0, (unsigned)c + 50, p->base.seed) * (float)len);
					th = fd_hash01((dx + dy + ph) / len, diag, (unsigned)c + 60, p->base.seed);
				}
				d[c] = s[c] > th ? 1.0f : 0.0f;
			}
			d[3] = s[3];
		}
	}
}

static void pix_facet_or_fragment(const FilterPass *f, bool frag, int y0, int y1) {
	static const int qx[4] = { -2, 0, -2, 0 }, qy[4] = { -2, -2, 0, 0 };
	static const int fx[4] = { -4, 4, 0, 0 }, fy[4] = { 0, 0, -4, 4 };
	for (int y = y0; y < y1; y++) {
		for (int x = 0; x < f->w; x++) {
			float *d = f->out + ((size_t)y * (size_t)f->w + (size_t)x) * 4;
			if (frag) {
				float acc[4] = { 0, 0, 0, 0 };
				for (int k = 0; k < 4; k++) {
					const float *s = f->in + ((size_t)fd_clampi(y + fy[k], 0, f->h - 1) * (size_t)f->w + (size_t)fd_clampi(x + fx[k], 0, f->w - 1)) * 4;
					acc[0] += s[0] * s[3] * 0.25f; acc[1] += s[1] * s[3] * 0.25f; acc[2] += s[2] * s[3] * 0.25f; acc[3] += s[3] * 0.25f;
				}
				if (acc[3] > 1e-6f) { d[0] = acc[0] / acc[3]; d[1] = acc[1] / acc[3]; d[2] = acc[2] / acc[3]; }
				else d[0] = d[1] = d[2] = 0.0f;
				d[3] = acc[3];
				continue;
			}
			float best_v = 1e30f, best_c[4] = { 0, 0, 0, 0 };
			for (int q = 0; q < 4; q++) {
				float sum[4] = { 0, 0, 0, 0 }, s = 0, s2 = 0;
				for (int dy = 0; dy <= 2; dy++) {
					int yy = fd_clampi(y + qy[q] + dy, 0, f->h - 1);
					for (int dx = 0; dx <= 2; dx++) {
						const float *p = f->in + ((size_t)yy * (size_t)f->w + (size_t)fd_clampi(x + qx[q] + dx, 0, f->w - 1)) * 4;
						float l = 0.299f * p[0] + 0.587f * p[1] + 0.114f * p[2];
						for (int c = 0; c < 4; c++) sum[c] += p[c];
						s += l; s2 += l * l;
					}
				}
				float var = s2 / 9.0f - (s / 9.0f) * (s / 9.0f);
				if (var < best_v) { best_v = var; for (int c = 0; c < 4; c++) best_c[c] = sum[c] / 9.0f; }
			}
			memcpy(d, best_c, 16);
		}
	}
}

/* ---------------- Distort ---------------- */

static float shear_eval(const FilterExParams *p, float t) {
	float idx = fd_clampf(t, 0.0f, 1.0f) * 4.0f;
	int i = fd_clampi((int)floorf(idx), 0, 3);
	float u = idx - (float)i;
	float p0 = p->shear_y[imax(0, i - 1)], p1 = p->shear_y[i];
	float p2 = p->shear_y[imin(4, i + 1)], p3 = p->shear_y[imin(4, i + 2)];
	float u2 = u * u, u3 = u2 * u;
	return 0.5f * ((2.0f * p1) + (-p0 + p2) * u + (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3) * u2 + (-p0 + 3.0f * p1 - 3.0f * p2 + p3) * u3);
}

/* The pixels rows y0..y1 of f read at (sx, sy), as (min x, min y, max x, max y) of box. */
typedef struct { float x0, y0, x1, y1; int step; } SampleBox;

static void distort_run(const FilterExParams *p, const FilterPass *f, int bw, int bh, int bx0, int by0, int y0, int y1, SampleBox *box) {
	int xa = f->out_stride ? f->rx : 0, xb = f->out_stride ? f->rx + f->rw : f->w, step = box ? box->step : 1;
	int in_stride = f->in_stride ? f->in_stride : f->w, out_stride = f->out_stride ? f->out_stride : f->w;
	float cx = (float)bx0 + (float)bw * 0.5f - (float)f->x0, cy = (float)by0 + (float)bh * 0.5f - (float)f->y0;
	float hx = fmaxf((float)bw * 0.5f, 1.0f), hy = fmaxf((float)bh * 0.5f, 1.0f), rr = fminf(hx, hy);
	int edge = (p->base.kind == FILTER_WAVE || p->base.kind == FILTER_SHEAR || p->base.kind == FILTER_DISPLACE) ? fd_clampi(p->edge, 0, 2) : 1;
	int nwaves = fd_clampi(p->waves, 1, 16);
	float wlen[16], wamp[16], wp1[16], wp2[16];
	if (p->base.kind == FILTER_WAVE) {
		for (int i = 0; i < nwaves; i++) {
			wlen[i] = fmaxf(p->wl_min + fmaxf(p->wl_max - p->wl_min, 0.0f) * fd_hash01(i, 1, 7, p->base.seed), 1.0f);
			wamp[i] = p->amp_min + fmaxf(p->amp_max - p->amp_min, 0.0f) * fd_hash01(i, 2, 7, p->base.seed);
			wp1[i] = fd_hash01(i, 3, 7, p->base.seed) * FEX_TAU;
			wp2[i] = fd_hash01(i, 4, 7, p->base.seed) * FEX_TAU;
		}
	}
	for (int y = y0; y < y1; y = y == y1 - 1 ? y1 : imin(y + step, y1 - 1)) {
		for (int x = xa; x < xb; x = x == xb - 1 ? xb : imin(x + step, xb - 1)) {
			float px = (float)x + 0.5f, py = (float)y + 0.5f, sx = px, sy = py;
			if (p->base.kind == FILTER_TWIRL) {
				float u = (px - cx) / hx, v = (py - cy) / hy, r = hypotf(u, v);
				if (r < 1.0f) {
					float t = p->angle * (FEX_PI / 180.0f) * (1.0f - r), s = sinf(t), c = cosf(t);
					sx = cx + (u * c - v * s) * hx; sy = cy + (u * s + v * c) * hy;
				}
			} else if (p->base.kind == FILTER_PINCH) {
				float u = (px - cx) / hx, v = (py - cy) / hy, r = hypotf(u, v);
				if (r > 0.0f && r < 1.0f) {
					float k = powf(r, 1.0f - fd_clampf(p->base.amount / 100.0f, -1.0f, 1.0f) * 0.5f) / r;
					sx = cx + u * k * hx; sy = cy + v * k * hy;
				}
			} else if (p->base.kind == FILTER_SPHERIZE) {
				float dx = px - cx, dy = py - cy, a = fd_clampf(p->base.amount / 100.0f, -1.0f, 1.0f);
				float u = p->mode == 2 ? 0.0f : dx / hx, v = p->mode == 1 ? 0.0f : dy / hy, r = hypotf(u, v);
				if (r > 0.0f && r < 1.0f) {
					float tgt = a >= 0.0f ? asinf(r) * 2.0f / FEX_PI : sinf(r * FEX_PI * 0.5f);
					float k = (r + fabsf(a) * (tgt - r)) / r;
					if (p->mode != 2) sx = cx + u * k * hx;
					if (p->mode != 1) sy = cy + v * k * hy;
				}
			} else if (p->base.kind == FILTER_POLAR) {
				if (p->mode == 0) {
					float th = atan2f(-(px - 0.5f - cx), -(py - 0.5f - cy));
					if (th <= 0.0f) th += FEX_TAU;
					float r = hypotf(px - 0.5f - cx, py - 0.5f - cy);
					sx = (float)(bx0 - f->x0) + th / FEX_TAU * (float)bw + 0.5f;
					sy = (float)(by0 - f->y0) + r / rr * (float)bh + 0.5f;
				} else {
					float th = ((float)(f->x0 + x + 1 - bx0)) / fmaxf((float)bw, 1.0f) * FEX_TAU;
					float r = ((float)(f->y0 + y - by0)) / fmaxf((float)bh, 1.0f) * rr;
					sx = cx - r * sinf(th) + 0.5f; sy = cy - r * cosf(th) + 0.5f;
				}
			} else if (p->base.kind == FILTER_RIPPLE) {
				float len = p->quality == 0 ? 8.0f : p->quality == 2 ? 32.0f : 16.0f;
				float amp = (p->base.amount / 100.0f) * len / 8.0f;
				sx = px + amp * sinf(FEX_TAU * (float)(f->y0 + y - by0) / len);
				sy = py + amp * sinf(FEX_TAU * (float)(f->x0 + x - bx0) / len);
			} else if (p->base.kind == FILTER_SHEAR) {
				sx = px - shear_eval(p, ((float)(f->y0 + y - by0) + 0.5f) / fmaxf((float)bh, 1.0f)) * ((float)bw * 0.5f);
			} else if (p->base.kind == FILTER_WAVE) {
				float dx = 0.0f, dy = 0.0f, lx = (float)(f->x0 + x - bx0), ly = (float)(f->y0 + y - by0);
				for (int i = 0; i < nwaves; i++) {
					float phx = FEX_TAU * ly / wlen[i] + wp1[i], phy = FEX_TAU * lx / wlen[i] + wp2[i];
					float wx, wy;
					if (p->mode == 1) {
						float ux = fd_euclidf(phx, FEX_TAU) / FEX_TAU, uy = fd_euclidf(phy, FEX_TAU) / FEX_TAU;
						wx = 1.0f - 4.0f * fabsf(ux - 0.5f); wy = 1.0f - 4.0f * fabsf(uy - 0.5f);
					} else if (p->mode == 2) {
						wx = fd_euclidf(phx, FEX_TAU) < FEX_PI ? 1.0f : -1.0f;
						wy = fd_euclidf(phy, FEX_TAU) < FEX_PI ? 1.0f : -1.0f;
					} else { wx = sinf(phx); wy = sinf(phy); }
					dx += wamp[i] * wx; dy += wamp[i] * wy;
				}
				sx = px + dx / (float)nwaves; sy = py + dy / (float)nwaves;
			} else if (p->base.kind == FILTER_ZIGZAG) {
				float u = px - cx, v = py - cy, r = hypotf(u, v), k = fmaxf((float)p->waves, 0.5f), a = fd_clampf(p->base.amount / 100.0f, -1.0f, 1.0f);
				if (r > 0.0f && r < rr && a != 0.0f) {
					float rn = r / rr, wave = sinf(FEX_TAU * k * rn) * (1.0f - rn);
					float dr = p->mode == 0 ? 0.0f : a * wave * rr / ((p->mode == 1 ? 4.0f : 8.0f) * k);
					float da = p->mode == 1 ? 0.0f : a * wave * FEX_PI / ((p->mode == 0 ? 2.0f : 4.0f) * k);
					float th = atan2f(v, u) + da, rs = fmaxf(0.0f, r + dr);
					sx = cx + rs * cosf(th); sy = cy + rs * sinf(th);
				}
			} else if (p->base.kind == FILTER_DISPLACE) {
				float msx = (p->dx / 100.0f) * 128.0f, msy = (p->dy / 100.0f) * 128.0f;
				bool use_map = p->map_rgba && p->map_w > 0 && p->map_h > 0;
				const float *mbuf = use_map ? p->map_rgba : f->in;
				int mw = use_map ? p->map_w : f->w;
				int mh = use_map ? p->map_h : f->h;
				int mx = p->stretch ? fd_clampi((x * mw) / imax(1, f->w), 0, mw - 1) : fd_euclid(x, mw);
				int my = p->stretch ? fd_clampi((y * mh) / imax(1, f->h), 0, mh - 1) : fd_euclid(y, mh);
				const float *mp = mbuf + ((size_t)my * (size_t)mw + (size_t)mx) * 4;
				sx = px + (mp[0] - 0.5f) * 2.0f * msx;
				sy = py + (mp[1] - 0.5f) * 2.0f * msy;
			}
			if (box) {
				if (edge == 0 && !(sx >= 1.0f && sy >= 1.0f && sx < (float)f->w - 1.0f && sy < (float)f->h - 1.0f)) { box->x0 = box->y0 = 0.0f; box->x1 = (float)f->w; box->y1 = (float)f->h; } /* wraps round */
				box->x0 = fminf(box->x0, sx); box->y0 = fminf(box->y0, sy); box->x1 = fmaxf(box->x1, sx); box->y1 = fmaxf(box->y1, sy);
				continue;
			}
			fd_sample_bilin(f->in, in_stride, f->w, f->h, sx, sy, edge, f->out + ((ptrdiff_t)y * out_stride + x) * 4);
		}
	}
}

/* ---------------- Render / Stylize / Other ---------------- */

static float fbm_cloud(float x, float y, float base, unsigned seed) {
	float sum = 0.0f, amp = 1.0f, freq = 1.0f / fmaxf(base, 8.0f), norm = 0.0f;
	for (unsigned o = 0; o < 7; o++) {
		float fx = x * freq, fy = y * freq;
		int ix = (int)floorf(fx), iy = (int)floorf(fy);
		float tx = fx - (float)ix, ty = fy - (float)iy;
		float sx = tx * tx * (3.0f - 2.0f * tx), sy = ty * ty * (3.0f - 2.0f * ty);
		unsigned s = seed + o * 7919u;
		float a = fd_hash01(ix, iy, 0, s), b = fd_hash01(ix + 1, iy, 0, s);
		float c = fd_hash01(ix, iy + 1, 0, s), d = fd_hash01(ix + 1, iy + 1, 0, s);
		sum += ((a + (b - a) * sx) + ((c + (d - c) * sx) - (a + (b - a) * sx)) * sy) * amp;
		norm += amp; amp *= 0.5f; freq *= 2.0f;
	}
	float k = 2.2f, h = sqrtf(k * k - 1.0f), d = (sum / norm - 0.5f) * 2.0f * h;
	return fd_clampf(0.5f + 0.5f * k / h * d / sqrtf(1.0f + d * d), 0.0f, 1.0f);
}

static void render_clouds_or_fibers(const FilterExParams *p, const FilterPass *f, int bw, int bh, int bx0, int by0, int y0, int y1) {
	bool diff = p->base.kind == FILTER_DIFF_CLOUDS, fib = p->base.kind == FILTER_FIBERS;
	float base = fd_clampf(fmaxf((float)bw, (float)bh) * 0.25f, 16.0f, 512.0f);
	float var = fd_clampf(p->wl_min, 1.0f, 64.0f), st = fd_clampf(p->base.amount, 1.0f, 64.0f);
	float fx0 = 0.08f + var / 64.0f * 0.6f, fy0 = fx0 / (2.0f + st * 1.5f) * (0.5f + var / 32.0f);
	for (int y = y0; y < y1; y++) {
		float ly = (float)(f->y0 + y - by0);
		for (int x = 0; x < f->w; x++) {
			float lx = (float)(f->x0 + x - bx0), t;
			if (!fib) t = fbm_cloud(lx, ly, base, p->base.seed);
			else {
				float sum = 0.0f, amp = 1.0f, norm = 0.0f, ax = fx0, ay = fy0;
				for (unsigned o = 0; o < 4; o++) { sum += fbm_cloud(lx * ax * 16.0f, ly * ay * 16.0f, 16.0f, p->base.seed + o * 977u) * amp; norm += amp; amp *= 0.55f; ax *= 2.0f; ay *= 2.0f; }
				float g = fd_hash01((int)lx, (int)(ly * 0.25f), 5, p->base.seed) - 0.5f;
				t = fd_clampf((sum / norm - 0.5f) * (1.6f + var / 40.0f) + 0.5f + g * 0.2f, 0.0f, 1.0f);
			}
			const float *src = f->in + ((size_t)y * (size_t)f->w + (size_t)x) * 4;
			float *dst = f->out + ((size_t)y * (size_t)f->w + (size_t)x) * 4;
			for (int c = 0; c < 3; c++) {
				float cv = p->fg[c] + (p->bg[c] - p->fg[c]) * t;
				dst[c] = diff ? fabsf(src[c] - cv) : cv;
			}
			dst[3] = diff ? src[3] : 1.0f;
		}
	}
}

static void render_lens_flare(const FilterExParams *p, const FilterPass *f, int bw, int bh, int bx0, int by0, int y0, int y1) {
	float cx = (float)bx0 + p->cx * (float)bw, cy = (float)by0 + p->cy * (float)bh;
	float mx = (float)bx0 + 0.5f * (float)bw, my = (float)by0 + 0.5f * (float)bh;
	float ax = mx - cx, ay = my - cy, unit = fmaxf((float)bw / 800.0f, 1e-4f);
	float br = fd_clampf(p->base.amount, 10.0f, 300.0f) / 100.0f;
	static const float gt[6] = { 0.35f, 0.65f, 1.15f, 1.48f, 1.85f, -0.35f };
	static const float gr[6] = { 28.0f, 42.0f, 18.0f, 64.0f, 32.0f, 22.0f };
	static const float gc[6][3] = {
		{0.35f,0.22f,0.12f}, {0.15f,0.32f,0.45f}, {0.18f,0.42f,0.22f}, {0.38f,0.26f,0.12f}, {0.16f,0.25f,0.40f}, {0.32f,0.18f,0.14f}
	};
	int rays = p->lens == 1 ? 16 : p->lens == 2 ? 12 : p->lens == 3 ? 6 : 24;
	for (int y = y0; y < y1; y++) {
		float dy = (float)(f->y0 + y) + 0.5f;
		for (int x = 0; x < f->w; x++) {
			float dx = (float)(f->x0 + x) + 0.5f, ux = (dx - cx) / unit, uy = (dy - cy) / unit, d = hypotf(ux, uy);
			float core = expf(-d / (26.0f * br)) * 1.1f * br;
			float halo = expf(-powf(fabsf(d - 52.0f * sqrtf(br)) / (14.0f * sqrtf(br)), 2.0f)) * 0.25f * br;
			float th = atan2f(uy, ux), star = powf(0.5f + 0.5f * cosf(th * (float)rays), 14.0f) * expf(-d / (70.0f * br)) * 0.35f * br;
			float L[3] = { core + halo * 0.9f + star * 1.1f, core * 0.92f + halo * 0.7f + star * 0.95f, core * 0.8f + halo + star * 0.8f };
			for (int g = 0; g < 6; g++) {
				float gx = cx + gt[g] * ax, gy = cy + gt[g] * ay, gd = hypotf(dx - gx, dy - gy) / unit;
				float rr = gr[g] * (0.7f + 0.3f * br);
				if (gd < rr * 1.3f) {
					float w = (1.0f - fd_smoothstep(rr * 0.7f, rr * 1.2f, gd)) * 0.22f * br;
					for (int c = 0; c < 3; c++) L[c] += w * gc[g][c];
				}
			}
			if (p->lens == 3) {
				float streak = expf(-fabsf(uy) / 3.5f) * expf(-fabsf(ux) / (260.0f * br)) * 0.55f * br;
				L[0] += streak * 0.45f; L[1] += streak * 0.68f; L[2] += streak * 1.0f;
			}
			const float *s = f->in + ((size_t)y * (size_t)f->w + (size_t)x) * 4;
			float *o = f->out + ((size_t)y * (size_t)f->w + (size_t)x) * 4;
			for (int c = 0; c < 3; c++) {
				float a = fd_clampf(L[c], 0.0f, 1.0f);
				o[c] = s[c] + a * fmaxf(1.0f - s[c], 0.0f);
			}
			o[3] = s[3];
		}
	}
}

/* Filter > Video (ported from PhotoCraft crates/algo/src/video.rs). De-Interlace removes one field
 * (odd = lines 1, 3, 5... counted from the bounds' top) and rebuilds it from the kept lines around
 * it, by duplication or premultiplied interpolation. */
static void video_deinterlace(const FilterExParams *p, const FilterPass *f, int by0, int bh, int y0, int y1) {
	bool eliminate_even = p->mode == 1, interpolate = p->quality == 1;
	for (int y = y0; y < y1; y++) {
		int yd = f->y0 + y;
		memcpy(f->out + (size_t)y * f->w * 4, f->in + (size_t)y * f->w * 4, (size_t)f->w * 4 * sizeof(float));
		if (yd < by0 || yd >= by0 + bh) continue;
		bool odd_line = (yd - by0) % 2 == 0;
		if (odd_line == eliminate_even) continue;
		bool up = yd > by0 && y > 0, dn = yd + 1 < by0 + bh && y + 1 < f->h;
		int rows[2], cnt = 0;
		if (interpolate && up && dn) { rows[0] = y - 1; rows[1] = y + 1; cnt = 2; }
		else if (up) { rows[0] = y - 1; cnt = 1; }
		else if (dn) { rows[0] = y + 1; cnt = 1; }
		if (cnt == 0) continue;
		for (int x = 0; x < f->w; x++) {
			float acc[4] = { 0, 0, 0, 0 };
			for (int r = 0; r < cnt; r++) {
				const float *s = f->in + ((size_t)rows[r] * f->w + x) * 4;
				for (int c = 0; c < 3; c++) acc[c] += s[c] * s[3] / (float)cnt;
				acc[3] += s[3] / (float)cnt;
			}
			float *d = f->out + ((size_t)y * f->w + x) * 4;
			for (int c = 0; c < 3; c++) d[c] = acc[3] > 0.0f ? acc[c] / acc[3] : 0.0f;
			d[3] = acc[3];
		}
	}
}

/* NTSC Colors: scales chroma (in YIQ) so the composite signal Y +- C stays within broadcast limits
 * (-20..120 IRE over the 7.5..100 IRE luma range); hue and luma are kept. */
static void video_ntsc(const FilterPass *f, int y0, int y1) {
	const float hi_lim = (120.0f - 7.5f) / 92.5f, lo_lim = (-20.0f - 7.5f) / 92.5f;
	for (int y = y0; y < y1; y++) {
		for (int x = 0; x < f->w; x++) {
			size_t i = ((size_t)y * f->w + x) * 4;
			const float *s = f->in + i;
			float *d = f->out + i;
			memcpy(d, s, 4 * sizeof(float));
			float yy = 0.299f * s[0] + 0.587f * s[1] + 0.114f * s[2];
			float ii = 0.595716f * s[0] - 0.274453f * s[1] - 0.321263f * s[2];
			float qq = 0.211456f * s[0] - 0.522591f * s[1] + 0.311135f * s[2];
			float chroma = sqrtf(ii * ii + qq * qq), k = 1.0f;
			if (chroma <= 1e-7f) continue;
			if (yy + chroma > hi_lim) k = fminf(k, fmaxf((hi_lim - yy) / chroma, 0.0f));
			if (yy - chroma < lo_lim) k = fminf(k, fmaxf((yy - lo_lim) / chroma, 0.0f));
			if (k >= 1.0f) continue;
			ii *= k; qq *= k;
			d[0] = yy + 0.9563f * ii + 0.6210f * qq;
			d[1] = yy - 0.2721f * ii - 0.6474f * qq;
			d[2] = yy - 1.1070f * ii + 1.7046f * qq;
		}
	}
}

static void stylize_and_other(const FilterExParams *p, const FilterPass *f, int y0, int y1) {
	FilterKind k = p->base.kind;
	if (k == FILTER_SOLARIZE) {
		for (int y = y0; y < y1; y++) {
			for (int x = 0; x < f->w; x++) {
				size_t i = (size_t)y * (size_t)f->w + (size_t)x;
				const float *s = f->in + i * 4; float *d = f->out + i * 4;
				for (int c = 0; c < 3; c++) d[c] = s[c] > 0.5f ? 1.0f - s[c] : s[c];
				d[3] = s[3];
			}
		}
		return;
	}
	if (k == FILTER_OFFSET) {
		int ox = (int)lroundf(p->dx), oy = (int)lroundf(p->dy), edge = fd_clampi(p->edge, 0, 2);
		for (int y = y0; y < y1; y++)
			for (int x = 0; x < f->w; x++)
				fd_get(f->in, f->w, f->h, x - ox, y - oy, edge, f->out + ((size_t)y * (size_t)f->w + (size_t)x) * 4);
		return;
	}
	if (k == FILTER_EMBOSS) {
		float rad = p->angle * (FEX_PI / 180.0f), h = fmaxf(p->distance, 1.0f), amt = p->base.amount / 100.0f;
		int dx = (int)lroundf(cosf(rad) * h), dy = (int)lroundf(-sinf(rad) * h);
		for (int y = y0; y < y1; y++) {
			for (int x = 0; x < f->w; x++) {
				float c0[4], c1[4], l0, l1, g;
				fd_get(f->in, f->w, f->h, x + dx, y + dy, 1, c0);
				fd_get(f->in, f->w, f->h, x - dx, y - dy, 1, c1);
				l0 = 0.299f * c0[0] + 0.587f * c0[1] + 0.114f * c0[2];
				l1 = 0.299f * c1[0] + 0.587f * c1[1] + 0.114f * c1[2];
				g = fd_clampf(0.5f + amt * (l0 - l1), 0.0f, 1.0f);
				float *d = f->out + ((size_t)y * (size_t)f->w + (size_t)x) * 4;
				d[0] = d[1] = d[2] = g; d[3] = f->in[((size_t)y * (size_t)f->w + (size_t)x) * 4 + 3];
			}
		}
		return;
	}
	if (k == FILTER_FIND_EDGES) {
		for (int y = y0; y < y1; y++) {
			for (int x = 0; x < f->w; x++) {
				float *d = f->out + ((size_t)y * (size_t)f->w + (size_t)x) * 4;
				float p00[4], p10[4], p20[4], p01[4], p21[4], p02[4], p12[4], p22[4];
				fd_get(f->in, f->w, f->h, x - 1, y - 1, 1, p00); fd_get(f->in, f->w, f->h, x, y - 1, 1, p10); fd_get(f->in, f->w, f->h, x + 1, y - 1, 1, p20);
				fd_get(f->in, f->w, f->h, x - 1, y, 1, p01); fd_get(f->in, f->w, f->h, x + 1, y, 1, p21);
				fd_get(f->in, f->w, f->h, x - 1, y + 1, 1, p02); fd_get(f->in, f->w, f->h, x, y + 1, 1, p12); fd_get(f->in, f->w, f->h, x + 1, y + 1, 1, p22);
				for (int c = 0; c < 3; c++) {
					float gx = (p20[c] + 2.0f * p21[c] + p22[c]) - (p00[c] + 2.0f * p01[c] + p02[c]);
					float gy = (p02[c] + 2.0f * p12[c] + p22[c]) - (p00[c] + 2.0f * p10[c] + p20[c]);
					d[c] = fd_clampf(1.0f - sqrtf(gx * gx + gy * gy), 0.0f, 1.0f);
				}
				d[3] = f->in[((size_t)y * (size_t)f->w + (size_t)x) * 4 + 3];
			}
		}
		return;
	}
	if (k == FILTER_CUSTOM) {
		float sc = fabsf(p->scale) > 1e-6f ? p->scale : 1.0f, off = p->offset / 255.0f;
		for (int y = y0; y < y1; y++) {
			for (int x = 0; x < f->w; x++) {
				float acc[3] = { 0, 0, 0 }, nb[4];
				for (int ky = -2; ky <= 2; ky++)
					for (int kx = -2; kx <= 2; kx++) {
						float kv = p->kernel[(ky + 2) * 5 + (kx + 2)];
						if (kv == 0.0f) continue;
						fd_get(f->in, f->w, f->h, x + kx, y + ky, 1, nb);
						for (int c = 0; c < 3; c++) acc[c] += nb[c] * kv;
					}
				float *d = f->out + ((size_t)y * (size_t)f->w + (size_t)x) * 4;
				for (int c = 0; c < 3; c++) d[c] = fd_clampf(acc[c] / sc + off, 0.0f, 1.0f);
				d[3] = f->in[((size_t)y * (size_t)f->w + (size_t)x) * 4 + 3];
			}
		}
		return;
	}
	/* Minimum / Maximum (squareness or roundness) */
	bool is_max = k == FILTER_MAXIMUM, rnd = p->preserve != 0;
	int r = fd_clampi((int)lroundf(p->base.radius), 0, 20);
	for (int y = y0; y < y1; y++) {
		for (int x = 0; x < f->w; x++) {
			float best[4] = { is_max ? -1e9f : 1e9f, is_max ? -1e9f : 1e9f, is_max ? -1e9f : 1e9f, f->in[((size_t)y * (size_t)f->w + (size_t)x) * 4 + 3] };
			for (int dy = -r; dy <= r; dy++) {
				int yy = fd_clampi(y + dy, 0, f->h - 1);
				for (int dx = -r; dx <= r; dx++) {
					if (rnd && dx * dx + dy * dy > r * r + 1) continue;
					const float *s = f->in + ((size_t)yy * (size_t)f->w + (size_t)fd_clampi(x + dx, 0, f->w - 1)) * 4;
					for (int c = 0; c < 3; c++) if (is_max ? s[c] > best[c] : s[c] < best[c]) best[c] = s[c];
				}
			}
			memcpy(f->out + ((size_t)y * (size_t)f->w + (size_t)x) * 4, best, 16);
		}
	}
}

typedef struct { const FilterExParams *p; const FilterPass *f; int bw, bh, bx0, by0; } DistortRowJob;

static void distort_row_worker(void *ctx, int y0, int y1) {
	DistortRowJob *j = ctx;
	const FilterExParams *p = j->p;
	const FilterPass *f = j->f;
	switch (p->base.kind) {
	case FILTER_MOSAIC: pix_mosaic(p, f, j->bx0, j->by0, y0, y1); break;
	case FILTER_CRYSTALLIZE: pix_crystallize_or_pointillize(p, f, j->bx0, j->by0, false, y0, y1); break;
	case FILTER_POINTILLIZE: pix_crystallize_or_pointillize(p, f, j->bx0, j->by0, true, y0, y1); break;
	case FILTER_COLOR_HALFTONE: pix_color_halftone(p, f, j->bx0, j->by0, y0, y1); break;
	case FILTER_MEZZOTINT: pix_mezzotint(p, f, y0, y1); break;
	case FILTER_FACET: pix_facet_or_fragment(f, false, y0, y1); break;
	case FILTER_FRAGMENT: pix_facet_or_fragment(f, true, y0, y1); break;
	case FILTER_DISPLACE: case FILTER_PINCH: case FILTER_POLAR: case FILTER_RIPPLE:
	case FILTER_SHEAR: case FILTER_SPHERIZE: case FILTER_TWIRL: case FILTER_WAVE: case FILTER_ZIGZAG:
		distort_run(p, f, j->bw, j->bh, j->bx0, j->by0, y0, y1, NULL); break;
	case FILTER_CLOUDS: case FILTER_DIFF_CLOUDS: case FILTER_FIBERS:
		render_clouds_or_fibers(p, f, j->bw, j->bh, j->bx0, j->by0, y0, y1); break;
	case FILTER_LENS_FLARE: render_lens_flare(p, f, j->bw, j->bh, j->bx0, j->by0, y0, y1); break;
	case FILTER_DEINTERLACE: video_deinterlace(p, f, j->by0, j->bh, y0, y1); break;
	case FILTER_NTSC: video_ntsc(f, y0, y1); break;
	default: stylize_and_other(p, f, y0, y1); break;
	}
}

void filter_distort_apply(const FilterExParams *p, const FilterPass *f, int bw, int bh, int bx0, int by0) {
	/* G3: square Minimum / Maximum on the GPU (roundness stays on the CPU) */
	if ((p->base.kind == FILTER_MINIMUM || p->base.kind == FILTER_MAXIMUM) && p->preserve == 0) {
		int r = fd_clampi((int)lroundf(p->base.radius), 0, 20);
		if (r > 0 && filter_gpu_try(p->base.kind == FILTER_MAXIMUM ? GPU_FILTER_MAX : GPU_FILTER_MIN, f, r, NULL, 0.0f, 0.0f,
				(2 * r + 1) * (2 * r + 1)))
			return;
	}
	DistortRowJob job = { p, f, bw, bh, bx0, by0 };
	filter_par_rows(f->h, distort_row_worker, &job);
}

void filter_distort_tile(const FilterExParams *p, const FilterPass *f) { distort_run(p, f, f->w, f->h, 0, 0, f->ry, f->ry + f->rh, NULL); }

void filter_distort_reach(const FilterExParams *p, const FilterPass *f, int step, float box[4]) {
	SampleBox b = { box[0], box[1], box[2], box[3], step };
	distort_run(p, f, f->w, f->h, 0, 0, f->ry, f->ry + f->rh, &b);
	box[0] = b.x0; box[1] = b.y0; box[2] = b.x1; box[3] = b.y1;
}
