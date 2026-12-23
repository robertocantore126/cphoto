/* Status bar metrics (Dimensions / Document Sizes / Scratch Sizes), active job progress +
 * Cancel button, and non-blocking bottom-right canvas toast cards (UX7, CPHOTO_STATUS_JOBS). */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include "spill.h"
#include "raster_defer.h"
#include "trace/trace.h"
#include <stdio.h>
#include <math.h>

static void fmt_bytes(char *out, size_t cap, int64_t b) {
	double v = (double)b;
	if (v >= 1073741824.0) snprintf(out, cap, "%.1fG", v / 1073741824.0);
	else if (v >= 1048576.0) snprintf(out, cap, "%.1fM", v / 1048576.0);
	else snprintf(out, cap, "%.1fK", v / 1024.0);
}

static void doc_sizes(const Document *d, int64_t *flat_out, int64_t *layered_out) {
	int bpc = d->depth == SAMPLE_F32 ? 4 : d->depth == SAMPLE_U16 ? 2 : 1;
	int ch = d->mode == MODE_GRAYSCALE ? 1 : 3;
	int64_t flat = (int64_t)d->w * d->h * ch * bpc;
	int64_t layered = 0;
	for (int i = 0; i < d->nlayers; i++) {
		if (d->layers[i]->kind != LAYER_RASTER) continue;
		Rect r = rect_isect(surface_tile_bounds(&d->layers[i]->pixels), doc_bounds(d));
		layered += (int64_t)rect_w(r) * rect_h(r) * (ch + 1) * bpc;
	}
	*flat_out = flat;
	*layered_out = layered > flat ? layered : flat;
}

static void draw_job_strip(App *a, Rect jobs) {
	Ui *u = &a->ui;
	if (!a->job_active) {
		/* the memory line is tracer output: with the HUD (F12) only, never in the shipping chrome */
		if (!a->hud) return;
		SpillStats ss;
		spill_stats(&ss);
		/* label and value apart: the labels stay in the string cache, the values never enter it */
		static const char *names[3] = { "RAM", "Cache", "Disk" };
		const int64_t vals[3] = { ss.resident + ss.packed_bytes, (int64_t)a->s.cache.tree.bytes, ss.scratch_used };
		Color c = (ss.paused || ss.failed) ? rgb(250, 120, 100) : u->t.text_dim;
		int x = jobs.x1 - S(u, 4);
		for (int i = 2; i >= 0; i--) {
			char vb[24];
			fmt_bytes(vb, sizeof vb, vals[i]);
			int vw = text_width(FONT_SMALL, vb), nw = text_width(FONT_SMALL, names[i]);
			draw_text(&u->fb, rect_make(x - vw, jobs.y0, x, jobs.y1), vb, FONT_SMALL, c, ALIGN_LEFT);
			x -= vw + S(u, 4);
			draw_text(&u->fb, rect_make(x - nw, jobs.y0, x, jobs.y1), names[i], FONT_SMALL, c, ALIGN_LEFT);
			x -= nw + S(u, 8);
		}
		return;
	}
	Rect bar = rect_xywh(jobs.x0 + S(u, 4), (jobs.y0 + jobs.y1 - S(u, 10)) / 2, rect_w(jobs) - S(u, 70), S(u, 10));
	fill_rrect(&u->fb, bar, u->t.radius_sm, u->t.field);
	int pw = (int)(fclamp(a->job_progress, 0.0f, 1.0f) * rect_w(bar));
	if (pw > 0) fill_rrect(&u->fb, rect_make(bar.x0, bar.y0, bar.x0 + pw, bar.y1), u->t.radius_sm, u->t.accent);
	stroke_rrect(&u->fb, bar, u->t.radius_sm, 1, u->t.field_border);
	Rect cb = rect_xywh(jobs.x1 - S(u, 60), (jobs.y0 + jobs.y1 - S(u, 18)) / 2, S(u, 58), S(u, 18));
	if (ui_text_button(u, uid("st.cancel", 0), cb, "Cancel", false, true)) a->job_cancel_req = true;
}

