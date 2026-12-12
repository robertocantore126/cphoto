/* Renders a layer's effects into pixel layers (psd_fx.h). Port of photocraft-compose's
 * effects/{paint,bevel,composite}.rs, one effect at a time: build its coverage map over the layer's
 * bounds grown by the effect's reach, then write the colour through that map into a layer of its
 * own. Photoshop's stack order (bottom to top) is: drop shadows, outer glows, the outside parts of
 * strokes, an outer bevel, the layer, then its gradient and colour overlays, satin, inner glow,
 * inner shadow, the inside parts of strokes and the inner bevel. */
#define PC_MEM_TAG MEM_IO
#include "psd_fx.h"
#include "psd_fx_dist.h"
#include "psd_fx_map.h"
#include "compose.h"
#include "ops.h"
#include "psd_fx_cache.h"
#include <stdio.h>

#define FX_EPS (0.5f / 255.0f)

typedef struct {
	const Layer *src;
	const Document *d;
	Rect r;      /* document rect the maps cover */
	Rect sb;     /* the layer's own bounds: the frame an overlay's gradient runs in */
	int w, h;
	FxMap shape;
	FxMap dist_in, dist_out;
	bool has_dist_in, has_dist_out;
	const FxMap *stroke_d;
	bool stroke_in;
	double ax, ay; /* where linked patterns tile from: fxrp, else the shape's top-left */
	uint64_t shape_key;
} Ctx;

static const FxMap *ctx_dist(Ctx *c, bool to_inside) {
	if (to_inside) {
		if (!c->has_dist_in) { c->dist_in = fxmap_dist(&c->shape, true); c->has_dist_in = true; }
		return &c->dist_in;
	}
	if (!c->has_dist_out) { c->dist_out = fxmap_dist(&c->shape, false); c->has_dist_out = true; }
	return &c->dist_out;
}

static float fx_angle_of(const Ctx *c, const FxEffect *e) {
	return (e->use_global_light && c->d) ? c->d->global_light_angle : e->angle;
}

static float fx_alt_of(const Ctx *c, const FxEffect *e) {
	return (e->use_global_light && c->d) ? c->d->global_light_altitude : e->altitude;
}

typedef struct { int paint; float width, depth; bool pillow; } BevelGeom; /* paint: 0 in, 1 out, 2 both */

/* ---- maps ---- */

/* Where an effect lit from `angle` at `distance` falls, in whole pixels, rounded as Photoshop
 * does: the angle is the light's, and the effect falls away from it (120deg puts a drop shadow
 * down and right). The fixtures set useGlobalLight false, so the angle here is the one that
 * rendered; with global light on Photoshop stores a stale `lagl` and this is the best the file
 * offers. */
static void offset_of(float angle, float distance, float *dx, float *dy) {
	float a = angle * 3.14159265f / 180.0f;
	*dx = roundf(-cosf(a) * distance);
	*dy = roundf(sinf(a) * distance);
}

static FxMap map_shadow(const Ctx *c, const FxEffect *e, bool inner) {
	FxMap src = fxmap_new(c->w, c->h, 0.0f), m = fxmap_new(c->w, c->h, 0.0f);
	if (inner) for (size_t i = 0; i < (size_t)c->w * c->h; i++) src.v[i] = 1.0f - c->shape.v[i];
	else fxmap_copy(&src, &c->shape);
	float dx, dy, aa = fx_aa_shift(e->anti_alias, &e->contour, e->size, e->spread);
	float *lut = xmalloc(sizeof(float) * FX_LUT_LEN);
	offset_of(fx_angle_of(c, e), e->distance, &dx, &dy);
	fxmap_shift(&m, &src, dx + aa, dy + aa, inner ? 1.0f : 0.0f);
	fxmap_dilate(&m, roundf(e->size * e->spread));
	if (inner && e->size == 1.0f && e->spread == 0.0f) fxmap_size_one_blur(&m);
	else fxmap_tent(&m, e->size * (1.0f - e->spread));
	fxmap_apply_lut(&m, fx_contour_lut(&e->contour, lut), lut);
	xfree(lut);
	fxmap_noise(&m, e->noise, c->r.x0, c->r.y0);
	if (inner) for (size_t i = 0; i < (size_t)c->w * c->h; i++) m.v[i] *= c->shape.v[i];
	fxmap_free(&src);
	return m;
}

static FxMap map_glow(Ctx *c, const FxEffect *e, bool inner) {
	FxMap src = fxmap_new(c->w, c->h, 0.0f), m = fxmap_new(c->w, c->h, 0.0f);
	float *lut = xmalloc(sizeof(float) * FX_LUT_LEN);
	if (inner) for (size_t i = 0; i < (size_t)c->w * c->h; i++) src.v[i] = 1.0f - c->shape.v[i];
	else fxmap_copy(&src, &c->shape);
	if (e->precise) {
		float solid = e->size * e->spread, soft = fmaxf(e->size + 1.0f - solid, 1e-3f);
		const FxMap *d = ctx_dist(c, !inner);
		for (size_t i = 0; i < (size_t)c->w * c->h; i++) {
			float v = d->v[i] + 0.5f;
			m.v[i] = v <= solid ? 1.0f : 0.5f * (1.0f - fclamp((v - solid) / soft, 0.0f, 1.0f));
		}
	} else {
		fxmap_copy(&m, &src);
		fxmap_dilate(&m, roundf(e->size * e->spread));
		if (e->size == 1.0f && e->spread == 0.0f && (!inner || !e->from_center)) fxmap_size_one_blur(&m);
		else fxmap_tent(&m, e->size * (1.0f - e->spread));
	}
	fxmap_apply_lut(&m, fx_lut_glow(e, inner, lut), lut);
	xfree(lut);
	if (inner && e->from_center) for (size_t i = 0; i < (size_t)c->w * c->h; i++) m.v[i] = 1.0f - m.v[i];
	float na = (inner && !e->precise && !e->from_center && e->noise > 0.0f) ? sqrtf(e->noise) : e->noise;
	fxmap_noise(&m, na, c->r.x0, c->r.y0);
	if (inner) for (size_t i = 0; i < (size_t)c->w * c->h; i++) m.v[i] *= c->shape.v[i];
	fxmap_free(&src);
	return m;
}

