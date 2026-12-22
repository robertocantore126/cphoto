/* The brush tip: its shape, and the coverage one dab adds to the pixels of one tile (paint_int.h). */
#define PC_MEM_TAG MEM_STROKE
#include "paint_int.h"
#include "paint_simd.h"
#include "job.h"
#include <emmintrin.h>

static const float TIP_SHAPE[11][2] = {
	{ 0.00f, 0.664f }, { 0.14f, 0.58f }, { 0.28f, 0.50f }, { 0.40f, 0.44f }, { 0.52f, 0.36f }, { 0.63f, 0.29f },
	{ 0.70f, 0.24f }, { 0.78f, 0.19f }, { 0.84f, 0.15f }, { 0.89f, 0.11f }, { 1.00f, 0.0f },
};
#define TIP_EDGE_PX 1.2f
#define SMALL_TIP_RADIUS 3.0f
static const float SUBPIXEL[4] = { -0.375f, -0.125f, 0.125f, 0.375f };

void tip_shape(float radius, float hardness, float *core, float *shoulder) {
	float h = (isnan(hardness) ? 0.0f : fclamp(hardness, 0.0f, 1.0f)) * 10.0f;
	int i = imin((int)floorf(h), 9);
	float t = h - (float)i;
	float r0 = TIP_SHAPE[i][0] + (TIP_SHAPE[i + 1][0] - TIP_SHAPE[i][0]) * t;
	float s = TIP_SHAPE[i][1] + (TIP_SHAPE[i + 1][1] - TIP_SHAPE[i][1]) * t;
	radius = isfinite(radius) ? fmax2(radius, 0.0f) : 0.0f;
	float edge = fmax2(fmin2(TIP_EDGE_PX, 0.3f * radius), 0.25f);
	*core = fmax2(fmin2(r0 * radius, radius - edge), 0.0f);
	*shoulder = fmax2(fmax2(s * radius, edge), 1e-3f);
}

static inline float soft_exp(float u) {
	float g = fclamp(1.0f - u / 64.0f, 0.0f, 1.0f);
	for (int i = 0; i < 6; i++) g *= g;
	return g;
}

typedef struct { float core, shoulder, reach; } TipProfile;

static inline TipProfile profile_new(float radius, float hardness) {
	TipProfile p;
	tip_shape(radius, hardness, &p.core, &p.shoulder);
	p.reach = p.core + 2.6f * p.shoulder;
	return p;
}
static inline float profile_coverage(TipProfile p, float d) {
	if (isnan(d) || d >= p.reach + 0.5f) return 0.0f;
	if (d <= p.core) return 1.0f;
	float x = (d - p.core) / p.shoulder;
	return soft_exp(x * x);
}

float tip_coverage(float d, float radius, float hardness) { return profile_coverage(profile_new(radius, hardness), d); }

static double grid_cell(double v, double offset) {
	double w = v - offset + 0.5;
	if (fabs(w - round(w)) < 1e-7) w = round(w);
	return floor(w) + offset;
}

void grid_center(double x, double y, float diameter, float *cx, float *cy) {
	long long n = isfinite(diameter) ? (long long)fmax2(roundf(diameter), 1.0f) : 1;
	if (n % 2 == 1) { *cx = (float)grid_cell(x, 0.5); *cy = (float)grid_cell(y, 0.5); }
	else { *cx = (float)round(x); *cy = (float)round(y); }
}

#define TIP_LUT_N 512
#define TIP_LUT_MAX_RATIO 128.0f

typedef struct {
	const StrokeRenderer *s;
	Rect r;
	TipProfile prof;
	const float *lut; /* TIP_LUT_N + 1 entries indexed by (d^2 / reach^2) * TIP_LUT_N; NULL: exact */
	float reach2, inv_reach2_n;
	float cx, cy, radius, ceil_, flow, ca, sa, inv_rnd;
	bool aliased, small, ellip;
} DabJob;

/* The last few tips of this thread: a tile takes the same dabs as its neighbours. */
enum { TIPS = 8 };
static _Thread_local struct { float radius, hardness, reach2, inv; float lut[TIP_LUT_N + 1]; bool used; } t_tip[TIPS];
static _Thread_local int t_tip_next;

