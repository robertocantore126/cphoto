#define PC_MEM_TAG MEM_STROKE
#include "paint.h"
#include "paint_simd.h"
#include "job.h"
#include "trace/trace.h"
#include <emmintrin.h>

void brush_default(BrushSettings *b) {
	memset(b, 0, sizeof *b);
	b->size = 20.0f; b->hardness = 1.0f; b->spacing = 0.1f;
	b->opacity = 1.0f; b->flow = 1.0f; b->color[3] = 1.0f;
	b->mode = BLEND_NORMAL; b->roundness = 1.0f;
	b->blend_softness = 40.0f;
}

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

static void cov_slab_push(StrokeRenderer *s, float *slab) {
	if (s->cov_nslabs >= s->cov_capslabs) {
		int nc = s->cov_capslabs < 16 ? 16 : s->cov_capslabs * 2;
		float **ns = xmalloc((size_t)nc * sizeof(float *));
		if (s->cov_nslabs > 0) memcpy(ns, s->cov_slabs, (size_t)s->cov_nslabs * sizeof(float *));
		xfree(s->cov_slabs); s->cov_slabs = ns; s->cov_capslabs = nc;
	}
	s->cov_slabs[s->cov_nslabs++] = slab;
}

float *paint_cov_tile(StrokeRenderer *s, int tx, int ty, bool create) {
	int i = ty * s->ctw + tx;
	if (!s->cov[i] && create) { float *t = xcalloc(COV_TILE * COV_TILE, sizeof(float)); cov_slab_push(s, t); s->cov[i] = t; }
	return s->cov[i];
}

static inline float cov_get(StrokeRenderer *s, int x, int y) {
	float *t = s->cov[(y / COV_TILE) * s->ctw + x / COV_TILE];
	return t ? t[(y % COV_TILE) * COV_TILE + (x % COV_TILE)] : 0.0f;
}

static bool cov_rect_has_any(const StrokeRenderer *s, Rect r) {
	if (rect_is_empty(r)) return false;
	int tx0 = (r.x0 - s->clip.x0) / COV_TILE, ty0 = (r.y0 - s->clip.y0) / COV_TILE;
	int tx1 = (r.x1 - 1 - s->clip.x0) / COV_TILE, ty1 = (r.y1 - 1 - s->clip.y0) / COV_TILE;
	for (int ty = ty0; ty <= ty1; ty++)
		for (int tx = tx0; tx <= tx1; tx++)
			if (s->cov[ty * s->ctw + tx]) return true;
	return false;
}

void stroke_begin(StrokeRenderer *s, const BrushSettings *b, const Surface *layer, const Surface *sel, Rect clip, bool lock_alpha) {
	memset(s, 0, sizeof *s);
	s->b = *b;
	surface_clone(&s->pre, layer);
	s->sel = sel; s->lock_alpha = lock_alpha; s->clip = clip;
	s->ctw = (rect_w(clip) + COV_TILE - 1) / COV_TILE;
	s->cth = (rect_h(clip) + COV_TILE - 1) / COV_TILE;
	s->cov = xcalloc((size_t)s->ctw * s->cth, sizeof(float *));
}

void stroke_begin_mask(StrokeRenderer *s, const BrushSettings *b, const Surface *mask, const Surface *sel, Rect clip) {
	stroke_begin(s, b, mask, sel, clip, false);
	s->mask_mode = true;
}

void stroke_end(StrokeRenderer *s) {
	if (s->cov_slabs) { for (int i = 0; i < s->cov_nslabs; i++) xfree(s->cov_slabs[i]); xfree(s->cov_slabs); }
	xfree(s->cov);
	surface_free(&s->pre);
	memset(s, 0, sizeof *s);
}

static float dab_diameter(const StrokeRenderer *s, float pressure) {
	float d = s->b.size;
	if (s->b.pressure_size) d *= fclamp(pressure, 0.0f, 1.0f);
	return fmax2(d, s->b.aliased ? 1.0f : 0.5f);
}

static double dab_interval(const StrokeRenderer *s, float pressure) {
	if (s->b.aliased && s->b.size * fmax2(s->b.spacing, 0.01f) <= 1.0f) return 1.0;
	return fmax((double)dab_diameter(s, pressure) * fmax2(s->b.spacing, 0.01f), 0.5);
}

static uint64_t splitmix64(uint64_t x) {
	x += 0x9e3779b97f4a7c15ULL;
	x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
	x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
	return x ^ (x >> 31);
}
static float rand01(uint64_t s) { return (float)((splitmix64(s) >> 40) * (1.0 / 16777216.0)); }
static float rand_signed(uint64_t s) { return rand01(s) * 2.0f - 1.0f; }

#define TIP_LUT_N 512
#define TIP_LUT_MAX_RATIO 128.0f

