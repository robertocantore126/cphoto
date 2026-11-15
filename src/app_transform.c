/* Interactive Free Transform UI & live projective preview (TO2, port of photocraft transform_tool/). */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include <stdio.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

typedef enum { TF_HIT_NONE, TF_HIT_CORNER, TF_HIT_EDGE, TF_HIT_PIVOT, TF_HIT_INSIDE, TF_HIT_OUTSIDE } TfHitKind;
typedef struct { TfHitKind kind; int idx; } TfHit;

static struct {
	bool active, drag_moved, dragging, has_above;
	TransformMode mode;
	uint64_t doc_id;
	int layer_idx;
	Tool tool_at_open;
	InterpMode interp;

	double rect[4], quad[4][2], pivot[2], skew_v;
	TfHit drag_hit;
	double drag_start[2], quad0[4][2], pivot0[2];

	uint8_t *tex; /* straight RGBA U8 */
	int tw, th;
	float layer_alpha;
	Document *pd_under, *pd_above;
	CompCache under_cache, above_cache;
	bool under_inited, above_inited;
} g_tf = { .interp = INTERP_BICUBIC };

static double pt_dist(const double a[2], const double b[2]) { return hypot(a[0] - b[0], a[1] - b[1]); }

static void free_preview_data(void) {
	xfree(g_tf.tex); g_tf.tex = NULL; g_tf.tw = g_tf.th = 0;
	if (g_tf.under_inited) { cache_free(&g_tf.under_cache); g_tf.under_inited = false; }
	if (g_tf.above_inited) { cache_free(&g_tf.above_cache); g_tf.above_inited = false; }
	if (g_tf.pd_under) { doc_free(g_tf.pd_under); g_tf.pd_under = NULL; }
	if (g_tf.pd_above) { doc_free(g_tf.pd_above); g_tf.pd_above = NULL; }
	g_tf.has_above = false;
}

static bool point_in_quad(const double q[4][2], const double p[2]) {
	bool c = false;
	for (int i = 0; i < 4; i++) {
		int j = (i + 3) & 3;
		if ((q[i][1] > p[1]) != (q[j][1] > p[1]) &&
		    p[0] < (q[j][0] - q[i][0]) * (p[1] - q[i][1]) / (q[j][1] - q[i][1]) + q[i][0])
			c = !c;
	}
	return c;
}

static TfHit tf_hit_test(const double q[4][2], const double pivot[2], const double p[2], double tol) {
	double best_d = tol;
	int best_c = -1, best_e = -1;
	double dp = pt_dist(p, pivot);
	for (int i = 0; i < 4; i++) {
		double d = pt_dist(p, q[i]);
		if (d <= best_d) { best_d = d; best_c = i; }
	}
	if (dp <= tol && dp <= best_d) return (TfHit){ TF_HIT_PIVOT, 0 };
	if (best_c >= 0) return (TfHit){ TF_HIT_CORNER, best_c };
	best_d = tol;
	for (int i = 0; i < 4; i++) {
		int j = (i + 1) & 3;
		double m[2] = { (q[i][0] + q[j][0]) * 0.5, (q[i][1] + q[j][1]) * 0.5 };
		double d = pt_dist(p, m);
		if (d <= best_d) { best_d = d; best_e = i; }
	}
	if (best_e >= 0) return (TfHit){ TF_HIT_EDGE, best_e };
	return (TfHit){ point_in_quad(q, p) ? TF_HIT_INSIDE : TF_HIT_OUTSIDE, 0 };
}

static void quad_turns(const double q[4][2], double out[4]) {
	for (int k = 0; k < 4; k++) {
		const double *a = q[k], *b = q[(k + 1) & 3], *c = q[(k + 2) & 3];
		out[k] = (b[0] - a[0]) * (c[1] - b[1]) - (b[1] - a[1]) * (c[0] - b[0]);
	}
}

static bool quad_convex(const double q[4][2], double sign, double min_t) {
	double t[4];
	quad_turns(q, t);
	for (int i = 0; i < 4; i++) if (t[i] * sign <= min_t) return false;
	return true;
}

static void keep_convex_quad(const double from[4][2], double to[4][2]) {
	double t0[4];
	quad_turns(from, t0);
	double sign = t0[0] >= 0.0 ? 1.0 : -1.0;
	double min_t = fabs(t0[0]);
	for (int i = 1; i < 4; i++) min_t = fmin(min_t, fabs(t0[i]));
	min_t *= 1e-3;
	if (!isfinite(min_t) || min_t <= 0.0 || !quad_convex(from, sign, 0.0) || quad_convex(to, sign, min_t)) return;
	double lo = 0.0, hi = 1.0, tmp[4][2];
	for (int it = 0; it < 40; it++) {
		double mid = (lo + hi) * 0.5;
		for (int k = 0; k < 4; k++) {
			tmp[k][0] = from[k][0] + (to[k][0] - from[k][0]) * mid;
			tmp[k][1] = from[k][1] + (to[k][1] - from[k][1]) * mid;
		}
		if (quad_convex(tmp, sign, min_t)) lo = mid; else hi = mid;
	}
	for (int k = 0; k < 4; k++) {
		to[k][0] = from[k][0] + (to[k][0] - from[k][0]) * lo;
		to[k][1] = from[k][1] + (to[k][1] - from[k][1]) * lo;
	}
}