static const float *dab_lut_get(TipProfile prof, float radius, float hardness, float *out_r2, float *out_inv) {
	int k = 0;
	while (k < TIPS && !(t_tip[k].used && t_tip[k].radius == radius && t_tip[k].hardness == hardness)) k++;
	if (k == TIPS) {
		k = t_tip_next; t_tip_next = (k + 1) % TIPS;
		float reach = prof.reach + 0.5f;
		t_tip[k].radius = radius; t_tip[k].hardness = hardness;
		t_tip[k].reach2 = reach * reach;
		t_tip[k].inv = t_tip[k].reach2 > 0.0f ? ((float)TIP_LUT_N / t_tip[k].reach2) : 0.0f;
		for (int i = 0; i <= TIP_LUT_N; i++) t_tip[k].lut[i] = profile_coverage(prof, sqrtf((float)i * (1.0f / (float)TIP_LUT_N)) * reach);
		t_tip[k].used = true;
	}
	*out_r2 = t_tip[k].reach2;
	*out_inv = t_tip[k].inv;
	return t_tip[k].lut;
}

static inline float lut_eval_d2(const DabJob *j, float d2) {
	if (!j->lut) return profile_coverage(j->prof, sqrtf(d2));
	if (d2 >= j->reach2 || d2 < 0.0f) return 0.0f;
	float t = d2 * j->inv_reach2_n;
	int i = (int)t;
	if (i >= TIP_LUT_N) return j->lut[TIP_LUT_N];
	return j->lut[i] + (j->lut[i + 1] - j->lut[i]) * (t - (float)i);
}

static inline void cov_accum_span(float *row, int x0, int x1, float v, float ceil_) {
	int x = x0;
	__m128 vc = _mm_set1_ps(ceil_);
	if (v >= 1.0f) {
		for (; x + 4 <= x1; x += 4) _mm_storeu_ps(row + x, _mm_max_ps(_mm_loadu_ps(row + x), vc));
		for (; x < x1; x++) if (row[x] < ceil_) row[x] = ceil_;
		return;
	}
	__m128 vv = _mm_set1_ps(v), vz = _mm_setzero_ps();
	for (; x + 4 <= x1; x += 4) {
		__m128 cur = _mm_loadu_ps(row + x);
		__m128 diff = _mm_max_ps(_mm_sub_ps(vc, cur), vz);
		_mm_storeu_ps(row + x, _mm_add_ps(cur, _mm_mul_ps(vv, diff)));
	}
	for (; x < x1; x++) if (row[x] < ceil_) row[x] += v * (ceil_ - row[x]);
}