typedef struct {
	StrokeRenderer *s;
	Rect r;
	TipProfile prof;
	const float *lut; /* TIP_LUT_N + 1 entries indexed by (d^2 / reach^2) * TIP_LUT_N; NULL: exact */
	float reach2, inv_reach2_n;
	float cx, cy, radius, ceil_, flow, ca, sa, inv_rnd;
	bool aliased, small, ellip;
} DabJob;

#define DAB_BAND 16

static _Thread_local struct {
	float radius, hardness, reach2, inv_reach2_n;
	float lut[TIP_LUT_N + 1];
	float angle, ca, sa;
	bool has_lut, has_ang;
} t_dab_cache;

static const float *dab_lut_get(TipProfile prof, float radius, float hardness, float *out_r2, float *out_inv) {
	if (!t_dab_cache.has_lut || t_dab_cache.radius != radius || t_dab_cache.hardness != hardness) {
		float reach = prof.reach + 0.5f;
		t_dab_cache.radius = radius;
		t_dab_cache.hardness = hardness;
		t_dab_cache.reach2 = reach * reach;
		t_dab_cache.inv_reach2_n = t_dab_cache.reach2 > 0.0f ? ((float)TIP_LUT_N / t_dab_cache.reach2) : 0.0f;
		for (int i = 0; i <= TIP_LUT_N; i++) {
			float d = sqrtf((float)i * (1.0f / (float)TIP_LUT_N)) * reach;
			t_dab_cache.lut[i] = profile_coverage(prof, d);
		}
		t_dab_cache.has_lut = true;
	}
	*out_r2 = t_dab_cache.reach2;
	*out_inv = t_dab_cache.inv_reach2_n;
	return t_dab_cache.lut;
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
	StrokeRenderer *s = j->s;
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

static void dab_rows_worker(void *ctx, int band) {
	const DabJob *j = ctx;
	StrokeRenderer *s = j->s;
	int y0 = j->r.y0 + band * DAB_BAND, y1 = imin(y0 + DAB_BAND, j->r.y1);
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

static Rect place_dab_one(StrokeRenderer *s, double x, double y, float pressure, float tilt_x, float tilt_y, float pen_rot) {
	float diameter = dab_diameter(s, pressure);
	float ceil_ = s->b.pressure_opacity ? fclamp(pressure, 0.0f, 1.0f) : 1.0f, flow = fclamp(s->b.flow, 0.0f, 1.0f);
	float roundness = s->b.roundness > 0.0f ? fclamp(s->b.roundness, 0.01f, 1.0f) : 1.0f, angle = s->b.angle;
	uint64_t seed = (uint64_t)(s->ndabs + 1) * 0x9e3779b97f4a7c15ULL;
	if (s->b.size_jitter > 0.0f) diameter = fmax2(0.5f, diameter * (1.0f - fclamp(s->b.size_jitter, 0.0f, 1.0f) * rand01(seed ^ 1)));
	if (s->b.angle_jitter > 0.0f) angle += fclamp(s->b.angle_jitter, 0.0f, 1.0f) * 180.0f * rand_signed(seed ^ 2);
	if (s->b.opacity_jitter > 0.0f) ceil_ *= (1.0f - fclamp(s->b.opacity_jitter, 0.0f, 1.0f) * rand01(seed ^ 5));
	if (s->b.pressure_flow) flow *= fclamp(pressure, 0.0f, 1.0f);
	if (s->b.flow_jitter > 0.0f) flow *= (1.0f - fclamp(s->b.flow_jitter, 0.0f, 1.0f) * rand01(seed ^ 6));
	if (s->b.tilt_angle && (fabsf(tilt_x) > 0.01f || fabsf(tilt_y) > 0.01f)) {
		float tmag = fclamp(sqrtf(tilt_x * tilt_x + tilt_y * tilt_y), 0.0f, 1.0f);
		angle = atan2f(tilt_y, tilt_x) * (180.0f / 3.14159265f);
		roundness = fclamp(roundness * (1.0f - 0.65f * tmag), 0.1f, 1.0f);
	}
	if (s->b.rot_angle) angle += pen_rot;
	if (s->b.scatter > 0.0f) {
		float rad_s = fclamp(s->b.scatter, 0.0f, 10.0f) * diameter * 0.5f;
		x += rand_signed(seed ^ 3) * rad_s; y += rand_signed(seed ^ 4) * rad_s;
	}
	bool ellip = (roundness < 0.999f || fabsf(angle) > 0.01f);
	float ca = 1.0f, sa = 0.0f;
	if (ellip) {
		if (!t_dab_cache.has_ang || t_dab_cache.angle != angle) {
			float a_rad = -angle * 0.0174532925f;
			t_dab_cache.angle = angle; t_dab_cache.ca = cosf(a_rad); t_dab_cache.sa = sinf(a_rad);
			t_dab_cache.has_ang = true;
		}
		ca = t_dab_cache.ca; sa = t_dab_cache.sa;
	}
	DabJob job = { s, { 0 }, { 0 }, NULL, 0, 0, 0, 0, diameter * 0.5f, ceil_, flow, ca, sa, 1.0f / roundness, s->b.aliased, false, ellip };
	if (s->b.aliased) {
		int n = (int)fmax2(roundf(diameter), 1.0f);
		grid_center(x, y, (float)n, &job.cx, &job.cy);
		job.r = rect_make((int)floorf(job.cx - n * 0.5f), (int)floorf(job.cy - n * 0.5f), (int)ceilf(job.cx + n * 0.5f), (int)ceilf(job.cy + n * 0.5f));
		job.radius = n * 0.5f;
	} else {
		job.cx = (float)x; job.cy = (float)y; job.prof = profile_new(job.radius, s->b.hardness);
		/* the table steps reach / 1024 at the rim: on a large hard tip that is as wide as the whole
		 * antialiased edge (76/255 off at 5000 px), so those take the formula (<= 0.5/255 below it) */
		if (job.prof.reach <= TIP_LUT_MAX_RATIO * job.prof.shoulder) job.lut = dab_lut_get(job.prof, job.radius, s->b.hardness, &job.reach2, &job.inv_reach2_n);
		float reach = job.prof.reach + 0.5f;
		job.r = rect_make((int)floorf(job.cx - reach), (int)floorf(job.cy - reach), (int)ceilf(job.cx + reach) + 1, (int)ceilf(job.cy + reach) + 1);
		job.small = job.radius < SMALL_TIP_RADIUS;
	}
	job.r = rect_isect(job.r, s->clip);
	if (rect_is_empty(job.r)) return job.r;
	int ctx0 = (job.r.x0 - s->clip.x0) / COV_TILE, cty0 = (job.r.y0 - s->clip.y0) / COV_TILE;
	int ctx1 = (job.r.x1 - 1 - s->clip.x0) / COV_TILE, cty1 = (job.r.y1 - 1 - s->clip.y0) / COV_TILE;
	/* only the coverage tiles the dab's disc reaches (an ellipse lies inside it too, 4x4 subsamples
	 * within 0.53 px of it): the corners of a big round dab's square cover none */
	float lim = job.prof.reach + 1.5f;
	int nmax = (ctx1 - ctx0 + 1) * (cty1 - cty0 + 1), nmiss = 0;
	int stk_m[256], *miss = nmax <= 256 ? stk_m : xmalloc((size_t)nmax * sizeof(int));
	for (int ty = cty0; ty <= cty1; ty++) for (int tx = ctx0; tx <= ctx1; tx++) {
		int ci = ty * s->ctw + tx;
		if (s->cov[ci]) continue;
		if (!job.aliased) {
			float bx0 = (float)(s->clip.x0 + tx * COV_TILE), by0 = (float)(s->clip.y0 + ty * COV_TILE);
			float nx = fclamp(job.cx, bx0, bx0 + COV_TILE) - job.cx, ny = fclamp(job.cy, by0, by0 + COV_TILE) - job.cy;
			if (nx * nx + ny * ny > lim * lim) continue;
		}
		miss[nmiss++] = ci;
	}
	if (nmiss > 0) {
		float *slab = xcalloc((size_t)nmiss * COV_TILE * COV_TILE, sizeof(float));
		cov_slab_push(s, slab);
		for (int k = 0; k < nmiss; k++) s->cov[miss[k]] = slab + (size_t)k * COV_TILE * COV_TILE;
	}
	if (miss != stk_m) xfree(miss);
	int nb = (rect_h(job.r) + DAB_BAND - 1) / DAB_BAND;
	if (nb >= 4 && (int64_t)rect_w(job.r) * rect_h(job.r) >= 16384) par_for(nb, dab_rows_worker, &job);
	else for (int b = 0; b < nb; b++) dab_rows_worker(&job, b);
	s->ndabs++;
	PC_COUNT(C_DABS, 1);
	return job.r;
}

static Rect place_dab(StrokeRenderer *s, double x, double y, float pressure, float tilt_x, float tilt_y, float pen_rot) {
	if (s->sym.mode == SYM_NONE) return place_dab_one(s, x, y, pressure, tilt_x, tilt_y, pen_rot);
	double sx[32], sy[32]; float sr[32];
	int n = paint_symmetry_points(&s->sym, x, y, pen_rot, sx, sy, sr, 32);
	Rect dmg = { 0, 0, 0, 0 };
	for (int i = 0; i < n; i++)
		dmg = rect_union(dmg, place_dab_one(s, sx[i], sy[i], pressure, tilt_x, tilt_y, sr[i]));
	return dmg;
}

typedef struct { int tx, ty; Rect tr; Tile *pre, *dst; TileFill fill; } ApplyTile;
typedef struct { StrokeRenderer *s; ApplyTile *tiles; int nt; const Surface *target; } ApplyJob;

static void apply_mask_tile_g8(void *ctx, int idx) {
	ApplyJob *j = ctx;
	StrokeRenderer *s = j->s;
	ApplyTile *at = &j->tiles[idx];
	const uint8_t *pre = at->pre ? tile_pin(at->pre) : NULL;
	surface_tile_fill(j->target, at->dst, &at->fill);
	uint8_t *dst = tile_pin_mut(at->dst);
	uint8_t def_g = s->pre.defbytes[0];
	float op = fclamp(s->b.opacity, 0.0f, 1.0f);
	float ink = 0.299f * s->b.color[0] + 0.587f * s->b.color[1] + 0.114f * s->b.color[2];
	float to = s->b.erase ? 1.0f : ink;
	int ctx0 = (at->tr.x0 - s->clip.x0) / COV_TILE, cty0 = (at->tr.y0 - s->clip.y0) / COV_TILE;
	int ctx1 = (at->tr.x1 - 1 - s->clip.x0) / COV_TILE, cty1 = (at->tr.y1 - 1 - s->clip.y0) / COV_TILE;
	for (int cty = cty0; cty <= cty1; cty++) for (int ctx = ctx0; ctx <= ctx1; ctx++) {
		const float *cov = s->cov[cty * s->ctw + ctx];
		if (!cov) continue;
		Rect sr = rect_isect(at->tr, rect_xywh(s->clip.x0 + ctx * COV_TILE, s->clip.y0 + cty * COV_TILE, COV_TILE, COV_TILE));
		float sel_blk[COV_TILE * COV_TILE];
		if (s->sel) surface_read_mask_region(s->sel, sr, sel_blk);
		int rw = rect_w(sr);
		for (int py = sr.y0; py < sr.y1; py++) {
			int cy = py - s->clip.y0 - cty * COV_TILE, cx0 = sr.x0 - s->clip.x0 - ctx * COV_TILE;
			size_t toff = (size_t)(py & 255) * TILE_SIZE + (sr.x0 & 255);
			const float *crow = cov + cy * COV_TILE + cx0, *srow = s->sel ? sel_blk + (size_t)(py - sr.y0) * rw : NULL;
			for (int x = 0; x < rw; x++) {
				float c = crow[x]; if (srow) c *= srow[x];
				if (c <= 0.0f) continue;
				float p = (pre ? pre[toff + x] : def_g) * (1.0f / 255.0f);
				float a = s->b.erase ? paint_eraser_eval(&s->b, c * op, NULL, p, true, sr.x0 + x, py) : (c * op);
				dst[toff + x] = (uint8_t)iclamp((int)((p + (to - p) * a) * 255.0f + 0.5f), 0, 255);
			}
		}
	}
	tile_unpin_mut(at->dst);
	if (at->pre) tile_unpin(at->pre);
}

static inline void norm_px_write(uint8_t *out, const uint8_t *p8, float a, const float src[4],
                                 uint8_t sr8, uint8_t sg8, uint8_t sb8, uint32_t solid_px, bool lock_alpha) {
	if (lock_alpha) {
		if (p8[3] == 0) return;
		out[0] = (uint8_t)iclamp((int)(p8[0] + (src[0] * 255.0f - p8[0]) * a + 0.5f), 0, 255);
		out[1] = (uint8_t)iclamp((int)(p8[1] + (src[1] * 255.0f - p8[1]) * a + 0.5f), 0, 255);
		out[2] = (uint8_t)iclamp((int)(p8[2] + (src[2] * 255.0f - p8[2]) * a + 0.5f), 0, 255);
		out[3] = p8[3];
		return;
	}
	if (a >= 1.0f) { memcpy(out, &solid_px, 4); return; }
	float ab = p8[3] * (1.0f / 255.0f), ao = a + ab * (1.0f - a);
	if (ab <= 0.0f) { out[0] = sr8; out[1] = sg8; out[2] = sb8; out[3] = (uint8_t)(ao * 255.0f + 0.5f); return; }
	float w = a / ao;
	out[0] = (uint8_t)iclamp((int)(p8[0] + (src[0] * 255.0f - p8[0]) * w + 0.5f), 0, 255);
	out[1] = (uint8_t)iclamp((int)(p8[1] + (src[1] * 255.0f - p8[1]) * w + 0.5f), 0, 255);
	out[2] = (uint8_t)iclamp((int)(p8[2] + (src[2] * 255.0f - p8[2]) * w + 0.5f), 0, 255);
	out[3] = (uint8_t)(ao * 255.0f + 0.5f);
}

static void apply_row_norm_sse2(uint8_t *dst, const uint8_t *pre, const uint8_t def_b[4],
	const float *crow, const float *srow, int rw, float op, const float src[4], uint32_t solid_px, bool lock_alpha) {
	__m128 vz = _mm_setzero_ps(), vop = _mm_set1_ps(op), vone = _mm_set1_ps(1.0f);
	__m128i vsolid = _mm_set1_epi32((int)solid_px);
	uint8_t sr8 = (uint8_t)solid_px, sg8 = (uint8_t)(solid_px >> 8), sb8 = (uint8_t)(solid_px >> 16);
	int x = 0;
	if (rw >= 8 && cpu_has_avx2()) { uint32_t dp; memcpy(&dp, def_b, 4); x = paint_simd_row_normal(dst, pre, dp, crow, srow, rw, op, src, solid_px, lock_alpha); }
	for (; x + 4 <= rw; x += 4) {
		__m128 vc = _mm_loadu_ps(crow + x);
		if (srow) vc = _mm_mul_ps(vc, _mm_loadu_ps(srow + x));
		int nz = _mm_movemask_ps(_mm_cmpgt_ps(vc, vz));
		if (!nz) continue;
		__m128 va = _mm_mul_ps(vc, vop);
		if (!lock_alpha && _mm_movemask_ps(_mm_cmpge_ps(va, vone)) == 0xF) {
			_mm_storeu_si128((__m128i *)(dst + (size_t)x * 4u), vsolid);
			continue;
		}
		float af[4]; _mm_storeu_ps(af, va);
		for (int k = 0; k < 4; k++) {
			if (!(nz & (1 << k))) continue;
			const uint8_t *p8 = pre ? (pre + (size_t)(x + k) * 4u) : def_b;
			norm_px_write(dst + (size_t)(x + k) * 4u, p8, af[k], src, sr8, sg8, sb8, solid_px, lock_alpha);
		}
	}
	for (; x < rw; x++) {
		float c = crow[x]; if (srow) c *= srow[x];
		if (c <= 0.0f) continue;
		const uint8_t *p8 = pre ? (pre + (size_t)x * 4u) : def_b;
		norm_px_write(dst + (size_t)x * 4u, p8, c * op, src, sr8, sg8, sb8, solid_px, lock_alpha);
	}
}

static void apply_row_erase_classic(uint8_t *dst, const uint8_t *pre, uint8_t def_a,
	const float *crow, const float *srow, int rw, float op) {
	__m128 vz = _mm_setzero_ps();
	int x = 0;
	for (; x + 4 <= rw; x += 4) {
		__m128 vc = _mm_loadu_ps(crow + x);
		if (srow) vc = _mm_mul_ps(vc, _mm_loadu_ps(srow + x));
		int nz = _mm_movemask_ps(_mm_cmpgt_ps(vc, vz));
		if (!nz) continue;
		float cf[4]; _mm_storeu_ps(cf, vc);
		for (int k = 0; k < 4; k++) {
			if (!(nz & (1 << k))) continue;
			size_t o = (size_t)(x + k) * 4u;
			uint8_t pa = pre ? pre[o + 3] : def_a;
			if (!pa) continue;
			float a = cf[k] * op;
			dst[o + 3] = a >= 1.0f ? 0 : (uint8_t)(pa * (1.0f - a) + 0.5f);
		}
	}
	for (; x < rw; x++) {
		float c = crow[x]; if (srow) c *= srow[x];
		if (c <= 0.0f) continue;
		size_t o = (size_t)x * 4u;
		uint8_t pa = pre ? pre[o + 3] : def_a;
		if (!pa) continue;
		float a = c * op;
		dst[o + 3] = a >= 1.0f ? 0 : (uint8_t)(pa * (1.0f - a) + 0.5f);
	}
}

static void apply_tile_rgba8(void *ctx, int idx) {
	ApplyJob *j = ctx;
	StrokeRenderer *s = j->s;
	ApplyTile *at = &j->tiles[idx];
	const uint8_t *pre = at->pre ? tile_pin(at->pre) : NULL;
	surface_tile_fill(j->target, at->dst, &at->fill);
	uint8_t *dst = tile_pin_mut(at->dst);
	const uint8_t *def_b = s->pre.defbytes;
	float op = fclamp(s->b.opacity, 0.0f, 1.0f);
	float src[4] = { s->b.color[0], s->b.color[1], s->b.color[2], 1.0f };
	uint8_t sr8 = (uint8_t)iclamp((int)(src[0] * 255.0f + 0.5f), 0, 255);
	uint8_t sg8 = (uint8_t)iclamp((int)(src[1] * 255.0f + 0.5f), 0, 255);
	uint8_t sb8 = (uint8_t)iclamp((int)(src[2] * 255.0f + 0.5f), 0, 255);
	uint32_t solid_px = (uint32_t)sr8 | ((uint32_t)sg8 << 8) | ((uint32_t)sb8 << 16) | 0xFF000000u;
	bool fast_norm = s->b.mode == BLEND_NORMAL && !s->b.erase;
	bool fast_erase = s->b.erase && s->b.eraser_kind == ERASE_CLASSIC && !s->erase_to_color;
	int ctx0 = (at->tr.x0 - s->clip.x0) / COV_TILE, cty0 = (at->tr.y0 - s->clip.y0) / COV_TILE;
	int ctx1 = (at->tr.x1 - 1 - s->clip.x0) / COV_TILE, cty1 = (at->tr.y1 - 1 - s->clip.y0) / COV_TILE;
	for (int cty = cty0; cty <= cty1; cty++) for (int ctx = ctx0; ctx <= ctx1; ctx++) {
		const float *cov = s->cov[cty * s->ctw + ctx];
		if (!cov) continue;
		Rect sr = rect_isect(at->tr, rect_xywh(s->clip.x0 + ctx * COV_TILE, s->clip.y0 + cty * COV_TILE, COV_TILE, COV_TILE));
		float sel_blk[COV_TILE * COV_TILE];
		if (s->sel) surface_read_mask_region(s->sel, sr, sel_blk);
		int rw = rect_w(sr);
		for (int py = sr.y0; py < sr.y1; py++) {
			int cy = py - s->clip.y0 - cty * COV_TILE, cx0 = sr.x0 - s->clip.x0 - ctx * COV_TILE;
			size_t toff = ((size_t)(py & 255) * TILE_SIZE + (sr.x0 & 255)) * 4u;
			const float *crow = cov + cy * COV_TILE + cx0;
			const float *srow = s->sel ? sel_blk + (size_t)(py - sr.y0) * rw : NULL;
			if (fast_norm) { apply_row_norm_sse2(dst + toff, pre ? pre + toff : NULL, def_b, crow, srow, rw, op, src, solid_px, s->lock_alpha); continue; }
			if (fast_erase) { apply_row_erase_classic(dst + toff, pre ? pre + toff : NULL, def_b[3], crow, srow, rw, op); continue; }
			for (int x = 0; x < rw; x++) {
				float c = crow[x]; if (srow) c *= srow[x];
				if (c <= 0.0f) continue;
				float a = c * op;
				uint8_t *out = dst + toff + (size_t)x * 4u;
				const uint8_t *p8 = pre ? (pre + toff + (size_t)x * 4u) : def_b;
				if (s->b.erase && !s->erase_to_color && p8[3] == 0) continue;
				float px[4] = { p8[0] * (1.0f / 255.0f), p8[1] * (1.0f / 255.0f), p8[2] * (1.0f / 255.0f), p8[3] * (1.0f / 255.0f) };
				if (s->b.erase) {
					float e = paint_eraser_eval(&s->b, a, px, 0.0f, false, sr.x0 + x, py);
					if (s->erase_to_color) {
						if (s->lock_alpha) composite_atop(BLEND_NORMAL, px, s->erase_color, e, px);
						else composite(BLEND_NORMAL, px, s->erase_color, e, px);
					} else px[3] *= 1.0f - e;
				}
				else if (s->lock_alpha) composite_atop(s->b.mode, px, src, a, px);
				else if (s->b.mode == BLEND_DISSOLVE) composite(BLEND_NORMAL, px, src, dither_noise(sr.x0 + x, py) < a ? 1.0f : 0.0f, px);
				else composite(s->b.mode, px, src, a, px);
				for (int ch = 0; ch < 4; ch++) out[ch] = (uint8_t)iclamp((int)(px[ch] * 255.0f + 0.5f), 0, 255);
			}
		}
	}
	tile_unpin_mut(at->dst);
	if (at->pre) tile_unpin(at->pre);
}

static bool run_apply_tiles(StrokeRenderer *s, Rect r, Surface *target, void (*fn)(void *, int)) {
	int tx0 = tile_of(r.x0), ty0 = tile_of(r.y0), tx1 = tile_of(r.x1 - 1), ty1 = tile_of(r.y1 - 1);
	int max_t = (tx1 - tx0 + 1) * (ty1 - ty0 + 1);
	ApplyTile stk[64];
	ApplyTile *tiles = max_t <= 64 ? stk : xmalloc((size_t)max_t * sizeof(ApplyTile));
	int nt = 0;
	for (int ty = ty0; ty <= ty1; ty++) for (int tx = tx0; tx <= tx1; tx++) {
		Rect tr = rect_isect(tile_rect(tx, ty), r);
		if (!cov_rect_has_any(s, tr)) continue;
		tiles[nt] = (ApplyTile){ tx, ty, tr, surface_tile_get(&s->pre, tx, ty), NULL, { NULL, false } };
		tiles[nt].dst = surface_tile_claim(target, tx, ty, &tiles[nt].fill); nt++;
	}
	if (nt > 0) {
		ApplyJob job = { s, tiles, nt, target };
		if (nt == 1) fn(&job, 0);
		else par_for(nt, fn, &job);
	}
	if (tiles != stk) xfree(tiles);
	return true;
}

static void apply_mask(StrokeRenderer *s, Rect r, Surface *target) {
	int w = rect_w(r), h = rect_h(r);
	size_t n = (size_t)w * h;
	PC_ZONE_BEGIN("paint.apply_mask", CAT_CPU);
	PC_COUNT(C_STROKE_PIXELS, (int64_t)n);
	if (s->pre.fmt.mode == MODE_GRAYSCALE && s->pre.fmt.sample == SAMPLE_U8 && !s->pre.fmt.alpha &&
		target->fmt.mode == MODE_GRAYSCALE && target->fmt.sample == SAMPLE_U8 && !target->fmt.alpha) {
		run_apply_tiles(s, r, target, apply_mask_tile_g8);
		PC_ZONE_END();
		return;
	}
	float *buf = xmalloc(n * sizeof(float)), *sel = NULL;
	surface_read_mask_region(&s->pre, r, buf);
	if (s->sel) { sel = xmalloc(n * sizeof(float)); surface_read_mask_region(s->sel, r, sel); }
	float op = fclamp(s->b.opacity, 0.0f, 1.0f), to = s->b.erase ? 1.0f : (0.299f * s->b.color[0] + 0.587f * s->b.color[1] + 0.114f * s->b.color[2]);
	for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
		size_t i = (size_t)y * w + x;
		float c = cov_get(s, r.x0 + x - s->clip.x0, r.y0 + y - s->clip.y0);
		if (sel) c *= sel[i];
		if (c > 0.0f) {
			float a = s->b.erase ? paint_eraser_eval(&s->b, c * op, NULL, buf[i], true, r.x0 + x, r.y0 + y) : (c * op);
			buf[i] += (to - buf[i]) * a;
		}
	}
	surface_write_mask_region(target, r, buf);
	xfree(buf); xfree(sel);
	PC_ZONE_END();
}

static void apply(StrokeRenderer *s, Rect r, Surface *target) {
	if (s->mask_mode) { apply_mask(s, r, target); return; }
	int w = rect_w(r), h = rect_h(r);
	size_t n = (size_t)w * h;
	PC_ZONE_BEGIN("paint.apply", CAT_CPU);
	PC_COUNT(C_STROKE_PIXELS, (int64_t)n);
	if (s->pre.fmt.mode == MODE_RGB && s->pre.fmt.sample == SAMPLE_U8 && s->pre.fmt.alpha &&
		target->fmt.mode == MODE_RGB && target->fmt.sample == SAMPLE_U8 && target->fmt.alpha) {
		run_apply_tiles(s, r, target, apply_tile_rgba8);
		PC_ZONE_END();
		return;
	}
	float *buf = xmalloc(n * 4 * sizeof(float)), *sel = NULL;
	surface_read_rgba_region(&s->pre, r, buf);
	if (s->sel) { sel = xmalloc(n * sizeof(float)); surface_read_mask_region(s->sel, r, sel); }
	float op = fclamp(s->b.opacity, 0.0f, 1.0f), src[4] = { s->b.color[0], s->b.color[1], s->b.color[2], 1.0f };
	for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
		size_t i = (size_t)y * w + x;
		float c = cov_get(s, r.x0 + x - s->clip.x0, r.y0 + y - s->clip.y0);
		if (sel) c *= sel[i];
		if (c <= 0.0f) continue;
		float a = c * op, *px = buf + i * 4;
		if (s->b.erase) {
			float e = paint_eraser_eval(&s->b, a, px, 0.0f, false, r.x0 + x, r.y0 + y);
			if (s->erase_to_color) {
				if (s->lock_alpha) composite_atop(BLEND_NORMAL, px, s->erase_color, e, px);
				else composite(BLEND_NORMAL, px, s->erase_color, e, px);
			} else px[3] *= 1.0f - e;
		}
		else if (s->lock_alpha) composite_atop(s->b.mode, px, src, a, px);
		else if (s->b.mode == BLEND_DISSOLVE) composite(BLEND_NORMAL, px, src, dither_noise(r.x0 + x, r.y0 + y) < a ? 1.0f : 0.0f, px);
		else composite(s->b.mode, px, src, a, px);
	}
	surface_write_rgba_region(target, r, buf);
	xfree(buf); xfree(sel);
	PC_ZONE_END();
}

