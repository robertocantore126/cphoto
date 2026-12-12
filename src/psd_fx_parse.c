/* The layer effects of one layer, from its lfx2 / lmfx descriptor (psd_fx.h). The key names and
 * their defaults are PhotoCraft's crates/io/src/effects_map.rs, which follows psd-tools and
 * ag-psd. A kind cphoto cannot draw (a pattern overlay or stroke, a glow painted with a gradient,
 * a bevel texture) is counted with its reason, never dropped without a word. */
#define PC_MEM_TAG MEM_IO
#include "psd_fx.h"
#include <stdio.h>

static float num(PsdBytes d, const char *k, float def) {
	double v;
	return psd_desc_number(d, k, &v) ? (float)v : def;
}

static bool flag(PsdBytes d, const char *k, bool def) {
	bool b;
	return psd_desc_bool(d, k, &b) ? b : def;
}

static const char *enum_key(PsdBytes d, const char *k, const char *def, char *buf, size_t cap) {
	return psd_desc_enum(d, k, buf, cap) ? buf : def;
}

/* An effect's blend mode: Photoshop's four-character code, its long string ID, or the layer key. */
static int blend_from(const char *id) {
	static const struct { const char *id; BlendMode m; } T[] = {
		{ "Nrml", BLEND_NORMAL }, { "normal", BLEND_NORMAL }, { "norm", BLEND_NORMAL },
		{ "Dslv", BLEND_DISSOLVE }, { "dissolve", BLEND_DISSOLVE },
		{ "Drkn", BLEND_DARKEN }, { "darken", BLEND_DARKEN }, { "dark", BLEND_DARKEN },
		{ "Mltp", BLEND_MULTIPLY }, { "multiply", BLEND_MULTIPLY }, { "mul ", BLEND_MULTIPLY },
		{ "CBrn", BLEND_COLOR_BURN }, { "colorBurn", BLEND_COLOR_BURN }, { "idiv", BLEND_COLOR_BURN },
		{ "linearBurn", BLEND_LINEAR_BURN }, { "lbrn", BLEND_LINEAR_BURN },
		{ "darkerColor", BLEND_DARKER_COLOR }, { "dkCl", BLEND_DARKER_COLOR },
		{ "Lghn", BLEND_LIGHTEN }, { "lighten", BLEND_LIGHTEN }, { "lite", BLEND_LIGHTEN },
		{ "Scrn", BLEND_SCREEN }, { "screen", BLEND_SCREEN }, { "scrn", BLEND_SCREEN },
		{ "CDdg", BLEND_COLOR_DODGE }, { "colorDodge", BLEND_COLOR_DODGE }, { "div ", BLEND_COLOR_DODGE },
		{ "linearDodge", BLEND_LINEAR_DODGE }, { "lddg", BLEND_LINEAR_DODGE },
		{ "lighterColor", BLEND_LIGHTER_COLOR }, { "lgCl", BLEND_LIGHTER_COLOR },
		{ "Ovrl", BLEND_OVERLAY }, { "overlay", BLEND_OVERLAY }, { "over", BLEND_OVERLAY },
		{ "SftL", BLEND_SOFT_LIGHT }, { "softLight", BLEND_SOFT_LIGHT }, { "sLit", BLEND_SOFT_LIGHT },
		{ "HrdL", BLEND_HARD_LIGHT }, { "hardLight", BLEND_HARD_LIGHT }, { "hLit", BLEND_HARD_LIGHT },
		{ "vividLight", BLEND_VIVID_LIGHT }, { "vLit", BLEND_VIVID_LIGHT },
		{ "linearLight", BLEND_LINEAR_LIGHT }, { "lLit", BLEND_LINEAR_LIGHT },
		{ "pinLight", BLEND_PIN_LIGHT }, { "pLit", BLEND_PIN_LIGHT },
		{ "hardMix", BLEND_HARD_MIX }, { "hMix", BLEND_HARD_MIX },
		{ "Dfrn", BLEND_DIFFERENCE }, { "difference", BLEND_DIFFERENCE }, { "diff", BLEND_DIFFERENCE },
		{ "Xclu", BLEND_EXCLUSION }, { "exclusion", BLEND_EXCLUSION }, { "smud", BLEND_EXCLUSION },
		{ "blendSubtraction", BLEND_SUBTRACT }, { "fsub", BLEND_SUBTRACT },
		{ "blendDivide", BLEND_DIVIDE }, { "fdiv", BLEND_DIVIDE },
		{ "H   ", BLEND_HUE }, { "hue", BLEND_HUE },
		{ "Strt", BLEND_SATURATION }, { "saturation", BLEND_SATURATION }, { "sat ", BLEND_SATURATION },
		{ "Clr ", BLEND_COLOR }, { "color", BLEND_COLOR }, { "colr", BLEND_COLOR },
		{ "Lmns", BLEND_LUMINOSITY }, { "luminosity", BLEND_LUMINOSITY }, { "lum ", BLEND_LUMINOSITY },
	};
	for (size_t i = 0; i < sizeof T / sizeof *T; i++) if (strcmp(id, T[i].id) == 0) return T[i].m;
	return BLEND_NORMAL;
}

