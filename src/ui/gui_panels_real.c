/* Real dock panel implementations (UX4, CPHOTO_PANELS_REAL): Navigator, Histogram, Info,
 * Swatches, Gradients, Patterns, Channels and History (with Snapshots). */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include "gui_dialog.h"
#include "gui_dlg_gradient.h"
#include "gui_grad_presets.h"
#include "ops.h"
#include <stdio.h>
#include <math.h>

static inline uint32_t nav_checker(uint32_t r, uint32_t g, uint32_t b, uint32_t a, int x, int y) {
	uint32_t chk = (((x / 6) ^ (y / 6)) & 1) ? 204u : 255u;
	uint32_t k = (chk * (255u - a) + 127u) / 255u;
	r += k; g += k; b += k;
	return 0xFF000000u | ((r > 255 ? 255 : r) << 16) | ((g > 255 ? 255 : g) << 8) | (b > 255 ? 255 : b);
}

static void nav_draw_thumb(App *a, Rect tr, const CompCache *c) {
	Ui *u = &a->ui;
	Rect clip = rect_isect(tr, rect_make(0, 0, u->fb.w, u->fb.h));
	if (rect_is_empty(clip) || c->levels <= 0 || !c->lvl[c->dense_from]) return;
	int tw = rect_w(tr), th = rect_h(tr);
	int lvl = c->dense_from;
	for (int k = c->dense_from + 1; k < c->levels; k++)
		if (c->lw[k] >= tw && c->lh[k] >= th) lvl = k;
	const uint8_t *src = c->lvl[lvl];
	int sw = c->lw[lvl], sh = c->lh[lvl];
	GdiFlush();
	for (int y = clip.y0; y < clip.y1; y++) {
		int sy = iclamp((int)(((double)(y - tr.y0) + 0.5) * sh / imax(1, th)), 0, sh - 1);
		const uint8_t *srow = src + (size_t)sy * sw * 4;
		uint32_t *dst = u->fb.px + (size_t)y * u->fb.w;
		for (int x = clip.x0; x < clip.x1; x++) {
			int sx = iclamp((int)(((double)(x - tr.x0) + 0.5) * sw / imax(1, tw)), 0, sw - 1);
			const uint8_t *p = srow + (size_t)sx * 4;
			dst[x] = nav_checker(p[0], p[1], p[2], p[3], x - tr.x0, y - tr.y0);
		}
	}
}

void gui_panels_real_navigator(App *a, Rect body) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	int pad = S(u, 8);
	Rect frame = rect_make(body.x0 + pad, body.y0 + pad, body.x1 - pad, body.y1 - pad - S(u, 32));
	fill_rect(&u->fb, frame, rgb(30, 30, 30));
	stroke_rrect(&u->fb, frame, u->t.radius_sm, 1, u->t.field_border);
	if (s->doc && rect_w(frame) > 16 && rect_h(frame) > 16) {
		double sc = fmin((double)(rect_w(frame) - S(u, 16)) / s->doc->w, (double)(rect_h(frame) - S(u, 16)) / s->doc->h);
		int tw = imax(1, (int)lround(s->doc->w * sc)), th = imax(1, (int)lround(s->doc->h * sc));
		Rect tr = rect_xywh(frame.x0 + (rect_w(frame) - tw) / 2, frame.y0 + (rect_h(frame) - th) / 2, tw, th);
		nav_draw_thumb(a, tr, &s->cache);
		stroke_rrect(&u->fb, tr, 0, 1, u->t.field_border);
		double vx0 = a->panx, vy0 = a->pany;
		double vx1 = vx0 + rect_w(a->canvas_r) / a->zoom, vy1 = vy0 + rect_h(a->canvas_r) / a->zoom;
		Rect vr = rect_make(tr.x0 + (int)lround(vx0 * sc), tr.y0 + (int)lround(vy0 * sc),
			tr.x0 + (int)lround(vx1 * sc), tr.y0 + (int)lround(vy1 * sc));
		vr = rect_isect(vr, rect_make(frame.x0 + 1, frame.y0 + 1, frame.x1 - 1, frame.y1 - 1));
		if (!rect_is_empty(vr)) {
			int b = imax(1, S(u, 2));
			Color red = rgb(255, 84, 84);
			fill_rect(&u->fb, rect_make(vr.x0, vr.y0, vr.x1, vr.y0 + b), red);
			fill_rect(&u->fb, rect_make(vr.x0, vr.y1 - b, vr.x1, vr.y1), red);
			fill_rect(&u->fb, rect_make(vr.x0, vr.y0, vr.x0 + b, vr.y1), red);
			fill_rect(&u->fb, rect_make(vr.x1 - b, vr.y0, vr.x1, vr.y1), red);
		}
		if (u->pressed && !u->press_consumed && ui_hover(u, frame)) { a->nav_drag = true; u->press_consumed = true; }
		if (a->nav_drag && u->down) {
			double cx = fclamp((u->mx - tr.x0) / sc, 0.0, (double)s->doc->w);
			double cy = fclamp((u->my - tr.y0) / sc, 0.0, (double)s->doc->h);
			a->panx = cx - rect_w(a->canvas_r) / (2.0 * a->zoom);
			a->pany = cy - rect_h(a->canvas_r) / (2.0 * a->zoom);
		}
		if (u->released) a->nav_drag = false;
		if (ui_hover(u, frame) && u->wheel != 0) {
			app_zoom_at(a, u->wheel > 0 ? 1.15 : 1.0 / 1.15, (a->canvas_r.x0 + a->canvas_r.x1) / 2, (a->canvas_r.y0 + a->canvas_r.y1) / 2, false);
			u->wheel = 0;
		}
	} else {
		draw_text(&u->fb, frame, "No document", FONT_SMALL, u->t.text_faint, ALIGN_CENTER);
	}
	int ry = body.y1 - S(u, 28), rh = S(u, 20), bh = S(u, 20);
	int cx0 = body.x0 + pad, cx1 = body.x1 - pad;
	ui_disabled_push(u, s->doc == NULL);
	float pct = (float)(a->zoom * 100.0);
	Rect zf = rect_xywh(cx0, ry, S(u, 52), rh);
	if (ui_number(u, uid("nav.pct", 0), zf, &pct, 1.0f, 6400.0f, 1.0f, "%", 0) == 2 && s->doc)
		app_zoom_at(a, pct / 100.0, (a->canvas_r.x0 + a->canvas_r.x1) / 2, (a->canvas_r.y0 + a->canvas_r.y1) / 2, true);
	Rect mbtn = rect_xywh(zf.x1 + S(u, 4), ry, bh, rh);
	if (ui_icon_button(u, uid("nav.out", 0), mbtn, "minus", false, s->doc != NULL)) app_command(a, "view.zoomOut");
	Rect pbtn = rect_xywh(cx1 - bh, ry, bh, rh);
	if (ui_icon_button(u, uid("nav.in", 0), pbtn, "plus", false, s->doc != NULL)) app_command(a, "view.zoomIn");
	Rect sl = rect_make(mbtn.x1 + S(u, 4), ry, pbtn.x0 - S(u, 4), ry + rh);
	float lz = log2f(fclamp((float)a->zoom, 0.01f, 64.0f));
	if (ui_slider(u, uid("nav.sl", 0), sl, &lz, log2f(0.01f), log2f(64.0f), 0.0f, 2) && s->doc)
		app_zoom_at(a, pow(2.0, (double)lz), (a->canvas_r.x0 + a->canvas_r.x1) / 2, (a->canvas_r.y0 + a->canvas_r.y1) / 2, true);
	ui_disabled_pop(u);
}