static void carry_pivot(const double q0[4][2], const double q1[4][2], const double p0[2], double p1[2]) {
	static const double unit[4] = { 0.0, 0.0, 1.0, 1.0 };
	Homography h0, h1, inv0;
	if (!homography_rect_to_quad(unit, q0, &h0) || !homography_inverse(&h0, &inv0) ||
	    !homography_rect_to_quad(unit, q1, &h1)) {
		p1[0] = (q1[0][0] + q1[1][0] + q1[2][0] + q1[3][0]) * 0.25;
		p1[1] = (q1[0][1] + q1[1][1] + q1[2][1] + q1[3][1]) * 0.25;
		return;
	}
	double u, v;
	homography_apply(&inv0, p0[0], p0[1], &u, &v);
	homography_apply(&h1, u, v, &p1[0], &p1[1]);
}

static void tf_parts_readout(double *ow, double *oh, double *oang, double *oskew_h) {
	double w0 = fmax(g_tf.rect[2] - g_tf.rect[0], 1e-6), h0 = fmax(g_tf.rect[3] - g_tf.rect[1], 1e-6);
	double c0x = (g_tf.quad[1][0] - g_tf.quad[0][0]) / w0, c0y = (g_tf.quad[1][1] - g_tf.quad[0][1]) / w0;
	double c1x = (g_tf.quad[3][0] - g_tf.quad[0][0]) / h0, c1y = (g_tf.quad[3][1] - g_tf.quad[0][1]) / h0;
	double sv = g_tf.skew_v * (M_PI / 180.0);
	double ang = atan2(c0y, c0x) - sv;
	double sx = hypot(c0x, c0y) * cos(sv);
	double sn = sin(ang), cs = cos(ang);
	double gx = c1x * cs + c1y * sn, gy = -c1x * sn + c1y * cs;
	double sh = fabs(gy) < 1e-12 ? 0.0 : atan(-gx / gy);
	*ow = sx * 100.0; *oh = gy * 100.0;
	*oang = ang * (180.0 / M_PI);
	*oskew_h = sh * (180.0 / M_PI);
}

static void tf_scale_about_pivot(double sx_pct, double sy_pct) {
	double ow, oh, ang, sh;
	tf_parts_readout(&ow, &oh, &ang, &sh);
	double ku = fabs(ow) > 1e-6 ? sx_pct / ow : 1.0, kv = fabs(oh) > 1e-6 ? sy_pct / oh : 1.0;
	static const double unit[4] = { 0.0, 0.0, 1.0, 1.0 };
	Homography h, inv;
	if (!homography_rect_to_quad(unit, g_tf.quad, &h) || !homography_inverse(&h, &inv)) return;
	double pu, pv;
	homography_apply(&inv, g_tf.pivot[0], g_tf.pivot[1], &pu, &pv);
	double r[4] = { pu - pu * ku, pv - pv * kv, pu + (1.0 - pu) * ku, pv + (1.0 - pv) * kv };
	double us[4][2] = { {r[0], r[1]}, {r[2], r[1]}, {r[2], r[3]}, {r[0], r[3]} };
	for (int i = 0; i < 4; i++) homography_apply(&h, us[i][0], us[i][1], &g_tf.quad[i][0], &g_tf.quad[i][1]);
}

static void tf_rotate_about_pivot(double deg) {
	double ow, oh, ang, sh;
	tf_parts_readout(&ow, &oh, &ang, &sh);
	double da = (deg - ang) * (M_PI / 180.0), sn = sin(da), cs = cos(da);
	for (int i = 0; i < 4; i++) {
		double dx = g_tf.quad[i][0] - g_tf.pivot[0], dy = g_tf.quad[i][1] - g_tf.pivot[1];
		g_tf.quad[i][0] = g_tf.pivot[0] + dx * cs - dy * sn;
		g_tf.quad[i][1] = g_tf.pivot[1] + dx * sn + dy * cs;
	}
}

static void build_preview_texture(const Surface *moving, const Layer *mask_src, int ox, int oy, Rect sr) {
	int sw = imax(1, rect_w(sr)), sh = imax(1, rect_h(sr));
	int tw = sw, th = sh;
	if (tw > 1024 || th > 1024) {
		double k = 1024.0 / (double)imax(tw, th);
		tw = imax(1, (int)lround(tw * k));
		th = imax(1, (int)lround(th * k));
	}
	g_tf.tw = tw; g_tf.th = th;
	g_tf.tex = xmalloc((size_t)tw * th * 4);
	float *tmp = xmalloc((size_t)sw * sh * 4 * sizeof(float));
	surface_read_rgba_region(moving, sr, tmp);
	float *mbuf = NULL;
	if (mask_src && mask_src->has_mask && mask_src->mask_enabled) {
		mbuf = xmalloc((size_t)sw * sh * sizeof(float));
		Rect mr = rect_make(sr.x0 - ox, sr.y0 - oy, sr.x1 - ox, sr.y1 - oy);
		surface_read_mask_region(&mask_src->mask, mr, mbuf);
	}
	for (int y = 0; y < th; y++) {
		int sy = iclamp((int)(((y + 0.5) / th) * sh), 0, sh - 1);
		for (int x = 0; x < tw; x++) {
			int sx = iclamp((int)(((x + 0.5) / tw) * sw), 0, sw - 1);
			const float *p = tmp + ((size_t)sy * sw + sx) * 4;
			float al = p[3] * (mbuf ? mbuf[(size_t)sy * sw + sx] : 1.0f);
			uint8_t *o = g_tf.tex + ((size_t)y * tw + x) * 4;
			o[0] = (uint8_t)(fclamp(p[0], 0, 1) * 255.0f + 0.5f);
			o[1] = (uint8_t)(fclamp(p[1], 0, 1) * 255.0f + 0.5f);
			o[2] = (uint8_t)(fclamp(p[2], 0, 1) * 255.0f + 0.5f);
			o[3] = (uint8_t)(fclamp(al, 0, 1) * 255.0f + 0.5f);
		}
	}
	xfree(mbuf);
	xfree(tmp);
}

