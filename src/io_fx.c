/* The layer-effects record of the .pcc format (07 and later): each effect packed into fixed 32-bit
 * words, the record length written first so a reader skips what it does not know and zero-fills
 * what an older file lacks; then, from 12, the effects reference point. */
#define PC_MEM_TAG MEM_IO
#include "io_tiles.h"
#include <string.h>

static bool wr(FILE *f, const void *p, size_t n) { return fwrite(p, 1, n, f) == n; }
static bool rd(FILE *f, void *p, size_t n) { return fread(p, 1, n, f) == n; }

#define FX_CONTOUR_WORDS (1 + FX_MAX_POINTS * 2)
#define FX_GRAD_WORDS (5 + FX_MAX_STOPS * 6 + 2)
/* 12: the document pattern an effect paints with (two ids) and where it tiles from */
#define FX_PAT_WORDS (FX_PAT_ID / 4 * 2 + 6)
/* 13: the gradient's method, smoothness, dither and midpoints (zero in older records: Classic,
 * midpoints at 50 %, no smoothing, as those drew) */
#define FX_GRAD2_WORDS (3 + FX_MAX_STOPS * 2)
/* knocks_out, anti_alias, 2 corner masks, contour/gloss names (8 words each) */
#define FX_EXT2_WORDS (2 + 2 + 16)
#define FX_EFF_WORDS (13 + 22 + FX_CONTOUR_WORDS * 2 + FX_GRAD_WORDS + 10 + FX_PAT_WORDS + FX_GRAD2_WORDS + FX_EXT2_WORDS)

static void pack_f(uint32_t *dst, float v) { memcpy(dst, &v, 4); }
static float unpack_f(const uint32_t *src) { float v; memcpy(&v, src, 4); return v; }

static void pack_contour(uint32_t *w, const FxContour *c) {
	w[0] = (uint32_t)iclamp(c->n, 0, FX_MAX_POINTS);
	for (int i = 0; i < FX_MAX_POINTS; i++) {
		pack_f(w + 1 + i, c->in[i]);
		pack_f(w + 1 + FX_MAX_POINTS + i, c->out[i]);
	}
}

static void unpack_contour(const uint32_t *w, FxContour *c) {
	c->n = iclamp((int32_t)w[0], 0, FX_MAX_POINTS);
	for (int i = 0; i < FX_MAX_POINTS; i++) {
		c->in[i] = unpack_f(w + 1 + i);
		c->out[i] = unpack_f(w + 1 + FX_MAX_POINTS + i);
	}
}

