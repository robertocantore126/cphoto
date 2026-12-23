/* Filter Gallery shared helpers: box/Gaussian blur, Sobel, Kuwahara, strokes,
 * textures, Voronoi, halftone tables, and stack runner. */
#define PC_MEM_TAG MEM_SCRATCH
#include "filters_gallery_int.h"
#include "trace/trace.h"

#define FG_MAXC 8
#define FG_STRIP_BYTES (64 * 1024)

static void box_line_n(float *line, size_t w, size_t n, size_t r, float *scratch) {
	if (w == 0 || n == 0 || r == 0 || n > FG_MAXC) return;
	memcpy(scratch, line, w * n * sizeof(float));
	double norm = 1.0 / (double)(2 * r + 1);
	size_t first = r < w ? r : w;
	size_t last = w > r + 1 ? w - (r + 1) : 0;
	if (last < first) last = first;
	double acc[FG_MAXC] = {0};
	int ri = (int)r, wi = (int)w;
	for (size_t c = 0; c < n; c++) {
		double s = 0.0;
		for (int x = -ri; x <= ri; x++) {
			int cx = fg_iclamp(x, 0, wi - 1);
			s += (double)scratch[(size_t)cx * n + c];
		}
		acc[c] = s;
	}
	for (size_t x = 0; x < w; x++) {
		for (size_t c = 0; c < n; c++) line[x * n + c] = (float)(acc[c] * norm);
		if (x >= first && x < last) {
			size_t out = (x + r + 1) * n, inp = (x - r) * n;
			for (size_t c = 0; c < n; c++)
				acc[c] += (double)scratch[out + c] - (double)scratch[inp + c];
		} else {
			int xi = (int)x;
			int hi = fg_iclamp(xi + ri + 1, 0, wi - 1);
			int lo = fg_iclamp(xi - ri, 0, wi - 1);
			for (size_t c = 0; c < n; c++)
				acc[c] += (double)scratch[(size_t)hi * n + c] - (double)scratch[(size_t)lo * n + c];
		}
	}
}

static void box_rows_n(float *buf, size_t w, size_t h, size_t n, size_t r) {
	size_t band = w * n;
	if (r == 0 || band == 0 || h == 0) return;
	float *scratch = xmalloc(band * sizeof(float));
	for (size_t y = 0; y < h; y++)
		box_line_n(buf + y * band, w, n, r, scratch);
	xfree(scratch);
}

static void box_cols_strided(float *buf, size_t w, size_t h, size_t n, size_t r) {
	if (r == 0 || h == 0 || n == 0) return;
	double norm = 1.0 / (double)(2 * r + 1);
	int ri = (int)r, hi = (int)h;
	float *scratch = xmalloc(h * n * sizeof(float));
	for (size_t x = 0; x < w; x++) {
		for (size_t y = 0; y < h; y++)
			memcpy(scratch + y * n, buf + (y * w + x) * n, n * sizeof(float));
		for (size_t c = 0; c < n; c++) {
			double acc = 0.0;
			for (int y = -ri; y <= ri; y++) {
				int cy = fg_iclamp(y, 0, hi - 1);
				acc += (double)scratch[(size_t)cy * n + c];
			}
			for (size_t y = 0; y < h; y++) {
				buf[(y * w + x) * n + c] = (float)(acc * norm);
				int y_add = fg_iclamp((int)y + ri + 1, 0, hi - 1);
				int y_sub = fg_iclamp((int)y - ri, 0, hi - 1);
				acc += (double)scratch[(size_t)y_add * n + c] - (double)scratch[(size_t)y_sub * n + c];
			}
		}
	}
	xfree(scratch);
}