bool app_transform_active(const App *a) {
	return g_tf.active && a && a->s.doc && g_tf.doc_id == a->s.doc->id;
}

bool app_transform_start(App *a, TransformMode mode) {
	if (!cphoto_env_on("CPHOTO_TRANSFORM") || !a) return false;
	if (app_transform_active(a)) { g_tf.mode = mode; return true; }
	char err[128];
	if (!engine_transform_can_start(&a->s, err, sizeof err)) {
		snprintf(a->s.status, sizeof a->s.status, "%s", err);
		return false;
	}
	free_preview_data();
	Document *d = a->s.doc;
	Layer *l = doc_active(d);
	Rect cb = engine_transform_bounds(d, l);
	Rect fb = d->has_selection ? sel_bounds(d) : cb;
	g_tf.active = true;
	g_tf.mode = mode;
	g_tf.doc_id = d->id;
	g_tf.layer_idx = d->active;
	g_tf.tool_at_open = a->s.tool;
	g_tf.skew_v = 0.0;
	g_tf.rect[0] = fb.x0; g_tf.rect[1] = fb.y0; g_tf.rect[2] = fb.x1; g_tf.rect[3] = fb.y1;
	double q[4][2] = { {fb.x0, fb.y0}, {fb.x1, fb.y0}, {fb.x1, fb.y1}, {fb.x0, fb.y1} };
	memcpy(g_tf.quad, q, sizeof q);
	g_tf.pivot[0] = (fb.x0 + fb.x1) * 0.5;
	g_tf.pivot[1] = (fb.y0 + fb.y1) * 0.5;
	g_tf.layer_alpha = l->visible ? l->opacity * l->fill_opacity : 0.0f;

	g_tf.pd_under = doc_clone(d);
	Layer *ul = &g_tf.pd_under->layers[g_tf.layer_idx];
	int lox = l->ox, loy = l->oy;
	engine_bake_offset(ul);
	if (l->kind == LAYER_RASTER && d->has_selection) {
		Surface lifted, rest;
		if (ul->is_background && !ul->pixels.fmt.alpha) {
			Surface conv;
			surface_convert_format(&conv, &ul->pixels, pf_make(d->mode, d->depth, true));
			surface_free(&ul->pixels);
			ul->pixels = conv;
		}
		ul->is_background = false;
		engine_transform_split_selected(&ul->pixels, &d->selection, &lifted, &rest);
		surface_free(&ul->pixels); ul->pixels = rest;
		build_preview_texture(&lifted, ul, 0, 0, fb);
		surface_free(&lifted);
	} else {
		build_preview_texture(&ul->pixels, l, lox, loy, fb);
		ul->visible = false;
	}
	for (int i = g_tf.layer_idx + 1; i < g_tf.pd_under->nlayers; i++) {
		if (g_tf.pd_under->layers[i].visible) g_tf.has_above = true;
		g_tf.pd_under->layers[i].visible = false;
	}
	cache_init(&g_tf.under_cache, d->w, d->h);
	g_tf.under_inited = true;
	if (g_tf.has_above) {
		g_tf.pd_above = doc_clone(d);
		for (int i = 0; i <= g_tf.layer_idx; i++) {
			g_tf.pd_above->layers[i].visible = false;
			g_tf.pd_above->layers[i].is_background = false;
		}
		cache_init(&g_tf.above_cache, d->w, d->h);
		g_tf.above_inited = true;
	}
	return true;
}

void app_transform_cancel(App *a) {
	(void)a;
	g_tf.active = false;
	g_tf.dragging = false;
	free_preview_data();
}

void app_transform_commit(App *a) {
	if (!app_transform_active(a)) { app_transform_cancel(a); return; }
	double sr[4], q[4][2];
	memcpy(sr, g_tf.rect, sizeof sr);
	memcpy(q, g_tf.quad, sizeof q);
	InterpMode interp = g_tf.interp;
	const char *lbl = g_tf.mode == TF_SCALE ? "Scale" : g_tf.mode == TF_ROTATE ? "Rotate"
		: g_tf.mode == TF_SKEW ? "Skew" : g_tf.mode == TF_DISTORT ? "Distort"
		: g_tf.mode == TF_PERSPECTIVE ? "Perspective" : "Free Transform";
	app_transform_cancel(a);
	engine_transform_apply_quad(&a->s, sr, q, interp, lbl);
}

