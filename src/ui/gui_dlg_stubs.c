/* Dialog shells for Gemini: every control PhotoCraft shows, all dead, and an empty OK handler with
 * the engine command it must call written above it. They open from their menu entry once it is live,
 * and in read-only preview (CPHOTO_GUI_PREVIEW=1) before that. */
#define PC_MEM_TAG MEM_UI
#include "gui_dialog.h"
#include "gui_dlg_stubs.h"
#include "llm.h"
#include <stdio.h>
#include <string.h>

/* ---- the empty handlers: Gemini writes these bodies ---- */

void gui_dlg_fill_ok(App *a, const FillParams *p) {
	if (!a || !p) return;
	LlmFillSettings ls = { p->kind, { p->color[0], p->color[1], p->color[2], p->color[3] },
		fclamp(p->opacity / 100.0f, 0.0f, 1.0f), (BlendMode)p->mode, p->preserve,
		fmax2(p->scale / 100.0f, 0.05f), p->angle };
	char err[128] = "";
	if (!llm_apply_fill(&a->s, &ls, err, sizeof err) && !a->s.status[0]) snprintf(a->s.status, sizeof a->s.status, "%s", err);
}

void gui_dlg_stroke_ok(App *a, const StrokeParams *p) {
	if (!a || !p) return;
	LlmStrokeSettings ls = { fmax2(p->width, 1.0f), p->position,
		{ p->color[0], p->color[1], p->color[2], p->color[3] },
		fclamp(p->opacity / 100.0f, 0.0f, 1.0f), (BlendMode)p->mode, false };
	char err[128] = "";
	if (!llm_apply_stroke(&a->s, &ls, err, sizeof err) && !a->s.status[0]) snprintf(a->s.status, sizeof a->s.status, "%s", err);
}

void gui_dlg_feather_ok(App *a, const FeatherParams *p) {
	if (!a || !p) return;
	const char *v = a->dlg_variant ? a->dlg_variant : "Feather";
	if (strcmp(v, "Expand") == 0) engine_select_expand(&a->s, p->radius);
	else if (strcmp(v, "Contract") == 0) engine_select_contract(&a->s, p->radius, p->canvas_bounds);
	else if (strcmp(v, "Border") == 0) engine_select_border(&a->s, p->radius);
	else if (strcmp(v, "Smooth") == 0) engine_select_smooth(&a->s, p->radius);
	else engine_select_feather(&a->s, p->radius, p->canvas_bounds);
}

/* The Select list's rows: the ColorRangeKind order, then Skin Tones (Out of Gamut is not offered). */
static ColorRangeKind cr_kind(int row) { return row == 10 ? CR_SKIN_TONES : (ColorRangeKind)row; }

void gui_dlg_color_range_ok(App *a, const ColorRangeParams *p) {
	if (!a || !p) return;
	ColorRangeOptions o = { 0 };
	o.kind = cr_kind(p->select_kind);
	o.sampled_rgb[0] = p->color[0];
	o.sampled_rgb[1] = p->color[1];
	o.sampled_rgb[2] = p->color[2];
	o.fuzziness = p->fuzziness;
	o.localized = p->localized;
	o.range = p->range > 0.0f ? p->range : 50.0f;
	o.invert = p->invert;
	o.nsamples = imin(p->nsamples, CR_MAX_SAMPLES);
	for (int i = 0; i < o.nsamples; i++) o.samples[i] = p->samples[i];
	o.has_box = p->has_box;
	memcpy(o.box_lo, p->box_lo, sizeof o.box_lo);
	memcpy(o.box_hi, p->box_hi, sizeof o.box_hi);
	op_color_range_prepare(&o);
	engine_select_color_range(&a->s, &o);
}

void gui_dlg_export_ok(App *a, const ExportParams *p) {
	(void)a; (void)p; /* file.export.exportAs: the engine exports through io.c's file.export */
}

void gui_dlg_prefs_ok(App *a, const PrefsParams *p) {
	(void)a; (void)p; /* edit.preferences.*: no preferences file yet */
}

void gui_dlg_new_group_ok(App *a, const GroupParams *p) {
	if (!a || !p) return;
	if (a->s.doc && layer_selected_count(a->s.doc) > 1) {
		int gi = layer_group_selected(&a->s);
		if (gi >= 0 && gi < a->s.doc->nlayers) {
			Layer *gl = doc_layer_mut(a->s.doc, gi);
			if (p->name[0]) snprintf(gl->name, sizeof gl->name, "%s", p->name);
			gl->blend = (BlendMode)p->mode;
			gl->opacity = fclamp(p->opacity * 0.01f, 0.0f, 1.0f);
			session_invalidate(&a->s, doc_bounds(a->s.doc));
		}
		return;
	}
	layer_new_group(&a->s, p->name, (BlendMode)p->mode, p->opacity * 0.01f, false);
}

static SolidParams g_solid = { { 0, 0, 0, 1 } };
static PatternParams g_pat = { 100, 0, 100, BLEND_NORMAL, "" };
static int g_pat_kind = 0;

void gui_dlg_solid_ok(App *a, const SolidParams *p) {
	if (!a || !p) return;
	layer_new_fill(&a->s, FILL_SOLID, p->color, NULL, 0, 1.0f, 0.0f);
}

