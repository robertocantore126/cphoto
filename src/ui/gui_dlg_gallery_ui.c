/* Filter Gallery 3-pane modal workspace: preview canvas, 6-category thumbnail browser,
 * dynamic parameter sliders/choices/swatch, and bottom effect layer stack (L6). */
#define PC_MEM_TAG MEM_UI
#include "gui_dlg_gallery.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static void blit_rgba_f32_scaled(Fb *fb, Rect dst, const float *rgba, int sw, int sh) {
	if (!fb->px || !rgba || sw <= 0 || sh <= 0) return;
	int dw = rect_w(dst), dh = rect_h(dst);
	if (dw <= 0 || dh <= 0) return;
	for (int y = 0; y < dh; y++) {
		int py = dst.y0 + y;
		if (py < fb->clip.y0 || py >= fb->clip.y1) continue;
		int sy = iclamp((y * sh) / dh, 0, sh - 1);
		uint32_t *row = fb->px + (size_t)py * (size_t)fb->w;
		for (int x = 0; x < dw; x++) {
			int px = dst.x0 + x;
			if (px < fb->clip.x0 || px >= fb->clip.x1) continue;
			int sx = iclamp((x * sw) / dw, 0, sw - 1);
			const float *p = rgba + ((size_t)sy * (size_t)sw + (size_t)sx) * 4u;
			float bg = (((px >> 3) + (py >> 3)) & 1) ? 0.22f : 0.28f;
			float a = fclamp(p[3], 0.0f, 1.0f);
			int r = iclamp((int)((p[0] * a + bg * (1.0f - a)) * 255.0f + 0.5f), 0, 255);
			int g = iclamp((int)((p[1] * a + bg * (1.0f - a)) * 255.0f + 0.5f), 0, 255);
			int b = iclamp((int)((p[2] * a + bg * (1.0f - a)) * 255.0f + 0.5f), 0, 255);
			row[px] = 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
		}
	}
}

static void blit_thumb_u32(Fb *fb, Rect dst, const uint32_t *px_buf, int sw, int sh) {
	if (!fb->px || !px_buf) return;
	int dw = rect_w(dst), dh = rect_h(dst);
	if (dw <= 0 || dh <= 0) return;
	for (int y = 0; y < dh; y++) {
		int py = dst.y0 + y;
		if (py < fb->clip.y0 || py >= fb->clip.y1) continue;
		int sy = iclamp((y * sh) / dh, 0, sh - 1);
		uint32_t *row = fb->px + (size_t)py * (size_t)fb->w;
		for (int x = 0; x < dw; x++) {
			int px = dst.x0 + x;
			if (px < fb->clip.x0 || px >= fb->clip.x1) continue;
			int sx = iclamp((x * sw) / dw, 0, sw - 1);
			row[px] = px_buf[sy * sw + sx];
		}
	}
}

