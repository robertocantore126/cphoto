/* Brush, Pencil, Eraser options bar + Photoshop/Photopea-style Brush Preset & Slider popover. */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include <math.h>
#include <stdio.h>

static bool g_brush_pop;
static Rect g_brush_anchor;

static BrushSettings *active_brush_for_bar(App *a) {
	BrushSettings *b = session_brush(&a->s);
	if (b) return b;
	Tool t = a->s.tool;
	if (t == TOOL_CLONE_STAMP || t == TOOL_HEALING || t == TOOL_SPOT_HEALING || t == TOOL_REMOVE ||
	    t == TOOL_DODGE || t == TOOL_BURN || t == TOOL_SPONGE ||
	    t == TOOL_BLUR || t == TOOL_SHARPEN || t == TOOL_SMUDGE)
		return &a->s.retouch_brush;
	return NULL;
}

void gui_opts_brush_pill(App *a, Rect bar, int *x, const BrushSettings *b) {
	Ui *u = &a->ui;
	int h = S(u, 24), w = S(u, 82);
	Rect pill = rect_xywh(*x, (bar.y0 + bar.y1 - h) / 2, w, h);
	*x += w + S(u, 10);
	bool hov = ui_hover(u, pill);
	fill_rrect(&u->fb, pill, u->t.radius_sm, g_brush_pop ? u->t.pressed : (hov ? u->t.hover : u->t.field));
	stroke_rrect(&u->fb, pill, u->t.radius_sm, fmax2(1.0f, u->sc), g_brush_pop ? u->t.accent : u->t.field_border);
	int cx = pill.x0 + S(u, 14), cy = (pill.y0 + pill.y1) / 2;
	float rad = fclamp(b->size * 0.16f, 2.5f, 8.0f) * u->sc;
	if (b->hardness < 0.6f)
		fill_circle(&u->fb, (float)cx, (float)cy, rad + 1.5f * u->sc, rgba((u->t.text >> 16) & 255, (u->t.text >> 8) & 255, u->t.text & 255, 80));
	fill_circle(&u->fb, (float)cx, (float)cy, rad, u->t.text);
	char sz[24];
	snprintf(sz, sizeof sz, "%.0f", b->size);
	draw_text(&u->fb, rect_make(pill.x0 + S(u, 26), pill.y0, pill.x1 - S(u, 18), pill.y1), sz, FONT_SMALL, u->t.text, ALIGN_LEFT);
	ui_icon(u, "chevron-down", pill.x1 - S(u, 10), cy, S(u, 12), u->t.text_dim);
	g_brush_anchor = pill;
	if (hov && u->pressed && !u->press_consumed) {
		u->press_consumed = true;
		g_brush_pop = !g_brush_pop;
	}
}

