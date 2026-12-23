/* Phase 2: shared settings apply functions and schema-driven dialog operations (L5).
 * Both the GUI dialogs and the LLM dispatcher call the same apply functions. */
#define PC_MEM_TAG MEM_MISC
#include "llm.h"
#include "engine_vec.h"
#include "plat.h"
#include <stdio.h>
#include <ctype.h>
#include <string.h>

static bool has_doc(Session *s) { return s && s->doc != NULL; }
static bool has_sel(Session *s) { return s && s->doc && s->doc->has_selection; }
static bool can_edit_px(Session *s) {
	if (!has_doc(s)) return false;
	const Layer *l = doc_active(s->doc);
	if (!l || !l->visible || !doc_layer_ancestors_visible(s->doc, s->doc->active)) return false;
	return doc_layer_can(s->doc, s->doc->active, LOCK_ACT_PAINT, session_paints_mask(s, l));
}
static bool active_is_text(Session *s) { return has_doc(s) && doc_active(s->doc)->kind == LAYER_TEXT; }
static bool active_is_smart(Session *s) { return has_doc(s) && doc_active(s->doc)->kind == LAYER_SMART; }
static bool active_is_shape(Session *s) { return has_doc(s) && doc_active(s->doc)->kind == LAYER_SHAPE; }
static bool can_fade(Session *s) { return engine_can_fade(s); }

/* ---- shared settings apply functions (called by both GUI dialogs and LLM) ---- */

bool llm_apply_image_size(Session *s, const LlmImageSizeSettings *p, char *err, size_t cap) {
	if (!has_doc(s)) { snprintf(err, cap, "no open document"); return false; }
	if (p->w < 1 || p->h < 1 || p->w > 30000 || p->h > 30000) {
		snprintf(err, cap, "image size must be in 1..30000"); return false;
	}
	if (!session_image_size(s, p->w, p->h, p->dpi > 0 ? p->dpi : s->doc->dpi, p->resample, p->mode, p->scale_styles)) {
		snprintf(err, cap, "image size failed"); return false;
	}
	return true;
}

bool llm_apply_canvas_size(Session *s, const LlmCanvasSizeSettings *p, char *err, size_t cap) {
	if (!has_doc(s)) { snprintf(err, cap, "no open document"); return false; }
	if (p->w < 1 || p->h < 1 || p->w > 30000 || p->h > 30000) {
		snprintf(err, cap, "canvas size must be in 1..30000"); return false;
	}
	if (!session_canvas_size(s, p->w, p->h, iclamp(p->anchor_x, 0, 2), iclamp(p->anchor_y, 0, 2), p->ext)) {
		snprintf(err, cap, "canvas size failed"); return false;
	}
	return true;
}

bool llm_apply_rotate_canvas(Session *s, const LlmRotateCanvasSettings *p, char *err, size_t cap) {
	if (!has_doc(s)) { snprintf(err, cap, "no open document"); return false; }
	if (!session_rotate_canvas_arbitrary(s, p->deg_cw, p->interp)) {
		snprintf(err, cap, "rotate canvas failed"); return false;
	}
	return true;
}

bool llm_apply_trim(Session *s, const LlmTrimSettings *p, char *err, size_t cap) {
	if (!has_doc(s)) { snprintf(err, cap, "no open document"); return false; }
	if (!session_trim(s, p->based, p->top, p->bottom, p->left, p->right)) {
		snprintf(err, cap, "nothing to trim"); return false;
	}
	return true;
}

bool llm_apply_fill(Session *s, const LlmFillSettings *p, char *err, size_t cap) {
	if (!can_edit_px(s)) { snprintf(err, cap, "active layer cannot be edited"); return false; }
	engine_fill_advanced(s, p->kind, p->color, fclamp(p->opacity, 0.0f, 1.0f),
		p->mode, p->preserve_alpha, p->pat_scale > 0 ? p->pat_scale : 1.0f, p->pat_angle);
	return true;
}

bool llm_apply_stroke(Session *s, const LlmStrokeSettings *p, char *err, size_t cap) {
	if (!can_edit_px(s) || !has_sel(s)) { snprintf(err, cap, "stroke requires an active editable layer and selection"); return false; }
	engine_stroke_selection(s, fclamp(p->width, 1.0f, 500.0f), iclamp(p->position, 0, 2),
		p->color, fclamp(p->opacity, 0.0f, 1.0f), p->mode, p->preserve_alpha);
	return true;
}

/* ---- JSON adapters for dialog operations ----
 * llm_op_run has checked the settings against the schema (every key known, every type, range
 * and enum right), so these read values without guessing. Percentages are 0..100 everywhere. */

static float pct(const JsonVal *a, const char *k, double def) { return (float)(json_num(json_get(a, k), def) / 100.0); }
static float num(const JsonVal *a, const char *k, double def) { return (float)json_num(json_get(a, k), def); }
static int pick(const JsonVal *a, const char *k, const char *const *names, int n, int def) {
	const char *v = json_str(json_get(a, k), NULL);
	for (int i = 0; v && i < n; i++) if (!strcmp(names[i], v)) return i;
	return def;
}
static BlendMode blend_of(const JsonVal *a, BlendMode def) { return llm_parse_blend(json_str(json_get(a, "blend"), NULL), def); }

/* indexed like ResampleMode */
static const char *const RESAMPLE_NAMES[] = { "nearest", "bilinear", "bicubic", "bicubic_smoother", "bicubic_sharper",
	"bicubic_automatic", "lanczos", "preserve_details" };
static const char *const EXT_NAMES[] = { "background", "foreground", "white", "black", "gray", "transparent" };
static const char *const TRIM_NAMES[] = { "transparent", "top_left", "bottom_right" };
static const char *const INTERP_NAMES[] = { "nearest", "bilinear", "bicubic" };
static const char *const FILL_NAMES[] = { "foreground", "background", "color", "pattern", "black", "gray", "white" };
static const char *const POSITION_NAMES[] = { "inside", "center", "outside" };
static const char *const ANCHOR_NAMES[] = { "start", "center", "end" };
static const char *const CR_NAMES[] = { "sampled", "reds", "yellows", "greens", "cyans", "blues", "magentas",
	"highlights", "midtones", "shadows", "out_of_gamut", "skin_tones" };