void app_transform_sync(App *a) {
	if (!g_tf.active) return;
	if (!a || !a->s.doc || g_tf.doc_id != a->s.doc->id || a->s.doc->active != g_tf.layer_idx) {
		app_transform_cancel(a);
		return;
	}
	if (a->s.tool != g_tf.tool_at_open) app_transform_commit(a);
}

bool app_transform_options_bar(App *a, Rect bar, int x) {
	if (!app_transform_active(a)) return false;
	Ui *u = &a->ui;
	int bh = S(u, 26), cy = (bar.y0 + bar.y1 - bh) / 2;
	double wp, hp, ang, sh;
	tf_parts_readout(&wp, &hp, &ang, &sh);
	float px = (float)g_tf.pivot[0], py = (float)g_tf.pivot[1];
	float fw = (float)wp, fh = (float)hp, fa = (float)ang;
	draw_text(&u->fb, rect_make(x, bar.y0, x + S(u, 18), bar.y1), "X:", FONT_BODY, u->t.text_dim, ALIGN_LEFT); x += S(u, 20);
	if (ui_number(u, uid("tf.x", 0), rect_xywh(x, cy, S(u, 54), bh), &px, -300000, 300000, 1, "px", 0)) {
		double dx = px - g_tf.pivot[0];
		for (int i = 0; i < 4; i++) g_tf.quad[i][0] += dx;
		g_tf.pivot[0] = px;
	}
	x += S(u, 58);
	draw_text(&u->fb, rect_make(x, bar.y0, x + S(u, 18), bar.y1), "Y:", FONT_BODY, u->t.text_dim, ALIGN_LEFT); x += S(u, 20);
	if (ui_number(u, uid("tf.y", 0), rect_xywh(x, cy, S(u, 54), bh), &py, -300000, 300000, 1, "px", 0)) {
		double dy = py - g_tf.pivot[1];
		for (int i = 0; i < 4; i++) g_tf.quad[i][1] += dy;
		g_tf.pivot[1] = py;
	}
	x += S(u, 60);
	draw_text(&u->fb, rect_make(x, bar.y0, x + S(u, 22), bar.y1), "W:", FONT_BODY, u->t.text_dim, ALIGN_LEFT); x += S(u, 22);
	if (ui_number(u, uid("tf.w", 0), rect_xywh(x, cy, S(u, 56), bh), &fw, -10000, 10000, 0.5f, "%", 1)) tf_scale_about_pivot(fw, hp);
	x += S(u, 60);
	draw_text(&u->fb, rect_make(x, bar.y0, x + S(u, 22), bar.y1), "H:", FONT_BODY, u->t.text_dim, ALIGN_LEFT); x += S(u, 22);
	if (ui_number(u, uid("tf.h", 0), rect_xywh(x, cy, S(u, 56), bh), &fh, -10000, 10000, 0.5f, "%", 1)) tf_scale_about_pivot(wp, fh);
	x += S(u, 60);
	draw_text(&u->fb, rect_make(x, bar.y0, x + S(u, 42), bar.y1), "Angle:", FONT_BODY, u->t.text_dim, ALIGN_LEFT); x += S(u, 44);
	if (ui_number(u, uid("tf.ang", 0), rect_xywh(x, cy, S(u, 56), bh), &fa, -180, 180, 0.5f, "\xC2\xB0", 1)) tf_rotate_about_pivot(fa);
	x += S(u, 62);
	static const char *interps[] = { "Nearest", "Bilinear", "Bicubic" };
	int ii = (int)g_tf.interp;
	if (ui_dropdown(u, uid("tf.int", 0), rect_xywh(x, cy, S(u, 88), bh), interps, 3, &ii, NULL)) g_tf.interp = (InterpMode)ii;
	int rx = bar.x1 - S(u, 10) - bh;
	if (ui_icon_button(u, uid("tf.ok", 0), rect_xywh(rx, cy, bh, bh), "check", true, true)) app_transform_commit(a);
	rx -= bh + S(u, 4);
	if (ui_icon_button(u, uid("tf.no", 0), rect_xywh(rx, cy, bh, bh), "x", false, true)) app_transform_cancel(a);
	return true;
}

