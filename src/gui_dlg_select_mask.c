/* Select and Mask / Refine Edge modal dialog (FE4). */
#define PC_MEM_TAG MEM_UI
#include "gui_dialog.h"
#include "ops.h"
#include <math.h>
#include <string.h>

static RefineParams g_sm_p = { 0.0f, false, 0.0f, 0.0f, 0.0f, 0.0f, false, 50.0f };
static int g_sm_view = 0;   /* 0: Overlay, 1: On Black, 2: On White, 3: Black & White */
static int g_sm_output = 0; /* 0: Selection, 1: Layer Mask, 2: New Layer with Layer Mask */

static struct {
	uint64_t doc_id;
	int pw, ph;
	int fw;          /* the document's width: the proxy is pw / fw of it */
	uint8_t *rgb;
	float *orig_alpha;
	float *ref_alpha;
	uint8_t *prev_rgba;
	RefineParams last_p;
	int last_view;
	bool dirty;
} g_sm_prev;

static void sm_reset_preview(void) {
	xfree(g_sm_prev.rgb);
	xfree(g_sm_prev.orig_alpha);
	xfree(g_sm_prev.ref_alpha);
	xfree(g_sm_prev.prev_rgba);
	memset(&g_sm_prev, 0, sizeof g_sm_prev);
}

static void sm_build_preview_src(Session *s) {
	Document *d = s->doc;
	int pw = 220, ph = 180;
	if (d->w > 0 && d->h > 0) {
		if (d->w >= d->h) { pw = 220; ph = imax(1, (int)lround(220.0 * d->h / d->w)); }
		else { ph = 180; pw = imax(1, (int)lround(180.0 * d->w / d->h)); }
	}
	sm_reset_preview();
	g_sm_prev.doc_id = d->id;
	g_sm_prev.pw = pw;
	g_sm_prev.fw = d->w;
	g_sm_prev.ph = ph;
	g_sm_prev.rgb = xmalloc((size_t)pw * ph * 4);
	g_sm_prev.orig_alpha = xmalloc((size_t)pw * ph * sizeof(float));
	g_sm_prev.ref_alpha = xmalloc((size_t)pw * ph * sizeof(float));
	g_sm_prev.prev_rgba = xmalloc((size_t)pw * ph * 4);
	/* a band of tile rows at a time, sampling the proxy rows that fall in it (the whole document in
	 * u8 + float was 8 B a pixel for a 220 x 180 preview) */
	uint8_t *band_rgb = xmalloc((size_t)d->w * TILE_SIZE * 4);
	float *band_a = xmalloc((size_t)d->w * TILE_SIZE * sizeof(float));
	int y = 0;
	for (int y0 = 0; y0 < d->h && y < ph; y0 += TILE_SIZE) {
		Rect band = rect_make(0, y0, d->w, imin(d->h, y0 + TILE_SIZE));
		int sy = imin(d->h - 1, (int)((long long)y * d->h / ph));
		if (sy >= band.y1) continue;
		op_read_source_region_u8(d, doc_active(d), band, true, band_rgb);
		surface_read_mask_region(&d->selection, band, band_a);
		for (; y < ph; y++) {
			sy = imin(d->h - 1, (int)((long long)y * d->h / ph));
			if (sy >= band.y1) break;
			for (int x = 0; x < pw; x++) {
				int sx = imin(d->w - 1, (int)((long long)x * d->w / pw));
				size_t di = (size_t)y * pw + x, si = (size_t)(sy - y0) * d->w + sx;
				memcpy(g_sm_prev.rgb + di * 4, band_rgb + si * 4, 4);
				g_sm_prev.orig_alpha[di] = band_a[si];
			}
		}
	}
	xfree(band_rgb);
	xfree(band_a);
	g_sm_prev.dirty = true;
}

