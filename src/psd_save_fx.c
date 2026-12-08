/* A layer's effects as its lfx2 block: the inverse of psd_fx_parse.c, keys and layout of
 * photocraft-io effects_map.rs write_one / effects_descriptor. An effect that uses the document's
 * global light is written with that light's angle and uglg off, so it reads back the same in a
 * file that carries no global-light resource. */
#define PC_MEM_TAG MEM_IO
#include "psd_save.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static const char *blend_id(int m) {
	switch ((BlendMode)m) {
	case BLEND_DISSOLVE: return "Dslv";
	case BLEND_DARKEN: return "Drkn";
	case BLEND_MULTIPLY: return "Mltp";
	case BLEND_COLOR_BURN: return "CBrn";
	case BLEND_LINEAR_BURN: return "linearBurn";
	case BLEND_DARKER_COLOR: return "darkerColor";
	case BLEND_LIGHTEN: return "Lghn";
	case BLEND_SCREEN: return "Scrn";
	case BLEND_COLOR_DODGE: return "CDdg";
	case BLEND_LINEAR_DODGE: return "linearDodge";
	case BLEND_LIGHTER_COLOR: return "lighterColor";
	case BLEND_OVERLAY: return "Ovrl";
	case BLEND_SOFT_LIGHT: return "SftL";
	case BLEND_HARD_LIGHT: return "HrdL";
	case BLEND_VIVID_LIGHT: return "vividLight";
	case BLEND_LINEAR_LIGHT: return "linearLight";
	case BLEND_PIN_LIGHT: return "pinLight";
	case BLEND_HARD_MIX: return "hardMix";
	case BLEND_DIFFERENCE: return "Dfrn";
	case BLEND_EXCLUSION: return "Xclu";
	case BLEND_SUBTRACT: return "blendSubtraction";
	case BLEND_DIVIDE: return "blendDivide";
	case BLEND_HUE: return "H   ";
	case BLEND_SATURATION: return "Strt";
	case BLEND_COLOR: return "Clr ";
	case BLEND_LUMINOSITY: return "Lmns";
	default: return "Nrml";
	}
}

static void rgb_obj(PsdW *w, const char *key, const float c[3]) {
	pw_obj(w, key, "RGBC");
	pw_doub(w, "Rd  ", fclamp(c[0], 0, 1) * 255.0);
	pw_doub(w, "Grn ", fclamp(c[1], 0, 1) * 255.0);
	pw_doub(w, "Bl  ", fclamp(c[2], 0, 1) * 255.0);
	pw_end(w);
}

static void contour(PsdW *w, const char *key, const FxContour *c) {
	pw_obj(w, key, "ShpC");
	pw_text(w, "Nm  ", c->name[0] ? c->name : (c->n >= 2 ? "Custom" : "Linear"));
	pw_list(w, "Crv ");
	int n = c->n >= 2 ? c->n : 2;
	for (int i = 0; i < n; i++) {
		float in = c->n >= 2 ? c->in[i] : (float)i, out = c->n >= 2 ? c->out[i] : (float)i;
		pw_obj(w, NULL, "CrPt");
		pw_doub(w, "Hrzn", fclamp(in, 0, 1) * 255.0);
		pw_doub(w, "Vrtc", fclamp(out, 0, 1) * 255.0);
		if (c->n >= 2 && c->corner[i]) pw_bool(w, "Cnty", false);
		pw_end(w);
	}
	pw_end(w);
	pw_end(w);
}

static void common(PsdW *w, const FxEffect *e) {
	pw_bool(w, "enab", e->enabled);
	pw_bool(w, "present", true);
	pw_bool(w, "showInDialog", true);
	pw_enum(w, "Md  ", "BlnM", blend_id(e->blend));
	pw_unit(w, "Opct", "#Prc", fclamp(e->opacity, 0, 1) * 100.0);
}