static const char *const REFINE_OUT_NAMES[] = { "selection", "layer_mask", "new_layer_with_mask" };
static const char *const GRAD_NAMES[] = { "fg_to_bg", "fg_to_transparent", "black_to_white", "spectrum", "sunset", "ocean" };
static const char *const PAT_NAMES[] = { "checker", "diagonal_stripes", "dots", "crosshatch", "brick", "hex_grid" };
static const char *const WARP_NAMES[] = { "none", "arc", "arc_lower", "arc_upper", "arch", "bulge", "shell_lower", "shell_upper",
	"flag", "wave", "fish", "rise", "fisheye", "inflate", "squeeze", "twist" };
#define NAMES(a) a, (int)(sizeof a / sizeof a[0])

static bool op_image_size(Session *s, const JsonVal *a, char *err, size_t cap) {
	LlmImageSizeSettings p = {
		json_int(json_get(a, "width"), s->doc->w),
		json_int(json_get(a, "height"), s->doc->h),
		num(a, "dpi", s->doc->dpi),
		json_bool(json_get(a, "resample"), true),
		(ResampleMode)pick(a, "method", NAMES(RESAMPLE_NAMES), RESAMPLE_BICUBIC_AUTOMATIC),
		json_bool(json_get(a, "scale_styles"), true)
	};
	return llm_apply_image_size(s, &p, err, cap);
}

static bool op_canvas_size(Session *s, const JsonVal *a, char *err, size_t cap) {
	LlmCanvasSizeSettings p = {
		json_int(json_get(a, "width"), s->doc->w),
		json_int(json_get(a, "height"), s->doc->h),
		pick(a, "anchor_x", NAMES(ANCHOR_NAMES), 1),
		pick(a, "anchor_y", NAMES(ANCHOR_NAMES), 1),
		(ExtColorKind)pick(a, "extension", NAMES(EXT_NAMES), EXT_TRANSPARENT)
	};
	return llm_apply_canvas_size(s, &p, err, cap);
}

static bool op_rotate_arb(Session *s, const JsonVal *a, char *err, size_t cap) {
	LlmRotateCanvasSettings p = { json_num(json_get(a, "angle"), 0.0), (InterpMode)pick(a, "interpolation", NAMES(INTERP_NAMES), INTERP_BICUBIC) };
	return llm_apply_rotate_canvas(s, &p, err, cap);
}

static bool op_trim(Session *s, const JsonVal *a, char *err, size_t cap) {
	LlmTrimSettings p = {
		(TrimBasedOn)pick(a, "based_on", NAMES(TRIM_NAMES), TRIM_TRANSPARENT),
		json_bool(json_get(a, "top"), true),
		json_bool(json_get(a, "bottom"), true),
		json_bool(json_get(a, "left"), true),
		json_bool(json_get(a, "right"), true)
	};
	return llm_apply_trim(s, &p, err, cap);
}

/* The optional 'color' of an op into col, which keeps its default when it is not given. False with a
 * message when it is there and is not a colour: ignoring it would draw in the wrong one. */
static bool opt_color(const JsonVal *a, float col[4], bool *given, char *err, size_t cap) {
	const JsonVal *v = json_get(a, "color");
	float c[4];
	if (given) *given = false;
	if (!v || v->type == JSON_NULL) return true;
	if (!llm_parse_color(v, c)) { snprintf(err, cap, "'color' is not a colour ('#rrggbb' or [r, g, b])"); return false; }
	memcpy(col, c, sizeof c);
	if (given) *given = true;
	return true;
}

static bool op_fill_dlg(Session *s, const JsonVal *a, char *err, size_t cap) {
	LlmFillSettings p = { 0, { s->fg[0], s->fg[1], s->fg[2], 1.0f }, 1.0f, BLEND_NORMAL, false, 1.0f, 0.0f };
	p.kind = pick(a, "contents", NAMES(FILL_NAMES), 0);
	bool has_color;
	if (!opt_color(a, p.color, &has_color, err, cap)) return false;
	if (p.kind == 2 && !has_color) { snprintf(err, cap, "contents 'color' needs 'color'"); return false; }
	if (has_color && p.kind != 2) { snprintf(err, cap, "'color' is only used with contents 'color'"); return false; }
	p.opacity = pct(a, "opacity", 100);
	p.mode = blend_of(a, BLEND_NORMAL);
	p.preserve_alpha = json_bool(json_get(a, "preserve_alpha"), false);
	p.pat_scale = pct(a, "pattern_scale", 100);
	p.pat_angle = num(a, "pattern_angle", 0);
	return llm_apply_fill(s, &p, err, cap);
}

static bool op_stroke_dlg(Session *s, const JsonVal *a, char *err, size_t cap) {
	LlmStrokeSettings p = { 3.0f, 1, { s->fg[0], s->fg[1], s->fg[2], 1.0f }, 1.0f, BLEND_NORMAL, false };
	p.width = num(a, "width", 3);
	p.position = pick(a, "position", NAMES(POSITION_NAMES), 1);
	if (!opt_color(a, p.color, NULL, err, cap)) return false;
	p.opacity = pct(a, "opacity", 100);
	p.mode = blend_of(a, BLEND_NORMAL);
	p.preserve_alpha = json_bool(json_get(a, "preserve_alpha"), false);
	return llm_apply_stroke(s, &p, err, cap);
}

static bool op_fade(Session *s, const JsonVal *a, char *err, size_t cap) {
	if (!engine_can_fade(s)) { snprintf(err, cap, "nothing eligible to fade"); return false; }
	engine_fade_commit(s, pct(a, "opacity", 50), blend_of(a, BLEND_NORMAL));
	return true;
}

static bool op_caf(Session *s, const JsonVal *a, char *err, size_t cap) {
	(void)a;
	if (!has_sel(s) || !can_edit_px(s)) { snprintf(err, cap, "content-aware fill requires a selection and editable layer"); return false; }
	if (!m5_content_aware_fill(s)) { snprintf(err, cap, "content-aware fill produced no pixels"); return false; }
	return true;
}