static void pack_fx_effect(const FxEffect *e, uint32_t *w) {
	memset(w, 0, FX_EFF_WORDS * 4);
	int p = 0;
	int iv[13] = {
		(int)e->kind, e->enabled ? 1 : 0, e->blend, e->from_center ? 1 : 0, e->stroke_pos,
		e->invert ? 1 : 0, e->precise ? 1 : 0, e->has_grad ? 1 : 0, e->bevel_style, e->tech,
		e->bevel_up ? 1 : 0, e->hi_blend, e->sh_blend
	};
	for (int i = 0; i < 13; i++) w[p++] = (uint32_t)(int32_t)iv[i];
	float fv[22] = {
		e->opacity, e->rgb[0], e->rgb[1], e->rgb[2],
		e->angle, e->distance, e->spread, e->size, e->range, e->noise, e->jitter,
		e->depth, e->soften, e->altitude,
		e->hi_rgb[0], e->hi_rgb[1], e->hi_rgb[2], e->sh_rgb[0], e->sh_rgb[1], e->sh_rgb[2],
		e->hi_opacity, e->sh_opacity
	};
	for (int i = 0; i < 22; i++) pack_f(w + p++, fv[i]);
	pack_contour(w + p, &e->contour); p += FX_CONTOUR_WORDS;
	pack_contour(w + p, &e->gloss); p += FX_CONTOUR_WORDS;
	w[p++] = (uint32_t)iclamp(e->grad.nc, 0, FX_MAX_STOPS);
	w[p++] = (uint32_t)iclamp(e->grad.na, 0, FX_MAX_STOPS);
	w[p++] = (uint32_t)(int32_t)e->grad.style;
	w[p++] = (uint32_t)(e->grad.reverse ? 1 : 0);
	w[p++] = (uint32_t)(e->grad.align ? 1 : 0);
	for (int i = 0; i < FX_MAX_STOPS; i++) {
		pack_f(w + p++, e->grad.cat[i]);
		for (int c = 0; c < 3; c++) pack_f(w + p++, e->grad.crgb[i][c]);
		pack_f(w + p++, e->grad.aat[i]);
		pack_f(w + p++, e->grad.aalpha[i]);
	}
	pack_f(w + p++, e->grad.angle);
	pack_f(w + p++, e->grad.scale);
	w[p++] = e->use_global_light ? 1u : 0u;
	w[p++] = (uint32_t)(int32_t)e->fill_type;
	w[p++] = (uint32_t)(int32_t)e->pat_kind;
	pack_f(w + p++, e->pat_scale);
	pack_f(w + p++, e->pat_angle);
	w[p++] = e->bevel_tex ? 1u : 0u;
	w[p++] = (uint32_t)(int32_t)e->tex_pat;
	pack_f(w + p++, e->tex_scale);
	pack_f(w + p++, e->tex_depth);
	w[p++] = e->tex_invert ? 1u : 0u;
	memcpy(w + p, e->pat_id, FX_PAT_ID); p += FX_PAT_ID / 4;
	memcpy(w + p, e->tex_id, FX_PAT_ID); p += FX_PAT_ID / 4;
	w[p++] = e->pat_link ? 1u : 0u;
	pack_f(w + p++, e->pat_phase[0]);
	pack_f(w + p++, e->pat_phase[1]);
	w[p++] = e->tex_link ? 1u : 0u;
	pack_f(w + p++, e->tex_phase[0]);
	pack_f(w + p++, e->tex_phase[1]);
	w[p++] = (uint32_t)(int32_t)e->grad.method;
	pack_f(w + p++, e->grad.smoothness);
	w[p++] = e->grad.dither ? 1u : 0u;
	for (int i = 0; i < FX_MAX_STOPS; i++) { pack_f(w + p++, e->grad.cmid[i]); pack_f(w + p++, e->grad.amid[i]); }
	w[p++] = e->knocks_out ? 1u : 0u;
	w[p++] = e->anti_alias ? 1u : 0u;
	uint32_t cm = 0, gm = 0;
	for (int i = 0; i < FX_MAX_POINTS; i++) {
		if (e->contour.corner[i]) cm |= 1u << i;
		if (e->gloss.corner[i]) gm |= 1u << i;
	}
	w[p++] = cm;
	w[p++] = gm;
	memcpy(w + p, e->contour.name, 32); p += 8;
	memcpy(w + p, e->gloss.name, 32); p += 8;
}

