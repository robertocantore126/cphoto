/* Image menu dialogs and extra command/key routing (UX1). */
#define PC_MEM_TAG MEM_UI
#include "app_paint_mode.h"
#include "gui_dialog.h"
#include "llm.h"
#include <stdio.h>

static struct {
	float is_w, is_h, is_dpi;
	double is_aspect;
	bool is_constrain, is_resample, is_scale_styles;
	int is_mode;

	int cs_ow, cs_oh;
	float cs_w, cs_h;
	bool cs_relative;
	int cs_ax, cs_ay, cs_ext;

	float rot_angle;
	int rot_dir, rot_interp;

	int trim_based;
	bool trim_top, trim_bot, trim_left, trim_right;
} g_img = {
	.is_constrain = true, .is_resample = true, .is_scale_styles = true, .is_mode = RESAMPLE_BICUBIC_AUTOMATIC,
	.cs_ax = 1, .cs_ay = 1, .cs_ext = EXT_BACKGROUND,
	.rot_angle = 15.0f, .rot_dir = 0, .rot_interp = INTERP_BICUBIC,
	.trim_based = TRIM_TRANSPARENT, .trim_top = true, .trim_bot = true, .trim_left = true, .trim_right = true
};

static void open_image_size(App *a) {
	const Document *d = a->s.doc;
	if (!d) return;
	g_img.is_w = (float)d->w;
	g_img.is_h = (float)d->h;
	g_img.is_dpi = d->dpi > 0 ? d->dpi : 72.0f;
	g_img.is_aspect = (double)d->w / (double)imax(d->h, 1);
	a->dialog = 4;
	a->ui.focus = 0;
}

static void open_canvas_size(App *a) {
	const Document *d = a->s.doc;
	if (!d) return;
	g_img.cs_ow = d->w;
	g_img.cs_oh = d->h;
	g_img.cs_w = g_img.cs_relative ? 0.0f : (float)d->w;
	g_img.cs_h = g_img.cs_relative ? 0.0f : (float)d->h;
	a->dialog = 5;
	a->ui.focus = 0;
}

static Rect begin_modal_card(Ui *u, int w, int h, const char *title, int *y_out) {
	Rect all = rect_make(0, 0, u->fb.w, u->fb.h);
	fill_rect(&u->fb, all, rgba(0, 0, 0, 60)); /* light scrim: keep the document readable */
	Rect c = rect_xywh((all.x1 - w) / 2, (all.y1 - h) / 2, w, h);
	fill_rrect(&u->fb, rect_make(c.x0 + S(u, 3), c.y0 + S(u, 4), c.x1 + S(u, 3), c.y1 + S(u, 4)), u->t.radius * 2, rgba(0, 0, 0, 100));
	fill_rrect(&u->fb, c, u->t.radius * 2, u->t.card);
	stroke_rrect(&u->fb, c, u->t.radius * 2, fmax2(1, u->sc), u->t.field_border);
	int pad = S(u, 18);
	draw_text(&u->fb, rect_make(c.x0 + pad, c.y0 + pad, c.x1 - pad, c.y0 + pad + S(u, 24)), title, FONT_HEADING, u->t.text, ALIGN_LEFT);
	*y_out = c.y0 + pad + S(u, 34);
	return c;
}

static int end_modal_buttons(Ui *u, Rect c, const char *ok_id) {
	int pad = S(u, 18), bw = S(u, 92), bh = S(u, 28);
	Rect ok = rect_xywh(c.x1 - pad - bw, c.y1 - pad - bh, bw, bh);
	Rect cancel = rect_xywh(ok.x0 - S(u, 10) - bw, ok.y0, bw, bh);
	if (ui_text_button(u, uid(ok_id, 0), ok, "OK", true, true) || (u->focus == 0 && ui_key(u, VK_RETURN))) return 1;
	if (ui_text_button(u, uid(ok_id, 1), cancel, "Cancel", false, true) || (u->focus == 0 && ui_key(u, VK_ESCAPE))) return -1;
	return 0;
}

