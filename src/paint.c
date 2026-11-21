#define PC_MEM_TAG MEM_STROKE
#include "paint.h"
#include "trace/trace.h"

void brush_default(BrushSettings *b) {
	memset(b, 0, sizeof *b);
	b->size = 20.0f;
	b->hardness = 1.0f;
	b->spacing = 0.1f;
	b->opacity = 1.0f;
	b->flow = 1.0f;
	b->color[3] = 1.0f;
	b->mode = BLEND_NORMAL;
	b->roundness = 1.0f;
}

/* Core radius and shoulder width (fractions of the radius) by hardness in tenths: hardness 0 is
 * a Gaussian of sigma ~ 0.47 R. Same table as photocraft-paint TIP_SHAPE. */
static const float TIP_SHAPE[11][2] = {
	{ 0.00f, 0.664f }, { 0.14f, 0.58f }, { 0.28f, 0.50f }, { 0.40f, 0.44f }, { 0.52f, 0.36f }, { 0.63f, 0.29f },
	{ 0.70f, 0.24f }, { 0.78f, 0.19f }, { 0.84f, 0.15f }, { 0.89f, 0.11f }, { 1.00f, 0.0f },
};
/* The shoulder never narrows below this many pixels (a hardness-100 tip has a ~1 px soft edge). */
#define TIP_EDGE_PX 1.2f
/* Tips with a smaller radius are rasterised by area (4x4 subsamples), not at pixel centres. */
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

/* exp(-u) as (1 - u/64)^64 by six squarings: exact arithmetic, 0 from u = 64. */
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

/* ---- coverage map ---- */

static float *cov_tile(StrokeRenderer *s, int tx, int ty, bool create) {
	int i = ty * s->ctw + tx;
	if (!s->cov[i] && create) s->cov[i] = xcalloc(COV_TILE * COV_TILE, sizeof(float));
	return s->cov[i];
}

static inline float cov_get(StrokeRenderer *s, int x, int y) {
	float *t = s->cov[(y / COV_TILE) * s->ctw + x / COV_TILE];
	return t ? t[(y % COV_TILE) * COV_TILE + (x % COV_TILE)] : 0.0f;
}

void stroke_begin(StrokeRenderer *s, const BrushSettings *b, const Surface *layer, const Surface *sel, Rect clip, bool lock_alpha) {
	memset(s, 0, sizeof *s);
	s->b = *b;
	surface_clone(&s->pre, layer);
	s->sel = sel;
	s->lock_alpha = lock_alpha;
	s->clip = clip;
	s->ctw = (rect_w(clip) + COV_TILE - 1) / COV_TILE;
	s->cth = (rect_h(clip) + COV_TILE - 1) / COV_TILE;
	s->cov = xcalloc((size_t)s->ctw * s->cth, sizeof(float *));
}

void stroke_begin_mask(StrokeRenderer *s, const BrushSettings *b, const Surface *mask, const Surface *sel, Rect clip) {
	stroke_begin(s, b, mask, sel, clip, false);
	s->mask_mode = true;
}

void stroke_end(StrokeRenderer *s) {
	if (s->cov) {
		for (int i = 0; i < s->ctw * s->cth; i++) xfree(s->cov[i]);
		xfree(s->cov);
	}
	surface_free(&s->pre);
	memset(s, 0, sizeof *s);
}

static float dab_diameter(const StrokeRenderer *s, float pressure) {
	float d = s->b.size;
	if (s->b.pressure_size) d *= fclamp(pressure, 0.0f, 1.0f);
	return fmax2(d, s->b.aliased ? 1.0f : 0.5f);
}

static double dab_interval(const StrokeRenderer *s, float pressure) {
	if (s->b.aliased && s->b.size * fmax2(s->b.spacing, 0.01f) <= 1.0f) return 1.0; /* pixel-grid walk */
	return fmax((double)dab_diameter(s, pressure) * fmax2(s->b.spacing, 0.01f), 0.5);
}

/* Accumulate one dab into the coverage map; returns its rect (clipped). */
static uint64_t splitmix64(uint64_t x) {
	x += 0x9e3779b97f4a7c15ULL;
	x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
	x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
	return x ^ (x >> 31);
}

