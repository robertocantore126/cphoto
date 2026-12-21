/* Filters whose pixel is a few samples of the picture at computed places (Radial Blur here, Twirl and
 * the other distortions in filters_distort.c), worked out one tile at a time (filters.h). */
#define PC_MEM_TAG MEM_SCRATCH
#include "filters.h"
#include <math.h>
#include <string.h>

#define FEX_PI 3.14159265358979323846f

void filter_distort_tile(const FilterExParams *p, const FilterPass *f);
void filter_distort_reach(const FilterExParams *p, const FilterPass *f, int step, float box[4]);
void filter_radial_rows(const FilterExParams *p, const FilterPass *f, int bw, int bh, int bx0, int by0, int y0, int y1);

static void sample_premul_clamped(const float *buf, int stride, int w, int h, float fx, float fy, float out[4]) {
	float sx = fx - 0.5f, sy = fy - 0.5f;
	int x0 = (int)floorf(sx), y0 = (int)floorf(sy);
	float tx = sx - (float)x0, ty = sy - (float)y0;
	float w00 = (1.0f - tx) * (1.0f - ty), w10 = tx * (1.0f - ty), w01 = (1.0f - tx) * ty, w11 = tx * ty;
	int xs[2] = { iclamp(x0, 0, w - 1), iclamp(x0 + 1, 0, w - 1) };
	int ys[2] = { iclamp(y0, 0, h - 1), iclamp(y0 + 1, 0, h - 1) };
	const float *p00 = buf + ((ptrdiff_t)ys[0] * stride + xs[0]) * 4;
	const float *p10 = buf + ((ptrdiff_t)ys[0] * stride + xs[1]) * 4;
	const float *p01 = buf + ((ptrdiff_t)ys[1] * stride + xs[0]) * 4;
	const float *p11 = buf + ((ptrdiff_t)ys[1] * stride + xs[1]) * 4;
	float a00 = p00[3] * w00, a10 = p10[3] * w10, a01 = p01[3] * w01, a11 = p11[3] * w11;
	out[0] = p00[0] * a00 + p10[0] * a10 + p01[0] * a01 + p11[0] * a11;
	out[1] = p00[1] * a00 + p10[1] * a10 + p01[1] * a01 + p11[1] * a11;
	out[2] = p00[2] * a00 + p10[2] * a10 + p01[2] * a01 + p11[2] * a11;
	out[3] = a00 + a10 + a01 + a11;
}

enum { RADIAL_MAX = 96 };

/* The turn of each of a pixel's n + 1 samples depends on n only: worked out once per n. */
typedef struct { float sn[RADIAL_MAX + 1][RADIAL_MAX + 1], cs[RADIAL_MAX + 1][RADIAL_MAX + 1]; bool have[RADIAL_MAX + 1]; } Turns;

static void turns_for(Turns *t, int n, float amt) {
	for (int i = 0; i <= n; i++) {
		float u = (float)i / (float)n, a = (u - 0.5f) * amt * (FEX_PI / 180.0f);
		t->sn[n][i] = sinf(a); t->cs[n][i] = cosf(a);
	}
	t->have[n] = true;
}

void filter_radial_rows(const FilterExParams *p, const FilterPass *f, int bw, int bh, int bx0, int by0, int y0, int y1) {
	float amt = fclamp(p->base.amount, 0.0f, 100.0f);
	float cx = (float)bx0 + (float)bw * p->cx - (float)f->x0;
	float cy = (float)by0 + (float)bh * p->cy - (float)f->y0;
	int max_n = p->quality == 0 ? 16 : p->quality == 2 ? RADIAL_MAX : 40;
	int xa = f->out_stride ? f->rx : 0, xb = f->out_stride ? f->rx + f->rw : f->w;
	int in_stride = f->in_stride ? f->in_stride : f->w, out_stride = f->out_stride ? f->out_stride : f->w;
	Turns *tr = p->mode == 0 ? xcalloc(1, sizeof *tr) : NULL;
	for (int y = y0; y < y1; y++) {
		for (int x = xa; x < xb; x++) {
			float fx = (float)x + 0.5f - cx, fy = (float)y + 0.5f - cy;
			float r = sqrtf(fx * fx + fy * fy);
			float path = p->mode == 0 ? (amt * FEX_PI / 180.0f) * r : (amt / 200.0f) * r;
			int n = iclamp((int)ceilf(path), 1, max_n);
			if (tr && !tr->have[n]) turns_for(tr, n, amt);
			float acc[4] = { 0, 0, 0, 0 };
			for (int i = 0; i <= n; i++) {
				float sx, sy, s[4];
				if (tr) {
					float sn = tr->sn[n][i], cs = tr->cs[n][i];
					sx = cx + fx * cs - fy * sn; sy = cy + fx * sn + fy * cs;
				} else {
					float sc = 1.0f - (float)i / (float)n * (amt / 200.0f);
					sx = cx + fx * sc; sy = cy + fy * sc;
				}
				sample_premul_clamped(f->in, in_stride, f->w, f->h, sx, sy, s);
				acc[0] += s[0]; acc[1] += s[1]; acc[2] += s[2]; acc[3] += s[3];
			}
			float inv = 1.0f / (float)(n + 1), a = acc[3] * inv;
			float *d = f->out + ((ptrdiff_t)y * out_stride + x) * 4;
			if (a > 1e-6f) { d[0] = (acc[0] * inv) / a; d[1] = (acc[1] * inv) / a; d[2] = (acc[2] * inv) / a; }
			else d[0] = d[1] = d[2] = 0.0f;
			d[3] = a;
		}
	}
	xfree(tr);
}