static void box_cols_n(float *buf, size_t w, size_t h, size_t n, size_t r) {
	if (r == 0 || h == 0 || w == 0 || n == 0) return;
	size_t strip = FG_STRIP_BYTES / (n * h * sizeof(float));
	if (strip > w) strip = w;
	if (strip < 2) { box_cols_strided(buf, w, h, n, r); return; }
	double norm = 1.0 / (double)(2 * r + 1);
	size_t first = r < h ? r : h;
	size_t last = h > r + 1 ? h - (r + 1) : 0;
	if (last < first) last = first;
	float *scratch = xmalloc(strip * n * h * sizeof(float));
	for (size_t x0 = 0; x0 < w; ) {
		size_t sx = strip < w - x0 ? strip : w - x0;
		size_t runs = sx * n;
		for (size_t y = 0; y < h; y++) {
			const float *base = buf + (y * w + x0) * n;
			for (size_t k = 0; k < runs; k++) scratch[k * h + y] = base[k];
		}
		for (size_t k = 0; k < runs; k++) {
			const float *src = scratch + k * h;
			size_t col = k / n, ch = k % n;
			double acc = 0.0;
			int ri = (int)r, hi_max = (int)h - 1;
			for (int y = -ri; y <= ri; y++)
				acc += (double)src[fg_iclamp(y, 0, hi_max)];
			for (size_t y = 0; y < h; y++) {
				buf[(y * w + x0 + col) * n + ch] = (float)(acc * norm);
				if (y >= first && y < last) {
					acc += (double)src[y + r + 1] - (double)src[y - r];
				} else {
					size_t hi = y + r + 1 < h ? y + r + 1 : h - 1;
					size_t lo = y > r ? y - r : 0;
					acc += (double)src[hi] - (double)src[lo];
				}
			}
		}
		x0 += sx;
	}
	xfree(scratch);
}

void fg_box_blur_n(float *buf, size_t w, size_t h, size_t n, size_t r) {
	box_rows_n(buf, w, h, n, r);
	box_cols_n(buf, w, h, n, r);
}

void fg_gauss_box_radii(float sigma, size_t out_radii[3]) {
	float n = 3.0f;
	float w_ideal = sqrtf(12.0f * sigma * sigma / n + 1.0f);
	int wl = (int)floorf(w_ideal);
	if (wl % 2 == 0) wl--;
	if (wl < 1) wl = 1;
	int wu = wl + 2;
	float m_f = roundf((12.0f * sigma * sigma - n * (float)(wl * wl) - 4.0f * n * (float)wl - 3.0f * n) /
	                   (-4.0f * (float)wl - 4.0f));
	size_t m = (size_t)fg_clamp(m_f, 0.0f, n);
	for (size_t i = 0; i < 3; i++)
		out_radii[i] = i < m ? (size_t)((wl - 1) / 2) : (size_t)((wu - 1) / 2);
	if (out_radii[0] == 0 && out_radii[1] == 0 && out_radii[2] == 0)
		out_radii[0] = 1;
}

int fg_gs(float sigma) {
	if (sigma < 0.3f) return 0;
	size_t r[3];
	fg_gauss_box_radii(sigma, r);
	return (int)(r[0] + r[1] + r[2]) + 1;
}

void fg_gauss_blur_n(float *buf, size_t w, size_t h, size_t n, float sigma) {
	if (sigma < 0.3f || w == 0 || h == 0) return;
	size_t r[3];
	fg_gauss_box_radii(sigma, r);
	for (int i = 0; i < 3; i++) box_rows_n(buf, w, h, n, r[i]);
	for (int i = 0; i < 3; i++) box_cols_n(buf, w, h, n, r[i]);
}

void fg_blur1(float *p, size_t w, size_t h, float sigma) { fg_gauss_blur_n(p, w, h, 1, sigma); }
void fg_blur3(float *c, size_t w, size_t h, float sigma) { fg_gauss_blur_n(c, w, h, 3, sigma); }