static bool op_sel_expand(Session *s, const JsonVal *a, char *err, size_t cap) {
	(void)err; (void)cap;
	engine_select_expand(s, num(a, "radius", 5));
	return true;
}
static bool op_sel_contract(Session *s, const JsonVal *a, char *err, size_t cap) {
	(void)err; (void)cap;
	engine_select_contract(s, num(a, "radius", 5), json_bool(json_get(a, "canvas_bounds"), false));
	return true;
}
static bool op_sel_border(Session *s, const JsonVal *a, char *err, size_t cap) {
	(void)err; (void)cap;
	engine_select_border(s, num(a, "width", 5));
	return true;
}
static bool op_sel_smooth(Session *s, const JsonVal *a, char *err, size_t cap) {
	(void)err; (void)cap;
	engine_select_smooth(s, num(a, "radius", 5));
	return true;
}
static bool op_sel_feather(Session *s, const JsonVal *a, char *err, size_t cap) {
	(void)err; (void)cap;
	engine_select_feather(s, num(a, "radius", 5), json_bool(json_get(a, "canvas_bounds"), false));
	return true;
}
static bool op_sel_color_range(Session *s, const JsonVal *a, char *err, size_t cap) {
	ColorRangeOptions o;
	memset(&o, 0, sizeof o);
	o.kind = (ColorRangeKind)pick(a, "select", NAMES(CR_NAMES), CR_SAMPLED);
	float col[4] = { s->fg[0], s->fg[1], s->fg[2], 1.0f };
	if (!opt_color(a, col, NULL, err, cap)) return false;
	o.sampled_rgb[0] = col[0]; o.sampled_rgb[1] = col[1]; o.sampled_rgb[2] = col[2];
	o.fuzziness = num(a, "fuzziness", 40);
	o.invert = json_bool(json_get(a, "invert"), false);
	engine_select_color_range(s, &o);
	return true;
}
static bool op_sel_mask(Session *s, const JsonVal *a, char *err, size_t cap) {
	RefineParams p = {
		num(a, "radius", 2), json_bool(json_get(a, "smart_radius"), false),
		num(a, "smooth", 0), num(a, "feather", 0), num(a, "contrast", 0), num(a, "shift_edge", 0),
		json_bool(json_get(a, "decontaminate"), false), num(a, "decontaminate_amount", 50)
	};
	if (!engine_select_refine(s, &p, pick(a, "output", NAMES(REFINE_OUT_NAMES), 0))) { snprintf(err, cap, "select and mask failed"); return false; }
	return true;
}

/* a field set from key when present */
#define OPT(a, key, dst) do { if (json_has(a, key)) (dst) = (float)json_num(json_get(a, key), (dst)); } while (0)

static bool op_tone_sh(Session *s, const JsonVal *a, char *err, size_t cap) {
	ShadowsHighlightsParams p = op_shadows_highlights_default();
	OPT(a, "shadow_amount", p.shadow_amount); OPT(a, "shadow_tone", p.shadow_tone); OPT(a, "shadow_radius", p.shadow_radius);
	OPT(a, "highlight_amount", p.highlight_amount); OPT(a, "highlight_tone", p.highlight_tone); OPT(a, "highlight_radius", p.highlight_radius);
	OPT(a, "color", p.color); OPT(a, "midtone", p.midtone);
	if (!session_tone_shadows_highlights(s, &p)) { snprintf(err, cap, "shadows/highlights failed"); return false; }
	return true;
}

static bool op_tone_hdr(Session *s, const JsonVal *a, char *err, size_t cap) {
	HdrToningParams p = op_hdr_toning_default();
	OPT(a, "radius", p.radius); OPT(a, "strength", p.strength); OPT(a, "gamma", p.gamma); OPT(a, "exposure", p.exposure);
	OPT(a, "detail", p.detail); OPT(a, "shadow", p.shadow); OPT(a, "highlight", p.highlight);
	OPT(a, "vibrance", p.vibrance); OPT(a, "saturation", p.saturation);
	if (!session_tone_hdr_toning(s, &p)) { snprintf(err, cap, "HDR toning failed"); return false; }
	return true;
}

static bool op_tone_match(Session *s, const JsonVal *a, char *err, size_t cap) {
	MatchColorParams p = op_match_color_default();
	OPT(a, "luminance", p.luminance); OPT(a, "intensity", p.intensity); OPT(a, "fade", p.fade);
	if (json_has(a, "neutralize")) p.neutralize = json_bool(json_get(a, "neutralize"), p.neutralize);
	if (json_has(a, "source_layer")) {
		p.source_layer = json_int(json_get(a, "source_layer"), -1);
		if (p.source_layer >= s->doc->nlayers) { snprintf(err, cap, "source_layer %d does not exist", p.source_layer); return false; }
	}
	if (!session_tone_match_color(s, &p)) { snprintf(err, cap, "match color failed"); return false; }
	return true;
}

static bool op_tone_replace(Session *s, const JsonVal *a, char *err, size_t cap) {
	ReplaceColorParams p = op_replace_color_default();
	float col[4];
	bool has_color;
	if (!opt_color(a, col, &has_color, err, cap)) return false;
	if (has_color) { p.color[0] = col[0]; p.color[1] = col[1]; p.color[2] = col[2]; }
	OPT(a, "fuzziness", p.fuzziness); OPT(a, "hue", p.hue); OPT(a, "saturation", p.saturation); OPT(a, "lightness", p.lightness);
	if (!session_tone_replace_color(s, &p)) { snprintf(err, cap, "replace color failed"); return false; }
	return true;
}

static bool op_new_group(Session *s, const JsonVal *a, char *err, size_t cap) {
	(void)err; (void)cap;
	layer_new_group(s, json_str(json_get(a, "name"), NULL), blend_of(a, BLEND_PASS_THROUGH), pct(a, "opacity", 100),
		json_bool(json_get(a, "from_active"), false));
	return true;
}

static bool op_fill_solid(Session *s, const JsonVal *a, char *err, size_t cap) {
	float col[4] = { s->fg[0], s->fg[1], s->fg[2], 1.0f };
	if (!opt_color(a, col, NULL, err, cap)) return false;
	layer_new_fill(s, FILL_SOLID, col, NULL, 0, 1.0f, 0.0f);
	return true;
}

static bool op_fill_gradient(Session *s, const JsonVal *a, char *err, size_t cap) {
	(void)err; (void)cap;
	FxGradient g = { 0 }; /* the preset keeps the geometry already in it */
	op_gradient_init_preset(&g, pick(a, "preset", NAMES(GRAD_NAMES), 0), s->fg, s->bg);
	OPT(a, "angle", g.angle);
	if (json_has(a, "scale")) g.scale = pct(a, "scale", 100);
	if (json_has(a, "reverse")) g.reverse = json_bool(json_get(a, "reverse"), false);
	layer_new_fill(s, FILL_GRADIENT, s->fg, &g, 0, 1.0f, 0.0f);
	return true;
}

