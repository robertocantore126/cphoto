/* Crop Tool (TO1, port of photocraft ui-egui crop_ui.rs, crop_presets.rs, crop_straighten.rs). */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include <stdio.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

typedef enum {
	CROP_DRAG_NONE,
	CROP_DRAG_DRAW,
	CROP_DRAG_MOVE,
	CROP_DRAG_RESIZE,
	CROP_DRAG_ROTATE,
	CROP_DRAG_STRAIGHTEN
} CropDragKind;

/* The crop frame. DEFAULT is the untouched frame the tool shows on entry (the selection or the
 * whole document): leaving the tool drops it. EDITED is a frame the user changed: leaving the tool
 * commits it, Esc drops it. It used to be two flags, `active` and `default_frame`, whose fourth
 * combination (not active but default) the code could reach and nothing read. */
typedef enum { CROP_FRAME_NONE, CROP_FRAME_DEFAULT, CROP_FRAME_EDITED } CropFrame;

static struct {
	CropFrame frame;
	bool drag_moved, delete_pixels, straighten_armed;
	uint64_t doc_id, dismissed_doc_id;
	int doc_w, doc_h;
	double rect[4], angle;
	int ratio_preset; /* 0 Free, 1 Orig, 2 1:1, 3 4:5, 4 5:7, 5 2:3, 6 16:9, 7 Custom W:H */
	float custom_w, custom_h;
	int overlay; /* 0 Thirds, 1 Grid, 2 Diagonal, 3 Golden, 4 None */

	CropDragKind drag;
	int hx, hy;
	double start[2], anchor[2], rect0[4], angle0, center[2], grab, ruler_a[2], ruler_b[2];
} g_crop = {
	.delete_pixels = true,
	.custom_w = 4.0f,
	.custom_h = 5.0f
};

static bool frame_shown(void) { return g_crop.frame != CROP_FRAME_NONE; }
/* the user changed the frame: from now on leaving the tool commits it */
static void frame_edited(void) { if (frame_shown()) g_crop.frame = CROP_FRAME_EDITED; }

static double norm_angle(double deg) {
	if (!isfinite(deg)) return 0.0;
	double a = fmod(deg, 360.0);
	if (a < 0.0) a += 360.0;
	return a > 180.0 ? a - 360.0 : a;
}

static void rect_center(const double r[4], double *cx, double *cy) {
	*cx = (r[0] + r[2]) * 0.5;
	*cy = (r[1] + r[3]) * 0.5;
}

static void turn_pt(double px, double py, double cx, double cy, double deg, double *ox, double *oy) {
	double rad = deg * (M_PI / 180.0), s = sin(rad), c = cos(rad);
	double dx = px - cx, dy = py - cy;
	*ox = cx + c * dx - s * dy;
	*oy = cy + s * dx + c * dy;
}

static void frame_corners(const double r[4], double deg, double out[4][2]) {
	double cx, cy;
	rect_center(r, &cx, &cy);
	double raw[4][2] = { {r[0], r[1]}, {r[2], r[1]}, {r[2], r[3]}, {r[0], r[3]} };
	for (int i = 0; i < 4; i++) turn_pt(raw[i][0], raw[i][1], cx, cy, deg, &out[i][0], &out[i][1]);
}

static double current_ratio(const Document *d) {
	switch (g_crop.ratio_preset) {
	case 1: return d ? (double)d->w / (double)imax(d->h, 1) : 1.0;
	case 2: return 1.0;
	case 3: return 4.0 / 5.0;
	case 4: return 5.0 / 7.0;
	case 5: return 2.0 / 3.0;
	case 6: return 16.0 / 9.0;
	case 7: return (g_crop.custom_w > 0.0f && g_crop.custom_h > 0.0f) ? (double)g_crop.custom_w / g_crop.custom_h : 0.0;
	default: return 0.0;
	}
}

static void fit_ratio_center(double r[4], double ratio) {
	if (ratio <= 0.0) return;
	double w = r[2] - r[0], h = r[3] - r[1];
	if (w <= 0.0 || h <= 0.0) return;
	if (fabs((w / h) / ratio - 1.0) < 1e-6) return;
	double cx = (r[0] + r[2]) * 0.5, cy = (r[1] + r[3]) * 0.5;
	if (w / h > ratio) w = h * ratio;
	else h = w / ratio;
	r[0] = cx - w * 0.5; r[1] = cy - h * 0.5;
	r[2] = cx + w * 0.5; r[3] = cy + h * 0.5;
}

