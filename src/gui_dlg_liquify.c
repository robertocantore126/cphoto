/* Interactive Liquify workspace dialog (FX8, CPHOTO_FILTERS_EX, Ctrl+Shift+X).
 * Lets the user warp, reconstruct, smooth, twirl, pucker, bloat, push-left, freeze/thaw on a
 * fast bilinear proxy canvas, then resamples the full-resolution layer on OK. */
#define PC_MEM_TAG MEM_UI
#include "gui_dialog.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static struct {
	LiqField lf;
	float *proxy_src, *proxy_dst;
	int pw, ph;
	LiqTool tool;
	float size, density, pressure, rate;
	bool show_mesh, show_mask;
	bool drawing;
	double last_x, last_y, carry;
	bool masked;
	Rect bounds;
	bool dirty_proxy;
} g_liq;

static void liq_free_all(void) {
	liq_field_free(&g_liq.lf);
	xfree(g_liq.proxy_src); g_liq.proxy_src = NULL;
	xfree(g_liq.proxy_dst); g_liq.proxy_dst = NULL;
	g_liq.pw = g_liq.ph = 0;
}

static void downsample_proxy(const float *full, int fw, int fh, float *proxy, int pw, int ph) {
	for (int y = 0; y < ph; y++) {
		int sy = iclamp((y * fh) / ph, 0, fh - 1);
		for (int x = 0; x < pw; x++) {
			int sx = iclamp((x * fw) / pw, 0, fw - 1);
			memcpy(proxy + ((size_t)y * (size_t)pw + (size_t)x) * 4, full + ((size_t)sy * (size_t)fw + (size_t)sx) * 4, 16);
		}
	}
}

void gui_open_liquify_dialog(App *a) {
	if (!a || !a->s.doc) return;
	Document *d = a->s.doc;
	const Layer *l = doc_active(d);
	if (!l) return;
	bool masked = session_paints_mask(&a->s, l);
	if (!l->visible || !doc_layer_ancestors_visible(d, d->active) ||
		(masked ? doc_layer_locked_all(d, d->active) : doc_layer_locked_pixels(d, d->active)) ||
		(!masked && l->kind != LAYER_RASTER)) {
		if (a->s.sv.message) a->s.sv.message(a->s.sv.app, "cphoto", "Could not open Liquify on a hidden, locked, or non-raster layer.");
		return;
	}
	liq_free_all();
	Rect b = doc_bounds(d);
	int bw = rect_w(b), bh = rect_h(b);
	if (bw <= 0 || bh <= 0) return;
	if (!liq_field_init(&g_liq.lf, b.x0, b.y0, bw, bh)) return;
	int maxs = 460;
	g_liq.pw = bw >= bh ? imin(bw, maxs) : imax(1, (bw * maxs) / bh);
	g_liq.ph = bh > bw ? imin(bh, maxs) : imax(1, (bh * maxs) / bw);
	size_t full_n = (size_t)bw * (size_t)bh, prox_n = (size_t)g_liq.pw * (size_t)g_liq.ph;
	float *full = xmalloc_try(full_n * 4 * sizeof(float));
	if (!full) { liq_free_all(); if (a->s.sv.message) a->s.sv.message(a->s.sv.app, "cphoto", "Not enough memory for Liquify on a document this large."); return; }
	surface_read_rgba_region(masked ? &l->mask : &l->pixels, b, full);
	g_liq.proxy_src = xmalloc(prox_n * 4 * sizeof(float));
	g_liq.proxy_dst = xmalloc(prox_n * 4 * sizeof(float));
	downsample_proxy(full, bw, bh, g_liq.proxy_src, g_liq.pw, g_liq.ph);
	xfree(full);
	g_liq.bounds = b; g_liq.masked = masked; g_liq.drawing = false;
	if (g_liq.size <= 0.0f) {
		g_liq.size = fclamp((float)imax(bw, bh) * 0.1f, 20.0f, 160.0f);
		g_liq.density = 50.0f; g_liq.pressure = 100.0f; g_liq.rate = 80.0f; g_liq.show_mask = true;
	}
	g_liq.dirty_proxy = true;
	a->dialog = DLG_LIQUIFY; a->dlg_readonly = false; a->ui.focus = 0;
}