static FxMap map_satin(const Ctx *c, const FxEffect *e) {
	FxMap a = fxmap_new(c->w, c->h, 0.0f), b = fxmap_new(c->w, c->h, 0.0f), m = fxmap_new(c->w, c->h, 0.0f);
	float dx, dy, aa = fx_satin_aa_shift(e->anti_alias, &e->contour, e->size);
	float *lut = xmalloc(sizeof(float) * FX_LUT_LEN);
	offset_of(e->angle, fmaxf(e->distance, 1.0f), &dx, &dy);
	fxmap_shift(&a, &c->shape, dx + aa, dy + aa, 0.0f);
	fxmap_shift(&b, &c->shape, -dx + aa, -dy + aa, 0.0f);
	if (e->size == 1.0f) { fxmap_size_one_blur(&a); fxmap_size_one_blur(&b); }
	else { fxmap_tent(&a, e->size); fxmap_tent(&b, e->size); }
	for (size_t i = 0; i < (size_t)c->w * c->h; i++) m.v[i] = fabsf(a.v[i] - b.v[i]);
	fxmap_apply_lut(&m, fx_lut_satin(&e->contour, lut), lut);
	xfree(lut);
	for (size_t i = 0; i < (size_t)c->w * c->h; i++)
		m.v[i] = (e->invert ? 1.0f - m.v[i] : m.v[i]) * c->shape.v[i];
	fxmap_free(&a);
	fxmap_free(&b);
	return m;
}

static void stroke_widths(const FxEffect *e, float *in_w, float *out_w) {
	*in_w = e->stroke_pos == FX_STROKE_OUTSIDE ? 0.0f : e->stroke_pos == FX_STROKE_CENTER ? e->size * 0.5f : e->size;
	*out_w = e->stroke_pos == FX_STROKE_INSIDE ? 0.0f : e->stroke_pos == FX_STROKE_CENTER ? e->size * 0.5f : e->size;
}

/* Drop isolated faint alpha specks (< 2% with no >= 4% neighbour) so brush fringe noise does not
 * grow into detached stroke dots. */
static FxMap stroke_clean_shape(const FxMap *s) {
	FxMap o = fxmap_new(s->w, s->h, 0.0f);
	if (!o.v) return o;
	for (int y = 0; y < s->h; y++)
		for (int x = 0; x < s->w; x++) {
			float a = fxmap_at(s, x, y);
			if (a <= FX_EPS) continue;
			if (a < 0.02f) {
				float mx = 0.0f;
				for (int dy = -1; dy <= 1; dy++)
					for (int dx = -1; dx <= 1; dx++)
						mx = fmaxf(mx, fxmap_at(s, x + dx, y + dy));
				if (mx < 0.04f) continue;
			}
			o.v[(size_t)y * s->w + x] = a;
		}
	return o;
}

static FxMap map_stroke(const Ctx *c, const FxEffect *e, bool inside, FxMap *out_d) {
	float in_w, out_w, width;
	FxMap m = fxmap_new(c->w, c->h, 0.0f);
	stroke_widths(e, &in_w, &out_w);
	width = inside ? in_w : out_w;
	if (width <= 0.0f) return m;
	FxMap clean = stroke_clean_shape(&c->shape);
	const FxMap *sh = clean.v ? &clean : &c->shape;
	FxMap d = inside ? fxmap_chamfer(sh, true)
		: (width >= 20.0f ? fxmap_dist(sh, true) : fxmap_chamfer(sh, false));
	float fill = c->src ? fclamp(c->src->fill_opacity, 0.0f, 1.0f) : 1.0f;
	for (size_t i = 0; i < (size_t)c->w * c->h; i++) {
		float a = sh->v[i];
		bool within = a > FX_EPS;
		if (!inside && within) {
			float den = 1.0f - fminf(a, 1.0f) * fill;
			m.v[i] = den > 1e-6f ? fclamp((1.0f - fminf(a, 1.0f)) / den, 0.0f, 1.0f) : 0.0f;
			continue;
		}
		if (within != inside) continue;
		m.v[i] = fclamp(width + 0.5f - d.v[i], 0.0f, 1.0f);
	}
	if (out_d) *out_d = d;
	else fxmap_free(&d);
	fxmap_free(&clean);
	return m;
}

static FxMap map_full(const Ctx *c) {
	FxMap m = fxmap_new(c->w, c->h, 0.0f);
	for (size_t i = 0; i < (size_t)c->w * c->h; i++) m.v[i] = c->shape.v[i] > FX_EPS ? 1.0f : 0.0f;
	return m;
}

/* ---- bevel ---- */

static void bevel_geom(const FxEffect *e, BevelGeom *g, float *depth) {
	float size = fmaxf(e->size, 1.0f);
	bool emboss = e->bevel_style == FX_BEVEL_EMBOSS || e->bevel_style == FX_BEVEL_PILLOW;
	g->paint = e->bevel_style == FX_BEVEL_OUTER ? 1 : emboss ? 2 : 0;
	g->width = emboss ? ceilf(size * 0.5f) : size;
	g->pillow = e->bevel_style == FX_BEVEL_PILLOW;
	*depth = e->depth * (e->tech == FX_TECH_SMOOTH ? g->width : size * 0.5f) * (e->bevel_up ? 1.0f : -1.0f);
}

/* Chiselled height from the two distance fields (bevel.rs bevel_chisel_h, measured on Photoshop 27). */
static float chisel_h(int paint, float size, float din, float dout, bool soft) {
	float ramp = size + 1.0f;
	if (paint == 1) {
		if (!soft) {
			float top = (size + 2.0f) / ramp;
			return dout > 0.0f ? fclamp((size + 1.5f - dout) / ramp, 0.0f, top) : top;
		}
		return dout > 0.0f ? 1.0f - fclamp((dout + 0.5f) / ramp, 0.0f, 1.0f) : (size + 2.0f) / ramp;
	}
	if (paint == 2) {
		float half = size * 0.5f + 0.5f;
		return din > 0.0f ? 0.5f + 0.5f * fclamp(din / half, 0.0f, 1.0f) : 0.5f - 0.5f * fclamp(dout / half, 0.0f, 1.0f);
	}
	if (!soft) return din > 0.0f ? fclamp((din + 0.5f) / ramp, 0.0f, 1.0f) : 0.0f;
	return din > 0.0f ? fclamp((din + 1.5f) / ramp, 0.0f, (size + 2.0f) / ramp) : 0.0f;
}