static float rand01(uint64_t s) { return (float)((splitmix64(s) >> 40) * (1.0 / 16777216.0)); }
static float rand_signed(uint64_t s) { return rand01(s) * 2.0f - 1.0f; }

static Rect place_dab(StrokeRenderer *s, double x, double y, float pressure, float tilt_x, float tilt_y, float pen_rot) {
	float diameter = dab_diameter(s, pressure);
	float ceil_ = s->b.pressure_opacity ? fclamp(pressure, 0.0f, 1.0f) : 1.0f;
	float flow = fclamp(s->b.flow, 0.0f, 1.0f);
	bool dyn = cphoto_env_on("CPHOTO_PAINT_DYNAMICS");
	float roundness = s->b.roundness > 0.0f ? fclamp(s->b.roundness, 0.01f, 1.0f) : 1.0f;
	float angle = s->b.angle;
	if (dyn) {
		uint64_t seed = (uint64_t)(s->ndabs + 1) * 0x9e3779b97f4a7c15ULL;
		if (s->b.size_jitter > 0.0f)
			diameter = fmax2(0.5f, diameter * (1.0f - fclamp(s->b.size_jitter, 0.0f, 1.0f) * rand01(seed ^ 1)));
		if (s->b.angle_jitter > 0.0f)
			angle += fclamp(s->b.angle_jitter, 0.0f, 1.0f) * 180.0f * rand_signed(seed ^ 2);
		if (s->b.opacity_jitter > 0.0f)
			ceil_ *= (1.0f - fclamp(s->b.opacity_jitter, 0.0f, 1.0f) * rand01(seed ^ 5));
		if (s->b.pressure_flow)
			flow *= fclamp(pressure, 0.0f, 1.0f);
		if (s->b.flow_jitter > 0.0f)
			flow *= (1.0f - fclamp(s->b.flow_jitter, 0.0f, 1.0f) * rand01(seed ^ 6));
		if (s->b.tilt_angle && (fabsf(tilt_x) > 0.01f || fabsf(tilt_y) > 0.01f)) {
			float tmag = fclamp(sqrtf(tilt_x * tilt_x + tilt_y * tilt_y), 0.0f, 1.0f);
			angle = atan2f(tilt_y, tilt_x) * (180.0f / 3.14159265f);
			roundness = fclamp(roundness * (1.0f - 0.65f * tmag), 0.1f, 1.0f);
		}
		if (s->b.rot_angle)
			angle += pen_rot;
		if (s->b.scatter > 0.0f) {
			float rad_s = fclamp(s->b.scatter, 0.0f, 10.0f) * diameter * 0.5f;
			x += rand_signed(seed ^ 3) * rad_s;
			y += rand_signed(seed ^ 4) * rad_s;
		}
	}
	bool ellip = dyn && (roundness < 0.999f || fabsf(angle) > 0.01f);
	float ca = 1.0f, sa = 0.0f, inv_rnd = 1.0f / roundness;
	if (ellip) {
		float a_rad = -angle * 0.0174532925f;
		ca = cosf(a_rad); sa = sinf(a_rad);
	}
	Rect r;
	float cx, cy, radius = diameter * 0.5f;
	TipProfile prof = { 0 };
	if (s->b.aliased) {
		int n = (int)fmax2(roundf(diameter), 1.0f);
		grid_center(x, y, (float)n, &cx, &cy);
		r = rect_make((int)floorf(cx - n * 0.5f), (int)floorf(cy - n * 0.5f), (int)ceilf(cx + n * 0.5f), (int)ceilf(cy + n * 0.5f));
		radius = n * 0.5f;
	} else {
		cx = (float)x;
		cy = (float)y;
		prof = profile_new(radius, s->b.hardness);
		float reach = prof.reach + 0.5f;
		r = rect_make((int)floorf(cx - reach), (int)floorf(cy - reach), (int)ceilf(cx + reach) + 1, (int)ceilf(cy + reach) + 1);
	}
	r = rect_isect(r, s->clip);
	if (rect_is_empty(r)) return r;
	bool small = !s->b.aliased && radius < SMALL_TIP_RADIUS;
	for (int py = r.y0; py < r.y1; py++) {
		for (int px = r.x0; px < r.x1; px++) {
			float v;
			float dx = (float)px + 0.5f - cx, dy = (float)py + 0.5f - cy;
			if (s->b.aliased) {
				v = (dx * dx + dy * dy <= radius * radius + 1e-4f) ? 1.0f : 0.0f;
				if (radius <= 1.0f) v = 1.0f; /* 1-2 px pencil: the whole grid square */
			} else if (small) {
				v = 0;
				for (int sy = 0; sy < 4; sy++)
					for (int sx = 0; sx < 4; sx++) {
						float ddx = dx + SUBPIXEL[sx], ddy = dy + SUBPIXEL[sy];
						float dist = ellip ? hypotf(ddx * ca - ddy * sa, (ddx * sa + ddy * ca) * inv_rnd) : sqrtf(ddx * ddx + ddy * ddy);
						v += profile_coverage(prof, dist);
					}
				v *= 1.0f / 16.0f;
			} else {
				float dist = ellip ? hypotf(dx * ca - dy * sa, (dx * sa + dy * ca) * inv_rnd) : sqrtf(dx * dx + dy * dy);
				v = profile_coverage(prof, dist);
			}
			if (v <= 0.0f) continue;
			v *= flow;
			int lx = px - s->clip.x0, ly = py - s->clip.y0;
			float *t = cov_tile(s, lx / COV_TILE, ly / COV_TILE, true);
			float *c = &t[(ly % COV_TILE) * COV_TILE + (lx % COV_TILE)];
			if (*c < ceil_) *c += v * (ceil_ - *c);
		}
	}
	s->ndabs++;
	PC_COUNT(C_DABS, 1);
	return r;
}