static void init_default_frame(const Document *d) {
	if (!d) return;
	Rect b = d->has_selection ? rect_isect(sel_bounds(d), doc_bounds(d)) : doc_bounds(d);
	if (rect_is_empty(b)) b = doc_bounds(d);
	g_crop.rect[0] = b.x0; g_crop.rect[1] = b.y0;
	g_crop.rect[2] = b.x1; g_crop.rect[3] = b.y1;
	g_crop.angle = 0.0;
	g_crop.frame = CROP_FRAME_DEFAULT;
	g_crop.doc_id = d->id;
	g_crop.doc_w = d->w;
	g_crop.doc_h = d->h;
	g_crop.drag = CROP_DRAG_NONE;
	g_crop.straighten_armed = false;
	double r = current_ratio(d);
	if (r > 0.0) fit_ratio_center(g_crop.rect, r);
}

static void hit_rect(const double r[4], double px, double py, double tol, int *ohx, int *ohy, int *ozone) {
	double tx = fmin(tol, fmax((r[2] - r[0]) * 0.25, 0.0));
	double ty = fmin(tol, fmax((r[3] - r[1]) * 0.25, 0.0));
	bool in_x = px >= r[0] - tol && px <= r[2] + tol;
	bool in_y = py >= r[1] - tol && py <= r[3] + tol;
	int hx = 0, hy = 0;
	if (in_y) {
		bool nl = (r[0] - px) <= tol && (px - r[0]) <= tx;
		bool nr = (px - r[2]) <= tol && (r[2] - px) <= tx;
		if (nl && nr) hx = fabs(px - r[0]) <= fabs(px - r[2]) ? -1 : 1;
		else if (nl) hx = -1;
		else if (nr) hx = 1;
	}
	if (in_x) {
		bool nt = (r[1] - py) <= tol && (py - r[1]) <= ty;
		bool nb = (py - r[3]) <= tol && (r[3] - py) <= ty;
		if (nt && nb) hy = fabs(py - r[1]) <= fabs(py - r[3]) ? -1 : 1;
		else if (nt) hy = -1;
		else if (nb) hy = 1;
	}
	*ohx = hx; *ohy = hy;
	if (hx || hy) *ozone = 1;
	else if (px > r[0] && px < r[2] && py > r[1] && py < r[3]) *ozone = 2;
	else *ozone = 0;
}

static int crop_hit_test(const App *a, double dx, double dy, int *ohx, int *ohy) {
	double lx = dx, ly = dy, cx, cy;
	rect_center(g_crop.rect, &cx, &cy);
	if (g_crop.angle != 0.0) turn_pt(dx, dy, cx, cy, -g_crop.angle, &lx, &ly);
	double tol = 10.0 / fmax(a->zoom, 0.05);
	int z = 0;
	hit_rect(g_crop.rect, lx, ly, tol, ohx, ohy, &z);
	return z;
}

static void resize_rect(const double r[4], int hx, int hy, double dx, double dy, double ratio, bool alt, double out[4]) {
	double fx = hx == 1 ? (alt ? (r[0] + r[2]) * 0.5 : r[0]) : hx == -1 ? (alt ? (r[0] + r[2]) * 0.5 : r[2]) : (r[0] + r[2]) * 0.5;
	double fy = hy == 1 ? (alt ? (r[1] + r[3]) * 0.5 : r[1]) : hy == -1 ? (alt ? (r[1] + r[3]) * 0.5 : r[3]) : (r[1] + r[3]) * 0.5;
	double ex = hx == 1 ? r[2] + dx - fx : hx == -1 ? r[0] + dx - fx : (r[2] - r[0]) * 0.5;
	double ey = hy == 1 ? r[3] + dy - fy : hy == -1 ? r[1] + dy - fy : (r[3] - r[1]) * 0.5;
	bool cx = (hx == 0 || alt), cy = (hy == 0 || alt);
	if (ratio > 0.0) {
		double w = fabs(ex) * (cx ? 2.0 : 1.0), h = fabs(ey) * (cy ? 2.0 : 1.0);
		if (hx && hy) { double s = fmax(w / ratio, h); w = s * ratio; h = s; }
		else if (hx) { h = w / ratio; }
		else if (hy) { w = h * ratio; }
		ex = (ex < 0.0 ? -1.0 : 1.0) * (cx ? w * 0.5 : w);
		ey = (ey < 0.0 ? -1.0 : 1.0) * (cy ? h * 0.5 : h);
	}
	double ax = cx ? fx - ex : fx, bx = cx ? fx + ex : fx + ex;
	double ay = cy ? fy - ey : fy, by = cy ? fy + ey : fy + ey;
	out[0] = fmin(ax, bx); out[2] = fmax(ax, bx);
	out[1] = fmin(ay, by); out[3] = fmax(ay, by);
}