static int blend_of(PsdBytes d, const char *key, BlendMode def) {
	char buf[64];
	return psd_desc_enum(d, key, buf, sizeof buf) ? blend_from(buf) : def;
}

/* A Photoshop colour structure: RGBC (three doubles 0..255) or Grsc. Anything else stays black,
 * and the effect is still drawn with it (never silently with the wrong colour). */
static bool color_of(PsdBytes d, const char *key, float rgb[3]) {
	PsdBytes c;
	double r, g, b, v;
	rgb[0] = rgb[1] = rgb[2] = 0.0f;
	if (!psd_desc_object(d, key, &c)) return false;
	if (psd_desc_number(c, "Rd  ", &r) && psd_desc_number(c, "Grn ", &g) && psd_desc_number(c, "Bl  ", &b)) {
		rgb[0] = fclamp((float)r / 255.0f, 0.0f, 1.0f);
		rgb[1] = fclamp((float)g / 255.0f, 0.0f, 1.0f);
		rgb[2] = fclamp((float)b / 255.0f, 0.0f, 1.0f);
		return true;
	}
	if (psd_desc_number(c, "Gry ", &v)) {
		rgb[0] = rgb[1] = rgb[2] = fclamp((float)v / 255.0f, 0.0f, 1.0f);
		return true;
	}
	return false;
}

/* A contour (class ShpC): its curve points in 0..255, optional sharp-corner flags (Cnty=false),
 * and preset name (e.g. "Gaussian", "Ring"). */
static void contour_of(PsdBytes d, const char *key, FxContour *c) {
	PsdBytes obj, items[FX_MAX_POINTS];
	memset(c, 0, sizeof *c);
	if (!psd_desc_object(d, key, &obj)) return;
	psd_desc_text(obj, "Nm  ", c->name, sizeof c->name);
	int n = psd_desc_list(obj, "Crv ", items, FX_MAX_POINTS);
	for (int i = 0; i < n && i < FX_MAX_POINTS; i++) {
		double in, out;
		bool cnty = true;
		if (!psd_desc_number(items[i], "Hrzn", &in) || !psd_desc_number(items[i], "Vrtc", &out)) continue;
		c->in[c->n] = fclamp((float)in / 255.0f, 0.0f, 1.0f);
		c->out[c->n] = fclamp((float)out / 255.0f, 0.0f, 1.0f);
		if (psd_desc_bool(items[i], "Cnty", &cnty) && !cnty) c->corner[c->n] = 1;
		c->n++;
	}
}