static void unpack_fx_effect(const uint32_t *w, size_t nwords, FxEffect *e) {
	memset(e, 0, sizeof *e);
	int p = 0;
	int32_t k = (int32_t)w[p++];
	e->kind = (k >= 0 && k < FX_KIND_COUNT) ? (FxKind)k : FX_DROP_SHADOW;
	e->enabled = w[p++] != 0; e->blend = (int32_t)w[p++];
	e->from_center = w[p++] != 0; e->stroke_pos = (int32_t)w[p++];
	e->invert = w[p++] != 0; e->precise = w[p++] != 0; e->has_grad = w[p++] != 0;
	e->bevel_style = (int32_t)w[p++]; e->tech = (int32_t)w[p++];
	e->bevel_up = w[p++] != 0; e->hi_blend = (int32_t)w[p++]; e->sh_blend = (int32_t)w[p++];
	e->opacity = unpack_f(w + p++);
	for (int c = 0; c < 3; c++) e->rgb[c] = unpack_f(w + p++);
	e->angle = unpack_f(w + p++); e->distance = unpack_f(w + p++); e->spread = unpack_f(w + p++);
	e->size = unpack_f(w + p++); e->range = unpack_f(w + p++); e->noise = unpack_f(w + p++); e->jitter = unpack_f(w + p++);
	e->depth = unpack_f(w + p++); e->soften = unpack_f(w + p++); e->altitude = unpack_f(w + p++);
	for (int c = 0; c < 3; c++) e->hi_rgb[c] = unpack_f(w + p++);
	for (int c = 0; c < 3; c++) e->sh_rgb[c] = unpack_f(w + p++);
	e->hi_opacity = unpack_f(w + p++); e->sh_opacity = unpack_f(w + p++);
	unpack_contour(w + p, &e->contour); p += FX_CONTOUR_WORDS;
	unpack_contour(w + p, &e->gloss); p += FX_CONTOUR_WORDS;
	e->grad.nc = iclamp((int32_t)w[p++], 0, FX_MAX_STOPS);
	e->grad.na = iclamp((int32_t)w[p++], 0, FX_MAX_STOPS);
	e->grad.style = (int32_t)w[p++];
	e->grad.reverse = w[p++] != 0;
	e->grad.align = w[p++] != 0;
	for (int i = 0; i < FX_MAX_STOPS; i++) {
		e->grad.cat[i] = unpack_f(w + p++);
		for (int c = 0; c < 3; c++) e->grad.crgb[i][c] = unpack_f(w + p++);
		e->grad.aat[i] = unpack_f(w + p++);
		e->grad.aalpha[i] = unpack_f(w + p++);
	}
	e->grad.angle = unpack_f(w + p++);
	e->grad.scale = unpack_f(w + p++);
	e->use_global_light = w[p++] != 0;
	e->fill_type = (int32_t)w[p++];
	e->pat_kind = (int32_t)w[p++];
	e->pat_scale = unpack_f(w + p++); if (!(e->pat_scale > 0.0f)) e->pat_scale = 1.0f;
	e->pat_angle = unpack_f(w + p++);
	e->bevel_tex = w[p++] != 0;
	e->tex_pat = (int32_t)w[p++];
	e->tex_scale = unpack_f(w + p++); if (!(e->tex_scale > 0.0f)) e->tex_scale = 1.0f;
	e->tex_depth = unpack_f(w + p++); if (!(e->tex_depth > 0.0f)) e->tex_depth = 1.0f;
	e->tex_invert = w[p++] != 0;
	/* a record older than 12 is shorter: its rest is zero, so no document pattern */
	memcpy(e->pat_id, w + p, FX_PAT_ID); p += FX_PAT_ID / 4;
	memcpy(e->tex_id, w + p, FX_PAT_ID); p += FX_PAT_ID / 4;
	e->pat_id[FX_PAT_ID - 1] = e->tex_id[FX_PAT_ID - 1] = 0;
	e->pat_link = w[p++] != 0;
	e->pat_phase[0] = unpack_f(w + p++);
	e->pat_phase[1] = unpack_f(w + p++);
	e->tex_link = w[p++] != 0;
	e->tex_phase[0] = unpack_f(w + p++);
	e->tex_phase[1] = unpack_f(w + p++);
	int32_t m = (int32_t)w[p++];
	e->grad.method = (m >= GRAD_METHOD_CLASSIC && m <= GRAD_METHOD_LINEAR) ? m : GRAD_METHOD_CLASSIC;
	e->grad.smoothness = fclamp(unpack_f(w + p++), 0.0f, 1.0f);
	e->grad.dither = w[p++] != 0;
	for (int i = 0; i < FX_MAX_STOPS; i++) { e->grad.cmid[i] = unpack_f(w + p++); e->grad.amid[i] = unpack_f(w + p++); }
	if ((size_t)p + FX_EXT2_WORDS <= nwords) {
		e->knocks_out = w[p++] != 0;
		e->anti_alias = w[p++] != 0;
		uint32_t cm = w[p++], gm = w[p++];
		for (int i = 0; i < FX_MAX_POINTS; i++) {
			e->contour.corner[i] = (uint8_t)((cm >> i) & 1u);
			e->gloss.corner[i] = (uint8_t)((gm >> i) & 1u);
		}
		memcpy(e->contour.name, w + p, 32); e->contour.name[31] = 0; p += 8;
		memcpy(e->gloss.name, w + p, 32); e->gloss.name[31] = 0; p += 8;
	} else {
		e->knocks_out = (e->kind == FX_DROP_SHADOW);
	}
}

bool pcc_wr_fx(FILE *f, const Layer *l) {
	const Fx *fx = l->fx;
	uint8_t hdr[4] = { fx && fx->on ? 1 : 0, l->fx_expanded ? 1 : 0, 0, 0 };
	int32_t n = fx ? fx->n : 0;
	if (!wr(f, hdr, 4) || !wr(f, &n, 4)) return false;
	for (int i = 0; i < n; i++) {
		uint32_t w[FX_EFF_WORDS], rec_len = (uint32_t)sizeof w;
		pack_fx_effect(&fx->e[i], w);
		if (!wr(f, &rec_len, 4) || !wr(f, w, rec_len)) return false;
	}
	/* 12: the effects reference point */
	uint8_t has_ref = fx && fx->has_ref ? 1 : 0;
	double ref[2] = { fx ? fx->ref[0] : 0.0, fx ? fx->ref[1] : 0.0 };
	return wr(f, &has_ref, 1) && wr(f, ref, sizeof ref);
}