void gui_dlg_pattern_ok(App *a, const PatternParams *p) {
	if (!a || !p) return;
	layer_new_fill(&a->s, FILL_PATTERN, NULL, NULL, g_pat_kind, fmaxf(p->scale * 0.01f, 0.05f), p->angle);
}

/* ---- the shells ---- */

static int g_stub_prev_dlg = DLG_NONE;
static const char *g_stub_prev_var = NULL;
static FillParams g_fill = { 0, 100.0f, 0.0f, 100.0f, BLEND_NORMAL, false, { 0, 0, 0, 1 } };
static StrokeParams g_stroke = { 3.0f, 100.0f, 0, BLEND_NORMAL, { 0, 0, 0, 1 } };
static FeatherParams g_feather = { 1.0f, false };
static ColorRangeParams g_cr = { 0, 0, 40.0f, 50.0f, false, false, { 1, 1, 1, 1 }, { { { 0 } } }, 0, false, { 0 }, { 0 } };
static int g_cr_tool; /* the dialog's eyedroppers: 0 sample, 1 add (Shift), 2 subtract (Alt) */
static GroupParams g_grp = { "Group 1", BLEND_PASS_THROUGH, 0, 100.0f };

static void blend_and_opacity(App *a, Rect c, int *y, BlendMode *mode, float *opacity) {
	Ui *u = &a->ui;
	Rect m = gui_dialog_field(a, c, y, "Mode:", S(u, 150));
	gui_blend_dropdown(a, uid("stub.mode", 0), m, mode);
	Rect o = gui_dialog_field(a, c, y, "Opacity:", S(u, 60));
	ui_number(u, uid("stub.op", 0), o, opacity, 0, 100, 0.5f, "%", 0);
}

/* The row of buttons every shell ends with; OK runs the handler. */
#define STUB_END(id, call) do { \
	int res_ = gui_dialog_buttons(a, c, uid(id, 0)); \
	if (res_ > 0) { call; a->dialog = DLG_NONE; } \
	else if (res_ < 0) a->dialog = DLG_NONE; \
} while (0)

static void fill_dialog(App *a) {
	Ui *u = &a->ui;
	int w = S(u, 420), h = S(u, g_fill.kind == 3 ? 340 : 280), y = 0;
	Rect c = gui_dialog_begin(a, "Fill", w, h, &y);
	static const char *contents[] = { "Foreground Color", "Background Color", "Color...", "Pattern", "Black", "50% Gray", "White" };
	Rect f = gui_dialog_field(a, c, &y, "Contents:", S(u, 170));
	ui_dropdown(u, uid("fill.contents", 0), f, contents, 7, &g_fill.kind, NULL);
	if (g_fill.kind == 3) {
		Rect sf = gui_dialog_field(a, c, &y, "Scale:", S(u, 70));
		ui_number(u, uid("fill.scale", 0), sf, &g_fill.scale, 10, 500, 1, "%", 0);
		Rect af = gui_dialog_field(a, c, &y, "Angle:", S(u, 70));
		ui_number(u, uid("fill.angle", 0), af, &g_fill.angle, -180, 180, 1, "deg", 0);
	}
	Rect pr = gui_dialog_row(a, c, &y, S(u, 26));
	ui_checkbox(u, uid("fill.preserve", 0), pr, "Preserve Transparency", &g_fill.preserve);
	BlendMode mode = (BlendMode)g_fill.mode;
	blend_and_opacity(a, c, &y, &mode, &g_fill.opacity);
	g_fill.mode = (int)mode;
	STUB_END("fill.btn", gui_dlg_fill_ok(a, &g_fill));
}

static void stroke_dialog(App *a) {
	Ui *u = &a->ui;
	int w = S(u, 420), h = S(u, 290), y = 0;
	Rect c = gui_dialog_begin(a, "Stroke", w, h, &y);
	Rect f = gui_dialog_field(a, c, &y, "Width:", S(u, 70));
	ui_number(u, uid("stroke.w", 0), f, &g_stroke.width, 1, 1000, 0.5f, "px", 0);
	Rect col = gui_dialog_row(a, c, &y, S(u, 26));
	Rect sw = rect_xywh(col.x0, col.y0, S(u, 40), S(u, 24));
	fill_rect(&u->fb, sw, color_f(g_stroke.color));
	stroke_rrect(&u->fb, sw, u->t.radius_sm, 1, u->t.field_border);
	draw_text(&u->fb, rect_make(sw.x1 + S(u, 8), sw.y0, col.x1, sw.y1), "Color", FONT_BODY, u->t.text, ALIGN_LEFT);
	static const char *pos[] = { "Inside", "Center", "Outside" };
	Rect pf = gui_dialog_field(a, c, &y, "Position:", S(u, 110));
	ui_dropdown(u, uid("stroke.pos", 0), pf, pos, 3, &g_stroke.position, NULL);
	BlendMode mode = (BlendMode)g_stroke.mode;
	blend_and_opacity(a, c, &y, &mode, &g_stroke.opacity);
	g_stroke.mode = (int)mode;
	STUB_END("stroke.btn", gui_dlg_stroke_ok(a, &g_stroke));
}

