/* Blur Gallery's on-canvas handles, drawn while the Field / Iris / Tilt-Shift / Path / Spin Blur
 * dialog is open (Photoshop edits these blurs on the image, not with sliders). Pins live in the
 * dialog's FilterExParams in the layout filters.h gives filter_blur_gallery_rgba: positions are
 * fractions of the filter's target rect, radii and focus fractions of its shorter side.
 *   Field / Spin: click empty canvas adds a pin, drag moves one, right-click removes one.
 *   Iris / Spin: drag the rim handles to resize and rotate, the inner dot to set the feather.
 *   Tilt-Shift: drag the centre, the solid (focus) or dashed (transition) lines, or the knob to
 *   rotate. Path: click adds a point, drag moves one, right-click removes one.
 * The registered overlay "blurPins" (app_state.c) owns the canvas while this is open. */
#define PC_MEM_TAG MEM_UI
#include "gui_dialog.h"
#include "gui_blur_pins.h"
#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

enum { PART_NONE, PART_CENTRE, PART_RX, PART_RY, PART_FEATHER, PART_FOCUS, PART_TRANS, PART_ROT, PART_POINT };

static struct {
	int part, idx, sel;
	bool dragging;
	double grab[2];   /* doc point under the press, for moves */
} g_bp;

int gui_blur_pin_selected(void) { return g_bp.sel; }

bool gui_blur_pins_kind(FilterKind k) {
	return k == FILTER_FIELD_BLUR || k == FILTER_IRIS_BLUR || k == FILTER_TILT_SHIFT || k == FILTER_PATH_BLUR || k == FILTER_SPIN_BLUR;
}

typedef struct { double x0, y0, w, h, ss; } Frame;

static Frame frame_of(Rect t) {
	Frame f = { t.x0, t.y0, fmax(1.0, rect_w(t)), fmax(1.0, rect_h(t)), 0 };
	f.ss = fmin(f.w, f.h);
	return f;
}

static void to_doc(const Frame *f, double fx, double fy, double *x, double *y) { *x = f->x0 + fx * f->w; *y = f->y0 + fy * f->h; }
static void to_frac(const Frame *f, double x, double y, float *fx, float *fy) {
	*fx = (float)fmin(1.0, fmax(0.0, (x - f->x0) / f->w));
	*fy = (float)fmin(1.0, fmax(0.0, (y - f->y0) / f->h));
}

/* the pin array of this kind: centre x/y, rx, ry, angle at these float offsets (-1: none) */
typedef struct { float *base; int stride, count, max, x, y, rx, ry, ang, feather; } Pins;

static Pins pins_of(FilterKind k, FilterExParams *p) {
	Pins s = { p->kernel, 3, p->i45[0], BLUR_FIELD_MAX_PINS, 0, 1, -1, -1, -1, -1 };
	if (k == FILTER_IRIS_BLUR) { Pins i = { p->m45, 8, 1, 1, 1, 2, 3, 4, 5, 6 }; return i; }
	if (k == FILTER_TILT_SHIFT) { Pins t = { p->m45, 8, 1, 1, 1, 2, -1, -1, 5, -1 }; return t; }
	if (k == FILTER_SPIN_BLUR) { Pins sp = { p->kernel, 6, p->i45[0], BLUR_SPIN_MAX_PINS, 0, 1, 2, 3, 4, -1 }; return sp; }
	if (k == FILTER_PATH_BLUR) { Pins pa = { p->kernel, 2, p->i45[0], BLUR_PATH_MAX_POINTS, 0, 1, -1, -1, -1, -1 }; return pa; }
	return s;
}

static float *pin(const Pins *s, int i) { return s->base + (size_t)i * s->stride; }