static void apply_tf_scale_edge_corner(TfHit h, double p[2], int mods) {
	static const double unit[4] = { 0.0, 0.0, 1.0, 1.0 };
	Homography hu, inv;
	if (!homography_rect_to_quad(unit, g_tf.quad0, &hu) || !homography_inverse(&hu, &inv)) return;
	double u, v, pu, pv;
	homography_apply(&inv, p[0], p[1], &u, &v);
	homography_apply(&inv, g_tf.pivot0[0], g_tf.pivot0[1], &pu, &pv);
	bool ml = (h.kind == TF_HIT_CORNER && (h.idx == 0 || h.idx == 3)) || (h.kind == TF_HIT_EDGE && h.idx == 3);
	bool mr = (h.kind == TF_HIT_CORNER && (h.idx == 1 || h.idx == 2)) || (h.kind == TF_HIT_EDGE && h.idx == 1);
	bool mt = (h.kind == TF_HIT_CORNER && (h.idx == 0 || h.idx == 1)) || (h.kind == TF_HIT_EDGE && h.idx == 0);
	bool mb = (h.kind == TF_HIT_CORNER && (h.idx == 2 || h.idx == 3)) || (h.kind == TF_HIT_EDGE && h.idx == 2);
	bool alt = (mods & KMOD_ALT) != 0, shift = (mods & KMOD_SHIFT) != 0;
	double hu_s = ml ? 0.0 : 1.0, hv_s = mt ? 0.0 : 1.0;
	double au = (ml || mr) ? (alt ? pu : 1.0 - hu_s) : 0.5, ku = (ml || mr) && fabs(hu_s - au) > 1e-9 ? (u - au) / (hu_s - au) : 1.0;
	double av = (mt || mb) ? (alt ? pv : 1.0 - hv_s) : 0.5, kv = (mt || mb) && fabs(hv_s - av) > 1e-9 ? (v - av) / (hv_s - av) : 1.0;
	if (!shift && h.kind == TF_HIT_EDGE) {
		if (ml || mr) { av = alt ? pv : 0.5; kv = fabs(ku); }
		else { au = alt ? pu : 0.5; ku = fabs(kv); }
	} else if (!shift && h.kind == TF_HIT_CORNER) {
		double ax, ay, cx, cy;
		homography_apply(&hu, au, av, &ax, &ay); homography_apply(&hu, hu_s, hv_s, &cx, &cy);
		double dx = cx - ax, dy = cy - ay, l2 = dx * dx + dy * dy;
		double k = 1.0;
		if (l2 > 1e-12) {
			double t = ((p[0] - ax) * dx + (p[1] - ay) * dy) / l2, du, dv;
			homography_apply(&inv, ax + t * dx, ay + t * dy, &du, &dv);
			k = fabs(hu_s - au) >= fabs(hv_s - av) ? (du - au) / (hu_s - au) : (dv - av) / (hv_s - av);
		}
		ku = kv = isfinite(k) ? k : 1.0;
	}
	double r[4] = { au - au * ku, av - av * kv, au + (1.0 - au) * ku, av + (1.0 - av) * kv };
	double us[4][2] = { {r[0], r[1]}, {r[2], r[1]}, {r[2], r[3]}, {r[0], r[3]} };
	for (int i = 0; i < 4; i++) homography_apply(&hu, us[i][0], us[i][1], &g_tf.quad[i][0], &g_tf.quad[i][1]);
	if (alt) memcpy(g_tf.pivot, g_tf.pivot0, sizeof g_tf.pivot);
	else carry_pivot(g_tf.quad0, g_tf.quad, g_tf.pivot0, g_tf.pivot);
}