static void gradient_keys(PsdW *w, const FxGradient *g) {
	static const char *styles[6] = { "Lnr ", "Rdl ", "Angl", "Rflc", "Dmnd", "ShpB" };
	static const char *methods[3] = { "Gcls", "Perc", "Lnr " }; /* GRAD_METHOD_* order */
	pw_obj(w, "Grad", "Grdn");
	pw_text(w, "Nm  ", "Custom");
	pw_enum(w, "GrdF", "GrdF", "CstS");
	pw_doub(w, "Intr", (double)fclamp(g->smoothness, 0.0f, 1.0f) * 4096.0);
	pw_list(w, "Clrs");
	for (int i = 0; i < g->nc; i++) {
		float md = g->cmid[i] > 0.0f ? fclamp(g->cmid[i], 0.05f, 0.95f) : 0.50f;
		pw_obj(w, NULL, "Clrt");
		rgb_obj(w, "Clr ", g->crgb[i]);
		pw_enum(w, "Type", "Clry", "UsrS");
		pw_long(w, "Lctn", (int32_t)lroundf(fclamp(g->cat[i], 0, 1) * 4096.0f));
		pw_long(w, "Mdpn", (int32_t)lroundf(md * 100.0f));
		pw_end(w);
	}
	pw_end(w);
	pw_list(w, "Trns");
	int na = g->na > 0 ? g->na : 2;
	for (int i = 0; i < na; i++) {
		float md = (g->na > 0 && g->amid[i] > 0.0f) ? fclamp(g->amid[i], 0.05f, 0.95f) : 0.50f;
		pw_obj(w, NULL, "TrnS");
		pw_unit(w, "Opct", "#Prc", g->na > 0 ? fclamp(g->aalpha[i], 0, 1) * 100.0 : 100.0);
		pw_long(w, "Lctn", g->na > 0 ? (int32_t)lroundf(fclamp(g->aat[i], 0, 1) * 4096.0f) : (i ? 4096 : 0));
		pw_long(w, "Mdpn", (int32_t)lroundf(md * 100.0f));
		pw_end(w);
	}
	pw_end(w);
	pw_end(w);
	pw_unit(w, "Angl", "#Ang", g->angle);
	pw_enum(w, "gradientsInterpolationMethod", "gradientInterpolationMethodType", methods[iclamp(g->method, 0, 2)]);
	pw_enum(w, "Type", "GrdT", styles[iclamp(g->style, 0, 5)]);
	pw_bool(w, "Rvrs", g->reverse);
	pw_bool(w, "Algn", g->align);
	pw_bool(w, "Dthr", g->dither);
	pw_unit(w, "Scl ", "#Prc", g->scale * 100.0);
}

static void pattern_ref(PsdW *w, const char *id, const Document *d) {
	const DocPattern *p = doc_pattern_find(d, id);
	pw_obj(w, "Ptrn", "Ptrn");
	pw_text(w, "Nm  ", p && p->name[0] ? p->name : id);
	pw_text(w, "Idnt", id);
	pw_end(w);
}

static void placement(PsdW *w, float angle, bool link, const float phase[2]) {
	if (angle != 0.0f) pw_unit(w, "Angl", "#Ang", angle);
	pw_bool(w, "Algn", link);
	pw_obj(w, "phase", "Pnt ");
	pw_doub(w, "Hrzn", phase[0]);
	pw_doub(w, "Vrtc", phase[1]);
	pw_end(w);
}

static float light_angle(const FxEffect *e, const Document *d) {
	return (e->use_global_light && d) ? d->global_light_angle : e->angle;
}