static void resize_turned(const double r[4], double deg, int hx, int hy, double dx, double dy, double ratio, bool alt, double out[4]) {
	if (deg == 0.0) { resize_rect(r, hx, hy, dx, dy, ratio, alt, out); return; }
	double lx, ly, n[4], cx, cy, ncx, ncy;
	rect_center(r, &cx, &cy);
	turn_pt(dx, dy, 0.0, 0.0, -deg, &lx, &ly);
	resize_rect(r, hx, hy, lx, ly, ratio, alt, n);
	turn_pt((n[0] + n[2]) * 0.5, (n[1] + n[3]) * 0.5, cx, cy, deg, &ncx, &ncy);
	double hw = (n[2] - n[0]) * 0.5, hh = (n[3] - n[1]) * 0.5;
	out[0] = ncx - hw; out[2] = ncx + hw;
	out[1] = ncy - hh; out[3] = ncy + hh;
}

static void fit_straightened_frame(double w, double h, double cw, double ch, double deg, double out[4]) {
	double rad = fabs(deg) * (M_PI / 180.0), s = fabs(sin(rad)), c = fabs(cos(rad));
	double kw = (w * c + h * s > 1e-6) ? cw / (w * c + h * s) : 1.0;
	double kh = (w * s + h * c > 1e-6) ? ch / (w * s + h * c) : 1.0;
	double k = fmin(1.0, fmin(kw, kh));
	double hw = w * k * 0.5, hh = h * k * 0.5, cx = cw * 0.5, cy = ch * 0.5;
	out[0] = cx - hw; out[1] = cy - hh; out[2] = cx + hw; out[3] = cy + hh;
}

bool app_crop_pending(const App *a) {
	return cphoto_env_on("CPHOTO_CROP") && a->s.tool == TOOL_CROP && a->s.doc && g_crop.frame == CROP_FRAME_EDITED && g_crop.doc_id == a->s.doc->id;
}

void app_crop_cancel(App *a) {
	if (a && a->s.doc) g_crop.dismissed_doc_id = a->s.doc->id;
	g_crop.frame = CROP_FRAME_NONE;
	g_crop.drag = CROP_DRAG_NONE;
	g_crop.straighten_armed = false;
	g_crop.angle = 0.0;
}

bool app_crop_commit(App *a) {
	if (!a || !a->s.doc || !frame_shown() || !cphoto_env_on("CPHOTO_CROP")) return false;
	int x0 = (int)llround(g_crop.rect[0]), y0 = (int)llround(g_crop.rect[1]);
	int x1 = (int)llround(g_crop.rect[2]), y1 = (int)llround(g_crop.rect[3]);
	if (x1 <= x0 || y1 <= y0) return false;
	Rect r = rect_make(x0, y0, x1, y1);
	double deg = g_crop.angle;
	g_crop.dismissed_doc_id = a->s.doc->id;
	g_crop.frame = CROP_FRAME_NONE;
	g_crop.drag = CROP_DRAG_NONE;
	g_crop.angle = 0.0;
	bool ok = engine_crop_with_angle(&a->s, r, deg, g_crop.delete_pixels, INTERP_BICUBIC);
	if (ok) {
		g_crop.doc_w = a->s.doc->w;
		g_crop.doc_h = a->s.doc->h;
		app_fit(a);
	}
	return ok;
}