static void apply_tf_drag(double p[2], int mods) {
	TfHit h = g_tf.drag_hit;
	double dx = p[0] - g_tf.drag_start[0], dy = p[1] - g_tf.drag_start[1];
	bool ctrl = (mods & KMOD_CTRL) != 0, alt = (mods & KMOD_ALT) != 0, shift = (mods & KMOD_SHIFT) != 0;
	if (g_tf.mode == TF_ROTATE && (h.kind == TF_HIT_CORNER || h.kind == TF_HIT_EDGE)) h.kind = TF_HIT_OUTSIDE;
	if (g_tf.mode == TF_DISTORT && h.kind == TF_HIT_CORNER) ctrl = true;
	if (g_tf.mode == TF_PERSPECTIVE && h.kind == TF_HIT_CORNER) { ctrl = true; alt = true; shift = true; }
	if (g_tf.mode == TF_SKEW && h.kind == TF_HIT_EDGE) { ctrl = true; shift = true; }

	if (h.kind == TF_HIT_PIVOT) { g_tf.pivot[0] = p[0]; g_tf.pivot[1] = p[1]; return; }
	if (h.kind == TF_HIT_INSIDE) {
		if (shift) {
			if (fabs(dx) >= fabs(dy) * 2.0) dy = 0.0;
			else if (fabs(dy) >= fabs(dx) * 2.0) dx = 0.0;
			else { double m = fmax(fabs(dx), fabs(dy)); dx = copysign(m, dx); dy = copysign(m, dy); }
		}
		for (int i = 0; i < 4; i++) { g_tf.quad[i][0] = g_tf.quad0[i][0] + dx; g_tf.quad[i][1] = g_tf.quad0[i][1] + dy; }
		g_tf.pivot[0] = g_tf.pivot0[0] + dx; g_tf.pivot[1] = g_tf.pivot0[1] + dy;
	} else if (h.kind == TF_HIT_OUTSIDE) {
		double a0 = atan2(g_tf.drag_start[1] - g_tf.pivot0[1], g_tf.drag_start[0] - g_tf.pivot0[0]);
		double a1 = atan2(p[1] - g_tf.pivot0[1], p[0] - g_tf.pivot0[0]), da = a1 - a0;
		if (shift) { double st = 15.0 * (M_PI / 180.0); da = round(da / st) * st; }
		double sn = sin(da), cs = cos(da);
		for (int i = 0; i < 4; i++) {
			double rx = g_tf.quad0[i][0] - g_tf.pivot0[0], ry = g_tf.quad0[i][1] - g_tf.pivot0[1];
			g_tf.quad[i][0] = g_tf.pivot0[0] + rx * cs - ry * sn;
			g_tf.quad[i][1] = g_tf.pivot0[1] + rx * sn + ry * cs;
		}
	} else if (h.kind == TF_HIT_CORNER && ctrl && alt && shift) {
		double q[4][2]; memcpy(q, g_tf.quad0, sizeof q);
		int horiz = fabs(dx) >= fabs(dy);
		static const int ph[4] = { 1, 0, 3, 2 }, pv[4] = { 3, 2, 1, 0 };
		int j = horiz ? ph[h.idx] : pv[h.idx];
		double mx = horiz ? dx : 0.0, my = horiz ? 0.0 : dy;
		q[h.idx][0] += mx; q[h.idx][1] += my;
		q[j][0] -= mx; q[j][1] -= my;
		keep_convex_quad(g_tf.quad0, q);
		memcpy(g_tf.quad, q, sizeof q);
		carry_pivot(g_tf.quad0, g_tf.quad, g_tf.pivot0, g_tf.pivot);
	} else if (h.kind == TF_HIT_CORNER && ctrl) {
		double q[4][2]; memcpy(q, g_tf.quad0, sizeof q);
		q[h.idx][0] += dx; q[h.idx][1] += dy;
		keep_convex_quad(g_tf.quad0, q);
		memcpy(g_tf.quad, q, sizeof q);
		carry_pivot(g_tf.quad0, g_tf.quad, g_tf.pivot0, g_tf.pivot);
	} else if (h.kind == TF_HIT_EDGE && ctrl) {
		int a = h.idx, b = (h.idx + 1) & 3;
		double mx = dx, my = dy;
		if (shift) {
			double ex = g_tf.quad0[b][0] - g_tf.quad0[a][0], ey = g_tf.quad0[b][1] - g_tf.quad0[a][1];
			double l2 = ex * ex + ey * ey, t = l2 > 0.0 ? (dx * ex + dy * ey) / l2 : 0.0;
			mx = t * ex; my = t * ey;
		}
		memcpy(g_tf.quad, g_tf.quad0, sizeof g_tf.quad);
		g_tf.quad[a][0] += mx; g_tf.quad[a][1] += my;
		g_tf.quad[b][0] += mx; g_tf.quad[b][1] += my;
		if (alt) {
			int c = (h.idx + 2) & 3, d = (h.idx + 3) & 3;
			g_tf.quad[c][0] -= mx; g_tf.quad[c][1] -= my;
			g_tf.quad[d][0] -= mx; g_tf.quad[d][1] -= my;
		}
		carry_pivot(g_tf.quad0, g_tf.quad, g_tf.pivot0, g_tf.pivot);
	} else if (h.kind == TF_HIT_CORNER || h.kind == TF_HIT_EDGE) {
		apply_tf_scale_edge_corner(h, p, (mods & ~KMOD_CTRL));
	}
}

bool app_transform_press(App *a, int sx, int sy, int button, int mods) {
	if (!app_transform_active(a) || button != 0) return false;
	(void)mods;
	double dx, dy;
	app_scr_to_doc(a, sx + 0.5, sy + 0.5, &dx, &dy);
	double tol = 12.0 / fmax(a->zoom, 0.05);
	double p[2] = { dx, dy };
	g_tf.drag_hit = tf_hit_test(g_tf.quad, g_tf.pivot, p, tol);
	g_tf.dragging = true;
	g_tf.drag_moved = false;
	g_tf.drag_start[0] = dx; g_tf.drag_start[1] = dy;
	memcpy(g_tf.quad0, g_tf.quad, sizeof g_tf.quad0);
	memcpy(g_tf.pivot0, g_tf.pivot, sizeof g_tf.pivot0);
	a->canvas_drag = true;
	return true;
}

bool app_transform_motion(App *a, double sx, double sy, int mods) {
	if (!app_transform_active(a) || !g_tf.dragging) return false;
	double p[2];
	app_scr_to_doc(a, sx + 0.5, sy + 0.5, &p[0], &p[1]);
	g_tf.drag_moved |= pt_dist(p, g_tf.drag_start) * a->zoom > 2.5;
	apply_tf_drag(p, mods);
	return true;
}

bool app_transform_release(App *a, int sx, int sy, int mods) {
	if (!app_transform_active(a) || !g_tf.dragging) return false;
	app_transform_motion(a, sx + 0.5, sy + 0.5, mods);
	TfHitKind hk = g_tf.drag_hit.kind;
	bool moved = g_tf.drag_moved;
	g_tf.dragging = false;
	a->canvas_drag = false;
	if (hk == TF_HIT_OUTSIDE && !moved) app_transform_commit(a);
	return true;
}