void fg_sobel(const float *p, size_t w, size_t h, float *gx, float *gy) {
	int wi = (int)w, hi = (int)h;
	for (int y = 0; y < hi; y++) {
		int ym = y > 0 ? y - 1 : 0;
		int yp = y + 1 < hi ? y + 1 : hi - 1;
		for (int x = 0; x < wi; x++) {
			int xm = x > 0 ? x - 1 : 0;
			int xp = x + 1 < wi ? x + 1 : wi - 1;
			size_t i = (size_t)y * w + (size_t)x;
			float a = p[(size_t)ym * w + (size_t)xm], b = p[(size_t)ym * w + (size_t)x], c = p[(size_t)ym * w + (size_t)xp];
			float d = p[(size_t)y  * w + (size_t)xm],                                      f = p[(size_t)y  * w + (size_t)xp];
			float g = p[(size_t)yp * w + (size_t)xm], hh = p[(size_t)yp * w + (size_t)x], k = p[(size_t)yp * w + (size_t)xp];
			gx[i] = ((c + 2.0f * f + k) - (a + 2.0f * d + g)) / 8.0f;
			gy[i] = ((g + 2.0f * hh + k) - (a + 2.0f * b + c)) / 8.0f;
		}
	}
}

float *fg_grad_mag(const float *p, size_t w, size_t h) {
	size_t n = w * h;
	float *gx = xmalloc(n * sizeof(float));
	float *gy = xmalloc(n * sizeof(float));
	fg_sobel(p, w, h, gx, gy);
	for (size_t i = 0; i < n; i++) gx[i] = sqrtf(gx[i] * gx[i] + gy[i] * gy[i]);
	xfree(gy);
	return gx;
}

void fg_line_blur(float *buf, size_t n, size_t w, size_t h, int dx, int dy, size_t r) {
	if (r == 0 || w == 0 || h == 0) return;
	int wi = (int)w, hi = (int)h, ri = (int)r;
	size_t max_len = w + h + 2;
	size_t *idx = xmalloc(max_len * sizeof(size_t));
	double *vals = xmalloc(max_len * sizeof(double));
	double norm = 1.0 / (double)(2 * r + 1);
	for (int sy = 0; sy < hi; sy++) {
		for (int sx = 0; sx < wi; sx++) {
			int px = sx - dx, py = sy - dy;
			if (px >= 0 && py >= 0 && px < wi && py < hi) continue;
			size_t len = 0;
			int x = sx, y = sy;
			while (x >= 0 && y >= 0 && x < wi && y < hi) {
				idx[len++] = ((size_t)y * w + (size_t)x) * n;
				x += dx; y += dy;
			}
			int m = (int)len;
			for (size_t c = 0; c < n; c++) {
				for (size_t k = 0; k < len; k++) vals[k] = (double)buf[idx[k] + c];
				double acc = 0.0;
				for (int k = -ri; k <= ri; k++) acc += vals[fg_iclamp(k, 0, m - 1)];
				for (size_t k = 0; k < len; k++) {
					buf[idx[k] + c] = (float)(acc * norm);
					int ki = (int)k;
					acc += vals[fg_iclamp(ki + ri + 1, 0, m - 1)] - vals[fg_iclamp(ki - ri, 0, m - 1)];
				}
			}
		}
	}
	xfree(vals);
	xfree(idx);
}

void fg_direction(const char *name, int *dx, int *dy) {
	if (!strcmp(name, "horizontal")) { *dx = 1; *dy = 0; }
	else if (!strcmp(name, "vertical")) { *dx = 0; *dy = 1; }
	else if (!strcmp(name, "leftDiagonal")) { *dx = 1; *dy = 1; }
	else { *dx = 1; *dy = -1; }
}