static void draw_preview_pane(App *a, Rect pane) {
	Ui *u = &a->ui;
	int bar_h = S(u, 28);
	Rect vp = rect_make(pane.x0, pane.y0, pane.x1, pane.y1 - bar_h - S(u, 4));
	fill_rrect(&u->fb, vp, 4.0f, u->t.canvas);
	stroke_rrect(&u->fb, vp, 4.0f, 1.0f, u->t.field_border);
	if (g_gal.pw > 0 && g_gal.ph > 0) {
		float vpw = (float)imax(rect_w(vp) - S(u, 8), 1), vph = (float)imax(rect_h(vp) - S(u, 8), 1);
		float fit = fminf(vpw / (float)g_gal.pw, vph / (float)g_gal.ph);
		if (g_gal.fit_mode) { g_gal.zoom = fit; g_gal.pan_x = 0.0f; g_gal.pan_y = 0.0f; }
		if (rect_contains(vp, u->mx, u->my) && u->wheel != 0.0f) {
			g_gal.fit_mode = false;
			g_gal.zoom = fclamp(g_gal.zoom * (u->wheel > 0 ? 1.15f : 0.87f), 0.1f, 6.0f);
		}
		if (rect_contains(vp, u->mx, u->my) && u->pressed && !g_gal.fit_mode && !u->press_consumed) {
			g_gal.panning = true; g_gal.pan_start_mx = u->mx; g_gal.pan_start_my = u->my;
			g_gal.pan_start_x = g_gal.pan_x; g_gal.pan_start_y = g_gal.pan_y;
			u->press_consumed = true;
		}
		if (g_gal.panning && u->down) {
			g_gal.pan_x = g_gal.pan_start_x + (float)(u->mx - g_gal.pan_start_mx);
			g_gal.pan_y = g_gal.pan_start_y + (float)(u->my - g_gal.pan_start_my);
		}
		if (u->released) g_gal.panning = false;
		int dw = imax(1, (int)lroundf((float)g_gal.pw * g_gal.zoom));
		int dh = imax(1, (int)lroundf((float)g_gal.ph * g_gal.zoom));
		int cx = (vp.x0 + vp.x1) / 2 + (int)lroundf(g_gal.pan_x);
		int cy = (vp.y0 + vp.y1) / 2 + (int)lroundf(g_gal.pan_y);
		Rect img_r = rect_xywh(cx - dw / 2, cy - dh / 2, dw, dh);
		fb_set_clip(&u->fb, rect_make(vp.x0 + 1, vp.y0 + 1, vp.x1 - 1, vp.y1 - 1));
		blit_rgba_f32_scaled(&u->fb, img_r, g_gal.dst_rgba, g_gal.pw, g_gal.ph);
		fb_reset_clip(&u->fb);
	}
	int by = pane.y1 - bar_h, bx = pane.x0;
	int bw_s = S(u, 26), bw_m = S(u, 44);
	if (ui_text_button(u, uid("fg.zm", 0), rect_xywh(bx, by, bw_s, bar_h), "-", false, true)) {
		g_gal.fit_mode = false; g_gal.zoom = fclamp(g_gal.zoom * 0.8f, 0.1f, 6.0f);
	}
	bx += bw_s + S(u, 4);
	char zbuf[16]; snprintf(zbuf, sizeof zbuf, "%d%%", (int)lroundf(g_gal.zoom * 100.0f));
	draw_text(&u->fb, rect_xywh(bx, by, bw_m, bar_h), zbuf, FONT_SMALL, u->t.text_dim, ALIGN_CENTER);
	bx += bw_m + S(u, 4);
	if (ui_text_button(u, uid("fg.zp", 0), rect_xywh(bx, by, bw_s, bar_h), "+", false, true)) {
		g_gal.fit_mode = false; g_gal.zoom = fclamp(g_gal.zoom * 1.25f, 0.1f, 6.0f);
	}
	bx += bw_s + S(u, 8);
	if (ui_text_button(u, uid("fg.zf", 0), rect_xywh(bx, by, bw_m, bar_h), "Fit", g_gal.fit_mode, true)) {
		g_gal.fit_mode = true; g_gal.pan_x = 0.0f; g_gal.pan_y = 0.0f;
	}
	bx += bw_m + S(u, 4);
	if (ui_text_button(u, uid("fg.z1", 0), rect_xywh(bx, by, bw_m + S(u, 4), bar_h), "100%", !g_gal.fit_mode && fabsf(g_gal.zoom - 1.0f) < 0.01f, true)) {
		g_gal.fit_mode = false; g_gal.zoom = 1.0f; g_gal.pan_x = 0.0f; g_gal.pan_y = 0.0f;
	}
}