/* Repaint a mask target = pre + coverage over r: the ink is the brush colour's luminance, and the
 * eraser reveals (starts from coverage and moves towards 1), as in Photoshop. */
static void apply_mask(StrokeRenderer *s, Rect r, Surface *target) {
	int w = rect_w(r), h = rect_h(r);
	size_t n = (size_t)w * h;
	PC_ZONE_BEGIN("paint.apply_mask", CAT_CPU);
	PC_COUNT(C_STROKE_PIXELS, (int64_t)n);
	float *buf = xmalloc(n * sizeof(float));
	surface_read_mask_region(&s->pre, r, buf);
	float *sel = NULL; /* the selection limits mask painting as it does pixel painting */
	if (s->sel) {
		sel = xmalloc(n * sizeof(float));
		surface_read_mask_region(s->sel, r, sel);
	}
	float op = fclamp(s->b.opacity, 0.0f, 1.0f);
	float ink = 0.299f * s->b.color[0] + 0.587f * s->b.color[1] + 0.114f * s->b.color[2];
	for (int y = 0; y < h; y++) {
		for (int x = 0; x < w; x++) {
			size_t i = (size_t)y * w + x;
			float c = cov_get(s, r.x0 + x - s->clip.x0, r.y0 + y - s->clip.y0);
			if (sel) c *= sel[i];
			if (c <= 0.0f) continue;
			float a = c * op;
			float to = s->b.erase ? 1.0f : ink;
			buf[i] += (to - buf[i]) * a;
		}
	}
	surface_write_mask_region(target, r, buf);
	xfree(buf);
	xfree(sel);
	PC_ZONE_END();
}