void gui_status_bar_real(App *a, Rect r) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	fill_rect(&u->fb, r, u->t.chrome);
	fill_rect(&u->fb, rect_make(r.x0, r.y0, r.x1, r.y0 + imax(1, S(u, 1))), u->t.separator);
	int right_end = r.x1 - S(u, 8);
	if (a->job_active || a->hud) {
		int jobs_w = S(u, a->hud ? 250 : 190);
		Rect jobs = rect_make(r.x1 - jobs_w, r.y0, r.x1 - S(u, 8), r.y1);
		draw_job_strip(a, jobs);
		right_end = jobs.x0 - S(u, 8);
		if (a->hud) { /* the trace export is tracer UI (F12), not part of the status bar */
			Rect tb = rect_xywh(jobs.x0 - S(u, 80), (r.y0 + r.y1 - S(u, 18)) / 2, S(u, 74), S(u, 18));
			if (ui_text_button(u, uid("st.tracejson", 0), tb, "Trace JSON", trace_capture_active(), true))
				app_download_trace_json(a);
			right_end = tb.x0 - S(u, 8);
		}
	}
	if (!a->job_active && defer_whole_busy()) { /* the last command goes on in the background: app_tick draws this again when it ends */
		static const char *text = "Computing\xE2\x80\xA6";
		int w = text_width(FONT_SMALL, text) + S(u, 12);
		draw_text(&u->fb, rect_make(right_end - w, r.y0, right_end, r.y1), text, FONT_SMALL, u->t.text, ALIGN_RIGHT);
		right_end -= w + S(u, 8);
	}
	if (!s->doc) {
		draw_text(&u->fb, rect_make(r.x0 + S(u, 12), r.y0, right_end, r.y1), s->status, FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
		return;
	}
	int x = r.x0 + S(u, 8);
	float zp = (float)(a->zoom * 100.0);
	Rect zf = rect_xywh(x, r.y0 + S(u, 2), S(u, 64), rect_h(r) - S(u, 4));
	if (ui_number(u, uid("st.zoom", 0), zf, &zp, 1.0f, 6400.0f, 0.5f, "%", 1) == 2)
		app_zoom_at(a, zp / 100.0, (a->canvas_r.x0 + a->canvas_r.x1) / 2, (a->canvas_r.y0 + a->canvas_r.y1) / 2, true);
	ui_tip(u, ui_hover(u, zf), uid("st.zoom", 0), zf, "Zoom — drag, scroll, or click to type");
	x = zf.x1 + S(u, 14);
	char buf[160];
	if (a->status_mode == 1) {
		int64_t f = 0, l = 0; char bf[24], bl[24];
		doc_sizes(s->doc, &f, &l);
		fmt_bytes(bf, sizeof bf, f);
		fmt_bytes(bl, sizeof bl, l);
		snprintf(buf, sizeof buf, "Doc: %s/%s", bf, bl);
	} else if (a->status_mode == 2) {
		SpillStats ss;
		spill_stats(&ss);
		char br[24], bc[24], bp[24], bd[24];
		fmt_bytes(br, sizeof br, ss.resident + ss.packed_bytes);
		fmt_bytes(bc, sizeof bc, (int64_t)a->s.cache.tree.bytes);
		fmt_bytes(bp, sizeof bp, ss.peak_resident);
		fmt_bytes(bd, sizeof bd, ss.scratch_used);
		snprintf(buf, sizeof buf, "Scratch: %s (cache %s, peak %s, disk %s)", br, bc, bp, bd);
	} else {
		snprintf(buf, sizeof buf, "%d \xC3\x97 %d px \xC2\xB7 %s \xC2\xB7 %s \xC2\xB7 %d layer%s",
			s->doc->w, s->doc->h, mode_name(s->doc->mode), sample_name(s->doc->depth),
			s->doc->nlayers, s->doc->nlayers == 1 ? "" : "s");
	}
	int w = text_width(FONT_SMALL, buf);
	Rect mr = rect_make(x, r.y0, x + w + S(u, 12), r.y1);
	draw_text(&u->fb, mr, buf, FONT_SMALL, ui_hover(u, mr) ? u->t.text : u->t.text_dim, ALIGN_LEFT);
	ui_tip(u, ui_hover(u, mr), uid("st.mode", 0), mr, "Click to cycle: Dimensions / Doc Size / Scratch");
	if (ui_clicked(u, uid("st.mode", 0), mr)) a->status_mode = (a->status_mode + 1) % 3;
	x = mr.x1 + S(u, 14);
	if (rect_contains(a->canvas_r, u->mx, u->my)) {
		double fdx, fdy;
		app_scr_to_doc(a, u->mx + 0.5, u->my + 0.5, &fdx, &fdy);
		snprintf(buf, sizeof buf, "X %d  Y %d", (int)floor(fdx), (int)floor(fdy));
		w = text_width(FONT_SMALL, buf);
		draw_text(&u->fb, rect_make(x, r.y0, x + w + 4, r.y1), buf, FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
		x += w + S(u, 16);
	}
	draw_text(&u->fb, rect_make(x, r.y0, right_end, r.y1), a->job_active ? a->job_label : s->status, FONT_SMALL, u->t.text_faint, ALIGN_LEFT);
}

void app_post_toast(App *a, const char *title, const char *body, bool error) {
	if (!a) return;
	for (int i = 0; i < 3; i++) {
		if (!a->toasts[i].active) {
			AppToast *t = &a->toasts[i];
			snprintf(t->title, sizeof t->title, "%s", title ? title : "Notice");
			snprintf(t->body, sizeof t->body, "%s", body ? body : "");
			t->shown_ms = 0.0;
			t->error = error;
			t->active = true;
			return;
		}
	}
	a->toasts[0] = a->toasts[1];
	a->toasts[1] = a->toasts[2];
	AppToast *t = &a->toasts[2];
	snprintf(t->title, sizeof t->title, "%s", title ? title : "Notice");
	snprintf(t->body, sizeof t->body, "%s", body ? body : "");
	t->shown_ms = 0.0;
	t->error = error;
	t->active = true;
}

void app_draw_toasts(App *a) {
	Ui *u = &a->ui;
	double tnow = now_ms();
	int tw = S(u, 280), th = S(u, 52), gap = S(u, 8);
	int y = a->canvas_r.y1 - S(u, 12);
	for (int i = 2; i >= 0; i--) {
		AppToast *t = &a->toasts[i];
		if (!t->active) continue;
		if (t->shown_ms <= 0.0) t->shown_ms = tnow;
		Rect card = rect_make(a->canvas_r.x1 - S(u, 12) - tw, y - th, a->canvas_r.x1 - S(u, 12), y);
		if (ui_hover(u, card)) t->shown_ms = tnow;
		if (tnow - t->shown_ms > 5000.0) { t->active = false; continue; }
		fill_rrect(&u->fb, card, u->t.radius, rgba(32, 34, 38, 235));
		stroke_rrect(&u->fb, card, u->t.radius, 1, t->error ? rgb(225, 95, 80) : u->t.card_border);
		ui_icon(u, t->error ? "triangle-alert" : "info", card.x0 + S(u, 16), card.y0 + S(u, 16), S(u, 14),
			t->error ? rgb(240, 110, 90) : u->t.accent);
		draw_text(&u->fb, rect_make(card.x0 + S(u, 30), card.y0 + S(u, 6), card.x1 - S(u, 26), card.y0 + S(u, 24)),
			t->title, FONT_BODY, u->t.text, ALIGN_LEFT);
		draw_text(&u->fb, rect_make(card.x0 + S(u, 12), card.y0 + S(u, 24), card.x1 - S(u, 10), card.y1 - S(u, 6)),
			t->body, FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
		Rect xb = rect_xywh(card.x1 - S(u, 22), card.y0 + S(u, 4), S(u, 18), S(u, 18));
		if (ui_icon_button(u, uid("toast.x", i), xb, "x", false, true)) t->active = false;
		y -= th + gap;
	}
	if (a->s.lock_warn_ms > 0.0) {
		double age = tnow - a->s.lock_warn_ms;
		if (age >= 1800.0) {
			a->s.lock_warn_ms = 0.0;
		} else {
			float alpha = age > 1300.0 ? (float)((1800.0 - age) / 500.0) : 1.0f;
			int aa = (int)(fclamp(alpha, 0.0f, 1.0f) * 235.0f);
			int bw = imin(rect_w(a->canvas_r) - S(u, 24), text_width(FONT_BODY, a->s.lock_warn_msg) + S(u, 48));
			int bh = S(u, 34);
			Rect pill = rect_xywh((a->canvas_r.x0 + a->canvas_r.x1 - bw) / 2, a->canvas_r.y0 + S(u, 18), bw, bh);
			fill_rrect(&u->fb, pill, (float)bh * 0.5f, rgba(28, 30, 34, aa));
			stroke_rrect(&u->fb, pill, (float)bh * 0.5f, 1.2f, rgba(245, 165, 70, aa));
			ui_icon(u, "lock", pill.x0 + S(u, 18), (pill.y0 + pill.y1) / 2, S(u, 16), rgba(245, 165, 70, aa));
			draw_text(&u->fb, rect_make(pill.x0 + S(u, 34), pill.y0, pill.x1 - S(u, 12), pill.y1),
				a->s.lock_warn_msg, FONT_BODY, rgba(242, 244, 248, aa), ALIGN_LEFT);
		}
	}
}

void app_job_begin(App *a, const char *label) {
	if (!a) return;
	a->job_active = true;
	a->job_cancel_req = false;
	a->job_progress = 0.0f;
	snprintf(a->job_label, sizeof a->job_label, "%s", label ? label : "Working...");
}

void app_job_update(App *a, float progress) {
	if (a && a->job_active) a->job_progress = fclamp(progress, 0.0f, 1.0f);
}

void app_job_end(App *a) {
	if (a) a->job_active = false;
}

/* What went wrong away from a command, told once; every frame. */
void app_tell_failures(App *a) {
	static bool computing;
	if (computing != defer_whole_busy()) { computing = !computing; a->dirty_chrome = true; } /* the "Computing" above */
	static bool told;
	const char *what;
	if (!told && pc_mem_faults(&what)) { /* alloc.c caught it and went on */
		told = true;
		char m[400];
		snprintf(m, sizeof m, "cphoto found a memory error in itself: %s.\n\nYour work is still here. Save it under a new name, then restart cphoto.", what);
		if (a->s.sv.message) a->s.sv.message(a->s.sv.app, "cphoto", m);
	}
	if (defer_whole_take_failure()) {
		snprintf(a->s.status, sizeof a->s.status, "Not enough memory: the layer is unchanged");
		a->dirty_chrome = true;
	}
	char failed[96];
	if (layer_lazy_take_failure(failed, sizeof failed)) {
		snprintf(a->s.status, sizeof a->s.status, "Could not read layer \"%s\" from disk", failed);
		a->dirty_chrome = true;
	}
}