static void feather_dialog(App *a) {
	Ui *u = &a->ui;
	int w = S(u, 380), h = S(u, 200), y = 0;
	Rect c = gui_dialog_begin(a, a->dlg_variant ? a->dlg_variant : "Feather", w, h, &y);
	Rect f = gui_dialog_field(a, c, &y, "Radius:", S(u, 70));
	ui_number(u, uid("feather.r", 0), f, &g_feather.radius, 0, 250, 0.5f, "px", 1);
	Rect pr = gui_dialog_row(a, c, &y, S(u, 26));
	ui_checkbox(u, uid("feather.cb", 0), pr, "Apply effect at canvas bounds", &g_feather.canvas_bounds);
	STUB_END("feather.btn", gui_dlg_feather_ok(a, &g_feather));
}

static uint8_t *g_cr_thumb;
static uint8_t *g_cr_mask;
static int g_cr_tw, g_cr_th, g_cr_dw, g_cr_dh;
static uint64_t g_cr_doc_id, g_cr_layer_id;
static int g_cr_serial = -1;
static ColorRangeParams g_cr_last_params;
static bool g_cr_mask_valid;

static bool cr_cache_clean(const CompCache *c, const Document *d) {
	if (!c || c->levels <= 0 || c->w != d->w || c->h != d->h || !c->lvl[c->dense_from] ||
		c->edit_active || cache_refine_pending(c))
		return false;
	if (c->dirty) {
		int nt = c->tw * c->th;
		for (int i = 0; i < nt; i++) if (c->dirty[i]) return false;
	}
	return true;
}

static void cr_ensure_thumb(App *a, int max_w, int max_h) {
	Document *d = a->s.doc;
	if (!d) return;
	double sc = fmin((double)max_w / imax(1, d->w), (double)max_h / imax(1, d->h));
	int tw = imax(1, (int)(d->w * sc)), th = imax(1, (int)(d->h * sc));
	const Layer *al = doc_active(d);
	uint64_t al_id = al ? al->id : 0;
	if (g_cr_thumb && g_cr_mask && g_cr_doc_id == d->id && g_cr_layer_id == al_id &&
		g_cr_serial == a->s.edit_serial && g_cr_tw == tw && g_cr_th == th)
		return;
	g_cr_thumb = xrealloc(g_cr_thumb, (size_t)tw * th * 4);
	g_cr_mask = xrealloc(g_cr_mask, (size_t)tw * th);
	g_cr_tw = tw; g_cr_th = th; g_cr_dw = d->w; g_cr_dh = d->h;
	g_cr_doc_id = d->id; g_cr_layer_id = al_id; g_cr_serial = a->s.edit_serial;
	g_cr_mask_valid = false;
	bool use_layer = al && al->kind == LAYER_RASTER;
	const CompCache *cc = &a->s.cache;
	if (!use_layer && cr_cache_clean(cc, d)) {
		int k = cc->dense_from;
		if (rect_is_empty(cc->mip_dirty)) {
			for (int i = cc->dense_from + 1; i < cc->levels; i++) {
				if (cc->lvl[i] && cc->lw[i] >= tw && cc->lh[i] >= th) k = i;
				else break;
			}
		}
		const uint8_t *src = cc->lvl[k];
		int sw = cc->lw[k], sh = cc->lh[k];
		for (int y = 0; y < th; y++) {
			int sy = iclamp((y * sh) / th, 0, sh - 1);
			for (int x = 0; x < tw; x++) {
				int sx = iclamp((x * sw) / tw, 0, sw - 1);
				const uint8_t *p = src + ((size_t)sy * sw + sx) * 4;
				uint8_t *o = g_cr_thumb + ((size_t)y * tw + x) * 4;
				uint8_t alv = p[3];
				if (alv > 0) {
					o[0] = (uint8_t)imin(255, ((int)p[0] * 255 + alv / 2) / alv);
					o[1] = (uint8_t)imin(255, ((int)p[1] * 255 + alv / 2) / alv);
					o[2] = (uint8_t)imin(255, ((int)p[2] * 255 + alv / 2) / alv);
				} else {
					o[0] = o[1] = o[2] = 0;
				}
				o[3] = alv;
			}
		}
	} else {
		for (int y = 0; y < th; y++) {
			int dy = iclamp((y * d->h) / th, 0, d->h - 1);
			for (int x = 0; x < tw; x++) {
				int dx = iclamp((x * d->w) / tw, 0, d->w - 1);
				float rgba_f[4];
				if (use_layer)
					surface_read_rgba_region(&al->pixels, rect_make(dx - al->ox, dy - al->oy, dx - al->ox + 1, dy - al->oy + 1), rgba_f);
				else
					compose_region(d, rect_make(dx, dy, dx + 1, dy + 1), rgba_f);
				uint8_t *o = g_cr_thumb + ((size_t)y * tw + x) * 4;
				for (int k = 0; k < 4; k++) o[k] = (uint8_t)(fclamp(rgba_f[k], 0, 1) * 255 + 0.5f);
			}
		}
	}
	if (g_cr.nsamples == 0) {
		g_cr.samples[0].rgb[0] = a->s.fg[0]; g_cr.samples[0].rgb[1] = a->s.fg[1]; g_cr.samples[0].rgb[2] = a->s.fg[2];
		g_cr.samples[0].x = d->w * 0.5f; g_cr.samples[0].y = d->h * 0.5f;
		g_cr.nsamples = 1;
		g_cr.has_box = false;
		memcpy(g_cr.color, a->s.fg, 3 * sizeof(float));
	}
}

