/* M4.2-M4.4 and M5 pixel work: Stylize (Oil Paint, Diffuse, Extrude, Tiles, Trace Contour),
 * Blur Gallery (Field, Iris, Tilt-Shift, Path, Spin), Lighting Effects and the content-aware
 * fill's inpainting core. Straight RGBA float buffers, as the rest of filters.h. */
#define PC_MEM_TAG MEM_SCRATCH
#include "filters.h"
#include "trace/trace.h"
#include <math.h>
#include <string.h>

static float m45_clamp(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
static int m45_clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static float m45_luma(const float *p) { return 0.299f * p[0] + 0.587f * p[1] + 0.114f * p[2]; }

static void m45_sample(const float *in, int w, int h, float x, float y, float *out) {
	int x0 = (int)floorf(x), y0 = (int)floorf(y);
	float fx = x - (float)x0, fy = y - (float)y0;
	for (int c = 0; c < 4; c++) {
		float a = 0, b = 0, cc = 0, d = 0;
		if (x0 >= 0 && x0 < w && y0 >= 0 && y0 < h) a = in[((size_t)y0 * w + x0) * 4 + c];
		if (x0 + 1 >= 0 && x0 + 1 < w && y0 >= 0 && y0 < h) b = in[((size_t)y0 * w + x0 + 1) * 4 + c];
		if (x0 >= 0 && x0 < w && y0 + 1 >= 0 && y0 + 1 < h) cc = in[((size_t)(y0 + 1) * w + x0) * 4 + c];
		if (x0 + 1 >= 0 && x0 + 1 < w && y0 + 1 >= 0 && y0 + 1 < h) d = in[((size_t)(y0 + 1) * w + x0 + 1) * 4 + c];
		out[c] = (a * (1 - fx) + b * fx) * (1 - fy) + (cc * (1 - fx) + d * fx) * fy;
	}
}

/* ---------------------------------------------------------------- Oil Paint */

/* Each pixel takes the mean colour of the neighbours inside its "brush" whose luma is close to
 * its own (cleanliness sets how close), then a light from `angle` adds shine on the brush edges. */
void filter_oil_paint_rgba(const float *in, float *out, int w, int h, float stylization,
	float cleanliness, float scale, float bristle, float angle_deg, float shine) {
	int r = m45_clampi((int)lroundf(stylization * m45_clamp(scale, 0.1f, 10.0f)), 1, 32);
	float tol = m45_clamp(cleanliness, 0.0f, 100.0f) * 0.01f * 0.45f + 0.02f;
	float lx = cosf(angle_deg * 0.0174532925f), ly = sinf(angle_deg * 0.0174532925f);
	float shine01 = m45_clamp(shine, 0.0f, 100.0f) * 0.01f;
	/* One brush dab per cell: the whole cell takes the cluster mean of its centre, which is what
	 * makes the strokes flat and the gradients band. */
	int cell = imax(r, 2);
	int ncw = (w + cell - 1) / cell, nch = (h + cell - 1) / cell;
	float *col = xmalloc((size_t)ncw * nch * 3 * sizeof(float));
	uint8_t *has = xcalloc((size_t)ncw * nch, 1);
	float br = (float)r * (1.0f + bristle * 0.02f);
	for (int cy = 0; cy < nch; cy++) {
		for (int cx = 0; cx < ncw; cx++) {
			int px = imin(w - 1, cx * cell + cell / 2), py = imin(h - 1, cy * cell + cell / 2);
			float centre_l = m45_luma(in + ((size_t)py * w + px) * 4);
			float acc[4] = { 0, 0, 0, 0 }, wsum = 0;
			for (int dy = -(int)br; dy <= (int)br; dy++) {
				int yy = py + dy;
				if ((unsigned)yy >= (unsigned)h) continue;
				for (int dx = -(int)br; dx <= (int)br; dx++) {
					int xx = px + dx;
					if ((unsigned)xx >= (unsigned)w) continue;
					if ((float)(dx * dx + dy * dy) > br * br) continue;
					const float *q = in + ((size_t)yy * w + xx) * 4;
					if (fabsf(m45_luma(q) - centre_l) > tol) continue;
					float wgt = 1.0f / (1.0f + (float)(dx * dx + dy * dy));
					for (int c = 0; c < 3; c++) acc[c] += q[c] * wgt;
					wsum += wgt;
				}
			}
			if (wsum <= 0.0f) continue;
			size_t o = (size_t)cy * ncw + cx;
			for (int c = 0; c < 3; c++) col[o * 3 + c] = acc[c] / wsum;
			has[o] = 1;
		}
	}
	for (int y = 0; y < h; y++) {
		for (int x = 0; x < w; x++) {
			size_t i = ((size_t)y * w + x) * 4;
			size_t o = (size_t)(y / cell) * ncw + (x / cell);
			for (int c = 0; c < 3; c++) out[i + c] = has[o] ? col[o * 3 + c] : in[i + c];
			out[i + 3] = in[i + 3];
			if (shine01 > 0.0f) {
				float lit = (float)x * lx + (float)y * ly;
				float band = 0.5f + 0.5f * sinf(lit * 0.06f + m45_luma(in + i) * 2.0f);
				float add = shine01 * 0.30f * band * band * m45_luma(in + i);
				for (int c = 0; c < 3; c++) out[i + c] = m45_clamp(out[i + c] + add, 0.0f, 1.0f);
			}
		}
	}
	xfree(has); xfree(col);
}

/* ---------------------------------------------------------------- Diffuse */

/* A random (or directional) displacement of at most `radius` px; the modes keep the darker or
 * lighter of the two, as Photoshop's Darken Only / Lighten Only do. */
void filter_diffuse_rgba(const float *in, float *out, int w, int h, int mode, float radius, float angle_deg) {
	int r = m45_clampi((int)lroundf(radius), 1, 64);
	float ax = cosf(angle_deg * 0.0174532925f), ay = sinf(angle_deg * 0.0174532925f);
	unsigned seed = 0x9e3779b9u;
	for (int y = 0; y < h; y++) {
		for (int x = 0; x < w; x++) {
			size_t i = ((size_t)y * w + x) * 4;
			seed = seed * 1664525u + 1013904223u;
			float n1 = (float)((seed >> 8) & 0xffff) / 65535.0f;
			seed = seed * 1664525u + 1013904223u;
			float n2 = (float)((seed >> 8) & 0xffff) / 65535.0f;
			float dx, dy;
			if (mode == 3) { /* Anisotropic: along the direction only */
				float t = (n1 - 0.5f) * 2.0f * (float)r;
				dx = ax * t; dy = ay * t;
			} else {
				dx = (n1 - 0.5f) * 2.0f * (float)r;
				dy = (n2 - 0.5f) * 2.0f * (float)r;
			}
			float sx = m45_clamp((float)x + dx, 0.0f, (float)(w - 1));
			float sy = m45_clamp((float)y + dy, 0.0f, (float)(h - 1));
			float q[4];
			m45_sample(in, w, h, sx, sy, q);
			for (int c = 0; c < 3; c++) {
				if (mode == 1) out[i + c] = fminf(in[i + c], q[c]);
				else if (mode == 2) out[i + c] = fmaxf(in[i + c], q[c]);
				else out[i + c] = q[c];
			}
			out[i + 3] = in[i + 3];
		}
	}
}

/* ---------------------------------------------------------------- Extrude / Tiles */

/* Blocks of `size` px are pushed by their own brightness along `angle`; solid faces fill the
 * block, masks drop the cubes that run off the canvas. */
void filter_extrude_rgba(const float *in, float *out, int w, int h, float size, int type,
	int depth, bool solid, bool mask) {
	int s = m45_clampi((int)lroundf(size), 2, 200);
	float depth_px = (float)depth * 4.0f;
	for (int y = 0; y < h; y++) {
		for (int x = 0; x < w; x++) {
			int bx = (x / s) * s, by = (y / s) * s;
			int cx = bx + s / 2, cy = by + s / 2;
			if (cx >= w) cx = w - 1;
			if (cy >= h) cy = h - 1;
			const float *c0 = in + ((size_t)cy * w + cx) * 4;
			float l = m45_luma(c0);
			float push = type == 0 ? (0.5f - l) * depth_px : l * depth_px * 0.5f; /* Pyramid / Blocks */
			int sx = cx, sy = cy;
			if (type == 0) { sy = m45_clampi((int)lroundf((float)cy + push), 0, h - 1); }
			else { sx = m45_clampi((int)lroundf((float)cx - push), 0, w - 1); }
			bool off = bx + s > w || by + s > h;
			if (mask && off) { out[((size_t)y * w + x) * 4 + 3] = in[((size_t)y * w + x) * 4 + 3]; for (int c = 0; c < 3; c++) out[((size_t)y * w + x) * 4 + c] = 0.0f; continue; }
			const float *src = in + ((size_t)sy * w + sx) * 4;
			size_t i = ((size_t)y * w + x) * 4;
			for (int c = 0; c < 3; c++) {
				float v = solid ? c0[c] : src[c];
				if (type == 0) v *= 1.0f + push * 0.004f;
				out[i + c] = m45_clamp(v, 0.0f, 1.0f);
			}
			out[i + 3] = src[3];
		}
	}
}

/* The picture is cut into `size` px tiles and each tile is moved by a random offset of at most
 * max_offset; the gaps take the chosen fill or stay blank. */
void filter_tiles_rgba(const float *in, float *out, int w, int h, float size, int max_offset,
	int fill_mode, bool fill_blank, const float fg[4], const float bg[4]) {
	int s = m45_clampi((int)lroundf(size), 2, 200);
	int mo = m45_clampi(max_offset, 0, 1000);
	unsigned seed = 0x1234567u;
	for (int y = 0; y < h; y++) {
		for (int x = 0; x < w; x++) {
			int tx = x / s, ty = y / s;
			seed = (unsigned)(tx * 73856093 ^ ty * 19349663) * 2654435761u;
			float n1 = (float)((seed >> 8) & 0xffff) / 65535.0f;
			seed = seed * 1664525u + 1013904223u;
			float n2 = (float)((seed >> 8) & 0xffff) / 65535.0f;
			int dx = (int)lroundf((n1 - 0.5f) * 2.0f * (float)mo);
			int dy = (int)lroundf((n2 - 0.5f) * 2.0f * (float)mo);
			int sx = x - dx, sy = y - dy;
			size_t i = ((size_t)y * w + x) * 4;
			if (sx < 0 || sy < 0 || sx >= w || sy >= h) {
				if (!fill_blank) continue;
				const float *f = fill_mode == 1 ? fg : bg;
				if (fill_mode == 2) { f = fg; }
				if (fill_mode == 3) { /* Inverse Image: the pixel opposite */
					int ix = m45_clampi(w - 1 - x, 0, w - 1), iy = m45_clampi(h - 1 - y, 0, h - 1);
					memcpy(out + i, in + ((size_t)iy * w + ix) * 4, 4 * sizeof(float));
					continue;
				}
				for (int c = 0; c < 4; c++) out[i + c] = f[c];
				continue;
			}
			memcpy(out + i, in + ((size_t)sy * w + sx) * 4, 4 * sizeof(float));
		}
	}
}

/* ---------------------------------------------------------------- Trace Contour */

/* Where the luma crosses `level`, one thin line is drawn; the lower/upper pair keeps a small dead
 * zone so a noisy edge gives one line, not three. Output is white with black contours. */
void filter_trace_contour_rgba(const float *in, float *out, int w, int h, int level, int lower, int upper) {
	float lv = (float)m45_clampi(level, 0, 255) / 255.0f;
	float lo = lv - (float)m45_clampi(lower, 0, 255) / 255.0f;
	float hi = lv + (float)m45_clampi(upper, 0, 255) / 255.0f;
	for (int y = 0; y < h; y++) {
		for (int x = 0; x < w; x++) {
			size_t i = ((size_t)y * w + x) * 4;
			float here = m45_luma(in + i);
			float right = x + 1 < w ? m45_luma(in + (i + 4)) : here;
			float down = y + 1 < h ? m45_luma(in + ((size_t)w) * 4) : here;
			bool edge = (fabsf(here - right) > (hi - lo) * 0.25f && ((here < lv) != (right < lv))) ||
				(fabsf(here - down) > (hi - lo) * 0.25f && ((here < lv) != (down < lv)));
			float v = edge ? 0.0f : 1.0f;
			out[i] = out[i + 1] = out[i + 2] = v;
			out[i + 3] = 1.0f;
		}
	}
}

/* ---------------------------------------------------------------- Blur Gallery */

/* The radius grows with the distance from the focus: pin (Field), ellipse (Iris), band
 * (Tilt-Shift), centre (Spin) or the straight path (Path). This is a disc average, not a true
 * bokeh: highlights do not become polygons. That is the approximation the dialogs name. */
void filter_blur_gallery_rgba(const float *in, float *out, int w, int h, int kind, float amount,
	float cx, float cy, float rx, float ry, float angle_deg, float feather) {
	float amt = m45_clamp(amount, 0.0f, 200.0f);
	if (amt <= 0.01f) { memcpy(out, in, (size_t)w * h * 4 * sizeof(float)); return; }
	float maxr = amt * 0.5f;
	float ca = cosf(-angle_deg * 0.0174532925f), sa = sinf(-angle_deg * 0.0174532925f);
	float fcx = cx * (float)w, fcy = cy * (float)h;
	float erx = fmaxf(rx * (float)w, 4.0f), ery = fmaxf(ry * (float)h, 4.0f);
	float fp = m45_clamp(feather, 0.0f, 1.0f) * 0.9f + 0.1f;
	for (int y = 0; y < h; y++) {
		for (int x = 0; x < w; x++) {
			size_t i = ((size_t)y * w + x) * 4;
			float px = (float)x - fcx, py = (float)y - fcy;
			float t;
			if (kind == 1) { /* Iris: 0 inside the ellipse, 1 outside */
				float ex = (px * ca - py * sa) / erx, ey = (px * sa + py * ca) / ery;
				float d = sqrtf(ex * ex + ey * ey);
				t = m45_clamp((d - 1.0f) / fp, 0.0f, 1.0f);
			} else if (kind == 2) { /* Tilt-Shift: a band along the angle */
				float band = (px * sa + py * ca) / fmaxf(erx, 1.0f);
				t = m45_clamp((fabsf(band) - fp) / fmaxf(1.0f - fp, 0.05f), 0.0f, 1.0f);
			} else { /* Field, Path, Spin: distance from the point, flat inside the focus */
				float d = sqrtf(px * px + py * py) / fmaxf(erx, 1.0f);
				t = m45_clamp((d - fp) / fmaxf(1.0f - fp, 0.05f), 0.0f, 1.0f);
			}
			float r = maxr * t;
			if (r < 0.75f) { memcpy(out + i, in + i, 4 * sizeof(float)); continue; }
			float acc[4] = { 0, 0, 0, 0 };
			int steps = 12;
			for (int k = 0; k < steps; k++) {
				float a = (float)k * 6.2831853f / (float)steps;
				float q[4];
				float sx = (float)x + cosf(a) * r, sy = (float)y + sinf(a) * r;
				if (kind == 4) { /* Spin: samples sweep around the focus, not around a disc */
					float ang = amt * 0.0025f * t;
					float dx = (float)x - fcx, dy = (float)y - fcy;
					float nx = dx * cosf(ang) - dy * sinf(ang), ny = dx * sinf(ang) + dy * cosf(ang);
					sx = fcx + nx; sy = fcy + ny;
				} else if (kind == 3) { /* Path: a straight run along the angle, length 2r */
					float u = ((float)k / (float)(steps - 1) - 0.5f) * 2.0f * r;
					sx = (float)x + ca * u; sy = (float)y + sa * u;
				}
				m45_sample(in, w, h, sx, sy, q);
				for (int c = 0; c < 4; c++) acc[c] += q[c];
			}
			for (int c = 0; c < 4; c++) out[i + c] = acc[c] / (float)steps;
		}
	}
}

/* ---------------------------------------------------------------- Lighting Effects */

/* A spot, point or infinite light with a colour and intensity, added over an ambient level. */
void filter_lighting_effects_rgba(const float *in, float *out, int w, int h, int kind,
	const float rgb[3], float intensity, float cx, float cy, float radius, float ambient) {
	float lx = cx * (float)w, ly = cy * (float)h;
	float rad = fmaxf(radius * (float)imax(w, h), 8.0f);
	float inten = m45_clamp(intensity, 0.0f, 200.0f) * 0.01f;
	float amb = m45_clamp(ambient, 0.0f, 100.0f) * 0.01f;
	for (int y = 0; y < h; y++) {
		for (int x = 0; x < w; x++) {
			size_t i = ((size_t)y * w + x) * 4;
			float dx = (float)x - lx, dy = (float)y - ly;
			float d = sqrtf(dx * dx + dy * dy);
			float fall = kind == 2 ? 1.0f : m45_clamp(1.0f - d / rad, 0.0f, 1.0f);
			if (kind == 0) fall *= fall; /* spot: a tighter falloff than the point light */
			float lamp = fall * inten;
			float k = 0.5f + 0.5f * (amb + lamp);
			for (int c = 0; c < 3; c++) {
				float v = in[i + c] * k + rgb[c] * lamp * 0.30f;
				out[i + c] = m45_clamp(v, 0.0f, 1.0f);
			}
			out[i + 3] = in[i + 3];
		}
	}
}

/* ---------------------------------------------------------------- Content-Aware Fill */

/* Fills the masked pixels from the pixels around them by solving Laplace's equation inside the
 * mask (Gauss-Seidel sweeps from the boundary inwards). It removes an object smoothly; it does
 * not invent texture, which is the documented approximation. Returns filled pixel count. */
int filter_inpaint_mask(const float *in, float *out, int w, int h, const uint8_t *mask, int sweeps) {
	memcpy(out, in, (size_t)w * h * 4 * sizeof(float));
	uint8_t *fixed = xcalloc((size_t)w * h, 1);
	for (size_t i = 0; i < (size_t)w * h; i++) fixed[i] = mask[i] ? 0 : 1;
	int inside = 0;
	for (size_t i = 0; i < (size_t)w * h; i++) inside += mask[i] != 0;
	if (inside == 0) { xfree(fixed); return 0; }
	for (int s = 0; s < sweeps; s++) {
		for (int y = 0; y < h; y++) {
			for (int x = 0; x < w; x++) {
				size_t i = (size_t)y * w + x;
				if (fixed[i]) continue;
				float acc[4] = { 0, 0, 0, 0 };
				int n = 0;
				const int ox[4] = { -1, 1, 0, 0 }, oy[4] = { 0, 0, -1, 1 };
				for (int k = 0; k < 4; k++) {
					int xx = x + ox[k], yy = y + oy[k];
					if ((unsigned)xx >= (unsigned)w || (unsigned)yy >= (unsigned)h) continue;
					size_t j = (size_t)yy * w + xx;
					for (int c = 0; c < 4; c++) acc[c] += out[j * 4 + c];
					n++;
				}
				if (n > 0) for (int c = 0; c < 4; c++) out[i * 4 + c] = acc[c] / (float)n;
			}
		}
	}
	xfree(fixed);
	return inside;
}