static inline void dab_rim_span(const DabJob *j, float *dst, int off, int px0, int px1, float dy2) {
	int px = px0;
	if (!j->lut && px1 - px0 >= 4) {
		__m128 vdy2 = _mm_set1_ps(dy2), vcore = _mm_set1_ps(j->prof.core), vreach = _mm_set1_ps(j->prof.reach + 0.5f);
		__m128 vinv_sh = _mm_set1_ps(1.0f / j->prof.shoulder), vk = _mm_set1_ps(1.0f / 64.0f);
		__m128 vflow = _mm_set1_ps(j->flow), vceil = _mm_set1_ps(j->ceil_), vz = _mm_setzero_ps(), v1 = _mm_set1_ps(1.0f);
		__m128 vstep = _mm_set_ps(3.5f, 2.5f, 1.5f, 0.5f), vcx = _mm_set1_ps(j->cx);
		for (; px + 4 <= px1; px += 4, off += 4) {
			__m128 dx = _mm_sub_ps(_mm_add_ps(_mm_set1_ps((float)px), vstep), vcx);
			__m128 d = _mm_sqrt_ps(_mm_add_ps(_mm_mul_ps(dx, dx), vdy2));
			__m128 x = _mm_mul_ps(_mm_max_ps(_mm_sub_ps(d, vcore), vz), vinv_sh);
			__m128 g = _mm_max_ps(_mm_sub_ps(v1, _mm_mul_ps(_mm_mul_ps(x, x), vk)), vz);
			for (int s = 0; s < 6; s++) g = _mm_mul_ps(g, g);
			g = _mm_and_ps(g, _mm_cmplt_ps(d, vreach));
			__m128 cur = _mm_loadu_ps(dst + off);
			__m128 diff = _mm_max_ps(_mm_sub_ps(vceil, cur), vz);
			_mm_storeu_ps(dst + off, _mm_add_ps(cur, _mm_mul_ps(_mm_mul_ps(g, vflow), diff)));
		}
	}
	if (j->lut && px1 - px0 >= 8 && cpu_has_avx2()) {
		int n = paint_simd_dab_span(dst + off, px1 - px0, j->lut, TIP_LUT_N, (float)px0, j->cx, dy2, j->inv_reach2_n, j->flow, j->ceil_);
		px += n; off += n;
	}
	if (j->lut && px1 - px >= 4) {
		const float *lut = j->lut;
		__m128 vdy2 = _mm_set1_ps(dy2), vinv = _mm_set1_ps(j->inv_reach2_n);
		__m128 vflow = _mm_set1_ps(j->flow), vceil = _mm_set1_ps(j->ceil_), vz = _mm_setzero_ps();
		__m128 vstep = _mm_set_ps(3.5f, 2.5f, 1.5f, 0.5f), vcx = _mm_set1_ps(j->cx);
		for (; px + 4 <= px1; px += 4, off += 4) {
			__m128 dx = _mm_sub_ps(_mm_add_ps(_mm_set1_ps((float)px), vstep), vcx);
			__m128 d2 = _mm_add_ps(_mm_mul_ps(dx, dx), vdy2);
			__m128 vt = _mm_mul_ps(d2, vinv);
			float tf[4]; _mm_storeu_ps(tf, vt);
			float vf[4];
			for (int k = 0; k < 4; k++) {
				float t = tf[k];
				if (t >= (float)TIP_LUT_N || t < 0.0f) { vf[k] = 0.0f; continue; }
				int i = (int)t;
				vf[k] = lut[i] + (lut[i + 1] - lut[i]) * (t - (float)i);
			}
			__m128 vv = _mm_mul_ps(_mm_loadu_ps(vf), vflow);
			__m128 cur = _mm_loadu_ps(dst + off);
			__m128 diff = _mm_max_ps(_mm_sub_ps(vceil, cur), vz);
			_mm_storeu_ps(dst + off, _mm_add_ps(cur, _mm_mul_ps(vv, diff)));
		}
	}
	for (; px < px1; px++, off++) {
		float dx = (float)px + 0.5f - j->cx, v = lut_eval_d2(j, dx * dx + dy2) * j->flow;
		if (v > 0.0f && dst[off] < j->ceil_) dst[off] += v * (j->ceil_ - dst[off]);
	}
}

static void dab_row_fast(const DabJob *j, int py) {
	const StrokeRenderer *s = j->s;
	TipProfile prof = j->prof;
	float reach = prof.reach + 0.5f, reach2 = reach * reach, core2 = prof.core * prof.core;
	float dy = (float)py + 0.5f - j->cy, dy2 = dy * dy;
	if (dy2 >= reach2) return;
	float dx_max = sqrtf(reach2 - dy2);
	int rx0 = imax(j->r.x0, (int)floorf(j->cx - dx_max - 0.5f));
	int rx1 = imin(j->r.x1, (int)ceilf(j->cx + dx_max - 0.5f) + 1);
	if (rx0 >= rx1) return;
	int cx0 = rx0, cx1 = rx0;
	if (prof.core > 0.0f && dy2 < core2) {
		float c_max = sqrtf(core2 - dy2);
		cx0 = imax(rx0, (int)ceilf(j->cx - c_max - 0.5f));
		cx1 = imin(rx1, (int)floorf(j->cx + c_max - 0.5f) + 1);
		if (cx0 > cx1) cx0 = cx1 = rx0;
	}
	int ly = py - s->clip.y0, ty = ly >> 6, row_off = (ly & 63) << 6;
	int lx = rx0 - s->clip.x0, end = rx1 - s->clip.x0;
	float * const *cov_row = &s->cov[ty * s->ctw];
	while (lx < end) {
		int tx = lx >> 6, tile_x0 = tx << 6, x_end = imin(end, tile_x0 + 64);
		float *dst = cov_row[tx] + row_off;
		int px0 = s->clip.x0 + lx, px1 = s->clip.x0 + x_end;
		int a1 = imin(px1, cx0), b0 = imax(px0, cx0), b1 = imin(px1, cx1), c0 = imax(px0, cx1);
		if (px0 < a1) dab_rim_span(j, dst, px0 - s->clip.x0 - tile_x0, px0, a1, dy2);
		if (b0 < b1) cov_accum_span(dst, b0 - s->clip.x0 - tile_x0, b1 - s->clip.x0 - tile_x0, j->flow, j->ceil_);
		if (c0 < px1) dab_rim_span(j, dst, c0 - s->clip.x0 - tile_x0, c0, px1, dy2);
		lx = x_end;
	}
}

