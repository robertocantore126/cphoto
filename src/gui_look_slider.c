/* LightCraft 45px 7-style slider row + circular color grading wheel (L6). */
#define PC_MEM_TAG MEM_UI
#include "gui_look.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static Color lerp_rgb(uint32_t c0, uint32_t c1, float t) {
	t = fclamp(t, 0.0f, 1.0f);
	int r0 = (int)((c0 >> 16) & 255), g0 = (int)((c0 >> 8) & 255), b0 = (int)(c0 & 255);
	int r1 = (int)((c1 >> 16) & 255), g1 = (int)((c1 >> 8) & 255), b1 = (int)(c1 & 255);
	return rgb((int)(r0 + (r1 - r0) * t + 0.5f), (int)(g0 + (g1 - g0) * t + 0.5f), (int)(b0 + (b1 - b0) * t + 0.5f));
}

static Color hsv_rgb_u8(float h, float s, float v) {
	h = fmodf(h, 360.0f);
	if (h < 0.0f) h += 360.0f;
	float c = v * s, x = c * (1.0f - fabsf(fmodf(h / 60.0f, 2.0f) - 1.0f)), m = v - c;
	float r = 0, g = 0, b = 0;
	if (h < 60)       { r = c; g = x; }
	else if (h < 120) { r = x; g = c; }
	else if (h < 180) { g = c; b = x; }
	else if (h < 240) { g = x; b = c; }
	else if (h < 300) { r = x; b = c; }
	else              { r = c; b = x; }
	return rgb((int)((r + m) * 255.0f + 0.5f), (int)((g + m) * 255.0f + 0.5f), (int)((b + m) * 255.0f + 0.5f));
}

static Color track_color_at(LookTrackStyle st, uint32_t c0, uint32_t c1, float t, bool enabled) {
	Color out;
	if (st == TRACK_TEMP) {
		out = t < 0.5f ? lerp_rgb(0x4a88e0u, 0x8a8a8au, t * 2.0f) : lerp_rgb(0x8a8a8au, 0xe0b840u, (t - 0.5f) * 2.0f);
	} else if (st == TRACK_TINT) {
		out = t < 0.5f ? lerp_rgb(0x40b858u, 0x8a8a8au, t * 2.0f) : lerp_rgb(0x8a8a8au, 0xd848b8u, (t - 0.5f) * 2.0f);
	} else if (st == TRACK_GRADIENT || st == TRACK_MIXER_SAT || st == TRACK_MIXER_LUM) {
		out = lerp_rgb(c0, c1, t);
	} else if (st == TRACK_RAINBOW) {
		float base_h = (float)(c0 & 0xFFFFu);
		out = hsv_rgb_u8(base_h + (t - 0.5f) * 120.0f, 0.72f, 0.85f);
	} else {
		out = LC_TRACK;
	}
	if (!enabled) out = lerp_rgb(0x3a3a3au, out & 0xFFFFFFu, 0.35f);
	return out;
}

static void draw_track(Ui *u, Rect tr, float tval, float tzero, LookTrackStyle st,
	uint32_t c0, uint32_t c1, bool enabled) {
	int w = rect_w(tr);
	if (w <= 2) return;
	if (st == TRACK_PLAIN || st == TRACK_CENTERED) {
		fill_rrect(&u->fb, tr, (float)rect_h(tr) * 0.5f, LC_TRACK);
		Color fc = enabled ? LC_FILL : LC_OFF;
		int kx = tr.x0 + (int)lroundf(tval * w);
		if (st == TRACK_PLAIN) {
			if (kx > tr.x0 + 1) fill_rrect(&u->fb, rect_make(tr.x0, tr.y0, kx, tr.y1), (float)rect_h(tr) * 0.5f, fc);
		} else {
			int zx = tr.x0 + (int)lroundf(tzero * w);
			int x0 = kx < zx ? kx : zx, x1 = kx < zx ? zx : kx;
			if (x1 > x0) fill_rect(&u->fb, rect_make(x0, tr.y0, x1, tr.y1), fc);
			fill_rect(&u->fb, rect_make(zx, tr.y0 - 2, zx + 1, tr.y1 + 2), LC_DIM);
		}
	} else {
		for (int x = tr.x0; x < tr.x1; x++) {
			float f = (float)(x - tr.x0) / (float)(w - 1);
			fill_rect(&u->fb, rect_make(x, tr.y0, x + 1, tr.y1), track_color_at(st, c0, c1, f, enabled));
		}
	}
}

