/* The per-level PatchMatch / EM state of the completion: port of PhotoCraft
 * crates/algo/src/inpaint/solver.rs (patch distances with and without colour adaptation, one
 * PatchMatch pass in bands of rows, the similarity-weighted vote). The moments PhotoCraft caches
 * for full patches are recomputed here: the same sums, without the tables. */
#define PC_MEM_TAG MEM_SCRATCH
#include "inpaint.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define MOM_CH 8
#define FLAT 0.02f

/* gain and bias of one channel for target (st, stt) and source (ss, sss) moments over n samples */
static void fit(InpaintAdapt a, float n, float st, float stt, float ss, float sss, float *og, float *ob) {
	float mt = st / n, ms = ss / n;
	float vt = fmaxf(stt / n - mt * mt, 0.0f), vs = fmaxf(sss / n - ms * ms, 0.0f);
	float g = vs > 1e-10f ? sqrtf(vt / vs) : 1.0f;
	float lo = a.gain_lo, hi = a.gain_hi;
	/* nearly flat patches of about the same colour: match the mean first */
	if (fmaxf(vt, vs) < FLAT * FLAT && fabsf(mt - ms) <= a.bias && ms > 1e-6f) {
		float glo = (mt - a.bias) / ms, ghi = (mt + a.bias) / ms;
		if (fmaxf(glo, lo) <= fminf(ghi, hi)) { lo = fmaxf(glo, lo); hi = fminf(ghi, hi); }
	}
	g = g < lo ? lo : g > hi ? hi : g;
	float b = mt - g * ms;
	*og = g;
	*ob = b < -a.bias ? -a.bias : b > a.bias ? a.bias : b;
}

void isolver_prepare(ISolver *s) {
	int w = s->w, h = s->h, r = s->r, tw = ibox_w(s->tb);
	s->full = xcalloc(ibox_area(s->tb) ? ibox_area(s->tb) : 1, 1);
	for (int y = s->tb.y0; y < s->tb.y1; y++) {
		if (y < r || y + r >= h) continue;
		for (int x = s->tb.x0; x < s->tb.x1; x++) {
			if (x < r || x + r >= w) continue;
			bool ok = true;
			for (int yy = y - r; yy <= y + r && ok; yy++)
				for (int xx = x - r; xx <= x + r; xx++)
					if (s->px[(size_t)yy * w + xx] == IPX_VOID) { ok = false; break; }
			s->full[(size_t)(y - s->tb.y0) * tw + (x - s->tb.x0)] = ok;
		}
	}
}

static float dist_clipped(const ISolver *s, int tx0, int ty0, int sx0, int sy0, float cutoff) {
	int w = s->w, h = s->h, ch = s->ch, r = s->r;
	float full = (float)((2 * r + 1) * (2 * r + 1)) * (float)ch, sum = 0.0f;
	size_t n = 0;
	for (int dy = -r; dy <= r; dy++) {
		int ty = ty0 + dy;
		if (ty < 0 || ty >= h) continue;
		int sy = sy0 + dy;
		for (int dx = -r; dx <= r; dx++) {
			int tx = tx0 + dx;
			if (tx < 0 || tx >= w || s->px[(size_t)ty * w + tx] == IPX_VOID) continue;
			const float *tp = s->img + ((size_t)ty * w + tx) * ch, *sp = s->img + ((size_t)sy * w + sx0 + dx) * ch;
			for (int c = 0; c < ch; c++) { float d = tp[c] - sp[c]; sum += d * d; }
			n += (size_t)ch;
		}
		if (sum > cutoff * full) return INFINITY;
	}
	return n == 0 ? INFINITY : sum / (float)n;
}

static float dist_full(const ISolver *s, int tx, int ty, int sx, int sy, float cutoff) {
	int w = s->w, ch = s->ch, r = s->r, side = 2 * r + 1;
	float limit = cutoff * (float)(side * side) * (float)ch, sum = 0.0f;
	for (int dy = -r; dy <= r; dy++) {
		const float *tp = s->img + ((size_t)(ty + dy) * w + (tx - r)) * ch;
		const float *sp = s->img + ((size_t)(sy + dy) * w + (sx - r)) * ch;
		for (int i = 0; i < side; i++, tp += ch, sp += ch) {
			for (int c = 0; c < ch; c++) { float d = tp[c] - sp[c]; sum += d * d; }
			if (sum > limit) return INFINITY;
		}
	}
	return sum / (float)(side * side * ch);
}