void fg_kuwahara(FgWin *win, size_t r) {
	size_t h2 = (r + 1) / 2;
	if (h2 < 1) h2 = 1;
	size_t w = (size_t)win->w, h = (size_t)win->h, npix = w * h;
	float *m = xmalloc_try(npix * 5u * sizeof(float));
	if (!m) return;
	for (size_t i = 0; i < npix; i++) {
		const float *p = win->c + i * 3u;
		float l = fg_lum(p);
		m[i * 5u + 0] = p[0]; m[i * 5u + 1] = p[1]; m[i * 5u + 2] = p[2];
		m[i * 5u + 3] = l;    m[i * 5u + 4] = l * l;
	}
	fg_box_blur_n(m, w, h, 5, h2);
	int o = (int)h2, wi = (int)w, hi = (int)h;
	const int dxs[4] = {-o, o, -o, o}, dys[4] = {-o, -o, o, o};
	for (int y = 0; y < hi; y++) {
		for (int x = 0; x < wi; x++) {
			float best = 1e30f;
			float col[3] = {0};
			for (int k = 0; k < 4; k++) {
				int qx = fg_iclamp(x + dxs[k], 0, wi - 1);
				int qy = fg_iclamp(y + dys[k], 0, hi - 1);
				const float *q = m + ((size_t)qy * w + (size_t)qx) * 5u;
				float var = q[4] - q[3] * q[3];
				if (var < best) { best = var; col[0] = q[0]; col[1] = q[1]; col[2] = q[2]; }
			}
			float *dst = win->c + ((size_t)y * w + (size_t)x) * 3u;
			dst[0] = col[0]; dst[1] = col[1]; dst[2] = col[2];
		}
	}
	xfree(m);
}

int fg_kuwahara_reach(size_t r) {
	size_t h2 = (r + 1) / 2;
	if (h2 < 1) h2 = 1;
	return 2 * (int)h2 + 1;
}

void fg_unsharp(FgWin *win, float sigma, float amount) {
	if (amount <= 0.0f) return;
	float *b = fg_win_clone_c(win);
	fg_blur3(b, (size_t)win->w, (size_t)win->h, sigma);
	size_t n = (size_t)win->w * (size_t)win->h * 3u;
	for (size_t i = 0; i < n; i++)
		win->c[i] += (win->c[i] - b[i]) * amount;
	xfree(b);
}

float fg_strokes(int x, int y, int dx, int dy, float len, float wid, uint32_t seed) {
	float fdx = (float)dx, fdy = (float)dy;
	float l = fmaxf(sqrtf(fdx * fdx + fdy * fdy), 1e-6f);
	float ux = fdx / l, uy = fdy / l;
	float fx = (float)x, fy = (float)y;
	float u = fx * ux + fy * uy;
	float v = -fx * uy + fy * ux;
	return fg_vnoise(u / fmaxf(len, 0.5f), v / fmaxf(wid, 0.3f), seed);
}

void fg_paint_stroke(const FgWin *src, int x, int y, int dx, int dy, float len, float wid,
                     uint32_t seed, float *out_px, float *out_t) {
	float fdx = (float)dx, fdy = (float)dy;
	float l = fmaxf(sqrtf(fdx * fdx + fdy * fdy), 1e-6f);
	float ux = fdx / l, uy = fdy / l;
	len = fmaxf(len, 1.0f); wid = fmaxf(wid, 0.5f);
	float fx = (float)x + 0.5f, fy = (float)y + 0.5f;
	float u = fx * ux + fy * uy;
	float v = -fx * uy + fy * ux;
	int lane = (int)floorf(v / wid);
	float off = fg_hash01(lane, 0, 0, seed) * len;
	float t = fg_rem_euclid_f((u + off) / len, 1.0f);
	float du = (0.5f - t) * len;
	fg_win_sample(src, fx + du * ux, fy + du * uy, out_px);
	*out_t = t;
}

void fg_light_dir(const char *name, float *lx, float *ly) {
	float s = FG_FRAC_1_SQRT2;
	if (!strcmp(name, "bottom"))           { *lx =  0.0f; *ly =  1.0f; }
	else if (!strcmp(name, "bottomLeft"))  { *lx = -s;    *ly =  s;    }
	else if (!strcmp(name, "left"))        { *lx = -1.0f; *ly =  0.0f; }
	else if (!strcmp(name, "topLeft"))     { *lx = -s;    *ly = -s;    }
	else if (!strcmp(name, "topRight"))    { *lx =  s;    *ly = -s;    }
	else if (!strcmp(name, "right"))       { *lx =  1.0f; *ly =  0.0f; }
	else if (!strcmp(name, "bottomRight")) { *lx =  s;    *ly =  s;    }
	else                                   { *lx =  0.0f; *ly = -1.0f; }
}

