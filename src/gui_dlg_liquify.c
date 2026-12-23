/* Interactive Liquify workspace dialog (FX8, CPHOTO_FILTERS_EX, Ctrl+Shift+X).
 * Lets the user warp, reconstruct, smooth, twirl, pucker, bloat, push-left, freeze/thaw on a
 * fast bilinear proxy canvas, then resamples the full-resolution layer on OK. */
#define PC_MEM_TAG MEM_UI
#include "gui_dialog.h"
#include "doc_recipe.h"
#include "raster_defer.h"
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

static void sample_proxy(const Surface *sf, Rect b, float *proxy, int pw, int ph) {
	int bw = rect_w(b), bh = rect_h(b);
	if (bw <= 4096) {
		float *row = xmalloc((size_t)bw * 4u * sizeof(float));
		for (int y = 0; y < ph; y++) {
			int sy = b.y0 + (y * bh) / ph;
			surface_read_rgba_region(sf, rect_make(b.x0, sy, b.x1, sy + 1), row);
			for (int x = 0; x < pw; x++) {
				int sx = (x * bw) / pw;
				memcpy(proxy + ((size_t)y * (size_t)pw + (size_t)x) * 4, row + (size_t)sx * 4, 16);
			}
		}
		xfree(row);
		return;
	}
	bool u8_rgba = (sf->fmt.mode == MODE_RGB && sf->fmt.sample == SAMPLE_U8 && sf->fmt.alpha);
	float def[4] = { sf->def[0], sf->def[1], sf->def[2], sf->fmt.alpha ? sf->def[3] : 1.0f };
	for (int y = 0; y < ph; y++) {
		int sy = b.y0 + (y * bh) / ph, ty = tile_of(sy), my = (sy & 255) / MINI_STEP;
		for (int x = 0; x < pw; x++) {
			int sx = b.x0 + (x * bw) / pw;
			float *dst = proxy + ((size_t)y * (size_t)pw + (size_t)x) * 4;
			if (u8_rgba) {
				Tile *t = surface_tile_get(sf, tile_of(sx), ty);
				if (!t) { memcpy(dst, def, 16); continue; }
				const uint8_t *m = tile_mini(t) + ((size_t)my * MINI + (size_t)((sx & 255) / MINI_STEP)) * 4u;
				for (int c = 0; c < 4; c++) dst[c] = (float)m[c] / 255.0f;
			} else {
				surface_read_rgba_region(sf, rect_make(sx, sy, sx + 1, sy + 1), dst);
			}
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
		!doc_layer_can(d, d->active, LOCK_ACT_PAINT, masked) ||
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
	size_t prox_n = (size_t)g_liq.pw * (size_t)g_liq.ph;
	g_liq.proxy_src = xmalloc(prox_n * 4 * sizeof(float));
	g_liq.proxy_dst = xmalloc(prox_n * 4 * sizeof(float));
	sample_proxy(masked ? &l->mask : &l->pixels, b, g_liq.proxy_src, g_liq.pw, g_liq.ph);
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

typedef struct {
	int bx0, by0, bw, bh, gw, gh;
	double cell;
	float *d;
} LiqDeferParams;

static void liq_defer_free(void *vp) {
	LiqDeferParams *p = vp;
	if (p) { xfree(p->d); p->d = NULL; }
}

static void liq_bilin_disp(const LiqDeferParams *p, double dx, double dy, double out[2]) {
	double inv_c = 1.0 / fmax(p->cell, 1e-4);
	double gx = fmin(fmax((dx - p->bx0) * inv_c, 0.0), (double)(p->gw - 1));
	double gy = fmin(fmax((dy - p->by0) * inv_c, 0.0), (double)(p->gh - 1));
	int x0 = (int)floor(gx), y0 = (int)floor(gy);
	int x1 = x0 + 1 < p->gw ? x0 + 1 : x0, y1 = y0 + 1 < p->gh ? y0 + 1 : y0;
	double tx = gx - (double)x0, ty = gy - (double)y0;
	const float *p00 = p->d + ((size_t)y0 * (size_t)p->gw + (size_t)x0) * 2;
	const float *p10 = p->d + ((size_t)y0 * (size_t)p->gw + (size_t)x1) * 2;
	const float *p01 = p->d + ((size_t)y1 * (size_t)p->gw + (size_t)x0) * 2;
	const float *p11 = p->d + ((size_t)y1 * (size_t)p->gw + (size_t)x1) * 2;
	for (int c = 0; c < 2; c++) {
		double top = p00[c] + (p10[c] - p00[c]) * tx;
		double bot = p01[c] + (p11[c] - p01[c]) * tx;
		out[c] = top + (bot - top) * ty;
	}
}

enum { LIQ_PART_MAX = 1 << 20 }; /* pixels read for one piece */

static void liq_defer_block(Surface *dst, const Surface *src, Rect br, const LiqDeferParams *p, Rect fb) {
	double inv_c = 1.0 / fmax(p->cell, 1e-4);
	int gi0 = iclamp((int)floor((br.x0 - p->bx0) * inv_c) - 1, 0, p->gw - 1);
	int gj0 = iclamp((int)floor((br.y0 - p->by0) * inv_c) - 1, 0, p->gh - 1);
	int gi1 = iclamp((int)ceil((br.x1 - p->bx0) * inv_c) + 1, 0, p->gw - 1);
	int gj1 = iclamp((int)ceil((br.y1 - p->by0) * inv_c) + 1, 0, p->gh - 1);
	float minx = 0.0f, miny = 0.0f, maxx = 0.0f, maxy = 0.0f;
	for (int j = gj0; j <= gj1; j++) for (int i = gi0; i <= gi1; i++) {
		const float *dp = p->d + ((size_t)j * (size_t)p->gw + (size_t)i) * 2;
		if (dp[0] < minx) minx = dp[0]; if (dp[0] > maxx) maxx = dp[0];
		if (dp[1] < miny) miny = dp[1]; if (dp[1] > maxy) maxy = dp[1];
	}
	Rect g = rect_isect(rect_make(br.x0 + (int)floor(minx) - 2, br.y0 + (int)floor(miny) - 2,
	                              br.x1 + (int)ceil(maxx) + 2, br.y1 + (int)ceil(maxy) + 2), fb);
	if (rect_is_empty(g)) return;
	int gw = rect_w(g), gh = rect_h(g), rw = rect_w(br), rh = rect_h(br);
	if ((int64_t)gw * gh > LIQ_PART_MAX && rw > 8 && rh > 8) { /* pixels pulled from far apart: each quarter reads less */
		int mx = br.x0 + rw / 2, my = br.y0 + rh / 2;
		for (int k = 0; k < 4; k++) liq_defer_block(dst, src, rect_make(k & 1 ? mx : br.x0, k & 2 ? my : br.y0, k & 1 ? br.x1 : mx, k & 2 ? br.y1 : my), p, fb);
		return;
	}
	float *in = xmalloc((size_t)gw * (size_t)gh * 4 * sizeof(float)), *out = xmalloc((size_t)rw * (size_t)rh * 4 * sizeof(float));
	surface_read_rgba_region(src, g, in);
	for (int y = 0; y < rh; y++) {
		double dy = (double)(br.y0 + y) + 0.5;
		for (int x = 0; x < rw; x++) {
			double dx = (double)(br.x0 + x) + 0.5, dxy[2];
			liq_bilin_disp(p, dx, dy, dxy);
			if (fabs(dxy[0]) < 1e-5 && fabs(dxy[1]) < 1e-5) { /* not moved: the pixel itself (filters_liquify.c) */
				memcpy(out + ((size_t)y * (size_t)rw + (size_t)x) * 4, in + ((size_t)(br.y0 + y - g.y0) * (size_t)gw + (size_t)(br.x0 + x - g.x0)) * 4, 4 * sizeof(float));
				continue;
			}
			float sx = (float)(dx + dxy[0] - (double)g.x0) - 0.5f, sy = (float)(dy + dxy[1] - (double)g.y0) - 0.5f;
			int x0 = iclamp((int)floorf(sx), 0, gw - 1), y0 = iclamp((int)floorf(sy), 0, gh - 1);
			int x1 = imin(x0 + 1, gw - 1), y1 = imin(y0 + 1, gh - 1);
			float tx = fclamp(sx - (float)x0, 0.0f, 1.0f), ty = fclamp(sy - (float)y0, 0.0f, 1.0f);
			const float *c00 = in + ((size_t)y0 * (size_t)gw + (size_t)x0) * 4;
			const float *c10 = in + ((size_t)y0 * (size_t)gw + (size_t)x1) * 4;
			const float *c01 = in + ((size_t)y1 * (size_t)gw + (size_t)x0) * 4;
			const float *c11 = in + ((size_t)y1 * (size_t)gw + (size_t)x1) * 4;
			float a00 = c00[3] * (1.0f - tx) * (1.0f - ty), a10 = c10[3] * tx * (1.0f - ty);
			float a01 = c01[3] * (1.0f - tx) * ty, a11 = c11[3] * tx * ty;
			float a = a00 + a10 + a01 + a11, *o = out + ((size_t)y * (size_t)rw + (size_t)x) * 4;
			if (a > 1e-6f) for (int c = 0; c < 3; c++) o[c] = (c00[c] * a00 + c10[c] * a10 + c01[c] * a01 + c11[c] * a11) / a;
			else o[0] = o[1] = o[2] = 0.0f;
			o[3] = a;
		}
	}
	surface_write_rgba_region(dst, br, out);
	xfree(out); xfree(in);
}

static void liq_defer_fn(Surface *dst, const Surface *src, Rect r, const void *vp) {
	const LiqDeferParams *p = vp;
	if (!p || !p->d || rect_is_empty(r)) return;
	Rect fb = rect_xywh(p->bx0, p->by0, p->bw, p->bh);
	for (int y = r.y0; y < r.y1; y += 64)
		for (int x = r.x0; x < r.x1; x += 64)
			liq_defer_block(dst, src, rect_make(x, y, imin(x + 64, r.x1), imin(y + 64, r.y1)), p, fb);
}

static void liq_commit(App *a) {
	Document *d = a->s.doc;
	Layer *l = d ? doc_active_mut(d) : NULL;
	if (!d || !l || !g_liq.lf.d) return;
	Rect r = g_liq.bounds;
	Surface *sf = g_liq.masked ? &l->mask : &l->pixels;
	if (!g_liq.masked && !d->has_selection && sf->count >= RECIPE_MIN_TILES) {
		size_t nb = (size_t)g_liq.lf.gw * (size_t)g_liq.lf.gh * 2u * sizeof(float);
		float *dc = xmalloc_try(nb);
		if (dc) {
			memcpy(dc, g_liq.lf.d, nb);
			LayerRecipe *draft = layer_recipe_draft(l);
			LiqDeferParams lp = { g_liq.lf.bx0, g_liq.lf.by0, g_liq.lf.bw, g_liq.lf.bh, g_liq.lf.gw, g_liq.lf.gh, g_liq.lf.cell, dc };
			DeferOp op = { .fn = liq_defer_fn, .params = &lp, .psize = sizeof lp, .free_params = liq_defer_free, .all_tiles = true };
			surface_defer_op(sf, r, &op);
			if (draft) {
				RecipeNode rn = { .kind = RECIPE_LIQUIFY, .area = r, .dom = r,
					.disp = g_liq.lf.d, .disp_gw = g_liq.lf.gw, .disp_gh = g_liq.lf.gh, .disp_cell = (float)g_liq.lf.cell };
				layer_recipe_note(l, draft, &rn);
			}
			defer_fill(sf);
			session_invalidate(&a->s, r);
			session_refresh_layer_fx(&a->s, l);
			history_push(&a->s, "Liquify");
			return;
		}
	}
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