/* per channel [St, Stt, Ss, Sss, Sts] of target (tx, ty) and source (sx, sy); the sample count */
static int moments(const ISolver *s, int tx0, int ty0, int sx0, int sy0, float m[][5], int nch) {
	int w = s->w, h = s->h, ch = s->ch, r = s->r, n = 0;
	memset(m, 0, sizeof(float) * 5 * (size_t)nch);
	for (int dy = -r; dy <= r; dy++) {
		int ty = ty0 + dy;
		if (ty < 0 || ty >= h) continue;
		int sy = sy0 + dy;
		for (int dx = -r; dx <= r; dx++) {
			int tx = tx0 + dx;
			if (tx < 0 || tx >= w || s->px[(size_t)ty * w + tx] == IPX_VOID) continue;
			const float *tp = s->img + ((size_t)ty * w + tx) * ch, *sp = s->img + ((size_t)sy * w + sx0 + dx) * ch;
			for (int c = 0; c < nch; c++) {
				float a = tp[c], b = sp[c];
				m[c][0] += a; m[c][1] += a * a; m[c][2] += b; m[c][3] += b * b; m[c][4] += a * b;
			}
			n++;
		}
	}
	return n;
}

static float adapted_cost(InpaintAdapt a, float nf, float m[][5], int nch) {
	float sum = 0.0f;
	for (int c = 0; c < nch; c++) {
		float g, b;
		fit(a, nf, m[c][0], m[c][1], m[c][2], m[c][3], &g, &b);
		sum += m[c][1] + g * g * m[c][3] + nf * b * b - 2.0f * g * m[c][4] - 2.0f * b * m[c][0] + 2.0f * g * b * m[c][2];
	}
	return fmaxf(sum, 0.0f) / (nf * (float)nch);
}

float isolver_dist(const ISolver *s, int tx, int ty, int k, int sx, int sy, float cutoff) {
	if (s->adapted) {
		float m[MOM_CH][5];
		int nch = s->ch < MOM_CH ? s->ch : MOM_CH;
		int n = moments(s, tx, ty, sx, sy, m, nch);
		return n == 0 ? INFINITY : adapted_cost(s->adapt, (float)n, m, nch);
	}
	return s->full[k] ? dist_full(s, tx, ty, sx, sy, cutoff) : dist_clipped(s, tx, ty, sx, sy, cutoff);
}

/* gain and bias per channel for the match t -> s (identity without adaptation) */
static void transform(const ISolver *s, int tx, int ty, int sx, int sy, float *gb) {
	float m[MOM_CH][5];
	int nch = s->ch < MOM_CH ? s->ch : MOM_CH;
	int n = moments(s, tx, ty, sx, sy, m, nch);
	for (int c = 0; c < s->ch; c++) {
		if (n == 0 || c >= nch) { gb[c * 2] = 1.0f; gb[c * 2 + 1] = 0.0f; }
		else fit(s->adapt, (float)n, m[c][0], m[c][1], m[c][2], m[c][3], &gb[c * 2], &gb[c * 2 + 1]);
	}
}

/* one PatchMatch step at target t: propagation from the neighbours visited before it, then random
 * search in exponentially shrinking windows around the best */
static void pm_step(const ISolver *s, int tx, int ty, int k, int *best, float *bc, const int *left, const int *up,
	int step, IRng *rng, int radius) {
	if (left) {
		int cx = left[0] + step, cy = left[1];
		if (isolver_valid(s, cx, cy) && (cx != best[0] || cy != best[1])) {
			float d = isolver_dist(s, tx, ty, k, cx, cy, *bc);
			if (d < *bc) { best[0] = cx; best[1] = cy; *bc = d; }
		}
	}
	if (up) {
		int cx = up[0], cy = up[1] + step;
		if (isolver_valid(s, cx, cy) && (cx != best[0] || cy != best[1])) {
			float d = isolver_dist(s, tx, ty, k, cx, cy, *bc);
			if (d < *bc) { best[0] = cx; best[1] = cy; *bc = d; }
		}
	}
	for (int rad = radius; rad >= 1; rad /= 2) {
		int cx = best[0] + irng_range(rng, -rad, rad), cy = best[1] + irng_range(rng, -rad, rad);
		if (isolver_valid(s, cx, cy) && (cx != best[0] || cy != best[1])) {
			float d = isolver_dist(s, tx, ty, k, cx, cy, *bc);
			if (d < *bc) { best[0] = cx; best[1] = cy; *bc = d; }
		}
	}
}