static void draw_proxy_canvas(Ui *u, Rect vp) {
	if (!g_liq.proxy_dst || g_liq.pw <= 0 || g_liq.ph <= 0) return;
	int vw = rect_w(vp), vh = rect_h(vp);
	if (vw <= 0 || vh <= 0 || !u->fb.px) return;
	for (int y = 0; y < vh; y++) {
		int py = vp.y0 + y;
		if (py < u->fb.clip.y0 || py >= u->fb.clip.y1) continue;
		int sy = iclamp((y * g_liq.ph) / vh, 0, g_liq.ph - 1);
		uint32_t *row = u->fb.px + (size_t)py * (size_t)u->fb.w;
		for (int x = 0; x < vw; x++) {
			int px = vp.x0 + x;
			if (px < u->fb.clip.x0 || px >= u->fb.clip.x1) continue;
			int sx = iclamp((x * g_liq.pw) / vw, 0, g_liq.pw - 1);
			const float *p = g_liq.proxy_dst + ((size_t)sy * (size_t)g_liq.pw + (size_t)sx) * 4;
			float bg = (((px >> 3) + (py >> 3)) & 1) ? 0.24f : 0.30f;
			float a = fclamp(p[3], 0.0f, 1.0f);
			int r = iclamp((int)((p[0] * a + bg * (1.0f - a)) * 255.0f + 0.5f), 0, 255);
			int g = iclamp((int)((p[1] * a + bg * (1.0f - a)) * 255.0f + 0.5f), 0, 255);
			int b = iclamp((int)((p[2] * a + bg * (1.0f - a)) * 255.0f + 0.5f), 0, 255);
			row[px] = 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
		}
	}
}

static void liq_commit(App *a) {
	Document *d = a->s.doc;
	const Layer *l = d ? doc_active(d) : NULL;
	if (!d || !l || !g_liq.lf.d) return;
	Rect r = g_liq.bounds;
	Surface *sf = g_liq.masked ? &l->mask : &l->pixels;
	size_t n = (size_t)rect_w(r) * (size_t)rect_h(r);
	float *in = xmalloc_try(n * 4 * sizeof(float)), *out = in ? xmalloc_try(n * 4 * sizeof(float)) : NULL;
	if (!out) { xfree(in); if (a->s.sv.message) a->s.sv.message(a->s.sv.app, "cphoto", "Not enough memory for Liquify on a document this large."); return; }
	surface_read_rgba_region(sf, r, in);
	FilterPass fp = { in, out, rect_w(r), rect_h(r), r.x0, r.y0, 0, 0, rect_w(r), rect_h(r) };
	filter_liquify_apply(&g_liq.lf, &fp);
	surface_write_rgba_region(sf, r, out);
	session_invalidate(&a->s, r);
	session_refresh_layer_fx(&a->s, l);
	history_push(&a->s, "Liquify");
	xfree(in); xfree(out);
}

