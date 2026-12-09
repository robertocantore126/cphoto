/* The Color panel body: foreground/background chips, the saturation/value square with its hue
 * strip, the markers and the hex/RGB readout. The group's tabs live in gui_dock.c. */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include "gui_dialog.h"
#include <stdio.h>

static void sync_hsv(App *a) {
	float *c = a->color_target == 0 ? a->s.fg : a->s.bg;
	float rgbv[3];
	hsv_to_rgb(a->hsv, rgbv);
	if (fabsf(rgbv[0] - c[0]) > 1e-3f || fabsf(rgbv[1] - c[1]) > 1e-3f || fabsf(rgbv[2] - c[2]) > 1e-3f) {
		float h = a->hsv[0];
		rgb_to_hsv(c, a->hsv);
		if (a->hsv[1] <= 0 || a->hsv[2] <= 0) a->hsv[0] = h; /* keep the hue on greys */
	}
}

void gui_panel_color(App *a, Rect body) {
	Ui *u = &a->ui;
	if (!a->hsv_drag) sync_hsv(a);
	int pad = S(u, 10);
	float *c = a->color_target == 0 ? a->s.fg : a->s.bg;
	int cs = S(u, 24);
	Rect bgc = rect_xywh(body.x0 + pad + S(u, 12), body.y0 + pad + S(u, 12), cs, cs);
	Rect fgc = rect_xywh(body.x0 + pad, body.y0 + pad, cs, cs);
	fill_rect(&u->fb, bgc, color_f(a->s.bg));
	stroke_rrect(&u->fb, bgc, 0, 1, a->color_target == 1 ? u->t.text : u->t.field_border);
	fill_rect(&u->fb, fgc, color_f(a->s.fg));
	stroke_rrect(&u->fb, fgc, 0, 1, a->color_target == 0 ? u->t.text : u->t.field_border);
	if (ui_clicked(u, uid("cp.fg", 0), fgc)) a->color_target = 0;
	else if (ui_clicked(u, uid("cp.bg", 0), bgc)) a->color_target = 1;
	if (u->pressed && !u->press_consumed && ui_hover(u, fgc)) app_open_color_dialog(a, 0);
	else if (u->pressed && !u->press_consumed && ui_hover(u, bgc)) app_open_color_dialog(a, 1);
	int sx0 = bgc.x1 + S(u, 14), hue_w = S(u, 14);
	Rect sq = rect_make(sx0, body.y0 + pad, body.x1 - pad - hue_w - S(u, 8), body.y1 - pad - S(u, 30));
	Rect hue = rect_make(sq.x1 + S(u, 8), sq.y0, sq.x1 + S(u, 8) + hue_w, sq.y1);
	if (rect_w(sq) < 10 || rect_h(sq) < 10) return;
	static uint32_t *sv_cache = NULL;
	static int sv_w = 0, sv_h = 0;
	static float sv_hue = -1.0f;
	int sw = rect_w(sq), sh = rect_h(sq);
	if (!sv_cache || sv_w != sw || sv_h != sh || sv_hue != a->hsv[0]) {
		if (sv_w != sw || sv_h != sh) { xfree(sv_cache); sv_cache = xmalloc((size_t)sw * sh * sizeof(uint32_t)); sv_w = sw; sv_h = sh; }
		sv_hue = a->hsv[0];
		float base[3], hh[3] = { a->hsv[0], 1, 1 };
		hsv_to_rgb(hh, base);
		for (int y = 0; y < sh; y++) {
			float v = 1.0f - (float)y / (sh - 1);
			uint32_t *row = sv_cache + (size_t)y * sw;
			for (int x = 0; x < sw; x++) {
				float sat = (float)x / (sw - 1);
				float rr = v * (1 - sat + sat * base[0]), gg = v * (1 - sat + sat * base[1]), bb = v * (1 - sat + sat * base[2]);
				row[x] = rgb((int)(rr * 255 + 0.5f), (int)(gg * 255 + 0.5f), (int)(bb * 255 + 0.5f));
			}
		}
	}
	for (int y = 0; y < sh; y++)
		memcpy(u->fb.px + (size_t)(sq.y0 + y) * u->fb.w + sq.x0, sv_cache + (size_t)y * sw, (size_t)sw * sizeof(uint32_t));
	for (int y = hue.y0; y < hue.y1; y++) {
		float hv[3] = { 1.0f - (float)(y - hue.y0) / rect_h(hue), 1, 1 }, cc[3];
		hsv_to_rgb(hv, cc);
		fill_rect(&u->fb, rect_make(hue.x0, y, hue.x1, y + 1), rgb((int)(cc[0] * 255), (int)(cc[1] * 255), (int)(cc[2] * 255)));
	}
	float mx = sq.x0 + a->hsv[1] * (rect_w(sq) - 1), my = sq.y0 + (1 - a->hsv[2]) * (rect_h(sq) - 1);
	stroke_circle(&u->fb, mx, my, 5 * u->sc, 1.5f, rgb(0, 0, 0));
	stroke_circle(&u->fb, mx, my, 4 * u->sc, 1.2f, rgb(255, 255, 255));
	int hy = hue.y0 + (int)((1 - a->hsv[0]) * rect_h(hue));
	fill_rect(&u->fb, rect_make(hue.x0 - S(u, 2), hy - 1, hue.x1 + S(u, 2), hy + 1), rgb(255, 255, 255));
	uint32_t sq_id = uid("cp.sq", 0), hue_id = uid("cp.hue", 0);
	if (u->pressed && !u->press_consumed && ui_hover(u, sq)) u->active = sq_id;
	if (u->pressed && !u->press_consumed && ui_hover(u, hue)) u->active = hue_id;
	a->hsv_drag = false;
	if (u->down && (u->active == sq_id || u->active == hue_id)) {
		if (u->active == sq_id) {
			a->hsv[1] = fclamp((float)(u->mx - sq.x0) / (rect_w(sq) - 1), 0, 1);
			a->hsv[2] = 1 - fclamp((float)(u->my - sq.y0) / (rect_h(sq) - 1), 0, 1);
		} else {
			a->hsv[0] = fclamp(1 - (float)(u->my - hue.y0) / rect_h(hue), 0, 0.9999f);
		}
		hsv_to_rgb(a->hsv, c);
		c[3] = 1;
		a->hsv_drag = true;
	}
	char hex[16];
	snprintf(hex, sizeof hex, "#%02X%02X%02X", (int)(c[0] * 255 + 0.5f), (int)(c[1] * 255 + 0.5f), (int)(c[2] * 255 + 0.5f));
	Rect hr = rect_make(sq.x0, sq.y1 + S(u, 6), sq.x0 + S(u, 90), sq.y1 + S(u, 28));
	fill_rrect(&u->fb, hr, u->t.radius_sm, u->t.field);
	draw_text(&u->fb, rect_make(hr.x0 + S(u, 8), hr.y0, hr.x1, hr.y1), hex, FONT_BODY, u->t.text, ALIGN_LEFT);
	char rgbtxt[48];
	snprintf(rgbtxt, sizeof rgbtxt, "R %d  G %d  B %d", (int)(c[0] * 255 + 0.5f), (int)(c[1] * 255 + 0.5f), (int)(c[2] * 255 + 0.5f));
	draw_text(&u->fb, rect_make(hr.x1 + S(u, 10), hr.y0, body.x1 - pad, hr.y1), rgbtxt, FONT_SMALL, u->t.text_faint, ALIGN_LEFT);
}