static void opts_feather_eraser(App *a, Rect bar, BrushSettings *b, int x) {
	Ui *u = &a->ui;
	x = gui_label_at(a, x, bar, "Size:");
	ui_number(u, uid("opt.size", TOOL_FEATHER_ERASER), gui_field_at(a, &x, bar, gui_field_w(a, "150", "px")), &b->size, 1, 5000, 0.5f, "px", 0);
	x = gui_label_at(a, x, bar, "Feather:");
	ui_number(u, uid("opt.fth", 0), gui_field_at(a, &x, bar, gui_field_w(a, "2500", "px")), &b->feather, 0, 2500, 1.0f, "px", 0);
	ui_separator_v(u, x - S(u, 4), bar.y0 + S(u, 8), bar.y1 - S(u, 8));
	x += S(u, 8);
	float op = b->opacity * 100.0f;
	x = gui_label_at(a, x, bar, "Opacity:");
	if (ui_number(u, uid("opt.op", TOOL_FEATHER_ERASER), gui_field_at(a, &x, bar, gui_field_w(a, "100", "%")), &op, 1, 100, 0.5f, "%", 0))
		b->opacity = op / 100.0f;
	Rect opsl = rect_xywh(x - S(u, 6), (bar.y0 + bar.y1 - S(u, 22)) / 2, S(u, 56), S(u, 22));
	if (ui_slider(u, uid("opt.opsl", TOOL_FEATHER_ERASER), opsl, &op, 1, 100, 100, 0)) b->opacity = op / 100.0f;
	x = opsl.x1 + S(u, 4);
	Rect pr = rect_xywh(x, (bar.y0 + bar.y1 - S(u, 26)) / 2, S(u, 26), S(u, 26));
	if (ui_icon_button(u, uid("opt.po", TOOL_FEATHER_ERASER), pr, "gauge", b->pressure_opacity, true))
		b->pressure_opacity = !b->pressure_opacity;
	x = pr.x1 + S(u, 6);
	float fl = b->flow * 100.0f;
	x = gui_label_at(a, x, bar, "Flow:");
	if (ui_number(u, uid("opt.flow", TOOL_FEATHER_ERASER), gui_field_at(a, &x, bar, gui_field_w(a, "100", "%")), &fl, 1, 100, 0.5f, "%", 0))
		b->flow = fl / 100.0f;
	Rect flsl = rect_xywh(x - S(u, 6), (bar.y0 + bar.y1 - S(u, 22)) / 2, S(u, 56), S(u, 22));
	if (ui_slider(u, uid("opt.flsl", TOOL_FEATHER_ERASER), flsl, &fl, 1, 100, 60, 0)) b->flow = fl / 100.0f;
	x = flsl.x1 + S(u, 4);
	Rect ps = rect_xywh(x, (bar.y0 + bar.y1 - S(u, 26)) / 2, S(u, 26), S(u, 26));
	if (ui_icon_button(u, uid("opt.ps", TOOL_FEATHER_ERASER), ps, "circle-dot", b->pressure_size, true))
		b->pressure_size = !b->pressure_size;
	x = ps.x1 + S(u, 8);
	x = gui_label_at(a, x, bar, "Breakup:");
	ui_number(u, uid("opt.brk", 0), gui_field_at(a, &x, bar, gui_field_w(a, "100", "%")), &b->breakup, 0, 100, 0.5f, "%", 0);
	Rect brsl = rect_xywh(x - S(u, 6), (bar.y0 + bar.y1 - S(u, 22)) / 2, S(u, 56), S(u, 22));
	ui_slider(u, uid("opt.brksl", 0), brsl, &b->breakup, 0, 100, 0, 0);
	x = brsl.x1 + S(u, 8);
	float smooth = b->smoothing * 100.0f;
	x = gui_label_at(a, x, bar, "Smooth:");
	if (ui_number(u, uid("opt.smooth", TOOL_FEATHER_ERASER), gui_field_at(a, &x, bar, gui_field_w(a, "100", "%")), &smooth, 0, 100, 0.5f, "%", 0))
		b->smoothing = smooth / 100.0f;
}