static void cr_update_mask(void) {
	if (!g_cr_thumb || !g_cr_mask || g_cr_tw <= 0 || g_cr_th <= 0) return;
	if (g_cr_mask_valid && memcmp(&g_cr, &g_cr_last_params, sizeof g_cr) == 0) return;
	ColorRangeOptions opt = { cr_kind(g_cr.select_kind), { g_cr.color[0], g_cr.color[1], g_cr.color[2] },
		g_cr.fuzziness, g_cr.localized, g_cr.range, g_cr.invert, { { { 0 } } }, g_cr.nsamples };
	for (int i = 0; i < imin(g_cr.nsamples, CR_MAX_SAMPLES); i++) opt.samples[i] = g_cr.samples[i];
	opt.has_box = g_cr.has_box;
	memcpy(opt.box_lo, g_cr.box_lo, sizeof opt.box_lo);
	memcpy(opt.box_hi, g_cr.box_hi, sizeof opt.box_hi);
	op_color_range_prepare(&opt);
	for (int py = 0; py < g_cr_th; py++) {
		float dy = (py + 0.5f) * g_cr_dh / g_cr_th;
		for (int px = 0; px < g_cr_tw; px++) {
			const uint8_t *sp = g_cr_thumb + ((size_t)py * g_cr_tw + px) * 4;
			float dx = (px + 0.5f) * g_cr_dw / g_cr_tw;
			g_cr_mask[(size_t)py * g_cr_tw + px] =
				(uint8_t)(fclamp(op_color_range_pixel(sp, dx, dy, g_cr_dw, g_cr_dh, &opt), 0.0f, 1.0f) * 255.0f + 0.5f);
		}
	}
	g_cr_last_params = g_cr;
	g_cr_mask_valid = true;
}

static void cr_push_sample(const float rgb[3], float dx, float dy, int mods) {
	if (g_cr_tool == 1) mods |= KMOD_SHIFT;
	if (g_cr_tool == 2) mods |= KMOD_ALT;
	float lab[3];
	op_color_range_lab(rgb, lab);
	if (mods & KMOD_ALT) {
		if (!g_cr.localized) {
			if (!g_cr.has_box) { /* materialise the box the samples span */
				ColorRangeOptions t = { 0 };
				t.nsamples = g_cr.nsamples;
				for (int i = 0; i < imin(t.nsamples, CR_MAX_SAMPLES); i++) t.samples[i] = g_cr.samples[i];
				memcpy(t.sampled_rgb, g_cr.color, sizeof t.sampled_rgb);
				op_color_range_prepare(&t);
				memcpy(g_cr.box_lo, t.box_lo, sizeof g_cr.box_lo);
				memcpy(g_cr.box_hi, t.box_hi, sizeof g_cr.box_hi);
				g_cr.has_box = true;
			}
			op_color_range_subtract(g_cr.box_lo, g_cr.box_hi, lab, g_cr.fuzziness);
			g_cr.select_kind = CR_SAMPLED;
			g_cr_mask_valid = false;
			return;
		}
		if (g_cr.nsamples <= 1) return; /* Localized: the minus eyedropper drops the nearest sample */
		int best = 0; float best_d = 1e30f;
		for (int i = 0; i < g_cr.nsamples; i++) {
			float dd = hypotf(dx - g_cr.samples[i].x, dy - g_cr.samples[i].y);
			if (dd < best_d) { best_d = dd; best = i; }
		}
		for (int i = best; i + 1 < g_cr.nsamples; i++) g_cr.samples[i] = g_cr.samples[i + 1];
		g_cr.nsamples--;
		g_cr_mask_valid = false;
		return;
	}
	ColorRangeSample s = { { rgb[0], rgb[1], rgb[2] }, dx, dy };
	if (mods & KMOD_SHIFT) {
		if (g_cr.nsamples < CR_MAX_SAMPLES) g_cr.samples[g_cr.nsamples++] = s;
		else g_cr.samples[CR_MAX_SAMPLES - 1] = s;
		if (g_cr.has_box)
			for (int c = 0; c < 3; c++) { g_cr.box_lo[c] = fminf(g_cr.box_lo[c], lab[c]); g_cr.box_hi[c] = fmaxf(g_cr.box_hi[c], lab[c]); }
	} else {
		g_cr.samples[0] = s;
		g_cr.nsamples = 1;
		g_cr.has_box = false;
	}
	memcpy(g_cr.color, s.rgb, 3 * sizeof(float));
	g_cr.select_kind = CR_SAMPLED;
	g_cr_mask_valid = false;
}