void app_crop_sync(App *a) {
	if (!cphoto_env_on("CPHOTO_CROP") || !a->s.doc) { g_crop.frame = CROP_FRAME_NONE; return; }
	if (a->s.tool != TOOL_CROP) {
		if (g_crop.frame == CROP_FRAME_EDITED && g_crop.doc_id == a->s.doc->id) app_crop_commit(a);
		else g_crop.frame = CROP_FRAME_NONE;
		g_crop.dismissed_doc_id = 0;
		return;
	}
	if (frame_shown() && (g_crop.doc_id != a->s.doc->id || g_crop.doc_w != a->s.doc->w || g_crop.doc_h != a->s.doc->h)) {
		if (g_crop.frame == CROP_FRAME_DEFAULT) g_crop.frame = CROP_FRAME_NONE;
		else app_crop_cancel(a);
	}
	if (!frame_shown() && g_crop.dismissed_doc_id != a->s.doc->id) init_default_frame(a->s.doc);
}

bool app_crop_options_bar(App *a, Rect bar, int x) {
	if (a->s.tool != TOOL_CROP || !cphoto_env_on("CPHOTO_CROP")) return false;
	Ui *u = &a->ui;
	Document *d = a->s.doc;
	int bh = S(u, 26), cy = (bar.y0 + bar.y1 - bh) / 2;
	static const char *ratios[] = { "Ratio", "Original Ratio", "1 : 1 (Square)", "4 : 5 (8 : 10)", "5 : 7", "2 : 3 (4 : 6)", "16 : 9", "W : H" };
	int prev = g_crop.ratio_preset;
	if (ui_dropdown(u, uid("crop.rat", 0), rect_xywh(x, cy, S(u, 124), bh), ratios, 8, &g_crop.ratio_preset, NULL) && d) {
		if (!frame_shown()) init_default_frame(d);
		double r = current_ratio(d);
		if (r > 0.0) { fit_ratio_center(g_crop.rect, r); if (g_crop.ratio_preset != prev) frame_edited(); }
	}
	x += S(u, 130);
	if (g_crop.ratio_preset == 7) {
		if (ui_number(u, uid("crop.rw", 0), rect_xywh(x, cy, S(u, 50), bh), &g_crop.custom_w, 0.01f, 10000, 0.1f, NULL, 2) && d && frame_shown()) {
			fit_ratio_center(g_crop.rect, current_ratio(d)); frame_edited();
		}
		x += S(u, 54);
		if (ui_icon_button(u, uid("crop.sw", 0), rect_xywh(x, cy, bh, bh), "arrow-left-right", false, true)) {
			float tmp = g_crop.custom_w; g_crop.custom_w = g_crop.custom_h; g_crop.custom_h = tmp;
			if (d && frame_shown()) { fit_ratio_center(g_crop.rect, current_ratio(d)); frame_edited(); }
		}
		x += bh + S(u, 4);
		if (ui_number(u, uid("crop.rh", 0), rect_xywh(x, cy, S(u, 50), bh), &g_crop.custom_h, 0.01f, 10000, 0.1f, NULL, 2) && d && frame_shown()) {
			fit_ratio_center(g_crop.rect, current_ratio(d)); frame_edited();
		}
		x += S(u, 56);
	}
	if (ui_icon_button(u, uid("crop.str", 0), rect_xywh(x, cy, S(u, 96), bh), "spirit-level", g_crop.straighten_armed, d != NULL))
		g_crop.straighten_armed = !g_crop.straighten_armed;
	x += S(u, 102);
	static const char *ovs[] = { "Thirds", "Grid", "Diagonal", "Golden Ratio", "None" };
	ui_dropdown(u, uid("crop.ov", 0), rect_xywh(x, cy, S(u, 108), bh), ovs, 5, &g_crop.overlay, NULL);
	x += S(u, 114);
	ui_checkbox(u, uid("crop.del", 0), rect_xywh(x, bar.y0, S(u, 146), rect_h(bar)), "Delete Cropped Pixels", &g_crop.delete_pixels);
	x += S(u, 152);
	if (ui_text_button(u, uid("crop.rst", 0), rect_xywh(x, cy, S(u, 58), bh), "Reset", false, d != NULL && frame_shown()))
		init_default_frame(d);
	int rx = bar.x1 - S(u, 10) - bh;
	if (ui_icon_button(u, uid("crop.ok", 0), rect_xywh(rx, cy, bh, bh), "check", true, d != NULL && frame_shown()))
		app_crop_commit(a);
	rx -= bh + S(u, 4);
	if (ui_icon_button(u, uid("crop.no", 0), rect_xywh(rx, cy, bh, bh), "x", false, d != NULL && frame_shown()))
		app_crop_cancel(a);
	return true;
}

