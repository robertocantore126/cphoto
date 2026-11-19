/* The Properties group (Properties | Adjustments), docked like PhotoCraft's Pro workspace
 * (panels/properties.rs). Properties shows the active adjustment layer: a header with its kind,
 * then one row per parameter, a label with a value field and a slider under it
 * (widgets::slider_row), and a footer like Photoshop's (clip, reset, visibility, delete).
 * Adjustments is the grid of one-click adjustment layers (properties.rs adjustments_grid).
 * Every change applies live; a finished drag, a typed value or a reset is one history step. */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include "gui_dialog.h"
#include "gui_dlg_gradient.h"
#include "gui_grad_presets.h"
#include "trace/trace.h"
#include <stdio.h>

typedef struct {
	const char *label;
	float *v;       /* the parameter as stored */
	float lo, hi;   /* range as shown */
	float scale;    /* shown = stored * scale (Levels stores 0..1 and shows 0..255) */
	int decimals;
	const char *suffix;
} Row;

#define MAX_ROWS 6

/* The rows of kind a->kind; `sel` is the Levels channel or the Color Balance tone. Ranges and
 * labels are PhotoCraft's (engine adjust_params.rs, ui adjust_editors). */
static int rows_for(Adjust *a, int sel, Row *r) {
	LevelsChannel *lv = &a->levels[iclamp(sel, 0, 3)];
	float *bal = a->balance[iclamp(sel, 0, 2)];
	static const char *BW[6] = { "Reds", "Yellows", "Greens", "Cyans", "Blues", "Magentas" };
	int n = 0;
	switch (a->kind) {
	case ADJ_EXPOSURE:
		r[n++] = (Row){ "Exposure", &a->exposure, -20, 20, 1, 2, "" };
		r[n++] = (Row){ "Offset", &a->exposure_offset, -0.5f, 0.5f, 1, 4, "" };
		r[n++] = (Row){ "Gamma Correction", &a->exposure_gamma, 0.01f, 9.99f, 1, 2, "" };
		break;
	case ADJ_VIBRANCE:
		r[n++] = (Row){ "Vibrance", &a->vibrance, -100, 100, 1, 0, "" };
		r[n++] = (Row){ "Saturation", &a->vibrance_saturation, -100, 100, 1, 0, "" };
		break;
	case ADJ_COLOR_BALANCE:
		r[n++] = (Row){ "Cyan / Red", &bal[0], -100, 100, 1, 0, "" };
		r[n++] = (Row){ "Magenta / Green", &bal[1], -100, 100, 1, 0, "" };
		r[n++] = (Row){ "Yellow / Blue", &bal[2], -100, 100, 1, 0, "" };
		break;
	case ADJ_BLACK_WHITE:
		for (int i = 0; i < 6; i++) r[n++] = (Row){ BW[i], &a->bw[i], -200, 300, 1, 0, "%" };
		break;
	case ADJ_PHOTO_FILTER:
		r[n++] = (Row){ "Density", &a->filter_density, 0, 100, 100, 0, "%" };
		break;
	case ADJ_CHANNEL_MIXER: {
		float *m = a->mixer[a->mixer_mono ? 0 : iclamp(sel, 0, 2)];
		r[n++] = (Row){ "Red", &m[0], -200, 200, 100, 0, "%" };
		r[n++] = (Row){ "Green", &m[1], -200, 200, 100, 0, "%" };
		r[n++] = (Row){ "Blue", &m[2], -200, 200, 100, 0, "%" };
		r[n++] = (Row){ "Constant", &m[3], -200, 200, 100, 0, "%" };
		break;
	}
	case ADJ_SELECTIVE_COLOR: {
		float *m = a->sel[iclamp(sel, 0, 8)];
		r[n++] = (Row){ "Cyan", &m[0], -100, 100, 1, 0, "%" };
		r[n++] = (Row){ "Magenta", &m[1], -100, 100, 1, 0, "%" };
		r[n++] = (Row){ "Yellow", &m[2], -100, 100, 1, 0, "%" };
		r[n++] = (Row){ "Black", &m[3], -100, 100, 1, 0, "%" };
		break;
	}
	case ADJ_POSTERIZE:
		r[n++] = (Row){ "Levels", &a->posterize, 2, 255, 1, 0, "" };
		break;
	case ADJ_THRESHOLD:
		r[n++] = (Row){ "Threshold Level", &a->threshold, 1, 255, 255, 0, "" };
		break;
	case ADJ_BRIGHTNESS_CONTRAST: /* Photoshop's modern ranges (adjust_editors/basic.rs) */
		r[n++] = (Row){ "Brightness", &a->brightness, -150, 150, 1, 0, "" };
		r[n++] = (Row){ "Contrast", &a->contrast, -50, 100, 1, 0, "" };
		break;
	case ADJ_LEVELS:
		r[n++] = (Row){ "Input Black", &lv->in_black, 0, 253, 255, 0, "" };
		r[n++] = (Row){ "Gamma", &lv->gamma, 0.1f, 9.99f, 1, 2, "" };
		r[n++] = (Row){ "Input White", &lv->in_white, 2, 255, 255, 0, "" };
		r[n++] = (Row){ "Output Black", &lv->out_black, 0, 255, 255, 0, "" };
		r[n++] = (Row){ "Output White", &lv->out_white, 0, 255, 255, 0, "" };
		break;
	case ADJ_HUE_SATURATION:
		if (sel > 0) { /* one colour range's own three sliders */
			HueRangePara *hr = &a->hs_range[iclamp(sel - 1, 0, 5)];
			r[n++] = (Row){ "Hue", &hr->hue, -180, 180, 1, 0, "\xC2\xB0" };
			r[n++] = (Row){ "Saturation", &hr->saturation, -100, 100, 1, 0, "" };
			r[n++] = (Row){ "Lightness", &hr->lightness, -100, 100, 1, 0, "" };
			break;
		}
		/* Colorize paints a hue from 0 to 360 instead of shifting it */
		r[n++] = (Row){ "Hue", &a->hue, a->hs_colorize ? 0.0f : -180.0f, a->hs_colorize ? 360.0f : 180.0f, 1, 0, "\xC2\xB0" };
		r[n++] = (Row){ "Saturation", &a->saturation, a->hs_colorize ? 0.0f : -100.0f, 100, 1, 0, "" };
		r[n++] = (Row){ "Lightness", &a->lightness, -100, 100, 1, 0, "" };
		break;
	default: break;
	}
	return n;
}

/* The Adjustments grid and the footer menu, in PhotoCraft's order; the icon is also the
 * Properties header's kind icon. */