static void sample_tex_bilerp(double fx, double fy, float alpha_mul, int out[4]) {
	int x0 = (int)floor(fx), y0 = (int)floor(fy);
	double tx = fx - x0, ty = fy - y0;
	double w00 = (1.0 - tx) * (1.0 - ty), w10 = tx * (1.0 - ty), w01 = (1.0 - tx) * ty, w11 = tx * ty;
	double sr = 0, sg = 0, sb = 0, sa = 0;
	int xs[4] = { x0, x0 + 1, x0, x0 + 1 }, ys[4] = { y0, y0, y0 + 1, y0 + 1 };
	double ws[4] = { w00, w10, w01, w11 };
	for (int i = 0; i < 4; i++) {
		if (xs[i] < 0 || ys[i] < 0 || xs[i] >= g_tf.tw || ys[i] >= g_tf.th) continue;
		const uint8_t *p = g_tf.tex + ((size_t)ys[i] * g_tf.tw + xs[i]) * 4;
		double a = p[3] * ws[i];
		sr += p[0] * a; sg += p[1] * a; sb += p[2] * a; sa += a;
	}
	if (sa <= 1e-6) { out[0] = out[1] = out[2] = out[3] = 0; return; }
	double s = (1.0 / 255.0) * alpha_mul;
	out[0] = (int)(sr * s + 0.5); out[1] = (int)(sg * s + 0.5);
	out[2] = (int)(sb * s + 0.5); out[3] = (int)(sa * alpha_mul + 0.5);
}

static void sample_cache_bgra(const CompCache *c, const Document *d, int level, double dx, double dy, uint8_t out[4]) {
	int lw = c->lw[level], lh = c->lh[level];
	int ix = iclamp((int)floor(dx * ((double)lw / d->w)), 0, lw - 1);
	int iy = iclamp((int)floor(dy * ((double)lh / d->h)), 0, lh - 1);
	const uint8_t *p = c->lvl[level] + ((size_t)iy * lw + ix) * 4;
	out[0] = p[0]; out[1] = p[1]; out[2] = p[2]; out[3] = p[3];
}

static void draw_preview_pixels(App *a) {
	Document *d = a->s.doc;
	Fb *fb = &a->ui.fb;
	Rect cr = rect_isect(a->canvas_r, rect_make(0, 0, fb->w, fb->h));
	if (rect_is_empty(cr) || !g_tf.under_inited) return;
	double vis_xs[2] = { (double)cr.x0, (double)cr.x1 }, vis_ys[2] = { (double)cr.y0, (double)cr.y1 };
	double vminx = 1e18, vminy = 1e18, vmaxx = -1e18, vmaxy = -1e18;
	for (int iy = 0; iy < 2; iy++) for (int ix = 0; ix < 2; ix++) {
		double vx, vy;
		app_scr_to_doc(a, vis_xs[ix], vis_ys[iy], &vx, &vy);
		if (vx < vminx) vminx = vx;
		if (vx > vmaxx) vmaxx = vx;
		if (vy < vminy) vminy = vy;
		if (vy > vmaxy) vmaxy = vy;
	}
	Rect vis = rect_make((int)floor(vminx), (int)floor(vminy), (int)ceil(vmaxx) + 1, (int)ceil(vmaxy) + 1);
	cache_count_visible(&g_tf.under_cache, vis);
	cache_update(&g_tf.under_cache, g_tf.pd_under);
	if (g_tf.has_above) { cache_count_visible(&g_tf.above_cache, vis); cache_update(&g_tf.above_cache, g_tf.pd_above); }
	int level = a->zoom < 1.0 ? iclamp((int)floor(log2(1.0 / a->zoom)), 0, g_tf.under_cache.levels - 1) : 0;
	Homography h, inv;
	bool has_h = g_tf.tex && homography_rect_to_quad(g_tf.rect, g_tf.quad, &h) && homography_inverse(&h, &inv);
	double front = 1.0;
	if (has_h) {
		double cx = (g_tf.quad[0][0] + g_tf.quad[2][0]) * 0.5, cy = (g_tf.quad[0][1] + g_tf.quad[2][1]) * 0.5;
		front = (inv.m[6] * cx + inv.m[7] * cy + inv.m[8]) >= 0.0 ? 1.0 : -1.0;
	}
	int chk = imax(4, S(&a->ui, 8));
	double rw = fmax(g_tf.rect[2] - g_tf.rect[0], 1e-6), rh = fmax(g_tf.rect[3] - g_tf.rect[1], 1e-6);
	double rot = cphoto_env_on("CPHOTO_VIEW_NAV") ? a->view_angle : 0.0;
	double step_x = cos(rot) / a->zoom, step_y = -sin(rot) / a->zoom;
	for (int sy = cr.y0; sy < cr.y1; sy++) {
		double dx, dy;
		app_scr_to_doc(a, cr.x0 + 0.5, sy + 0.5, &dx, &dy);
		int cy_p = ((sy - cr.y0) / chk) & 1;
		uint32_t *row = fb->px + (size_t)sy * fb->w;
		for (int sx = cr.x0; sx < cr.x1; sx++, dx += step_x, dy += step_y) {
			int r = 0, g = 0, b = 0, al = 0;
			bool inside_doc = (dx >= 0.0 && dx < d->w && dy >= 0.0 && dy < d->h);
			if (inside_doc) {
				uint8_t u[4]; sample_cache_bgra(&g_tf.under_cache, d, level, dx, dy, u);
				r = u[0]; g = u[1]; b = u[2]; al = u[3];
			}
			if (has_h && front * (inv.m[6] * dx + inv.m[7] * dy + inv.m[8]) > 1e-6) {
				double u, v;
				homography_apply(&inv, dx, dy, &u, &v);
				double fx = (u - g_tf.rect[0]) / rw * g_tf.tw - 0.5, fy = (v - g_tf.rect[1]) / rh * g_tf.th - 0.5;
				if (fx >= -1.0 && fy >= -1.0 && fx <= g_tf.tw && fy <= g_tf.th) {
					int sp[4];
					sample_tex_bilerp(fx, fy, g_tf.layer_alpha, sp);
					if (sp[3] > 0) {
						int ita = 255 - sp[3];
						r = sp[0] + (r * ita + 127) / 255;
						g = sp[1] + (g * ita + 127) / 255;
						b = sp[2] + (b * ita + 127) / 255;
						al = sp[3] + (al * ita + 127) / 255;
					}
				}
			}
			if (inside_doc && g_tf.has_above) {
				uint8_t ov[4]; sample_cache_bgra(&g_tf.above_cache, d, level, dx, dy, ov);
				if (ov[3] > 0) {
					int ia = 255 - ov[3];
					r = ov[0] + (r * ia + 127) / 255; g = ov[1] + (g * ia + 127) / 255;
					b = ov[2] + (b * ia + 127) / 255; al = ov[3] + (al * ia + 127) / 255;
				}
			}
			if (!inside_doc && al == 0) continue;
			uint32_t k = ((((sx - cr.x0) / chk) ^ cy_p) & 1) ? 204u : 255u;
			int ia = 255 - al, kb = (int)(k * ia + 127) / 255;
			r += kb; g += kb; b += kb;
			row[sx] = 0xFF000000u | ((uint32_t)(r > 255 ? 255 : r) << 16) | ((uint32_t)(g > 255 ? 255 : g) << 8) | (uint32_t)(b > 255 ? 255 : b);
		}
	}
}