static void opts_blend_eraser(App *a, Rect bar, BrushSettings *b, int x) {
	Ui *u = &a->ui;
	gui_opts_brush_pill(a, bar, &x, b);
	x = gui_label_at(a, x, bar, "Size:");
	ui_number(u, uid("opt.size", TOOL_BLEND_ERASER), gui_field_at(a, &x, bar, gui_field_w(a, "300", "px")), &b->size, 1, 5000, 0.5f, "px", 0);
	float h = b->hardness * 100.0f;
	x = gui_label_at(a, x, bar, "Hard:");
	if (ui_number(u, uid("opt.hard", TOOL_BLEND_ERASER), gui_field_at(a, &x, bar, gui_field_w(a, "100", "%")), &h, 0, 100, 0.5f, "%", 0))
		b->hardness = h / 100.0f;
	ui_separator_v(u, x - S(u, 4), bar.y0 + S(u, 8), bar.y1 - S(u, 8));
	x += S(u, 8);
	static const char *tones[] = { "Shadows First", "Highlights First", "Off" };
	int tn = (int)b->blend_tone;
	x = gui_label_at(a, x, bar, "Tone:");
	if (ui_dropdown(u, uid("opt.btone", 0), gui_field_at(a, &x, bar, S(u, 118)), tones, 3, &tn, NULL))
		b->blend_tone = (uint8_t)tn;
	x = gui_label_at(a, x, bar, "Soft:");
	ui_number(u, uid("opt.bsoft", 0), gui_field_at(a, &x, bar, gui_field_w(a, "100", "%")), &b->blend_softness, 2, 100, 0.5f, "%", 0);
	x = gui_label_at(a, x, bar, "Grain:");
	ui_number(u, uid("opt.bgrn", 0), gui_field_at(a, &x, bar, gui_field_w(a, "100", "%")), &b->blend_grain, 0, 100, 0.5f, "%", 0);
	float op = b->opacity * 100.0f;
	x = gui_label_at(a, x, bar, "Opacity:");
	if (ui_number(u, uid("opt.op", TOOL_BLEND_ERASER), gui_field_at(a, &x, bar, gui_field_w(a, "100", "%")), &op, 1, 100, 0.5f, "%", 0))
		b->opacity = op / 100.0f;
	Rect pr = rect_xywh(x - S(u, 4), (bar.y0 + bar.y1 - S(u, 26)) / 2, S(u, 26), S(u, 26));
	if (ui_icon_button(u, uid("opt.po", TOOL_BLEND_ERASER), pr, "gauge", b->pressure_opacity, true))
		b->pressure_opacity = !b->pressure_opacity;
	x = pr.x1 + S(u, 6);
	float fl = b->flow * 100.0f;
	x = gui_label_at(a, x, bar, "Flow:");
	if (ui_number(u, uid("opt.flow", TOOL_BLEND_ERASER), gui_field_at(a, &x, bar, gui_field_w(a, "100", "%")), &fl, 1, 100, 0.5f, "%", 0))
		b->flow = fl / 100.0f;
	Rect ps = rect_xywh(x - S(u, 4), (bar.y0 + bar.y1 - S(u, 26)) / 2, S(u, 26), S(u, 26));
	if (ui_icon_button(u, uid("opt.ps", TOOL_BLEND_ERASER), ps, "circle-dot", b->pressure_size, true))
		b->pressure_size = !b->pressure_size;
	x = ps.x1 + S(u, 6);
	float smooth = b->smoothing * 100.0f;
	x = gui_label_at(a, x, bar, "Smooth:");
	if (ui_number(u, uid("opt.smooth", TOOL_BLEND_ERASER), gui_field_at(a, &x, bar, gui_field_w(a, "100", "%")), &smooth, 0, 100, 0.5f, "%", 0))
		b->smoothing = smooth / 100.0f;
}