static void hist_recompute(App *a) {
	Session *s = &a->s;
	const CompCache *c = &s->cache;
	if (!s->doc || c->levels <= 0 || !c->lvl[c->dense_from]) return;
	memset(a->hist_bins, 0, sizeof a->hist_bins);
	int lvl = c->dense_from;
	for (int k = c->dense_from; k < c->levels; k++) {
		lvl = k;
		if ((int64_t)c->lw[k] * c->lh[k] <= 150000) break;
	}
	const uint8_t *px = c->lvl[lvl];
	int64_t np = (int64_t)c->lw[lvl] * c->lh[lvl];
	double sum[4] = { 0 }, sum2[4] = { 0 };
	int64_t cnt = 0;
	for (int64_t i = 0; i < np; i++, px += 4) {
		uint32_t r = px[0], g = px[1], b = px[2], al = px[3];
		if (al > 0 && al < 255) {
			r = iclamp((int)(r * 255u / al), 0, 255);
			g = iclamp((int)(g * 255u / al), 0, 255);
			b = iclamp((int)(b * 255u / al), 0, 255);
		} else if (al == 0) {
			r = g = b = 255;
		}
		int luma = iclamp((int)(0.299f * r + 0.587f * g + 0.114f * b + 0.5f), 0, 255);
		int vals[4] = { luma, (int)r, (int)g, (int)b };
		for (int ch = 0; ch < 4; ch++) {
			a->hist_bins[ch][vals[ch]]++;
			sum[ch] += vals[ch];
			sum2[ch] += (double)vals[ch] * vals[ch];
		}
		cnt++;
	}
	a->hist_px = (int64_t)s->doc->w * s->doc->h;
	for (int ch = 0; ch < 4; ch++) {
		double m = cnt > 0 ? sum[ch] / cnt : 0.0;
		double v = cnt > 0 ? fmax(0.0, sum2[ch] / cnt - m * m) : 0.0;
		a->hist_mean[ch] = (float)m;
		a->hist_std[ch] = (float)sqrt(v);
		int64_t acc = 0, half = cnt / 2;
		int med = 0;
		for (int b = 0; b < 256; b++) { acc += a->hist_bins[ch][b]; if (acc >= half) { med = b; break; } }
		a->hist_median[ch] = med;
	}
	a->hist_gen = c->generation;
	a->hist_doc_id = s->doc->id;
}

static uint32_t hist_peak(const uint32_t bins[256]) {
	uint32_t pk = 1;
	for (int i = 1; i < 255; i++) if (bins[i] > pk) pk = bins[i];
	if (pk == 1) for (int i = 0; i < 256; i++) if (bins[i] > pk) pk = bins[i];
	return pk;
}