static void draw_browser_pane(App *a, Rect pane) {
	Ui *u = &a->ui;
	fill_rrect(&u->fb, pane, 4.0f, u->t.dock);
	stroke_rrect(&u->fb, pane, 4.0f, 1.0f, u->t.field_border);
	Rect clip = rect_make(pane.x0 + 2, pane.y0 + 2, pane.x1 - 2, pane.y1 - 2);
	if (rect_contains(clip, u->mx, u->my) && u->wheel != 0.0f && !ui_popup_open(u))
		g_gal.browser_scroll = fmaxf(0.0f, g_gal.browser_scroll - u->wheel * (float)S(u, 32));
	fb_set_clip(&u->fb, clip);
	GalleryEffect *cur = &g_gal.stack.effects[g_gal.sel_idx];
	int cw = rect_w(clip) - S(u, 12);
	int col_w = (cw - S(u, 6)) / 2;
	int tw = imax(40, col_w - S(u, 8)), th = (tw * FG_THUMB_H) / FG_THUMB_W;
	int tile_h = th + S(u, 22), hdr_h = S(u, 24);
	int y_start = clip.y0 + S(u, 6) - (int)lroundf(g_gal.browser_scroll);
	int y = y_start;
	for (int cat = 0; cat < FG_CAT_COUNT; cat++) {
		Rect hr = rect_xywh(clip.x0 + S(u, 6), y, cw, hdr_h);
		if (hr.y1 >= clip.y0 && hr.y0 <= clip.y1) {
			bool hov = ui_hover(u, rect_isect(hr, clip));
			fill_rrect(&u->fb, hr, 3.0f, hov ? u->t.hover : u->t.tab_strip);
			ui_icon(u, g_gal.cat_open[cat] ? "chevron-down" : "chevron-right", hr.x0 + S(u, 12), (hr.y0 + hr.y1) / 2, S(u, 12), u->t.icon);
			draw_text(&u->fb, rect_make(hr.x0 + S(u, 24), hr.y0, hr.x1 - S(u, 4), hr.y1), fg_category_name((GalleryCategory)cat), FONT_SEMIBOLD, u->t.text, ALIGN_LEFT);
		}
		if (ui_clicked(u, uid("fg.cat", cat), rect_isect(hr, clip))) /* the visible part only */ g_gal.cat_open[cat] = !g_gal.cat_open[cat];
		y += hdr_h + S(u, 4);
		if (!g_gal.cat_open[cat]) continue;
		int col = 0;
		for (int fk = 0; fk < FG_FILTER_COUNT; fk++) {
			const GalleryFilterDef *def = fg_filter_def((GalleryFilterKind)fk);
			if ((int)def->cat != cat) continue;
			Rect tr = rect_xywh(clip.x0 + S(u, 6) + col * (col_w + S(u, 6)), y, col_w, tile_h);
			bool active = cur->filter == (GalleryFilterKind)fk;
			if (tr.y1 >= clip.y0 && tr.y0 <= clip.y1) {
				bool hov = ui_hover(u, rect_isect(tr, clip));
				fill_rrect(&u->fb, tr, 3.0f, active ? u->t.row_selected : (hov ? u->t.hover : u->t.card));
				stroke_rrect(&u->fb, tr, 3.0f, 1.0f, active ? u->t.accent : u->t.field_border);
				Rect imr = rect_xywh(tr.x0 + (col_w - tw) / 2, tr.y0 + S(u, 4), tw, th);
				blit_thumb_u32(&u->fb, imr, gui_gallery_get_thumb((GalleryFilterKind)fk), FG_THUMB_W, FG_THUMB_H);
				draw_text(&u->fb, rect_make(tr.x0 + 2, imr.y1 + S(u, 2), tr.x1 - 2, tr.y1 - S(u, 2)), def->name, FONT_SMALL, active ? u->t.text : u->t.text_dim, ALIGN_CENTER);
			}
			if (ui_clicked(u, uid("fg.th", fk), rect_isect(tr, clip))) {
				fg_effect_default(cur, (GalleryFilterKind)fk);
				gui_gallery_apply_colors(cur);
				g_gal.dirty = true;
			}
			if (++col == 2) { col = 0; y += tile_h + S(u, 6); }
		}
		if (col != 0) y += tile_h + S(u, 6);
	}
	int max_scroll = imax(0, (y - y_start) - rect_h(clip) + S(u, 12));
	if (g_gal.browser_scroll > (float)max_scroll) g_gal.browser_scroll = (float)max_scroll;
	fb_reset_clip(&u->fb);
}