bool app_crop_press(App *a, int sx, int sy, int button, int mods) {
	if (a->s.tool != TOOL_CROP || !a->s.doc || button != 0 || !cphoto_env_on("CPHOTO_CROP")) return false;
	double dx, dy;
	app_scr_to_doc(a, sx + 0.5, sy + 0.5, &dx, &dy);
	g_crop.dismissed_doc_id = 0;
	if (!frame_shown()) init_default_frame(a->s.doc);
	if (g_crop.straighten_armed || (mods & KMOD_CTRL)) {
		g_crop.drag = CROP_DRAG_STRAIGHTEN;
		g_crop.ruler_a[0] = g_crop.ruler_b[0] = dx;
		g_crop.ruler_a[1] = g_crop.ruler_b[1] = dy;
		return true;
	}
	int hx = 0, hy = 0;
	int z = crop_hit_test(a, dx, dy, &hx, &hy);
	g_crop.drag_moved = false;
	g_crop.start[0] = g_crop.anchor[0] = dx;
	g_crop.start[1] = g_crop.anchor[1] = dy;
	memcpy(g_crop.rect0, g_crop.rect, sizeof g_crop.rect);
	g_crop.angle0 = g_crop.angle;
	if (z == 1) { g_crop.drag = CROP_DRAG_RESIZE; g_crop.hx = hx; g_crop.hy = hy; }
	else if (z == 2 && g_crop.frame != CROP_FRAME_DEFAULT) { g_crop.drag = CROP_DRAG_MOVE; }
	else if (z == 0) {
		rect_center(g_crop.rect, &g_crop.center[0], &g_crop.center[1]);
		g_crop.grab = atan2(dy - g_crop.center[1], dx - g_crop.center[0]);
		g_crop.drag = CROP_DRAG_ROTATE;
	} else {
		g_crop.angle = 0.0;
		g_crop.drag = CROP_DRAG_DRAW;
	}
	return true;
}

bool app_crop_motion(App *a, double sx, double sy, int mods) {
	if (a->s.tool != TOOL_CROP || g_crop.drag == CROP_DRAG_NONE || !a->s.doc) return false;
	double dx, dy;
	app_scr_to_doc(a, sx + 0.5, sy + 0.5, &dx, &dy);
	double ddx = dx - g_crop.start[0], ddy = dy - g_crop.start[1];
	double r = current_ratio(a->s.doc);
	if (g_crop.drag == CROP_DRAG_STRAIGHTEN) {
		g_crop.ruler_b[0] = dx; g_crop.ruler_b[1] = dy;
		return true;
	}
	if (g_crop.drag == CROP_DRAG_ROTATE) {
		double a_deg = g_crop.angle0 + (atan2(dy - g_crop.center[1], dx - g_crop.center[0]) - g_crop.grab) * (180.0 / M_PI);
		if (mods & KMOD_SHIFT) a_deg = round(a_deg / 15.0) * 15.0;
		g_crop.angle = norm_angle(a_deg);
		g_crop.drag_moved |= fabs(g_crop.angle - g_crop.angle0) > 1e-4;
	} else if (g_crop.drag == CROP_DRAG_MOVE) {
		for (int i = 0; i < 4; i++) g_crop.rect[i] = g_crop.rect0[i] + ((i & 1) ? ddy : ddx);
		g_crop.drag_moved |= fabs(ddx) > 0.5 || fabs(ddy) > 0.5;
	} else if (g_crop.drag == CROP_DRAG_RESIZE) {
		if (r <= 0.0 && (mods & KMOD_SHIFT)) r = (g_crop.rect0[2] - g_crop.rect0[0]) / fmax(g_crop.rect0[3] - g_crop.rect0[1], 1.0);
		resize_turned(g_crop.rect0, g_crop.angle, g_crop.hx, g_crop.hy, ddx, ddy, r, (mods & KMOD_ALT) != 0, g_crop.rect);
		g_crop.drag_moved = true;
	} else if (g_crop.drag == CROP_DRAG_DRAW) {
		if (a->space) {
			g_crop.anchor[0] += dx - g_crop.start[0]; g_crop.anchor[1] += dy - g_crop.start[1];
		}
		g_crop.start[0] = dx; g_crop.start[1] = dy;
		double vx = dx - g_crop.anchor[0], vy = dy - g_crop.anchor[1];
		if (r > 0.0 || (mods & KMOD_SHIFT)) {
			double k = r > 0.0 ? r : 1.0;
			if (fabs(vx) / k >= fabs(vy)) vy = copysign(fabs(vx) / k, vy == 0 ? 1.0 : vy);
			else vx = copysign(fabs(vy) * k, vx == 0 ? 1.0 : vx);
		}
		double ex = g_crop.anchor[0] + vx, ey = g_crop.anchor[1] + vy;
		double ax = (mods & KMOD_ALT) ? 2.0 * g_crop.anchor[0] - ex : g_crop.anchor[0];
		double ay = (mods & KMOD_ALT) ? 2.0 * g_crop.anchor[1] - ey : g_crop.anchor[1];
		g_crop.rect[0] = fmin(ax, ex); g_crop.rect[2] = fmax(ax, ex);
		g_crop.rect[1] = fmin(ay, ey); g_crop.rect[3] = fmax(ay, ey);
		g_crop.drag_moved |= (g_crop.rect[2] - g_crop.rect[0]) > 2.0 && (g_crop.rect[3] - g_crop.rect[1]) > 2.0;
	}
	return true;
}