void gui_opts_paint(App *a, Rect bar) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	int x = gui_bar_icon(a, bar, tool_icon(s->tool));
	BrushSettings *b = session_brush(s);
	if (!b) return;
	if (s->tool == TOOL_FEATHER_ERASER) { opts_feather_eraser(a, bar, b, x); return; }
	if (s->tool == TOOL_BLEND_ERASER) { opts_blend_eraser(a, bar, b, x); return; }
	gui_opts_brush_pill(a, bar, &x, b);
	x = gui_label_at(a, x, bar, "Size:");
	ui_number(u, uid("opt.size", s->tool), gui_field_at(a, &x, bar, gui_field_w(a, "100", "px")), &b->size, 1, 5000, 0.5f, "px", 0);
	if (s->tool != TOOL_PENCIL) {
		float h = b->hardness * 100.0f;
		x = gui_label_at(a, x, bar, "Hard:");
		if (ui_number(u, uid("opt.hard", s->tool), gui_field_at(a, &x, bar, gui_field_w(a, "100", "%")), &h, 0, 100, 0.5f, "%", 0))
			b->hardness = h / 100.0f;
	}
	ui_separator_v(u, x - S(u, 4), bar.y0 + S(u, 8), bar.y1 - S(u, 8));
	x += S(u, 8);
	if (s->tool == TOOL_ERASER) {
		static const char *emodes[] = { "Brush", "Pencil" };
		int em = b->aliased ? 1 : 0;
		x = gui_label_at(a, x, bar, "Mode:");
		if (ui_dropdown(u, uid("opt.emode", 0), gui_field_at(a, &x, bar, S(u, OPT_MENU_W)), emodes, 2, &em, NULL))
			b->aliased = (em == 1);
	} else {
		x = gui_label_at(a, x, bar, "Mode:");
		gui_blend_dropdown(a, uid("opt.mode", s->tool), gui_field_at(a, &x, bar, S(u, OPT_MENU_W)), &b->mode);
	}
	float op = b->opacity * 100.0f;
	x = gui_label_at(a, x, bar, "Opacity:");
	if (ui_number(u, uid("opt.op", s->tool), gui_field_at(a, &x, bar, gui_field_w(a, "100", "%")), &op, 1, 100, 0.5f, "%", 0))
		b->opacity = op / 100.0f;
	Rect opsl = rect_xywh(x - S(u, 6), (bar.y0 + bar.y1 - S(u, 22)) / 2, S(u, 68), S(u, 22));
	if (ui_slider(u, uid("opt.opsl", s->tool), opsl, &op, 1, 100, 100, 0)) b->opacity = op / 100.0f;
	x = opsl.x1 + S(u, 6);
	Rect pr = rect_xywh(x, (bar.y0 + bar.y1 - S(u, 26)) / 2, S(u, 26), S(u, 26));
	if (ui_icon_button(u, uid("opt.po", s->tool), pr, "gauge", b->pressure_opacity, true))
		b->pressure_opacity = !b->pressure_opacity;
	x = pr.x1 + S(u, 8);
	if (s->tool != TOOL_PENCIL) {
		float fl = b->flow * 100.0f;
		x = gui_label_at(a, x, bar, "Flow:");
		if (ui_number(u, uid("opt.flow", s->tool), gui_field_at(a, &x, bar, gui_field_w(a, "100", "%")), &fl, 1, 100, 0.5f, "%", 0))
			b->flow = fl / 100.0f;
		Rect flsl = rect_xywh(x - S(u, 6), (bar.y0 + bar.y1 - S(u, 22)) / 2, S(u, 64), S(u, 22));
		if (ui_slider(u, uid("opt.flsl", s->tool), flsl, &fl, 1, 100, 100, 0)) b->flow = fl / 100.0f;
		x = flsl.x1 + S(u, 6);
	}
	Rect ps = rect_xywh(x, (bar.y0 + bar.y1 - S(u, 26)) / 2, S(u, 26), S(u, 26));
	if (ui_icon_button(u, uid("opt.ps", s->tool), ps, "circle-dot", b->pressure_size, true))
		b->pressure_size = !b->pressure_size;
	x = ps.x1 + S(u, 10);
	float smooth = b->smoothing * 100.0f;
	x = gui_label_at(a, x, bar, "Smooth:");
	if (ui_number(u, uid("opt.smooth", s->tool), gui_field_at(a, &x, bar, gui_field_w(a, "100", "%")), &smooth, 0, 100, 0.5f, "%", 0))
		b->smoothing = smooth / 100.0f;
	ui_separator_v(u, x - S(u, 4), bar.y0 + S(u, 8), bar.y1 - S(u, 8));
	x += S(u, 8);
	static const char *syms[] = { "Off", "Mirror X", "Mirror Y", "Dual Axis", "Mandala" };
	int sm = (int)s->symmetry.mode;
	x = gui_label_at(a, x, bar, "Sym:");
	if (ui_dropdown(u, uid("opt.sym", 0), gui_field_at(a, &x, bar, S(u, 88)), syms, 5, &sm, NULL)) {
		s->symmetry.mode = (SymmetryMode)sm;
		if (s->symmetry.mandala_n < 2) s->symmetry.mandala_n = 6;
		if (s->doc && s->symmetry.cx == 0.0 && s->symmetry.cy == 0.0) { s->symmetry.cx = s->doc->w * 0.5; s->symmetry.cy = s->doc->h * 0.5; }
	}
	if (s->symmetry.mode == SYM_MANDALA) {
		float mn = (float)iclamp(s->symmetry.mandala_n ? s->symmetry.mandala_n : 6, 2, 16);
		if (ui_number(u, uid("opt.symn", 0), gui_field_at(a, &x, bar, gui_field_w(a, "16", NULL)), &mn, 2, 16, 1, NULL, 0))
			s->symmetry.mandala_n = iclamp((int)(mn + 0.5f), 2, 16);
		bool kr = s->symmetry.mandala_reflect;
		if (ui_checkbox(u, uid("opt.symk", 0), gui_field_at(a, &x, bar, S(u, 64)), "Reflect", &kr))
			s->symmetry.mandala_reflect = kr;
	}
}