float fg_shade(float gx, float gy, float lx, float ly, float k) {
	float nx = -k * gx, ny = -k * gy, nz = 1.0f;
	float nl = sqrtf(nx * nx + ny * ny + nz * nz);
	float lz = 1.0f;
	float ll = sqrtf(lx * lx + ly * ly + lz * lz);
	float d = (nx * lx + ny * ly + nz * lz) / (nl * ll);
	return d / (lz / ll);
}

float fg_weave(float x, float y, float p, float noise) {
	int cx = (int)floorf(x / p), cy = (int)floorf(y / p);
	bool over_h = fg_rem_euclid_i(cx + cy, 2) == 0;
	float u = fg_rem_euclid_f(x, p) / p, v = fg_rem_euclid_f(y, p) / p;
	float ridge = over_h ? sinf(v * FG_PI) : sinf(u * FG_PI);
	float n = fg_vnoise(x / (p * 0.7f), y / (p * 2.0f), 97u);
	return ridge * (1.0f - noise) + n * noise;
}

float fg_texture_val(const char *kind, float x, float y, float s) {
	x /= s; y /= s;
	if (!strcmp(kind, "brick")) {
		float bw = 24.0f, bh = 12.0f;
		int row = (int)floorf(y / bh);
		float xo = x + (fg_rem_euclid_i(row, 2) == 0 ? 0.0f : bw * 0.5f);
		float u = fg_rem_euclid_f(xo, bw), v = fg_rem_euclid_f(y, bh);
		float d = fminf(fminf(u, bw - u), fminf(v, bh - v));
		return fg_smoothstep(0.6f, 2.2f, d) * (0.85f + 0.15f * fg_vnoise(x / 3.0f, y / 3.0f, 91u));
	}
	if (!strcmp(kind, "burlap"))    return fg_weave(x, y, 7.0f, 0.35f);
	if (!strcmp(kind, "canvas"))    return fg_weave(x, y, 3.5f, 0.18f);
	if (!strcmp(kind, "sandstone")) return fg_fbm(x / 7.0f, y / 7.0f, 93u) * 0.7f + fg_hash01((int)x, (int)y, 0, 94u) * 0.3f;
	if (!strcmp(kind, "blocks")) {
		float b = 18.0f;
		float u = fg_rem_euclid_f(x, b) / b, v = fg_rem_euclid_f(y, b) / b;
		return fminf(fminf(fminf(u, 1.0f - u), fminf(v, 1.0f - v)) * 4.0f, 1.0f);
	}
	if (!strcmp(kind, "frosted"))   return fg_fbm(x / 2.5f, y / 2.5f, 95u);
	if (!strcmp(kind, "tinyLens")) {
		float p = 12.0f;
		float u = (fg_rem_euclid_f(x, p) / p - 0.5f) * 2.0f;
		float v = (fg_rem_euclid_f(y, p) / p - 0.5f) * 2.0f;
		return sqrtf(fmaxf(1.0f - (u * u + v * v), 0.0f));
	}
	return 0.5f;
}

void fg_texturize_wt(FgWin *win, const char *kind, float scaling, float relief, const char *light, bool invert,
                     float (*wt_fn)(const float *px, void *ctx), void *ctx) {
	if (relief <= 0.0f) return;
	float s = fg_clamp(scaling / 100.0f, 0.5f, 2.0f);
	float lx, ly;
	fg_light_dir(light, &lx, &ly);
	float k = relief / 50.0f * 3.0f;
	float sign = invert ? -1.0f : 1.0f;
	for (int y = 0; y < win->h; y++) {
		float fy = (float)(win->y0 + y);
		for (int x = 0; x < win->w; x++) {
			float fx = (float)(win->x0 + x);
			float gx = (fg_texture_val(kind, fx + 1.0f, fy, s) - fg_texture_val(kind, fx - 1.0f, fy, s)) * 0.5f * sign;
			float gy = (fg_texture_val(kind, fx, fy + 1.0f, s) - fg_texture_val(kind, fx, fy - 1.0f, s)) * 0.5f * sign;
			float *p = win->c + ((size_t)y * (size_t)win->w + (size_t)x) * 3u;
			float wt = wt_fn ? wt_fn(p, ctx) : 1.0f;
			float f = 1.0f + (fg_clamp(fg_shade(gx, gy, lx, ly, k), 0.0f, 2.0f) - 1.0f) * wt;
			p[0] *= f; p[1] *= f; p[2] *= f;
		}
	}
}