static void gradient_of(PsdBytes d, FxGradient *g) {
	PsdBytes gd, items[FX_MAX_STOPS];
	char buf[64];
	memset(g, 0, sizeof *g);
	g->angle = 90.0f;
	g->scale = 1.0f;
	g->smoothness = 1.0f;
	g->align = true;
	if (!psd_desc_object(d, "Grad", &gd)) return;
	double intr = 4096.0;
	if (psd_desc_number(gd, "Intr", &intr)) g->smoothness = fclamp((float)intr / 4096.0f, 0.0f, 1.0f);
	/* gradientsInterpolationMethod (type gradientInterpolationMethodType) sits beside Grad:
	 * Perc, Lnr , Gcls; Smooth/Stripes have no engine method and read as Classic */
	const char *mth = enum_key(d, "gradientsInterpolationMethod", "Gcls", buf, sizeof buf);
	g->method = !strcmp(mth, "Perc") ? GRAD_METHOD_PERCEPTUAL
		: !strcmp(mth, "Lnr ") ? GRAD_METHOD_LINEAR : GRAD_METHOD_CLASSIC;
	int n = psd_desc_list(gd, "Clrs", items, FX_MAX_STOPS);
	for (int i = 0; i < n && g->nc < FX_MAX_STOPS; i++) {
		double at, md = 50.0;
		if (!psd_desc_number(items[i], "Lctn", &at)) continue;
		g->cat[g->nc] = fclamp((float)at / 4096.0f, 0.0f, 1.0f);
		psd_desc_number(items[i], "Mdpn", &md);
		g->cmid[g->nc] = fclamp((float)md / 100.0f, 0.05f, 0.95f); /* Photoshop's range */
		if (!color_of(items[i], "Clr ", g->crgb[g->nc])) continue;
		g->nc++;
	}
	n = psd_desc_list(gd, "Trns", items, FX_MAX_STOPS);
	for (int i = 0; i < n && g->na < FX_MAX_STOPS; i++) {
		double at, md = 50.0;
		if (!psd_desc_number(items[i], "Lctn", &at)) continue;
		g->aat[g->na] = fclamp((float)at / 4096.0f, 0.0f, 1.0f);
		psd_desc_number(items[i], "Mdpn", &md);
		g->amid[g->na] = fclamp((float)md / 100.0f, 0.05f, 0.95f);
		g->aalpha[g->na] = fclamp(num(items[i], "Opct", 100.0f) / 100.0f, 0.0f, 1.0f);
		g->na++;
	}
	const char *style = enum_key(d, "Type", "Lnr ", buf, sizeof buf);
	g->style = !memcmp(style, "Rdl", 3) ? FX_GRAD_RADIAL : !memcmp(style, "Ang", 3) ? FX_GRAD_ANGLE
		: !memcmp(style, "Rfl", 3) ? FX_GRAD_REFLECTED : !memcmp(style, "Dmnd", 4) ? FX_GRAD_DIAMOND
		: !memcmp(style, "ShpB", 4) ? FX_GRAD_SHAPE_BURST : FX_GRAD_LINEAR;
	g->angle = num(d, "Angl", 90.0f);
	g->scale = fclamp(num(d, "Scl ", 100.0f) / 100.0f, 0.01f, 10.0f);
	g->reverse = flag(d, "Rvrs", false);
	g->align = flag(d, "Algn", true);
	g->dither = flag(d, "Dthr", false);
}

static void common_of(PsdBytes d, BlendMode def, float def_opacity, FxEffect *e) {
	e->blend = blend_of(d, "Md  ", def);
	e->opacity = fclamp(num(d, "Opct", def_opacity * 100.0f) / 100.0f, 0.0f, 1.0f);
}

static void shadow_of(PsdBytes d, bool inner, FxEffect *e) {
	e->kind = inner ? FX_INNER_SHADOW : FX_DROP_SHADOW;
	common_of(d, BLEND_MULTIPLY, 0.75f, e);
	color_of(d, "Clr ", e->rgb);
	e->angle = num(d, "lagl", 120.0f);
	e->distance = num(d, "Dstn", 5.0f);
	e->spread = fclamp(num(d, "Ckmt", 0.0f) / 100.0f, 0.0f, 1.0f);
	e->size = fmaxf(num(d, "blur", 5.0f), 0.0f);
	e->noise = fclamp(num(d, "Nose", 0.0f) / 100.0f, 0.0f, 1.0f);
	e->knocks_out = inner ? false : flag(d, "layerConceals", true);
	e->anti_alias = flag(d, "AntA", false);
	contour_of(d, "TrnS", &e->contour);
}

static bool glow_of(PsdBytes d, bool inner, FxEffect *e) {
	char buf[64];
	PsdBytes grad;
	e->kind = inner ? FX_INNER_GLOW : FX_OUTER_GLOW;
	common_of(d, BLEND_SCREEN, 0.75f, e);
	if (psd_desc_object(d, "Grad", &grad)) {
		e->has_grad = true;
		gradient_of(d, &e->grad);
	} else {
		color_of(d, "Clr ", e->rgb);
	}
	e->from_center = inner && !memcmp(enum_key(d, "glwS", "SrcE", buf, sizeof buf), "SrcC", 4);
	e->precise = !memcmp(enum_key(d, "GlwT", "SfBL", buf, sizeof buf), "PrBL", 4);
	e->spread = fclamp(num(d, "Ckmt", 0.0f) / 100.0f, 0.0f, 1.0f);
	e->size = fmaxf(num(d, "blur", 5.0f), 0.0f);
	e->range = fclamp(num(d, "Inpr", 50.0f) / 100.0f, 0.01f, 1.0f);
	e->noise = fclamp(num(d, "Nose", 0.0f) / 100.0f, 0.0f, 1.0f);
	e->jitter = fclamp(num(d, "ShdN", 0.0f) / 100.0f, 0.0f, 1.0f);
	e->anti_alias = flag(d, "AntA", false);
	contour_of(d, "TrnS", &e->contour);
	return true;
}