bool app_crop_release(App *a, int sx, int sy, int mods) {
	if (a->s.tool != TOOL_CROP || g_crop.drag == CROP_DRAG_NONE) return false;
	app_crop_motion(a, sx + 0.5, sy + 0.5, mods);
	if (g_crop.drag == CROP_DRAG_STRAIGHTEN) {
		double vx = g_crop.ruler_b[0] - g_crop.ruler_a[0], vy = g_crop.ruler_b[1] - g_crop.ruler_a[1];
		if (hypot(vx, vy) * a->zoom >= 8.0) {
			double deg = atan2(vy, vx) * (180.0 / M_PI);
			while (deg > 45.0) deg -= 90.0;
			while (deg <= -45.0) deg += 90.0;
			g_crop.angle = norm_angle(g_crop.angle + deg);
			if (g_crop.straighten_armed && a->s.doc) {
				double w = g_crop.rect[2] - g_crop.rect[0], h = g_crop.rect[3] - g_crop.rect[1];
				fit_straightened_frame(w, h, a->s.doc->w, a->s.doc->h, g_crop.angle, g_crop.rect);
			}
			frame_edited();
		}
		g_crop.straighten_armed = false;
		g_crop.drag = CROP_DRAG_NONE;
		return true;
	}
	g_crop.drag = CROP_DRAG_NONE;
	if (g_crop.rect[2] - g_crop.rect[0] < 4.0 || g_crop.rect[3] - g_crop.rect[1] < 4.0) {
		memcpy(g_crop.rect, g_crop.rect0, sizeof g_crop.rect);
		g_crop.angle = g_crop.angle0;
	} else if (g_crop.drag_moved) {
		frame_edited();
	}
	return true;
}

static void dim_outside_quad(Fb *fb, Rect cr, double scx, double scy, double shw, double shh, double deg) {
	double rad = deg * (M_PI / 180.0), s = sin(rad), c = cos(rad);
	for (int y = cr.y0; y < cr.y1; y++) {
		double dy = (y + 0.5) - scy, xlo = cr.x0, xhi = cr.x1;
		if (fabs(c) > 1e-6) {
			double a = (-shw - dy * s) / c + scx, b = (shw - dy * s) / c + scx;
			xlo = fmax(xlo, fmin(a, b)); xhi = fmin(xhi, fmax(a, b));
		} else if (fabs(dy * s) > shw) { xlo = cr.x1; xhi = cr.x0; }
		if (fabs(s) > 1e-6) {
			double a = (dy * c - shh) / s + scx, b = (dy * c + shh) / s + scx;
			xlo = fmax(xlo, fmin(a, b)); xhi = fmin(xhi, fmax(a, b));
		} else if (fabs(dy * c) > shh) { xlo = cr.x1; xhi = cr.x0; }
		int ix0 = iclamp((int)ceil(xlo), cr.x0, cr.x1), ix1 = iclamp((int)floor(xhi), cr.x0, cr.x1);
		uint32_t *row = fb->px + (size_t)y * fb->w;
		if (ix0 >= ix1) {
			for (int x = cr.x0; x < cr.x1; x++) {
				uint32_t p = row[x];
				row[x] = (p & 0xFF000000u) | ((((p >> 16) & 255) * 2 / 5) << 16) | ((((p >> 8) & 255) * 2 / 5) << 8) | ((p & 255) * 2 / 5);
			}
		} else {
			for (int x = cr.x0; x < ix0; x++) {
				uint32_t p = row[x];
				row[x] = (p & 0xFF000000u) | ((((p >> 16) & 255) * 2 / 5) << 16) | ((((p >> 8) & 255) * 2 / 5) << 8) | ((p & 255) * 2 / 5);
			}
			for (int x = ix1; x < cr.x1; x++) {
				uint32_t p = row[x];
				row[x] = (p & 0xFF000000u) | ((((p >> 16) & 255) * 2 / 5) << 16) | ((((p >> 8) & 255) * 2 / 5) << 8) | ((p & 255) * 2 / 5);
			}
		}
	}
}