static void sm_update_preview(void) {
	if (!g_sm_prev.rgb || !g_sm_prev.orig_alpha) return;
	size_t n = (size_t)g_sm_prev.pw * g_sm_prev.ph;
	memcpy(g_sm_prev.ref_alpha, g_sm_prev.orig_alpha, n * sizeof(float));
	/* radius and feather are document pixels: on the proxy they shrink with it */
	RefineParams scaled = g_sm_p;
	float k = g_sm_prev.fw > 0 ? (float)g_sm_prev.pw / (float)g_sm_prev.fw : 1.0f;
	scaled.radius *= k;
	scaled.feather *= k;
	ops_refine_mask(g_sm_prev.rgb, g_sm_prev.ref_alpha, g_sm_prev.pw, g_sm_prev.ph, &scaled);
	for (size_t i = 0; i < n; i++) {
		float a = g_sm_prev.ref_alpha[i];
		const uint8_t *c = g_sm_prev.rgb + i * 4;
		uint8_t *out = g_sm_prev.prev_rgba + i * 4;
		if (g_sm_view == 3) {
			uint8_t g = (uint8_t)iclamp((int)lroundf(a * 255.0f), 0, 255);
			out[0] = out[1] = out[2] = g;
		} else if (g_sm_view == 1 || g_sm_view == 2) {
			float bg = (g_sm_view == 2) ? 255.0f : 0.0f;
			for (int k = 0; k < 3; k++) out[k] = (uint8_t)iclamp((int)lroundf(c[k] * a + bg * (1.0f - a)), 0, 255);
		} else {
			float ov = (1.0f - a) * 0.65f;
			out[0] = (uint8_t)iclamp((int)lroundf(c[0] * (1.0f - ov) + 210.0f * ov), 0, 255);
			out[1] = (uint8_t)iclamp((int)lroundf(c[1] * (1.0f - ov) + 40.0f * ov), 0, 255);
			out[2] = (uint8_t)iclamp((int)lroundf(c[2] * (1.0f - ov) + 40.0f * ov), 0, 255);
		}
		out[3] = 255;
	}
	g_sm_prev.last_p = g_sm_p;
	g_sm_prev.last_view = g_sm_view;
	g_sm_prev.dirty = false;
}

static void sm_draw_preview(App *a, Rect box) {
	fill_rect(&a->ui.fb, box, rgb(24, 24, 26));
	stroke_rrect(&a->ui.fb, box, 0, 1.0f, a->ui.t.separator);
	if (!g_sm_prev.prev_rgba) return;
	int bw = rect_w(box) - 4, bh = rect_h(box) - 4;
	if (bw <= 0 || bh <= 0) return;
	int ox = box.x0 + 2 + (bw - g_sm_prev.pw) / 2;
	int oy = box.y0 + 2 + (bh - g_sm_prev.ph) / 2;
	Fb *fb = &a->ui.fb;
	int cx0 = imax(imax(box.x0 + 2, fb->clip.x0), 0), cx1 = imin(imin(box.x1 - 2, fb->clip.x1), fb->w);
	int cy0 = imax(imax(box.y0 + 2, fb->clip.y0), 0), cy1 = imin(imin(box.y1 - 2, fb->clip.y1), fb->h);
	for (int y = 0; y < g_sm_prev.ph; y++) {
		int dy = oy + y;
		if (dy < cy0 || dy >= cy1) continue;
		for (int x = 0; x < g_sm_prev.pw; x++) {
			int dx = ox + x;
			if (dx < cx0 || dx >= cx1) continue;
			const uint8_t *p = g_sm_prev.prev_rgba + ((size_t)y * g_sm_prev.pw + x) * 4;
			fb->px[(size_t)dy * fb->w + dx] = (0xFFu << 24) | ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
		}
	}
}