void gui_panels_real_histogram(App *a, Rect body) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	int pad = S(u, 8);
	if (!s->doc) {
		draw_text(&u->fb, body, "No document", FONT_SMALL, u->t.text_faint, ALIGN_CENTER);
		return;
	}
	static double s_hist_ms = 0.0;
	if (a->hist_doc_id != s->doc->id) {
		hist_recompute(a);
		s_hist_ms = now_ms();
	} else if (a->hist_gen != s->cache.generation) {
		double now = now_ms();
		if (!(s->dragging || s->cache.edit_active) || now - s_hist_ms >= 150.0) {
			hist_recompute(a);
			s_hist_ms = now;
		}
	}
	static const char *CHS[5] = { "RGB", "Red", "Green", "Blue", "Luminosity" };
	Rect top = rect_xywh(body.x0 + pad, body.y0 + S(u, 6), S(u, 110), S(u, 22));
	ui_dropdown(u, uid("hist.ch", 0), top, CHS, 5, &a->hist_chan, NULL);
	Rect frame = rect_make(body.x0 + pad, top.y1 + S(u, 6), body.x1 - pad, body.y1 - S(u, 36));
	fill_rect(&u->fb, frame, rgb(24, 24, 24));
	stroke_rrect(&u->fb, frame, u->t.radius_sm, 1, u->t.field_border);
	int fw = rect_w(frame) - 2, fh = rect_h(frame) - 2;
	if (fw > 4 && fh > 4) {
		int ch_map = a->hist_chan == 0 ? 0 : (a->hist_chan == 4 ? 0 : a->hist_chan);
		uint32_t pk = a->hist_chan == 0 ? imax(hist_peak(a->hist_bins[1]), imax(hist_peak(a->hist_bins[2]), hist_peak(a->hist_bins[3]))) : hist_peak(a->hist_bins[ch_map]);
		Color col = a->hist_chan == 1 ? rgb(225, 80, 80) : a->hist_chan == 2 ? rgb(80, 200, 100) : a->hist_chan == 3 ? rgb(90, 145, 240) : rgb(200, 200, 205);
		for (int x = 0; x < fw; x++) {
			int b0 = (x * 256) / fw, b1 = imax(b0 + 1, ((x + 1) * 256) / fw);
			if (a->hist_chan == 0) {
				Color rgb_c[3] = { rgb(210, 65, 65), rgb(70, 195, 95), rgb(75, 130, 235) };
				for (int c = 0; c < 3; c++) {
					uint32_t v = 0;
					for (int b = b0; b < b1; b++) if (a->hist_bins[c + 1][b] > v) v = a->hist_bins[c + 1][b];
					int bh = iclamp((int)((double)v * fh / pk), 0, fh);
					if (bh > 0) fill_rect(&u->fb, rect_make(frame.x0 + 1 + x, frame.y1 - 1 - bh, frame.x0 + 2 + x, frame.y1 - 1), rgb_c[c]);
				}
			} else {
				uint32_t v = 0;
				for (int b = b0; b < b1; b++) if (a->hist_bins[ch_map][b] > v) v = a->hist_bins[ch_map][b];
				int bh = iclamp((int)((double)v * fh / pk), 0, fh);
				if (bh > 0) fill_rect(&u->fb, rect_make(frame.x0 + 1 + x, frame.y1 - 1 - bh, frame.x0 + 2 + x, frame.y1 - 1), col);
			}
		}
	}
	int st_idx = a->hist_chan == 0 || a->hist_chan == 4 ? 0 : a->hist_chan;
	char line1[96], line2[96];
	snprintf(line1, sizeof line1, "Mean: %.1f   Std Dev: %.1f", a->hist_mean[st_idx], a->hist_std[st_idx]);
	snprintf(line2, sizeof line2, "Median: %d   Pixels: %lld", a->hist_median[st_idx], (long long)a->hist_px);
	draw_text(&u->fb, rect_make(body.x0 + pad, frame.y1 + S(u, 2), body.x1 - pad, frame.y1 + S(u, 17)), line1, FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
	draw_text(&u->fb, rect_make(body.x0 + pad, frame.y1 + S(u, 17), body.x1 - pad, body.y1), line2, FONT_SMALL, u->t.text_faint, ALIGN_LEFT);
}