static void cr_sample_at(int tx, int ty, int mods) {
	if (!g_cr_thumb || tx < 0 || ty < 0 || tx >= g_cr_tw || ty >= g_cr_th) return;
	const uint8_t *p = g_cr_thumb + ((size_t)ty * g_cr_tw + tx) * 4;
	float rgb[3] = { p[0] / 255.0f, p[1] / 255.0f, p[2] / 255.0f };
	float dx = (tx + 0.5f) * g_cr_dw / g_cr_tw, dy = (ty + 0.5f) * g_cr_dh / g_cr_th;
	cr_push_sample(rgb, dx, dy, mods);
}

static void cr_sample_doc(App *a, float dx, float dy, int mods) {
	Document *d = a->s.doc;
	if (!d) return;
	int ix = iclamp((int)floorf(dx), 0, d->w - 1);
	int iy = iclamp((int)floorf(dy), 0, d->h - 1);
	const Layer *al = doc_active(d);
	float rgba_f[4] = { 0 };
	if (al && al->kind == LAYER_RASTER)
		surface_read_rgba_region(&al->pixels, rect_make(ix - al->ox, iy - al->oy, ix - al->ox + 1, iy - al->oy + 1), rgba_f);
	else
		compose_region(d, rect_make(ix, iy, ix + 1, iy + 1), rgba_f);
	cr_push_sample(rgba_f, (float)ix + 0.5f, (float)iy + 0.5f, mods);
}

static int cr_mask_at_scr(const App *a, int sx, int sy) {
	const Document *d = a->s.doc;
	double dx = 0.0, dy = 0.0;
	app_scr_to_doc(a, sx + 0.5, sy + 0.5, &dx, &dy);
	int ix = (int)floor(dx), iy = (int)floor(dy);
	if (ix < 0 || iy < 0 || ix >= d->w || iy >= d->h) return -1;
	int tx = iclamp((ix * g_cr_tw) / d->w, 0, g_cr_tw - 1);
	int ty = iclamp((iy * g_cr_th) / d->h, 0, g_cr_th - 1);
	return g_cr_mask[(size_t)ty * g_cr_tw + tx] >= 128 ? 1 : 0;
}

static void cr_draw_canvas_ants(App *a) {
	const Document *d = a->s.doc;
	Fb *fb = &a->ui.fb;
	if (!d || d->w <= 0 || d->h <= 0 || !g_cr_mask || g_cr_tw <= 0 || g_cr_th <= 0) return;
	Rect cr = rect_isect(a->canvas_r, rect_make(0, 0, fb->w, fb->h));
	if (rect_is_empty(cr)) return;
	Rect sr = cr;
	if (a->view_angle == 0.0) {
		Rect ds = rect_make((int)floor(app_to_scr_x(a, 0.0)) - 1, (int)floor(app_to_scr_y(a, 0.0)) - 1,
			(int)ceil(app_to_scr_x(a, (double)d->w)) + 1, (int)ceil(app_to_scr_y(a, (double)d->h)) + 1);
		sr = rect_isect(cr, ds);
		if (rect_is_empty(sr)) return;
	}
	int w = rect_w(sr), h = rect_h(sr);
	int *row_prv = xmalloc((size_t)w * sizeof(int));
	int *row_cur = xmalloc((size_t)w * sizeof(int));
	int *row_nxt = xmalloc((size_t)w * sizeof(int));
	for (int x = 0; x < w; x++) {
		row_prv[x] = (sr.y0 > cr.y0) ? cr_mask_at_scr(a, sr.x0 + x, sr.y0 - 1) : -1;
		row_cur[x] = cr_mask_at_scr(a, sr.x0 + x, sr.y0);
	}
	for (int y = 0; y < h; y++) {
		int sy = sr.y0 + y;
		int left_in = sr.x0 > cr.x0 ? cr_mask_at_scr(a, sr.x0 - 1, sy) : -1;
		int right_end = sr.x1 < cr.x1 ? cr_mask_at_scr(a, sr.x1, sy) : -1;
		for (int x = 0; x < w; x++)
			row_nxt[x] = (sy + 1 < cr.y1) ? cr_mask_at_scr(a, sr.x0 + x, sy + 1) : -1;
		uint32_t *dst = fb->px + (size_t)sy * fb->w;
		for (int x = 0; x < w; x++) {
			int in = row_cur[x];
			if (in < 0) continue;
			int sx = sr.x0 + x;
			int r = (x + 1 < w) ? row_cur[x + 1] : right_end;
			int dn = row_nxt[x];
			int l = (x > 0) ? row_cur[x - 1] : left_in;
			int up = row_prv[x];
			bool edge = (r < 0 ? in : (r != in)) || (dn < 0 ? in : (dn != in)) || (in && (l < 0 || up < 0));
			if (edge) dst[sx] = (((sx + sy + a->ants_phase) >> 2) & 1) ? 0xFF000000u : 0xFFFFFFFFu;
		}
		int *tmp = row_prv; row_prv = row_cur; row_cur = row_nxt; row_nxt = tmp;
	}
	xfree(row_prv);
	xfree(row_cur);
	xfree(row_nxt);
}