static const struct { AdjustKind kind; const char *icon, *cmd; } KINDS[] = {
	{ ADJ_BRIGHTNESS_CONTRAST, "sun", "layer.adjustment.brightnessContrast" },
	{ ADJ_LEVELS, "gauge", "layer.adjustment.levels" },
	{ ADJ_CURVES, "pen-tool", "layer.adjustment.curves" },
	{ ADJ_EXPOSURE, "scan", "layer.adjustment.exposure" },
	{ ADJ_VIBRANCE, "sparkles", "layer.adjustment.vibrance" },
	{ ADJ_HUE_SATURATION, "droplet", "layer.adjustment.hueSaturation" },
	{ ADJ_COLOR_BALANCE, "blend", "layer.adjustment.colorBalance" },
	{ ADJ_BLACK_WHITE, "contrast", "layer.adjustment.blackWhite" },
	{ ADJ_PHOTO_FILTER, "swatch-book", "layer.adjustment.photoFilter" },
	{ ADJ_CHANNEL_MIXER, "palette", "layer.adjustment.channelMixer" },
	{ ADJ_SELECTIVE_COLOR, "blend", "layer.adjustment.selectiveColor" },
	{ ADJ_GRADIENT_MAP, "gradient", "layer.adjustment.gradientMap" },
	{ ADJ_COLOR_LOOKUP, "palette", "layer.adjustment.colorLookup" },
	{ ADJ_INVERT, "squares-subtract", "layer.adjustment.invert" },
	{ ADJ_POSTERIZE, "layers", "layer.adjustment.posterize" },
	{ ADJ_THRESHOLD, "square", "layer.adjustment.threshold" },
	{ ADJ_DESATURATE, "circle-dashed", "layer.adjustment.desaturate" }, /* cphoto's own, after PhotoCraft's */
};
#define NKINDS ((int)(sizeof KINDS / sizeof KINDS[0]))

static const char *kind_icon(AdjustKind k) {
	for (int i = 0; i < NKINDS; i++) if (KINDS[i].kind == k) return KINDS[i].icon;
	return "adjustment-layer";
}

/* Levels keeps the input black two levels under the input white. */
static void levels_order(Adjust *a, int ch) {
	LevelsChannel *lv = &a->levels[ch];
	if (lv->in_white - lv->in_black < 2.0f / 255.0f) lv->in_black = fmaxf(0, lv->in_white - 2.0f / 255.0f);
}

static void draw_note(App *a, Rect r, const char *text) {
	draw_text(&a->ui.fb, r, text, FONT_BODY, a->ui.t.text_dim, ALIGN_CENTER);
}

/* ---- Photo Filter ---- */

/* PhotoCraft's filter presets (engine adjust_params.rs PHOTO_FILTERS); "Color" keeps the current
 * colour, as Photoshop's Custom entry does. */
static const struct { const char *label; float rgb[3]; } FILTERS[] = {
	{ "Warming Filter (85)", { 236.0f / 255.0f, 138.0f / 255.0f, 0.0f } },
	{ "Warming Filter (LBA)", { 250.0f / 255.0f, 150.0f / 255.0f, 0.0f } },
	{ "Warming Filter (81)", { 235.0f / 255.0f, 177.0f / 255.0f, 19.0f / 255.0f } },
	{ "Cooling Filter (80)", { 0.0f, 109.0f / 255.0f, 1.0f } },
	{ "Cooling Filter (LBB)", { 0.0f, 93.0f / 255.0f, 1.0f } },
	{ "Cooling Filter (82)", { 0.0f, 181.0f / 255.0f, 1.0f } },
	{ "Red", { 234.0f / 255.0f, 26.0f / 255.0f, 26.0f / 255.0f } },
	{ "Orange", { 243.0f / 255.0f, 132.0f / 255.0f, 23.0f / 255.0f } },
	{ "Yellow", { 249.0f / 255.0f, 227.0f / 255.0f, 28.0f / 255.0f } },
	{ "Green", { 25.0f / 255.0f, 201.0f / 255.0f, 25.0f / 255.0f } },
	{ "Cyan", { 29.0f / 255.0f, 203.0f / 255.0f, 234.0f / 255.0f } },
	{ "Blue", { 29.0f / 255.0f, 53.0f / 255.0f, 234.0f / 255.0f } },
	{ "Violet", { 155.0f / 255.0f, 29.0f / 255.0f, 234.0f / 255.0f } },
	{ "Magenta", { 227.0f / 255.0f, 24.0f / 255.0f, 227.0f / 255.0f } },
	{ "Sepia", { 172.0f / 255.0f, 122.0f / 255.0f, 51.0f / 255.0f } },
	{ "Deep Red", { 1.0f, 0.0f, 0.0f } },
	{ "Deep Blue", { 0.0f, 34.0f / 255.0f, 205.0f / 255.0f } },
	{ "Deep Emerald", { 0.0f, 140.0f / 255.0f, 0.0f } },
	{ "Deep Yellow", { 1.0f, 213.0f / 255.0f, 0.0f } },
	{ "Underwater", { 0.0f, 194.0f / 255.0f, 177.0f / 255.0f } },
};
#define NFILTERS ((int)(sizeof FILTERS / sizeof FILTERS[0]))

static const char **filter_labels(void) {
	static const char *labels[NFILTERS + 1];
	static bool ready;
	if (!ready) {
		for (int i = 0; i < NFILTERS; i++) labels[i] = FILTERS[i].label;
		labels[NFILTERS] = "Color";
		ready = true;
	}
	return labels;
}

/* The preset a colour is, or NFILTERS for a colour of its own. */
static int filter_preset_of(const float c[3]) {
	for (int i = 0; i < NFILTERS; i++) {
		const float *p = FILTERS[i].rgb;
		if (fabsf(c[0] - p[0]) < 0.5f / 255.0f && fabsf(c[1] - p[1]) < 0.5f / 255.0f && fabsf(c[2] - p[2]) < 0.5f / 255.0f) return i;
	}
	return NFILTERS;
}

/* A colour swatch that takes the current foreground colour when clicked (adjustment_panel's
 * pickers are the foreground, as in the toolbar's swatches). */
static bool color_swatch(App *a, uint32_t id, Rect r, float color[3], bool live) {
	Ui *u = &a->ui;
	fill_rrect(&u->fb, r, u->t.radius_sm, color_f(color));
	stroke_rrect(&u->fb, r, u->t.radius_sm, fmax2(1, u->sc), u->t.field_border);
	if (!live || !ui_clicked(u, id, r)) return false;
	memcpy(color, a->s.fg, 3 * sizeof(float));
	return true;
}

static void grad_sync_stops(Adjust *a) {
	if (a->grad_n >= 2) return;
	a->grad_n = 2;
	memcpy(a->grad_stops[0], a->grad_stop[0], 12);
	memcpy(a->grad_stops[1], a->grad_stop[1], 12);
	a->grad_pos[0] = 0.0f; a->grad_pos[1] = 1.0f;
	a->grad_mid[0] = 0.5f; a->grad_mid[1] = 0.5f;
	adj_grad_bake(a);
}

