/* The History panel body: the document's states, the current one highlighted, wheel to scroll. */
#define PC_MEM_TAG MEM_UI
#include "app.h"

static int g_hist_scroll;

void gui_panel_history(App *a, Rect body) {
	if (cphoto_env_on("CPHOTO_PANELS_REAL")) { gui_panels_real_history(a, body); return; }
	Ui *u = &a->ui;
	Session *s = &a->s;
	if (!s->doc) return;
	int rh = S(u, 24);
	int visible = imax(1, rect_h(body) / rh);
	/* keep the current state in view */
	if (s->hist_pos < g_hist_scroll) g_hist_scroll = s->hist_pos;
	if (s->hist_pos >= g_hist_scroll + visible) g_hist_scroll = s->hist_pos - visible + 1;
	if (ui_hover(u, body) && u->wheel != 0) {
		g_hist_scroll -= u->wheel > 0 ? 2 : -2;
		u->wheel = 0;
	}
	g_hist_scroll = iclamp(g_hist_scroll, 0, imax(0, s->nhist - visible));
	fb_set_clip(&u->fb, body);
	for (int i = g_hist_scroll; i < s->nhist && i < g_hist_scroll + visible + 1; i++) {
		Rect row = rect_xywh(body.x0, body.y0 + (i - g_hist_scroll) * rh, rect_w(body), rh);
		bool cur = i == s->hist_pos;
		if (cur) fill_rect(&u->fb, row, u->t.row_selected);
		else if (ui_hover(u, row)) fill_rect(&u->fb, row, u->t.hover);
		Color tc = i > s->hist_pos ? u->t.text_faint : u->t.text;
		if (i == 0) ui_icon(u, "image", row.x0 + S(u, 16), (row.y0 + row.y1) / 2, S(u, 14), tc);
		draw_text(&u->fb, rect_make(row.x0 + S(u, 32), row.y0, row.x1 - S(u, 8), row.y1),
			i == 0 ? (s->doc->name) : s->hist[i].label, FONT_BODY, tc, ALIGN_LEFT);
		if (ui_clicked(u, uid("hist", i), row)) history_jump(s, i);
	}
	fb_reset_clip(&u->fb);
}