static int g_brush_preset = 5;
static int g_dial_drag; /* 0=none, 1=angle, 2=roundness */

static void draw_dial_ellipse(Fb *fb, float cx, float cy, float R, float rnd, float ang_deg, Color col) {
	float rad = ang_deg * 0.0174532925f;
	float cs = cosf(rad), sn = sinf(rad);
	float px0 = 0, py0 = 0;
	for (int i = 0; i <= 48; i++) {
		float a = (float)i * (6.2831853f / 48.0f);
		float lx = cosf(a) * R, ly = sinf(a) * R * rnd;
		float sx = cx + lx * cs - ly * sn, sy = cy + lx * sn + ly * cs;
		if (i > 0) draw_line(fb, px0, py0, sx, sy, 1.3f, col);
		px0 = sx; py0 = sy;
	}
}

static void brush_dial_widget(Ui *u, Rect box, BrushSettings *b) {
	float cx = (box.x0 + box.x1) * 0.5f, cy = (box.y0 + box.y1) * 0.5f;
	float R = fmin2((float)rect_w(box), (float)rect_h(box)) * 0.43f;
	float rnd = b->roundness > 0.01f ? fclamp(b->roundness, 0.05f, 1.0f) : 1.0f;
	float rad = b->angle * 0.0174532925f;
	float cs = cosf(rad), sn = sinf(rad);

	/* Outer ring & crosshairs */
	draw_dial_ellipse(u->fb.px ? &u->fb : NULL, cx, cy, R, 1.0f, 0.0f, rgba(160, 160, 160, 110));
	draw_line(&u->fb, cx - R, cy, cx + R, cy, 1.0f, rgba(160, 160, 160, 80));
	draw_line(&u->fb, cx, cy - R, cx, cy + R, 1.0f, rgba(160, 160, 160, 80));
	if (rnd < 0.99f) draw_dial_ellipse(&u->fb, cx, cy, R, rnd, b->angle, rgb(210, 210, 210));

	/* Top & bottom roundness dots + angle perimeter handle */
	float top_x = cx - (-R * rnd) * sn, top_y = cy + (-R * rnd) * cs;
	float bot_x = cx - (R * rnd) * sn,  bot_y = cy + (R * rnd) * cs;
	float ang_x = cx + R * cs, ang_y = cy + R * sn;
	fill_circle(&u->fb, top_x, top_y, 3.8f * u->sc, rgb(225, 225, 225));
	fill_circle(&u->fb, bot_x, bot_y, 3.8f * u->sc, rgb(225, 225, 225));
	fill_circle(&u->fb, ang_x, ang_y, 4.0f * u->sc, rgb(235, 235, 235));

	uint32_t did = uid("bpop.dial", 0);
	if (u->pressed && !u->press_consumed && rect_contains(box, u->mx, u->my)) {
		u->press_consumed = true;
		u->active = did;
		float d_top = hypotf((float)u->mx - top_x, (float)u->my - top_y);
		float d_bot = hypotf((float)u->mx - bot_x, (float)u->my - bot_y);
		g_dial_drag = (d_top <= 9.0f * u->sc || d_bot <= 9.0f * u->sc) ? 2 : 1;
	}
	if (u->active == did && g_dial_drag) {
		if (u->down) {
			float dx = (float)u->mx - cx, dy = (float)u->my - cy;
			if (g_dial_drag == 1) {
				b->angle = atan2f(dy, dx) * 57.2957795f;
			} else {
				float along = fabsf(-dx * sn + dy * cs);
				b->roundness = fclamp(along / fmax2(R, 1.0f), 0.05f, 1.0f);
			}
		} else if (u->released) {
			g_dial_drag = 0;
		}
	}
}

