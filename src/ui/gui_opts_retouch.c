/* Retouch & Rotate View options bars (TO5 Clone/Heal, TO6 Dodge/Burn/Sponge/Blur/Sharpen/Smudge). */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include <stdio.h>

static void retouch_brush_common(App *a, Rect bar, int *x) {
	Ui *u = &a->ui;
	BrushSettings *b = &a->s.retouch_brush;
	gui_opts_brush_pill(a, bar, x, b);
	*x = gui_label_at(a, *x, bar, "Size:");
	ui_number(u, uid("rt.size", a->s.tool), gui_field_at(a, x, bar, gui_field_w(a, "100", "px")), &b->size, 1, 5000, 0.5f, "px", 0);
	float h = b->hardness * 100.0f;
	*x = gui_label_at(a, *x, bar, "Hard:");
	if (ui_number(u, uid("rt.hard", a->s.tool), gui_field_at(a, x, bar, gui_field_w(a, "100", "%")), &h, 0, 100, 0.5f, "%", 0))
		b->hardness = h / 100.0f;
	ui_separator_v(u, *x - S(u, 4), bar.y0 + S(u, 8), bar.y1 - S(u, 8));
	*x += S(u, 8);
}

void gui_opts_retouch(App *a, Rect bar) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	int x = gui_bar_icon(a, bar, tool_icon(s->tool));
	BrushSettings *b = &s->retouch_brush;
	retouch_brush_common(a, bar, &x);
	if (s->tool == TOOL_CLONE_STAMP || s->tool == TOOL_HEALING) {
		x = gui_label_at(a, x, bar, "Mode:");
		gui_blend_dropdown(a, uid("rt.mode", s->tool), gui_field_at(a, &x, bar, S(u, OPT_MENU_W)), &b->mode);
		float op = b->opacity * 100.0f;
		x = gui_label_at(a, x, bar, "Opacity:");
		if (ui_number(u, uid("rt.op", s->tool), gui_field_at(a, &x, bar, gui_field_w(a, "100", "%")), &op, 1, 100, 0.5f, "%", 0)) b->opacity = op / 100.0f;
		if (s->tool == TOOL_CLONE_STAMP) {
			float fl = b->flow * 100.0f;
			x = gui_label_at(a, x, bar, "Flow:");
			if (ui_number(u, uid("rt.flow", 0), gui_field_at(a, &x, bar, gui_field_w(a, "100", "%")), &fl, 1, 100, 0.5f, "%", 0)) b->flow = fl / 100.0f;
		}
		ui_checkbox(u, uid("rt.align", s->tool), rect_xywh(x, bar.y0, S(u, 76), rect_h(bar)), "Aligned", &s->clone_aligned);
		x += S(u, 82);
		static const char *samps[] = { "Current Layer", "Current & Below", "All Layers" };
		x = gui_label_at(a, x, bar, "Sample:");
		ui_dropdown(u, uid("rt.samp", s->tool), gui_field_at(a, &x, bar, S(u, 130)), samps, 3, &s->clone_sample_mode, NULL);
		draw_text(&u->fb, rect_make(x, bar.y0, bar.x1 - S(u, 8), bar.y1),
			s->has_clone_src ? "Alt-click: reset source" : "Alt-click: set source", FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
	} else if (s->tool == TOOL_REMOVE) {
		/* Remove runs the content-aware patch along the stroke (engine_retouch.c) */
		ui_checkbox(u, uid("rt.alld", 0), rect_xywh(x, bar.y0, S(u, 130), rect_h(bar)), "Sample All Layers", &s->retouch_sample_all);
	} else if (s->tool == TOOL_SPOT_HEALING) {
		static const char *types[] = { "Content-Aware", "Create Texture", "Proximity Match" };
		x = gui_label_at(a, x, bar, "Type:");
		ui_dropdown(u, uid("rt.spot", 0), gui_field_at(a, &x, bar, S(u, 135)), types, 3, &s->spot_type, NULL);
		ui_checkbox(u, uid("rt.all", 0), rect_xywh(x, bar.y0, S(u, 130), rect_h(bar)), "Sample All Layers", &s->retouch_sample_all);
	} else if (s->tool == TOOL_DODGE || s->tool == TOOL_BURN) {
		static const char *ranges[] = { "Shadows", "Midtones", "Highlights" };
		x = gui_label_at(a, x, bar, "Range:");
		ui_dropdown(u, uid("rt.range", s->tool), gui_field_at(a, &x, bar, S(u, 110)), ranges, 3, &s->dodge_range, NULL);
		float ex = s->dodge_exposure * 100.0f;
		x = gui_label_at(a, x, bar, "Exposure:");
		if (ui_number(u, uid("rt.exp", s->tool), gui_field_at(a, &x, bar, gui_field_w(a, "100", "%")), &ex, 1, 100, 0.5f, "%", 0)) s->dodge_exposure = ex / 100.0f;
		ui_checkbox(u, uid("rt.prot", s->tool), rect_xywh(x, bar.y0, S(u, 115), rect_h(bar)), "Protect Tones", &s->dodge_protect);
	} else if (s->tool == TOOL_SPONGE) {
		static const char *modes[] = { "Desaturate", "Saturate" };
		int sm = s->sponge_saturate ? 1 : 0;
		x = gui_label_at(a, x, bar, "Mode:");
		if (ui_dropdown(u, uid("rt.spg", 0), gui_field_at(a, &x, bar, S(u, 110)), modes, 2, &sm, NULL)) s->sponge_saturate = sm != 0;
		float fl = b->flow * 100.0f;
		x = gui_label_at(a, x, bar, "Flow:");
		if (ui_number(u, uid("rt.spgf", 0), gui_field_at(a, &x, bar, gui_field_w(a, "100", "%")), &fl, 1, 100, 0.5f, "%", 0)) b->flow = fl / 100.0f;
		ui_checkbox(u, uid("rt.vib", 0), rect_xywh(x, bar.y0, S(u, 88), rect_h(bar)), "Vibrance", &s->sponge_vibrance);
	} else if (s->tool == TOOL_BLUR || s->tool == TOOL_SHARPEN) {
		float str = s->focus_strength * 100.0f;
		x = gui_label_at(a, x, bar, "Strength:");
		if (ui_number(u, uid("rt.fstr", s->tool), gui_field_at(a, &x, bar, gui_field_w(a, "100", "%")), &str, 1, 100, 0.5f, "%", 0)) s->focus_strength = str / 100.0f;
		if (s->tool == TOOL_SHARPEN) {
			ui_checkbox(u, uid("rt.fdet", 0), rect_xywh(x, bar.y0, S(u, 118), rect_h(bar)), "Protect Detail", &s->focus_protect);
			x += S(u, 122);
		}
		ui_checkbox(u, uid("rt.fall", s->tool), rect_xywh(x, bar.y0, S(u, 130), rect_h(bar)), "Sample All Layers", &s->retouch_sample_all);
	} else if (s->tool == TOOL_SMUDGE) {
		x = gui_label_at(a, x, bar, "Mode:");
		gui_blend_dropdown(a, uid("rt.smm", 0), gui_field_at(a, &x, bar, S(u, OPT_MENU_W)), &s->smudge_mode);
		float str = s->smudge_strength * 100.0f;
		x = gui_label_at(a, x, bar, "Strength:");
		if (ui_number(u, uid("rt.smstr", 0), gui_field_at(a, &x, bar, gui_field_w(a, "100", "%")), &str, 1, 100, 0.5f, "%", 0)) s->smudge_strength = str / 100.0f;
		ui_checkbox(u, uid("rt.fng", 0), rect_xywh(x, bar.y0, S(u, 118), rect_h(bar)), "Finger Painting", &s->smudge_finger);
		x += S(u, 122);
		ui_checkbox(u, uid("rt.small", 0), rect_xywh(x, bar.y0, S(u, 130), rect_h(bar)), "Sample All Layers", &s->retouch_sample_all);
	}
}