bool pcc_rd_fx(FILE *f, Layer *l, int ver) {
	uint8_t hdr[4];
	int32_t n = 0;
	if (!rd(f, hdr, 4) || !rd(f, &n, 4) || n < 0 || n > FX_MAX_EFFECTS) return false;
	Fx *fx = layer_fx_mut(l);
	fx->on = hdr[0] != 0;
	l->fx_expanded = hdr[1] != 0;
	fx->n = n;
	for (int i = 0; i < n; i++) {
		uint32_t rec_len = 0, w[FX_EFF_WORDS] = { 0 };
		if (!rd(f, &rec_len, 4)) return false;
		size_t take = rec_len < sizeof w ? rec_len : sizeof w;
		if (take && !rd(f, w, take)) return false;
		if (rec_len > sizeof w && _fseeki64(f, (long long)(rec_len - sizeof w), SEEK_CUR) != 0) return false;
		unpack_fx_effect(w, take / 4u, &fx->e[i]);
	}
	if (ver >= 12) {
		uint8_t has_ref = 0;
		if (!rd(f, &has_ref, 1) || !rd(f, fx->ref, sizeof fx->ref)) return false;
		fx->has_ref = has_ref != 0;
	}
	return true;
}

/* Up to .pcc 12 fill and shape layers stored FxGradient raw in its old, shorter layout. Its
 * zeroed new fields (Classic, midpoints 0.5, no smoothness or dither) draw as it did. */
typedef struct {
	int nc, na;
	float cat[FX_MAX_STOPS], crgb[FX_MAX_STOPS][3];
	float aat[FX_MAX_STOPS], aalpha[FX_MAX_STOPS];
	int style;
	float angle, scale;
	bool reverse, align;
} FxGradient12;
typedef struct {
	volatile long refs;
	ShapeKind kind;
	float x, y, w, h;
	int sides;
	float corner_r, inner_ratio;
	int fill_kind;
	float fill_rgb[4];
	FxGradient12 fill_grad;
	int stroke_kind;
	float stroke_rgb[4];
	float stroke_width;
	int stroke_align;
	float line_x0, line_y0, line_x1, line_y1;
	PathData *custom_path;
} ShapeData12;

typedef struct {
	int nc, na;
	float cat[FX_MAX_STOPS], crgb[FX_MAX_STOPS][3];
	float aat[FX_MAX_STOPS], aalpha[FX_MAX_STOPS];
	float cmid[FX_MAX_STOPS];
	float amid[FX_MAX_STOPS];
	int style;
	int method;
	float smoothness;
	float angle, scale;
	bool reverse, align;
	bool dither;
	bool has_vec;
	float x0, y0, x1, y1;
} FxGradient13;
typedef struct {
	volatile long refs;
	ShapeKind kind;
	float x, y, w, h;
	int sides;
	float corner_r, inner_ratio;
	int fill_kind;
	float fill_rgb[4];
	FxGradient13 fill_grad;
	int stroke_kind;
	float stroke_rgb[4];
	float stroke_width;
	int stroke_align;
	float line_x0, line_y0, line_x1, line_y1;
	PathData *custom_path;
} ShapeData13;

static void grad_from13(FxGradient *g, const FxGradient13 *o) {
	memset(g, 0, sizeof *g);
	g->nc = iclamp(o->nc, 0, FX_MAX_STOPS); g->na = iclamp(o->na, 0, FX_MAX_STOPS);
	memcpy(g->cat, o->cat, sizeof g->cat); memcpy(g->crgb, o->crgb, sizeof g->crgb);
	memcpy(g->aat, o->aat, sizeof g->aat); memcpy(g->aalpha, o->aalpha, sizeof g->aalpha);
	memcpy(g->cmid, o->cmid, sizeof g->cmid); memcpy(g->amid, o->amid, sizeof g->amid);
	g->style = o->style; g->method = o->method; g->smoothness = o->smoothness;
	g->angle = o->angle; g->scale = o->scale;
	g->reverse = o->reverse; g->align = o->align; g->dither = o->dither;
	g->has_vec = o->has_vec; g->x0 = o->x0; g->y0 = o->y0; g->x1 = o->x1; g->y1 = o->y1;
}