static void draw_image_size_dialog(App *a) {
	Ui *u = &a->ui;
	const Document *d = a->s.doc;
	if (!d) { a->dialog = 0; return; }
	int w = S(u, 420), h = S(u, 330), y = 0;
	Rect c = begin_modal_card(u, w, h, "Image Size", &y);
	int pad = S(u, 18), lw = S(u, 115), fh = S(u, 26), row = fh + S(u, 8);
	char dim[128];
	int nw = imax(1, (int)lroundf(g_img.is_w)), nh = imax(1, (int)lroundf(g_img.is_h));
	snprintf(dim, sizeof dim, "Dimensions:  %d x %d px  ->  %d x %d px", d->w, d->h, nw, nh);
	draw_text(&u->fb, rect_make(c.x0 + pad, y, c.x1 - pad, y + S(u, 20)), dim, FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	y += S(u, 28);
	draw_text(&u->fb, rect_make(c.x0 + pad, y, c.x0 + pad + lw, y + fh), "Width", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	float prev_w = g_img.is_w;
	if (ui_number(u, uid("is.w", 0), rect_xywh(c.x0 + pad + lw, y, S(u, 130), fh), &g_img.is_w, 1, 300000, 1, "px", 0)
	    && g_img.is_constrain && g_img.is_resample && fabsf(g_img.is_w - prev_w) > 0.0f)
		g_img.is_h = fclamp((float)round((double)g_img.is_w / g_img.is_aspect), 1.0f, 300000.0f);
	y += row;
	draw_text(&u->fb, rect_make(c.x0 + pad, y, c.x0 + pad + lw, y + fh), "Height", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	float prev_h = g_img.is_h;
	if (ui_number(u, uid("is.h", 0), rect_xywh(c.x0 + pad + lw, y, S(u, 130), fh), &g_img.is_h, 1, 300000, 1, "px", 0)
	    && g_img.is_constrain && g_img.is_resample && fabsf(g_img.is_h - prev_h) > 0.0f)
		g_img.is_w = fclamp((float)round((double)g_img.is_h * g_img.is_aspect), 1.0f, 300000.0f);
	y += row;
	draw_text(&u->fb, rect_make(c.x0 + pad, y, c.x0 + pad + lw, y + fh), "Resolution", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	ui_number(u, uid("is.dpi", 0), rect_xywh(c.x0 + pad + lw, y, S(u, 130), fh), &g_img.is_dpi, 1, 10000, 0.5f, "ppi", 0);
	y += row;
	ui_checkbox(u, uid("is.link", 0), rect_make(c.x0 + pad, y, c.x1 - pad, y + fh), "Constrain Proportions", &g_img.is_constrain);
	y += row;
	ui_checkbox(u, uid("is.rs", 0), rect_make(c.x0 + pad, y, S(u, 140) + c.x0, y + fh), "Resample", &g_img.is_resample);
	static const char *rnames[RESAMPLE_COUNT];
	for (int i = 0; i < RESAMPLE_COUNT; i++) rnames[i] = resample_name((ResampleMode)i);
	ui_dropdown(u, uid("is.mode", 0), rect_xywh(c.x0 + pad + lw, y, S(u, 240), fh), rnames, RESAMPLE_COUNT, &g_img.is_mode, NULL);
	y += row;
	ui_checkbox(u, uid("is.ss", 0), rect_make(c.x0 + pad, y, c.x1 - pad, y + fh), "Scale Styles", &g_img.is_scale_styles);
	int res = end_modal_buttons(u, c, "is.btn");
	if (res < 0) { a->dialog = 0; }
	else if (res > 0) {
		a->dialog = 0;
		LlmImageSizeSettings p = { (int)lroundf(g_img.is_w), (int)lroundf(g_img.is_h),
			g_img.is_dpi, g_img.is_resample, (ResampleMode)g_img.is_mode, g_img.is_scale_styles };
		char err[128] = "";
		if (!llm_apply_image_size(&a->s, &p, err, sizeof err) && !a->s.status[0]) snprintf(a->s.status, sizeof a->s.status, "%s", err);
	}
}

static void draw_canvas_size_dialog(App *a) {
	Ui *u = &a->ui;
	const Document *d = a->s.doc;
	if (!d) { a->dialog = 0; return; }
	int w = S(u, 420), h = S(u, 330), y = 0;
	Rect c = begin_modal_card(u, w, h, "Canvas Size", &y);
	int pad = S(u, 18), lw = S(u, 115), fh = S(u, 26), row = fh + S(u, 8);
	int nw = imax(1, (int)lroundf(g_img.cs_relative ? (g_img.cs_ow + g_img.cs_w) : g_img.cs_w));
	int nh = imax(1, (int)lroundf(g_img.cs_relative ? (g_img.cs_oh + g_img.cs_h) : g_img.cs_h));
	char info[128];
	snprintf(info, sizeof info, "Current:  %d x %d px    New:  %d x %d px", g_img.cs_ow, g_img.cs_oh, nw, nh);
	draw_text(&u->fb, rect_make(c.x0 + pad, y, c.x1 - pad, y + S(u, 20)), info, FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	y += S(u, 26);
	float lo = g_img.cs_relative ? -30000.0f : 1.0f;
	draw_text(&u->fb, rect_make(c.x0 + pad, y, c.x0 + pad + lw, y + fh), "Width", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	ui_number(u, uid("cs.w", 0), rect_xywh(c.x0 + pad + lw, y, S(u, 130), fh), &g_img.cs_w, lo, 300000, 1, "px", 0);
	y += row;
	draw_text(&u->fb, rect_make(c.x0 + pad, y, c.x0 + pad + lw, y + fh), "Height", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	ui_number(u, uid("cs.h", 0), rect_xywh(c.x0 + pad + lw, y, S(u, 130), fh), &g_img.cs_h, lo, 300000, 1, "px", 0);
	y += row;
	bool was_rel = g_img.cs_relative;
	if (ui_checkbox(u, uid("cs.rel", 0), rect_make(c.x0 + pad, y, c.x1 - pad, y + fh), "Relative", &g_img.cs_relative)
	    && was_rel != g_img.cs_relative) {
		if (g_img.cs_relative) { g_img.cs_w -= g_img.cs_ow; g_img.cs_h -= g_img.cs_oh; }
		else { g_img.cs_w += g_img.cs_ow; g_img.cs_h += g_img.cs_oh; }
	}
	y += row;
	draw_text(&u->fb, rect_make(c.x0 + pad, y, c.x0 + pad + lw, y + S(u, 72)), "Anchor", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	int gs = S(u, 24), gx0 = c.x0 + pad + lw;
	for (int gy = 0; gy < 3; gy++) {
		for (int gx = 0; gx < 3; gx++) {
			Rect cell = rect_xywh(gx0 + gx * (gs + S(u, 2)), y + gy * (gs + S(u, 2)), gs, gs);
			bool cur = (gx == g_img.cs_ax && gy == g_img.cs_ay);
			fill_rrect(&u->fb, cell, u->t.radius_sm, cur ? u->t.accent : u->t.field);
			stroke_rrect(&u->fb, cell, u->t.radius_sm, 1, u->t.field_border);
			if (ui_clicked(u, uid("cs.a", gy * 3 + gx), cell)) { g_img.cs_ax = gx; g_img.cs_ay = gy; }
		}
	}
	y += gs * 3 + S(u, 10);
	static const char *exts[] = { "Background", "Foreground", "White", "Black", "50% Gray", "Transparent" };
	draw_text(&u->fb, rect_make(c.x0 + pad, y, c.x0 + pad + lw, y + fh), "Extension", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	ui_dropdown(u, uid("cs.ext", 0), rect_xywh(c.x0 + pad + lw, y, S(u, 160), fh), exts, 6, &g_img.cs_ext, NULL);
	int res = end_modal_buttons(u, c, "cs.btn");
	if (res < 0) a->dialog = 0;
	else if (res > 0) {
		a->dialog = 0;
		LlmCanvasSizeSettings p = { nw, nh, g_img.cs_ax, g_img.cs_ay, (ExtColorKind)g_img.cs_ext };
		char err[128] = "";
		if (!llm_apply_canvas_size(&a->s, &p, err, sizeof err) && !a->s.status[0]) snprintf(a->s.status, sizeof a->s.status, "%s", err);
	}
}

static void draw_rotate_arbitrary_dialog(App *a) {
	Ui *u = &a->ui;
	int w = S(u, 350), h = S(u, 210), y = 0;
	Rect c = begin_modal_card(u, w, h, "Rotate Canvas", &y);
	int pad = S(u, 18), lw = S(u, 105), fh = S(u, 26), row = fh + S(u, 8);
	draw_text(&u->fb, rect_make(c.x0 + pad, y, c.x0 + pad + lw, y + fh), "Angle", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	ui_number(u, uid("ra.a", 0), rect_xywh(c.x0 + pad + lw, y, S(u, 110), fh), &g_img.rot_angle, -3600, 3600, 0.25f, "\xC2\xB0", 1);
	y += row;
	static const char *dirs[] = { "Clockwise (CW)", "Counter Clockwise (CCW)" };
	draw_text(&u->fb, rect_make(c.x0 + pad, y, c.x0 + pad + lw, y + fh), "Direction", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	ui_dropdown(u, uid("ra.d", 0), rect_xywh(c.x0 + pad + lw, y, S(u, 185), fh), dirs, 2, &g_img.rot_dir, NULL);
	y += row;
	static const char *interps[] = { "Nearest Neighbor", "Bilinear", "Bicubic" };
	draw_text(&u->fb, rect_make(c.x0 + pad, y, c.x0 + pad + lw, y + fh), "Interpolation", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	ui_dropdown(u, uid("ra.i", 0), rect_xywh(c.x0 + pad + lw, y, S(u, 160), fh), interps, 3, &g_img.rot_interp, NULL);
	int res = end_modal_buttons(u, c, "ra.btn");
	if (res < 0) a->dialog = 0;
	else if (res > 0) {
		a->dialog = 0;
		LlmRotateCanvasSettings p = { g_img.rot_dir ? -(double)g_img.rot_angle : (double)g_img.rot_angle, (InterpMode)g_img.rot_interp };
		char err[128] = "";
		if (!llm_apply_rotate_canvas(&a->s, &p, err, sizeof err) && !a->s.status[0]) snprintf(a->s.status, sizeof a->s.status, "%s", err);
	}
}

static void draw_trim_dialog(App *a) {
	Ui *u = &a->ui;
	int w = S(u, 360), h = S(u, 240), y = 0;
	Rect c = begin_modal_card(u, w, h, "Trim", &y);
	int pad = S(u, 18), lw = S(u, 95), fh = S(u, 26), row = fh + S(u, 8);
	static const char *based[] = { "Transparent Pixels", "Top Left Pixel Color", "Bottom Right Pixel Color" };
	draw_text(&u->fb, rect_make(c.x0 + pad, y, c.x0 + pad + lw, y + fh), "Based On", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	ui_dropdown(u, uid("tr.b", 0), rect_xywh(c.x0 + pad + lw, y, S(u, 200), fh), based, 3, &g_img.trim_based, NULL);
	y += row + S(u, 4);
	draw_text(&u->fb, rect_make(c.x0 + pad, y, c.x1 - pad, y + S(u, 20)), "Trim Away:", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	y += S(u, 22);
	int cw = (w - pad * 2) / 2;
	ui_checkbox(u, uid("tr.t", 0), rect_xywh(c.x0 + pad, y, cw, fh), "Top", &g_img.trim_top);
	ui_checkbox(u, uid("tr.b2", 0), rect_xywh(c.x0 + pad + cw, y, cw, fh), "Bottom", &g_img.trim_bot);
	y += row;
	ui_checkbox(u, uid("tr.l", 0), rect_xywh(c.x0 + pad, y, cw, fh), "Left", &g_img.trim_left);
	ui_checkbox(u, uid("tr.r", 0), rect_xywh(c.x0 + pad + cw, y, cw, fh), "Right", &g_img.trim_right);
	int res = end_modal_buttons(u, c, "tr.btn");
	if (res < 0) a->dialog = 0;
	else if (res > 0) {
		a->dialog = 0;
		LlmTrimSettings p = { (TrimBasedOn)g_img.trim_based, g_img.trim_top, g_img.trim_bot, g_img.trim_left, g_img.trim_right };
		char err[128] = "";
		if (!llm_apply_trim(&a->s, &p, err, sizeof err) && !a->s.status[0]) snprintf(a->s.status, sizeof a->s.status, "%s", err);
	}
}

static int fx_cmd_kind(const char *id) {
	static const struct { const char *id; FxKind k; } M[] = {
		{ "layer.layerStyle.bevelEmboss", FX_BEVEL },
		{ "layer.layerStyle.stroke", FX_STROKE },
		{ "layer.layerStyle.innerShadow", FX_INNER_SHADOW },
		{ "layer.layerStyle.innerGlow", FX_INNER_GLOW },
		{ "layer.layerStyle.satin", FX_SATIN },
		{ "layer.layerStyle.colorOverlay", FX_COLOR_OVERLAY },
		{ "layer.layerStyle.gradientOverlay", FX_GRADIENT_OVERLAY },
		{ "layer.layerStyle.patternOverlay", FX_PATTERN_OVERLAY },
		{ "layer.layerStyle.outerGlow", FX_OUTER_GLOW },
		{ "layer.layerStyle.dropShadow", FX_DROP_SHADOW },
	};
	for (size_t i = 0; i < sizeof M / sizeof M[0]; i++)
		if (!strcmp(id, M[i].id)) return (int)M[i].k;
	return -1;
}

static bool app_extra_color_cmd(App *a, const char *id) {
	if (!strcmp(id, "image.adjustments.shadowsHighlights")) { app_open_tone_dialog(a, 24); return true; }
	if (!strcmp(id, "image.adjustments.hdrToning")) { app_open_tone_dialog(a, 25); return true; }
	if (!strcmp(id, "image.adjustments.matchColor")) { app_open_tone_dialog(a, 26); return true; }
	if (!strcmp(id, "image.copyColorGrade")) { session_copy_color_grade(&a->s); return true; }
	if (!strcmp(id, "image.pasteColorGrade")) {
		if (a->s.color_grade.valid)
			session_apply_color_grade(&a->s, &a->s.color_grade, COLOR_MATCH_LAB_STATS, 100.0f, 100.0f, 0.0f, 35.0f, false);
		else snprintf(a->s.status, sizeof a->s.status, "Paste Color Grade: use Copy Color Grade first");
		return true;
	}
	if (!strcmp(id, "image.adjustments.replaceColor")) { app_open_tone_dialog(a, 27); return true; }
	if (!strncmp(id, "layer.color.", 12)) {
		static const char *const cn[LCOLOR_COUNT] = { "none", "red", "orange", "yellow", "green", "blue", "violet", "gray" };
		for (uint8_t k = 0; k < LCOLOR_COUNT; k++)
			if (!strcmp(id + 12, cn[k])) { layer_set_color_tag(&a->s, -1, k); return true; }
	}
	return false;
}

bool app_extra_command(App *a, const char *id) {
	if (app_m3_cmd(a, id)) return true;
	if (!strcmp(id, "edit.contentAwareFill")) { m5_content_aware_fill(&a->s); return true; }
	if (!strcmp(id, "edit.freeTransform")) { app_transform_start(a, TF_FREE); return true; }
	if (!strcmp(id, "edit.transform.scale")) { app_transform_start(a, TF_SCALE); return true; }
	if (!strcmp(id, "edit.transform.rotate")) { app_transform_start(a, TF_ROTATE); return true; }
	if (!strcmp(id, "edit.transform.skew")) { app_transform_start(a, TF_SKEW); return true; }
	if (!strcmp(id, "edit.transform.distort")) { app_transform_start(a, TF_DISTORT); return true; }
	if (!strcmp(id, "edit.transform.perspective")) { app_transform_start(a, TF_PERSPECTIVE); return true; }
	if (!strcmp(id, "edit.transform.warp")) { app_mesh_warp_start(a); return true; }
	if (!strcmp(id, "edit.puppetWarp")) { app_puppet_start(a); return true; }
	if (!strcmp(id, "image.crop") && app_crop_pending(a)) { app_crop_commit(a); return true; }
	if (!strcmp(id, "image.crop") && app_persp_crop_has_quad(a)) { app_persp_crop_commit(a); return true; }
	if (!strcmp(id, "image.imageSize")) { open_image_size(a); return true; }
	if (!strcmp(id, "image.canvasSize")) { open_canvas_size(a); return true; }
	if (!strcmp(id, "image.rotation.arbitrary")) {
		if (a->s.doc) { a->dialog = 6; a->ui.focus = 0; }
		return true;
	}
	if (!strcmp(id, "image.trim")) {
		if (a->s.doc) { a->dialog = 7; a->ui.focus = 0; }
		return true;
	}
	if (!strcmp(id, "edit.fill")) {
		if (a->s.doc) { a->dialog = 12; a->dlg_readonly = false; a->dlg_variant = NULL; a->ui.focus = 0; }
		return true;
	}
	if (!strcmp(id, "edit.stroke")) {
		if (a->s.doc && a->s.doc->has_selection) { a->dialog = 13; a->dlg_readonly = false; a->dlg_variant = NULL; a->ui.focus = 0; }
		return true;
	}
	if (!strcmp(id, "select.modify.feather") || !strcmp(id, "select.modify.expand") ||
		!strcmp(id, "select.modify.contract") || !strcmp(id, "select.modify.border") || !strcmp(id, "select.modify.smooth")) {
		if (a->s.doc && a->s.doc->has_selection) {
			a->dlg_variant = !strcmp(id, "select.modify.expand") ? "Expand"
				: !strcmp(id, "select.modify.contract") ? "Contract"
				: !strcmp(id, "select.modify.border") ? "Border"
				: !strcmp(id, "select.modify.smooth") ? "Smooth" : "Feather";
			a->dialog = 14;
			a->dlg_readonly = false;
			a->ui.focus = 0;
		}
		return true;
	}
	if (!strcmp(id, "select.colorRange")) {
		if (a->s.doc) { a->dialog = 15; a->dlg_readonly = false; a->dlg_variant = NULL; a->ui.focus = 0; }
		return true;
	}
	if (!strcmp(id, "select.selectAndMask")) {
		if (a->s.doc && a->s.doc->has_selection) { a->dialog = DLG_SELECT_MASK; a->dlg_readonly = false; a->ui.focus = 0; }
		else if (a->s.doc) snprintf(a->s.status, sizeof a->s.status, "Select and Mask requires an active selection");
		return true;
	}
	if (!strcmp(id, "layer.new.group")) {
		if (a->s.doc) {
			if (layer_selected_count(a->s.doc) > 1) layer_group_selected(&a->s);
			else layer_new_group(&a->s, NULL, BLEND_PASS_THROUGH, 1.0f, false);
		}
		return true;
	}
	if (!strcmp(id, "layer.layerStyle.globalLight")) {
		if (a->s.doc) { a->dialog = 21; a->dlg_readonly = false; a->ui.focus = 0; }
		return true;
	}
	if (!strcmp(id, "layer.layerStyle.scaleEffects")) {
		if (a->s.doc) { a->dialog = 22; a->dlg_readonly = false; a->ui.focus = 0; }
		return true;
	}
	if (!strcmp(id, "layer.newFillLayer.solidColor")) {
		if (a->s.doc) {
			layer_new_fill(&a->s, FILL_SOLID, a->s.fg, NULL, 0, 1.0f, 0.0f);
			a->show_props = true; a->props_tab = 0; a->props_scroll = 0;
		}
		return true;
	}
	if (!strcmp(id, "layer.newFillLayer.gradient")) {
		if (a->s.doc) {
			layer_new_fill(&a->s, FILL_GRADIENT, a->s.fg, NULL, 0, 1.0f, 0.0f);
			a->show_props = true; a->props_tab = 0; a->props_scroll = 0;
		}
		return true;
	}
	if (!strcmp(id, "layer.newFillLayer.pattern")) {
		if (a->s.doc) {
			layer_new_fill(&a->s, FILL_PATTERN, a->s.fg, NULL, 0, 1.0f, 0.0f);
			a->show_props = true; a->props_tab = 0; a->props_scroll = 0;
		}
		return true;
	}
	if (app_extra_color_cmd(a, id)) return true;
	if (app_smart_command(a, id)) return true;
	if (app_guides_command(a, id)) return true;
	if (app_view_command(a, id)) return true;
	if (app_type_cmd(a, id)) return true;
	if (!strcmp(id, "layer.renameLayer")) {
		/* starts the rename the Layers panel already has on the active row */
		Document *d = a->s.doc;
		if (d && d->active >= 0 && d->active < d->nlayers) {
			a->show_layers = true;
			a->rename_index = d->active;
			a->ui.focus = uid("lp.rename", 0);
		}
		return true;
	}
	if (!strcmp(id, "edit.keyboardShortcuts")) { app_shortcuts_open(a); return true; }
	if (!strncmp(id, "edit.preferences.", 17)) {
		int tab = !strcmp(id, "edit.preferences.interface") ? 1 : (!strcmp(id, "edit.preferences.performance") ? 2 : 0);
		app_prefs_open(a, tab);
		return true;
	}
	int fk = fx_cmd_kind(id);
	if (fk >= 0) {
		if (app_fx_can_style(&a->s)) app_open_fx_dialog(a, a->s.doc->active, fk);
		return true;
	}
	return false;
}

void app_extra_dialog(App *a) {
	if (a->dialog == 4) draw_image_size_dialog(a);
	else if (a->dialog == 5) draw_canvas_size_dialog(a);
	else if (a->dialog == 6) draw_rotate_arbitrary_dialog(a);
	else if (a->dialog == 7) draw_trim_dialog(a);
	else if (a->dialog == 21) app_draw_global_light_dialog(a);
	else if (a->dialog == 22) app_draw_scale_fx_dialog(a);
}

bool app_extra_key(App *a, int vk, int mods) {
	if (app_type_editing() && app_type_key(a, vk, mods)) return true;
	if (app_search_key(a, vk, mods)) return true;
	bool ctrl = (mods & KMOD_CTRL) != 0, shift = (mods & KMOD_SHIFT) != 0, alt = (mods & KMOD_ALT) != 0;
	if (app_shortcuts_dispatch(a, vk, mods)) return true;
	if (ctrl && !shift && !alt && vk == 'R') { app_command(a, "view.rulers"); return true; }
	if (ctrl && !shift && !alt && vk == 'H') { app_command(a, "view.extras"); return true; }
	/* F cycles the screen modes as in Photoshop; Esc leaves them (app.c's VK_ESCAPE) */
	if (!ctrl && !shift && !alt && vk == 'F') {
		app_command(a, a->screen_mode >= 2 ? "view.screenMode.standard" :
			(a->screen_mode == 1 ? "view.screenMode.fullScreen" : "view.screenMode.fullScreenWithMenuBar"));
		return true;
	}
	if (ctrl && !shift && !alt && vk == 'K') { app_command(a, "edit.preferences.general"); return true; }
	if (ctrl && shift && alt && vk == 'K') { app_command(a, "edit.keyboardShortcuts"); return true; }
	if (app_puppet_key(a, vk, mods)) return true;
	if (app_vec_key(a, vk, mods)) return true;
	if (app_paint_mode_key(a, vk, mods)) return true;
	if (app_pen_key(a, vk, mods)) return true;
	if ((vk == VK_BACK || vk == VK_DELETE) && a->s.poly_active && session_lasso_pop_point(&a->s)) return true;
	if (app_transform_key(a, vk, mods)) return true;
	if (app_crop_key(a, vk, mods)) return true;
	if (app_persp_crop_key(a, vk, mods)) return true;
	if (ctrl && !shift && !alt && vk == 'G') { app_command(a, "layer.groupLayers"); return true; }
	if (ctrl && shift && !alt && vk == 'G') { app_command(a, "layer.ungroupLayers"); return true; }
	if (!ctrl && shift && !alt && vk == VK_F5) { app_command(a, "edit.fill"); return true; }
	if (!ctrl && shift && !alt && vk == VK_F6) { app_command(a, "select.modify.feather"); return true; }
	if (ctrl && shift && !alt && vk == 'D') { app_command(a, "select.reselect"); return true; }
	if (ctrl && shift && !alt && vk == 'F') { app_command(a, "edit.fade"); return true; }
	if (ctrl && !shift && alt && vk == 'Z') { app_command(a, "edit.toggleLastState"); return true; }
	if (ctrl && !shift && !alt && vk == 'T') { app_command(a, "edit.freeTransform"); return true; }
	if (ctrl && alt && vk == 'I') { app_command(a, "image.imageSize"); return true; }
	if (ctrl && alt && vk == 'C') { app_command(a, "image.canvasSize"); return true; }
	if (app_type_key(a, vk, mods)) return true;
	if (ctrl && alt && !shift && vk == 'F') { app_command(a, "filter.lastFilter"); return true; }
	if (ctrl && shift && !alt && vk == 'X') { app_command(a, "filter.liquify"); return true; }
	return false;
}

void app_extra_key_up(App *a, int vk) { (void)a; (void)vk; }
bool app_extra_char(App *a, wchar_t c) {
	if (app_search_char(a, c)) return true;
	if (app_type_char(a, c)) return true;
	return false;
}

bool app_extra_options_bar(App *a, Rect bar, int x) {
	if (app_puppet_options_bar(a, bar, x)) return true;
	if (app_transform_options_bar(a, bar, x)) return true;
	if (app_crop_options_bar(a, bar, x)) return true;
	if (app_persp_crop_options_bar(a, bar, x)) return true;
	if (app_type_options_bar(a, bar, x)) return true;
	if (app_shapes_options_bar(a, bar, x)) return true;
	if (app_pen_options_bar(a, bar, x)) return true;
	return false;
}

bool app_extra_canvas_press(App *a, int sx, int sy, int button, float pressure, int mods) {
	(void)pressure;
	if (app_puppet_press(a, sx, sy, button, mods)) return true;
	if (app_paint_mode_press(a, sx, sy, button, mods)) return true;
	if (button == 2 && (mods & KMOD_CTRL)) {
		a->gesture = GESTURE_NONE;
		app_command(a, "edit.freeTransform");
		return true;
	}
	if (button == 2) {
		a->gesture = GESTURE_NONE;
		app_canvas_context_menu(a, sx, sy);
		return true;
	}
	if (app_search_press(a, sx, sy, button)) return true;
	if (app_guides_press(a, sx, sy, button)) return true;
	if (app_transform_press(a, sx, sy, button, mods)) return true;
	if (app_transform_controls_press(a, sx, sy, button, mods)) return true;
	if (app_crop_press(a, sx, sy, button, mods)) return true;
	if (app_persp_crop_press(a, sx, sy, button, mods)) return true;
	if (app_type_press(a, sx, sy, button, mods)) return true;
	if (app_shapes_press(a, sx, sy, button, mods)) return true;
	if (app_pen_press(a, sx, sy, button, mods)) return true;
	if (app_gradient_press(a, sx, sy, button, mods)) return true;
	return false;
}

bool app_extra_canvas_motion(App *a, double sx, double sy, float pressure, int mods) {
	(void)pressure;
	if (app_puppet_motion(a, sx, sy, mods)) return true;
	if (app_guides_motion(a, sx, sy)) return true;
	if (app_transform_motion(a, sx, sy, mods)) return true;
	if (app_crop_motion(a, sx, sy, mods)) return true;
	if (app_persp_crop_motion(a, sx, sy, mods)) return true;
	if (app_type_motion(a, sx, sy, mods)) return true;
	if (app_shapes_motion(a, sx, sy, mods)) return true;
	if (app_pen_motion(a, sx, sy, mods)) return true;
	if (app_gradient_motion(a, sx, sy, mods)) return true;
	return false;
}

bool app_extra_canvas_release(App *a, int sx, int sy, int mods) {
	if (app_puppet_release(a, sx, sy, mods)) return true;
	if (app_guides_release(a, sx, sy)) return true;
	if (app_transform_release(a, sx, sy, mods)) return true;
	if (app_crop_release(a, sx, sy, mods)) return true;
	if (app_persp_crop_release(a, sx, sy, mods)) return true;
	if (app_type_release(a, sx, sy, mods)) return true;
	if (app_shapes_release(a, sx, sy, mods)) return true;
	if (app_pen_release(a, sx, sy, mods)) return true;
	if (app_gradient_release(a, sx, sy, mods)) return true;
	return false;
}

static void app_symmetry_draw(App *a) {
	Document *d = a->s.doc;
	if (!d || a->s.symmetry.mode == SYM_NONE) return;
	SymmetryConfig sym = a->s.symmetry;
	double cx = (sym.cx == 0.0 && sym.cy == 0.0) ? d->w * 0.5 : sym.cx;
	double cy = (sym.cx == 0.0 && sym.cy == 0.0) ? d->h * 0.5 : sym.cy;
	Color col = rgba(70, 200, 255, 190);
	float lw = fmax2(1.0f, a->ui.sc);
	double x0, y0, x1, y1;
	if (sym.mode == SYM_MIRROR_X || sym.mode == SYM_MIRROR_XY) {
		app_doc_to_scr(a, cx, 0.0, &x0, &y0); app_doc_to_scr(a, cx, (double)d->h, &x1, &y1);
		draw_line(&a->ui.fb, (float)x0, (float)y0, (float)x1, (float)y1, lw, col);
	}
	if (sym.mode == SYM_MIRROR_Y || sym.mode == SYM_MIRROR_XY) {
		app_doc_to_scr(a, 0.0, cy, &x0, &y0); app_doc_to_scr(a, (double)d->w, cy, &x1, &y1);
		draw_line(&a->ui.fb, (float)x0, (float)y0, (float)x1, (float)y1, lw, col);
	}
	if (sym.mode == SYM_MANDALA) {
		int k = iclamp(sym.mandala_n ? sym.mandala_n : 6, 2, 16);
		double rad = hypot((double)d->w, (double)d->h);
		app_doc_to_scr(a, cx, cy, &x0, &y0);
		for (int i = 0; i < k; i++) {
			double ang = (double)i * (6.28318530717958647692 / (double)k);
			app_doc_to_scr(a, cx + rad * cos(ang), cy + rad * sin(ang), &x1, &y1);
			draw_line(&a->ui.fb, (float)x0, (float)y0, (float)x1, (float)y1, lw, col);
		}
		fill_circle(&a->ui.fb, (float)x0, (float)y0, 3.0f * a->ui.sc, col);
	}
}

void app_extra_overlays(App *a) {
	app_crop_draw(a);
	app_persp_crop_draw(a);
	app_transform_draw(a);
	app_transform_controls_draw(a);
	app_puppet_draw(a);
	app_type_draw_overlay(a);
	app_shapes_draw_overlay(a);
	app_pen_draw_overlay(a);
	app_gradient_draw_overlay(a);
	app_guides_draw(a);
	app_symmetry_draw(a);
	app_search_draw_overlay(a);
}

LPCWSTR app_extra_cursor(App *a, bool modal) {
	if (modal || !a->s.doc) return NULL;
	LPCWSTR c = app_puppet_cursor(a);
	if (c) return c;
	if ((c = app_transform_cursor(a)) != NULL) return c;
	if ((c = app_transform_controls_cursor(a)) != NULL) return c;
	if ((c = app_crop_cursor(a)) != NULL) return c;
	if ((c = app_vec_cursor(a)) != NULL) return c;
	return app_persp_crop_cursor(a);
}