/* The pattern an effect paints with (Ptrn: Nm, Idnt), and where it tiles from: Link with Layer
 * (Algn, on unless false) and the phase point (Hrzn, Vrtc), as photocraft-io blocks.rs reads them. */
static void pattern_ref(PsdBytes d, char id[FX_PAT_ID]) {
	PsdBytes p;
	id[0] = 0;
	if (psd_desc_object(d, "Ptrn", &p)) psd_desc_text(p, "Idnt", id, FX_PAT_ID);
}

static void pattern_place(PsdBytes d, bool *link, float phase[2]) {
	bool b = true;
	*link = !(psd_desc_bool(d, "Algn", &b) && !b);
	phase[0] = phase[1] = 0.0f;
	PsdBytes ph;
	if (psd_desc_object(d, "phase", &ph)) {
		phase[0] = num(ph, "Hrzn", 0.0f);
		phase[1] = num(ph, "Vrtc", 0.0f);
	}
}

/* false for a pattern stroke when patterns are switched off (CPHOTO_PATTERN_OVERLAY=0). */
static bool stroke_of(PsdBytes d, FxEffect *e) {
	char pbuf[64], sbuf[64];
	const char *paint = enum_key(d, "PntT", "SClr", pbuf, sizeof pbuf);
	const char *styl;
	e->kind = FX_STROKE;
	common_of(d, BLEND_NORMAL, 1.0f, e);
	e->size = fmaxf(num(d, "Sz  ", 3.0f), 0.0f);
	styl = enum_key(d, "Styl", "OutF", sbuf, sizeof sbuf);
	e->stroke_pos = !memcmp(styl, "Ins", 3) ? FX_STROKE_INSIDE : !memcmp(styl, "Ctr", 3) ? FX_STROKE_CENTER : FX_STROKE_OUTSIDE;
	if (!memcmp(paint, "GrFl", 4)) {
		e->has_grad = true;
		e->fill_type = 1;
		gradient_of(d, &e->grad);
	} else if (!memcmp(paint, "Ptrn", 4)) {
		e->fill_type = 2;
		e->pat_kind = 0;
		e->pat_scale = fclamp(num(d, "Scl ", 100.0f) / 100.0f, 0.01f, 10.0f);
		pattern_ref(d, e->pat_id);
		e->pat_link = true; /* a stroke's pattern tiles from the effects reference point */
		return true;
	} else {
		color_of(d, "Clr ", e->rgb);
	}
	return true;
}

static void overlay_of(PsdBytes d, bool gradient, FxEffect *e) {
	e->kind = gradient ? FX_GRADIENT_OVERLAY : FX_COLOR_OVERLAY;
	common_of(d, BLEND_NORMAL, 1.0f, e);
	if (gradient) {
		e->has_grad = true;
		gradient_of(d, &e->grad);
	} else {
		color_of(d, "Clr ", e->rgb);
	}
}

static void pattern_of(PsdBytes d, FxEffect *e) {
	e->kind = FX_PATTERN_OVERLAY;
	common_of(d, BLEND_NORMAL, 1.0f, e);
	e->pat_kind = 0;
	e->pat_scale = fclamp(num(d, "Scl ", 100.0f) / 100.0f, 0.01f, 10.0f);
	e->pat_angle = num(d, "Angl", 0.0f);
	pattern_ref(d, e->pat_id);
	pattern_place(d, &e->pat_link, e->pat_phase);
}