static void draw_brush_thumb(Fb *fb, Rect r, float hd, float rnd, float ang, float scat) {
	int cx = (r.x0 + r.x1) / 2, cy = (r.y0 + r.y1) / 2;
	float rad = (float)imin(rect_w(r), rect_h(r)) * 0.36f;
	float cs = cosf(ang * 0.0174532925f), sn = sinf(ang * 0.0174532925f);
	float inv_r = 1.0f / fmax2(rnd, 0.1f);
	int y0 = imax(imax(r.y0 + 1, fb->clip.y0), 0), y1 = imin(imin(r.y1 - 1, fb->clip.y1), fb->h);
	int x0 = imax(imax(r.x0 + 1, fb->clip.x0), 0), x1 = imin(imin(r.x1 - 1, fb->clip.x1), fb->w);
	for (int y = y0; y < y1; y++) {
		for (int x = x0; x < x1; x++) {
			float dx = (float)(x - cx), dy = (float)(y - cy);
			float lx = dx * cs + dy * sn, ly = (-dx * sn + dy * cs) * inv_r;
			float d = sqrtf(lx * lx + ly * ly);
			float a = tip_coverage(d, rad, hd);
			if (scat > 0.0f && a > 0.05f) {
				uint32_t h = (uint32_t)(x * 73856093u ^ y * 19349663u);
				if ((h & 255) < (uint32_t)(scat * 32.0f)) a *= 0.25f;
			}
			if (a > 0.01f) {
				uint8_t v = (uint8_t)lroundf(fclamp(a, 0.0f, 1.0f) * 215.0f);
				Color dst = fb->px[(size_t)y * fb->w + x];
				uint8_t r0 = (uint8_t)imin(255, ((dst >> 16) & 255) + v);
				uint8_t g0 = (uint8_t)imin(255, ((dst >> 8) & 255) + v);
				uint8_t b0 = (uint8_t)imin(255, (dst & 255) + v);
				fb->px[(size_t)y * fb->w + x] = rgb(r0, g0, b0);
			}
		}
	}
}

static void brush_presets_grid(Ui *u, Rect pop, int y, BrushSettings *b) {
	int pw = rect_w(pop), pad = S(u, 8);
	Rect hdr = rect_make(pop.x0 + pad, y, pop.x1 - pad, y + S(u, 22));
	fill_rrect(&u->fb, hdr, u->t.radius_sm, u->t.field);
	ui_icon(u, "folder", hdr.x0 + S(u, 12), (hdr.y0 + hdr.y1) / 2, S(u, 13), u->t.text_dim);
	draw_text(&u->fb, rect_make(hdr.x0 + S(u, 24), hdr.y0, hdr.x1 - S(u, 20), hdr.y1), "Default", FONT_SMALL, u->t.text, ALIGN_LEFT);
	ui_icon(u, "chevron-down", hdr.x1 - S(u, 10), (hdr.y0 + hdr.y1) / 2, S(u, 11), u->t.text_dim);
	y = hdr.y1 + S(u, 6);

	static const struct { const char *lbl; float sz, hd, sp, rnd, ang, scat; bool psz; } PR[14] = {
		{ "--",  32, 0.00f, 0.12f, 1.00f,   0, 0.0f, false },
		{ "--",  32, 1.00f, 0.12f, 1.00f,   0, 0.0f, false },
		{ "12",  12, 1.00f, 0.12f, 1.00f,   0, 0.0f, false },
		{ "24",  24, 1.00f, 0.12f, 1.00f,   0, 0.0f, false },
		{ "12",  12, 0.00f, 0.12f, 1.00f,   0, 0.0f, false },
		{ "24",  24, 0.00f, 0.12f, 1.00f,   0, 0.0f, false },
		{ "76",  76, 0.45f, 0.18f, 0.80f,  25, 0.4f, false },
		{ "80",  80, 0.70f, 0.35f, 0.45f, -35, 1.2f, false },
		{ "105",105, 0.75f, 0.40f, 0.45f,  45, 1.5f, false },
		{ "87",  87, 0.85f, 0.15f, 0.25f,  90, 0.2f, false },
		{ "99",  99, 0.80f, 0.15f, 0.20f,  85, 0.4f, false },
		{ "100",100, 0.75f, 0.18f, 0.22f,  95, 0.3f, false },
		{ "87",  87, 0.85f, 0.15f, 0.25f,  88, 0.1f, false },
		{ "20",  20, 1.00f, 0.10f, 1.00f,   0, 0.0f, true  },
	};
	int cols = 7, cw = (pw - pad * 2 - S(u, 4) * (cols - 1)) / cols, ch = S(u, 44);
	for (int i = 0; i < 14; i++) {
		int col = i % cols, row = i / cols;
		Rect cr = rect_xywh(pop.x0 + pad + col * (cw + S(u, 4)), y + row * (ch + S(u, 4)), cw, ch);
		bool hov = ui_hover(u, cr), sel = (g_brush_preset == i);
		if (sel || hov) fill_rrect(&u->fb, cr, u->t.radius_sm, sel ? rgba(255, 160, 80, 35) : u->t.hover);
		if (sel) stroke_rrect(&u->fb, cr, u->t.radius_sm, 1.5f, rgb(235, 145, 70));
		Rect tr = rect_make(cr.x0, cr.y0, cr.x1, cr.y1 - S(u, 13));
		draw_brush_thumb(&u->fb, tr, PR[i].hd, PR[i].rnd, PR[i].ang, PR[i].scat);
		draw_text(&u->fb, rect_make(cr.x0, cr.y1 - S(u, 13), cr.x1, cr.y1), PR[i].lbl, FONT_SMALL, u->t.text_dim, ALIGN_CENTER);
		if (hov && u->pressed && !u->press_consumed) {
			u->press_consumed = true;
			g_brush_preset = i;
			b->size = PR[i].sz;
			b->hardness = PR[i].hd;
			b->spacing = PR[i].sp;
			b->roundness = PR[i].rnd;
			b->angle = PR[i].ang;
			b->scatter = PR[i].scat;
			b->pressure_size = PR[i].psz;
		}
	}
}