static float round_dec(float v, int dec) {
	float s = 1.0f;
	for (int i = 0; i < dec; i++) s *= 10.0f;
	return floorf(v * s + 0.5f) / s;
}

static int handle_value_edit(Ui *u, uint32_t id, Rect vr, float *val, float lo, float hi, int dec) {
	if (u->focus != id) return 0;
	for (int i = 0; i < u->nchars; i++) {
		wchar_t c = u->chars[i];
		if (c == L',') c = L'.';
		if (c == L'\b') {
			size_t n = strlen(u->edit);
			if (u->edit_fresh) { u->edit[0] = 0; u->edit_fresh = false; }
			else if (n > 0) u->edit[n - 1] = 0;
		} else if ((c >= L'0' && c <= L'9') || c == L'.' || c == L'-' || c == L'+') {
			if (u->edit_fresh) { u->edit[0] = 0; u->edit_fresh = false; }
			size_t n = strlen(u->edit);
			if (n + 1 < sizeof u->edit) { u->edit[n] = (char)c; u->edit[n + 1] = 0; }
		}
	}
	float step = dec == 2 ? 0.05f : (dec == 1 ? 0.1f : 1.0f);
	if (u->mods & KMOD_SHIFT) step *= 5.0f;
	if (ui_key(u, VK_UP)) {
		*val = fclamp(round_dec(*val + step, dec), lo, hi);
		snprintf(u->edit, sizeof u->edit, "%.*f", dec, *val);
		u->edit_fresh = true;
		return 2;
	}
	if (ui_key(u, VK_DOWN)) {
		*val = fclamp(round_dec(*val - step, dec), lo, hi);
		snprintf(u->edit, sizeof u->edit, "%.*f", dec, *val);
		u->edit_fresh = true;
		return 2;
	}
	bool commit = ui_key(u, VK_RETURN) || (u->pressed && !rect_contains(vr, u->mx, u->my));
	bool cancel = ui_key(u, VK_ESCAPE);
	if (cancel) { u->focus = 0; return 0; }
	if (commit) {
		char *end = NULL;
		float parsed = strtof(u->edit, &end);
		u->focus = 0;
		if (end && end != u->edit) {
			float nv = fclamp(round_dec(parsed, dec), lo, hi);
			if (fabsf(nv - *val) > 1e-6f) { *val = nv; return 2; }
		}
	}
	return 0;
}