#define PM_BAND 16

typedef struct {
	const ISolver *s;
	int *nnf;
	float *cost;
	int pass, radius, first_band;
	uint64_t seed;
	bool reverse;
} PmJob;

static void pm_band(void *ctx, int bidx) {
	PmJob *j = ctx;
	const ISolver *s = j->s;
	IBox tb = s->tb;
	int tw = ibox_w(tb), bi = j->first_band + bidx;
	int ys = bi * PM_BAND > tb.y0 ? bi * PM_BAND : tb.y0;
	int ye = (bi + 1) * PM_BAND < tb.y1 ? (bi + 1) * PM_BAND : tb.y1;
	int rows = ye - ys, step = j->reverse ? -1 : 1;
	if (rows <= 0) return;
	IRng rng = irng_new(j->seed ^ ((uint64_t)bi * 0x2545F4914F6CDD1Dull) ^ ((uint64_t)j->pass << 40));
	int *nn = j->nnf + (size_t)(ys - tb.y0) * tw * 2;
	float *co = j->cost + (size_t)(ys - tb.y0) * tw;
	for (int ry = 0; ry < rows; ry++) {
		int ly = j->reverse ? rows - 1 - ry : ry, y = ys + ly;
		for (int rx = 0; rx < tw; rx++) {
			int lx = j->reverse ? tw - 1 - rx : rx;
			size_t li = (size_t)ly * tw + lx, k = (size_t)(y - tb.y0) * tw + lx;
			if (!s->targets[k]) continue;
			int nx = lx - step, nly = ly - step;
			const int *left = (nx >= 0 && nx < tw) ? nn + ((size_t)ly * tw + nx) * 2 : NULL;
			const int *up = (nly >= 0 && nly < rows) ? nn + ((size_t)nly * tw + lx) * 2 : NULL;
			pm_step(s, tb.x0 + lx, y, (int)k, nn + li * 2, co + li, left, up, step, &rng, j->radius);
		}
	}
}

/* One PatchMatch pass over the target rows in bands of PM_BAND grid rows, each in raster order
 * (backwards on odd passes), its random numbers seeded by its index; the bands run in parallel. */
void isolver_patchmatch(const ISolver *s, int *nnf, float *cost, int pass, uint64_t seed, int radius) {
	IBox tb = s->tb;
	if (ibox_area(tb) == 0) return;
	PmJob j = { s, nnf, cost, pass, radius, tb.y0 / PM_BAND, seed, pass % 2 == 1 };
	int last = (tb.y1 - 1) / PM_BAND;
	par_for(last - j.first_band + 1, pm_band, &j);
}

typedef struct { const ISolver *s; const int *nnf; float *cost; } CostJob;

static void cost_row(void *ctx, int ty) {
	CostJob *j = ctx;
	const ISolver *s = j->s;
	int tw = ibox_w(s->tb);
	for (int tx = 0; tx < tw; tx++) {
		size_t k = (size_t)ty * tw + tx;
		if (s->targets[k])
			j->cost[k] = isolver_dist(s, s->tb.x0 + tx, s->tb.y0 + ty, (int)k, j->nnf[k * 2], j->nnf[k * 2 + 1], INFINITY);
	}
}

/* every target's match cost (hole pixels change between iterations) */
void isolver_costs(const ISolver *s, const int *nnf, float *cost) {
	CostJob j = { s, nnf, cost };
	par_for(ibox_h(s->tb), cost_row, &j);
}

typedef struct {
	ISolver *s;
	const float *wt;
	const int64_t *src;
	const float *gb;
	float *out;
	uint8_t *got;
} VoteJob;