/* A tile turned by t is inside its turned corners; between two of the 65 angles tried a corner bulges
 * out by at most r (dt / 2)^2 / 2. */
static void radial_reach(const FilterExParams *p, const FilterPass *f, float box[4]) {
	float amt = fclamp(p->base.amount, 0.0f, 100.0f), cx = (float)f->w * p->cx, cy = (float)f->h * p->cy, far_r = 0.0f;
	for (int k = 0; k < 4; k++) {
		float fx = (float)(k & 1 ? f->rx + f->rw : f->rx) - cx, fy = (float)(k & 2 ? f->ry + f->rh : f->ry) - cy;
		far_r = fmaxf(far_r, sqrtf(fx * fx + fy * fy));
		for (int i = 0; i <= 64; i++) {
			float u = (float)i / 64.0f, sx, sy;
			if (p->mode == 0) { float t = (u - 0.5f) * amt * (FEX_PI / 180.0f), sn = sinf(t), cs = cosf(t); sx = cx + fx * cs - fy * sn; sy = cy + fx * sn + fy * cs; }
			else { float sc = 1.0f - u * (amt / 200.0f); sx = cx + fx * sc; sy = cy + fy * sc; }
			box[0] = fminf(box[0], sx); box[1] = fminf(box[1], sy); box[2] = fmaxf(box[2], sx); box[3] = fmaxf(box[3], sy);
		}
	}
	float dt = amt * (FEX_PI / 180.0f) / 64.0f, bulge = p->mode == 0 ? far_r * dt * dt / 8.0f + 1.0f : 1.0f;
	box[0] -= bulge; box[1] -= bulge; box[2] += bulge; box[3] += bulge;
}

bool filter_ex_by_position(const FilterExParams *p) {
	switch (p->base.kind) {
	case FILTER_RADIAL_BLUR: case FILTER_PINCH: case FILTER_POLAR: case FILTER_RIPPLE: case FILTER_SHEAR:
	case FILTER_SPHERIZE: case FILTER_TWIRL: case FILTER_WAVE: case FILTER_ZIGZAG: return true;
	default: return false;
	}
}

/* step > 1 tries one pixel in step x step: an estimate. */
Rect filter_ex_reach(const FilterExParams *p, Rect dom, Rect r, int step) {
	FilterPass f = { .w = rect_w(dom), .h = rect_h(dom), .rx = r.x0 - dom.x0, .ry = r.y0 - dom.y0, .rw = rect_w(r), .rh = rect_h(r), .out_stride = rect_w(r) };
	float box[4] = { (float)f.rx, (float)f.ry, (float)(f.rx + f.rw), (float)(f.ry + f.rh) };
	if (p->base.kind == FILTER_RADIAL_BLUR) radial_reach(p, &f, box);
	else filter_distort_reach(p, &f, imax(step, 1), box);
	/* clamped samples read the border; two pixels more for the bilinear neighbours */
	int x0 = iclamp((int)floorf(fmaxf(box[0], -8.0f)) - 2, 0, f.w - 1), y0 = iclamp((int)floorf(fmaxf(box[1], -8.0f)) - 2, 0, f.h - 1);
	int x1 = iclamp((int)ceilf(fminf(box[2], (float)f.w + 8.0f)) + 3, x0 + 1, f.w), y1 = iclamp((int)ceilf(fminf(box[3], (float)f.h + 8.0f)) + 3, y0 + 1, f.h);
	return rect_make(dom.x0 + x0, dom.y0 + y0, dom.x0 + x1, dom.y0 + y1);
}

/* The coordinates are relative to dom, as when it is one buffer: the same arithmetic, bit for bit. */
void filter_ex_tile(const FilterExParams *p, Rect dom, Rect r, const float *in, Rect window, float *out) {
	int iw = rect_w(window), ow = rect_w(r);
	FilterPass f = { .w = rect_w(dom), .h = rect_h(dom), .rx = r.x0 - dom.x0, .ry = r.y0 - dom.y0, .rw = ow, .rh = rect_h(r), .in_stride = iw, .out_stride = ow };
	f.in = in - ((ptrdiff_t)(window.y0 - dom.y0) * iw + (window.x0 - dom.x0)) * 4;
	f.out = out - ((ptrdiff_t)f.ry * ow + f.rx) * 4;
	if (p->base.kind == FILTER_RADIAL_BLUR) filter_radial_rows(p, &f, f.w, f.h, 0, 0, f.ry, f.ry + f.rh);
	else filter_distort_tile(p, &f);
}