/* The height profile through the bevel's Contour element, before any soften. */
static void bevel_contour(FxMap *h, const FxEffect *e) {
	float *lut = xmalloc(sizeof(float) * FX_LUT_LEN);
	fxmap_apply_lut(h, fx_contour_lut(&e->contour, lut), lut);
	xfree(lut);
}

static FxMap bevel_height(const Ctx *c, const FxEffect *e, const BevelGeom *g) {
	float size = fmaxf(e->size, 1.0f);
	if (e->tech == FX_TECH_SMOOTH) {
		FxMap m = fxmap_new(c->w, c->h, 0.0f);
		fxmap_copy(&m, &c->shape);
		fxmap_tent(&m, g->width);
		bevel_contour(&m, e);
		return m;
	}
	FxMap m = fxmap_new(c->w, c->h, 0.0f);
	/* The fields are refined where the edge is anti-aliased, so a chisel's ramps stay planar across
	 * an oblique edge instead of following the pixel staircase (distance.rs bevel_dist_*). */
	FxSharp sh = fxsharp_find(&c->shape);
	FxMap din = fxmap_bevel_dist(&c->shape, &sh, true, size), dout = fxmap_bevel_dist(&c->shape, &sh, false, size);
	bool soft = e->tech == FX_TECH_CHISEL_SOFT;
	/* Soften rounds the ramps where they end (at the top of the bevel, and past the shape for the
	 * styles that paint there) but not at the shape's edge, where Photoshop keeps the slope: blurring
	 * the height would shave it (a chisel's height is 0 all round the shape), so the blur runs over
	 * the one signed distance that continues across the edge instead. */
	if (e->soften >= 1.0f && !soft) {
		for (size_t i = 0; i < (size_t)c->w * c->h; i++) m.v[i] = din.v[i] > 0.0f ? din.v[i] : -dout.v[i];
		fxmap_tent(&m, e->soften);
		for (size_t i = 0; i < (size_t)c->w * c->h; i++) {
			din.v[i] = m.v[i];
			dout.v[i] = -m.v[i];
		}
	}
	for (size_t i = 0; i < (size_t)c->w * c->h; i++) m.v[i] = chisel_h(g->paint, size, din.v[i], dout.v[i], soft);
	if (soft && g->paint == 2) fxmap_tent(&m, fmaxf(e->size * 0.25f, 1.0f));
	bevel_contour(&m, e);
	fxsharp_free(&sh);
	fxmap_free(&din);
	fxmap_free(&dout);
	return m;
}

/* A pixel is on the bevel where its height is raised; emboss styles and the outer chisel styles
 * also shade the last pixel past the blur's reach, which still slopes (bevel.rs bevel_maps). */
static bool on_bevel(const FxMap *h, int x, int y, bool reach_past) {
	if (fxmap_at(h, x, y) > 1e-5f) return true;
	if (!reach_past) return false;
	return fxmap_at(h, x + 1, y) > 1e-5f || fxmap_at(h, x - 1, y) > 1e-5f
		|| fxmap_at(h, x, y + 1) > 1e-5f || fxmap_at(h, x, y - 1) > 1e-5f;
}

/* One shading pass: 0 paints the shape (times its alpha), 1 the band just outside it. */
static void bevel_shade(const Ctx *c, const FxEffect *e, const FxMap *h, float depth, int region, bool reach_past, FxMap *hi, FxMap *sh) {
	float light[3], se, *gloss = xmalloc(sizeof(float) * FX_LUT_LEN);
	int has_gloss = fx_contour_lut(&e->gloss, gloss);
	float a = fx_angle_of(c, e) * 3.14159265f / 180.0f, al = fx_alt_of(c, e) * 3.14159265f / 180.0f;
	light[0] = cosf(a) * cosf(al);
	light[1] = -sinf(a) * cosf(al);
	light[2] = se = sinf(al);
	for (int y = 0; y < c->h; y++)
		for (int x = 0; x < c->w; x++) {
			size_t i = (size_t)y * c->w + x;
			float gx = (fxmap_at(h, x + 1, y) - fxmap_at(h, x - 1, y)) * 0.5f * depth;
			float gy = (fxmap_at(h, x, y + 1) - fxmap_at(h, x, y - 1)) * 0.5f * depth;
			float len = sqrtf(gx * gx + gy * gy + 1.0f);
			float shade = (-gx * light[0] - gy * light[1] + light[2]) / len;
			float cover = region == 0 ? c->shape.v[i] : (c->shape.v[i] < 1.0f - FX_EPS && on_bevel(h, x, y, reach_past) ? 1.0f : 0.0f);
			float k = (has_gloss ? fx_lut(gloss, shade) : shade) - se;
			if (k > 0.0f) hi->v[i] = fclamp(k / fmaxf(1.0f - se, 1e-3f), 0.0f, 1.0f) * cover;
			else sh->v[i] = fclamp(-k / fmaxf(se, 1e-3f), 0.0f, 1.0f) * cover;
		}
	xfree(gloss);
}

/* Texture element (bevel.rs bevel_height): the pattern's luminance x alpha as extra height,
 * scaled so a full-contrast step at 100 % depth slopes like the bevel at its depth. */
static bool apply_doc_tex(FxMap *h, const Ctx *c, const FxEffect *e, const BevelGeom *g, float depth) {
	const DocPattern *t = doc_pattern_find(c->d, e->tex_id);
	if (!t) return false;
	float unit = fabsf(e->depth) > 1e-6f ? fmaxf(fabsf(depth / e->depth), 1e-3f) : fmaxf(g->width, 1.0f);
	float k = e->tex_depth / unit;
	FxPatPlace p = fx_pat_place(c->ax, c->ay, e->tex_link, e->tex_phase, e->tex_scale, 0.0f);
	float q[4];
	for (int y = 0; y < c->h; y++)
		for (int x = 0; x < c->w; x++) {
			fx_pat_sample(t, &p, c->r.x0 + x, c->r.y0 + y, q);
			float l = (0.299f * q[0] + 0.587f * q[1] + 0.114f * q[2]) * q[3];
			h->v[(size_t)y * c->w + x] += k * (e->tex_invert ? 1.0f - l : l);
		}
	return true;
}