void fg_texturize(FgWin *win, const char *kind, float scaling, float relief, const char *light, bool invert) {
	fg_texturize_wt(win, kind, scaling, relief, light, invert, NULL, NULL);
}

void fg_cell_point(int cx, int cy, float cell, uint32_t seed, float ox, float oy, float *px, float *py) {
	*px = ox + ((float)cx + 0.1f + 0.8f * fg_hash01(cx, cy, 11u, seed)) * cell;
	*py = oy + ((float)cy + 0.1f + 0.8f * fg_hash01(cx, cy, 12u, seed)) * cell;
}

void fg_voronoi(float x, float y, float cell, uint32_t seed, float *d1_out, float *d2_out, float *p1x, float *p1y) {
	int cx = (int)floorf(x / cell), cy = (int)floorf(y / cell);
	float d1 = 1e30f, d2 = 1e30f, bx = x, by = y;
	for (int j = -1; j <= 1; j++) {
		for (int i = -1; i <= 1; i++) {
			float px, py;
			fg_cell_point(cx + i, cy + j, cell, seed, 0.0f, 0.0f, &px, &py);
			float d = sqrtf((px - x) * (px - x) + (py - y) * (py - y));
			if (d < d1) { d2 = d1; d1 = d; bx = px; by = py; }
			else if (d < d2) { d2 = d; }
		}
	}
	*d1_out = d1; *d2_out = d2; *p1x = bx; *p1y = by;
}

void fg_highlights(float *p, float l, float area, float intensity) {
	if (area <= 0.0f) return;
	float m = fg_smoothstep(1.0f - area / 20.0f * 0.75f, 1.02f, l) * (1.0f - intensity / 10.0f * 0.6f);
	for (int c = 0; c < 3; c++) p[c] += (1.0f - p[c]) * m;
}

static int cmp_f32_total(const void *a, const void *b) {
	float fa = *(const float *)a, fb = *(const float *)b;
	return (fa > fb) - (fa < fb);
}

const float *fg_halftone_dot_ranks(void) {
	enum { N = 128 };
	static float ranks[N * N];
	static bool ready = false;
	if (!ready) {
		for (int y = 0; y < N; y++) {
			float v = ((float)y + 0.5f) / (float)N;
			for (int x = 0; x < N; x++) {
				float u = ((float)x + 0.5f) / (float)N;
				ranks[y * N + x] = (cosf(FG_TAU * u) + cosf(FG_TAU * v)) * 0.5f;
			}
		}
		qsort(ranks, (size_t)N * (size_t)N, sizeof(float), cmp_f32_total);
		ready = true;
	}
	return ranks;
}

void fg_halftone_offsets(float gain, float out[256]) {
	float g = fmaxf(gain, 1e-3f), half = 0.5f / g;
	out[0] = -half - 1.0f;
	out[255] = 1.0f + half + 1.0f;
	for (int i = 1; i < 255; i++) {
		float target = (float)i / 255.0f;
		float lo = -half - 1.0f, hi = 1.0f + half + 1.0f;
		for (int it = 0; it < 40; it++) {
			float tau = (lo + hi) * 0.5f;
			float a = tau - half, z = tau + half;
			float solid = fg_clamp01(a);
			float r0 = fg_clamp01(a), r1 = fg_clamp01(z);
			float ramp = r1 > r0 ? (0.5f + tau * g) * (r1 - r0) - 0.5f * g * (r1 * r1 - r0 * r0) : 0.0f;
			if (solid + ramp < target) lo = tau;
			else hi = tau;
		}
		out[i] = (lo + hi) * 0.5f;
	}
}