static void satin_of(PsdBytes d, FxEffect *e) {
	e->kind = FX_SATIN;
	common_of(d, BLEND_MULTIPLY, 0.5f, e);
	color_of(d, "Clr ", e->rgb);
	e->angle = num(d, "lagl", 19.0f);
	e->distance = num(d, "Dstn", 11.0f);
	e->size = fmaxf(num(d, "blur", 14.0f), 0.0f);
	e->invert = flag(d, "Invr", false);
	e->anti_alias = flag(d, "AntA", false);
	contour_of(d, "MpgS", &e->contour);
}

/* false for a bevel with a texture: the pattern's luminance is part of its height map. */
static bool bevel_of(PsdBytes d, FxEffect *e) {
	char style[64], tech[64];
	const char *st = enum_key(d, "bvlS", "InrB", style, sizeof style);
	const char *tc = enum_key(d, "bvlT", "SfBL", tech, sizeof tech);
	e->kind = FX_BEVEL;
	e->bevel_style = !memcmp(st, "OtrB", 4) ? FX_BEVEL_OUTER : !memcmp(st, "Embs", 4) ? FX_BEVEL_EMBOSS
		: !memcmp(st, "PlEb", 4) ? FX_BEVEL_PILLOW : !strcmp(st, "strokeEmboss") ? FX_BEVEL_STROKE : FX_BEVEL_INNER;
	e->tech = !memcmp(tc, "PrBL", 4) ? FX_TECH_CHISEL_HARD : !memcmp(tc, "Slmt", 4) ? FX_TECH_CHISEL_SOFT : FX_TECH_SMOOTH;
	e->blend = BLEND_NORMAL;
	e->opacity = 1.0f;
	e->size = fmaxf(num(d, "blur", 5.0f), 1.0f);
	e->depth = fclamp(num(d, "srgR", 100.0f) / 100.0f, 0.0f, 10.0f);
	e->soften = fmaxf(num(d, "Sftn", 0.0f), 0.0f);
	e->angle = num(d, "lagl", 120.0f);
	e->altitude = num(d, "Lald", 30.0f);
	e->bevel_up = memcmp(enum_key(d, "bvlD", "In  ", style, sizeof style), "Out", 3) != 0;
	e->hi_blend = blend_of(d, "hglM", BLEND_SCREEN);
	e->sh_blend = blend_of(d, "sdwM", BLEND_MULTIPLY);
	e->hi_opacity = fclamp(num(d, "hglO", 75.0f) / 100.0f, 0.0f, 1.0f);
	e->sh_opacity = fclamp(num(d, "sdwO", 75.0f) / 100.0f, 0.0f, 1.0f);
	if (!color_of(d, "hglC", e->hi_rgb)) { e->hi_rgb[0] = e->hi_rgb[1] = e->hi_rgb[2] = 1.0f; }
	color_of(d, "sdwC", e->sh_rgb);
	contour_of(d, "TrnS", &e->gloss);
	e->bevel_tex = flag(d, "useTexture", false);
	if (e->bevel_tex) {
		e->tex_pat = 0;
		e->tex_scale = fclamp(num(d, "Scl ", 100.0f) / 100.0f, 0.01f, 10.0f);
		e->tex_depth = fclamp(num(d, "textureDepth", 100.0f) / 100.0f, -10.0f, 10.0f);
		e->tex_invert = flag(d, "InvT", false);
		pattern_ref(d, e->tex_id);
		pattern_place(d, &e->tex_link, e->tex_phase);
	}
	return true;
}

int fx_skipped_add(FxStats *st, const char *why); /* psd_fx_paint.c reports the same way */