static bool op_new_fill_pattern(Session *s, const JsonVal *a, char *err, size_t cap) {
	(void)err; (void)cap;
	layer_new_fill(s, FILL_PATTERN, s->fg, NULL, pick(a, "pattern", NAMES(PAT_NAMES), 0), pct(a, "scale", 100), num(a, "angle", 0));
	return true;
}

static bool op_global_light(Session *s, const JsonVal *a, char *err, size_t cap) {
	(void)err; (void)cap;
	doc_set_global_light(s, num(a, "angle", s->doc->global_light_angle), num(a, "altitude", s->doc->global_light_altitude), true);
	return true;
}

static bool op_scale_fx(Session *s, const JsonVal *a, char *err, size_t cap) {
	if (!layer_fx_scale(s, s->doc->active, pct(a, "scale", 100))) { snprintf(err, cap, "active layer has no effects to scale"); return false; }
	return true;
}

static bool op_fx_kind(Session *s, FxKind kind, const JsonVal *a, char *err, size_t cap) {
	const Layer *l = doc_active(s->doc);
	if (!layer_supports_fx(l)) { snprintf(err, cap, "active layer does not support layer styles"); return false; }
	float col[4];
	bool has_color;
	if (!opt_color(a, col, &has_color, err, cap)) return false;
	Fx fx;
	if (l->fx) fx = *l->fx; else memset(&fx, 0, sizeof fx);
	fx.on = true;
	FxEffect *e = fx_ensure_kind(&fx, kind);
	if (!e) { snprintf(err, cap, "too many effects on layer"); return false; }
	e->enabled = json_bool(json_get(a, "enabled"), true);
	if (json_has(a, "opacity")) e->opacity = pct(a, "opacity", 75);
	if (json_has(a, "blend")) e->blend = blend_of(a, (BlendMode)e->blend);
	if (has_color) { e->rgb[0] = col[0]; e->rgb[1] = col[1]; e->rgb[2] = col[2]; }
	OPT(a, "size", e->size); OPT(a, "distance", e->distance); OPT(a, "angle", e->angle);
	if (json_has(a, "spread")) e->spread = pct(a, "spread", 0);
	layer_fx_set(s, s->doc->active, &fx, true);
	return true;
}

static bool op_fx_drop(Session *s, const JsonVal *a, char *e, size_t c) { return op_fx_kind(s, FX_DROP_SHADOW, a, e, c); }
static bool op_fx_insh(Session *s, const JsonVal *a, char *e, size_t c) { return op_fx_kind(s, FX_INNER_SHADOW, a, e, c); }
static bool op_fx_oglow(Session *s, const JsonVal *a, char *e, size_t c) { return op_fx_kind(s, FX_OUTER_GLOW, a, e, c); }
static bool op_fx_iglow(Session *s, const JsonVal *a, char *e, size_t c) { return op_fx_kind(s, FX_INNER_GLOW, a, e, c); }
static bool op_fx_color(Session *s, const JsonVal *a, char *e, size_t c) { return op_fx_kind(s, FX_COLOR_OVERLAY, a, e, c); }
static bool op_fx_grad(Session *s, const JsonVal *a, char *e, size_t c) { return op_fx_kind(s, FX_GRADIENT_OVERLAY, a, e, c); }
static bool op_fx_pat(Session *s, const JsonVal *a, char *e, size_t c) { return op_fx_kind(s, FX_PATTERN_OVERLAY, a, e, c); }
static bool op_fx_stroke(Session *s, const JsonVal *a, char *e, size_t c) { return op_fx_kind(s, FX_STROKE, a, e, c); }
static bool op_fx_satin(Session *s, const JsonVal *a, char *e, size_t c) { return op_fx_kind(s, FX_SATIN, a, e, c); }
static bool op_fx_bevel(Session *s, const JsonVal *a, char *e, size_t c) { return op_fx_kind(s, FX_BEVEL, a, e, c); }

static bool op_lock_layers(Session *s, const JsonVal *a, char *err, size_t cap) {
	Locks lk = {
		json_bool(json_get(a, "transparent"), false),
		json_bool(json_get(a, "pixels"), false),
		json_bool(json_get(a, "position"), false),
		json_bool(json_get(a, "all"), false)
	};
	if (!m3_lock_layers(s, &lk)) { snprintf(err, cap, "lock layers failed"); return false; }
	return true;
}

static bool op_defringe(Session *s, const JsonVal *a, char *err, size_t cap) {
	if (!m3_defringe(s, num(a, "width", 1))) {
		snprintf(err, cap, "defringe failed"); return false;
	}
	return true;
}
static bool op_rm_black(Session *s, const JsonVal *a, char *err, size_t cap) { (void)a; return m3_remove_matte(s, true) ? true : (snprintf(err, cap, "remove black matte failed"), false); }
static bool op_rm_white(Session *s, const JsonVal *a, char *err, size_t cap) { (void)a; return m3_remove_matte(s, false) ? true : (snprintf(err, cap, "remove white matte failed"), false); }
static bool op_rename_layer(Session *s, const JsonVal *a, char *err, size_t cap) {
	const char *n = json_str(json_get(a, "name"), NULL);
	if (!n || !n[0]) { snprintf(err, cap, "renameLayer requires a non-empty 'name'"); return false; }
	layer_rename(s, s->doc->active, n);
	return true;
}

static bool op_warp_text(Session *s, const JsonVal *a, char *err, size_t cap) {
	int style = pick(a, "style", NAMES(WARP_NAMES), 1);
	if (!text_set_warp(s, style, pct(a, "bend", 50), pct(a, "horizontal_distortion", 0), pct(a, "vertical_distortion", 0))) {
		snprintf(err, cap, "warp text failed"); return false;
	}
	return true;
}
static bool op_lorem(Session *s, const JsonVal *a, char *err, size_t cap) {
	(void)a;
	if (!text_insert_lorem(s, 0, false)) { snprintf(err, cap, "paste lorem ipsum failed"); return false; }
	return true;
}
static bool op_find_text(Session *s, const JsonVal *a, char *err, size_t cap) {
	const char *find = json_str(json_get(a, "find"), NULL);
	const char *repl = json_str(json_get(a, "replace"), "");
	if (!find || !find[0]) { snprintf(err, cap, "findAndReplaceText requires 'find'"); return false; }
	int cnt = 0;
	text_find_replace_all(s, find, repl, &cnt);
	return true;
}