static Rect stroke_place_seg(StrokeRenderer *s, StrokePoint a, StrokePoint b) {
	Rect dmg = { 0, 0, 0, 0 };
	double dx = b.x - a.x, dy = b.y - a.y, len = sqrt(dx * dx + dy * dy);
	if (len <= 0.0) return dmg;
	double pos = s->carry;
	int guard = 0;
	while (pos <= len && guard++ < 100000) {
		double t = pos / len;
		float pr = a.pressure + (float)t * (b.pressure - a.pressure);
		float tx = a.tilt_x + (float)t * (b.tilt_x - a.tilt_x);
		float ty = a.tilt_y + (float)t * (b.tilt_y - a.tilt_y);
		float dr = fmodf(b.rotation - a.rotation + 540.0f, 360.0f) - 180.0f;
		dmg = rect_union(dmg, place_dab(s, a.x + dx * t, a.y + dy * t, pr, tx, ty, a.rotation + (float)t * dr));
		pos += dab_interval(s, pr);
	}
	s->carry = pos - len;
	return dmg;
}

static StrokePoint sp_mid(StrokePoint a, StrokePoint b) {
	StrokePoint m = a;
	m.x = 0.5 * (a.x + b.x); m.y = 0.5 * (a.y + b.y);
	m.pressure = 0.5f * (a.pressure + b.pressure);
	m.tilt_x = 0.5f * (a.tilt_x + b.tilt_x); m.tilt_y = 0.5f * (a.tilt_y + b.tilt_y);
	float dr = fmodf(b.rotation - a.rotation + 540.0f, 360.0f) - 180.0f;
	m.rotation = a.rotation + 0.5f * dr;
	return m;
}