/* One effect object; false when cphoto has no way to draw it (counted in st). */
static bool parse_one(const char *key, PsdBytes d, Fx *fx, FxStats *st) {
	bool present = true, enabled = true, ok = true;
	if (psd_desc_bool(d, "present", &present) && !present) return false;
	if (psd_desc_bool(d, "enab", &enabled) && !enabled) return false;
	if (fx->n >= FX_MAX_EFFECTS) { fx_skipped_add(st, "too many effects on one layer"); return false; }
	FxEffect e;
	memset(&e, 0, sizeof e);
	e.enabled = true;
	e.opacity = 1.0f;
	e.blend = BLEND_NORMAL;
	e.pat_scale = 1.0f;
	e.tex_scale = 1.0f;
	e.tex_depth = 1.0f;
	if (!strcmp(key, "DrSh")) shadow_of(d, false, &e);
	else if (!strcmp(key, "IrSh")) shadow_of(d, true, &e);
	else if (!strcmp(key, "OrGl") || !strcmp(key, "IrGl")) {
		ok = glow_of(d, key[0] == 'I', &e);
		if (!ok) fx_skipped_add(st, "a glow painted with a gradient");
	} else if (!strcmp(key, "FrFX")) {
		ok = stroke_of(d, &e);
		if (!ok) fx_skipped_add(st, "a pattern stroke");
	} else if (!strcmp(key, "SoFi")) overlay_of(d, false, &e);
	else if (!strcmp(key, "GrFl")) overlay_of(d, true, &e);
	else if (!strcmp(key, "patternFill")) {
		pattern_of(d, &e);
	} else if (!strcmp(key, "ChFX")) satin_of(d, &e);
	else if (!strcmp(key, "ebbl")) {
		ok = bevel_of(d, &e);
		if (!ok) fx_skipped_add(st, "a bevel with a texture");
	} else {
		return false;
	}
	if (!ok) return false;
	if (e.size <= 0.0f && e.kind != FX_COLOR_OVERLAY && e.kind != FX_GRADIENT_OVERLAY && e.kind != FX_PATTERN_OVERLAY) return false;
	fx->e[fx->n++] = e;
	return true;
}

/* Single-instance keys, then the multi-instance lists, in Photoshop's stack order. */
static const struct { const char *key, *multi; } KINDS[] = {
	{ "DrSh", "dropShadowMulti" }, { "IrSh", "innerShadowMulti" }, { "OrGl", "" }, { "IrGl", "" },
	{ "ebbl", "" }, { "ChFX", "" }, { "SoFi", "solidFillMulti" }, { "GrFl", "gradientFillMulti" },
	{ "patternFill", "" }, { "FrFX", "frameFXMulti" },
};

bool psd_fx_parse(const PsdLayer *pl, Fx *fx, FxStats *st) {
	memset(fx, 0, sizeof *fx);
	memset(st, 0, sizeof *st);
	/* lfx2 / lmfx: a 4-byte block version, then the descriptor's own 4-byte version (16) and the
	 * descriptor. A writer that leaves the inner version out still reads. */
	PsdBytes d;
	if (!pl->fx_len || !pl->fx || pl->fx_len < 8) return false;
	size_t at = ((uint32_t)pl->fx[4] << 24 | (uint32_t)pl->fx[5] << 16 | (uint32_t)pl->fx[6] << 8 | pl->fx[7]) == 16 ? 8 : 4;
	d.p = pl->fx + at;
	d.n = pl->fx_len - at;
	if (psd_desc_count(d) < 0) return false;
	bool master = true;
	psd_desc_bool(d, "masterFXSwitch", &master);
	fx->on = master;
	for (size_t k = 0; k < sizeof KINDS / sizeof *KINDS; k++) {
		PsdBytes items[FX_MAX_EFFECTS], one;
		int n = KINDS[k].multi[0] ? psd_desc_list(d, KINDS[k].multi, items, FX_MAX_EFFECTS) : -1;
		if (n > 0) {
			for (int i = 0; i < n && i < FX_MAX_EFFECTS; i++) parse_one(KINDS[k].key, items[i], fx, st);
		} else if (psd_desc_object(d, KINDS[k].key, &one)) {
			parse_one(KINDS[k].key, one, fx, st);
		}
	}
	st->applied = fx->n;
	return fx->n > 0;
}

/* ---- the legacy lrFX block (Photoshop 5) ---- */

/* Its offsets, from PhotoCraft's effects_map.rs parse_lrfx: a version and a count, then each effect
 * as an "8BIM" signature, a four-character key and the size of the record that follows. Shadows
 * carry a version, blur / intensity / angle / distance as 16.16 fixed point, a colour (two-byte
 * space plus four two-byte components), the blend keys, then enabled, use-global-light and opacity;
 * glows drop the angle and distance, a solid fill only has the blend, the colour and opacity. */
static uint16_t be16(const uint8_t *b) { return (uint16_t)(((uint16_t)b[0] << 8) | b[1]); }
static uint32_t be32(const uint8_t *b) {
	return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | (uint32_t)b[3];
}
static float be_fixed(const uint8_t *b) { return (float)((int32_t)be32(b)) / 65536.0f; }

static void legacy_color(const uint8_t *p, float rgb[3]) {
	for (int i = 0; i < 3; i++) rgb[i] = (float)(be16(p + 2 + i * 2) >> 8) / 255.0f;
}