static void write_one(PsdW *w, const FxEffect *e, const Document *d, const char *const *ids) {
	switch (e->kind) {
	case FX_DROP_SHADOW: case FX_INNER_SHADOW:
		common(w, e);
		rgb_obj(w, "Clr ", e->rgb);
		pw_bool(w, "uglg", false);
		pw_unit(w, "lagl", "#Ang", light_angle(e, d));
		pw_unit(w, "Dstn", "#Pxl", e->distance);
		pw_unit(w, "Ckmt", "#Pxl", e->spread * 100.0);
		pw_unit(w, "blur", "#Pxl", e->size);
		pw_unit(w, "Nose", "#Prc", e->noise * 100.0);
		pw_bool(w, "AntA", e->anti_alias);
		contour(w, "TrnS", &e->contour);
		if (e->kind == FX_DROP_SHADOW) pw_bool(w, "layerConceals", e->knocks_out);
		break;
	case FX_OUTER_GLOW: case FX_INNER_GLOW:
		common(w, e);
		if (e->has_grad) gradient_keys(w, &e->grad);
		else rgb_obj(w, "Clr ", e->rgb);
		pw_enum(w, "GlwT", "BETE", e->precise ? "PrBL" : "SfBL");
		pw_unit(w, "Ckmt", "#Pxl", e->spread * 100.0);
		pw_unit(w, "blur", "#Pxl", e->size);
		pw_unit(w, "Nose", "#Prc", e->noise * 100.0);
		pw_unit(w, "ShdN", "#Prc", e->jitter * 100.0);
		pw_bool(w, "AntA", e->anti_alias);
		contour(w, "TrnS", &e->contour);
		pw_unit(w, "Inpr", "#Prc", e->range * 100.0);
		if (e->kind == FX_INNER_GLOW) pw_enum(w, "glwS", "IGSr", e->from_center ? "SrcC" : "SrcE");
		break;
	case FX_STROKE: {
		static const char *styl[3] = { "OutF", "InsF", "CtrF" };
		common(w, e);
		pw_enum(w, "Styl", "FStl", styl[iclamp(e->stroke_pos, 0, 2)]);
		pw_unit(w, "Sz  ", "#Pxl", e->size);
		pw_bool(w, "overprint", false);
		if (e->fill_type == 2) {
			pw_enum(w, "PntT", "FrFl", "Ptrn");
			pattern_ref(w, ids[0], d);
			pw_unit(w, "Scl ", "#Prc", e->pat_scale * 100.0);
		} else if (e->fill_type == 1 || e->has_grad) {
			pw_enum(w, "PntT", "FrFl", "GrFl");
			gradient_keys(w, &e->grad);
		} else {
			pw_enum(w, "PntT", "FrFl", "SClr");
			rgb_obj(w, "Clr ", e->rgb);
		}
		break;
	}
	case FX_COLOR_OVERLAY:
		common(w, e);
		rgb_obj(w, "Clr ", e->rgb);
		break;
	case FX_GRADIENT_OVERLAY:
		common(w, e);
		gradient_keys(w, &e->grad);
		pw_bool(w, "Dthr", false);
		break;
	case FX_PATTERN_OVERLAY:
		common(w, e);
		pattern_ref(w, ids[0], d);
		pw_unit(w, "Scl ", "#Prc", e->pat_scale * 100.0);
		placement(w, e->pat_angle, e->pat_id[0] ? e->pat_link : true, e->pat_phase);
		break;
	case FX_SATIN:
		common(w, e);
		rgb_obj(w, "Clr ", e->rgb);
		pw_bool(w, "AntA", e->anti_alias);
		pw_bool(w, "Invr", e->invert);
		pw_unit(w, "lagl", "#Ang", e->angle);
		pw_unit(w, "Dstn", "#Pxl", e->distance);
		pw_unit(w, "blur", "#Pxl", e->size);
		contour(w, "MpgS", &e->contour);
		break;
	case FX_BEVEL: {
		static const char *style[5] = { "InrB", "OtrB", "Embs", "PlEb", "strokeEmboss" };
		static const char *tech[3] = { "SfBL", "PrBL", "Slmt" };
		pw_bool(w, "enab", e->enabled);
		pw_bool(w, "present", true);
		pw_bool(w, "showInDialog", true);
		pw_enum(w, "hglM", "BlnM", blend_id(e->hi_blend));
		rgb_obj(w, "hglC", e->hi_rgb);
		pw_unit(w, "hglO", "#Prc", fclamp(e->hi_opacity, 0, 1) * 100.0);
		pw_enum(w, "sdwM", "BlnM", blend_id(e->sh_blend));
		rgb_obj(w, "sdwC", e->sh_rgb);
		pw_unit(w, "sdwO", "#Prc", fclamp(e->sh_opacity, 0, 1) * 100.0);
		pw_enum(w, "bvlT", "bvlT", tech[iclamp(e->tech, 0, 2)]);
		pw_enum(w, "bvlS", "BESl", style[iclamp(e->bevel_style, 0, 4)]);
		pw_bool(w, "uglg", false);
		pw_unit(w, "lagl", "#Ang", light_angle(e, d));
		pw_unit(w, "Lald", "#Ang", (e->use_global_light && d) ? d->global_light_altitude : e->altitude);
		pw_unit(w, "srgR", "#Prc", e->depth * 100.0);
		pw_unit(w, "blur", "#Pxl", e->size);
		pw_enum(w, "bvlD", "BESs", e->bevel_up ? "In  " : "Out ");
		contour(w, "TrnS", &e->gloss);
		pw_bool(w, "antialiasGloss", false);
		pw_unit(w, "Sftn", "#Pxl", e->soften);
		pw_bool(w, "useShape", false);
		pw_bool(w, "useTexture", e->bevel_tex);
		if (e->bevel_tex) {
			pw_bool(w, "InvT", e->tex_invert);
			pw_unit(w, "Scl ", "#Prc", e->tex_scale * 100.0);
			pw_unit(w, "textureDepth", "#Prc", e->tex_depth * 100.0);
			pattern_ref(w, ids[1], d);
			placement(w, 0.0f, e->tex_id[0] ? e->tex_link : true, e->tex_phase);
		}
		break;
	}
	default: break;
	}
}