static void draw_crop_guides(Fb *fb, const double sq[4][2], float sc) {
	Color gc = rgba(255, 255, 255, 110);
	#define LERP_SEG(u0, v0, u1, v1) do { \
		double ax = sq[0][0] * (1 - (u0)) * (1 - (v0)) + sq[1][0] * (u0) * (1 - (v0)) + sq[3][0] * (1 - (u0)) * (v0) + sq[2][0] * (u0) * (v0); \
		double ay = sq[0][1] * (1 - (u0)) * (1 - (v0)) + sq[1][1] * (u0) * (1 - (v0)) + sq[3][1] * (1 - (u0)) * (v0) + sq[2][1] * (u0) * (v0); \
		double bx = sq[0][0] * (1 - (u1)) * (1 - (v1)) + sq[1][0] * (u1) * (1 - (v1)) + sq[3][0] * (1 - (u1)) * (v1) + sq[2][0] * (u1) * (v1); \
		double by = sq[0][1] * (1 - (u1)) * (1 - (v1)) + sq[1][1] * (u1) * (1 - (v1)) + sq[3][1] * (1 - (u1)) * (v1) + sq[2][1] * (u1) * (v1); \
		draw_line(fb, (float)ax, (float)ay, (float)bx, (float)by, sc, gc); \
	} while (0)
	if (g_crop.overlay == 0) {
		LERP_SEG(1.0 / 3, 0, 1.0 / 3, 1); LERP_SEG(2.0 / 3, 0, 2.0 / 3, 1);
		LERP_SEG(0, 1.0 / 3, 1, 1.0 / 3); LERP_SEG(0, 2.0 / 3, 1, 2.0 / 3);
	} else if (g_crop.overlay == 1) {
		for (int i = 1; i < 6; i++) { LERP_SEG(i / 6.0, 0, i / 6.0, 1); LERP_SEG(0, i / 6.0, 1, i / 6.0); }
	} else if (g_crop.overlay == 2) {
		LERP_SEG(0, 0, 1, 1); LERP_SEG(1, 0, 0, 1);
	} else if (g_crop.overlay == 3) {
		double p = 0.381966;
		LERP_SEG(p, 0, p, 1); LERP_SEG(1 - p, 0, 1 - p, 1);
		LERP_SEG(0, p, 1, p); LERP_SEG(0, 1 - p, 1, 1 - p);
	}
	#undef LERP_SEG
}