/* The two keys of the blend pair: the second is the mode. */
static int legacy_blend(const uint8_t *p) {
	char k[5];
	memcpy(k, p + 4, 4);
	k[4] = 0;
	return blend_from(k);
}

/* One legacy record; false when it is not an effect cphoto draws (counted in st when it should). */
static bool legacy_one(const uint8_t *d, uint32_t len, const char *key, Fx *fx, FxStats *st) {
	if (!memcmp(key, "bevl", 4)) {
		if (st) fx_skipped_add(st, "a legacy lrFX bevel");
		return false;
	}
	bool shadow = !memcmp(key, "dsdw", 4) || !memcmp(key, "isdw", 4);
	bool glow = !memcmp(key, "oglw", 4) || !memcmp(key, "iglw", 4);
	bool fill = !memcmp(key, "sofi", 4);
	if (!shadow && !glow && !fill) return false;
	uint32_t need = shadow ? 41 : glow ? 32 : 24;
	if (len < need) return false;
	if (fx->n >= FX_MAX_EFFECTS) {
		if (st) fx_skipped_add(st, "more than 8 effects on one layer");
		return false;
	}
	FxEffect e;
	memset(&e, 0, sizeof e);
	e.enabled = true;
	if (shadow) {
		e.kind = key[0] == 'd' ? FX_DROP_SHADOW : FX_INNER_SHADOW;
		e.knocks_out = e.kind == FX_DROP_SHADOW;
		e.size = be_fixed(d + 4);
		e.angle = be_fixed(d + 12);
		e.distance = be_fixed(d + 16);
		legacy_color(d + 20, e.rgb);
		e.blend = legacy_blend(d + 30);
		if (!d[38]) return false; /* enabled */
		e.opacity = (float)d[40] / 255.0f;
	} else if (glow) {
		e.kind = key[0] == 'o' ? FX_OUTER_GLOW : FX_INNER_GLOW;
		e.size = be_fixed(d + 4);
		legacy_color(d + 12, e.rgb);
		e.blend = legacy_blend(d + 22);
		if (!d[30]) return false;
		e.opacity = (float)d[31] / 255.0f;
		e.range = 0.5f; /* the legacy dialog has no Range: Photoshop's 50 % */
	} else {
		e.kind = FX_COLOR_OVERLAY;
		e.blend = legacy_blend(d + 4);
		legacy_color(d + 12, e.rgb);
		e.opacity = (float)d[22] / 255.0f;
		if (!d[23]) return false;
	}
	fx->e[fx->n++] = e;
	return true;
}

bool psd_fx_parse_legacy(const uint8_t *d, uint32_t len, Fx *fx, FxStats *st) {
	memset(fx, 0, sizeof *fx);
	if (st) memset(st, 0, sizeof *st);
	fx->on = true;
	if (!d || len < 4) return false;
	int count = (int)be16(d + 2);
	uint32_t at = 4;
	for (int i = 0; i < count; i++) {
		if (at + 12 > len || memcmp(d + at, "8BIM", 4) != 0) break;
		char key[5];
		memcpy(key, d + at + 4, 4);
		key[4] = 0;
		uint32_t size = be32(d + at + 8), b = at + 12;
		if (size > len - b) break; /* a record that runs past the block: stop, keep what read */
		legacy_one(d + b, size, key, fx, st);
		at = b + size;
	}
	if (st) st->applied = fx->n;
	return fx->n > 0;
}

/* The one place a skip is counted, shared with psd_fx_paint.c. */
int fx_skipped_add(FxStats *st, const char *why) {
	st->skipped++;
	for (int i = 0; i < 3; i++) {
		if (!st->why[i][0]) { snprintf(st->why[i], sizeof st->why[i], "%s", why); st->why_n[i] = 1; return st->skipped; }
		if (strcmp(st->why[i], why) == 0) { st->why_n[i]++; return st->skipped; }
	}
	return st->skipped;
}