static void draw_params_pane(App *a, Rect pane, int *out_y_end) {
	Ui *u = &a->ui;
	GalleryEffect *cur = &g_gal.stack.effects[g_gal.sel_idx];
	const GalleryFilterDef *def = fg_filter_def(cur->filter);
	int py = pane.y0, rw = rect_w(pane);

	static const char *FILTER_NAMES[FG_FILTER_COUNT];
	static bool names_init = false;
	if (!names_init) {
		for (int i = 0; i < FG_FILTER_COUNT; i++) FILTER_NAMES[i] = fg_filter_def((GalleryFilterKind)i)->name;
		names_init = true;
	}
	int fsel = (int)cur->filter;
	Rect dr = rect_xywh(pane.x0, py, rw, S(u, 24));
	if (ui_dropdown(u, uid("fg.flt", 0), dr, FILTER_NAMES, FG_FILTER_COUNT, &fsel, NULL)) {
		fg_effect_default(cur, (GalleryFilterKind)fsel);
		gui_gallery_apply_colors(cur);
		g_gal.cat_open[fg_filter_def(cur->filter)->cat] = true;
		g_gal.dirty = true;
	}
	py += S(u, 32);

	for (int i = 0; i < def->n_params; i++) {
		const GalleryParamDef *p = &def->params[i];
		if (p->kind == FGP_RANGE) {
			draw_text(&u->fb, rect_xywh(pane.x0, py, rw - S(u, 52), S(u, 18)), p->label, FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
			float oldv = cur->vals[i];
			if (ui_number(u, uid("fg.pn", i), rect_xywh(pane.x1 - S(u, 52), py, S(u, 52), S(u, 18)), &cur->vals[i], p->min, p->max, 0.5f, "", 0) && cur->vals[i] != oldv)
				g_gal.dirty = true;
			py += S(u, 20);
			oldv = cur->vals[i];
			if (ui_slider(u, uid("fg.ps", i), rect_xywh(pane.x0, py, rw, S(u, 16)), &cur->vals[i], p->min, p->max, p->def, 0) && cur->vals[i] != oldv)
				g_gal.dirty = true;
			py += S(u, 22);
		} else if (p->kind == FGP_CHOICE) {
			int lbl_w = S(u, 96);
			draw_text(&u->fb, rect_xywh(pane.x0, py, lbl_w, S(u, 22)), p->label, FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
			const char *c_items[FG_MAX_CHOICES];
			for (int j = 0; j < p->n_choices; j++) c_items[j] = p->choices[j];
			int csel = iclamp((int)roundf(cur->vals[i]), 0, p->n_choices - 1);
			if (ui_dropdown(u, uid("fg.pc", i), rect_make(pane.x0 + lbl_w, py, pane.x1, py + S(u, 22)), c_items, p->n_choices, &csel, NULL)) {
				cur->vals[i] = (float)csel; g_gal.dirty = true;
			}
			py += S(u, 28);
		} else {
			bool flag = cur->vals[i] != 0.0f;
			if (ui_checkbox(u, uid("fg.pb", i), rect_xywh(pane.x0, py, rw, S(u, 20)), p->label, &flag)) {
				cur->vals[i] = flag ? 1.0f : 0.0f; g_gal.dirty = true;
			}
			py += S(u, 24);
		}
	}
	if (def->uses_glow_color) {
		draw_text(&u->fb, rect_xywh(pane.x0, py, S(u, 96), S(u, 22)), "Glow Color", FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
		Rect sw = rect_xywh(pane.x0 + S(u, 100), py + S(u, 2), S(u, 44), S(u, 18));
		fill_rrect(&u->fb, sw, 3.0f, color_f(cur->color));
		stroke_rrect(&u->fb, sw, 3.0f, 1.0f, u->t.field_border);
		if (ui_clicked(u, uid("fg.glow", g_gal.sel_idx), sw))
			app_open_color_for(a, cur->color, DLG_FILTER_GALLERY);
		py += S(u, 28);
	}
	*out_y_end = py + S(u, 4);
}

static void swap_effects(int a_idx, int b_idx) {
	GalleryEffect tmp = g_gal.stack.effects[a_idx];
	g_gal.stack.effects[a_idx] = g_gal.stack.effects[b_idx];
	g_gal.stack.effects[b_idx] = tmp;
}

static void draw_stack_pane(App *a, Rect area) {
	Ui *u = &a->ui;
	int hdr_h = S(u, 20), bar_h = S(u, 26);
	draw_text(&u->fb, rect_xywh(area.x0, area.y0, rect_w(area), hdr_h), "Effect Layers", FONT_SEMIBOLD, u->t.text_dim, ALIGN_LEFT);
	Rect box = rect_make(area.x0, area.y0 + hdr_h + S(u, 2), area.x1, area.y1 - bar_h - S(u, 4));
	fill_rrect(&u->fb, box, 4.0f, u->t.dock);
	stroke_rrect(&u->fb, box, 4.0f, 1.0f, u->t.field_border);
	Rect inner = rect_make(box.x0 + 1, box.y0 + 1, box.x1 - 1, box.y1 - 1);
	int rh = S(u, 24), n = g_gal.stack.n_effects;
	/* the list scrolls: the wheel, and the selection kept in view when it changes */
	int max_scroll = imax(0, n * rh + S(u, 4) - rect_h(inner));
	if (rect_contains(inner, u->mx, u->my) && u->wheel != 0.0f && !ui_popup_open(u))
		g_gal.stack_scroll -= u->wheel * (float)rh;
	if (g_gal.sel_idx != g_gal.stack_shown_sel) {
		int sy = S(u, 2) + (n - 1 - g_gal.sel_idx) * rh;
		if (sy < (int)g_gal.stack_scroll) g_gal.stack_scroll = (float)sy;
		else if (sy + rh > (int)g_gal.stack_scroll + rect_h(inner)) g_gal.stack_scroll = (float)(sy + rh - rect_h(inner));
		g_gal.stack_shown_sel = g_gal.sel_idx;
	}
	g_gal.stack_scroll = fminf(fmaxf(g_gal.stack_scroll, 0.0f), (float)max_scroll);
	fb_set_clip(&u->fb, inner);
	int ry = box.y0 + S(u, 2) - (int)lroundf(g_gal.stack_scroll);
	for (int i = n - 1; i >= 0; i--, ry += rh) {
		Rect row = rect_xywh(box.x0 + S(u, 2), ry, rect_w(box) - S(u, 4), rh);
		Rect vis = rect_isect(row, inner); /* clicks only where the row is drawn */
		if (rect_is_empty(vis)) continue;
		bool sel = (i == g_gal.sel_idx);
		fill_rect(&u->fb, row, sel ? u->t.row_selected : (ui_hover(u, vis) ? u->t.hover : u->t.dock));
		Rect eye = rect_xywh(row.x0 + S(u, 4), row.y0 + (rh - S(u, 18)) / 2, S(u, 18), S(u, 18));
		bool eye_in = eye.y0 >= inner.y0 && eye.y1 <= inner.y1; /* a cut eye is not a button */
		if (eye_in && ui_icon_button(u, uid("fg.eye", i), eye, g_gal.stack.effects[i].visible ? "eye" : "eye-off", false, true)) {
			g_gal.stack.effects[i].visible = !g_gal.stack.effects[i].visible;
			g_gal.dirty = true;
		}
		const char *nm = fg_filter_def(g_gal.stack.effects[i].filter)->name;
		draw_text(&u->fb, rect_make(eye.x1 + S(u, 4), row.y0, row.x1 - S(u, 4), row.y1), nm, FONT_SMALL, g_gal.stack.effects[i].visible ? u->t.text : u->t.text_faint, ALIGN_LEFT);
		if (ui_clicked(u, uid("fg.row", i), rect_isect(rect_make(eye.x1 + S(u, 2), row.y0, row.x1, row.y1), inner)))
			g_gal.sel_idx = i;
	}
	fb_reset_clip(&u->fb);
	int bx = area.x1 - S(u, 26), by = area.y1 - bar_h, bs = S(u, 24);
	bool can_del = g_gal.stack.n_effects > 1;
	if (ui_icon_button(u, uid("fg.del", 0), rect_xywh(bx, by, bs, bar_h), "trash", false, can_del)) {
		for (int i = g_gal.sel_idx; i + 1 < g_gal.stack.n_effects; i++)
			g_gal.stack.effects[i] = g_gal.stack.effects[i + 1];
		g_gal.stack.n_effects--;
		if (g_gal.sel_idx >= g_gal.stack.n_effects) g_gal.sel_idx = g_gal.stack.n_effects - 1;
		g_gal.dirty = true;
	}
	bx -= bs + S(u, 4);
	/* a Smart Filter stores at most FG_SMART_MAX_EFFECTS (its parameter slot is fixed): stop there */
	const Layer *al = a->s.doc ? doc_active(a->s.doc) : NULL;
	bool smart = g_gal.smart_layer >= 0 || (!g_gal.masked && al && al->kind == LAYER_SMART);
	bool can_add = g_gal.stack.n_effects < (smart ? FG_SMART_MAX_EFFECTS : FG_MAX_EFFECTS);
	if (ui_icon_button(u, uid("fg.add", 0), rect_xywh(bx, by, bs, bar_h), "plus", false, can_add)) {
		int n = g_gal.stack.n_effects;
		g_gal.stack.effects[n] = g_gal.stack.effects[g_gal.sel_idx];
		g_gal.stack.effects[n].visible = true;
		g_gal.stack.n_effects++;
		g_gal.sel_idx = n;
		g_gal.dirty = true;
	}
	bx -= bs + S(u, 4);
	if (ui_icon_button(u, uid("fg.dn", 0), rect_xywh(bx, by, bs, bar_h), "chevron-down", false, g_gal.sel_idx > 0)) {
		swap_effects(g_gal.sel_idx, g_gal.sel_idx - 1); g_gal.sel_idx--; g_gal.dirty = true;
	}
	bx -= bs + S(u, 4);
	if (ui_icon_button(u, uid("fg.up", 0), rect_xywh(bx, by, bs, bar_h), "chevron-up", false, g_gal.sel_idx + 1 < g_gal.stack.n_effects)) {
		swap_effects(g_gal.sel_idx, g_gal.sel_idx + 1); g_gal.sel_idx++; g_gal.dirty = true;
	}
}

void gui_dlg_filter_gallery(App *a) {
	if (!a || a->dialog != DLG_FILTER_GALLERY) return;
	if (a->dlg_color_dirty) { a->dlg_color_dirty = false; g_gal.dirty = true; }
	if (g_gal.dirty) gui_gallery_render_preview();
	Ui *u = &a->ui;
	int w = iclamp(u->fb.w - S(u, 40), S(u, 680), S(u, 980));
	int h = iclamp(u->fb.h - S(u, 40), S(u, 480), S(u, 660));
	int y = 0;
	Rect c = gui_dialog_begin(a, "Filter Gallery", w, h, &y);
	int pad = S(u, 12), footer_h = S(u, 44);
	Rect body = rect_make(c.x0 + pad, y, c.x1 - pad, c.y1 - footer_h);
	int bw = rect_w(body);
	int left_w = (bw * 44) / 100, mid_w = (bw * 27) / 100;
	Rect left_r = rect_make(body.x0, body.y0, body.x0 + left_w, body.y1);
	Rect mid_r = rect_make(left_r.x1 + S(u, 8), body.y0, left_r.x1 + S(u, 8) + mid_w, body.y1);
	Rect right_r = rect_make(mid_r.x1 + S(u, 8), body.y0, body.x1, body.y1);

	draw_preview_pane(a, left_r);
	draw_browser_pane(a, mid_r);
	int stack_y = right_r.y0;
	draw_params_pane(a, right_r, &stack_y);
	if (right_r.y1 - stack_y > S(u, 70))
		draw_stack_pane(a, rect_make(right_r.x0, stack_y, right_r.x1, right_r.y1));

	int res = gui_dialog_buttons(a, c, uid("fg.btn", 0));
	if (res == 2) gui_gallery_reset_stack();
	else if (res > 0) gui_gallery_commit(a);
	else if (res < 0) { gui_gallery_free(); a->dialog = DLG_NONE; }
}