static bool op_place_emb(Session *s, const JsonVal *a, char *err, size_t cap) {
	const char *path = json_str(json_get(a, "path"), NULL);
	if (!path || !path[0]) { snprintf(err, cap, "placeEmbedded requires 'path'"); return false; }
	wchar_t wp[520]; plat_utf8_to_utf16(path, wp, 520);
	if (!m3_place(s, wp, false)) { snprintf(err, cap, "place embedded failed"); return false; }
	return true;
}
static bool op_place_lnk(Session *s, const JsonVal *a, char *err, size_t cap) {
	const char *path = json_str(json_get(a, "path"), NULL);
	if (!path || !path[0]) { snprintf(err, cap, "placeLinked requires 'path'"); return false; }
	wchar_t wp[520]; plat_utf8_to_utf16(path, wp, 520);
	if (!m3_place(s, wp, true)) { snprintf(err, cap, "place linked failed"); return false; }
	return true;
}
static bool op_export_layer(Session *s, const JsonVal *a, char *err, size_t cap) {
	const char *path = json_str(json_get(a, "path"), NULL);
	if (!path || !path[0]) { snprintf(err, cap, "exportAs requires 'path'"); return false; }
	wchar_t wp[520]; plat_utf8_to_utf16(path, wp, 520);
	if (!m3_export_layer_as(s, wp)) { snprintf(err, cap, "export layer failed"); return false; }
	return true;
}

/* an engine refusal's own words (s->status) rather than a generic one */
static bool engine_said(Session *s, bool ok, const char *fallback, char *e, size_t c) {
	if (!ok) snprintf(e, c, "%s", s->status[0] ? s->status : fallback);
	return ok;
}
static bool op_combine_0(Session *s, const JsonVal *a, char *e, size_t c) { (void)a; return engine_said(s, m3_combine_shapes(s, 0), "combine failed", e, c); }
static bool op_combine_1(Session *s, const JsonVal *a, char *e, size_t c) { (void)a; return engine_said(s, m3_combine_shapes(s, 1), "combine failed", e, c); }
static bool op_combine_2(Session *s, const JsonVal *a, char *e, size_t c) { (void)a; return engine_said(s, m3_combine_shapes(s, 2), "combine failed", e, c); }
static bool op_combine_3(Session *s, const JsonVal *a, char *e, size_t c) { (void)a; return engine_said(s, m3_combine_shapes(s, 3), "combine failed", e, c); }
static bool op_combine_4(Session *s, const JsonVal *a, char *e, size_t c) { (void)a; return engine_said(s, m3_combine_shapes(s, 4), "combine failed", e, c); }

static bool op_vector_layer(Session *s, const JsonVal *a, char *e, size_t c) { (void)a; return engine_said(s, vec_merge_layers(s), "merge failed", e, c); }

static bool op_stack_mode(Session *s, int k, char *e, size_t c) {
	return engine_said(s, m3_stack_mode(s, k), "stack mode failed", e, c);
}
static bool op_sm_0(Session *s, const JsonVal *a, char *e, size_t c) { (void)a; return op_stack_mode(s, 0, e, c); }
static bool op_sm_1(Session *s, const JsonVal *a, char *e, size_t c) { (void)a; return op_stack_mode(s, 1, e, c); }
static bool op_sm_2(Session *s, const JsonVal *a, char *e, size_t c) { (void)a; return op_stack_mode(s, 2, e, c); }
static bool op_sm_3(Session *s, const JsonVal *a, char *e, size_t c) { (void)a; return op_stack_mode(s, 3, e, c); }
static bool op_sm_4(Session *s, const JsonVal *a, char *e, size_t c) { (void)a; return op_stack_mode(s, 4, e, c); }
static bool op_sm_5(Session *s, const JsonVal *a, char *e, size_t c) { (void)a; return op_stack_mode(s, 5, e, c); }
static bool op_sm_6(Session *s, const JsonVal *a, char *e, size_t c) { (void)a; return op_stack_mode(s, 6, e, c); }
static bool op_sm_7(Session *s, const JsonVal *a, char *e, size_t c) { (void)a; return op_stack_mode(s, 7, e, c); }
static bool op_sm_8(Session *s, const JsonVal *a, char *e, size_t c) { (void)a; return op_stack_mode(s, 8, e, c); }
static bool op_sm_9(Session *s, const JsonVal *a, char *e, size_t c) { (void)a; return op_stack_mode(s, 9, e, c); }
static bool op_sm_10(Session *s, const JsonVal *a, char *e, size_t c) { (void)a; return op_stack_mode(s, 10, e, c); }
static bool op_sm_11(Session *s, const JsonVal *a, char *e, size_t c) { (void)a; return op_stack_mode(s, 11, e, c); }

/* Schemas. @BLEND@ and @COLOR@ expand to the blend-mode enum and the colour schema (expand()). */
#define E0 "{\"type\":\"object\",\"additionalProperties\":false,\"properties\":{}}"
#define OBJ(props) "{\"type\":\"object\",\"additionalProperties\":false,\"properties\":{" props "}}"
#define OBJR(req, props) "{\"type\":\"object\",\"additionalProperties\":false,\"required\":[" req "],\"properties\":{" props "}}"
#define NUM(k, lo, hi, d) "\"" k "\":{\"type\":\"number\",\"minimum\":" #lo ",\"maximum\":" #hi ",\"description\":\"" d "\"}"
#define INT(k, lo, hi, d) "\"" k "\":{\"type\":\"integer\",\"minimum\":" #lo ",\"maximum\":" #hi ",\"description\":\"" d "\"}"
#define BOOL(k) "\"" k "\":{\"type\":\"boolean\"}"
#define STR(k, d) "\"" k "\":{\"type\":\"string\",\"maxLength\":1024,\"description\":\"" d "\"}"
#define ENUM(k, list) "\"" k "\":{\"type\":\"string\",\"enum\":[" list "]}"
#define BLEND "\"blend\":@BLEND@"
#define COLOR(k) "\"" k "\":@COLOR@"
#define S_FX OBJ(BOOL("enabled") "," NUM("opacity", 0, 100, "%") "," BLEND "," COLOR("color") "," NUM("size", 0, 250, "px") "," \
	NUM("distance", 0, 30000, "px") "," NUM("spread", 0, 100, "%") "," NUM("angle", -180, 180, "degrees"))