static void apply_bevel_tex(FxMap *h, const Ctx *c, const FxEffect *e, const BevelGeom *g, float depth) {
	if (!e->bevel_tex) return;
	if (e->tex_id[0]) { apply_doc_tex(h, c, e, g, depth); return; }
	float fg[4] = { 1, 1, 1, 1 }, bg[4] = { 0, 0, 0, 1 };
	PatternTile pt;
	int pk = (e->tex_pat >= 0 && e->tex_pat < PAT_CUSTOM) ? e->tex_pat : 0;
	op_pattern_generate((PatternKind)pk, NULL, fg, bg, &pt);
	if (!pt.rgba || pt.w <= 0 || pt.h <= 0) { pattern_tile_free(&pt); return; }
	float inv_s = 1.0f / fmaxf(e->tex_scale, 0.05f);
	for (int y = 0; y < c->h; y++)
		for (int x = 0; x < c->w; x++) {
			int px = ((int)floorf((float)(c->r.x0 + x) * inv_s) % pt.w + pt.w) % pt.w;
			int py = ((int)floorf((float)(c->r.y0 + y) * inv_s) % pt.h + pt.h) % pt.h;
			const uint8_t *q = pt.rgba + ((size_t)py * pt.w + px) * 4;
			float lum = (0.299f * q[0] + 0.587f * q[1] + 0.114f * q[2]) / 255.0f;
			if (e->tex_invert) lum = 1.0f - lum;
			size_t idx = (size_t)y * c->w + x;
			h->v[idx] = fclamp(h->v[idx] + (lum - 0.5f) * e->tex_depth * 0.5f, 0.0f, 1.0f);
		}
	pattern_tile_free(&pt);
}

static void bevel_maps(const Ctx *c, const FxEffect *e, FxMap *hi, FxMap *sh) {
	BevelGeom g;
	float depth;
	bevel_geom(e, &g, &depth);
	FxMap h = bevel_height(c, e, &g);
	apply_bevel_tex(&h, c, e, &g, depth);
	bool reach_past = g.paint == 2 || (g.paint == 1 && e->tech != FX_TECH_SMOOTH);
	/* Soften rounds the smooth height map, whose tent already ends in a slope; over a chisel's
	 * linear ramps it would shave the slope at the shape's edge instead, where Photoshop keeps it
	 * (probe_fx_params: the corner shading of bevel-chisel matches only without it). */
	if (e->soften >= 1.0f && e->tech != FX_TECH_CHISEL_HARD) fxmap_tent(&h, e->soften);
	if (g.paint != 2) {
		bevel_shade(c, e, &h, depth, g.paint, reach_past, hi, sh);
	} else {
		/* Emboss styles paint both halves: the inside one over the shape (its alpha), the outside
		 * one in the band past the edge (a pillow faces the other way). */
		FxMap ho = fxmap_new(c->w, c->h, 0.0f), so = fxmap_new(c->w, c->h, 0.0f);
		bevel_shade(c, e, &h, depth, 0, reach_past, hi, sh);
		bevel_shade(c, e, &h, g.pillow ? -depth : depth, 1, reach_past, &ho, &so);
		for (size_t i = 0; i < (size_t)c->w * c->h; i++) {
			float s = fclamp(c->shape.v[i], 0.0f, 1.0f);
			float a = hi->v[i], b = sh->v[i];
			hi->v[i] = (c->shape.v[i] > FX_EPS ? a : 0.0f) + ho.v[i] * (1.0f - s);
			sh->v[i] = (c->shape.v[i] > FX_EPS ? b : 0.0f) + so.v[i] * (1.0f - s);
		}
		fxmap_free(&ho);
		fxmap_free(&so);
	}
	fxmap_free(&h);
}

/* ---- planes ---- */

static FxPlane *slot(FxStack *st, bool over, BlendMode blend, float opacity) {
	int n = over ? st->nover : st->next;
	FxPlane *p;
	if (n >= FX_MAX_LAYERS) return NULL;
	p = over ? &st->over[st->nover] : &st->ext[st->next];
	memset(p, 0, sizeof *p);
	surface_init(&p->pixels, pf_make(MODE_RGB, SAMPLE_U8, true), NULL);
	p->blend = blend;
	p->opacity = fclamp(opacity, 0.0f, 1.0f);
	if (over) st->nover++;
	else st->next++;
	return p;
}

static void sample_pat(const PatternTile *pt, float scale, float angle_deg, int x, int y, float out[4]) {
	float sc = fmaxf(scale, 0.05f);
	float rad = -angle_deg * 3.14159265f / 180.0f, cs = cosf(rad), sn = sinf(rad);
	float fx = ((float)x * cs - (float)y * sn) / sc;
	float fy = ((float)x * sn + (float)y * cs) / sc;
	int px = ((int)floorf(fx) % pt->w + pt->w) % pt->w;
	int py = ((int)floorf(fy) % pt->h + pt->h) % pt->h;
	const uint8_t *q = pt->rgba + ((size_t)py * pt->w + px) * 4;
	out[0] = q[0] / 255.0f; out[1] = q[1] / 255.0f; out[2] = q[2] / 255.0f; out[3] = q[3] / 255.0f;
}