void app_transform_draw(App *a) {
	if (!app_transform_active(a)) return;
	draw_preview_pixels(a);
	Fb *fb = &a->ui.fb;
	float sc = a->ui.sc;
	double sq[4][2];
	for (int i = 0; i < 4; i++) app_doc_to_scr(a, g_tf.quad[i][0], g_tf.quad[i][1], &sq[i][0], &sq[i][1]);
	for (int i = 0; i < 4; i++) {
		int j = (i + 1) & 3;
		draw_line(fb, (float)sq[i][0], (float)sq[i][1], (float)sq[j][0], (float)sq[j][1], 1.5f * sc, a->ui.t.accent);
	}
	int hs = S(&a->ui, 8), eh = S(&a->ui, 6);
	for (int i = 0; i < 4; i++) {
		int j = (i + 1) & 3;
		Rect cr = rect_xywh((int)lround(sq[i][0]) - hs / 2, (int)lround(sq[i][1]) - hs / 2, hs, hs);
		fill_rect(fb, cr, rgb(255, 255, 255)); stroke_rrect(fb, cr, 0, sc, a->ui.t.accent);
		double mx = (sq[i][0] + sq[j][0]) * 0.5, my = (sq[i][1] + sq[j][1]) * 0.5;
		Rect er = rect_xywh((int)lround(mx) - eh / 2, (int)lround(my) - eh / 2, eh, eh);
		fill_rect(fb, er, rgb(255, 255, 255)); stroke_rrect(fb, er, 0, sc, a->ui.t.accent);
	}
	double pxd, pyd;
	app_doc_to_scr(a, g_tf.pivot[0], g_tf.pivot[1], &pxd, &pyd);
	float px = (float)pxd, py = (float)pyd;
	stroke_circle(fb, px, py, 5.0f * sc, 1.5f * sc, a->ui.t.accent);
	draw_line(fb, px - 8.0f * sc, py, px + 8.0f * sc, py, sc, a->ui.t.accent);
	draw_line(fb, px, py - 8.0f * sc, px, py + 8.0f * sc, sc, a->ui.t.accent);
}

bool app_transform_key(App *a, int vk, int mods) {
	if (!app_transform_active(a)) return false;
	if (vk == VK_RETURN) { app_transform_commit(a); return true; }
	if (vk == VK_ESCAPE) { app_transform_cancel(a); return true; }
	if (mods & (KMOD_CTRL | KMOD_ALT)) return false;
	double step = (mods & KMOD_SHIFT) ? 10.0 : 1.0, dx = 0, dy = 0;
	if (vk == VK_LEFT) dx = -step; else if (vk == VK_RIGHT) dx = step;
	else if (vk == VK_UP) dy = -step; else if (vk == VK_DOWN) dy = step;
	else return false;
	for (int i = 0; i < 4; i++) { g_tf.quad[i][0] += dx; g_tf.quad[i][1] += dy; }
	g_tf.pivot[0] += dx; g_tf.pivot[1] += dy;
	return true;
}

LPCWSTR app_transform_cursor(App *a) {
	if (!app_transform_active(a)) return NULL;
	double p[2];
	app_scr_to_doc(a, a->ui.mx + 0.5, a->ui.my + 0.5, &p[0], &p[1]);
	TfHit h = tf_hit_test(g_tf.quad, g_tf.pivot, p, 12.0 / fmax(a->zoom, 0.05));
	if (h.kind == TF_HIT_INSIDE || h.kind == TF_HIT_PIVOT) return IDC_SIZEALL;
	if (h.kind == TF_HIT_CORNER || h.kind == TF_HIT_EDGE) return IDC_SIZENWSE;
	return IDC_ARROW;
}