const char *fx_kind_label(FxKind kind) {
	switch (kind) {
	case FX_DROP_SHADOW: return "Drop Shadow";
	case FX_INNER_SHADOW: return "Inner Shadow";
	case FX_OUTER_GLOW: return "Outer Glow";
	case FX_INNER_GLOW: return "Inner Glow";
	case FX_COLOR_OVERLAY: return "Color Overlay";
	case FX_GRADIENT_OVERLAY: return "Gradient Overlay";
	case FX_PATTERN_OVERLAY: return "Pattern Overlay";
	case FX_STROKE: return "Stroke";
	case FX_SATIN: return "Satin";
	case FX_BEVEL: return "Bevel & Emboss";
	default: return "Effect";
	}
}

FxEffect fx_effect_default(FxKind kind) {
	FxEffect e;
	memset(&e, 0, sizeof e);
	e.kind = kind;
	e.enabled = true;
	e.blend = BLEND_NORMAL;
	e.opacity = 1.0f;
	e.pat_scale = 1.0f;
	e.tex_scale = 1.0f;
	e.tex_depth = 1.0f;
	switch (kind) {
	case FX_DROP_SHADOW:
		e.blend = BLEND_MULTIPLY;
		e.opacity = 0.75f;
		e.angle = 120.0f;
		e.distance = 26.0f;
		e.spread = 0.14f;
		e.size = 33.0f;
		e.use_global_light = true;
		e.knocks_out = true;
		break;
	case FX_INNER_SHADOW:
		e.blend = BLEND_MULTIPLY;
		e.opacity = 0.75f;
		e.angle = 120.0f;
		e.distance = 5.0f;
		e.size = 5.0f;
		e.use_global_light = true;
		break;
	case FX_OUTER_GLOW:
		e.blend = BLEND_NORMAL;
		e.opacity = 0.68f;
		e.rgb[0] = 178.0f / 255.0f;
		e.rgb[1] = 3.0f / 255.0f;
		e.rgb[2] = 108.0f / 255.0f;
		e.spread = 0.22f;
		e.size = 31.0f;
		e.range = 0.5f;
		break;
	case FX_INNER_GLOW:
		e.blend = BLEND_SCREEN;
		e.opacity = 0.75f;
		e.rgb[0] = 1.0f; e.rgb[1] = 1.0f; e.rgb[2] = 190.0f / 255.0f;
		e.size = 5.0f;
		e.range = 0.5f;
		break;
	case FX_COLOR_OVERLAY:
		e.rgb[0] = 0.85f; e.rgb[1] = 0.15f; e.rgb[2] = 0.15f;
		break;
	case FX_GRADIENT_OVERLAY:
		e.has_grad = true;
		e.grad.nc = 2;
		e.grad.cat[0] = 0.0f; e.grad.cat[1] = 1.0f;
		e.grad.crgb[1][0] = e.grad.crgb[1][1] = e.grad.crgb[1][2] = 1.0f;
		e.grad.cmid[0] = 0.5f;
		e.grad.na = 2;
		e.grad.aat[0] = 0.0f; e.grad.aat[1] = 1.0f;
		e.grad.aalpha[0] = e.grad.aalpha[1] = 1.0f;
		e.grad.amid[0] = 0.5f;
		e.grad.smoothness = 1.0f;
		e.grad.style = FX_GRAD_LINEAR;
		e.grad.angle = 90.0f;
		e.grad.scale = 0.55f;
		e.grad.align = true;
		break;
	case FX_PATTERN_OVERLAY:
		e.pat_kind = 0;
		e.pat_scale = 1.0f;
		break;
	case FX_STROKE:
		e.size = 3.0f;
		e.stroke_pos = FX_STROKE_OUTSIDE;
		break;
	case FX_SATIN:
		e.blend = BLEND_MULTIPLY;
		e.opacity = 0.5f;
		e.angle = 19.0f;
		e.distance = 11.0f;
		e.size = 14.0f;
		e.invert = true;
		break;
	case FX_BEVEL:
		e.bevel_style = FX_BEVEL_INNER;
		e.tech = FX_TECH_SMOOTH;
		e.depth = 1.0f;
		e.bevel_up = true;
		e.size = 5.0f;
		e.angle = 120.0f;
		e.altitude = 30.0f;
		e.use_global_light = true;
		e.hi_blend = BLEND_SCREEN;
		e.hi_rgb[0] = e.hi_rgb[1] = e.hi_rgb[2] = 1.0f;
		e.hi_opacity = 0.75f;
		e.sh_blend = BLEND_MULTIPLY;
		e.sh_opacity = 0.75f;
		break;
	default:
		break;
	}
	return e;
}