static void vote_row(void *ctx, int yy) {
	VoteJob *j = ctx;
	const ISolver *s = j->s;
	IBox hb = s->hb, tb = s->tb;
	int w = s->w, h = s->h, ch = s->ch, r = s->r, tw = ibox_w(tb), y = hb.y0 + yy;
	float acc[16];
	for (int x = hb.x0; x < hb.x1; x++) {
		if (s->px[(size_t)y * w + x] != IPX_HOLE) continue;
		memset(acc, 0, sizeof(float) * (size_t)ch);
		float wsum = 0.0f;
		int ty0 = y - r < 0 ? 0 : y - r, ty1 = y + r < h - 1 ? y + r : h - 1;
		int tx0 = x - r < 0 ? 0 : x - r, tx1 = x + r < w - 1 ? x + r : w - 1;
		for (int ty = ty0; ty <= ty1; ty++) {
			int dy = ty - y;
			for (int tx = tx0; tx <= tx1; tx++) {
				size_t k = (size_t)(ty - tb.y0) * tw + (tx - tb.x0);
				float wt = j->wt[k];
				if (wt == 0.0f) continue;
				/* the pixel of the match's patch that lands here */
				const float *sp = s->img + (size_t)(j->src[k] - (int64_t)dy * w - (tx - x)) * ch;
				for (int c = 0; c < ch; c++) {
					float v = j->gb ? j->gb[(k * ch + c) * 2] * sp[c] + j->gb[(k * ch + c) * 2 + 1] : sp[c];
					acc[c] += v * wt;
				}
				wsum += wt;
			}
		}
		if (wsum > 0.0f) {
			float *o = j->out + ((size_t)yy * ibox_w(hb) + (x - hb.x0)) * ch;
			for (int c = 0; c < ch; c++) o[c] = acc[c] / wsum;
			j->got[(size_t)yy * ibox_w(hb) + (x - hb.x0)] = 1;
		}
	}
}

static int cmp_float(const void *a, const void *b) {
	float x = *(const float *)a, y = *(const float *)b;
	return x < y ? -1 : x > y;
}

typedef struct { const ISolver *s; const int *nnf; float *gb; const float *wt; } GbJob;

static void gb_row(void *ctx, int ty) {
	GbJob *j = ctx;
	const ISolver *s = j->s;
	int tw = ibox_w(s->tb);
	for (int tx = 0; tx < tw; tx++) {
		size_t k = (size_t)ty * tw + tx;
		if (j->wt[k] != 0.0f) transform(s, s->tb.x0 + tx, s->tb.y0 + ty, j->nnf[k * 2], j->nnf[k * 2 + 1], j->gb + k * s->ch * 2);
	}
}

/* Re-estimates hole pixels by a similarity-weighted vote of every overlapping patch's match, each
 * copy adjusted by its gain and bias; sigma^2 from the 75th percentile of the match costs. */
void isolver_vote(ISolver *s, const int *nnf, const float *cost) {
	IBox tb = s->tb, hb = s->hb;
	size_t ta = ibox_area(tb), nu = 0;
	float *cs = xmalloc((ta ? ta : 1) * sizeof(float));
	for (size_t k = 0; k < ta; k++) if (s->targets[k] && isfinite(cost[k])) cs[nu++] = cost[k];
	float sigma2 = 1.0f;
	if (nu > 0) {
		qsort(cs, nu, sizeof(float), cmp_float);
		size_t q = nu * 3 / 4 < nu - 1 ? nu * 3 / 4 : nu - 1;
		sigma2 = fmaxf(cs[q], 1e-6f);
	}
	xfree(cs);
	float *wt = xcalloc(ta ? ta : 1, sizeof(float));
	int64_t *src = xcalloc(ta ? ta : 1, sizeof(int64_t));
	for (size_t k = 0; k < ta; k++)
		if (s->targets[k] && isfinite(cost[k])) {
			wt[k] = fmaxf(expf(-cost[k] / (2.0f * sigma2)), 1e-8f);
			src[k] = (int64_t)nnf[k * 2 + 1] * s->w + nnf[k * 2];
		}
	float *gb = NULL;
	if (s->adapted) {
		gb = xmalloc((ta ? ta : 1) * (size_t)s->ch * 2 * sizeof(float));
		GbJob g = { s, nnf, gb, wt };
		par_for(ibox_h(tb), gb_row, &g);
	}
	size_t ha = ibox_area(hb);
	VoteJob j = { s, wt, src, gb, xcalloc((ha ? ha : 1) * (size_t)s->ch, sizeof(float)), xcalloc(ha ? ha : 1, 1) };
	par_for(ibox_h(hb), vote_row, &j);
	for (int yy = 0; yy < ibox_h(hb); yy++)
		for (int xx = 0; xx < ibox_w(hb); xx++) {
			size_t i = (size_t)yy * ibox_w(hb) + xx;
			if (j.got[i])
				memcpy(s->img + ((size_t)(hb.y0 + yy) * s->w + hb.x0 + xx) * s->ch, j.out + i * s->ch, sizeof(float) * (size_t)s->ch);
		}
	xfree(j.out); xfree(j.got); xfree(wt); xfree(src); xfree(gb);
}