static void color_range_dialog(App *a) {
	Ui *u = &a->ui;
	int w = S(u, 480), h = S(u, 380), y = 0;
	int max_pw = w - S(u, 38), max_ph = S(u, 180);
	cr_ensure_thumb(a, imax(16, max_pw), imax(16, max_ph));
	cr_update_mask();
	cr_draw_canvas_ants(a);
	Rect c = gui_dialog_begin_nodim(a, "Color Range", w, h, &y);
	if (!rect_contains(c, u->mx, u->my) && rect_contains(a->canvas_r, u->mx, u->my) && a->s.doc) {
		u->cursor = IDC_CROSS;
		if (u->pressed && !u->press_consumed) {
			double dx = 0, dy = 0;
			app_scr_to_doc(a, u->mx + 0.5, u->my + 0.5, &dx, &dy);
			cr_sample_doc(a, (float)dx, (float)dy, u->mods);
			u->press_consumed = true;
		}
	}
	static const char *sels[] = { "Sampled Colors", "Reds", "Yellows", "Greens", "Cyans", "Blues", "Magentas", "Highlights", "Midtones", "Shadows", "Skin Tones" };
	Rect sf = gui_dialog_field(a, c, &y, "Select:", S(u, 150));
	ui_dropdown(u, uid("cr.sel", 0), sf, sels, 11, &g_cr.select_kind, NULL);
	{ /* Photoshop's eyedroppers: sample, add to sample (Shift), subtract from sample (Alt) */
		static const char *const tips[3] = { "Eyedropper", "Add to Sample (Shift)", "Subtract from Sample (Alt)" };
		int bw = S(u, 26);
		int bx = c.x1 - S(u, 18) - 3 * (bw + S(u, 4));
		for (int k = 0; k < 3; k++) {
			Rect br = rect_xywh(bx + k * (bw + S(u, 4)), sf.y0 + (rect_h(sf) - bw) / 2, bw, bw);
			int eff = (u->mods & KMOD_ALT) ? 2 : (u->mods & KMOD_SHIFT) ? 1 : g_cr_tool;
			if (ui_icon_button(u, uid("cr.tool", k), br, "pipette", eff == k, true)) g_cr_tool = k;
			if (k > 0) ui_icon(u, k == 1 ? "plus" : "minus", br.x1 - S(u, 6), br.y1 - S(u, 6), S(u, 9), u->t.text);
			ui_tip(u, ui_hover(u, br), uid("cr.tool", k), br, tips[k]);
		}
	}
	Rect ff = gui_dialog_field(a, c, &y, "Fuzziness:", S(u, 150));
	ui_slider(u, uid("cr.fuzz", 0), ff, &g_cr.fuzziness, 0, 200, 40, 0);
	Rect pr = gui_dialog_row(a, c, &y, S(u, 24));
	ui_checkbox(u, uid("cr.local", 0), rect_xywh(pr.x0, pr.y0, S(u, 220), S(u, 24)), "Localized Color Clusters", &g_cr.localized);
	ui_checkbox(u, uid("cr.inv", 0), rect_xywh(pr.x0 + S(u, 230), pr.y0, S(u, 100), S(u, 24)), "Invert", &g_cr.invert);
	if (g_cr.localized) {
		Rect rf = gui_dialog_field(a, c, &y, "Range:", S(u, 150));
		ui_slider(u, uid("cr.rng", 0), rf, &g_cr.range, 1, 100, 50, 0);
	}
	Rect prev = rect_xywh(c.x0 + S(u, 18), y, rect_w(c) - S(u, 36), c.y1 - y - S(u, 54));
	fill_rect(&u->fb, prev, rgb(0, 0, 0));
	cr_ensure_thumb(a, imax(16, rect_w(prev) - 2), imax(16, rect_h(prev) - 2));
	cr_update_mask();
	if (g_cr_mask && g_cr_tw > 0 && g_cr_th > 0) {
		int ox = prev.x0 + (rect_w(prev) - g_cr_tw) / 2, oy = prev.y0 + (rect_h(prev) - g_cr_th) / 2;
		int px0 = imax(0, imax(prev.x0, 0) - ox), px1 = imin(g_cr_tw, imin(prev.x1, u->fb.w) - ox);
		int py0 = imax(0, imax(prev.y0, 0) - oy), py1 = imin(g_cr_th, imin(prev.y1, u->fb.h) - oy);
		for (int py = py0; py < py1; py++) {
			for (int px = px0; px < px1; px++) {
				uint8_t v = g_cr_mask[(size_t)py * g_cr_tw + px];
				u->fb.px[(size_t)(oy + py) * u->fb.w + (ox + px)] = rgb(v, v, v);
			}
		}
		if (u->pressed && !u->press_consumed && rect_contains(rect_xywh(ox, oy, g_cr_tw, g_cr_th), u->mx, u->my)) {
			cr_sample_at(u->mx - ox, u->my - oy, u->mods);
			u->press_consumed = true;
		}
	}
	stroke_rrect(&u->fb, prev, u->t.radius_sm, 1, u->t.field_border);
	STUB_END("cr.btn", gui_dlg_color_range_ok(a, &g_cr));
}