/* a handle point of pin i in doc space */
static void handle_at(const Frame *f, const Pins *s, int i, int part, double *x, double *y) {
	const float *q = pin(s, i);
	double cx, cy;
	to_doc(f, q[s->x], q[s->y], &cx, &cy);
	double a = s->ang >= 0 ? q[s->ang] * M_PI / 180.0 : 0.0, ca = cos(a), sa = sin(a);
	double rx = s->rx >= 0 ? q[s->rx] * f->ss : 0.0, ry = s->ry >= 0 ? q[s->ry] * f->ss : 0.0;
	*x = cx; *y = cy;
	if (part == PART_RX) { *x += ca * rx; *y += sa * rx; }
	else if (part == PART_RY) { *x += -sa * ry; *y += ca * ry; }
	else if (part == PART_FEATHER) { double fr = q[s->feather] * rx; *x -= ca * fr; *y -= sa * fr; }
	else if (part == PART_ROT) { double r = 0.18 * f->ss; *x += ca * r; *y -= sa * r; }
}

static void scr(const App *a, double x, double y, float *sx, float *sy) {
	double u, v;
	app_doc_to_scr(a, x, y, &u, &v);
	*sx = (float)u; *sy = (float)v;
}

static void ring(App *a, double x, double y, float r, Color c) {
	float sx, sy;
	scr(a, x, y, &sx, &sy);
	stroke_circle(&a->ui.fb, sx, sy, r + 1.0f, 3.0f * a->ui.sc, rgba(0, 0, 0, 140));
	stroke_circle(&a->ui.fb, sx, sy, r, 1.5f * a->ui.sc, c);
}

static void line_doc(App *a, double x0, double y0, double x1, double y1, Color c, bool dashed) {
	float s0x, s0y, s1x, s1y;
	scr(a, x0, y0, &s0x, &s0y);
	scr(a, x1, y1, &s1x, &s1y);
	int n = dashed ? 24 : 1;
	for (int i = 0; i < n; i += dashed ? 2 : 1) {
		float t0 = (float)i / n, t1 = (float)(i + 1) / n;
		draw_line(&a->ui.fb, s0x + (s1x - s0x) * t0, s0y + (s1y - s0y) * t0, s0x + (s1x - s0x) * t1, s0y + (s1y - s0y) * t1,
			1.5f * a->ui.sc, c);
	}
}

static void ellipse(App *a, const Frame *f, const Pins *s, int i, double scale, Color c) {
	const float *q = pin(s, i);
	double cx, cy;
	to_doc(f, q[s->x], q[s->y], &cx, &cy);
	double an = q[s->ang] * M_PI / 180.0, ca = cos(an), sa = sin(an), rx = q[s->rx] * f->ss * scale, ry = q[s->ry] * f->ss * scale;
	double px = 0, py = 0;
	for (int k = 0; k <= 64; k++) {
		double t = k * 2.0 * M_PI / 64.0, u = cos(t) * rx, v = sin(t) * ry;
		double x = cx + u * ca - v * sa, y = cy + u * sa + v * ca;
		if (k) line_doc(a, px, py, x, y, c, false);
		px = x; py = y;
	}
}

/* Tilt-Shift: the line at distance d from the centre along the band normal, across the frame */
static void tilt_line(App *a, const Frame *f, const float *m, double d, Color c, bool dashed) {
	double cx, cy, an = m[5] * M_PI / 180.0, nx = sin(an), ny = cos(an), tx = ny, ty = -nx, L = f->w + f->h;
	to_doc(f, m[1], m[2], &cx, &cy);
	double bx = cx + nx * d * f->ss, by = cy + ny * d * f->ss;
	line_doc(a, bx - tx * L, by - ty * L, bx + tx * L, by + ty * L, c, dashed);
}