static const LlmOpSpec LLM_OPS_1[] = {
	{ "image.imageSize", "Resize the image (pixels and DPI)", OBJ(INT("width", 1, 30000, "px") "," INT("height", 1, 30000, "px") "," NUM("dpi", 1, 10000, "pixels per inch") "," BOOL("resample") ","
		ENUM("method", "\"nearest\",\"bilinear\",\"bicubic\",\"bicubic_smoother\",\"bicubic_sharper\",\"bicubic_automatic\",\"lanczos\",\"preserve_details\"") "," BOOL("scale_styles")), has_doc, op_image_size },
	{ "image.canvasSize", "Resize the canvas around an anchor", OBJ(INT("width", 1, 30000, "px") "," INT("height", 1, 30000, "px") "," ENUM("anchor_x", "\"start\",\"center\",\"end\"") "," ENUM("anchor_y", "\"start\",\"center\",\"end\"") ","
		ENUM("extension", "\"background\",\"foreground\",\"white\",\"black\",\"gray\",\"transparent\"")), has_doc, op_canvas_size },
	{ "image.rotation.arbitrary", "Rotate the canvas clockwise by an angle", OBJR("\"angle\"", NUM("angle", -360, 360, "degrees clockwise") "," ENUM("interpolation", "\"nearest\",\"bilinear\",\"bicubic\"")), has_doc, op_rotate_arb },
	{ "image.trim", "Trim transparent or uniform borders", OBJ(ENUM("based_on", "\"transparent\",\"top_left\",\"bottom_right\"") "," BOOL("top") "," BOOL("bottom") "," BOOL("left") "," BOOL("right")), has_doc, op_trim },
	{ "edit.fill", "Fill the layer or selection", OBJ(ENUM("contents", "\"foreground\",\"background\",\"color\",\"pattern\",\"black\",\"gray\",\"white\"") "," COLOR("color") "," NUM("opacity", 0, 100, "%") "," BLEND "," BOOL("preserve_alpha") ","
		NUM("pattern_scale", 5, 1000, "%") "," NUM("pattern_angle", -180, 180, "degrees")), can_edit_px, op_fill_dlg },
	{ "edit.stroke", "Stroke the selection outline", OBJ(NUM("width", 1, 500, "px") "," ENUM("position", "\"inside\",\"center\",\"outside\"") "," COLOR("color") "," NUM("opacity", 0, 100, "%") "," BLEND "," BOOL("preserve_alpha")), has_sel, op_stroke_dlg },
	{ "edit.fade", "Fade the previous edit", OBJ(NUM("opacity", 0, 100, "%") "," BLEND), can_fade, op_fade },
	{ "edit.contentAwareFill", "Fill the selection from its surroundings (PatchMatch)", E0, has_sel, op_caf },
	{ "select.modify.expand", "Expand the selection", OBJ(NUM("radius", 1, 500, "px")), has_sel, op_sel_expand },
	{ "select.modify.contract", "Contract the selection", OBJ(NUM("radius", 1, 500, "px") "," BOOL("canvas_bounds")), has_sel, op_sel_contract },
	{ "select.modify.border", "Turn the selection into a border", OBJ(NUM("width", 1, 200, "px")), has_sel, op_sel_border },
	{ "select.modify.smooth", "Smooth the selection outline", OBJ(NUM("radius", 1, 100, "px")), has_sel, op_sel_smooth },
	{ "select.modify.feather", "Feather the selection edge", OBJ(NUM("radius", 0.2, 250, "px") "," BOOL("canvas_bounds")), has_sel, op_sel_feather },
	{ "select.colorRange", "Select by colour range", OBJ(ENUM("select", "\"sampled\",\"reds\",\"yellows\",\"greens\",\"cyans\",\"blues\",\"magentas\",\"highlights\",\"midtones\",\"shadows\",\"out_of_gamut\",\"skin_tones\"") ","
		COLOR("color") "," NUM("fuzziness", 0, 200, "") "," BOOL("invert")), has_doc, op_sel_color_range },
	{ "select.selectAndMask", "Refine the selection edge", OBJ(NUM("radius", 0, 250, "px") "," BOOL("smart_radius") "," NUM("smooth", 0, 100, "") "," NUM("feather", 0, 250, "px") "," NUM("contrast", 0, 100, "%") ","
		NUM("shift_edge", -100, 100, "%") "," BOOL("decontaminate") "," NUM("decontaminate_amount", 0, 100, "%") "," ENUM("output", "\"selection\",\"layer_mask\",\"new_layer_with_mask\"")), has_sel, op_sel_mask },
	{ "image.adjustments.shadowsHighlights", "Shadows/Highlights", OBJ(NUM("shadow_amount", 0, 100, "%") "," NUM("shadow_tone", 0, 100, "%") "," NUM("shadow_radius", 0, 500, "px") ","
		NUM("highlight_amount", 0, 100, "%") "," NUM("highlight_tone", 0, 100, "%") "," NUM("highlight_radius", 0, 500, "px") "," NUM("color", -100, 100, "") "," NUM("midtone", -100, 100, "")), can_edit_px, op_tone_sh },
	{ "image.adjustments.hdrToning", "HDR Toning", OBJ(NUM("radius", 1, 500, "px") "," NUM("strength", 0.1, 4, "") "," NUM("gamma", 0.1, 2, "") "," NUM("exposure", -5, 5, "EV") "," NUM("detail", -100, 300, "%") ","
		NUM("shadow", -100, 100, "%") "," NUM("highlight", -100, 100, "%") "," NUM("vibrance", -100, 100, "") "," NUM("saturation", -100, 100, "")), has_doc, op_tone_hdr },
	{ "image.adjustments.matchColor", "Match Color", OBJ(NUM("luminance", 1, 200, "%") "," NUM("intensity", 1, 200, "%") "," NUM("fade", 0, 100, "%") "," BOOL("neutralize") ","
		INT("source_layer", -1, 100000, "layer index to match, -1 for none")), can_edit_px, op_tone_match },
	{ "image.adjustments.replaceColor", "Replace Color", OBJ(COLOR("color") "," NUM("fuzziness", 0, 200, "") "," NUM("hue", -180, 180, "degrees") "," NUM("saturation", -100, 100, "") "," NUM("lightness", -100, 100, "")), can_edit_px, op_tone_replace },
	{ "layer.new.group", "New layer group", OBJ(STR("name", "group name") "," BLEND "," NUM("opacity", 0, 100, "%") "," BOOL("from_active")), has_doc, op_new_group },
	{ "layer.newFillLayer.solidColor", "New solid colour fill layer", OBJ(COLOR("color")), has_doc, op_fill_solid },
	{ "layer.newFillLayer.gradient", "New gradient fill layer", OBJ(ENUM("preset", "\"fg_to_bg\",\"fg_to_transparent\",\"black_to_white\",\"spectrum\",\"sunset\",\"ocean\"") "," NUM("angle", -180, 180, "degrees") ","
		NUM("scale", 10, 150, "%") "," BOOL("reverse")), has_doc, op_fill_gradient },
	{ "layer.newFillLayer.pattern", "New pattern fill layer", OBJ(ENUM("pattern", "\"checker\",\"diagonal_stripes\",\"dots\",\"crosshatch\",\"brick\",\"hex_grid\"") "," NUM("scale", 5, 1000, "%") "," NUM("angle", -180, 180, "degrees")), has_doc, op_new_fill_pattern },
	{ "layer.layerStyle.globalLight", "Set the document's global light", OBJ(NUM("angle", -180, 180, "degrees") "," NUM("altitude", 0, 90, "degrees")), has_doc, op_global_light },
	{ "layer.layerStyle.scaleEffects", "Scale the active layer's effects", OBJR("\"scale\"", NUM("scale", 1, 1000, "%")), has_doc, op_scale_fx },
	{ "layer.layerStyle.dropShadow", "Add or update Drop Shadow", S_FX, has_doc, op_fx_drop },
	{ "layer.layerStyle.innerShadow", "Add or update Inner Shadow", S_FX, has_doc, op_fx_insh },
	{ "layer.layerStyle.outerGlow", "Add or update Outer Glow", S_FX, has_doc, op_fx_oglow },
	{ "layer.layerStyle.innerGlow", "Add or update Inner Glow", S_FX, has_doc, op_fx_iglow },
	{ "layer.layerStyle.colorOverlay", "Add or update Color Overlay", S_FX, has_doc, op_fx_color },
	{ "layer.layerStyle.gradientOverlay", "Add or update Gradient Overlay", S_FX, has_doc, op_fx_grad },
	{ "layer.layerStyle.patternOverlay", "Add or update Pattern Overlay", S_FX, has_doc, op_fx_pat },
	{ "layer.layerStyle.stroke", "Add or update Stroke", S_FX, has_doc, op_fx_stroke },
	{ "layer.layerStyle.satin", "Add or update Satin", S_FX, has_doc, op_fx_satin },
	{ "layer.layerStyle.bevelEmboss", "Add or update Bevel and Emboss", S_FX, has_doc, op_fx_bevel },
	{ "layer.lockLayers", "Set the active layer's locks", OBJ(BOOL("transparent") "," BOOL("pixels") "," BOOL("position") "," BOOL("all")), has_doc, op_lock_layers },
	{ "layer.matting.defringe", "Defringe the layer's edges", OBJ(NUM("width", 1, 200, "px")), can_edit_px, op_defringe },
	{ "layer.matting.removeBlackMatte", "Remove a black matte", E0, can_edit_px, op_rm_black },
	{ "layer.matting.removeWhiteMatte", "Remove a white matte", E0, can_edit_px, op_rm_white },
	{ "layer.renameLayer", "Rename the active layer", OBJR("\"name\"", STR("name", "new name")), has_doc, op_rename_layer },
	{ "type.warpText", "Warp the active text layer", OBJ(ENUM("style", "\"none\",\"arc\",\"arc_lower\",\"arc_upper\",\"arch\",\"bulge\",\"shell_lower\",\"shell_upper\",\"flag\",\"wave\",\"fish\",\"rise\",\"fisheye\",\"inflate\",\"squeeze\",\"twist\"") ","
		NUM("bend", -100, 100, "%") "," NUM("horizontal_distortion", -100, 100, "%") "," NUM("vertical_distortion", -100, 100, "%")), active_is_text, op_warp_text },
	{ "type.pasteLoremIpsum", "Insert Lorem Ipsum into the active text layer", E0, active_is_text, op_lorem },
	{ "edit.findAndReplaceText", "Find and replace text in every text layer", OBJR("\"find\"", STR("find", "text to find") "," STR("replace", "replacement")), has_doc, op_find_text },
	{ "file.placeEmbedded", "Place an image as an embedded Smart Object", OBJR("\"path\"", STR("path", "image file")), has_doc, op_place_emb },
	{ "file.placeLinked", "Place an image as a linked Smart Object", OBJR("\"path\"", STR("path", "image file")), has_doc, op_place_lnk },
	{ "layer.exportAs", "Export the active layer to a file", OBJR("\"path\"", STR("path", "output file")), has_doc, op_export_layer },
	{ "layer.combineShapes.unite", "Unite shape components", E0, active_is_shape, op_combine_0 },
	{ "layer.combineShapes.subtractFrontShape", "Subtract front shape", E0, active_is_shape, op_combine_1 },
	{ "layer.combineShapes.intersectShapeAreas", "Intersect shape areas", E0, active_is_shape, op_combine_2 },
	{ "layer.combineShapes.excludeOverlappingShapes", "Exclude overlapping shapes", E0, active_is_shape, op_combine_3 },
	{ "layer.combineShapes.mergeShapeComponents", "Merge shape components", E0, active_is_shape, op_combine_4 },
	{ "layer.combineShapes.vectorLayer", "Merge the selected shape layers into one Vector layer; every shape stays editable", E0, active_is_shape, op_vector_layer },
	{ "layer.smartObjects.stackMode.none", "Smart Object stack mode: None", E0, active_is_smart, op_sm_0 },
	{ "layer.smartObjects.stackMode.mean", "Smart Object stack mode: Mean", E0, active_is_smart, op_sm_1 },
	{ "layer.smartObjects.stackMode.median", "Smart Object stack mode: Median", E0, active_is_smart, op_sm_2 },
	{ "layer.smartObjects.stackMode.minimum", "Smart Object stack mode: Minimum", E0, active_is_smart, op_sm_3 },
	{ "layer.smartObjects.stackMode.maximum", "Smart Object stack mode: Maximum", E0, active_is_smart, op_sm_4 },
	{ "layer.smartObjects.stackMode.range", "Smart Object stack mode: Range", E0, active_is_smart, op_sm_5 },
	{ "layer.smartObjects.stackMode.summation", "Smart Object stack mode: Summation", E0, active_is_smart, op_sm_6 },
	{ "layer.smartObjects.stackMode.variance", "Smart Object stack mode: Variance", E0, active_is_smart, op_sm_7 },
	{ "layer.smartObjects.stackMode.standardDeviation", "Smart Object stack mode: Standard Deviation", E0, active_is_smart, op_sm_8 },
	{ "layer.smartObjects.stackMode.entropy", "Smart Object stack mode: Entropy", E0, active_is_smart, op_sm_9 },
	{ "layer.smartObjects.stackMode.skewness", "Smart Object stack mode: Skewness", E0, active_is_smart, op_sm_10 },
	{ "layer.smartObjects.stackMode.kurtosis", "Smart Object stack mode: Kurtosis", E0, active_is_smart, op_sm_11 },
};
#define N_OPS_1 ((int)(sizeof LLM_OPS_1 / sizeof LLM_OPS_1[0]))