void gui_dlg_liquify(App *a) {
	Ui *u = &a->ui;
	int cw = imin(S(u, 820), imax(S(u, 520), u->fb.w - S(u, 40)));
	int ch = imin(S(u, 560), imax(S(u, 400), u->fb.h - S(u, 40)));
	int y = 0;
	Rect c = gui_dialog_begin(a, "Liquify", cw, ch, &y);
	int tool_w = S(u, 118), prop_w = S(u, 224);
	Rect left = rect_make(c.x0 + S(u, 8), y, c.x0 + tool_w, c.y1 - S(u, 46));
	Rect right = rect_make(c.x1 - prop_w, y, c.x1 - S(u, 8), c.y1 - S(u, 46));
	Rect mid = rect_make(left.x1 + S(u, 8), y, right.x0 - S(u, 8), c.y1 - S(u, 46));
	fill_rect(&u->fb, mid, rgb(24, 24, 26));
	static const struct { const char *lbl; LiqTool t; } T[9] = {
		{ "Forward Warp", LIQ_FORWARD_WARP }, { "Reconstruct", LIQ_RECONSTRUCT }, { "Smooth", LIQ_SMOOTH },
		{ "Twirl CW", LIQ_TWIRL_CW }, { "Pucker", LIQ_PUCKER }, { "Bloat", LIQ_BLOAT },
		{ "Push Left", LIQ_PUSH_LEFT }, { "Freeze Mask", LIQ_FREEZE }, { "Thaw Mask", LIQ_THAW },
	};
	int ty = left.y0;
	for (int i = 0; i < 9; i++) {
		Rect br = rect_xywh(left.x0, ty, rect_w(left), S(u, 26));
		bool sel = g_liq.tool == T[i].t;
		fill_rrect(&u->fb, br, u->t.radius_sm, sel ? u->t.accent : u->t.card);
		draw_text(&u->fb, rect_make(br.x0 + S(u, 6), br.y0, br.x1 - S(u, 4), br.y1), T[i].lbl, FONT_SMALL, sel ? rgb(255, 255, 255) : u->t.text, ALIGN_LEFT);
		if (ui_hover(u, br) && u->pressed && !u->press_consumed) { g_liq.tool = T[i].t; u->press_consumed = true; }
		ty += S(u, 30);
	}
	int vw = rect_w(mid) - S(u, 12), vh = rect_h(mid) - S(u, 12);
	float sc = fminf((float)vw / fmaxf((float)g_liq.pw, 1.0f), (float)vh / fmaxf((float)g_liq.ph, 1.0f));
	int dw = imax(1, (int)lroundf((float)g_liq.pw * sc)), dh = imax(1, (int)lroundf((float)g_liq.ph * sc));
	Rect vp = rect_xywh(mid.x0 + (rect_w(mid) - dw) / 2, mid.y0 + (rect_h(mid) - dh) / 2, dw, dh);
	LiqTool eff_tool = (g_liq.tool == LIQ_TWIRL_CW && (u->mods & KMOD_ALT)) ? LIQ_TWIRL_CCW : g_liq.tool;
	if (rect_contains(vp, u->mx, u->my)) {
		double dx = g_liq.bounds.x0 + ((double)(u->mx - vp.x0) / (double)dw) * rect_w(g_liq.bounds);
		double dy = g_liq.bounds.y0 + ((double)(u->my - vp.y0) / (double)dh) * rect_h(g_liq.bounds);
		if (u->pressed && !u->press_consumed && !a->dlg_readonly) {
			g_liq.drawing = true; g_liq.last_x = dx; g_liq.last_y = dy; g_liq.carry = 0.0; u->press_consumed = true;
			liq_field_stroke_seg(&g_liq.lf, eff_tool, dx, dy, dx, dy, g_liq.size, g_liq.density, g_liq.pressure, g_liq.rate, &g_liq.carry);
			g_liq.dirty_proxy = true;
		} else if (g_liq.drawing && u->down) {
			liq_field_stroke_seg(&g_liq.lf, eff_tool, g_liq.last_x, g_liq.last_y, dx, dy, g_liq.size, g_liq.density, g_liq.pressure, g_liq.rate, &g_liq.carry);
			g_liq.last_x = dx; g_liq.last_y = dy; g_liq.dirty_proxy = true;
		}
	}
	if (u->released) g_liq.drawing = false;
	if (g_liq.dirty_proxy) {
		liq_field_render_proxy(&g_liq.lf, g_liq.proxy_src, g_liq.pw, g_liq.ph, g_liq.proxy_dst, g_liq.pw, g_liq.ph, g_liq.show_mesh, g_liq.show_mask);
		g_liq.dirty_proxy = false;
	}
	draw_proxy_canvas(u, vp);
	if (rect_contains(vp, u->mx, u->my)) {
		float rscr = (g_liq.size * 0.5f) * (float)dw / fmaxf((float)rect_w(g_liq.bounds), 1.0f);
		stroke_circle(&u->fb, (float)u->mx, (float)u->my, fmaxf(rscr, 3.0f), 1.0f, rgba(255, 255, 255, 200));
	}
	int py = right.y0, rw = rect_w(right);
	static const struct { const char *n; float *v; float lo, hi; } SLD[4] = {
		{ "Size", &g_liq.size, 5.0f, 400.0f }, { "Density", &g_liq.density, 0.0f, 100.0f },
		{ "Pressure", &g_liq.pressure, 1.0f, 100.0f }, { "Rate", &g_liq.rate, 0.0f, 100.0f },
	};
	for (int i = 0; i < 4; i++) {
		draw_text(&u->fb, rect_xywh(right.x0, py, rw - S(u, 52), S(u, 20)), SLD[i].n, FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
		ui_number(u, uid("lq.n", i), rect_xywh(right.x1 - S(u, 52), py, S(u, 52), S(u, 20)), SLD[i].v, SLD[i].lo, SLD[i].hi, 0.5f, "", 0);
		py += S(u, 22);
		ui_slider(u, uid("lq.s", i), rect_xywh(right.x0, py, rw, S(u, 16)), SLD[i].v, SLD[i].lo, SLD[i].hi, SLD[i].lo, 0);
		py += S(u, 24);
	}
	if (ui_text_button(u, uid("lq.ra", 0), rect_xywh(right.x0, py, rw, S(u, 24)), "Reconstruct All (50%)", false, true)) { liq_field_reconstruct_all(&g_liq.lf, 0.5f); g_liq.dirty_proxy = true; }
	py += S(u, 28);
	if (ui_text_button(u, uid("lq.rst", 0), rect_xywh(right.x0, py, rw, S(u, 24)), "Restore All", false, true)) { liq_field_reconstruct_all(&g_liq.lf, 1.0f); g_liq.dirty_proxy = true; }
	py += S(u, 28);
	int bw3 = (rw - S(u, 8)) / 3;
	if (ui_text_button(u, uid("lq.ma", 0), rect_xywh(right.x0, py, bw3, S(u, 24)), "Mask All", false, true)) { liq_field_freeze_op(&g_liq.lf, 1); g_liq.dirty_proxy = true; }
	if (ui_text_button(u, uid("lq.mn", 0), rect_xywh(right.x0 + bw3 + S(u, 4), py, bw3, S(u, 24)), "None", false, true)) { liq_field_freeze_op(&g_liq.lf, 0); g_liq.dirty_proxy = true; }
	if (ui_text_button(u, uid("lq.mi", 0), rect_xywh(right.x0 + (bw3 + S(u, 4)) * 2, py, bw3, S(u, 24)), "Invert", false, true)) { liq_field_freeze_op(&g_liq.lf, 2); g_liq.dirty_proxy = true; }
	py += S(u, 30);
	if (ui_checkbox(u, uid("lq.sm", 0), rect_xywh(right.x0, py, rw, S(u, 22)), "Show Mesh", &g_liq.show_mesh)) g_liq.dirty_proxy = true;
	py += S(u, 24);
	if (ui_checkbox(u, uid("lq.sf", 0), rect_xywh(right.x0, py, rw, S(u, 22)), "Show Mask", &g_liq.show_mask)) g_liq.dirty_proxy = true;
	int res = gui_dialog_buttons(a, c, uid("lq.btn", 0));
	if (res == 2) { liq_field_reconstruct_all(&g_liq.lf, 1.0f); liq_field_freeze_op(&g_liq.lf, 0); g_liq.dirty_proxy = true; }
	else if (res > 0) { if (!a->dlg_readonly) liq_commit(a); liq_free_all(); a->dialog = DLG_NONE; }
	else if (res < 0) { liq_free_all(); a->dialog = DLG_NONE; }
}