/* Repaint target = pre + coverage over r. */
static void apply(StrokeRenderer *s, Rect r, Surface *target) {
	if (s->mask_mode) { apply_mask(s, r, target); return; }
	int w = rect_w(r), h = rect_h(r);
	size_t n = (size_t)w * h;
	PC_ZONE_BEGIN("paint.apply", CAT_CPU);
	PC_COUNT(C_STROKE_PIXELS, (int64_t)n);
	float *buf = xmalloc(n * 4 * sizeof(float));
	float *sel = NULL;
	surface_read_rgba_region(&s->pre, r, buf);
	if (s->sel) {
		sel = xmalloc(n * sizeof(float));
		surface_read_mask_region(s->sel, r, sel);
	}
	float op = fclamp(s->b.opacity, 0.0f, 1.0f);
	float src[4] = { s->b.color[0], s->b.color[1], s->b.color[2], 1.0f };
	for (int y = 0; y < h; y++) {
		for (int x = 0; x < w; x++) {
			size_t i = (size_t)y * w + x;
			float c = cov_get(s, r.x0 + x - s->clip.x0, r.y0 + y - s->clip.y0);
			if (sel) c *= sel[i];
			if (c <= 0.0f) continue;
			float a = c * op;
			float *px = buf + i * 4;
			if (s->b.erase) {
				if (s->erase_to_color) composite(BLEND_NORMAL, px, s->erase_color, a, px);
				else px[3] *= 1.0f - a;
			} else if (s->lock_alpha) {
				composite_atop(s->b.mode, px, src, a, px);
			} else if (s->b.mode == BLEND_DISSOLVE) {
				float keep = dither_noise(r.x0 + x, r.y0 + y) < a ? 1.0f : 0.0f;
				composite(BLEND_NORMAL, px, src, keep, px);
			} else {
				composite(s->b.mode, px, src, a, px);
			}
		}
	}
	surface_write_rgba_region(target, r, buf);
	xfree(buf);
	xfree(sel);
	PC_ZONE_END();
}

static Rect stroke_add_impl(StrokeRenderer *s, StrokePoint p, Surface *target) {
	if (cphoto_env_on("CPHOTO_PAINT_DYNAMICS") && s->b.smoothing > 0.0f) {
		if (!s->has_smooth) {
			s->smooth_x = p.x; s->smooth_y = p.y; s->smooth_pr = p.pressure; s->has_smooth = true;
		} else {
			double a = fclamp(1.0 - s->b.smoothing * 0.85, 0.05, 1.0);
			s->smooth_x += (p.x - s->smooth_x) * a;
			s->smooth_y += (p.y - s->smooth_y) * a;
			s->smooth_pr += (float)a * (p.pressure - s->smooth_pr);
			p.x = s->smooth_x; p.y = s->smooth_y; p.pressure = s->smooth_pr;
		}
	}
	Rect dmg = { 0, 0, 0, 0 };
	if (!s->has_last) {
		dmg = place_dab(s, p.x, p.y, p.pressure, p.tilt_x, p.tilt_y, p.rotation);
		s->last = p;
		s->has_last = true;
		s->carry = dab_interval(s, p.pressure);
	} else {
		double dx = p.x - s->last.x, dy = p.y - s->last.y;
		double len = sqrt(dx * dx + dy * dy);
		if (len <= 0.0) return dmg;
		double pos = s->carry;
		int guard = 0;
		while (pos <= len && guard++ < 100000) {
			double t = pos / len;
			float pr = s->last.pressure + (float)t * (p.pressure - s->last.pressure);
			float tx = s->last.tilt_x + (float)t * (p.tilt_x - s->last.tilt_x);
			float ty = s->last.tilt_y + (float)t * (p.tilt_y - s->last.tilt_y);
			float dr = fmodf(p.rotation - s->last.rotation + 540.0f, 360.0f) - 180.0f;
			float rt = s->last.rotation + (float)t * dr;
			dmg = rect_union(dmg, place_dab(s, s->last.x + dx * t, s->last.y + dy * t, pr, tx, ty, rt));
			pos += dab_interval(s, pr);
		}
		s->carry = pos - len;
		s->last = p;
	}
	if (!rect_is_empty(dmg)) {
		apply(s, dmg, target); /* mask_mode picks the grayscale path */
		s->bounds = rect_union(s->bounds, dmg);
	}
	return dmg;
}

Rect stroke_add(StrokeRenderer *s, StrokePoint p, Surface *target) {
	PC_ZONE_BEGIN("paint.stroke_add", CAT_CPU);
	Rect r = stroke_add_impl(s, p, target);
	PC_ZONE_END();
	return r;
}
