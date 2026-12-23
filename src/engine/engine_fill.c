/* Fill-layer content geometry and rendering.
 * fill_inv maps document coordinates into the fill's own coordinates. A layer move or Free
 * Transform of a linked Gradient/Pattern fill composes that map with the inverse move; the
 * fill renderer samples through it, so preview and commit show the same pixels.
 * Solid Color content is uniform and never needs geometry. */
#define PC_MEM_TAG MEM_DOC
#include "engine.h"
#include "compose.h"
#include "ops.h"
#include <math.h>
#include <string.h>

void layer_fill_translate(Layer *l, int dx, int dy) {
	if (!l || !layer_fill_content_linked(l) || (!dx && !dy)) return;
	float *m = l->fill_inv;
	m[2] -= m[0] * (float)dx + m[1] * (float)dy;
	m[5] -= m[3] * (float)dx + m[4] * (float)dy;
	m[8] -= m[6] * (float)dx + m[7] * (float)dy;
}

void layer_fill_transform(Layer *l, const Homography *h) {
	if (!l || !layer_fill_content_linked(l) || !h) return;
	Homography cur = { { l->fill_inv[0], l->fill_inv[1], l->fill_inv[2],
	                      l->fill_inv[3], l->fill_inv[4], l->fill_inv[5],
	                      l->fill_inv[6], l->fill_inv[7], l->fill_inv[8] } }, inv;
	if (!homography_inverse(h, &inv)) return;
	Homography r = homography_mul(&cur, &inv);
	for (int i = 0; i < 9; i++) l->fill_inv[i] = (float)r.m[i];
}

/* Free Transform frame of a fill layer: its mask when it has one, otherwise the canvas for a
 * linked Gradient/Pattern fill whose content can move. Solid Color and unlinked fills have no
 * content boundary of their own. */
Rect engine_fill_transform_bounds(const Document *d, const Layer *l) {
	if (!d || !l || l->kind != LAYER_FILL) return rect_make(0, 0, 0, 0);
	if (l->has_mask) {
		Rect mb = surface_content_bounds(&l->mask);
		if (!rect_is_empty(mb)) return mb;
	}
	return layer_fill_content_linked(l) ? doc_bounds(d) : rect_make(0, 0, 0, 0);
}

static void fill_sample_point(const Layer *l, float px, float py, float *qx, float *qy) {
	float sx = px, sy = py;
	if (layer_fill_content_linked(l)) { sx -= (float)l->ox; sy -= (float)l->oy; }
	const float *m = l->fill_inv;
	float w = m[6] * sx + m[7] * sy + m[8];
	if (fabsf(w) < 1e-12f) w = 1e-12f;
	*qx = (m[0] * sx + m[1] * sy + m[2]) / w;
	*qy = (m[3] * sx + m[4] * sy + m[5]) / w;
}

void compose_fill_layer_step(const Layer *l, const Document *d, int x0, int y0, int w, int h, int step, float *src) {
	size_t n = (size_t)w * h;
	if (l->fill_kind == FILL_SOLID) {
		float c[4] = { l->fill_rgb[0], l->fill_rgb[1], l->fill_rgb[2], fclamp(l->fill_rgb[3], 0.0f, 1.0f) };
		for (size_t i = 0; i < n; i++) memcpy(src + i * 4, c, 4 * sizeof(float));
		return;
	}
	if (l->fill_kind == FILL_GRADIENT) {
		Rect b = doc_bounds(d);
		FxGradLut lut;
		op_gradient_lut_build(&l->fill_grad, &lut);
		for (int y = 0; y < h; y++)
			for (int x = 0; x < w; x++) {
				int px = x0 + x * step, py = y0 + y * step;
				float qx, qy;
				fill_sample_point(l, (float)px + 0.5f, (float)py + 0.5f, &qx, &qy);
				float t = op_gradient_t(&l->fill_grad, qx, qy, b);
				float *dst = src + ((size_t)y * w + x) * 4;
				op_gradient_lut_sample(&lut, t, dst);
				if (l->fill_grad.dither) {
					float nv = (dither_noise((int)floorf(qx), (int)floorf(qy)) - 0.5f) / 255.0f;
					for (int c = 0; c < 3; c++) dst[c] = fclamp(dst[c] + nv, 0.0f, 1.0f);
				}
			}
		return;
	}
	uint8_t pbuf[32 * 16 * 4];
	PatternTile pat = { 0, 0, pbuf };
	op_pattern_builtin_tile((PatternKind)l->fill_pat_kind, l->fill_pat_fg, l->fill_pat_bg, pbuf, &pat.w, &pat.h);
	float inv_s = 1.0f / fmax2(l->fill_pat_scale, 0.05f);
	float rad = -l->fill_pat_angle * 0.0174532925f, cs = cosf(rad), sn = sinf(rad);
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++) {
			float qx, qy;
			fill_sample_point(l, (float)(x0 + x * step), (float)(y0 + y * step), &qx, &qy);
			op_pattern_sample(&pat, (qx * cs - qy * sn) * inv_s, (qx * sn + qy * cs) * inv_s, src + ((size_t)y * w + x) * 4);
		}
}

void compose_fill_layer(const Layer *l, const Document *d, Rect dr, float *src) {
	compose_fill_layer_step(l, d, dr.x0, dr.y0, rect_w(dr), rect_h(dr), 1, src);
}