static void grad_from12(FxGradient *g, const FxGradient12 *o) {
	memset(g, 0, sizeof *g);
	g->nc = iclamp(o->nc, 0, FX_MAX_STOPS); g->na = iclamp(o->na, 0, FX_MAX_STOPS);
	memcpy(g->cat, o->cat, sizeof g->cat); memcpy(g->crgb, o->crgb, sizeof g->crgb);
	memcpy(g->aat, o->aat, sizeof g->aat); memcpy(g->aalpha, o->aalpha, sizeof g->aalpha);
	g->style = o->style; g->angle = o->angle; g->scale = o->scale;
	g->reverse = o->reverse; g->align = o->align;
}

bool pcc_rd_grad(FILE *f, int ver, FxGradient *g) {
	if (ver >= 14) {
		if (!rd(f, g, sizeof *g)) return false;
		g->nc = iclamp(g->nc, 0, (int)(sizeof g->cat / sizeof g->cat[0]));
		g->na = iclamp(g->na, 0, (int)(sizeof g->aat / sizeof g->aat[0]));
		return true;
	}
	if (ver == 13) {
		FxGradient13 o;
		if (!rd(f, &o, sizeof o)) return false;
		grad_from13(g, &o);
		return true;
	}
	FxGradient12 o;
	if (!rd(f, &o, sizeof o)) return false;
	grad_from12(g, &o);
	return true;
}

bool pcc_rd_shape(FILE *f, int ver, ShapeData *sh) {
	if (ver >= 14) {
		if (!rd(f, sh, PCC_SHAPE_BYTES)) return false;
		sh->fill_grad.nc = iclamp(sh->fill_grad.nc, 0, (int)(sizeof sh->fill_grad.cat / sizeof sh->fill_grad.cat[0]));
		sh->fill_grad.na = iclamp(sh->fill_grad.na, 0, (int)(sizeof sh->fill_grad.aat / sizeof sh->fill_grad.aat[0]));
		return true;
	}
	if (ver == 13) {
		ShapeData13 o;
		if (!rd(f, &o, sizeof o)) return false;
		memset(sh, 0, sizeof *sh);
		sh->kind = o.kind; sh->x = o.x; sh->y = o.y; sh->w = o.w; sh->h = o.h;
		sh->sides = o.sides; sh->corner_r = o.corner_r; sh->inner_ratio = o.inner_ratio;
		sh->fill_kind = o.fill_kind; memcpy(sh->fill_rgb, o.fill_rgb, sizeof sh->fill_rgb);
		grad_from13(&sh->fill_grad, &o.fill_grad);
		sh->stroke_kind = o.stroke_kind; memcpy(sh->stroke_rgb, o.stroke_rgb, sizeof sh->stroke_rgb);
		sh->stroke_width = o.stroke_width; sh->stroke_align = o.stroke_align;
		sh->line_x0 = o.line_x0; sh->line_y0 = o.line_y0; sh->line_x1 = o.line_x1; sh->line_y1 = o.line_y1;
		return true;
	}
	ShapeData12 o;
	if (!rd(f, &o, sizeof o)) return false;
	memset(sh, 0, sizeof *sh);
	sh->kind = o.kind; sh->x = o.x; sh->y = o.y; sh->w = o.w; sh->h = o.h;
	sh->sides = o.sides; sh->corner_r = o.corner_r; sh->inner_ratio = o.inner_ratio;
	sh->fill_kind = o.fill_kind; memcpy(sh->fill_rgb, o.fill_rgb, sizeof sh->fill_rgb);
	grad_from12(&sh->fill_grad, &o.fill_grad);
	sh->stroke_kind = o.stroke_kind; memcpy(sh->stroke_rgb, o.stroke_rgb, sizeof sh->stroke_rgb);
	sh->stroke_width = o.stroke_width; sh->stroke_align = o.stroke_align;
	sh->line_x0 = o.line_x0; sh->line_y0 = o.line_y0; sh->line_x1 = o.line_x1; sh->line_y1 = o.line_y1;
	return true;
}