static Rect brush_pop_rect(Ui *u) {
	int pw = S(u, 336), ph = S(u, 366);
	int px = iclamp(g_brush_anchor.x0, S(u, 4), u->fb.w - pw - S(u, 4));
	int py = g_brush_anchor.y1 + S(u, 4);
	return rect_xywh(px, py, pw, ph);
}

static void brush_dyn_row(Ui *u, uint32_t id, int x, int y, int w, const char *lbl, float *v, float max_v, const char *suf) {
	int lw = S(u, 88), nw = S(u, 52), sw = w - lw - nw - S(u, 6);
	draw_text(&u->fb, rect_xywh(x, y, lw, S(u, 20)), lbl, FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
	float pct = (*v) * (max_v == 100.0f ? 100.0f : 1.0f);
	if (ui_slider(u, id, rect_xywh(x + lw, y, sw, S(u, 20)), &pct, 0.0f, max_v, 0.0f, 0))
		*v = pct / (max_v == 100.0f ? 100.0f : 1.0f);
	if (ui_number(u, id + 50, rect_xywh(x + lw + sw + S(u, 6), y, nw, S(u, 20)), &pct, 0.0f, max_v, max_v * 0.01f, suf, 0))
		*v = pct / (max_v == 100.0f ? 100.0f : 1.0f);
}

bool gui_opts_paint_popover_open(App *a) {
	return g_brush_pop && a->s.tool != TOOL_FEATHER_ERASER && active_brush_for_bar(a);
}

bool gui_opts_paint_popover_at(App *a, int x, int y) {
	return gui_opts_paint_popover_open(a) && rect_contains(brush_pop_rect(&a->ui), x, y);
}

void gui_opts_paint_overlay(App *a) {
	if (!g_brush_pop) return;
	BrushSettings *b = active_brush_for_bar(a);
	if (!b || a->s.tool == TOOL_FEATHER_ERASER) { g_brush_pop = false; return; }
	Ui *u = &a->ui;
	Rect pop = brush_pop_rect(u);
	if (ui_key(u, VK_ESCAPE) || (u->pressed && !u->press_consumed && !rect_contains(pop, u->mx, u->my) && !rect_contains(g_brush_anchor, u->mx, u->my))) {
		g_brush_pop = false;
		return;
	}
	fill_rrect(&u->fb, rect_make(pop.x0 + S(u, 2), pop.y0 + S(u, 4), pop.x1 + S(u, 2), pop.y1 + S(u, 5)), u->t.radius, rgba(0, 0, 0, 96));
	fill_rrect(&u->fb, pop, u->t.radius, u->t.card);
	stroke_rrect(&u->fb, pop, u->t.radius, fmax2(1.0f, u->sc), u->t.field_border);

	int pad = S(u, 10), dial_s = S(u, 92);
	Rect dial_r = rect_xywh(pop.x0 + pad, pop.y0 + pad, dial_s, dial_s);
	brush_dial_widget(u, dial_r, b);

	int rx = dial_r.x1 + S(u, 12), rw = pop.x1 - pad - rx, y = pop.y0 + pad;
	draw_text(&u->fb, rect_xywh(rx, y, S(u, 64), S(u, 22)), "Size:", FONT_BODY, u->t.text, ALIGN_LEFT);
	ui_number(u, uid("bpop.szn", 0), rect_xywh(pop.x1 - pad - S(u, 66), y, S(u, 66), S(u, 22)), &b->size, 1, 5000, 0.5f, "px", 0);
	y += S(u, 24);
	ui_slider(u, uid("bpop.sz", 0), rect_xywh(rx, y, rw, S(u, 18)), &b->size, 1.0f, 2000.0f, 20.0f, 0);
	y += S(u, 24);

	if (a->s.tool != TOOL_PENCIL) {
		float h = b->hardness * 100.0f;
		draw_text(&u->fb, rect_xywh(rx, y, S(u, 74), S(u, 22)), "Hardness:", FONT_BODY, u->t.text, ALIGN_LEFT);
		if (ui_number(u, uid("bpop.hdn", 0), rect_xywh(pop.x1 - pad - S(u, 66), y, S(u, 66), S(u, 22)), &h, 0, 100, 0.5f, "%", 0))
			b->hardness = h / 100.0f;
		y += S(u, 24);
		if (ui_slider(u, uid("bpop.hd", 0), rect_xywh(rx, y, rw, S(u, 18)), &h, 0.0f, 100.0f, 80.0f, 0))
			b->hardness = h / 100.0f;
	}

	brush_presets_grid(u, pop, dial_r.y1 + S(u, 12), b);
	int dy = dial_r.y1 + S(u, 148), dw = rect_w(pop) - pad * 2;
	brush_dyn_row(u, uid("bpop.sj", 0), pop.x0 + pad, dy, dw, "Size Jitter:", &b->size_jitter, 100.0f, "%");
	brush_dyn_row(u, uid("bpop.oj", 0), pop.x0 + pad, dy + S(u, 22), dw, "Opacity Jitter:", &b->opacity_jitter, 100.0f, "%");
	brush_dyn_row(u, uid("bpop.fj", 0), pop.x0 + pad, dy + S(u, 44), dw, "Flow Jitter:", &b->flow_jitter, 100.0f, "%");
	brush_dyn_row(u, uid("bpop.aj", 0), pop.x0 + pad, dy + S(u, 66), dw, "Angle Jitter:", &b->angle_jitter, 100.0f, "%");
	ui_checkbox(u, uid("bpop.tilt", 0), rect_xywh(pop.x0 + pad, dy + S(u, 90), S(u, 92), S(u, 20)), "Pen Tilt", &b->tilt_angle);
	ui_checkbox(u, uid("bpop.rot", 0), rect_xywh(pop.x0 + pad + S(u, 100), dy + S(u, 90), S(u, 100), S(u, 20)), "Rotation", &b->rot_angle);
	ui_checkbox(u, uid("bpop.pflow", 0), rect_xywh(pop.x0 + pad + S(u, 208), dy + S(u, 90), S(u, 110), S(u, 20)), "Flow Press.", &b->pressure_flow);
	if (rect_contains(pop, u->mx, u->my) && u->pressed) u->press_consumed = true;
}