/* Adaptive cubic Bezier subdivision (de Casteljau, max depth 10, 0.5 px flatness). */
static Rect stroke_place_bezier(StrokeRenderer *s, StrokePoint p0, StrokePoint p1, StrokePoint p2, StrokePoint p3, int depth) {
	double ux = 3.0 * p1.x - 2.0 * p0.x - p3.x, uy = 3.0 * p1.y - 2.0 * p0.y - p3.y;
	double vx = 3.0 * p2.x - 2.0 * p3.x - p0.x, vy = 3.0 * p2.y - 2.0 * p3.y - p0.y;
	double err2 = fmax(ux * ux, vx * vx) + fmax(uy * uy, vy * vy);
	if (depth >= 10 || err2 <= 4.0) return stroke_place_seg(s, p0, p3);
	StrokePoint m01 = sp_mid(p0, p1), m12 = sp_mid(p1, p2), m23 = sp_mid(p2, p3);
	StrokePoint m012 = sp_mid(m01, m12), m123 = sp_mid(m12, m23), mid = sp_mid(m012, m123);
	Rect r1 = stroke_place_bezier(s, p0, m01, m012, mid, depth + 1);
	Rect r2 = stroke_place_bezier(s, mid, m123, m23, p3, depth + 1);
	return rect_union(r1, r2);
}