static void sm_slider_row(Ui *u, uint32_t id, int x, int y, int lw, int w, int rh, const char *lbl,
	float *v, float lo, float hi, const char *suf, int dec) {
	draw_text(&u->fb, rect_xywh(x, y, lw, rh), lbl, FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	int nw = S(u, 58), sw = w - lw - nw - S(u, 6);
	ui_slider(u, id, rect_xywh(x + lw, y, sw, rh), v, lo, hi, 0.0f, dec);
	ui_number(u, id + 100, rect_xywh(x + lw + sw + S(u, 6), y, nw, rh), v, lo, hi, (hi - lo) / 100.0f, suf, dec);
}

void gui_dlg_select_mask(App *a) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	if (!s->doc || !s->doc->has_selection) { a->dialog = DLG_NONE; return; }
	if (g_sm_prev.doc_id != s->doc->id) sm_build_preview_src(s);
	if (g_sm_prev.dirty || memcmp(&g_sm_prev.last_p, &g_sm_p, sizeof g_sm_p) != 0 || g_sm_prev.last_view != g_sm_view)
		sm_update_preview();

	int y;
	Rect c = gui_dialog_begin(a, "Select and Mask", 560, 390, &y);
	int x_ctrl = c.x0 + S(u, 18);
	int w_ctrl = S(u, 270);
	Rect pbox = rect_xywh(c.x1 - S(u, 244), y, S(u, 226), S(u, 200));
	sm_draw_preview(a, pbox);

	static const char *views[] = { "Overlay", "On Black", "On White", "Black & White" };
	static const char *outs[] = { "Selection", "Layer Mask", "New Layer with Layer Mask" };
	int rh = S(u, 26), gap = S(u, 6), lw = S(u, 96);

	draw_text(&u->fb, rect_xywh(x_ctrl, y, lw, rh), "View Mode:", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	ui_dropdown(u, uid("sm.view", 0), rect_xywh(x_ctrl + lw, y, w_ctrl - lw, rh), views, 4, &g_sm_view, NULL);
	y += rh + gap;

	sm_slider_row(u, uid("sm.rad", 0), x_ctrl, y, lw, w_ctrl, rh, "Radius:", &g_sm_p.radius, 0.0f, 64.0f, "px", 1);
	y += rh + gap;

	ui_checkbox(u, uid("sm.smart", 0), rect_xywh(x_ctrl + lw, y, w_ctrl - lw, rh), "Smart Radius", &g_sm_p.smart_radius);
	y += rh + gap;

	sm_slider_row(u, uid("sm.smooth", 0), x_ctrl, y, lw, w_ctrl, rh, "Smooth:", &g_sm_p.smooth, 0.0f, 100.0f, "", 0);
	y += rh + gap;

	sm_slider_row(u, uid("sm.feath", 0), x_ctrl, y, lw, w_ctrl, rh, "Feather:", &g_sm_p.feather, 0.0f, 100.0f, "px", 1);
	y += rh + gap;

	sm_slider_row(u, uid("sm.cont", 0), x_ctrl, y, lw, w_ctrl, rh, "Contrast:", &g_sm_p.contrast, 0.0f, 100.0f, "%", 0);
	y += rh + gap;

	sm_slider_row(u, uid("sm.shift", 0), x_ctrl, y, lw, w_ctrl, rh, "Shift Edge:", &g_sm_p.shift_edge, -100.0f, 100.0f, "%", 0);
	y += rh + gap;

	ui_checkbox(u, uid("sm.decont", 0), rect_xywh(x_ctrl, y, S(u, 175), rh), "Decontaminate Colors", &g_sm_p.decontaminate);
	if (g_sm_p.decontaminate)
		ui_slider(u, uid("sm.dcamt", 0), rect_xywh(x_ctrl + S(u, 180), y, S(u, 150), rh), &g_sm_p.decontam_amount, 0.0f, 100.0f, 50.0f, 0);
	y += rh + gap;

	draw_text(&u->fb, rect_xywh(x_ctrl, y, lw, rh), "Output To:", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	ui_dropdown(u, uid("sm.out", 0), rect_xywh(x_ctrl + lw, y, S(u, 210), rh), outs, 3, &g_sm_output, NULL);

	int res = gui_dialog_buttons(a, c, uid("sm.btns", 0));
	if (res == 2) {
		g_sm_p = (RefineParams){ 0.0f, false, 0.0f, 0.0f, 0.0f, 0.0f, false, 50.0f };
	} else if (res == 1) {
		engine_select_refine(s, &g_sm_p, g_sm_output);
		sm_reset_preview();
		a->dialog = DLG_NONE;
	} else if (res < 0) {
		sm_reset_preview();
		a->dialog = DLG_NONE;
	}
}