void gui_blur_pins_draw(App *a, FilterKind k, FilterExParams *p, Rect target) {
	if (!gui_blur_pins_kind(k) || !a->s.doc) return;
	Frame f = frame_of(target);
	Pins s = pins_of(k, p);
	Color wc = rgb(255, 255, 255), sel = rgb(80, 170, 255);
	float r = 7.0f * a->ui.sc;
	if (k == FILTER_TILT_SHIFT) {
		const float *m = p->m45;
		for (int sg = -1; sg <= 1; sg += 2) {
			tilt_line(a, &f, m, sg * m[3], wc, false);
			tilt_line(a, &f, m, sg * (m[3] + m[4]), wc, true);
		}
		double hx, hy;
		handle_at(&f, &s, 0, PART_ROT, &hx, &hy);
		ring(a, hx, hy, 4.0f * a->ui.sc, wc);
	}
	if (k == FILTER_PATH_BLUR)
		for (int i = 0; i + 1 < s.count; i++) {
			double x0, y0, x1, y1;
			to_doc(&f, pin(&s, i)[0], pin(&s, i)[1], &x0, &y0);
			to_doc(&f, pin(&s, i + 1)[0], pin(&s, i + 1)[1], &x1, &y1);
			line_doc(a, x0, y0, x1, y1, wc, false);
		}
	for (int i = 0; i < s.count; i++) {
		Color c = i == g_bp.sel ? sel : wc;
		double x, y;
		handle_at(&f, &s, i, PART_CENTRE, &x, &y);
		ring(a, x, y, r, c);
		if (s.rx < 0) continue;
		ellipse(a, &f, &s, i, 1.0, c);
		for (int part = PART_RX; part <= (s.feather >= 0 ? PART_FEATHER : PART_RY); part++) {
			handle_at(&f, &s, i, part, &x, &y);
			ring(a, x, y, 4.0f * a->ui.sc, c);
		}
	}
}

/* the handle under doc point (x, y), or PART_NONE */
static int hit(const App *a, const Frame *f, const Pins *s, FilterKind k, double x, double y, int *idx) {
	double tol = 9.0 * a->ui.sc / fmax(a->zoom, 0.05);
	for (int i = s->count - 1; i >= 0; i--)
		for (int part = PART_ROT; part >= PART_CENTRE; part--) {
			if ((part == PART_RX || part == PART_RY) && s->rx < 0) continue;
			if (part == PART_FEATHER && s->feather < 0) continue;
			if (part == PART_ROT && k != FILTER_TILT_SHIFT) continue;
			if (part == PART_FOCUS || part == PART_TRANS) continue;
			double hx, hy;
			handle_at(f, s, i, part, &hx, &hy);
			if (hypot(x - hx, y - hy) <= tol) { *idx = i; return part; }
		}
	if (k == FILTER_TILT_SHIFT) {   /* the lines: distance along the normal */
		const float *m = s->base;
		double cx, cy, an = m[5] * M_PI / 180.0;
		to_doc(f, m[1], m[2], &cx, &cy);
		double d = fabs((x - cx) * sin(an) + (y - cy) * cos(an));
		*idx = 0;
		if (fabs(d - m[3] * f->ss) <= tol) return PART_FOCUS;
		if (fabs(d - (m[3] + m[4]) * f->ss) <= tol) return PART_TRANS;
	}
	return PART_NONE;
}

static void drag_to(const Frame *f, Pins *s, FilterKind k, double x, double y) {
	float *q = pin(s, g_bp.idx);
	double cx, cy;
	to_doc(f, q[s->x], q[s->y], &cx, &cy);
	double dx = x - cx, dy = y - cy;
	switch (g_bp.part) {
	case PART_CENTRE: case PART_POINT: to_frac(f, x, y, &q[s->x], &q[s->y]); break;
	case PART_RX:   /* the rim handle sizes and turns the ellipse */
		q[s->rx] = (float)fmax(0.01, hypot(dx, dy) / f->ss);
		q[s->ang] = (float)(atan2(dy, dx) * 180.0 / M_PI);
		break;
	case PART_RY: {
		double an = q[s->ang] * M_PI / 180.0;
		q[s->ry] = (float)fmax(0.01, fabs(-dx * sin(an) + dy * cos(an)) / f->ss);
		break;
	}
	case PART_FEATHER: {
		double an = q[s->ang] * M_PI / 180.0, rx = fmax(1e-3, q[s->rx] * f->ss);
		q[s->feather] = (float)fmin(0.99, fmax(0.0, -(dx * cos(an) + dy * sin(an)) / rx));
		break;
	}
	case PART_ROT: q[5] = (float)(atan2(-dy, dx) * 180.0 / M_PI); break;
	case PART_FOCUS: case PART_TRANS: {
		double an = q[5] * M_PI / 180.0, d = fabs(dx * sin(an) + dy * cos(an)) / f->ss;
		if (g_bp.part == PART_FOCUS) q[3] = (float)fmin(2.0, d);
		else q[4] = (float)fmax(0.001, d - q[3]);
		break;
	}
	default: break;
	}
	(void)k;
}