static const char *kind_key(FxKind k) {
	switch (k) {
	case FX_DROP_SHADOW: return "DrSh";
	case FX_INNER_SHADOW: return "IrSh";
	case FX_OUTER_GLOW: return "OrGl";
	case FX_INNER_GLOW: return "IrGl";
	case FX_BEVEL: return "ebbl";
	case FX_SATIN: return "ChFX";
	case FX_COLOR_OVERLAY: return "SoFi";
	case FX_GRADIENT_OVERLAY: return "GrFl";
	case FX_PATTERN_OVERLAY: return "patternFill";
	case FX_STROKE: return "FrFX";
	default: return NULL;
	}
}

static const char *multi_key(FxKind k) {
	switch (k) {
	case FX_DROP_SHADOW: return "dropShadowMulti";
	case FX_INNER_SHADOW: return "innerShadowMulti";
	case FX_COLOR_OVERLAY: return "solidFillMulti";
	case FX_GRADIENT_OVERLAY: return "gradientFillMulti";
	case FX_STROKE: return "frameFXMulti";
	default: return NULL;
	}
}

void psd_save_fx(PsdW *x, const Layer *l, const Document *d, SavePatterns *sp) {
	const Fx *fx = l->fx;
	if (!fx || fx->n <= 0) return;
	static const FxKind ORDER[] = { FX_DROP_SHADOW, FX_INNER_SHADOW, FX_OUTER_GLOW, FX_INNER_GLOW, FX_BEVEL,
		FX_SATIN, FX_COLOR_OVERLAY, FX_GRADIENT_OVERLAY, FX_PATTERN_OVERLAY, FX_STROKE };
	PsdW w;
	pw_init(&w);
	pw_u32(&w, 0); /* object-based effects version */
	pw_versioned(&w, "null");
	pw_unit(&w, "Scl ", "#Prc", 100.0);
	pw_bool(&w, "masterFXSwitch", fx->on);
	for (size_t k = 0; k < sizeof ORDER / sizeof *ORDER; k++) {
		int count = 0;
		for (int i = 0; i < fx->n; i++) count += fx->e[i].kind == ORDER[k];
		if (!count) continue;
		const char *multi = count > 1 ? multi_key(ORDER[k]) : NULL;
		if (multi) pw_list(&w, multi);
		for (int i = 0; i < fx->n; i++) {
			const FxEffect *e = &fx->e[i];
			if (e->kind != ORDER[k]) continue;
			/* the pattern ids this effect paints with: its document pattern, or the built-in
			 * tile (in the colours it paints with) saved alongside under a cphoto id */
			const char *ids[2] = { "", "" };
			bool uses_pat = e->kind == FX_PATTERN_OVERLAY || (e->kind == FX_STROKE && e->fill_type == 2);
			if (uses_pat) {
				static const float white[3] = { 1, 1, 1 };
				if (e->pat_id[0]) { save_pattern_use(sp, e->pat_id); ids[0] = e->pat_id; }
				else ids[0] = save_pattern_builtin(sp, e->pat_kind, e->rgb, white);
			}
			if (e->kind == FX_BEVEL && e->bevel_tex) {
				static const float white[3] = { 1, 1, 1 }, black[3] = { 0, 0, 0 };
				if (e->tex_id[0]) { save_pattern_use(sp, e->tex_id); ids[1] = e->tex_id; }
				else ids[1] = save_pattern_builtin(sp, e->tex_pat, white, black);
			}
			pw_obj(&w, multi ? NULL : kind_key(e->kind), kind_key(e->kind));
			write_one(&w, e, d, ids);
			pw_end(&w);
			if (!multi) break; /* a kind without a list keeps its first instance, as Photoshop does */
		}
		if (multi) pw_end(&w);
	}
	pw_end(&w);
	pw_block(x, "lfx2", w.b, w.n, 2);
	pw_free(&w);
	/* fxrp, always: linked patterns tile from it. Without one cphoto anchors at the shape's
	 * top-left (psd_fx_paint.c), so that is the point written, and Photoshop agrees. */
	double ref[2] = { fx->ref[0], fx->ref[1] };
	if (!fx->has_ref) {
		Rect cb = surface_content_bounds(&l->pixels);
		ref[0] = rect_is_empty(cb) ? 0.0 : (double)(cb.x0 + l->ox);
		ref[1] = rect_is_empty(cb) ? 0.0 : (double)(cb.y0 + l->oy);
	}
	PsdW r;
	pw_init(&r);
	pw_f64(&r, ref[0]);
	pw_f64(&r, ref[1]);
	pw_block(x, "fxrp", r.b, r.n, 2);
	pw_free(&r);
}