/* The table above with @BLEND@ / @COLOR@ expanded, built once. */
static LlmOpSpec g_ops1[N_OPS_1];
static char g_ops1_pool[96 * 1024];
static bool g_ops1_built;

static void append_blend_enum(JsonBuf *b) {
	jbuf_cstr(b, "{\"type\":\"string\",\"enum\":[");
	for (int i = 0; i < BLEND_COUNT; i++) {
		if (i) jbuf_cstr(b, ",");
		jbuf_str(b, llm_blend_key((BlendMode)i));
	}
	jbuf_cstr(b, "],\"description\":\"blend mode\"}");
}

const char *llm_color_schema(void) {
	return "{\"type\":[\"string\",\"array\"],\"maxLength\":9,\"minItems\":3,\"maxItems\":4,"
		"\"items\":{\"type\":\"number\",\"minimum\":0,\"maximum\":255},"
		"\"description\":\"'#rrggbb', '#rrggbbaa' or [r, g, b(, a)] in 0..255\"}";
}

/* text with @BLEND@ and @COLOR@ expanded, kept in pool (NULL when the pool is full) */
const char *llm_schema_expand(const char *text, char *pool, size_t pool_cap, size_t *used) {
	JsonBuf b; jbuf_init(&b);
	for (const char *p = text; *p;) {
		if (!strncmp(p, "@BLEND@", 7)) { append_blend_enum(&b); p += 7; }
		else if (!strncmp(p, "@COLOR@", 7)) { jbuf_cstr(&b, llm_color_schema()); p += 7; }
		else { jbuf_raw(&b, p, 1); p++; }
	}
	const char *out = NULL;
	if (*used + b.len + 1 <= pool_cap) {
		char *dst = pool + *used;
		memcpy(dst, b.data, b.len);
		dst[b.len] = 0;
		*used += b.len + 1;
		out = dst;
	}
	jbuf_free(&b);
	return out;
}