static void gradient_bar(App *a, Rect bar, Adjust *next, bool live, bool *changed, bool *commit) {
	Ui *u = &a->ui;
	int bw = imax(1, rect_w(bar));
	for (int x = 0; x < bw; x++) {
		float t = (float)x / (float)imax(1, bw - 1), rgb[3];
		adj_grad_eval(next, next->grad_reverse ? 1.0f - t : t, rgb);
		fill_rect(&u->fb, rect_xywh(bar.x0 + x, bar.y0, 1, rect_h(bar)), color_f(rgb));
	}
	stroke_rrect(&u->fb, bar, 0, fmax2(1, u->sc), u->t.field_border);
	uint32_t id = uid("pp.gradbar", 0);
	int r = S(u, 5), sy = bar.y1 + S(u, 6);
	for (int i = 0; i < next->grad_n; i++) {
		int sx = bar.x0 + (int)lroundf(fclamp(next->grad_pos[i], 0.0f, 1.0f) * (float)(bw - 1));
		Rect mk = rect_make(sx - r, sy - r, sx + r, sy + r);
		fill_rect(&u->fb, mk, color_f(next->grad_stops[i]));
		stroke_rrect(&u->fb, mk, 0, fmax2(1, u->sc), i == a->adj_grad_stop ? u->t.accent : u->t.field_border);
	}
	if (!live) return;
	Rect hit = rect_make(bar.x0, bar.y0, bar.x1, bar.y1 + S(u, 12));
	if (u->pressed && !u->press_consumed && ui_hover(u, hit)) {
		static int last_stop = -1;
		static double last_ms = 0;
		float t = fclamp((float)(u->mx - bar.x0) / (float)imax(1, bw - 1), 0.0f, 1.0f);
		int best = -1;
		float best_d = (float)S(u, 7);
		for (int i = 0; i < next->grad_n; i++) {
			float sx = bar.x0 + fclamp(next->grad_pos[i], 0.0f, 1.0f) * (float)(bw - 1);
			float d = fabsf((float)u->mx - sx);
			if (d <= best_d) { best_d = d; best = i; }
		}
		if (best >= 0) {
			double now = (double)plat_ticks() * 1000.0 / (double)plat_tick_freq();
			if (last_stop == best && (now - last_ms) < 420.0 && a->s.doc) {
				last_stop = -1;
				a->adj_grad_stop = best;
				u->press_consumed = true;
				Layer *ml = doc_active_mut(a->s.doc);
				if (ml) app_open_color_for(a, ml->adjust.grad_stops[best], DLG_NONE);
				return;
			}
			last_stop = best; last_ms = now;
			a->adj_grad_stop = best; u->active = id; u->press_consumed = true;
		} else if (rect_contains(bar, u->mx, u->my)) {
			u->press_consumed = true;
			gui_open_gradient_editor(a, GRAD_TARGET_MAP, NULL, a->s.doc ? a->s.doc->active : -1, -1, DLG_NONE, true);
			return;
		} else if (next->grad_n < ADJ_GRAD_MAX_STOPS) {
			float rgb[3]; adj_grad_eval(next, t, rgb);
			int k = next->grad_n++;
			memcpy(next->grad_stops[k], rgb, 12);
			next->grad_pos[k] = t; next->grad_mid[k] = 0.5f;
			adj_grad_bake(next);
			for (int i = 0; i < next->grad_n; i++) if (fabsf(next->grad_pos[i] - t) < 1e-4f) { a->adj_grad_stop = i; break; }
			*changed = *commit = true; u->active = id; u->press_consumed = true;
		}
	}
	if (u->active == id) {
		int idx = iclamp(a->adj_grad_stop, 0, next->grad_n - 1);
		if (u->down) {
			float lo = idx > 0 ? next->grad_pos[idx - 1] + 0.005f : 0.0f;
			float hi = idx + 1 < next->grad_n ? next->grad_pos[idx + 1] - 0.005f : 1.0f;
			float t = fclamp((float)(u->mx - bar.x0) / (float)imax(1, bw - 1), lo, hi);
			if (fabsf(t - next->grad_pos[idx]) > 1e-4f) { next->grad_pos[idx] = t; adj_grad_bake(next); *changed = true; }
		} else if (u->released) { u->active = 0; *commit = true; }
	}
}