int gui_look_slider_row(Ui *u, uint32_t id, Rect r, const char *label,
	float *val, float lo, float hi, float def, int dec, const char *suf,
	LookTrackStyle track, uint32_t col_lo, uint32_t col_hi, bool enabled, const char *tip) {
	int x0 = r.x0 + S(u, 24), x1 = r.x1 - S(u, 22);
	int cap_h = S(u, 18);
	Rect cap_r = rect_make(x0, r.y0 + S(u, 4), x1 - S(u, 62), r.y0 + S(u, 4) + cap_h);
	Rect val_r = rect_make(x1 - S(u, 60), r.y0 + S(u, 3), x1, r.y0 + S(u, 5) + cap_h);
	int ty = r.y0 + S(u, 31);
	Rect tr = rect_make(x0, ty, x1, ty + S(u, 4));
	Rect hit_tr = rect_make(x0 - S(u, 6), ty - S(u, 8), x1 + S(u, 6), ty + S(u, 12));

	bool rh = rect_contains(r, u->mx, u->my) && (u->popup.kind == POPUP_NONE || !rect_contains(u->popup.r, u->mx, u->my));
	if (tip && rh && !enabled) ui_tip(u, true, id, r, tip);

	uint32_t id_cap = id + 1, id_val = id + 2, id_trk = id + 3;
	int ret = 0;
	if (enabled) {
		ret = handle_value_edit(u, id_val, val_r, val, lo, hi, dec);
		bool h_cap = ui_hover(u, cap_r), h_val = ui_hover(u, val_r), h_trk = ui_hover(u, hit_tr);
		if (h_cap) u->cursor = IDC_SIZEWE;
		if (u->pressed && !u->press_consumed) {
			if (h_val) {
				u->focus = id_val;
				snprintf(u->edit, sizeof u->edit, "%.*f", dec, *val);
				u->edit_fresh = true;
				u->press_consumed = true;
			} else if (h_cap || h_trk) {
				if (u->dbl) {
					*val = def;
					ret = 2;
				} else {
					u->active = h_trk ? id_trk : id_cap;
					u->press_x = u->mx;
					u->drag_v0 = *val;
					if (h_trk && rect_w(tr) > 1) {
						float t = fclamp((float)(u->mx - tr.x0) / (float)rect_w(tr), 0.0f, 1.0f);
						*val = round_dec(lo + t * (hi - lo), dec);
						ret = 1;
					}
				}
				u->press_consumed = true;
			}
		}
		if (u->active == id_trk && u->down && rect_w(tr) > 1) {
			float t = fclamp((float)(u->mx - tr.x0) / (float)rect_w(tr), 0.0f, 1.0f);
			float nv = fclamp(round_dec(lo + t * (hi - lo), dec), lo, hi);
			if (fabsf(nv - *val) > 1e-6f) { *val = nv; ret = 1; }
		} else if (u->active == id_cap && u->down) {
			float per_px = (hi - lo) / 220.0f;
			float nv = fclamp(round_dec(u->drag_v0 + (float)(u->mx - u->press_x) * per_px, dec), lo, hi);
			if (fabsf(nv - *val) > 1e-6f) { *val = nv; ret = 1; }
		}
		if (u->released && (u->active == id_trk || u->active == id_cap)) {
			if (fabsf(*val - u->drag_v0) > 1e-6f) ret = 2;
		}
	}

	draw_text(&u->fb, cap_r, label, FONT_BODY, enabled ? LC_DIM : LC_OFF, ALIGN_LEFT);
	if (u->focus == id_val) {
		fill_rrect(&u->fb, val_r, (float)S(u, 3), LC_BTN);
		stroke_rrect(&u->fb, val_r, (float)S(u, 3), 1.0f, u->t.accent);
		draw_text(&u->fb, rect_make(val_r.x0 + 2, val_r.y0, val_r.x1 - 3, val_r.y1), u->edit, FONT_BODY, LC_TEXT, ALIGN_RIGHT);
	} else {
		char buf[32];
		look_format_value(buf, sizeof buf, *val, lo, dec, suf);
		draw_text(&u->fb, val_r, buf, FONT_BODY, enabled ? (rh ? LC_TEXT : LC_DIM) : LC_OFF, ALIGN_RIGHT);
	}

	float span = hi - lo;
	float tval = span > 1e-6f ? fclamp((*val - lo) / span, 0.0f, 1.0f) : 0.0f;
	float tzero = (lo < 0.0f && hi > 0.0f) ? (-lo / span) : 0.0f;
	draw_track(u, tr, tval, tzero, track, col_lo, col_hi, enabled);

	float kx = (float)tr.x0 + tval * (float)rect_w(tr);
	float ky = 0.5f * (tr.y0 + tr.y1);
	float kr = (float)S(u, 5);
	fill_circle(&u->fb, kx, ky, kr + 1.0f, LC_DIV);
	fill_circle(&u->fb, kx, ky, kr, enabled ? LC_KNOB : LC_OFF);
	return ret;
}