static void build_ops1(void) {
	if (g_ops1_built) return;
	g_ops1_built = true;
	size_t used = 0;
	for (int i = 0; i < N_OPS_1; i++) {
		g_ops1[i] = LLM_OPS_1[i];
		const char *x = llm_schema_expand(LLM_OPS_1[i].schema_json, g_ops1_pool, sizeof g_ops1_pool, &used);
		if (x) g_ops1[i].schema_json = x;
	}
}

/* ---- alias resolution & registry lookup ---- */

const char *llm_alias(const char *id) {
	if (!id) return "";
	static const struct { const char *from, *to; } A[] = {
		{ "filter.blur.gaussianBlur", "filter.gaussianBlur" },
		{ "filter.blur.boxBlur", "filter.boxBlur" },
		{ "filter.sharpen.unsharpMask", "filter.unsharpMask" },
		{ "filter.noise.addNoise", "filter.addNoise" },
		{ "layer.new.layer", "layer.new" },
		{ "layer.new.layerViaCopy", "layer.duplicate" },
		{ "layer.new.layerFromBackground", "layer.fromBackground" },
		{ "layer.layerStyle.clear", "layer.style.clear" },
		{ "layer.mergeLayers", "layer.mergeDown" },
		{ "layer.createClippingMask", "layer.clippingMask" },
		{ "layer.releaseClippingMask", "layer.clippingMask" },
		{ "file.export.exportAs", "file.export" },
		{ "file.export.quickExportAsPng", "file.export" },
	};
	for (size_t i = 0; i < sizeof A / sizeof A[0]; i++)
		if (strcmp(A[i].from, id) == 0) return A[i].to;
	if (!strncmp(id, "layer.newAdjustmentLayer.", 25)) {
		static char buf[96];
		snprintf(buf, sizeof buf, "layer.adjustment.%s", id + 25);
		return buf;
	}
	return id;
}

int llm_op_count(void) {
	int n2 = 0;
	llm_ops2_table(&n2);
	return N_OPS_1 + n2;
}

const LlmOpSpec *llm_op_at(int index) {
	int n1 = N_OPS_1;
	build_ops1();
	if (index < 0) return NULL;
	if (index < n1) return &g_ops1[index];
	int n2 = 0;
	const LlmOpSpec *t2 = llm_ops2_table(&n2);
	if (index - n1 < n2) return &t2[index - n1];
	return NULL;
}

const LlmOpSpec *llm_op_find(const char *id) {
	if (!id) return NULL;
	const char *real = llm_alias(id);
	int n = llm_op_count();
	for (int i = 0; i < n; i++) {
		const LlmOpSpec *op = llm_op_at(i);
		if (strcmp(op->id, real) == 0) return op;
	}
	return NULL;
}

bool llm_op_run(Session *s, const char *id, const JsonVal *settings, char *err, size_t err_cap) {
	const LlmOpSpec *op = llm_op_find(id);
	if (!op) { snprintf(err, err_cap, "unknown parameterized operation"); return false; }
	if (!llm_schema_check(op->schema_json, settings, err, err_cap)) return false;
	if (op->enabled && !op->enabled(s)) { snprintf(err, err_cap, "operation is disabled in the current state"); return false; }
	if (op->apply_data) return op->apply_data(s, op->data, settings, err, err_cap);
	return op->apply(s, settings, err, err_cap);
}

bool llm_menu_reachable(const char *catalog_id) {
	if (!catalog_id || !catalog_id[0] || strcmp(catalog_id, "---") == 0) return false;
	const char *real = llm_alias(catalog_id);
	if (llm_op_find(real) != NULL) return true;
	if (cmd_find(real) != NULL) return true;
	/* Dedicated MCP tools covering file/history operations */
	static const char *const TOOL_COVERED[] = {
		"file.new", "file.open", "file.save", "file.saveAs", "file.export",
		"edit.undo", "edit.redo", "select.subject"
	};
	for (size_t i = 0; i < sizeof TOOL_COVERED / sizeof TOOL_COVERED[0]; i++)
		if (strcmp(TOOL_COVERED[i], real) == 0) return true;
	return false;
}
