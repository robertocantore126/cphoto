/* The status bar (panels/status_bar.rs), the document tab (titlebar.rs) and the start screen. */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include "trace/trace.h"
#include <stdio.h>

#define TO_DOC_X app_to_doc_x
#define TO_DOC_Y app_to_doc_y

void gui_status_bar(App *a, Rect r) {
	{ gui_status_bar_real(a, r); return; }
	Ui *u = &a->ui;
	Session *s = &a->s;
	fill_rect(&u->fb, r, u->t.chrome);
	fill_rect(&u->fb, rect_make(r.x0, r.y0, r.x1, r.y0 + imax(1, S(u, 1))), u->t.separator);
	/* the background jobs' progress takes the right end, as jobs_ui::status_progress does */
	int jobs_w = S(u, 130);
	Rect jobs = rect_make(r.x1 - jobs_w, r.y0, r.x1 - S(u, 8), r.y1);
	Rect tb = rect_xywh(jobs.x0 - S(u, 80), (r.y0 + r.y1 - S(u, 18)) / 2, S(u, 74), S(u, 18));
	if (ui_text_button(u, uid("st.tracejson", 0), tb, "Trace JSON", trace_capture_active(), true))
		app_download_trace_json(a);
	ui_disabled_push(u, true);
	draw_text(&u->fb, rect_make(jobs.x0, jobs.y0, jobs.x1 - S(u, 70), jobs.y1), "No jobs", FONT_SMALL, u->t.text_faint, ALIGN_RIGHT);
	ui_text_button(u, uid("st.cancel", 0), rect_xywh(jobs.x1 - S(u, 62), (jobs.y0 + jobs.y1 - S(u, 18)) / 2, S(u, 62), S(u, 18)),
		"Cancel", false, true);
	ui_disabled_pop(u);
	if (!s->doc) {
		draw_text(&u->fb, rect_make(r.x0 + S(u, 12), r.y0, r.x1 - jobs_w, r.y1), s->status, FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
		return;
	}
	int x = r.x0 + S(u, 8);
	float zp = (float)(a->zoom * 100);
	Rect zf = rect_xywh(x, r.y0 + S(u, 2), S(u, 64), rect_h(r) - S(u, 4));
	if (ui_number(u, uid("st.zoom", 0), zf, &zp, 1, 6400, 0.5f, "%", 1) == 2)
		app_zoom_at(a, zp / 100.0, (a->canvas_r.x0 + a->canvas_r.x1) / 2, (a->canvas_r.y0 + a->canvas_r.y1) / 2, true);
	x = zf.x1 + S(u, 14);
	char buf[300];
	snprintf(buf, sizeof buf, "%s \xC2\xB7 %s", mode_name(s->doc->mode), sample_name(s->doc->depth));
	int w = text_width(FONT_SMALL, buf);
	draw_text(&u->fb, rect_make(x, r.y0, x + w + 4, r.y1), buf, FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
	x += w + S(u, 20);
	snprintf(buf, sizeof buf, "%d \xC3\x97 %d px", s->doc->w, s->doc->h);
	w = text_width(FONT_SMALL, buf);
	draw_text(&u->fb, rect_make(x, r.y0, x + w + 4, r.y1), buf, FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
	x += w + S(u, 20);
	snprintf(buf, sizeof buf, "%d layer%s", s->doc->nlayers, s->doc->nlayers == 1 ? "" : "s");
	w = text_width(FONT_SMALL, buf);
	draw_text(&u->fb, rect_make(x, r.y0, x + w + 4, r.y1), buf, FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
	x += w + S(u, 20);
	if (rect_contains(a->canvas_r, u->mx, u->my)) {
		snprintf(buf, sizeof buf, "X %d  Y %d", (int)floor(TO_DOC_X(a, u->mx + 0.5)), (int)floor(TO_DOC_Y(a, u->my + 0.5)));
		w = text_width(FONT_SMALL, buf);
		draw_text(&u->fb, rect_make(x, r.y0, x + w + 4, r.y1), buf, FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
		x += w + S(u, 20);
	}
	draw_text(&u->fb, rect_make(x, r.y0, jobs.x0 - S(u, 8), r.y1), s->status, FONT_SMALL, u->t.text_faint, ALIGN_LEFT);
	if (a->hud) { /* the frame time is the tracer's readout, shown only with the HUD (F12) */
		snprintf(buf, sizeof buf, "frame %.1f ms", a->frame_ms);
		draw_text(&u->fb, rect_make(jobs.x0 - S(u, 110), r.y0, jobs.x0, r.y1), buf, FONT_SMALL, u->t.text_faint, ALIGN_RIGHT);
	}
}

void gui_doc_tab(App *a, Rect r) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	/* 1:1 reference: the tab strip is dark and only the tab chip is light */
	fill_rect(&u->fb, r, u->t.tab_strip);
	if (!s->doc) return;
	const Layer *l = doc_active(s->doc);
	char t[400];
	snprintf(t, sizeof t, "%s @ %.3g%% (%s, %s/%d)%s", s->doc->name, a->zoom * 100, l ? l->name : "",
		s->doc->mode == MODE_RGB ? "RGB" : mode_name(s->doc->mode),
		s->doc->depth == SAMPLE_U8 ? 8 : s->doc->depth == SAMPLE_U16 ? 16 : 32, s->modified ? "*" : "");
	int w = imin(text_width(FONT_BODY, t) + S(u, 46), rect_w(r));
	Rect tab = rect_make(r.x0, r.y0, r.x0 + w, r.y1);
	fill_rect(&u->fb, tab, u->t.chrome);
	Rect x = rect_xywh(tab.x1 - S(u, 24), tab.y0 + (rect_h(tab) - S(u, 18)) / 2, S(u, 18), S(u, 18));
	if (ui_icon_button(u, uid("tab.close", 0), x, "x", false, true)) app_command(a, "file.close");
	ui_tip(u, ui_hover(u, x), uid("tab.close", 0), x, "Close (Ctrl+W)");
	draw_text(&u->fb, rect_make(tab.x0 + S(u, 10), tab.y0, x.x0 - S(u, 4), tab.y1), t, FONT_BODY, u->t.text, ALIGN_LEFT);
}

void gui_start_screen(App *a, Rect r) {
	Ui *u = &a->ui;
	fill_rect(&u->fb, r, u->t.canvas);
	int cx = (r.x0 + r.x1) / 2, cy = (r.y0 + r.y1) / 2;
	draw_text(&u->fb, rect_make(r.x0, cy - S(u, 90), r.x1, cy - S(u, 56)), "cphoto", FONT_HEADING, u->t.text, ALIGN_CENTER);
	draw_text(&u->fb, rect_make(r.x0, cy - S(u, 58), r.x1, cy - S(u, 36)), "A port of PhotoCraft's engine and workspace to C",
		FONT_BODY, u->t.text_faint, ALIGN_CENTER);
	int bw = S(u, 140), bh = S(u, 32);
	if (ui_text_button(u, uid("start.new", 0), rect_xywh(cx - bw - S(u, 6), cy - S(u, 10), bw, bh), "New file", true, true))
		app_command(a, "file.new");
	if (ui_text_button(u, uid("start.open", 0), rect_xywh(cx + S(u, 6), cy - S(u, 10), bw, bh), "Open", false, true))
		app_command(a, "file.open");
	draw_text(&u->fb, rect_make(r.x0, cy + S(u, 34), r.x1, cy + S(u, 56)), "or drop an image here", FONT_SMALL, u->t.text_faint, ALIGN_CENTER);
	app_files_draw_recent(a, r);
}