static void gradient_controls_ex(App *a, Rect body, Rect content, int *y, int pad, int fh, Adjust *next, bool *changed, bool *commit) {
	Ui *u = &a->ui;
	grad_sync_stops(next);
	a->adj_grad_stop = iclamp(a->adj_grad_stop, 0, next->grad_n - 1);
	int abw = S(u, 22);
	Rect bar = rect_make(body.x0 + pad, *y, body.x1 - pad - abw - S(u, 4), *y + S(u, 18));
	Rect abtn = rect_make(bar.x1 + S(u, 4), *y, body.x1 - pad, *y + S(u, 18));
	bool vis = *y >= content.y0 && *y + S(u, 30) <= content.y1;
	gradient_bar(a, bar, next, vis, changed, commit);
	if (vis) {
		static bool g_map_pre_open;
		if (ui_text_button(u, uid("pp.gpre", 0), abtn, "v", false, true)) g_map_pre_open = !g_map_pre_open;
		if (g_map_pre_open) {
			int pn = grad_presets_count(), rh = S(u, 22), pw = rect_w(bar) + abw + S(u, 4);
			Rect pop = rect_xywh(bar.x0, bar.y1 + S(u, 14), pw, imin(pn, 8) * rh + S(u, 6));
			fill_rrect(&u->fb, pop, u->t.radius_sm, u->t.card);
			stroke_rrect(&u->fb, pop, u->t.radius_sm, 1.0f, u->t.field_border);
			for (int i = 0; i < pn && i < 8; i++) {
				Rect row = rect_xywh(pop.x0 + S(u, 4), pop.y0 + S(u, 3) + i * rh, pw - S(u, 8), rh - S(u, 2));
				FxGradient pg; grad_presets_resolve(a, i, &pg);
				grad_draw_ramp_rect(u, row, &pg, false);
				if (ui_clicked(u, uid("pp.gpi", i), row)) {
					grad_to_adjust(&pg, next);
					g_map_pre_open = false;
					*changed = *commit = true;
				}
			}
			if (u->pressed && !u->press_consumed && !rect_contains(pop, u->mx, u->my) && !rect_contains(abtn, u->mx, u->my))
				g_map_pre_open = false;
		}
	}
	*y += S(u, 32);
	int idx = a->adj_grad_stop, bw = S(u, 28), gap = S(u, 4);
	Rect sw = rect_xywh(body.x0 + pad, *y + S(u, 2), S(u, 38), fh - S(u, 4));
	bool live = *y >= content.y0 && *y + fh <= content.y1;
	if (color_swatch(a, uid("pp.gcol", 0), sw, next->grad_stops[idx], live)) { adj_grad_bake(next); *changed = *commit = true; }
	Rect badd = rect_xywh(sw.x1 + gap, *y, bw, fh), bdel = rect_xywh(badd.x1 + gap, *y, bw, fh);
	if (ui_text_button(u, uid("pp.gadd", 0), badd, "+", false, live && next->grad_n < ADJ_GRAD_MAX_STOPS)) {
		float t = idx + 1 < next->grad_n ? 0.5f * (next->grad_pos[idx] + next->grad_pos[idx + 1]) : 0.5f * (next->grad_pos[idx - 1] + next->grad_pos[idx]);
		float rgb[3]; adj_grad_eval(next, t, rgb);
		int k = next->grad_n++; memcpy(next->grad_stops[k], rgb, 12); next->grad_pos[k] = t; next->grad_mid[k] = 0.5f;
		adj_grad_bake(next); a->adj_grad_stop = idx + 1 < next->grad_n ? idx + 1 : idx; *changed = *commit = true;
	}
	if (ui_text_button(u, uid("pp.gdel", 0), bdel, "-", false, live && next->grad_n > 2)) {
		for (int i = idx; i + 1 < next->grad_n; i++) {
			memcpy(next->grad_stops[i], next->grad_stops[i + 1], 12);
			next->grad_pos[i] = next->grad_pos[i + 1]; next->grad_mid[i] = next->grad_mid[i + 1];
		}
		next->grad_n--; a->adj_grad_stop = iclamp(idx, 0, next->grad_n - 1);
		adj_grad_bake(next); *changed = *commit = true;
	}
	Rect fgb = rect_make(bdel.x1 + gap, *y, body.x1 - pad, *y + fh);
	if (ui_text_button(u, uid("pp.gradfg", 0), fgb, "Fg->Bg", false, live)) {
		next->grad_n = 2; memcpy(next->grad_stops[0], a->s.fg, 12); memcpy(next->grad_stops[1], a->s.bg, 12);
		next->grad_pos[0] = 0.0f; next->grad_pos[1] = 1.0f; next->grad_mid[0] = 0.5f;
		a->adj_grad_stop = 0; adj_grad_bake(next); *changed = *commit = true;
	}
	*y += fh + S(u, 6);
	float loc = next->grad_pos[idx] * 100.0f, mid = next->grad_mid[idx] * 100.0f, sm = next->grad_smooth * 100.0f;
	int lw = S(u, 56), fw = S(u, 66);
	draw_text(&u->fb, rect_make(body.x0 + pad, *y, body.x0 + pad + lw, *y + fh), "Location", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	int rl = (*y >= content.y0 && *y + fh <= content.y1) ? ui_number(u, uid("pp.gloc", 0), rect_xywh(body.x0 + pad + lw, *y, fw, fh), &loc, 0, 100, 0.5f, "%", 0) : 0;
	if (rl) { next->grad_pos[idx] = fclamp(loc * 0.01f, 0.0f, 1.0f); adj_grad_bake(next); *changed = true; if (rl == 2) *commit = true; }
	if (idx + 1 < next->grad_n) {
		int mx = body.x0 + pad + lw + fw + S(u, 6);
		draw_text(&u->fb, rect_make(mx, *y, mx + S(u, 28), *y + fh), "Mid", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
		int rm = (*y >= content.y0 && *y + fh <= content.y1) ? ui_number(u, uid("pp.gmid", 0), rect_make(mx + S(u, 28), *y, body.x1 - pad, *y + fh), &mid, 5, 95, 0.5f, "%", 0) : 0;
		if (rm) { next->grad_mid[idx] = fclamp(mid * 0.01f, 0.05f, 0.95f); adj_grad_bake(next); *changed = true; if (rm == 2) *commit = true; }
	}
	*y += fh + S(u, 6);
	static const char *GMETH[4] = { "Classic", "Perceptual", "Linear", "Smooth" };
	int gm = iclamp(next->grad_method, 0, 3);
	draw_text(&u->fb, rect_make(body.x0 + pad, *y, body.x0 + pad + lw, *y + fh), "Method", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	if (*y >= content.y0 && *y + fh <= content.y1 && ui_dropdown(u, uid("pp.gmth", 0), rect_make(body.x0 + pad + lw, *y, body.x1 - pad, *y + fh), GMETH, 4, &gm, NULL) && gm != next->grad_method) {
		next->grad_method = gm; adj_grad_bake(next); *changed = *commit = true;
	}
	*y += fh + S(u, 6);
	draw_text(&u->fb, rect_make(body.x0 + pad, *y, body.x1 - pad - fw - 4, *y + fh), "Smoothness", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	int rsm = (*y >= content.y0 && *y + fh <= content.y1) ? ui_number(u, uid("pp.gsmth", 0), rect_make(body.x1 - pad - fw, *y, body.x1 - pad, *y + fh), &sm, 0, 100, 0.5f, "%", 0) : 0;
	if (rsm) { next->grad_smooth = fclamp(sm * 0.01f, 0.0f, 1.0f); adj_grad_bake(next); *changed = true; if (rsm == 2) *commit = true; }
	*y += fh + S(u, 8);
}

/* Gradient Map: N-stop editor when CPHOTO_GRAD_STOPS is on, else two legacy stops. */
static void gradient_header(App *a, Rect body, Rect content, int *y, int pad, int fh, Adjust *next, bool *changed, bool *commit) {
	if (cphoto_env_on("CPHOTO_GRAD_STOPS")) { gradient_controls_ex(a, body, content, y, pad, fh, next, changed, commit); return; }
	Ui *u = &a->ui;
	bool live = *y >= content.y0 && *y + fh <= content.y1;
	int sw = S(u, 44), sh = fh - S(u, 6);
	Rect r0 = rect_xywh(body.x0 + pad, *y + S(u, 3), sw, sh), r1 = rect_xywh(r0.x1 + S(u, 4), *y + S(u, 3), sw, sh);
	draw_text(&u->fb, rect_make(r1.x1 + S(u, 8), *y, body.x1 - pad, *y + fh), "Stops", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	if (color_swatch(a, uid("pp.grad0", 0), r0, next->grad_stop[0], live) |
		color_swatch(a, uid("pp.grad1", 0), r1, next->grad_stop[1], live)) /* both, always */
		*changed = *commit = true;
	*y += fh + S(u, 8);
	Rect btn = rect_make(body.x0 + pad, *y, body.x1 - pad, *y + fh);
	if (live && ui_text_button(u, uid("pp.gradfg", 0), btn, "Use Foreground to Background", false, true)) {
		memcpy(next->grad_stop[0], a->s.fg, 3 * sizeof(float));
		memcpy(next->grad_stop[1], a->s.bg, 3 * sizeof(float));
		*changed = *commit = true;
	}
	*y += fh + S(u, 8);
}

/* The filter dropdown and the colour swatch, which takes the foreground colour when clicked. */
static void photo_header(App *a, Rect body, Rect content, int *y, int pad, int fh, Adjust *next, bool *changed, bool *commit) {
	Ui *u = &a->ui;
	int lw = S(u, 46), sel = filter_preset_of(next->filter_color), pick = sel;
	draw_text(&u->fb, rect_make(body.x0 + pad, *y, body.x0 + pad + lw, *y + fh), "Filter", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	if (*y >= content.y0 && *y + fh <= content.y1 &&
		ui_dropdown(u, uid("pp.filter", 0), rect_make(body.x0 + pad + lw, *y, body.x1 - pad, *y + fh), filter_labels(), NFILTERS + 1, &pick, NULL) &&
		pick != sel && pick < NFILTERS) {
		memcpy(next->filter_color, FILTERS[pick].rgb, sizeof next->filter_color);
		*changed = *commit = true;
	}
	*y += fh + S(u, 8);
	draw_text(&u->fb, rect_make(body.x0 + pad, *y, body.x0 + pad + lw, *y + fh), "Color", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	Rect sw = rect_xywh(body.x0 + pad + lw, *y + S(u, 3), S(u, 44), fh - S(u, 6));
	if (color_swatch(a, uid("pp.filtercolor", 0), sw, next->filter_color, *y >= content.y0 && *y + fh <= content.y1))
		*changed = *commit = true;
	*y += fh + S(u, 8);
}

/* Footer: clip to the layer below on the left; reset, visibility and delete on the right.
 * Returns true when the layer was deleted. */
static bool adjustment_footer(App *a, Rect body, Layer *l, Adjust *next, bool *changed, bool *commit) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	int footer_h = S(u, 32), b = S(u, 26);
	Rect ft = rect_make(body.x0, body.y1 - footer_h, body.x1, body.y1);
	fill_rect(&u->fb, rect_make(ft.x0, ft.y0, ft.x1, ft.y0 + 1), u->t.separator);
	int by = ft.y0 + (footer_h - b) / 2, bx = ft.x0 + S(u, 8);
	if (ui_icon_button(u, uid("pp.clip", 0), rect_xywh(bx, by, b, b), "clip-below", l->clipped, cmd_enabled(s, "layer.clippingMask")))
		app_command(a, "layer.clippingMask");
	bx = ft.x1 - S(u, 8) - b * 3 - S(u, 8);
	if (ui_icon_button(u, uid("pp.reset", 0), rect_xywh(bx, by, b, b), "rotate-ccw", false, adjust_has_params(next->kind))) {
		*next = adjust_default(next->kind);
		*changed = *commit = true;
	}
	bx += b + S(u, 4);
	if (ui_icon_button(u, uid("pp.eye", 0), rect_xywh(bx, by, b, b), l->visible ? "eye" : "eye-off", false, true))
		layer_set_visible(s, s->doc->active, !l->visible);
	bx += b + S(u, 4);
	if (ui_icon_button(u, uid("pp.trash", 0), rect_xywh(bx, by, b, b), "trash", false, cmd_enabled(s, "layer.delete"))) {
		app_command(a, "layer.delete");
		return true;
	}
	return false;
}

/* The slider rows of the selected parameter set: a label, a value field and a slider under it
 * (widgets::slider_row). A row only takes input while it is fully inside the content area, so a
 * hidden one can't be clicked through the panels around it. */
static void parameter_rows(App *a, Rect body, Rect content, int *y, int pad, int fh, Adjust *next, int sel, bool *changed, bool *commit) {
	Ui *u = &a->ui;
	Row rows[MAX_ROWS], defs[MAX_ROWS];
	Adjust def = adjust_default(next->kind);
	int n = rows_for(next, sel, rows);
	rows_for(&def, sel, defs);
	for (int i = 0; i < n; i++) {
		Row *r = &rows[i];
		float shown = *r->v * r->scale;
		bool live = *y >= content.y0 && *y + fh + S(u, 20) <= content.y1;
		draw_text(&u->fb, rect_make(body.x0 + pad, *y, body.x1 - pad - S(u, 80), *y + fh), r->label, FONT_BODY, u->t.text_dim, ALIGN_LEFT);
		Rect field = rect_make(body.x1 - pad - S(u, 74), *y, body.x1 - pad, *y + fh);
		int rn = live ? ui_number(u, uid("pp.field", i), field, &shown, r->lo, r->hi, (r->hi - r->lo) / 300.0f, r->suffix, r->decimals) : 0;
		*y += fh + S(u, 2);
		Rect track = rect_make(body.x0 + pad - S(u, 7), *y, body.x1 - pad + S(u, 7), *y + S(u, 18));
		int rs = live ? ui_slider(u, uid("pp.slider", i), track, &shown, r->lo, r->hi, *defs[i].v * defs[i].scale, r->decimals) : 0;
		*y += S(u, 28);
		if (rn || rs) {
			*r->v = shown / r->scale;
			*changed = true;
			if (rn == 2 || rs == 2) *commit = true;
		}
	}
}

/* The selector under the header: Levels' channel, Color Balance's tone, Channel Mixer's output,
 * Hue/Saturation's range, Selective Color's range and method. Returns the next y. */
static int adjustment_selectors(App *a, Rect body, Rect content, int y, int pad, int fh, Adjust *next, bool *changed, bool *commit) {
	Ui *u = &a->ui;
	static const char *chans[] = { "RGB", "Red", "Green", "Blue" };
	static const char *tones[] = { "Shadows", "Midtones", "Highlights" };
	bool levels = next->kind == ADJ_LEVELS, balance = next->kind == ADJ_COLOR_BALANCE;
	bool curves = next->kind == ADJ_CURVES, mixer = next->kind == ADJ_CHANNEL_MIXER;
	bool hue = next->kind == ADJ_HUE_SATURATION, selc = next->kind == ADJ_SELECTIVE_COLOR;
	a->adj_channel = iclamp(a->adj_channel, 0, balance || mixer ? 2 : 3);
	if (selc) { /* the nine ranges and Photoshop's Relative/Absolute method */
		static const char *colors[] = { "Reds", "Yellows", "Greens", "Cyans", "Blues", "Magentas", "Whites", "Neutrals", "Blacks" };
		static const char *methods[] = { "Relative", "Absolute" };
		int lw = S(u, 56);
		a->adj_range = iclamp(a->adj_range, 0, 8);
		draw_text(&u->fb, rect_make(body.x0 + pad, y, body.x0 + pad + lw, y + fh), "Colors", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
		if (y >= content.y0 && y + fh <= content.y1)
			ui_dropdown(u, uid("pp.colors", 0), rect_make(body.x0 + pad + lw, y, body.x1 - pad, y + fh), colors, 9, &a->adj_range, NULL);
		y += fh + S(u, 8);
		int mth = next->sel_relative ? 0 : 1;
		draw_text(&u->fb, rect_make(body.x0 + pad, y, body.x0 + pad + lw, y + fh), "Method", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
		if (y >= content.y0 && y + fh <= content.y1 &&
			ui_dropdown(u, uid("pp.method", 0), rect_make(body.x0 + pad + lw, y, body.x1 - pad, y + fh), methods, 2, &mth, NULL) &&
			(mth == 0) != next->sel_relative) {
			next->sel_relative = mth == 0;
			*changed = *commit = true;
		}
		y += fh + S(u, 12);
	}
	if (hue) { /* Colorize works on the whole image, so its Range list is inert (Photoshop greys it) */
		static const char *ranges[] = { "Master", "Reds", "Yellows", "Greens", "Cyans", "Blues", "Magentas" };
		int lw = S(u, 56);
		a->adj_range = next->hs_colorize ? 0 : iclamp(a->adj_range, 0, 6);
		draw_text(&u->fb, rect_make(body.x0 + pad, y, body.x0 + pad + lw, y + fh), "Range", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
		Rect dr = rect_make(body.x0 + pad + lw, y, body.x1 - pad, y + fh);
		if (next->hs_colorize) {
			fill_rrect(&u->fb, dr, u->t.radius_sm, u->t.field);
			stroke_rrect(&u->fb, dr, u->t.radius_sm, fmax2(1, u->sc), u->t.field_border);
			draw_text(&u->fb, rect_make(dr.x0 + S(u, 8), dr.y0, dr.x1, dr.y1), ranges[0], FONT_BODY, u->t.text_faint, ALIGN_LEFT);
		} else if (y >= content.y0 && y + fh <= content.y1) {
			ui_dropdown(u, uid("pp.range", 0), dr, ranges, 7, &a->adj_range, NULL);
		}
		y += fh + S(u, 12);
	}
	if (mixer) {
		static const char *mix_ch[] = { "Red", "Green", "Blue" };
		static const char *mix_gray[] = { "Gray" };
		int lw = S(u, 88), at = next->mixer_mono ? 0 : a->adj_channel;
		draw_text(&u->fb, rect_make(body.x0 + pad, y, body.x0 + pad + lw, y + fh), "Output Channel", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
		Rect dr = rect_make(body.x0 + pad + lw, y, body.x1 - pad, y + fh);
		if (y >= content.y0 && y + fh <= content.y1)
			ui_dropdown(u, uid("pp.mixerch", 0), dr, next->mixer_mono ? mix_gray : mix_ch, next->mixer_mono ? 1 : 3, &at, NULL);
		if (!next->mixer_mono) a->adj_channel = iclamp(at, 0, 2);
		y += fh + S(u, 12);
	}
	if (levels || balance || curves) {
		int lw = S(u, 70);
		draw_text(&u->fb, rect_make(body.x0 + pad, y, body.x0 + pad + lw, y + fh), balance ? "Tone" : "Channel", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
		Rect dr = rect_make(body.x0 + pad + lw, y, body.x1 - pad, y + fh);
		if (y >= content.y0 && y + fh <= content.y1)
			ui_dropdown(u, uid("pp.channel", 0), dr, balance ? tones : chans, balance ? 3 : 4, &a->adj_channel, NULL);
		y += fh + S(u, 12);
	}
	return y;
}

/* Header and parameter rows of the active adjustment layer. */
static void adjustment_properties(App *a, Rect body, Layer *l) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	int pad = S(u, 12), fh = S(u, 24), y = body.y0 + S(u, 10);
	ui_icon(u, kind_icon(l->adjust.kind), body.x0 + pad + S(u, 9), y + fh / 2, S(u, 16), u->t.text);
	draw_text(&u->fb, rect_make(body.x0 + pad + S(u, 26), y, body.x1 - pad, y + fh), adjust_name(l->adjust.kind), FONT_MEDIUM, u->t.text, ALIGN_LEFT);
	y += fh + S(u, 8);
	fill_rect(&u->fb, rect_make(body.x0 + pad, y, body.x1 - pad, y + imax(1, S(u, 1))), u->t.separator);
	y += S(u, 2);
	Adjust next = l->adjust;
	bool changed = false, commit = false;
	/* the rows scroll between the header and the footer; a row only takes input while it is
	 * fully inside, so a hidden one can't be clicked through the panels around it */
	Rect content = rect_make(body.x0, y, body.x1, body.y1 - S(u, 32));
	if (ui_hover(u, content) && u->wheel != 0) { a->props_scroll -= (int)(u->wheel * S(u, 40)); u->wheel = 0; }
	fb_set_clip(&u->fb, rect_isect(content, body));
	int y0 = content.y0 + S(u, 8) - a->props_scroll;
	y = y0;
#define INSIDE(top, h) ((top) >= content.y0 && (top) + (h) <= content.y1)
	bool levels = next.kind == ADJ_LEVELS, balance = next.kind == ADJ_COLOR_BALANCE;
	bool curves = next.kind == ADJ_CURVES, photo = next.kind == ADJ_PHOTO_FILTER;
	bool mixer = next.kind == ADJ_CHANNEL_MIXER;
	bool hue = next.kind == ADJ_HUE_SATURATION, bw = next.kind == ADJ_BLACK_WHITE;
	bool selc = next.kind == ADJ_SELECTIVE_COLOR, grad = next.kind == ADJ_GRADIENT_MAP;
	y = adjustment_selectors(a, body, content, y, pad, fh, &next, &changed, &commit);
	if (grad) gradient_header(a, body, content, &y, pad, fh, &next, &changed, &commit);
	if (photo) photo_header(a, body, content, &y, pad, fh, &next, &changed, &commit);
	if (next.kind == ADJ_COLOR_LOOKUP) {
		static const char *luts[10];
		int nlut = adj_lut_preset_count();
		for (int i = 0; i < nlut && i < 10; i++) luts[i] = adj_lut_preset_name(i);
		int pick = iclamp(next.lut_preset, 0, nlut - 1), lw = S(u, 56);
		draw_text(&u->fb, rect_make(body.x0 + pad, y, body.x0 + pad + lw, y + fh), "3D LUT", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
		if (INSIDE(y, fh) && ui_dropdown(u, uid("pp.lut", 0), rect_make(body.x0 + pad + lw, y, body.x1 - pad, y + fh), luts, nlut, &pick, NULL) && pick != next.lut_preset) {
			if (pick == nlut - 1) {
				if (app_pick_lut_file(a, next.lut_path, sizeof next.lut_path)) next.lut_preset = pick;
			} else { next.lut_preset = pick; memset(next.lut_path, 0, sizeof next.lut_path); }
			changed = commit = true;
		}
		y += fh + S(u, 8);
		float st = next.lut_strength * 100.0f;
		draw_text(&u->fb, rect_make(body.x0 + pad, y, body.x1 - pad - S(u, 78), y + fh), "Strength", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
		int rn = INSIDE(y, fh) ? ui_number(u, uid("pp.lutst", 0), rect_make(body.x1 - pad - S(u, 74), y, body.x1 - pad, y + fh), &st, 0, 100, 1, "%", 0) : 0;
		y += fh + S(u, 2);
		int rs = INSIDE(y, S(u, 18)) ? ui_slider(u, uid("pp.lutsl", 0), rect_make(body.x0 + pad - S(u, 7), y, body.x1 - pad + S(u, 7), y + S(u, 18)), &st, 0, 100, 100, 0) : 0;
		y += S(u, 28);
		if (rn || rs) { next.lut_strength = st * 0.01f; changed = true; if (rn == 2 || rs == 2) commit = true; }
		if (INSIDE(y, fh) && ui_checkbox(u, uid("pp.luttet", 0), rect_make(body.x0 + pad, y, body.x1 - pad, y + fh), "Tetrahedral", &next.lut_tetrahedral)) changed = commit = true;
		y += fh + S(u, 4);
		if (INSIDE(y, fh) && ui_checkbox(u, uid("pp.lutdith", 0), rect_make(body.x0 + pad, y, body.x1 - pad, y + fh), "Dither", &next.lut_dither)) changed = commit = true;
		y += fh + S(u, 8);
	}
	if (curves) app_props_curves(a, body, content, &y, &next, &changed, &commit);
	else parameter_rows(a, body, content, &y, pad, fh, &next, hue || selc ? a->adj_range : a->adj_channel, &changed, &commit);
	if (hue) {
		Rect cb = rect_make(body.x0 + pad, y, body.x1 - pad, y + fh);
		if (INSIDE(y, fh) && ui_checkbox(u, uid("pp.colorize", 0), cb, "Colorize", &next.hs_colorize)) {
			/* ticking it starts Saturation at 25 %, as Photoshop's Colorize does */
			if (next.hs_colorize && next.saturation < 25.0f) next.saturation = 25.0f;
			changed = commit = true;
		}
		y += fh + S(u, 8);
	}
	if (grad) {
		Rect cb = rect_make(body.x0 + pad, y, body.x1 - pad, y + fh);
		if (INSIDE(y, fh) && ui_checkbox(u, uid("pp.reverse", 0), cb, "Reverse", &next.grad_reverse)) changed = commit = true;
		y += fh + S(u, 2);
		cb = rect_make(body.x0 + pad, y, body.x1 - pad, y + fh);
		if (INSIDE(y, fh) && ui_checkbox(u, uid("pp.dither", 0), cb, "Dither", &next.grad_dither)) changed = commit = true;
		y += fh + S(u, 8);
	}
	if (bw) { /* Tint and its colour, under the six weight sliders */
		Rect cb = rect_make(body.x0 + pad, y, body.x1 - pad, y + fh);
		if (INSIDE(y, fh) && ui_checkbox(u, uid("pp.tint", 0), cb, "Tint", &next.bw_tint_on)) changed = commit = true;
		y += fh + S(u, 6);
		draw_text(&u->fb, rect_make(body.x0 + pad, y, body.x0 + pad + S(u, 46), y + fh), "Color", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
		Rect sw = rect_xywh(body.x0 + pad + S(u, 46), y + S(u, 3), S(u, 44), fh - S(u, 6));
		if (color_swatch(a, uid("pp.tintcolor", 0), sw, next.bw_tint, INSIDE(y, fh))) changed = commit = true;
		y += fh + S(u, 8);
	}
	if (photo) {
		Rect cb = rect_make(body.x0 + pad, y, body.x1 - pad, y + fh);
		if (INSIDE(y, fh) && ui_checkbox(u, uid("pp.preserve", 1), cb, "Preserve Luminosity", &next.filter_preserve)) changed = commit = true;
		y += fh + S(u, 8);
	}
	if (mixer) { /* the row's total, as Photoshop warns when it is far from 100 %, and Monochrome */
		float *m = next.mixer[next.mixer_mono ? 0 : a->adj_channel];
		char total[64];
		snprintf(total, sizeof total, "Total: %.0f%%", (m[0] + m[1] + m[2]) * 100.0f);
		draw_text(&u->fb, rect_make(body.x1 - pad - S(u, 90), y, body.x1 - pad, y + fh), total, FONT_BODY, u->t.text_dim, ALIGN_RIGHT);
		Rect cb = rect_make(body.x0 + pad, y, body.x1 - pad - S(u, 90), y + fh);
		if (INSIDE(y, fh) && ui_checkbox(u, uid("pp.mono", 0), cb, "Monochrome", &next.mixer_mono)) {
			/* turning it on starts from Photoshop's grey mix (adjust_params.rs) */
			if (next.mixer_mono) {
				next.mixer[0][0] = 0.4f; next.mixer[0][1] = 0.4f; next.mixer[0][2] = 0.2f; next.mixer[0][3] = 0.0f;
			}
			changed = commit = true;
		}
		y += fh + S(u, 8);
	}
	if (balance) {
		Rect cb = rect_make(body.x0 + pad, y, body.x1 - pad, y + fh);
		if (INSIDE(y, fh) && ui_checkbox(u, uid("pp.preserve", 0), cb, "Preserve Luminosity", &next.balance_preserve)) changed = commit = true;
		y += fh + S(u, 8);
	}
#undef INSIDE
	if (levels) levels_order(&next, a->adj_channel);
	if (!adjust_has_params(next.kind)) draw_note(a, rect_make(body.x0, y, body.x1, y + fh), "No settings to adjust");
	a->props_scroll = iclamp(a->props_scroll, 0, imax(0, (y - y0) + S(u, 8) - rect_h(content)));
	fb_set_clip(&u->fb, body);
	if (adjustment_footer(a, body, l, &next, &changed, &commit)) return;
	if (changed || commit) layer_adjust_set(s, s->doc->active, &next, commit);
}

static void fill_properties(App *a, Rect body, Layer *l) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	int pad = S(u, 12), fh = S(u, 24), y = body.y0 + S(u, 10);
	const char *title = l->fill_kind == FILL_GRADIENT ? "Gradient Fill" : l->fill_kind == FILL_PATTERN ? "Pattern Fill" : "Solid Color";
	draw_text(&u->fb, rect_make(body.x0 + pad, y, body.x1 - pad, y + fh), title, FONT_MEDIUM, u->t.text, ALIGN_LEFT);
	y += fh + S(u, 8);
	fill_rect(&u->fb, rect_make(body.x0 + pad, y, body.x1 - pad, y + imax(1, S(u, 1))), u->t.separator);
	y += S(u, 10);
	Layer next = *l;
	bool ch = false, commit = false;
	if (l->fill_kind == FILL_SOLID) {
		Rect sw = rect_xywh(body.x0 + pad, y, S(u, 46), S(u, 24));
		if (color_swatch(a, uid("pf.col", 0), sw, next.fill_rgb, true)) ch = commit = true;
		y += S(u, 32);
		const char *cn[] = { "R", "G", "B" };
		for (int k = 0; k < 3; k++) {
			float v = next.fill_rgb[k] * 255.0f;
			draw_text(&u->fb, rect_make(body.x0 + pad, y, body.x0 + pad + S(u, 22), y + fh), cn[k], FONT_BODY, u->t.text_dim, ALIGN_LEFT);
			int rs = ui_slider(u, uid("pf.c", k), rect_make(body.x0 + pad + S(u, 20), y, body.x1 - pad, y + S(u, 20)), &v, 0, 255, 128, 0);
			if (rs) { next.fill_rgb[k] = fclamp(v / 255.0f, 0.0f, 1.0f); ch = true; if (rs == 2) commit = true; }
			y += S(u, 26);
		}
	} else if (l->fill_kind == FILL_GRADIENT) {
		bool ed_ch = false, ed_cm = false;
		int eh = gui_grad_editor(a, uid("pf.ged", 0), rect_make(body.x0 + pad - S(u, 6), y, body.x1 - pad + S(u, 6), body.y1), &next.fill_grad, &ed_ch, &ed_cm);
		if (ed_ch) ch = true;
		if (ed_cm) commit = true;
		y += eh + S(u, 8);
		static const char *styles[] = { "Linear", "Radial", "Angle", "Reflected", "Diamond" };
		int st = next.fill_grad.style;
		if (ui_dropdown(u, uid("pf.gs", 0), rect_make(body.x0 + pad, y, body.x1 - pad, y + fh), styles, 5, &st, NULL) && st != next.fill_grad.style) {
			next.fill_grad.style = st; ch = commit = true;
		}
		y += fh + S(u, 8);
		float ang = next.fill_grad.angle, sc = next.fill_grad.scale * 100.0f;
		int rn = ui_number(u, uid("pf.ga", 0), rect_make(body.x0 + pad, y, body.x1 - pad, y + fh), &ang, -180, 180, 1, "\xC2\xB0", 0);
		if (rn) { next.fill_grad.angle = ang; next.fill_grad.has_vec = false; ch = true; if (rn == 2) commit = true; }
		y += fh + S(u, 8);
		int sn = ui_number(u, uid("pf.gsc", 0), rect_make(body.x0 + pad, y, body.x1 - pad, y + fh), &sc, 10, 150, 1, "%", 0);
		if (sn) { next.fill_grad.scale = sc * 0.01f; next.fill_grad.has_vec = false; ch = true; if (sn == 2) commit = true; }
		y += fh + S(u, 8);
		if (ui_checkbox(u, uid("pf.grv", 0), rect_xywh(body.x0 + pad, y, S(u, 90), fh), "Reverse", &next.fill_grad.reverse)) ch = commit = true;
		if (ui_checkbox(u, uid("pf.gdth", 0), rect_make(body.x0 + pad + S(u, 96), y, body.x1 - pad, y + fh), "Dither", &next.fill_grad.dither)) ch = commit = true;
	} else {
		static const char *pnames[] = { "Checkerboard", "Diagonal Stripes", "Dots", "Crosshatch", "Brick", "Hex Grid" };
		int pk = next.fill_pat_kind;
		if (ui_dropdown(u, uid("pf.pk", 0), rect_make(body.x0 + pad, y, body.x1 - pad, y + fh), pnames, 6, &pk, NULL) && pk != next.fill_pat_kind) {
			next.fill_pat_kind = pk; ch = commit = true;
		}
		y += fh + S(u, 8);
		float sc = next.fill_pat_scale * 100.0f, ang = next.fill_pat_angle;
		int sn = ui_number(u, uid("pf.ps", 0), rect_make(body.x0 + pad, y, body.x1 - pad, y + fh), &sc, 5, 1000, 1, "%", 0);
		if (sn) { next.fill_pat_scale = sc * 0.01f; ch = true; if (sn == 2) commit = true; }
		y += fh + S(u, 8);
		int an = ui_number(u, uid("pf.pa", 0), rect_make(body.x0 + pad, y, body.x1 - pad, y + fh), &ang, -180, 180, 1, "\xC2\xB0", 0);
		if (an) { next.fill_pat_angle = ang; ch = true; if (an == 2) commit = true; }
	}
	if (ch || commit) layer_fill_set(s, s->doc->active, &next, commit);
}

static void adjustments_grid(App *a, Rect body) {
	Ui *u = &a->ui;
	int pad = S(u, 12), y = body.y0 + S(u, 10);
	draw_text(&u->fb, rect_make(body.x0 + pad, y, body.x1 - pad, y + S(u, 20)), "Add an adjustment", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	y += S(u, 26);
	int x = body.x0 + pad, b = S(u, 30);
	for (int i = 0; i < NKINDS; i++) {
		if (x + b > body.x1 - pad) { x = body.x0 + pad; y += b + S(u, 2); }
		if (ui_icon_button(u, uid("pp.add", i), rect_xywh(x, y, b, b), KINDS[i].icon, false, cmd_enabled(&a->s, KINDS[i].cmd)))
			app_command(a, KINDS[i].cmd);
		x += b + S(u, 2);
	}
}

void app_draw_properties_panel(App *a, Rect body) {
	Ui *u = &a->ui;
	PC_ZONE_BEGIN("ui.properties_panel", CAT_UI);
	fill_rect(&u->fb, body, u->t.card);
	fb_set_clip(&u->fb, body);
	Document *d = a->s.doc;
	if (a->props_tab == 1) {
		if (d) adjustments_grid(a, body);
	} else {
		Layer *l = d ? doc_active_mut(d) : NULL;
		if (l && l->kind == LAYER_ADJUSTMENT) adjustment_properties(a, body, l);
		else if (l && l->kind == LAYER_FILL && cphoto_env_on("CPHOTO_FILL_LAYERS")) fill_properties(a, body, l);
		else if (l && l->kind == LAYER_SHAPE && cphoto_env_on("CPHOTO_SHAPES_TOOL")) app_shapes_properties(a, body, l);
		else if (l && l->kind == LAYER_TEXT && cphoto_env_on("CPHOTO_TYPE_TOOL")) app_type_panel_character(a, body);
		else draw_note(a, rect_make(body.x0, body.y0, body.x1, body.y0 + S(u, 60)), "No properties");
	}
	fb_reset_clip(&u->fb);
	PC_ZONE_END();
}

/* Layers footer: "Create new fill or adjustment layer" opens its menu, as in PhotoCraft
 * (panels/layers.rs footer_menu_button). */
void app_adjustment_menu_button(App *a, Rect r) {
	Ui *u = &a->ui;
	uint32_t owner = uid("lp.adjmenu", 0);
	bool open = u->popup.kind == POPUP_MENU && u->popup.owner == owner;
	if (ui_icon_button(u, uid("lp.adj", 0), r, "adjustment-layer", open, a->s.doc != NULL) && !open) {
		ui_open_popup(u, POPUP_MENU, owner, r);
		for (int i = 0; i < NKINDS; i++)
			ui_popup_item(u, adjust_name(KINDS[i].kind), NULL, cmd_enabled(&a->s, KINDS[i].cmd), false, false);
	}
	int pick;
	if (ui_popup_result(u, owner, &pick) && pick >= 0 && pick < NKINDS) app_command(a, KINDS[pick].cmd);
}