float *fg_win_lum_alloc(const FgWin *win) {
	size_t n = (size_t)win->w * (size_t)win->h;
	float *l = xmalloc(n * sizeof(float));
	for (size_t i = 0; i < n; i++) l[i] = fg_lum(win->c + i * 3u);
	return l;
}

float *fg_win_clone_c(const FgWin *win) {
	size_t bytes = (size_t)win->w * (size_t)win->h * 3u * sizeof(float);
	float *copy = xmalloc(bytes);
	memcpy(copy, win->c, bytes);
	return copy;
}

bool fg_apply_effect(const GalleryEffect *e, const FilterPass *fp, int bx0, int by0, int bw, int bh) {
	GalleryStack st;
	st.n_effects = 1;
	st.effects[0] = *e;
	st.effects[0].visible = true;
	return fg_apply_stack(&st, fp, bx0, by0, bw, bh);
}

bool fg_apply_stack(const GalleryStack *st, const FilterPass *fp, int bx0, int by0, int bw, int bh) {
	if (!fp || !fp->in || !fp->out || fp->w <= 0 || fp->h <= 0) return false;
	if (bw <= 0 || bh <= 0) { bx0 = fp->x0; by0 = fp->y0; bw = fp->w; bh = fp->h; }
	PC_ZONE_BEGIN("filter.gallery", CAT_CPU);
	bool any = false;
	if (st) {
		for (int i = 0; i < st->n_effects; i++)
			if (st->effects[i].visible) { any = true; break; }
	}
	if (!any) {
		for (int dy = 0; dy < fp->rh; dy++) {
			int yy = fp->ry + dy;
			memcpy(fp->out + ((size_t)yy * (size_t)fp->w + (size_t)fp->rx) * 4u,
			       fp->in  + ((size_t)yy * (size_t)fp->w + (size_t)fp->rx) * 4u,
			       (size_t)fp->rw * 4u * sizeof(float));
		}
		PC_ZONE_END();
		return true;
	}
	size_t npix = (size_t)fp->w * (size_t)fp->h;
	float *cbuf = xmalloc_try(npix * 3u * sizeof(float));
	if (!cbuf) { PC_ZONE_END(); return false; }
	for (size_t i = 0; i < npix; i++) {
		cbuf[i * 3u + 0] = fp->in[i * 4u + 0];
		cbuf[i * 3u + 1] = fp->in[i * 4u + 1];
		cbuf[i * 3u + 2] = fp->in[i * 4u + 2];
	}
	FgWin win = { fp->x0, fp->y0, fp->w, fp->h, bx0, by0, bw, bh, cbuf };
	for (int i = 0; i < st->n_effects; i++) {
		if (!st->effects[i].visible) continue;
		GalleryEffect ec = st->effects[i];
		fg_effect_clamp(&ec);
		GalleryCategory cat = fg_filter_def(ec.filter)->cat;
		if (cat == FG_CAT_ARTISTIC) fg_apply_artistic(&ec, &win);
		else if (cat == FG_CAT_BRUSH_STROKES || cat == FG_CAT_DISTORT) fg_apply_brush(&ec, &win);
		else if (cat == FG_CAT_SKETCH) fg_apply_sketch(&ec, &win);
		else fg_apply_texture(&ec, &win);
	}
	for (int dy = 0; dy < fp->rh; dy++) {
		int y = fp->ry + dy;
		for (int dx = 0; dx < fp->rw; dx++) {
			int x = fp->rx + dx;
			size_t idx = (size_t)y * (size_t)fp->w + (size_t)x;
			const float *c = win.c + idx * 3u;
			float *o = fp->out + idx * 4u;
			o[0] = fg_clamp01(c[0]);
			o[1] = fg_clamp01(c[1]);
			o[2] = fg_clamp01(c[2]);
			o[3] = fp->in[idx * 4u + 3];
		}
	}
	xfree(cbuf);
	PC_ZONE_END();
	return true;
}