static Rect stroke_add_impl(StrokeRenderer *s, StrokePoint p, Surface *target) {
	if (s->b.smoothing > 0.0f) {
		if (!s->has_smooth) { s->smooth_x = p.x; s->smooth_y = p.y; s->smooth_pr = p.pressure; s->has_smooth = true; }
		else {
			double a = fclamp(1.0 - s->b.smoothing * 0.85, 0.05, 1.0);
			s->smooth_x += (p.x - s->smooth_x) * a; s->smooth_y += (p.y - s->smooth_y) * a;
			s->smooth_pr += (float)a * (p.pressure - s->smooth_pr);
			p.x = s->smooth_x; p.y = s->smooth_y; p.pressure = s->smooth_pr;
		}
	}
	Rect dmg = { 0, 0, 0, 0 };
	if (s->b.erase && s->b.eraser_kind == ERASE_FEATHER) {
		StrokePoint prev = s->has_last ? s->last : p;
		dmg = paint_feather_sweep_segment(s, prev, p);
		s->prev_pt = s->last; s->has_prev = s->has_last; s->last = p; s->has_last = true;
	} else if (!s->has_last) {
		dmg = place_dab(s, p.x, p.y, p.pressure, p.tilt_x, p.tilt_y, p.rotation);
		s->last = p; s->has_last = true; s->has_prev = false; s->carry = dab_interval(s, p.pressure);
	} else {
		if (s->b.smoothing > 0.0f && s->has_prev) {
			/* Catmull-Rom tangent at s->last from (prev_pt -> p), subdivided adaptively */
			double k = 0.25 * (double)fclamp(s->b.smoothing, 0.0f, 1.0f);
			StrokePoint c1 = s->last, c2 = p;
			c1.x = s->last.x + (p.x - s->prev_pt.x) * k;
			c1.y = s->last.y + (p.y - s->prev_pt.y) * k;
			c2.x = p.x - (p.x - s->last.x) * k;
			c2.y = p.y - (p.y - s->last.y) * k;
			dmg = stroke_place_bezier(s, s->last, c1, c2, p, 0);
		} else {
			dmg = stroke_place_seg(s, s->last, p);
		}
		s->prev_pt = s->last; s->has_prev = true; s->last = p;
	}
	if (!rect_is_empty(dmg)) { apply(s, dmg, target); s->bounds = rect_union(s->bounds, dmg); }
	return dmg;
}

Rect stroke_add(StrokeRenderer *s, StrokePoint p, Surface *target) {
	PC_ZONE_BEGIN("paint.stroke_add", CAT_CPU);
	Rect r = stroke_add_impl(s, p, target);
	PC_ZONE_END();
	return r;
}
