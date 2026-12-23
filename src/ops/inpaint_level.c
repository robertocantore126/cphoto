/* The completion's per-level tables and its first guess: port of PhotoCraft
 * crates/algo/src/inpaint/sources.rs (downsample, valid sources, targets, hole bounds and
 * thickness), synthesis.rs's onion peel and inpaint.rs's membrane start. */
#define PC_MEM_TAG MEM_SCRATCH
#include "inpaint.h"
#include "ops.h"
#include "paint.h"
#include <math.h>
#include <string.h>

/* Summed-area table of (px == want) (or != want when neg) over the grid, (w+1)*(h+1). */
static uint32_t *role_integral(int w, int h, const uint8_t *px, uint8_t want, bool neg) {
	uint32_t *s = xcalloc((size_t)(w + 1) * (h + 1), sizeof(uint32_t));
	for (int y = 0; y < h; y++) {
		uint32_t row = 0;
		for (int x = 0; x < w; x++) {
			row += (uint32_t)((px[(size_t)y * w + x] == want) != neg);
			s[(size_t)(y + 1) * (w + 1) + x + 1] = s[(size_t)y * (w + 1) + x + 1] + row;
		}
	}
	return s;
}

static uint32_t window_count(const uint32_t *s, int gw, int gh, int x0, int y0, int x1, int y1) {
	if (x0 < 0) x0 = 0;
	if (y0 < 0) y0 = 0;
	if (x1 > gw) x1 = gw;
	if (y1 > gh) y1 = gh;
	if (x1 <= x0 || y1 <= y0) return 0;
	size_t w1 = (size_t)gw + 1;
	return s[y1 * w1 + x1] + s[y0 * w1 + x0] - s[y0 * w1 + x1] - s[y1 * w1 + x0];
}

/* Valid source centres: the whole 2r+1 patch inside the grid and copyable. */
uint8_t *inpaint_valid_sources(int w, int h, int r, const uint8_t *px, int *count) {
	uint8_t *valid = xcalloc((size_t)w * h, 1);
	int n = 0;
	if (w >= 2 * r + 1 && h >= 2 * r + 1) {
		uint32_t *s = role_integral(w, h, px, IPX_SOURCE, true);
		for (int y = r; y + r < h; y++)
			for (int x = r; x + r < w; x++)
				if (window_count(s, w, h, x - r, y - r, x + r + 1, y + r + 1) == 0) { valid[(size_t)y * w + x] = 1; n++; }
		xfree(s);
	}
	*count = n;
	return valid;
}

/* Per cell of tb: is it a target centre (its patch overlaps the hole)? */
uint8_t *inpaint_targets(int w, int r, const uint8_t *px, IBox hb, IBox tb) {
	int bw = ibox_w(hb), bh = ibox_h(hb), tw = ibox_w(tb);
	uint32_t *s = xcalloc((size_t)(bw + 1) * (bh + 1), sizeof(uint32_t));
	for (int y = 0; y < bh; y++) {
		uint32_t row = 0;
		for (int x = 0; x < bw; x++) {
			row += px[(size_t)(hb.y0 + y) * w + hb.x0 + x] == IPX_HOLE;
			s[(size_t)(y + 1) * (bw + 1) + x + 1] = s[(size_t)y * (bw + 1) + x + 1] + row;
		}
	}
	uint8_t *t = xcalloc(ibox_area(tb) ? ibox_area(tb) : 1, 1);
	for (int y = tb.y0; y < tb.y1; y++)
		for (int x = tb.x0; x < tb.x1; x++)
			t[(size_t)(y - tb.y0) * tw + (x - tb.x0)] =
				window_count(s, bw, bh, x - r - hb.x0, y - r - hb.y0, x + r + 1 - hb.x0, y + r + 1 - hb.y0) > 0;
	xfree(s);
	return t;
}

bool inpaint_hole_bounds(int w, int h, const uint8_t *px, IBox *out) {
	IBox b = { w, h, 0, 0 };
	bool any = false;
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++)
			if (px[(size_t)y * w + x] == IPX_HOLE) {
				any = true;
				if (x < b.x0) b.x0 = x;
				if (y < b.y0) b.y0 = y;
				if (x + 1 > b.x1) b.x1 = x + 1;
				if (y + 1 > b.y1) b.y1 = y + 1;
			}
	*out = b;
	return any;
}

/* Twice the largest distance from a hole pixel to the nearest pixel that is not one (with a ring
 * of non-hole cells around the bounds): a long thin hole is thin however long its bounds. */