static void dab_rows(const DabJob *j) {
	const StrokeRenderer *s = j->s;
	int y0 = j->r.y0, y1 = j->r.y1;
	if (!j->aliased && !j->small && !j->ellip) { for (int py = y0; py < y1; py++) dab_row_fast(j, py); return; }
	for (int py = y0; py < y1; py++) {
		int ly = py - s->clip.y0;
		float * const *cov_row = &s->cov[(ly >> 6) * s->ctw];
		int row_off = (ly & 63) << 6;
		float dy = (float)py + 0.5f - j->cy;
		for (int px = j->r.x0; px < j->r.x1; px++) {
			float v, dx = (float)px + 0.5f - j->cx;
			if (j->aliased) {
				v = (dx * dx + dy * dy <= j->radius * j->radius + 1e-4f || j->radius <= 1.0f) ? 1.0f : 0.0f;
			} else if (j->small) {
				v = 0;
				for (int sy = 0; sy < 4; sy++) for (int sx = 0; sx < 4; sx++) {
					float ddx = dx + SUBPIXEL[sx], ddy = dy + SUBPIXEL[sy];
					float ex = j->ellip ? ddx * j->ca - ddy * j->sa : ddx;
					float ey = j->ellip ? (ddx * j->sa + ddy * j->ca) * j->inv_rnd : ddy;
					v += profile_coverage(j->prof, sqrtf(ex * ex + ey * ey));
				}
				v *= 1.0f / 16.0f;
			} else {
				float ex = dx * j->ca - dy * j->sa, ey = (dx * j->sa + dy * j->ca) * j->inv_rnd;
				v = lut_eval_d2(j, ex * ex + ey * ey);
			}
			if (v <= 0.0f) continue;
			int lx = px - s->clip.x0;
			float *c = &cov_row[lx >> 6][row_off + (lx & 63)];
			if (*c < j->ceil_) *c += (v * j->flow) * (j->ceil_ - *c);
		}
	}
}

/* the table steps reach / 1024 at the rim: on a large hard tip that is as wide as the whole antialiased edge
 * (76/255 off at 5000 px), so those take the formula (<= 0.5/255 below it) */
static bool tip_has_lut(TipProfile p) { return p.reach <= TIP_LUT_MAX_RATIO * p.shoulder; }

void paint_dab_place(PaintDab *d, const BrushSettings *b, double x, double y) {
	if (b->aliased) {
		int n = (int)fmax2(roundf(d->radius * 2.0f), 1.0f);
		grid_center(x, y, (float)n, &d->cx, &d->cy);
		d->r = rect_make((int)floorf(d->cx - n * 0.5f), (int)floorf(d->cy - n * 0.5f), (int)ceilf(d->cx + n * 0.5f), (int)ceilf(d->cy + n * 0.5f));
		d->radius = n * 0.5f;
		return;
	}
	d->cx = (float)x; d->cy = (float)y;
	float reach = profile_new(d->radius, b->hardness).reach + 0.5f;
	d->r = rect_make((int)floorf(d->cx - reach), (int)floorf(d->cy - reach), (int)ceilf(d->cx + reach) + 1, (int)ceilf(d->cy + reach) + 1);
}