void gui_panels_real_info(App *a, Rect body) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	Document *d = s->doc;
	if (!d) { draw_text(&u->fb, body, "No document", FONT_SMALL, u->t.text_faint, ALIGN_CENTER); return; }
	int dx = -1, dy = -1;
	bool has_pt = false, has_px = false;
	uint8_t pr = 0, pg = 0, pb = 0;
	if (rect_contains(a->canvas_r, u->mx, u->my)) {
		double fdx, fdy;
		app_scr_to_doc(a, u->mx + 0.5, u->my + 0.5, &fdx, &fdy);
		dx = (int)floor(fdx);
		dy = (int)floor(fdy);
		has_pt = true;
		if (dx >= 0 && dy >= 0 && dx < d->w && dy < d->h && s->cache.levels > 0) {
			uint8_t p[4];
			cache_px_copy(&s->cache, 0, dx, dy, p);
			if (p[3] > 0 && p[3] < 255) {
				pr = (uint8_t)iclamp(p[0] * 255 / p[3], 0, 255);
				pg = (uint8_t)iclamp(p[1] * 255 / p[3], 0, 255);
				pb = (uint8_t)iclamp(p[2] * 255 / p[3], 0, 255);
			} else if (p[3] == 255) {
				pr = p[0]; pg = p[1]; pb = p[2];
			} else {
				pr = pg = pb = 255;
			}
			has_px = true;
		}
	}
	float hsv[3] = { 0 };
	if (has_px) { float rgbf[3] = { pr / 255.0f, pg / 255.0f, pb / 255.0f }; rgb_to_hsv(rgbf, hsv); }
	char l1[4][32], r1[4][32];
	snprintf(l1[0], 32, has_px ? "%d" : "--", pr);
	snprintf(l1[1], 32, has_px ? "%d" : "--", pg);
	snprintf(l1[2], 32, has_px ? "%d" : "--", pb);
	snprintf(r1[0], 32, has_px ? "%d\xC2\xB0" : "--", (int)lroundf(hsv[0] * 360.0f));
	snprintf(r1[1], 32, has_px ? "%d%%" : "--", (int)lroundf(hsv[1] * 100.0f));
	snprintf(r1[2], 32, has_px ? "%d%%" : "--", (int)lroundf(hsv[2] * 100.0f));
	int pad = S(u, 10), mid = (body.x0 + body.x1) / 2, rh = S(u, 18), y = body.y0 + S(u, 8);
	const char *kl[3] = { "R:", "G:", "B:" }, *kr[3] = { "H:", "S:", "B:" };
	for (int i = 0; i < 3; i++) {
		draw_text(&u->fb, rect_make(body.x0 + pad, y, body.x0 + pad + S(u, 22), y + rh), kl[i], FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
		draw_text(&u->fb, rect_make(body.x0 + pad + S(u, 22), y, mid - S(u, 4), y + rh), l1[i], FONT_SMALL, u->t.text, ALIGN_LEFT);
		draw_text(&u->fb, rect_make(mid, y, mid + S(u, 22), y + rh), kr[i], FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
		draw_text(&u->fb, rect_make(mid + S(u, 22), y, body.x1 - pad, y + rh), r1[i], FONT_SMALL, u->t.text, ALIGN_LEFT);
		y += rh;
	}
	y += S(u, 4);
	fill_rect(&u->fb, rect_make(body.x0 + pad, y, body.x1 - pad, y + 1), u->t.separator);
	y += S(u, 6);
	Rect sb = d->has_selection ? rect_isect(surface_tile_bounds(&d->selection), doc_bounds(d)) : rect_make(0, 0, 0, 0);
	bool has_wh = d->has_selection && !rect_is_empty(sb);
	char xb[24], yb[24], wb[24], hb[24], db[64];
	snprintf(xb, sizeof xb, has_pt ? "%d px" : "--", dx);
	snprintf(yb, sizeof yb, has_pt ? "%d px" : "--", dy);
	snprintf(wb, sizeof wb, has_wh ? "%d px" : "--", rect_w(sb));
	snprintf(hb, sizeof hb, has_wh ? "%d px" : "--", rect_h(sb));
	draw_text(&u->fb, rect_make(body.x0 + pad, y, body.x0 + pad + S(u, 22), y + rh), "X:", FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
	draw_text(&u->fb, rect_make(body.x0 + pad + S(u, 22), y, mid - S(u, 4), y + rh), xb, FONT_SMALL, u->t.text, ALIGN_LEFT);
	draw_text(&u->fb, rect_make(mid, y, mid + S(u, 22), y + rh), "W:", FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
	draw_text(&u->fb, rect_make(mid + S(u, 22), y, body.x1 - pad, y + rh), wb, FONT_SMALL, u->t.text, ALIGN_LEFT);
	y += rh;
	draw_text(&u->fb, rect_make(body.x0 + pad, y, body.x0 + pad + S(u, 22), y + rh), "Y:", FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
	draw_text(&u->fb, rect_make(body.x0 + pad + S(u, 22), y, mid - S(u, 4), y + rh), yb, FONT_SMALL, u->t.text, ALIGN_LEFT);
	draw_text(&u->fb, rect_make(mid, y, mid + S(u, 22), y + rh), "H:", FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
	draw_text(&u->fb, rect_make(mid + S(u, 22), y, body.x1 - pad, y + rh), hb, FONT_SMALL, u->t.text, ALIGN_LEFT);
	y += rh + S(u, 4);
	snprintf(db, sizeof db, "Doc: %d \xC3\x97 %d px", d->w, d->h);
	draw_text(&u->fb, rect_make(body.x0 + pad, y, body.x1 - pad, y + rh), db, FONT_SMALL, u->t.text_faint, ALIGN_LEFT);
}

static const uint32_t REAL_SWATCHES[] = {
	0x000000, 0x404040, 0x808080, 0xC0C0C0, 0xFFFFFF, 0xED1C24, 0xF26522, 0xFFF200, 0x8DC63F, 0x00A651,
	0x00A99D, 0x00AEEF, 0x0072BC, 0x2E3192, 0x662D91, 0x92278F, 0xEC008C, 0xED145B, 0x8C6239, 0xC69C6D,
	0xF5D0A9, 0x754C24, 0x3C2415, 0xFFE4C4,
};

void gui_panels_real_swatches(App *a, Rect body) {
	Ui *u = &a->ui;
	int base_n = (int)(sizeof REAL_SWATCHES / sizeof REAL_SWATCHES[0]);
	int total = base_n + a->n_user_swatches;
	int cs = S(u, 22), gap = S(u, 4), pad = S(u, 10);
	int cols = imax(1, (rect_w(body) - pad * 2) / (cs + gap));
	for (int i = 0; i < total; i++) {
		Rect sr = rect_xywh(body.x0 + pad + (i % cols) * (cs + gap), body.y0 + pad + (i / cols) * (cs + gap), cs, cs);
		if (sr.y1 > body.y1 - S(u, 34)) break;
		uint32_t v = i < base_n ? REAL_SWATCHES[i] : a->user_swatches[i - base_n];
		Color c = rgb((v >> 16) & 255, (v >> 8) & 255, v & 255);
		fill_rect(&u->fb, sr, c);
		if (i == a->sel_swatch) stroke_rrect(&u->fb, sr, 0, 2, u->t.text);
		else stroke_rrect(&u->fb, sr, 0, 1, u->t.field_border);
		if (ui_clicked(u, uid("sw.c", i), sr)) {
			a->sel_swatch = i;
			float *dst = (u->mods & (KMOD_ALT | KMOD_CTRL)) ? a->s.bg : a->s.fg;
			dst[0] = ((v >> 16) & 255) / 255.0f;
			dst[1] = ((v >> 8) & 255) / 255.0f;
			dst[2] = (v & 255) / 255.0f;
			dst[3] = 1.0f;
		}
	}
	int by = body.y1 - S(u, 30), bx = body.x0 + pad;
	if (ui_icon_button(u, uid("sw.add", 0), rect_xywh(bx, by, S(u, 24), S(u, 24)), "square-plus", false, a->n_user_swatches < 32)) {
		uint32_t r = (uint32_t)(fclamp(a->s.fg[0], 0, 1) * 255 + 0.5f);
		uint32_t g = (uint32_t)(fclamp(a->s.fg[1], 0, 1) * 255 + 0.5f);
		uint32_t b = (uint32_t)(fclamp(a->s.fg[2], 0, 1) * 255 + 0.5f);
		a->user_swatches[a->n_user_swatches++] = (r << 16) | (g << 8) | b;
		a->sel_swatch = base_n + a->n_user_swatches - 1;
	}
	bx += S(u, 28);
	bool can_del = a->sel_swatch >= base_n && a->sel_swatch < total;
	if (ui_icon_button(u, uid("sw.del", 0), rect_xywh(bx, by, S(u, 24), S(u, 24)), "trash", false, can_del)) {
		int ui_idx = a->sel_swatch - base_n;
		memmove(&a->user_swatches[ui_idx], &a->user_swatches[ui_idx + 1], sizeof(uint32_t) * (size_t)(a->n_user_swatches - ui_idx - 1));
		a->n_user_swatches--;
		a->sel_swatch = -1;
	}
}

void gui_panels_real_gradients(App *a, Rect body) {
	Ui *u = &a->ui;
	grad_presets_init();
	static int last_idx = -1, ctx_idx = -1, ren_idx = -1, scroll = 0;
	static double last_ms = 0;
	static Rect ctx_r;
	static char ren_buf[48];
	int n = grad_presets_count(), rh = S(u, 26), hh = S(u, 18), pad = S(u, 8);
	int foot_h = S(u, 30), list_y1 = body.y1 - foot_h;
	const char *prev_g = "";
	int total_h = pad;
	for (int i = 0; i < n; i++) {
		const GradPreset *p = grad_presets_get(i);
		if (p && strcmp(p->group, prev_g) != 0) { total_h += hh; prev_g = p->group; }
		total_h += rh;
	}
	int view_h = imax(1, list_y1 - body.y0);
	if (ui_hover(u, rect_make(body.x0, body.y0, body.x1, list_y1)) && u->wheel != 0.0f)
		scroll -= (int)lroundf(u->wheel * (float)rh * 2.0f);
	scroll = iclamp(scroll, 0, imax(0, total_h - view_h));

	int cy = body.y0 + pad - scroll;
	prev_g = "";
	/* rows scrolled past either edge are cut, and take clicks only where they are drawn */
	Rect list = rect_make(body.x0, body.y0, body.x1, list_y1), outer_clip = u->fb.clip;
	fb_set_clip(&u->fb, rect_isect(list, outer_clip));
	for (int i = 0; i < n; i++) {
		const GradPreset *p = grad_presets_get(i);
		if (p && strcmp(p->group, prev_g) != 0) {
			Rect hdr = rect_xywh(body.x0 + pad, cy, rect_w(body) - pad * 2, hh);
			if (hdr.y1 > body.y0 && hdr.y0 < list_y1)
				draw_text(&u->fb, hdr, p->group, FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
			cy += hh;
			prev_g = p->group;
		}
		Rect row = rect_xywh(body.x0 + pad, cy, rect_w(body) - pad * 2, rh - S(u, 4));
		cy += rh;
		if (row.y1 <= body.y0) continue;
		if (row.y0 >= list_y1) break;
		Rect hit = rect_isect(row, list);
		if (ren_idx == i) {
			bool comm = false;
			ui_text_field(u, uid("gr.ren", i), row, ren_buf, (int)sizeof ren_buf, &comm);
			if (comm || ui_key(u, VK_RETURN)) { grad_presets_rename(i, ren_buf); ren_idx = -1; }
			else if (ui_key(u, VK_ESCAPE)) ren_idx = -1;
			continue;
		}
		FxGradient pg;
		grad_presets_resolve(a, i, &pg);
		grad_draw_ramp_rect(u, row, &pg, a->grad_preset == i);
		if (p) ui_tip(u, ui_hover(u, hit), uid("gr.tip", i), hit, p->name);
		if (u->rpressed && !u->press_consumed && rect_contains(hit, u->mx, u->my) && p && !p->builtin) {
			u->press_consumed = true;
			ctx_idx = i;
			ctx_r = rect_xywh(u->mx, u->my, S(u, 90), S(u, 48));
		}
		if (ui_clicked(u, uid("gr.p", i), hit)) {
			double now = (double)plat_ticks() * 1000.0 / (double)plat_tick_freq();
			if (last_idx == i && (now - last_ms) < 420.0) {
				last_idx = -1;
				gui_open_gradient_editor(a, (p && !p->builtin) ? GRAD_TARGET_PRESET : GRAD_TARGET_TOOL,
					NULL, -1, i, DLG_NONE, false);
			} else {
				last_idx = i; last_ms = now;
				a->grad_preset = i;
				grad_apply_to_active_target(a, &pg, true);
			}
		}
	}
	fb_set_clip(&u->fb, outer_clip);
	fill_rect(&u->fb, rect_make(body.x0, list_y1, body.x1, body.y1), u->t.dock);
	Rect add_btn = rect_xywh(body.x0 + pad, body.y1 - S(u, 26), S(u, 24), S(u, 22));
	if (ui_icon_button(u, uid("gr.add", 0), add_btn, "square-plus", false, n < GRAD_PRESET_MAX)) {
		FxGradient cur = { 0 };
		Document *d = a->s.doc;
		const Layer *l = d ? doc_active(d) : NULL;
		if (l && l->kind == LAYER_ADJUSTMENT && l->adjust.kind == ADJ_GRADIENT_MAP) grad_from_adjust(&l->adjust, &cur);
		else if (l && l->kind == LAYER_FILL && l->fill_kind == FILL_GRADIENT) cur = l->fill_grad;
		else if (a->s.grad.has_custom && a->s.grad.custom.nc >= 2) cur = a->s.grad.custom;
		else grad_presets_resolve(a, iclamp(a->grad_preset, 0, n - 1), &cur);
		char nm[48]; snprintf(nm, sizeof nm, "Preset %d", n + 1);
		a->grad_preset = grad_presets_add(nm, &cur);
	}
	if (ctx_idx >= 0) {
		fill_rrect(&u->fb, ctx_r, u->t.radius_sm, u->t.card);
		stroke_rrect(&u->fb, ctx_r, u->t.radius_sm, 1.0f, u->t.field_border);
		Rect r_ren = rect_xywh(ctx_r.x0 + 2, ctx_r.y0 + 2, rect_w(ctx_r) - 4, S(u, 21));
		Rect r_del = rect_xywh(ctx_r.x0 + 2, ctx_r.y0 + S(u, 24), rect_w(ctx_r) - 4, S(u, 21));
		if (ui_text_button(u, uid("gr.cren", 0), r_ren, "Rename", false, true)) {
			const GradPreset *cp = grad_presets_get(ctx_idx);
			snprintf(ren_buf, sizeof ren_buf, "%s", cp ? cp->name : "");
			u->focus = uid("gr.ren", ctx_idx);
			snprintf(u->edit, sizeof u->edit, "%s", ren_buf);
			u->edit_fresh = true;
			ren_idx = ctx_idx; ctx_idx = -1;
		} else if (ui_text_button(u, uid("gr.cdel", 0), r_del, "Delete", false, true)) {
			grad_presets_delete(ctx_idx);
			if (a->grad_preset >= grad_presets_count()) a->grad_preset = grad_presets_count() - 1;
			ctx_idx = -1;
		} else if (u->pressed && !u->press_consumed && !rect_contains(ctx_r, u->mx, u->my)) {
			ctx_idx = -1;
		}
	}
}

void gui_panels_real_patterns(App *a, Rect body) {
	Ui *u = &a->ui;
	static const char *PN[6] = { "Checker", "Diagonal", "Grid", "Dots", "Bricks", "Noise" };
	int cs = S(u, 42), gap = S(u, 6), pad = S(u, 10);
	int cols = imax(1, (rect_w(body) - pad * 2) / (cs + gap));
	for (int i = 0; i < 6; i++) {
		Rect sr = rect_xywh(body.x0 + pad + (i % cols) * (cs + gap), body.y0 + pad + (i / cols) * (cs + gap), cs, cs);
		fill_rect(&u->fb, sr, u->t.field);
		for (int py = 0; py < cs; py += 4) {
			for (int px = 0; px < cs; px += 4) {
				bool hit = i == 0 ? (((px / 8) + (py / 8)) & 1) == 0
					: i == 1 ? (((px + py) / 4) % 3) == 0
					: i == 2 ? (px % 12 == 0 || py % 12 == 0)
					: i == 3 ? ((px % 12 == 4) && (py % 12 == 4))
					: i == 4 ? (py % 12 == 0 || ((px + (py / 12) * 8) % 16) == 0)
					: (((px * 7 + py * 13) & 3) == 0);
				if (hit) fill_rect(&u->fb, rect_xywh(sr.x0 + px, sr.y0 + py, 4, 4), u->t.text_faint);
			}
		}
		stroke_rrect(&u->fb, sr, u->t.radius_sm, a->pat_preset == i ? 2.0f : 1.0f, a->pat_preset == i ? u->t.accent : u->t.field_border);
		if (ui_clicked(u, uid("pat.p", i), sr)) {
			a->pat_preset = i;
			Document *d = a->s.doc;
			if (d && doc_active(d) && doc_active(d)->kind == LAYER_FILL && doc_active(d)->fill_kind == FILL_PATTERN) {
				Layer src = *doc_active(d);
				src.fill_pat_kind = i % PAT_COUNT;
				layer_fill_set(&a->s, d->active, &src, true);
			} else if (d) {
				snprintf(a->s.status, sizeof a->s.status, "Pattern: %s", PN[i]);
			}
		}
	}
}

typedef struct {
	uint64_t doc_id, ver;
	int ch_id, tw, th;
	uint8_t *gray;
} ChanThumb;

static ChanThumb g_ct[32];

static const uint8_t *chan_thumb_get(const Document *d, int ch_id, const Surface *sf, int tw, int th) {
	int slot = -1;
	for (int i = 0; i < 32; i++) {
		if (g_ct[i].gray && g_ct[i].doc_id == d->id && g_ct[i].ch_id == ch_id) { slot = i; break; }
		if (slot < 0 && !g_ct[i].gray) slot = i;
	}
	if (slot < 0) slot = (ch_id & 31);
	ChanThumb *ct = &g_ct[slot];
	if (ct->gray && ct->doc_id == d->id && ct->ch_id == ch_id && ct->ver == sf->ver && ct->tw == tw && ct->th == th)
		return ct->gray;
	ct->gray = xrealloc(ct->gray, (size_t)tw * th);
	ct->doc_id = d->id; ct->ch_id = ch_id; ct->ver = sf->ver; ct->tw = tw; ct->th = th;
	for (int py = 0; py < th; py++) {
		int sy = iclamp((int)((double)py * d->h / th), 0, d->h - 1);
		for (int px = 0; px < tw; px++) {
			int sx = iclamp((int)((double)px * d->w / tw), 0, d->w - 1);
			ct->gray[py * tw + px] = (uint8_t)iclamp((int)(surface_sample0(sf, sx, sy) * 255.0f + 0.5f), 0, 255);
		}
	}
	return ct->gray;
}

static bool draw_chan_row(App *a, Rect row, int ch_id, const char *label, bool eye_on, bool *eye_clicked, const Surface *thumb_sf) {
	Ui *u = &a->ui;
	Document *d = a->s.doc;
	bool sel = (session_active_channel(&a->s) == ch_id);
	if (sel) fill_rect(&u->fb, row, u->t.row_selected);
	else if (ui_hover(u, row)) fill_rect(&u->fb, row, u->t.hover);
	Rect er = rect_xywh(row.x0 + S(u, 4), row.y0 + (rect_h(row) - S(u, 20)) / 2, S(u, 22), S(u, 20));
	*eye_clicked = ui_icon_button(u, uid("ch.eye", ch_id + 1000), er, eye_on ? "eye" : "eye-off", false, true);
	Rect tr = rect_xywh(er.x1 + S(u, 4), row.y0 + S(u, 3), S(u, 20), rect_h(row) - S(u, 6));
	fill_rect(&u->fb, tr, thumb_sf ? rgb(15, 15, 15) : u->t.card);
	if (thumb_sf && d && rect_w(tr) > 2 && rect_h(tr) > 2) {
		int tw = rect_w(tr), th = rect_h(tr);
		const uint8_t *g = chan_thumb_get(d, ch_id, thumb_sf, tw, th);
		Rect dr = rect_isect(tr, u->fb.clip);
		for (int y = dr.y0; y < dr.y1; y++) {
			uint32_t *dst = u->fb.px + (size_t)y * u->fb.w + dr.x0;
			const uint8_t *src = g + (size_t)(y - tr.y0) * tw + (dr.x0 - tr.x0);
			for (int x = dr.x0; x < dr.x1; x++, dst++, src++) { uint32_t v = *src; *dst = 0xFF000000u | (v << 16) | (v << 8) | v; }
		}
	}
	stroke_rrect(&u->fb, tr, 0, 1, u->t.field_border);
	draw_text(&u->fb, rect_make(tr.x1 + S(u, 8), row.y0, row.x1 - S(u, 6), row.y1), label, FONT_BODY,
		sel ? u->t.text : u->t.text_dim, ALIGN_LEFT);
	return !*eye_clicked && ui_clicked(u, uid("ch.row", ch_id + 1000), row);
}

static void chan_footer(App *a, Rect ft, int sel_alpha) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	Document *d = s->doc;
	fill_rect(&u->fb, rect_make(ft.x0, ft.y0, ft.x1, ft.y0 + 1), u->t.separator);
	int by = ft.y0 + S(u, 4), bw = S(u, 24), bx = ft.x1 - S(u, 6) - bw;
	if (ui_icon_button(u, uid("ch.del", 0), rect_xywh(bx, by, bw, bw), "trash", false, sel_alpha >= 0)) {
		doc_remove_channel(d, sel_alpha);
		s->active_channel = -1;
		a->cview.doc_id = 0;
		history_push(s, "Delete Channel");
	}
	bx -= S(u, 28);
	if (ui_icon_button(u, uid("ch.new", 0), rect_xywh(bx, by, bw, bw), "square-plus", false, d && d->nchannels < MAX_ALPHA_CHANNELS)) {
		int idx = doc_add_channel(d, NULL, NULL);
		if (idx >= 0) {
			s->active_channel = 100 + idx;
			history_push(s, "New Channel");
		}
	}
	bx -= S(u, 28);
	if (ui_icon_button(u, uid("ch.sav", 0), rect_xywh(bx, by, bw, bw), "circle-dot", false, d && d->has_selection && d->nchannels < MAX_ALPHA_CHANNELS))
		engine_save_selection(s, NULL, -1, 0);
	bx -= S(u, 28);
	if (ui_icon_button(u, uid("ch.load", 0), rect_xywh(bx, by, bw, bw), "square-dashed", false, sel_alpha >= 0 || session_active_channel(s) == -2))
		engine_load_selection(s, sel_alpha >= 0 ? sel_alpha : -2, false, SEL_NEW);
}

void gui_panels_real_channels(App *a, Rect body) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	Document *d = s->doc;
	if (!d) { draw_text(&u->fb, body, "No document", FONT_SMALL, u->t.text_faint, ALIGN_CENTER); return; }
	int rh = S(u, 28), ft_h = S(u, 32);
	Rect list = rect_make(body.x0, body.y0, body.x1, body.y1 - ft_h);
	if (ui_hover(u, list) && u->wheel != 0) { a->chan_scroll -= (int)(u->wheel * rh); u->wheel = 0; }
	const Layer *act = doc_active(d);
	int nrows = 4 + (act && act->has_mask ? 1 : 0) + d->nchannels;
	a->chan_scroll = iclamp(a->chan_scroll, 0, imax(0, nrows * rh - rect_h(list)));
	fb_set_clip(&u->fb, list);
	int y = list.y0 + S(u, 4) - a->chan_scroll;
	const char *rgb_names[4] = { "RGB", "Red", "Green", "Blue" };
	for (int i = 0; i < 4; i++) {
		bool all_v = s->chan_rgb_vis[0] && s->chan_rgb_vis[1] && s->chan_rgb_vis[2];
		bool ec = false;
		if (draw_chan_row(a, rect_xywh(list.x0 + 4, y, rect_w(list) - 8, rh), i - 1, rgb_names[i], i == 0 ? all_v : s->chan_rgb_vis[i - 1], &ec, NULL)) {
			s->active_channel = i - 1;
			if (i == 0) s->chan_rgb_vis[0] = s->chan_rgb_vis[1] = s->chan_rgb_vis[2] = true;
			else { s->chan_rgb_vis[0] = (i == 1); s->chan_rgb_vis[1] = (i == 2); s->chan_rgb_vis[2] = (i == 3); }
			a->cview.doc_id = 0;
		} else if (ec) {
			if (i == 0) s->chan_rgb_vis[0] = s->chan_rgb_vis[1] = s->chan_rgb_vis[2] = !all_v;
			else s->chan_rgb_vis[i - 1] = !s->chan_rgb_vis[i - 1];
			a->cview.doc_id = 0;
		}
		y += rh;
	}
	if (act && act->has_mask) {
		bool ec = false;
		if (draw_chan_row(a, rect_xywh(list.x0 + 4, y, rect_w(list) - 8, rh), -2, "Layer Mask", s->mask_edit, &ec, &act->mask)) {
			s->active_channel = -2;
			if (u->mods & KMOD_CTRL) engine_load_selection(s, -2, false, SEL_NEW);
			else s->mask_edit = !s->mask_edit;
		} else if (ec) s->mask_edit = !s->mask_edit;
		y += rh;
	}
	for (int i = 0; i < d->nchannels; i++) {
		bool ec = false;
		if (draw_chan_row(a, rect_xywh(list.x0 + 4, y, rect_w(list) - 8, rh), 100 + i, d->channels[i].name, d->channels[i].visible, &ec, &d->channels[i].data)) {
			s->active_channel = 100 + i;
			if (u->mods & KMOD_CTRL) engine_load_selection(s, i, false, SEL_NEW);
		} else if (ec) {
			d->channels[i].visible = !d->channels[i].visible;
			a->cview.doc_id = 0;
		}
		y += rh;
	}
	fb_reset_clip(&u->fb);
	int ach = session_active_channel(s), sel_alpha = ach >= 100 ? ach - 100 : -1;
	chan_footer(a, rect_make(body.x0, body.y1 - ft_h, body.x1, body.y1), sel_alpha);
}

void gui_panels_real_history(App *a, Rect body) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	if (!s->doc) return;
	int rh = S(u, 24), ft_h = S(u, 30);
	Rect list = rect_make(body.x0, body.y0, body.x1, body.y1 - ft_h);
	int total = s->nsnaps + s->nhist;
	if (ui_hover(u, list) && u->wheel != 0) { a->hist_scroll -= u->wheel > 0 ? 2 : -2; u->wheel = 0; }
	int vis = imax(1, rect_h(list) / rh);
	a->hist_scroll = iclamp(a->hist_scroll, 0, imax(0, total - vis));
	fb_set_clip(&u->fb, list);
	for (int r = a->hist_scroll; r < total && r < a->hist_scroll + vis + 1; r++) {
		Rect row = rect_xywh(list.x0, list.y0 + (r - a->hist_scroll) * rh, rect_w(list), rh);
		if (r < s->nsnaps) {
			bool cur = (s->active_snap == r);
			if (cur) fill_rect(&u->fb, row, u->t.row_selected);
			else if (ui_hover(u, row)) fill_rect(&u->fb, row, u->t.hover);
			ui_icon(u, "scan", row.x0 + S(u, 16), (row.y0 + row.y1) / 2, S(u, 13), u->t.accent);
			draw_text(&u->fb, rect_make(row.x0 + S(u, 32), row.y0, row.x1 - S(u, 8), row.y1), s->snaps[r].name, FONT_BODY, u->t.text, ALIGN_LEFT);
			if (ui_clicked(u, uid("hsnap", r), row)) history_select_snapshot(s, r);
		} else {
			int i = r - s->nsnaps;
			bool cur = (s->active_snap < 0 && i == s->hist_pos);
			if (cur) fill_rect(&u->fb, row, u->t.row_selected);
			else if (ui_hover(u, row)) fill_rect(&u->fb, row, u->t.hover);
			Color tc = i > s->hist_pos ? u->t.text_faint : u->t.text;
			if (i == 0) ui_icon(u, "image", row.x0 + S(u, 16), (row.y0 + row.y1) / 2, S(u, 14), tc);
			draw_text(&u->fb, rect_make(row.x0 + S(u, 32), row.y0, row.x1 - S(u, 8), row.y1),
				i == 0 ? s->doc->name : s->hist[i].label, FONT_BODY, tc, ALIGN_LEFT);
			if (ui_clicked(u, uid("hist", i), row)) history_jump(s, i);
		}
	}
	fb_reset_clip(&u->fb);
	Rect ft = rect_make(body.x0, body.y1 - ft_h, body.x1, body.y1);
	fill_rect(&u->fb, rect_make(ft.x0, ft.y0, ft.x1, ft.y0 + 1), u->t.separator);
	int by = ft.y0 + S(u, 3), bw = S(u, 24);
	if (ui_icon_button(u, uid("hist.snap", 0), rect_xywh(ft.x1 - S(u, 60), by, bw, bw), "scan", false, s->nsnaps < MAX_SNAPSHOTS)) {
		if (!history_new_snapshot(s, NULL)) app_post_toast(a, "Snapshots", "Maximum snapshots reached (8)", true);
	}
	bool can_del = s->active_snap >= 0;
	if (ui_icon_button(u, uid("hist.del", 0), rect_xywh(ft.x1 - S(u, 32), by, bw, bw), "trash", false, can_del))
		history_delete_snapshot(s, s->active_snap);
}