int inpaint_hole_thickness(int w, IBox hb, const uint8_t *px) {
	int gw = ibox_w(hb) + 2, gh = ibox_h(hb) + 2;
	float *d = xmalloc((size_t)gw * gh * sizeof(float));
	for (int gy = 0; gy < gh; gy++)
		for (int gx = 0; gx < gw; gx++) {
			bool outside = gx == 0 || gy == 0 || gx > ibox_w(hb) || gy > ibox_h(hb) ||
				px[(size_t)(hb.y0 + gy - 1) * w + hb.x0 + gx - 1] != IPX_HOLE;
			d[(size_t)gy * gw + gx] = outside ? 0.0f : 1e20f;
		}
	edt_2d(d, gw, gh);
	float deepest = 0.0f;
	for (size_t i = 0; i < (size_t)gw * gh; i++) deepest = fmaxf(deepest, d[i]);
	xfree(d);
	return (int)ceilf(2.0f * deepest);
}

/* Half-size level: a cell is a hole if any of its pixels is; else it averages its non-void
 * pixels, and may be copied from only if all of them may. */
void inpaint_downsample(int w, int h, int ch, const float *img, const uint8_t *px, float **oimg, uint8_t **opx) {
	int nw = (w + 1) / 2, nh = (h + 1) / 2;
	float *o = xcalloc((size_t)nw * nh * ch, sizeof(float));
	uint8_t *p = xcalloc((size_t)nw * nh, 1);
	for (int y = 0; y < nh; y++)
		for (int x = 0; x < nw; x++) {
			float *op = o + ((size_t)y * nw + x) * ch, n = 0.0f;
			bool hole = false, all_source = true, any = false;
			for (int k = 0; k < 4; k++) {
				int sx = x * 2 + (k & 1), sy = y * 2 + (k >> 1);
				if (sx >= w || sy >= h) continue;
				size_t si = (size_t)sy * w + sx;
				uint8_t r = px[si];
				if (r == IPX_HOLE) hole = true;
				else if (r == IPX_VOID) all_source = false;
				else {
					any = true;
					all_source &= r == IPX_SOURCE;
					for (int c = 0; c < ch; c++) op[c] += img[si * ch + c];
					n += 1.0f;
				}
			}
			if (n > 0.0f) for (int c = 0; c < ch; c++) op[c] /= n;
			p[(size_t)y * nw + x] = hole ? IPX_HOLE : !any ? IPX_VOID : all_source ? IPX_SOURCE : IPX_KNOWN;
		}
	*oimg = o;
	*opx = p;
}

typedef struct {
	int w, h, ch, r, nsrc;
	const float *img;
	const uint8_t *known;
	const int *src, *took, *index;
	const int *front;
	float *vals;
	int *picks;
} PeelJob;

/* source j's sum of squares over the known offsets, given up (INFINITY) once e/n exceeds lim */
static float known_sse(const PeelJob *j, const int64_t *offs, const float *tv, int n, int64_t base, float lim_sum) {
	float e = 0.0f;
	for (int i = 0; i < n; i++) {
		const float *s = j->img + (size_t)(base + offs[i]) * j->ch, *t = tv + (size_t)i * j->ch;
		for (int c = 0; c < j->ch; c++) { float d = t[c] - s[c]; e += d * d; }
		if (e > lim_sum) return INFINITY;
	}
	return e;
}

static void peel_consider(const PeelJob *j, const int64_t *offs, const float *tv, int n, int k, float *bv, int *bj) {
	if (k < 0 || k >= j->nsrc) return;
	int64_t base = (int64_t)j->src[k * 2 + 1] * j->w + j->src[k * 2];
	float e = known_sse(j, offs, tv, n, base, *bv * (float)n);
	if (!isfinite(e)) return;
	float v = e / (float)n;
	/* the first of equals wins, as in a scan in order */
	if (v < *bv || (v == *bv && k < *bj)) { *bv = v; *bj = k; }
}