static void set_count(FilterKind k, FilterExParams *p, int n) {
	if (k == FILTER_FIELD_BLUR || k == FILTER_SPIN_BLUR || k == FILTER_PATH_BLUR) p->i45[0] = n;
}

/* Adds a pin (Field / Spin: a copy of the selected one; Path: a point) at doc (x, y). */
static void add_pin(const Frame *f, Pins *s, FilterKind k, FilterExParams *p, double x, double y) {
	if (s->count >= s->max || s->stride * (s->count + 1) > 25) return;
	float *n = pin(s, s->count);
	if (s->count > 0) memcpy(n, pin(s, g_bp.sel < s->count ? g_bp.sel : s->count - 1), sizeof(float) * (size_t)s->stride);
	to_frac(f, x, y, &n[s->x], &n[s->y]);
	g_bp.sel = s->count;
	set_count(k, p, s->count + 1);
}

static bool remove_pin(Pins *s, FilterKind k, FilterExParams *p, int i) {
	int min = k == FILTER_PATH_BLUR ? 2 : 1;
	if (s->count <= min) return false;
	memmove(pin(s, i), pin(s, i + 1), sizeof(float) * (size_t)s->stride * (size_t)(s->count - 1 - i));
	set_count(k, p, s->count - 1);
	g_bp.sel = 0;
	return true;
}

int gui_blur_pins_input(App *a, FilterKind k, FilterExParams *p, Rect target, Rect card) {
	Ui *u = &a->ui;
	if (!gui_blur_pins_kind(k) || !a->s.doc || a->dlg_readonly) return BLUR_PINS_IDLE;
	Frame f = frame_of(target);
	Pins s = pins_of(k, p);
	double x, y;
	app_scr_to_doc(a, u->mx + 0.5, u->my + 0.5, &x, &y);
	bool on_canvas = rect_contains(a->canvas_r, u->mx, u->my) && !rect_contains(card, u->mx, u->my);
	if (g_bp.dragging) {
		if (u->down) { drag_to(&f, &s, k, x, y); return BLUR_PINS_MOVED; }
		g_bp.dragging = false;
		return BLUR_PINS_DONE;
	}
	if (!on_canvas || u->press_consumed) return BLUR_PINS_IDLE;
	int idx = 0, part = hit(a, &f, &s, k, x, y, &idx);
	if (u->rpressed && part == PART_CENTRE && remove_pin(&s, k, p, idx)) return BLUR_PINS_DONE;
	if (!u->pressed) return BLUR_PINS_IDLE;
	u->press_consumed = true;
	if (part == PART_NONE) {
		if (k != FILTER_FIELD_BLUR && k != FILTER_SPIN_BLUR && k != FILTER_PATH_BLUR) return BLUR_PINS_IDLE;
		add_pin(&f, &s, k, p, x, y);
		return BLUR_PINS_DONE;
	}
	g_bp.sel = (k == FILTER_TILT_SHIFT || k == FILTER_IRIS_BLUR) ? 0 : idx;
	g_bp.idx = idx; g_bp.part = part; g_bp.dragging = true;
	g_bp.grab[0] = x; g_bp.grab[1] = y;
	return BLUR_PINS_MOVED;
}

void gui_blur_pins_reset(void) { memset(&g_bp, 0, sizeof g_bp); }

bool gui_blur_pins_dragging(void) { return g_bp.dragging; }