/* Writes colour x coverage over the rect; tiles with no coverage are not created. */
static void fill_plane(FxPlane *p, const Ctx *c, const FxMap *m, const float rgb[3], const FxGradient *grad, const FxEffect *pat_fx) {
	float rgba[4];
	PatternTile pt = { 0 };
	FxGradLut glut;
	if (grad) op_gradient_lut_build(grad, &glut);
	bool use_pat = pat_fx && (pat_fx->kind == FX_PATTERN_OVERLAY || (pat_fx->kind == FX_STROKE && pat_fx->fill_type == 2));
	/* the document's own pattern (PSD import): sampled as Photoshop places it */
	const DocPattern *dp = use_pat && pat_fx->pat_id[0] ? doc_pattern_find(c->d, pat_fx->pat_id) : NULL;
	FxPatPlace place;
	if (dp) place = fx_pat_place(c->ax, c->ay, pat_fx->pat_link, pat_fx->pat_phase, pat_fx->pat_scale, pat_fx->pat_angle);
	else if (use_pat && pat_fx->pat_id[0]) return; /* its pattern is gone: an empty plane, never a stand-in */
	if (use_pat && !dp) {
		float fg[4] = { pat_fx->rgb[0], pat_fx->rgb[1], pat_fx->rgb[2], 1.0f };
		float bg[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
		int pk = (pat_fx->pat_kind >= 0 && pat_fx->pat_kind < PAT_CUSTOM) ? pat_fx->pat_kind : 0;
		op_pattern_generate((PatternKind)pk, NULL, fg, bg, &pt);
	}
	Rect grad_sb = c->sb;
	/* Align with Layer off: Photoshop spans the gradient over the canvas, so it slides under a
	 * moved layer instead of travelling with it */
	if (grad && pat_fx && pat_fx->kind == FX_GRADIENT_OVERLAY && !pat_fx->grad.align && c->d)
		grad_sb = rect_make(0, 0, c->d->w, c->d->h);
	float glow_gain = 1.0f, in_w = 0.0f, out_w = 0.0f;
	bool is_glow = pat_fx && (pat_fx->kind == FX_OUTER_GLOW || pat_fx->kind == FX_INNER_GLOW);
	bool is_burst = grad && pat_fx && pat_fx->kind == FX_STROKE && grad->style == FX_GRAD_SHAPE_BURST && c->stroke_d && c->stroke_d->v;
	if (is_glow) {
		float r = isfinite(pat_fx->range) ? fclamp(pat_fx->range, 0.01f, 1.0f) : 1.0f;
		glow_gain = 1.0f / (r * r);
	} else if (pat_fx && pat_fx->kind == FX_STROKE) {
		stroke_widths(pat_fx, &in_w, &out_w);
		int g = imax(0, (int)ceilf(fminf(out_w, FX_REACH_MAX)) - 1);
		grad_sb = rect_make(c->sb.x0 - g, c->sb.y0 - g, c->sb.x1 + g, c->sb.y1 + g);
	}
	bool solid_only = !use_pat && !grad;
	if (solid_only) {
		surface_init(&p->pixels, pf_make(MODE_GRAYSCALE, SAMPLE_U8, false), NULL);
		p->is_solid = true;
		p->solid_rgb[0] = rgb[0]; p->solid_rgb[1] = rgb[1]; p->solid_rgb[2] = rgb[2];
	}
	for (int ty = tile_of(c->r.y0); ty <= tile_of(c->r.y1 - 1); ty++)
		for (int tx = tile_of(c->r.x0); tx <= tile_of(c->r.x1 - 1); tx++) {
			Rect tr = rect_isect(tile_rect(tx, ty), c->r);
			bool any = false;
			for (int y = tr.y0; y < tr.y1 && !any; y++)
				for (int x = tr.x0; x < tr.x1; x++)
					if (fxmap_at(m, x - c->r.x0, y - c->r.y0) > 0.0f) { any = true; break; }
			if (!any) continue;
			Tile *t = surface_tile_mut(&p->pixels, tx, ty);
			uint8_t *d = tile_pin_mut(t);
			for (int y = tr.y0; y < tr.y1; y++)
				for (int x = tr.x0; x < tr.x1; x++) {
					size_t at = (size_t)(y - c->r.y0) * c->w + (size_t)(x - c->r.x0);
					float a = fclamp(m->v[at], 0.0f, 1.0f);
					size_t idx = (size_t)(y & (TILE_SIZE - 1)) * TILE_SIZE + (x & (TILE_SIZE - 1));
					if (solid_only) {
						d[idx] = a > 0.0f ? (uint8_t)(a * 255.0f + 0.5f) : 0;
						continue;
					}
					uint8_t *o = d + idx * 4;
					if (a <= 0.0f) { o[0] = o[1] = o[2] = o[3] = 0; continue; }
					float col[3] = { rgb[0], rgb[1], rgb[2] };
					if (dp) {
						fx_pat_sample(dp, &place, x, y, rgba);
						col[0] = rgba[0]; col[1] = rgba[1]; col[2] = rgba[2];
						a *= rgba[3];
					} else if (use_pat && pt.rgba) {
						sample_pat(&pt, pat_fx->pat_scale, pat_fx->pat_angle, x, y, rgba);
						col[0] = rgba[0]; col[1] = rgba[1]; col[2] = rgba[2];
						a *= rgba[3];
					} else if (grad) {
						float t;
						if (is_glow) {
							t = fclamp(1.0f - a + (pat_fx->jitter > 0.0f ? (fx_hash(x, y) - 0.5f) * pat_fx->jitter : 0.0f), 0.0f, 1.0f);
							a = fmin2(a * glow_gain, 1.0f);
						} else if (is_burst) {
							bool ctr = pat_fx->stroke_pos == FX_STROKE_CENTER;
							float dv = c->stroke_d->v[at];
							t = fx_shape_burst_t(c->stroke_in ? (ctr ? in_w - dv : dv) : (out_w - dv), pat_fx->size, ctr);
							if (grad->reverse) t = 1.0f - t;
						} else {
							t = fx_gradient_t(grad, (float)x + 0.5f, (float)y + 0.5f, grad_sb);
						}
						op_gradient_lut_sample(&glut, t, rgba);
						float dn = grad->dither ? (fx_hash(x, y) - 0.5f) / 255.0f : 0.0f;
						col[0] = rgba[0] + dn; col[1] = rgba[1] + dn; col[2] = rgba[2] + dn;
						a *= rgba[3];
					}
					o[0] = (uint8_t)(fclamp(col[0], 0.0f, 1.0f) * 255.0f + 0.5f);
					o[1] = (uint8_t)(fclamp(col[1], 0.0f, 1.0f) * 255.0f + 0.5f);
					o[2] = (uint8_t)(fclamp(col[2], 0.0f, 1.0f) * 255.0f + 0.5f);
					o[3] = (uint8_t)(a * 255.0f + 0.5f);
				}
			tile_unpin_mut(t);
		}
	if (pt.rgba) pattern_tile_free(&pt);
}

static void add_map(FxStack *st, const Ctx *c, const FxEffect *e, const FxMap *m, bool over,
	const float rgb[3], const FxGradient *grad, BlendMode blend, float opacity, const char *what) {
	bool any = false;
	(void)what;
	if (!m->v || opacity <= 0.0f) return;
	for (size_t i = 0; i < (size_t)m->w * (size_t)m->h && !any; i++) any = m->v[i] > 0.0f;
	if (!any) return; /* an empty half of a stroke is not a plane */
	FxPlane *p = slot(st, over, blend, opacity);
	if (!p) return;
	if (e && e->kind == FX_COLOR_OVERLAY && !e->has_grad && e->blend == BLEND_NORMAL && c->src &&
		!c->src->blend_interior && c->src->fill_opacity >= 1.0f &&
		(c->src->blend == BLEND_NORMAL || c->src->blend == BLEND_PASS_THROUGH) &&
		!c->src->mask_hides_fx && c->src->knockout == 0) {
		p->is_solid = true;
		p->no_pixels = true;
		p->solid_rgb[0] = rgb[0]; p->solid_rgb[1] = rgb[1]; p->solid_rgb[2] = rgb[2];
		return;
	}
	fill_plane(p, c, m, rgb, grad, e);
}

/* ---- the stack ---- */

static void build_ext(Ctx *c, const Fx *fx, FxStack *st) {
	static const FxKind KINDS[] = { FX_DROP_SHADOW, FX_OUTER_GLOW };
	for (size_t k = 0; k < sizeof KINDS / sizeof *KINDS; k++)
		for (int j = fx->n - 1; j >= 0; j--) {
			const FxEffect *e = &fx->e[j];
			if (!e->enabled || e->kind != KINDS[k]) continue;
			uint64_t ck = fxc_effect_key(c->shape_key, e, 1);
			if (fxc_get(ck, st, false, e)) continue;
			int prev = st->next;
			FxMap m = KINDS[k] == FX_DROP_SHADOW ? map_shadow(c, e, false) : map_glow(c, e, false);
			if (KINDS[k] == FX_DROP_SHADOW && e->knocks_out && c->src) {
				float see = (c->src->blend == BLEND_NORMAL || c->src->blend == BLEND_DISSOLVE || c->src->blend == BLEND_PASS_THROUGH)
					? (1.0f - fclamp(c->src->fill_opacity, 0.0f, 1.0f)) : 1.0f;
				fxmap_knockout(&m, &c->shape, see);
			} else if (KINDS[k] == FX_OUTER_GLOW && c->src) {
				fxmap_knockout(&m, &c->shape, 1.0f - fclamp(c->src->fill_opacity, 0.0f, 1.0f));
			}
			add_map(st, c, e, &m, false, e->rgb, (KINDS[k] == FX_OUTER_GLOW && e->has_grad) ? &e->grad : NULL, (BlendMode)e->blend, e->opacity, KINDS[k] == FX_DROP_SHADOW ? "Drop Shadow" : "Outer Glow");
			if (st->next > prev) fxc_put(ck, &st->ext[prev], st->next - prev);
			fxmap_free(&m);
		}
	for (int j = fx->n - 1; j >= 0; j--) {
		const FxEffect *e = &fx->e[j];
		if (!e->enabled || e->kind != FX_STROKE) continue;
		uint64_t ck = fxc_effect_key(c->shape_key, e, 2);
		if (fxc_get(ck, st, false, e)) continue;
		int prev = st->next;
		FxMap ds = { 0 };
		FxMap m = map_stroke(c, e, false, (e->has_grad && e->grad.style == FX_GRAD_SHAPE_BURST) ? &ds : NULL);
		c->stroke_d = ds.v ? &ds : NULL;
		c->stroke_in = false;
		add_map(st, c, e, &m, false, e->rgb, e->has_grad ? &e->grad : NULL, (BlendMode)e->blend, e->opacity, "Stroke");
		if (st->next > prev) fxc_put(ck, &st->ext[prev], st->next - prev);
		c->stroke_d = NULL;
		fxmap_free(&ds);
		fxmap_free(&m);
	}
	for (int j = fx->n - 1; j >= 0; j--) {
		const FxEffect *e = &fx->e[j];
		if (!e->enabled || e->kind != FX_BEVEL || e->bevel_style != FX_BEVEL_OUTER) continue;
		uint64_t ck = fxc_effect_key(c->shape_key, e, 3);
		if (fxc_get(ck, st, false, NULL)) continue;
		int prev = st->next;
		FxMap hi = fxmap_new(c->w, c->h, 0.0f), sh = fxmap_new(c->w, c->h, 0.0f);
		bevel_maps(c, e, &hi, &sh);
		add_map(st, c, e, &hi, false, e->hi_rgb, NULL, (BlendMode)e->hi_blend, e->hi_opacity, "Bevel Highlight");
		add_map(st, c, e, &sh, false, e->sh_rgb, NULL, (BlendMode)e->sh_blend, e->sh_opacity, "Bevel Shadow");
		if (st->next > prev) fxc_put(ck, &st->ext[prev], st->next - prev);
		fxmap_free(&hi);
		fxmap_free(&sh);
	}
}

static void build_over(Ctx *c, const Fx *fx, FxStack *st) {
	static const FxKind KINDS[] = { FX_PATTERN_OVERLAY, FX_GRADIENT_OVERLAY, FX_COLOR_OVERLAY, FX_SATIN, FX_INNER_GLOW, FX_INNER_SHADOW };
	for (size_t k = 0; k < sizeof KINDS / sizeof *KINDS; k++)
		for (int j = fx->n - 1; j >= 0; j--) {
			const FxEffect *e = &fx->e[j];
			if (!e->enabled || e->kind != KINDS[k]) continue;
			uint64_t ck = fxc_effect_key(c->shape_key, e, 4);
			if (fxc_get(ck, st, true, e)) continue;
			FxMap m = KINDS[k] == FX_INNER_GLOW ? map_glow(c, e, true) : KINDS[k] == FX_INNER_SHADOW ? map_shadow(c, e, true)
				: KINDS[k] == FX_SATIN ? map_satin(c, e) : map_full(c);
			int prev = st->nover;
			add_map(st, c, e, &m, true, e->rgb, e->has_grad ? &e->grad : NULL, (BlendMode)e->blend, e->opacity, "");
			if (st->nover > prev && KINDS[k] != FX_INNER_SHADOW) st->over[prev].in_interior_group = true;
			if (st->nover > prev) fxc_put(ck, &st->over[prev], st->nover - prev);
			fxmap_free(&m);
		}
	for (int j = fx->n - 1; j >= 0; j--) {
		const FxEffect *e = &fx->e[j];
		if (!e->enabled || e->kind != FX_STROKE) continue;
		uint64_t ck = fxc_effect_key(c->shape_key, e, 5);
		if (fxc_get(ck, st, true, e)) continue;
		int prev = st->nover;
		FxMap ds = { 0 };
		FxMap m = map_stroke(c, e, true, (e->has_grad && e->grad.style == FX_GRAD_SHAPE_BURST) ? &ds : NULL);
		c->stroke_d = ds.v ? &ds : NULL;
		c->stroke_in = true;
		add_map(st, c, e, &m, true, e->rgb, e->has_grad ? &e->grad : NULL, (BlendMode)e->blend, e->opacity, "Stroke");
		if (st->nover > prev) fxc_put(ck, &st->over[prev], st->nover - prev);
		c->stroke_d = NULL;
		fxmap_free(&ds);
		fxmap_free(&m);
	}
	for (int j = fx->n - 1; j >= 0; j--) {
		const FxEffect *e = &fx->e[j];
		if (!e->enabled || e->kind != FX_BEVEL || e->bevel_style == FX_BEVEL_OUTER) continue;
		uint64_t ck = (e->bevel_style != FX_BEVEL_STROKE) ? fxc_effect_key(c->shape_key, e, 6) : 0ULL;
		if (ck && fxc_get(ck, st, true, NULL)) continue;
		FxMap hi = fxmap_new(c->w, c->h, 0.0f), sh = fxmap_new(c->w, c->h, 0.0f);
		bool shades = e->bevel_style == FX_BEVEL_EMBOSS || e->bevel_style == FX_BEVEL_PILLOW;
		if (e->bevel_style == FX_BEVEL_STROKE) {
			FxMap band = fxmap_new(c->w, c->h, 0.0f);
			bool any_stroke = false, any_out = false;
			for (int si = fx->n - 1; si >= 0; si--) {
				const FxEffect *se = &fx->e[si];
				if (!se->enabled || se->kind != FX_STROKE) continue;
				any_stroke = true;
				float in_w, out_w; stroke_widths(se, &in_w, &out_w);
				if (out_w > 0.0f) any_out = true;
				FxMap sin = map_stroke(c, se, true, NULL), sout = map_stroke(c, se, false, NULL);
				for (size_t i = 0; i < (size_t)c->w * c->h; i++)
					band.v[i] = fmaxf(band.v[i], fclamp(sin.v[i] + sout.v[i], 0.0f, 1.0f));
				fxmap_free(&sin); fxmap_free(&sout);
			}
			if (any_stroke) {
				FxMap outline = fxmap_new(c->w, c->h, 0.0f), saved = c->shape;
				for (size_t i = 0; i < (size_t)c->w * c->h; i++)
					outline.v[i] = c->shape.v[i] > FX_EPS ? c->shape.v[i] : fmaxf(c->shape.v[i], band.v[i]);
				FxEffect ib = *e; ib.bevel_style = FX_BEVEL_INNER;
				c->shape = outline;
				bevel_maps(c, &ib, &hi, &sh);
				c->shape = saved;
				for (size_t i = 0; i < (size_t)c->w * c->h; i++) { hi.v[i] *= band.v[i]; sh.v[i] *= band.v[i]; }
				fxmap_free(&outline);
				shades = any_out;
			}
			fxmap_free(&band);
		} else {
			bevel_maps(c, e, &hi, &sh);
		}
		int from = st->nover;
		add_map(st, c, e, &hi, true, e->hi_rgb, NULL, (BlendMode)e->hi_blend, e->hi_opacity, "Bevel Highlight");
		add_map(st, c, e, &sh, true, e->sh_rgb, NULL, (BlendMode)e->sh_blend, e->sh_opacity, "Bevel Shadow");
		for (int k = from; k < st->nover; k++) st->over[k].shades_composite = shades;
		if (ck && st->nover > from) fxc_put(ck, &st->over[from], st->nover - from);
		fxmap_free(&hi);
		fxmap_free(&sh);
	}
}

/* How far an effect reaches beyond the layer's own pixels. */
static float fx_reach(const Fx *fx) {
	float m = 0.0f;
	for (int i = 0; i < fx->n; i++) {
		const FxEffect *e = &fx->e[i];
		if (!e->enabled) continue;
		float r = 0.0f;
		switch (e->kind) {
		case FX_DROP_SHADOW: case FX_INNER_SHADOW: r = fabsf(e->distance) + e->size; break;
		case FX_OUTER_GLOW: case FX_INNER_GLOW: r = e->size; break;
		case FX_STROKE: r = e->size; break;
		case FX_SATIN: r = fmaxf(e->distance, 1.0f) + e->size; break;
		case FX_BEVEL: r = e->size + e->soften; break;
		default: break;
		}
		if (isfinite(r)) m = fmaxf(m, r);
	}
	return fmin2(ceilf(m) + 2.0f, FX_REACH_MAX + 2.0f);
}

bool psd_fx_build(const Layer *src, const Fx *fx, const Document *d, FxStack *st, FxStats *stats, char *err, size_t cap) {
	if (!fx->on || fx->n == 0) return true;
	bool is_grp = src->kind == LAYER_GROUP;
	Rect sb = is_grp ? compose_group_bounds(d, src) : surface_content_bounds(&src->pixels);
	Rect tb = is_grp ? sb : surface_tile_bounds(&src->pixels);
	Rect mb = (src->has_mask && src->mask_enabled) ? surface_content_bounds(&src->mask) : rect_make(0, 0, 0, 0);
	Rect r = rect_isect(rect_is_empty(sb) ? mb : (rect_is_empty(mb) ? sb : rect_union(sb, mb)),
		rect_union(tb, surface_tile_bounds(&src->mask)));
	if (rect_is_empty(r)) return true;
	float grow = fx_reach(fx);
	r = rect_make((int)floorf((float)r.x0 - grow), (int)floorf((float)r.y0 - grow), (int)ceilf((float)r.x1 + grow), (int)ceilf((float)r.y1 + grow));
	/* C6 (PhotoCraft fx_cache.rs #1909): bound maps to canvas padded by 2*reach (preserving exact
	 * off-canvas bevel/shadow edges) and cap per-layer map build memory on giant documents. */
	bool was_clipped = false;
	if (d) {
		int pad = (int)ceilf(grow * 2.0f);
		Rect lim = rect_make(-pad, -pad, d->w + pad, d->h + pad);
		Rect unclipped = r;
		r = rect_isect(r, lim);
		was_clipped = r.x0 != unclipped.x0 || r.y0 != unclipped.y0 || r.x1 != unclipped.x1 || r.y1 != unclipped.y1;
		if (rect_is_empty(r)) { st->clipped = was_clipped; return true; }
		uint64_t rpx = (uint64_t)rect_w(r) * (uint64_t)rect_h(r);
		if (5ULL * rpx * 4ULL > (1ULL << 30)) {
			if (err && cap) snprintf(err, cap, "Layer effects skipped: layer exceeds 1 GB effect buffer limit");
			if (stats) fx_skipped_add(stats, "exceeds 1 GB effect buffer limit");
			return false;
		}
	}
	if (rect_is_empty(r)) return true;
	bool unlinked = false;
	for (int i = 0; i < fx->n && !unlinked; i++) {
		const FxEffect *e = &fx->e[i];
		if (!e->enabled) continue;
		if ((e->kind == FX_PATTERN_OVERLAY && !e->pat_link) || (e->kind == FX_GRADIENT_OVERLAY && !e->grad.align) ||
			(e->kind == FX_BEVEL && e->bevel_tex && !e->tex_link)) unlinked = true;
	}
	st->clipped = was_clipped || unlinked;
	Ctx c;
	memset(&c, 0, sizeof c);
	c.src = src;
	c.d = d;
	c.r = r;
	/* the frame a Gradient Overlay spans: the layer's content, as PhotoCraft's effects_frame (the
	 * tile bounds were up to 255 px wider a side and slid the gradient, weird-1 Layer 35) */
	c.sb = !rect_is_empty(sb) ? sb : tb;
	c.w = rect_w(r);
	c.h = rect_h(r);
	c.shape_key = fxc_shape_key(src, fx, d, r, c.sb);
	c.shape = fxmap_new(c.w, c.h, 0.0f);
	{
		int sh = imin(c.h, 256);
		float *rgba = xmalloc(sizeof(float) * 4 * (size_t)c.w * sh);
		float *cov = (src->has_mask && src->mask_enabled) ? xmalloc(sizeof(float) * (size_t)c.w * sh) : NULL;
		for (int y0 = 0; y0 < c.h; y0 += sh) {
			int bh = imin(sh, c.h - y0);
			Rect sr = rect_make(r.x0, r.y0 + y0, r.x1, r.y0 + y0 + bh);
			if (is_grp) compose_group_content(d, src, sr, rgba, NULL);
			else surface_read_rgba_region(&src->pixels, sr, rgba);
			size_t bn = (size_t)c.w * bh, off = (size_t)y0 * c.w;
			for (size_t i = 0; i < bn; i++) c.shape.v[off + i] = rgba[i * 4 + 3];
			if (cov) {
				surface_read_mask_region(&src->mask, sr, cov);
				for (size_t i = 0; i < bn; i++) c.shape.v[off + i] *= cov[i];
			}
		}
		xfree(cov);
		xfree(rgba);
	}
	bool any = false;
	int sx0 = c.w, sy0 = c.h;
	for (int y = 0; y < c.h; y++)
		for (int x = 0; x < c.w; x++)
			if (c.shape.v[(size_t)y * c.w + x] > FX_EPS) {
				any = true;
				if (x < sx0) sx0 = x;
				if (y < sy0) sy0 = y;
			}
	/* linked patterns tile from the effects reference point (PSD fxrp), else from the top-left of
	 * the layer's shape (photocraft-compose composite.rs: reference, else the shape bounds) */
	c.ax = fx->has_ref ? fx->ref[0] : (double)(c.r.x0 + sx0);
	c.ay = fx->has_ref ? fx->ref[1] : (double)(c.r.y0 + sy0);
	if (any) {
		build_ext(&c, fx, st);
		build_over(&c, fx, st);
	}
	if (c.has_dist_in) fxmap_free(&c.dist_in);
	if (c.has_dist_out) fxmap_free(&c.dist_out);
	fxmap_free(&c.shape);
	(void)stats;
	return true;
}

void psd_fx_stack_free(FxStack *st) {
	fx_stack_free(st);
}

bool layer_rebuild_fx_err(const Document *d, Layer *l, char *err, size_t cap) {
	if (!d || !l) return true;
	l->fx_skipped = false;
	bool fx_ok = layer_supports_fx(l);
	bool need = fx_ok && l->fx && l->fx->on && l->fx->n > 0;
	int li = l->parent_id ? doc_find_layer_by_id(d, l->id) : -1;
	bool anc_vis = li < 0 || doc_layer_ancestors_visible(d, li);
	if (!need || !l->visible || l->opacity <= 0.0f || !anc_vis) {
		fx_stack_release(l->fx_stack);
		l->fx_stack = NULL;
		l->fx_dirty = need;
		return true;
	}
	l->fx_dirty = false;
	fx_stack_release(l->fx_stack);
	l->fx_stack = NULL;
	FxStack *st = layer_fx_stack_mut(l);
	bool ok = psd_fx_build(l, l->fx, d, st, NULL, err, cap);
	if (!ok || (st->next == 0 && st->nover == 0)) {
		fx_stack_release(l->fx_stack);
		l->fx_stack = NULL;
	}
	if (!ok) l->fx_skipped = true;
	return ok;
}

void layer_rebuild_fx(const Document *d, Layer *l) {
	layer_rebuild_fx_err(d, l, NULL, 0);
}