static void peel_pixel(void *ctx, int fi) {
	PeelJob *j = ctx;
	int w = j->w, h = j->h, r = j->r, ch = j->ch, i = j->front[fi], x = i % w, y = i / w, side = 2 * r + 1;
	int64_t offs[31 * 31];
	float tv[31 * 31 * 16];
	int n = 0;
	for (int dy = -r; dy <= r; dy++)
		for (int dx = -r; dx <= r; dx++) {
			int tx = x + dx, ty = y + dy;
			if (tx < 0 || ty < 0 || tx >= w || ty >= h || !j->known[(size_t)ty * w + tx]) continue;
			offs[n] = (int64_t)dy * w + dx;
			memcpy(tv + (size_t)n * ch, j->img + ((size_t)ty * w + tx) * ch, sizeof(float) * (size_t)ch);
			n++;
		}
	(void)side;
	float bv = INFINITY;
	int bj = INT32_MAX;
	if (n > 0) {
		/* a close bound early: where the filled neighbours' sources point, else every 16th */
		for (int dy = -1; dy <= 1; dy++)
			for (int dx = -1; dx <= 1; dx++) {
				int qx = x + dx, qy = y + dy;
				if ((dx == 0 && dy == 0) || qx < 0 || qy < 0 || qx >= w || qy >= h) continue;
				int t = j->took[(size_t)qy * w + qx];
				if (t < 0) continue;
				int cx = j->src[t * 2] - dx, cy = j->src[t * 2 + 1] - dy;
				if (cx >= 0 && cy >= 0 && cx < w && cy < h && j->index[(size_t)cy * w + cx] >= 0)
					peel_consider(j, offs, tv, n, j->index[(size_t)cy * w + cx], &bv, &bj);
			}
		if (bj == INT32_MAX)
			for (int k = 0; k < j->nsrc; k += 16) peel_consider(j, offs, tv, n, k, &bv, &bj);
		for (int k = 0; k < j->nsrc; k++) peel_consider(j, offs, tv, n, k, &bv, &bj);
	}
	int sx = 0, sy = 0;
	if (bj != INT32_MAX) { sx = j->src[bj * 2]; sy = j->src[bj * 2 + 1]; }
	memcpy(j->vals + (size_t)fi * ch, j->img + ((size_t)sy * w + sx) * ch, sizeof(float) * (size_t)ch);
	j->picks[fi] = bj == INT32_MAX ? -1 : bj;
}

/* Fills the hole from its edge inwards, one ring at a time: each pixel takes the centre of the
 * source patch that best matches what is already known around it. */
void inpaint_onion_peel(int w, int h, int ch, int r, float *img, const uint8_t *px, IBox hb, const int *src, int nsrc) {
	size_t n = (size_t)w * h;
	uint8_t *known = xmalloc(n);
	int *index = xmalloc(n * sizeof(int)), *took = xmalloc(n * sizeof(int));
	for (size_t i = 0; i < n; i++) { known[i] = px[i] == IPX_KNOWN || px[i] == IPX_SOURCE; index[i] = -1; took[i] = -1; }
	for (int k = 0; k < nsrc; k++) index[(size_t)src[k * 2 + 1] * w + src[k * 2]] = k;
	int *front = xmalloc(ibox_area(hb) * sizeof(int) + sizeof(int));
	float *vals = xmalloc((ibox_area(hb) + 1) * (size_t)ch * sizeof(float));
	int *picks = xmalloc(ibox_area(hb) * sizeof(int) + sizeof(int));
	for (;;) {
		int nf = 0;
		for (int y = hb.y0; y < hb.y1; y++)
			for (int x = hb.x0; x < hb.x1; x++) {
				size_t i = (size_t)y * w + x;
				if (known[i] || px[i] != IPX_HOLE) continue;
				bool edge = false;
				for (int dy = -1; dy <= 1 && !edge; dy++)
					for (int dx = -1; dx <= 1; dx++) {
						int nx = x + dx, ny = y + dy;
						if (nx >= 0 && ny >= 0 && nx < w && ny < h && known[(size_t)ny * w + nx]) { edge = true; break; }
					}
				if (edge) front[nf++] = (int)i;
			}
		if (nf == 0) break;
		PeelJob j = { w, h, ch, r, nsrc, img, known, src, took, index, front, vals, picks };
		par_for(nf, peel_pixel, &j);
		for (int f = 0; f < nf; f++) {
			memcpy(img + (size_t)front[f] * ch, vals + (size_t)f * ch, sizeof(float) * (size_t)ch);
			known[front[f]] = 1;
			took[front[f]] = picks[f];
		}
	}
	xfree(known); xfree(index); xfree(took); xfree(front); xfree(vals); xfree(picks);
}

/* Starts the hole as a membrane over its surroundings, where nothing can be copied. Across a thin
 * hole it starts a patch radius out, past the fringe a selection drawn close to an object leaves. */
void inpaint_membrane_init(int w, int h, int ch, int r, float *img, const uint8_t *px, bool thin) {
	size_t n = (size_t)w * h;
	uint8_t *unknown = xmalloc(n);
	for (size_t i = 0; i < n; i++) unknown[i] = px[i] == IPX_HOLE || px[i] == IPX_VOID;
	if (thin) {
		float *d = xmalloc(n * sizeof(float));
		for (size_t i = 0; i < n; i++) d[i] = px[i] == IPX_HOLE ? 0.0f : 1e20f;
		edt_2d(d, w, h);
		for (size_t i = 0; i < n; i++) unknown[i] |= d[i] <= (float)r;
		xfree(d);
	}
	float *m = xmalloc(n * (size_t)ch * sizeof(float));
	poisson_membrane_fill(w, h, ch, img, unknown, m);
	for (size_t i = 0; i < n; i++)
		if (px[i] == IPX_HOLE) memcpy(img + i * ch, m + i * ch, sizeof(float) * (size_t)ch);
	xfree(m); xfree(unknown);
}
