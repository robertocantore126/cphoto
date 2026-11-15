/* Dialog shells for Gemini: every control PhotoCraft shows, all dead, and an empty OK handler with
 * the engine command it must call written above it. They open from their menu entry once it is live,
 * and in read-only preview (CPHOTO_GUI_PREVIEW=1) before that. */
#define PC_MEM_TAG MEM_UI
#include "gui_dialog.h"
#include "gui_dlg_stubs.h"
#include <stdio.h>
#include <string.h>

/* ---- the empty handlers: Gemini writes these bodies ---- */

void gui_dlg_fill_ok(App *a, const FillParams *p) {
	if (!a || !p) return;
	engine_fill_advanced(&a->s, p->kind, p->color, fclamp(p->opacity / 100.0f, 0.0f, 1.0f),
		(BlendMode)p->mode, p->preserve, fmax2(p->scale / 100.0f, 0.05f), p->angle);
}

void gui_dlg_stroke_ok(App *a, const StrokeParams *p) {
	if (!a || !p) return;
	engine_stroke_selection(&a->s, fmax2(p->width, 1.0f), p->position, p->color,
		fclamp(p->opacity / 100.0f, 0.0f, 1.0f), (BlendMode)p->mode, false);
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

void gui_dlg_color_range_ok(App *a, const ColorRangeParams *p) {
	if (!a || !p) return;
	ColorRangeOptions o = { 0 };
	o.kind = (ColorRangeKind)p->select_kind;
	o.sampled_rgb[0] = p->color[0];
	o.sampled_rgb[1] = p->color[1];
	o.sampled_rgb[2] = p->color[2];
	o.fuzziness = p->fuzziness;
	o.localized = p->localized;
	o.range = 100.0f;
	o.invert = false;
	engine_select_color_range(&a->s, &o);
}

void gui_dlg_export_ok(App *a, const ExportParams *p) {
	(void)a; (void)p; /* file.export.exportAs: the engine exports through io.c's file.export */
}

void gui_dlg_prefs_ok(App *a, const PrefsParams *p) {
	(void)a; (void)p; /* edit.preferences.*: no preferences file yet */
}

void gui_dlg_new_group_ok(App *a, const GroupParams *p) {
	if (!a || !p || !cphoto_env_on("CPHOTO_GROUPS")) return;
	layer_new_group(&a->s, p->name, (BlendMode)p->mode, p->opacity * 0.01f, false);
}

static SolidParams g_solid = { { 0, 0, 0, 1 } };
static PatternParams g_pat = { 100, 0, 100, BLEND_NORMAL, "" };
static int g_pat_kind = 0;

void gui_dlg_solid_ok(App *a, const SolidParams *p) {
	if (!a || !p || !cphoto_env_on("CPHOTO_FILL_LAYERS")) return;
	layer_new_fill(&a->s, FILL_SOLID, p->color, NULL, 0, 1.0f, 0.0f);
}

void gui_dlg_pattern_ok(App *a, const PatternParams *p) {
	if (!a || !p || !cphoto_env_on("CPHOTO_FILL_LAYERS")) return;
	layer_new_fill(&a->s, FILL_PATTERN, NULL, NULL, g_pat_kind, fmaxf(p->scale * 0.01f, 0.05f), p->angle);
}

/* ---- the shells ---- */

static int g_stub_prev_dlg = DLG_NONE;
static const char *g_stub_prev_var = NULL;
static FillParams g_fill = { 0, 100.0f, 0.0f, 100.0f, BLEND_NORMAL, false, { 0, 0, 0, 1 } };
static StrokeParams g_stroke = { 3.0f, 100.0f, 0, BLEND_NORMAL, { 0, 0, 0, 1 } };
static FeatherParams g_feather = { 1.0f, false };
static ColorRangeParams g_cr = { 0, 0, 40.0f, false, { 1, 1, 1, 1 } };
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

static void color_range_dialog(App *a) {
	Ui *u = &a->ui;
	int w = S(u, 480), h = S(u, 300), y = 0;
	Rect c = gui_dialog_begin(a, "Color Range", w, h, &y);
	static const char *sels[] = { "Sampled Colors", "Reds", "Yellows", "Greens", "Cyans", "Blues", "Magentas", "Highlights", "Midtones", "Shadows" };
	Rect sf = gui_dialog_field(a, c, &y, "Select:", S(u, 150));
	ui_dropdown(u, uid("cr.sel", 0), sf, sels, 10, &g_cr.select_kind, NULL);
	Rect ff = gui_dialog_field(a, c, &y, "Fuzziness:", S(u, 150));
	ui_slider(u, uid("cr.fuzz", 0), ff, &g_cr.fuzziness, 0, 200, 40, 0);
	Rect pr = gui_dialog_row(a, c, &y, S(u, 26));
	ui_checkbox(u, uid("cr.local", 0), pr, "Localized Color Clusters", &g_cr.localized);
	Rect prev = rect_xywh(c.x0 + S(u, 18), y, S(u, 200), c.y1 - y - S(u, 54));
	fill_rect(&u->fb, prev, u->t.field);
	stroke_rrect(&u->fb, prev, u->t.radius_sm, 1, u->t.field_border);
	draw_text(&u->fb, prev, "Selection Preview", FONT_SMALL, u->t.text_faint, ALIGN_CENTER);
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
	bool live = cphoto_env_on("CPHOTO_GROUPS");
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
	bool live = cphoto_env_on("CPHOTO_FILL_LAYERS");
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
	bool live = cphoto_env_on("CPHOTO_FILL_LAYERS");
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