static bool disc_meets(float cx, float cy, float lim, Rect r) {
	float nx = fclamp(cx, (float)r.x0, (float)r.x1) - cx, ny = fclamp(cy, (float)r.y0, (float)r.y1) - cy;
	return nx * nx + ny * ny <= lim * lim;
}

/* An ellipse lies inside the disc too, and 4x4 subsamples within 0.53 px of it. */
bool paint_dab_meets(const PaintDab *d, const BrushSettings *b, Rect r) {
	if (rect_is_empty(rect_isect(d->r, r))) return false;
	return b->aliased || disc_meets(d->cx, d->cy, profile_new(d->radius, b->hardness).reach + 1.5f, r);
}

/* The dab seen in the small copy (one pixel in 4 x 4): an edge narrower than a pixel there is widened to one,
 * around the place where the coverage is a half. */
static void job_small(DabJob *j) {
	const float k = 1.0f / MINI_STEP, half = 0.8326f;
	float mid = j->prof.core + half * j->prof.shoulder, sh = fmax2(j->prof.shoulder * k, 0.45f);
	if (sh > j->prof.shoulder * k) j->lut = NULL;
	j->prof.core = fmax2(mid * k - half * sh, 0.0f); j->prof.shoulder = sh; j->prof.reach = j->prof.core + 2.6f * sh;
	j->reach2 *= k * k; j->inv_reach2_n *= (float)(MINI_STEP * MINI_STEP);
	j->cx *= k; j->cy *= k; j->radius *= k; j->small = false;
	j->r = rect_make(j->r.x0 / MINI_STEP - 1, j->r.y0 / MINI_STEP - 1, j->r.x1 / MINI_STEP + 2, j->r.y1 / MINI_STEP + 2);
}

void paint_dab_cover(const StrokeRenderer *s, const PaintDab *d, Rect sub, CovSlab **slabs) {
	DabJob j = { s, d->r, { 0 }, NULL, 0, 0, d->cx, d->cy, d->radius, d->ceil_, d->flow, d->ca, d->sa, d->inv_rnd, s->b.aliased, false, d->ellip };
	if (!j.aliased) {
		j.prof = profile_new(j.radius, s->b.hardness);
		if (tip_has_lut(j.prof)) j.lut = dab_lut_get(j.prof, j.radius, s->b.hardness, &j.reach2, &j.inv_reach2_n);
		j.small = j.radius < SMALL_TIP_RADIUS;
		if (s->mini) job_small(&j);
	}
	j.r = rect_isect(j.r, rect_isect(sub, s->clip));
	if (rect_is_empty(j.r)) return;
	int x0 = (j.r.x0 - s->clip.x0) / COV_TILE, y0 = (j.r.y0 - s->clip.y0) / COV_TILE;
	int x1 = (j.r.x1 - 1 - s->clip.x0) / COV_TILE, y1 = (j.r.y1 - 1 - s->clip.y0) / COV_TILE;
	int miss[16], n = 0;
	for (int ty = y0; ty <= y1; ty++) for (int tx = x0; tx <= x1; tx++) { /* only what the disc reaches: the corners of a big round dab's square cover none */
		int ci = ty * s->ctw + tx;
		if (!s->cov[ci] && (j.aliased || disc_meets(j.cx, j.cy, j.prof.reach + 1.5f, rect_xywh(s->clip.x0 + tx * COV_TILE, s->clip.y0 + ty * COV_TILE, COV_TILE, COV_TILE)))) miss[n++] = ci;
	}
	if (n) {
		CovSlab *sl = xcalloc(1, sizeof *sl + (size_t)n * COV_TILE * COV_TILE * sizeof(float));
		sl->next = *slabs; *slabs = sl;
		for (int k = 0; k < n; k++) s->cov[miss[k]] = sl->v + (size_t)k * COV_TILE * COV_TILE;
	}
	dab_rows(&j);
}

void paint_slabs_free(CovSlab *s) {
	while (s) { CovSlab *n = s->next; xfree(s); s = n; }
}