static void export_dialog(App *a) {
	Ui *u = &a->ui;
	int w = S(u, 520), h = S(u, 330), y = 0;
	Rect c = gui_dialog_begin(a, "Export As", w, h, &y);
	ExportParams p = { 0, 90, 100, 0, 0 };
	ui_disabled_push(u, true);
	static const char *formats[] = { "PNG", "JPG", "GIF", "SVG" };
	Rect ff = gui_dialog_field(a, c, &y, "Format:", S(u, 110));
	int fsel = 0;
	ui_dropdown(u, uid("ex.format", 0), ff, formats, 4, &fsel, NULL);
	Rect qf = gui_dialog_field(a, c, &y, "Quality:", S(u, 70));
	float qv = (float)p.quality, sv = (float)p.scale;
	ui_number(u, uid("ex.q", 0), qf, &qv, 0, 100, 0.5f, "%", 0);
	p.quality = (int)lroundf(qv);
	Rect sf = gui_dialog_field(a, c, &y, "Scale:", S(u, 70));
	ui_number(u, uid("ex.scale", 0), sf, &sv, 1, 1000, 0.5f, "%", 0);
	p.scale = (int)lroundf(sv);
	Rect wf = gui_dialog_field(a, c, &y, "Width:", S(u, 90));
	ui_number(u, uid("ex.w", 0), wf, &p.width, 1, 30000, 1, "px", 0);
	Rect hf = gui_dialog_field(a, c, &y, "Height:", S(u, 90));
	ui_number(u, uid("ex.h", 0), hf, &p.height, 1, 30000, 1, "px", 0);
	Rect prev = rect_xywh(c.x1 - S(u, 190), c.y0 + S(u, 52), S(u, 170), S(u, 170));
	fill_rect(&u->fb, prev, u->t.field);
	stroke_rrect(&u->fb, prev, u->t.radius_sm, 1, u->t.field_border);
	draw_text(&u->fb, prev, "Preview", FONT_SMALL, u->t.text_faint, ALIGN_CENTER);
	ui_disabled_pop(u);
	STUB_END("ex.btn", gui_dlg_export_ok(a, &p));
}

static void prefs_dialog(App *a) {
	if (gui_dlg_prefs_live(a)) return;
	Ui *u = &a->ui;
	int w = S(u, 460), h = S(u, 260), y = 0;
	Rect c = gui_dialog_begin(a, "Preferences", w, h, &y);
	PrefsParams p = { 0, 0, 100, false };
	int pad = S(u, 18);
	Rect col = rect_xywh(c.x0 + pad, y, c.x0 + pad + S(u, 130), y + S(u, 120));
	fill_rect(&u->fb, col, u->t.field);
	stroke_rrect(&u->fb, col, u->t.radius_sm, 1, u->t.field_border);
	const char *tabs[] = { "General", "Interface", "Performance" };
	for (int i = 0; i < 3; i++) {
		Rect row = rect_xywh(col.x0, col.y0 + i * S(u, 24), rect_w(col), S(u, 24));
		if (i == 0) fill_rect(&u->fb, row, u->t.hover);
		draw_text(&u->fb, rect_make(row.x0 + S(u, 8), row.y0, row.x1, row.y1), tabs[i], FONT_BODY, u->t.text_faint, ALIGN_LEFT);
	}
	ui_disabled_push(u, true);
	bool upd = p.auto_update;
	ui_checkbox(u, uid("prefs.upd", 0), rect_xywh(col.x1 + S(u, 20), y, S(u, 200), S(u, 26)), "Automatically check for updates", &upd);
	y += S(u, 34);
	static const char *langs[] = { "English", "Italiano" };
	Rect lf = gui_dialog_field(a, c, &y, "Language:", S(u, 150));
	int lang = 0;
	ui_dropdown(u, uid("prefs.lang", 0), lf, langs, 2, &lang, NULL);
	Rect sf = gui_dialog_field(a, c, &y, "UI Scale:", S(u, 70));
	float usv = (float)p.ui_scale;
	ui_number(u, uid("prefs.scale", 0), sf, &usv, 50, 200, 0.5f, "%", 0);
	p.ui_scale = (int)lroundf(usv);
	ui_disabled_pop(u);
	STUB_END("prefs.btn", gui_dlg_prefs_ok(a, &p));
}

static void group_dialog(App *a) {
	Ui *u = &a->ui;
	int w = S(u, 400), h = S(u, 240), y = 0;
	Rect c = gui_dialog_begin(a, "New Group", w, h, &y);
	bool live = true;
	ui_disabled_push(u, !live);
	Rect nf = gui_dialog_field(a, c, &y, "Name:", S(u, 180));
	bool committed = false;
	ui_text_field(u, uid("grp.name", 0), nf, g_grp.name, sizeof g_grp.name, &committed);
	static const char *colors[] = { "None", "Red", "Orange", "Yellow", "Green", "Blue", "Violet", "Gray" };
	Rect cr = gui_dialog_field(a, c, &y, "Color:", S(u, 140));
	ui_dropdown(u, uid("grp.color", 0), cr, colors, 8, &g_grp.color, NULL);
	BlendMode mode = (BlendMode)g_grp.mode;
	Rect mr = gui_dialog_field(a, c, &y, "Mode:", S(u, 150));
	if (gui_blend_dropdown_group(a, uid("grp.mode", 0), mr, &mode)) g_grp.mode = (int)mode;
	Rect orow = gui_dialog_field(a, c, &y, "Opacity:", S(u, 60));
	ui_number(u, uid("grp.op", 0), orow, &g_grp.opacity, 0, 100, 0.5f, "%", 0);
	ui_disabled_pop(u);
	int res = gui_dialog_buttons(a, c, uid("grp.btn", 0));
	if (res > 0 || committed) { gui_dlg_new_group_ok(a, &g_grp); a->dialog = DLG_NONE; }
	else if (res < 0) a->dialog = DLG_NONE;
}