void app_crop_draw(App *a) {
	if (a->s.tool != TOOL_CROP || !a->s.doc || !frame_shown() || !cphoto_env_on("CPHOTO_CROP")) return;
	Fb *fb = &a->ui.fb;
	float sc = a->ui.sc;
	double q[4][2], sq[4][2], cx, cy, scx, scy;
	frame_corners(g_crop.rect, g_crop.angle, q);
	rect_center(g_crop.rect, &cx, &cy);
	for (int i = 0; i < 4; i++) app_doc_to_scr(a, q[i][0], q[i][1], &sq[i][0], &sq[i][1]);
	app_doc_to_scr(a, cx, cy, &scx, &scy);
	double va = cphoto_env_on("CPHOTO_VIEW_NAV") ? a->view_angle * (180.0 / M_PI) : 0.0;
	dim_outside_quad(fb, rect_isect(a->canvas_r, rect_make(0, 0, fb->w, fb->h)),
		scx, scy, (g_crop.rect[2] - g_crop.rect[0]) * 0.5 * a->zoom,
		(g_crop.rect[3] - g_crop.rect[1]) * 0.5 * a->zoom, g_crop.angle + va);
	draw_crop_guides(fb, sq, sc);
	for (int i = 0; i < 4; i++) {
		int j = (i + 1) & 3;
		draw_line(fb, (float)sq[i][0], (float)sq[i][1], (float)sq[j][0], (float)sq[j][1], 1.5f * sc, rgb(255, 255, 255));
		fill_rect(fb, rect_xywh((int)lround(sq[i][0]) - S(&a->ui, 4), (int)lround(sq[i][1]) - S(&a->ui, 4), S(&a->ui, 8), S(&a->ui, 8)), rgb(255, 255, 255));
		double mx = (sq[i][0] + sq[j][0]) * 0.5, my = (sq[i][1] + sq[j][1]) * 0.5;
		fill_rect(fb, rect_xywh((int)lround(mx) - S(&a->ui, 3), (int)lround(my) - S(&a->ui, 3), S(&a->ui, 6), S(&a->ui, 6)), rgb(255, 255, 255));
	}
	if (g_crop.drag == CROP_DRAG_STRAIGHTEN) {
		double x0, y0, x1, y1;
		app_doc_to_scr(a, g_crop.ruler_a[0], g_crop.ruler_a[1], &x0, &y0);
		app_doc_to_scr(a, g_crop.ruler_b[0], g_crop.ruler_b[1], &x1, &y1);
		draw_line(fb, (float)x0, (float)y0, (float)x1, (float)y1, 2.5f * sc, rgb(0, 0, 0));
		draw_line(fb, (float)x0, (float)y0, (float)x1, (float)y1, 1.2f * sc, rgb(120, 200, 255));
	}
}

bool app_crop_key(App *a, int vk, int mods) {
	if (a->s.tool != TOOL_CROP || !a->s.doc || !cphoto_env_on("CPHOTO_CROP")) return false;
	if (vk == VK_RETURN && frame_shown()) { app_crop_commit(a); return true; }
	if (vk == VK_ESCAPE && frame_shown()) { app_crop_cancel(a); return true; }
	if ((mods & (KMOD_CTRL | KMOD_ALT)) || !frame_shown()) return false;
	if (vk == 'X') {
		double cx, cy, hw = (g_crop.rect[2] - g_crop.rect[0]) * 0.5, hh = (g_crop.rect[3] - g_crop.rect[1]) * 0.5;
		rect_center(g_crop.rect, &cx, &cy);
		g_crop.rect[0] = cx - hh; g_crop.rect[2] = cx + hh;
		g_crop.rect[1] = cy - hw; g_crop.rect[3] = cy + hw;
		frame_edited();
		return true;
	}
	if (vk == 'O') { g_crop.overlay = (g_crop.overlay + 1) % 5; return true; }
	double step = (mods & KMOD_SHIFT) ? 10.0 : 1.0, dx = 0, dy = 0;
	if (vk == VK_LEFT) dx = -step; else if (vk == VK_RIGHT) dx = step;
	else if (vk == VK_UP) dy = -step; else if (vk == VK_DOWN) dy = step;
	else return false;
	g_crop.rect[0] += dx; g_crop.rect[2] += dx; g_crop.rect[1] += dy; g_crop.rect[3] += dy;
	frame_edited();
	return true;
}

LPCWSTR app_crop_cursor(App *a) {
	if (a->s.tool != TOOL_CROP || !frame_shown() || !cphoto_env_on("CPHOTO_CROP")) return NULL;
	if (g_crop.straighten_armed || (a->ui.mods & KMOD_CTRL)) return IDC_CROSS;
	int hx = 0, hy = 0;
	double mx, my;
	app_scr_to_doc(a, a->ui.mx + 0.5, a->ui.my + 0.5, &mx, &my);
	int z = crop_hit_test(a, mx, my, &hx, &hy);
	if (z == 2) return g_crop.frame == CROP_FRAME_DEFAULT ? IDC_CROSS : IDC_SIZEALL;
	if (z == 1) {
		double vx, vy;
		turn_pt((double)hx, (double)hy, 0, 0, g_crop.angle, &vx, &vy);
		double ang = fmod(atan2(vy, vx) + M_PI, M_PI);
		int q = ((int)llround(ang / (M_PI / 4.0))) & 3;
		return q == 0 ? IDC_SIZEWE : q == 1 ? IDC_SIZENWSE : q == 2 ? IDC_SIZENS : IDC_SIZENESW;
	}
	return IDC_ARROW;
}