int gui_look_color_wheel(Ui *u, uint32_t id, Rect r, const char *label,
	float *hue, float *sat, bool show_rings) {
	int lbl_h = S(u, 16);
	int side = imin(rect_w(r), rect_h(r) - lbl_h);
	if (side < 24) return 0;
	float rad = side * 0.46f;
	float cx = 0.5f * (r.x0 + r.x1);
	float cy = (float)r.y0 + lbl_h + side * 0.5f;
	draw_text(&u->fb, rect_make(r.x0, r.y0, r.x1, r.y0 + lbl_h), label, FONT_SMALL, LC_DIM, ALIGN_CENTER);

	int iy0 = (int)floorf(cy - rad) - 1, iy1 = (int)ceilf(cy + rad) + 1;
	int ix0 = (int)floorf(cx - rad) - 1, ix1 = (int)ceilf(cx + rad) + 1;
	for (int y = iy0; y <= iy1; y++) {
		for (int x = ix0; x <= ix1; x++) {
			float dx = (float)x - cx, dy = (float)y - cy;
			float d = sqrtf(dx * dx + dy * dy);
			if (d > rad) continue;
			float ang = atan2f(dy, dx) * (180.0f / 3.14159265f);
			if (ang < 0.0f) ang += 360.0f;
			float s = fclamp(d / rad, 0.0f, 1.0f);
			Color c = hsv_rgb_u8(ang, s * 0.85f, 0.35f + 0.45f * s);
			int cov = d > rad - 1.0f ? (int)((rad - d) * 255.0f) : 255;
			blend_px(&u->fb, x, y, c, iclamp(cov, 0, 255));
		}
	}
	stroke_circle(&u->fb, cx, cy, rad, 1.0f, LC_BTN_BDR);
	if (show_rings) {
		stroke_circle(&u->fb, cx, cy, rad * 0.25f, 1.0f, rgba(255, 255, 255, 40));
		stroke_circle(&u->fb, cx, cy, rad * 0.50f, 1.0f, rgba(255, 255, 255, 45));
		stroke_circle(&u->fb, cx, cy, rad * 0.75f, 1.0f, rgba(255, 255, 255, 40));
	}

	int ret = 0;
	Rect hit = rect_make((int)(cx - rad), (int)(cy - rad), (int)(cx + rad), (int)(cy + rad));
	if (u->pressed && !u->press_consumed && ui_hover(u, hit)) {
		if (u->dbl) { *hue = 0.0f; *sat = 0.0f; ret = 2; }
		else { u->active = id; u->drag_v0 = *sat + *hue * 0.001f; }
		u->press_consumed = true;
	}
	if (u->active == id && u->down) {
		float dx = (float)u->mx - cx, dy = (float)u->my - cy;
		float ang = atan2f(dy, dx) * (180.0f / 3.14159265f);
		if (ang < 0.0f) ang += 360.0f;
		float s = fclamp(sqrtf(dx * dx + dy * dy) / rad, 0.0f, 1.0f) * 100.0f;
		*hue = floorf(ang + 0.5f);
		*sat = floorf(s + 0.5f);
		ret = 1;
	}
	if (u->released && u->active == id) ret = 2;

	float hr = (*hue) * (3.14159265f / 180.0f);
	float sr = fclamp(*sat / 100.0f, 0.0f, 1.0f) * rad;
	float px = cx + cosf(hr) * sr, py = cy + sinf(hr) * sr;
	draw_line(&u->fb, cx, cy, px, py, 1.0f, rgba(255, 255, 255, 110));
	fill_circle(&u->fb, px, py, (float)S(u, 4.5f), LC_DIV);
	fill_circle(&u->fb, px, py, (float)S(u, 3.5f), LC_KNOB);
	return ret;
}