static void solid_dialog(App *a) {
	Ui *u = &a->ui;
	int w = S(u, 400), h = S(u, 260), y = 0;
	Rect c = gui_dialog_begin(a, "New Fill Layer: Solid Color", w, h, &y);
	bool live = true;
	ui_disabled_push(u, !live);
	Rect row = gui_dialog_row(a, c, &y, S(u, 46));
	Rect sw = rect_xywh(row.x0, row.y0, S(u, 46), S(u, 46));
	fill_rect(&u->fb, sw, color_f(g_solid.color));
	stroke_rrect(&u->fb, sw, u->t.radius_sm, 1, u->t.field_border);
	if (ui_text_button(u, uid("solid.fg", 0), rect_xywh(sw.x1 + S(u, 12), sw.y0 + S(u, 10), S(u, 130), S(u, 26)), "Use Foreground", false, true))
		memcpy(g_solid.color, a->s.fg, 3 * sizeof(float));
	const char *cn[] = { "Red:", "Green:", "Blue:" };
	for (int k = 0; k < 3; k++) {
		float v = g_solid.color[k] * 255.0f;
		Rect r = gui_dialog_field(a, c, &y, cn[k], S(u, 140));
		if (ui_number(u, uid("solid.c", k), r, &v, 0, 255, 1, "", 0)) g_solid.color[k] = fclamp(v / 255.0f, 0.0f, 1.0f);
	}
	ui_disabled_pop(u);
	STUB_END("solid.btn", gui_dlg_solid_ok(a, &g_solid));
}

static void pattern_dialog(App *a) {
	Ui *u = &a->ui;
	int w = S(u, 420), h = S(u, 280), y = 0;
	Rect c = gui_dialog_begin(a, "New Fill Layer: Pattern", w, h, &y);
	bool live = true;
	ui_disabled_push(u, !live);
	static const char *pnames[] = { "Checkerboard", "Diagonal Stripes", "Dots", "Crosshatch", "Brick", "Hex Grid" };
	Rect pf = gui_dialog_field(a, c, &y, "Pattern:", S(u, 170));
	ui_dropdown(u, uid("pat.kind", 0), pf, pnames, 6, &g_pat_kind, NULL);
	Rect sf = gui_dialog_field(a, c, &y, "Scale:", S(u, 70));
	ui_number(u, uid("pat.scale", 0), sf, &g_pat.scale, 5, 1000, 1, "%", 0);
	Rect af = gui_dialog_field(a, c, &y, "Angle:", S(u, 70));
	ui_number(u, uid("pat.angle", 0), af, &g_pat.angle, -180, 180, 1, "\xC2\xB0", 0);
	ui_disabled_pop(u);
	STUB_END("pat.btn", gui_dlg_pattern_ok(a, &g_pat));
}

void gui_dlg_stub(App *a) {
	if (a->dialog != g_stub_prev_dlg || a->dlg_variant != g_stub_prev_var) {
		g_stub_prev_dlg = a->dialog;
		g_stub_prev_var = a->dlg_variant;
		memcpy(g_fill.color, a->s.fg, sizeof g_fill.color);
		memcpy(g_stroke.color, a->s.fg, sizeof g_stroke.color);
		memcpy(g_cr.color, a->s.fg, sizeof g_cr.color);
		memcpy(g_solid.color, a->s.fg, 3 * sizeof(float)); g_solid.color[3] = 1.0f;
		if (a->dialog == DLG_COLOR_RANGE) {
			g_cr_mask_valid = false;
			if (g_cr.nsamples == 0 && a->s.doc) {
				memcpy(g_cr.samples[0].rgb, a->s.fg, 3 * sizeof(float));
				g_cr.samples[0].x = a->s.doc->w * 0.5f;
				g_cr.samples[0].y = a->s.doc->h * 0.5f;
				g_cr.nsamples = 1;
			}
		}
		if (a->dialog == DLG_NEW_GROUP && a->s.doc) {
			doc_unique_layer_name(a->s.doc, "Group", g_grp.name, sizeof g_grp.name);
			g_grp.mode = BLEND_PASS_THROUGH;
			g_grp.color = 0;
			g_grp.opacity = 100.0f;
		}
	}
	switch (a->dialog) {
	case DLG_FILL: fill_dialog(a); break;
	case DLG_STROKE: stroke_dialog(a); break;
	case DLG_FEATHER: feather_dialog(a); break;
	case DLG_COLOR_RANGE: color_range_dialog(a); break;
	case DLG_EXPORT_AS: export_dialog(a); break;
	case DLG_PREFS: prefs_dialog(a); break;
	case DLG_NEW_GROUP: group_dialog(a); break;
	case DLG_SOLID: solid_dialog(a); break;
	case DLG_PATTERN: pattern_dialog(a); break;
	default: break;
	}
}
