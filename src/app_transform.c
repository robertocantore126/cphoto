/* Interactive Free Transform UI & live projective preview (TO2, port of photocraft transform_tool/). */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include "app_drag_view.h"
#include "engine_fx_later.h"
#include "job.h"
#include <stdio.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

typedef enum { TF_HIT_NONE, TF_HIT_CORNER, TF_HIT_EDGE, TF_HIT_PIVOT, TF_HIT_INSIDE, TF_HIT_OUTSIDE } TfHitKind;
typedef struct { TfHitKind kind; int idx; } TfHit;

static struct {
	bool active, drag_moved, dragging;
	TransformMode mode;
	uint64_t doc_id;
	int layer_idx;
	Tool tool_at_open;
	InterpMode interp;

	double rect[4], quad[4][2], pivot[2], skew_v;
	TfHit drag_hit;
	double drag_start[2], quad0[4][2], pivot0[2];

	bool pictures, sel; /* shown by app_drag_view.c; the selected pixels only */
	int *idx, n;        /* the layers transformed (app_tf_preview.c shows them) */
	bool keep_ratio;    /* the link button: corners and sides keep proportions (Shift flips it) */
	uint32_t bar_active;
	double bar_quad0[4][2], bar_pivot0[2], bar_w0, bar_h0, bar_ang0, bar_x0, bar_y0;
} g_tf = { .interp = INTERP_BICUBIC };

static double pt_dist(const double a[2], const double b[2]) { return hypot(a[0] - b[0], a[1] - b[1]); }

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

static void tf_scale_about_pivot_from(const double q0[4][2], const double pv[2], double w0, double h0, double sx_pct, double sy_pct) {
	if (fabs(sx_pct) < 0.5) sx_pct = sx_pct < 0 ? -0.5 : 0.5;
	if (fabs(sy_pct) < 0.5) sy_pct = sy_pct < 0 ? -0.5 : 0.5;
	double ku = fabs(w0) > 1e-4 ? sx_pct / w0 : 1.0, kv = fabs(h0) > 1e-4 ? sy_pct / h0 : 1.0;
	static const double unit[4] = { 0.0, 0.0, 1.0, 1.0 };
	Homography h, inv;
	if (!homography_rect_to_quad(unit, q0, &h) || !homography_inverse(&h, &inv)) return;
	double pu, pv_u;
	homography_apply(&inv, pv[0], pv[1], &pu, &pv_u);
	double r[4] = { pu - pu * ku, pv_u - pv_u * kv, pu + (1.0 - pu) * ku, pv_u + (1.0 - pv_u) * kv };
	double us[4][2] = { {r[0], r[1]}, {r[2], r[1]}, {r[2], r[3]}, {r[0], r[3]} };
	for (int i = 0; i < 4; i++) homography_apply(&h, us[i][0], us[i][1], &g_tf.quad[i][0], &g_tf.quad[i][1]);
}

static void tf_rotate_about_pivot_from(const double q0[4][2], const double pv[2], double ang0, double deg) {
	double da = (deg - ang0) * (M_PI / 180.0), sn = sin(da), cs = cos(da);
	for (int i = 0; i < 4; i++) {
		double dx = q0[i][0] - pv[0], dy = q0[i][1] - pv[1];
		g_tf.quad[i][0] = pv[0] + dx * cs - dy * sn;
		g_tf.quad[i][1] = pv[1] + dx * sn + dy * cs;
	}
}

bool app_transform_active(const App *a) {
	return g_tf.active && a && a->s.doc && g_tf.doc_id == a->s.doc->id;
}

bool app_transform_dragging(const App *a) {
	return app_transform_active(a) && g_tf.dragging;
}

/* What the transform acts on: the active layer, or with several selected (or a group) every layer
 * holding pixels among them, framed together (PhotoCraft transform_controls_layers). */
typedef struct { const Document *d; Rect *cbs; } TfSetBoundsJob;
static void tf_set_bounds_worker(void *ctx, int k) {
	TfSetBoundsJob *j = (TfSetBoundsJob *)ctx;
	const Document *d = j->d;
	const Layer *m = d->layers[k];
	if (!layer_in_move_set(d, k) || (m->kind == LAYER_GROUP && !m->has_mask)) { j->cbs[k] = rect_make(0, 0, 0, 0); return; }
	Rect cb;
	if (m->kind == LAYER_FILL) cb = engine_fill_transform_bounds(d, m);
	else {
		cb = (m->kind == LAYER_ADJUSTMENT || m->kind == LAYER_GROUP)
		     ? (m->has_mask ? surface_content_bounds(&m->mask) : rect_make(0, 0, 0, 0))
		     : surface_content_bounds(&m->pixels);
		if (rect_is_empty(cb) && m->has_mask) cb = surface_content_bounds(&m->mask);
	}
	j->cbs[k] = cb;
}

static int transform_set(App *a, int *idx, Rect *frame, bool *use_sel) {
	Document *d = a->s.doc;
	const Layer *l = doc_active(d);
	*use_sel = false;
	if (layer_selected_count(d) <= 1 && l->kind != LAYER_GROUP) {
		idx[0] = d->active;
		*frame = engine_transform_bounds(d, l);
		if (d->has_selection && l->kind == LAYER_RASTER) { *frame = rect_isect(sel_bounds(d), doc_bounds(d)); *use_sel = true; }
		return 1;
	}
	int n = 0;
	*frame = rect_make(0, 0, 0, 0);
	Rect *cbs = xmalloc(sizeof(Rect) * (size_t)imax(1, d->nlayers));
	TfSetBoundsJob job = { d, cbs };
	par_for(d->nlayers, tf_set_bounds_worker, &job);
	for (int k = 0; k < d->nlayers; k++) {
		if (rect_is_empty(cbs[k])) continue;
		const Layer *m = d->layers[k];
		idx[n++] = k;
		*frame = rect_union(*frame, rect_make(cbs[k].x0 + m->ox, cbs[k].y0 + m->oy, cbs[k].x1 + m->ox, cbs[k].y1 + m->oy));
	}
	xfree(cbs);
	return n;
}

bool app_transform_start(App *a, TransformMode mode) {
	if (!a || !a->s.doc) return false;
	if (app_transform_busy(a)) app_transform_wait(a); /* the previous commit lands first */
	if (app_transform_active(a)) { g_tf.mode = mode; return true; }
	Document *d = a->s.doc;
	bool several = layer_selected_count(d) > 1 || doc_active(d)->kind == LAYER_GROUP;
	char err[128];
	if (!several && !engine_transform_can_start(&a->s, err, sizeof err)) {
		snprintf(a->s.status, sizeof a->s.status, "%s", err);
		return false;
	}
	xfree(g_tf.idx);
	g_tf.idx = xmalloc(sizeof(int) * (size_t)d->nlayers);
	Rect fb;
	bool use_sel;
	g_tf.n = transform_set(a, g_tf.idx, &fb, &use_sel);
	if (g_tf.n == 0 || rect_is_empty(fb)) {
		snprintf(a->s.status, sizeof a->s.status, "Could not transform: the layers are empty");
		return false;
	}
	for (int i = 0; i < g_tf.n; i++) {
		if (!doc_layer_can(d, g_tf.idx[i], LOCK_ACT_TRANSFORM, false)) {
			session_lock_warn(&a->s, "Could not transform because the layer is locked.");
			return false;
		}
	}
	/* auto-commit chain: reopen on the originals, framed where the last commit left them */
	double crect[4], cquad[4][2];
	bool resumed = engine_transform_chain_resume(&a->s, g_tf.idx, g_tf.n, crect, cquad);
	if (resumed) fb = rect_make((int)crect[0], (int)crect[1], (int)crect[2], (int)crect[3]);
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
	if (resumed) {
		memcpy(g_tf.rect, crect, sizeof crect);
		memcpy(g_tf.quad, cquad, sizeof cquad);
		g_tf.pivot[0] = (cquad[0][0] + cquad[1][0] + cquad[2][0] + cquad[3][0]) * 0.25;
		g_tf.pivot[1] = (cquad[0][1] + cquad[1][1] + cquad[2][1] + cquad[3][1]) * 0.25;
	}
	g_tf.pictures = !use_sel && app_drag_view_transform(a, g_tf.n, false);
	g_tf.sel = use_sel;
	if (!g_tf.pictures) tf_preview_begin(a, g_tf.idx, g_tf.n, use_sel, fb);
	return true;
}

static void tf_close(App *a) {
	g_tf.active = false;
	g_tf.dragging = false;
	app_drag_view_transform_end(a, false);
	tf_preview_end(a);
}

void app_transform_cancel(App *a) {
	tf_close(a);
	engine_transform_chain_abort(&a->s); /* a reopened chain puts the committed result back */
}

static TfBgWork *g_bg_tf;

static void tf_bg_job(void *ctx, int i) {
	(void)i;
	engine_transform_bg_run((TfBgWork *)ctx);
}

bool app_transform_busy(const App *a) {
	(void)a; /* a live-transform bake writes the layer's pixels: input, commands and a second Ctrl+T wait for it */
	return g_bg_tf != NULL || engine_xf_bake_running();
}

void app_transform_poll(App *a) {
	engine_xf_bake_poll(&a->s);
	if (session_fx_later_poll(&a->s)) app_drag_view_keep(a);
	if (!g_bg_tf) return;
	if (a->job_cancel_req) engine_transform_bg_cancel(g_bg_tf);
	if (!engine_transform_bg_done(g_bg_tf)) {
		app_job_update(a, engine_transform_bg_progress(g_bg_tf));
		return;
	}
	TfBgWork *w = g_bg_tf;
	g_bg_tf = NULL;
	cache_async_wait(&a->s.cache);
	tf_preview_end(a);
	if (!engine_transform_bg_finish(&a->s, w))
		engine_transform_chain_abort(&a->s);
	app_drag_view_transform_end(a, true);
	engine_transform_bg_free(w);
	app_job_end(a);
	if (app_later_any()) InvalidateRect(a->hwnd, NULL, FALSE);
}

void app_transform_wait(App *a) {
	engine_xf_bake_wait(&a->s);
	while (g_bg_tf) {
		app_transform_poll(a);
		if (g_bg_tf) Sleep(2);
	}
}

void app_transform_commit(App *a) {
	if (!app_transform_active(a)) { app_transform_cancel(a); return; }
	if (g_bg_tf) return;
	double sr[4], q[4][2];
	memcpy(sr, g_tf.rect, sizeof sr);
	memcpy(q, g_tf.quad, sizeof q);
	InterpMode interp = g_tf.interp;
	const char *lbl = g_tf.mode == TF_SCALE ? "Scale" : g_tf.mode == TF_ROTATE ? "Rotate"
		: g_tf.mode == TF_SKEW ? "Skew" : g_tf.mode == TF_DISTORT ? "Distort"
		: g_tf.mode == TF_PERSPECTIVE ? "Perspective" : "Free Transform";
	if (CPHOTO_SW(CPHOTO_LIVE_XF) && a->gpu_canvas_active && a->s.doc && !a->s.doc->has_selection) {
		int target_li = -1;
		if (g_tf.n == 1 && a->s.doc->layers[g_tf.idx[0]]->kind == LAYER_RASTER) target_li = g_tf.idx[0];
		else if (g_tf.n > 1) {
			int hi = -1;
			for (int k = 0; k < g_tf.n; k++) if (g_tf.idx[k] > hi) hi = g_tf.idx[k];
			if (hi >= 0 && a->s.doc->layers[hi]->kind == LAYER_GROUP && a->s.doc->layers[hi]->blend != BLEND_PASS_THROUGH) {
				bool all_in = true;
				for (int k = 0; k < g_tf.n && all_in; k++) {
					int ci = g_tf.idx[k];
					if (ci != hi && (!doc_is_descendant(a->s.doc, ci, a->s.doc->layers[hi]->id) ||
					    (a->s.doc->layers[ci]->kind != LAYER_RASTER && a->s.doc->layers[ci]->kind != LAYER_GROUP))) all_in = false;
				}
				if (all_in) target_li = hi;
			}
		}
		Homography h, inv;
		/* what the background bake does not do: make a Background layer transparent, warp a group's own mask */
		if (target_li >= 0 && (a->s.doc->layers[target_li]->is_background || (a->s.doc->layers[target_li]->kind == LAYER_GROUP && a->s.doc->layers[target_li]->has_mask))) target_li = -1;
		if (target_li >= 0 && homography_rect_to_quad(sr, q, &h) && homography_inverse(&h, &inv)) {
			g_tf.active = false; g_tf.dragging = false;
			tf_preview_end(a);
			engine_xf_bake_wait(&a->s); /* R2.4: keep at most one live transform */
			engine_transform_chain_settle(&a->s);
			Layer *l = doc_layer_mut(a->s.doc, target_li);
			/* xf and its bake work in document coordinates: a kept Move offset goes into the pixels first
			 * (else the GPU preview and the bake land off by that offset) */
			if (l->kind == LAYER_RASTER) engine_bake_offset(a->s.doc, l);
			Rect sbb = l->kind == LAYER_GROUP ? rect_make((int)floor(sr[0]), (int)floor(sr[1]), (int)ceil(sr[2]), (int)ceil(sr[3])) : surface_content_bounds(&l->pixels);
			double minx = 1e18, miny = 1e18, maxx = -1e18, maxy = -1e18;
			for (int k = 0; k < 4; k++) { minx = fmin(minx, q[k][0]); maxx = fmax(maxx, q[k][0]); miny = fmin(miny, q[k][1]); maxy = fmax(maxy, q[k][1]); }
			double cx = (q[0][0] + q[2][0]) * 0.5, cy = (q[0][1] + q[2][1]) * 0.5;
			l->xf.active = true;
			memcpy(l->xf.m, h.m, sizeof h.m); memcpy(l->xf.inv, inv.m, sizeof inv.m);
			l->xf.front = (inv.m[6] * cx + inv.m[7] * cy + inv.m[8]) >= 0.0 ? 1.0f : -1.0f;
			l->xf.interp = (int)interp; l->xf.src_bb = sbb;
			l->xf.dst_bb = rect_isect(rect_make((int)floor(minx) - 2, (int)floor(miny) - 2, (int)ceil(maxx) + 2, (int)ceil(maxy) + 2), doc_bounds(a->s.doc));
			l->xf.rev = next_id();
			session_invalidate(&a->s, rect_isect(rect_union(sbb, l->xf.dst_bb), doc_bounds(a->s.doc)));
			history_push(&a->s, lbl);
			engine_xf_bake_start(&a->s, target_li);
			return;
		}
	}
	tf_preview_swap_saved(a, true);
	TfBgWork *w = engine_transform_bg_prepare(&a->s, g_tf.idx, g_tf.n, sr, q, interp, lbl);
	tf_preview_swap_saved(a, false);
	if (w) {
		g_tf.active = false;
		g_tf.dragging = false;
		g_bg_tf = w;
		app_job_begin(a, lbl);
		JobDesc desc = { JOB_PRIO_COMMIT, 1, tf_bg_job, NULL, w, 0, NULL };
		JobHandle h = job_submit(&desc);
		if (h.seq == 0 && !engine_transform_bg_done(w)) {
			engine_transform_bg_run(w);
			app_transform_poll(a);
		}
		return;
	}
	tf_close(a); /* puts the layers back; the real transform follows */
	if (!engine_transform_apply_quad_layers(&a->s, g_tf.idx, g_tf.n, sr, q, interp, lbl))
		engine_transform_chain_abort(&a->s); /* refused: a reopened chain must not keep the originals */
}

/* ui_free_transform (MCP): Ctrl+T, the box scaled and rotated about its centre and moved, Enter. */
bool app_transform_scripted(App *a, double scale, double angle_deg, double dx, double dy, bool commit, char *err, size_t err_cap) {
	if (!app_transform_active(a) && !app_transform_start(a, TF_FREE)) { snprintf(err, err_cap, "%s", a->s.status[0] ? a->s.status : "Free Transform did not start"); return false; }
	double cx = (g_tf.rect[0] + g_tf.rect[2]) * 0.5, cy = (g_tf.rect[1] + g_tf.rect[3]) * 0.5, r = angle_deg * 3.14159265358979323846 / 180.0;
	double c = cos(r) * scale, s = sin(r) * scale, rc[4][2] = { {g_tf.rect[0], g_tf.rect[1]}, {g_tf.rect[2], g_tf.rect[1]}, {g_tf.rect[2], g_tf.rect[3]}, {g_tf.rect[0], g_tf.rect[3]} };
	for (int i = 0; i < 4; i++) {
		double x = rc[i][0] - cx, y = rc[i][1] - cy;
		g_tf.quad[i][0] = cx + c * x - s * y + dx;
		g_tf.quad[i][1] = cy + s * x + c * y + dy;
	}
	tf_preview_update(a, g_tf.rect, g_tf.quad);
	if (commit) app_transform_commit(a);
	return true;
}

void app_transform_sync(App *a) {
	if (!g_tf.active) return;
	if (!a || !a->s.doc || g_tf.doc_id != a->s.doc->id || a->s.doc->active != g_tf.layer_idx) {
		app_transform_cancel(a);
		return;
	}
	if (a->s.tool != g_tf.tool_at_open) { app_transform_commit(a); return; }
	if (g_tf.pictures && !app_drag_view_pending()) { /* the canvas left the graphics card, or it refused */
		g_tf.pictures = false;
		tf_preview_begin(a, g_tf.idx, g_tf.n, false, rect_make((int)g_tf.rect[0], (int)g_tf.rect[1], (int)g_tf.rect[2], (int)g_tf.rect[3]));
	}
	if (!g_tf.pictures && app_drag_view_late() && !g_tf.sel && app_drag_view_transform(a, g_tf.n, true)) { tf_preview_end(a); g_tf.pictures = true; }
	app_drag_view_quad(g_tf.rect, g_tf.quad);
	tf_preview_update(a, g_tf.rect, g_tf.quad); /* before the canvas composes this frame */
}

bool app_transform_options_bar(App *a, Rect bar, int x) {
	if (!app_transform_active(a)) return false;
	Ui *u = &a->ui;
	int bh = S(u, 26), cy = (bar.y0 + bar.y1 - bh) / 2;
	double wp, hp, ang, sh;
	tf_parts_readout(&wp, &hp, &ang, &sh);
	if (u->active == 0) g_tf.bar_active = 0;
	uint32_t ids[5] = { uid("tf.x", 0), uid("tf.y", 0), uid("tf.w", 0), uid("tf.h", 0), uid("tf.ang", 0) };
	for (int k = 0; k < 5; k++) {
		if (u->active == ids[k] && g_tf.bar_active != ids[k]) {
			g_tf.bar_active = ids[k];
			memcpy(g_tf.bar_quad0, g_tf.quad, sizeof g_tf.bar_quad0);
			memcpy(g_tf.bar_pivot0, g_tf.pivot, sizeof g_tf.bar_pivot0);
			g_tf.bar_w0 = wp; g_tf.bar_h0 = hp; g_tf.bar_ang0 = ang;
			g_tf.bar_x0 = g_tf.pivot[0]; g_tf.bar_y0 = g_tf.pivot[1];
		}
	}
	bool ch = false;
	float px = (float)g_tf.pivot[0], py = (float)g_tf.pivot[1];
	float fw = (float)wp, fh = (float)hp, fa = (float)ang;
	draw_text(&u->fb, rect_make(x, bar.y0, x + S(u, 18), bar.y1), "X:", FONT_BODY, u->t.text_dim, ALIGN_LEFT); x += S(u, 20);
	if (ui_number(u, ids[0], rect_xywh(x, cy, S(u, 54), bh), &px, -300000, 300000, 1, "px", 0)) {
		const double (*q0)[2] = g_tf.bar_active == ids[0] ? g_tf.bar_quad0 : g_tf.quad;
		double x0 = g_tf.bar_active == ids[0] ? g_tf.bar_x0 : g_tf.pivot[0];
		double dx = px - x0;
		for (int i = 0; i < 4; i++) g_tf.quad[i][0] = q0[i][0] + dx;
		g_tf.pivot[0] = px; ch = true;
	}
	x += S(u, 58);
	draw_text(&u->fb, rect_make(x, bar.y0, x + S(u, 18), bar.y1), "Y:", FONT_BODY, u->t.text_dim, ALIGN_LEFT); x += S(u, 20);
	if (ui_number(u, ids[1], rect_xywh(x, cy, S(u, 54), bh), &py, -300000, 300000, 1, "px", 0)) {
		const double (*q0)[2] = g_tf.bar_active == ids[1] ? g_tf.bar_quad0 : g_tf.quad;
		double y0 = g_tf.bar_active == ids[1] ? g_tf.bar_y0 : g_tf.pivot[1];
		double dy = py - y0;
		for (int i = 0; i < 4; i++) g_tf.quad[i][1] = q0[i][1] + dy;
		g_tf.pivot[1] = py; ch = true;
	}
	x += S(u, 60);
	draw_text(&u->fb, rect_make(x, bar.y0, x + S(u, 22), bar.y1), "W:", FONT_BODY, u->t.text_dim, ALIGN_LEFT); x += S(u, 22);
	if (ui_number(u, ids[2], rect_xywh(x, cy, S(u, 56), bh), &fw, -10000, 10000, 0.5f, "%", 1)) {
		const double (*q0)[2] = g_tf.bar_active == ids[2] ? g_tf.bar_quad0 : g_tf.quad;
		const double *pv = g_tf.bar_active == ids[2] ? g_tf.bar_pivot0 : g_tf.pivot;
		double w0 = g_tf.bar_active == ids[2] ? g_tf.bar_w0 : wp;
		double h0 = g_tf.bar_active == ids[2] ? g_tf.bar_h0 : hp;
		tf_scale_about_pivot_from(q0, pv, w0, h0, fw, g_tf.keep_ratio && fabs(w0) > 1e-6 ? h0 * fw / w0 : h0);
		ch = true;
	}
	x += S(u, 60);
	draw_text(&u->fb, rect_make(x, bar.y0, x + S(u, 22), bar.y1), "H:", FONT_BODY, u->t.text_dim, ALIGN_LEFT); x += S(u, 22);
	if (ui_number(u, ids[3], rect_xywh(x, cy, S(u, 56), bh), &fh, -10000, 10000, 0.5f, "%", 1)) {
		const double (*q0)[2] = g_tf.bar_active == ids[3] ? g_tf.bar_quad0 : g_tf.quad;
		const double *pv = g_tf.bar_active == ids[3] ? g_tf.bar_pivot0 : g_tf.pivot;
		double w0 = g_tf.bar_active == ids[3] ? g_tf.bar_w0 : wp;
		double h0 = g_tf.bar_active == ids[3] ? g_tf.bar_h0 : hp;
		tf_scale_about_pivot_from(q0, pv, w0, h0, g_tf.keep_ratio && fabs(h0) > 1e-6 ? w0 * fh / h0 : w0, fh);
		ch = true;
	}
	x += S(u, 60);
	draw_text(&u->fb, rect_make(x, bar.y0, x + S(u, 42), bar.y1), "Angle:", FONT_BODY, u->t.text_dim, ALIGN_LEFT); x += S(u, 44);
	if (ui_number(u, ids[4], rect_xywh(x, cy, S(u, 56), bh), &fa, -180, 180, 0.5f, "\xC2\xB0", 1)) {
		const double (*q0)[2] = g_tf.bar_active == ids[4] ? g_tf.bar_quad0 : g_tf.quad;
		const double *pv = g_tf.bar_active == ids[4] ? g_tf.bar_pivot0 : g_tf.pivot;
		double a0 = g_tf.bar_active == ids[4] ? g_tf.bar_ang0 : ang;
		tf_rotate_about_pivot_from(q0, pv, a0, fa);
		ch = true;
	}
	if (ch && a->s.doc) {
		tf_preview_update(a, g_tf.rect, g_tf.quad);
		fb_set_clip(&u->fb, a->canvas_r);
		app_render_canvas(a);
		app_draw_overlays(a);
		fb_reset_clip(&u->fb);
	}
	x += S(u, 62);
	{ /* the W/H link: keep proportions (off: Rob's default) */
		Rect lr = rect_xywh(x, cy, bh, bh);
		if (ui_icon_button(u, uid("tf.link", 0), lr, "link", g_tf.keep_ratio, true)) g_tf.keep_ratio = !g_tf.keep_ratio;
		x += bh + S(u, 8);
	}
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
	/* Rob: corners and sides scale freely; the link button or Shift keeps the proportions. Below,
	 * shift == true means free (the code's old Photoshop CC sense: Shift unlocked them) */
	bool keep = g_tf.keep_ratio != ((mods & KMOD_SHIFT) != 0);
	bool alt = (mods & KMOD_ALT) != 0, shift = !keep;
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
		dx = round(dx); dy = round(dy); /* whole pixels: the commit is then an offset, not a resample */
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
	if ((moved && hk != TF_HIT_PIVOT) || (hk == TF_HIT_OUTSIDE && !moved))
		app_transform_commit(a);
	return true;
}

void app_transform_draw(App *a) {
	if (!app_transform_active(a)) return;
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

/* ---- Move tool > Show Transform Controls (photocraft canvas/transform_controls.rs) ----
 * With the Move tool the active layer is framed by the box Free Transform would open, with its
 * eight handles. A press on a handle, or in the band just outside the box (rotate), opens Free
 * Transform and goes on driving it; inside the box the press stays the Move tool's. Not on the
 * Background, nor during a drag or an open transform. The frame is cached per layer state. */

static struct { uint64_t doc_id, layer_id, owner; uint32_t serial; int ox, oy, nsel; bool sel; Rect b; } g_tc;

/* The box joins every selected layer (and a selected group's), as PhotoCraft's does. */
static bool controls_frame(App *a, Rect *out) {
	Session *s = &a->s;
	Document *d = s->doc;
	if (!d || s->tool != TOOL_MOVE || !a->move_show_transform || app_transform_active(a) || app_transform_busy(a) ||
		s->dragging || d->nlayers <= 0) return false;
	const Layer *l = doc_active(d);
	int nsel = layer_selected_count(d);
	if (!l || (nsel == 1 && (l->is_background || l->kind == LAYER_ADJUSTMENT))) return false;
	if (g_tc.doc_id != d->id || g_tc.layer_id != l->id || g_tc.serial != s->edit_serial || g_tc.nsel != nsel ||
		g_tc.owner != d->multi_owner || g_tc.ox != l->ox || g_tc.oy != l->oy || g_tc.sel != d->has_selection) {
		g_tc.doc_id = d->id; g_tc.layer_id = l->id; g_tc.serial = s->edit_serial; g_tc.nsel = nsel;
		g_tc.owner = d->multi_owner; g_tc.ox = l->ox; g_tc.oy = l->oy; g_tc.sel = d->has_selection;
		int *idx = xmalloc(sizeof(int) * (size_t)d->nlayers);
		bool use_sel;
		if (transform_set(a, idx, &g_tc.b, &use_sel) == 0) g_tc.b = rect_make(0, 0, 0, 0);
		xfree(idx);
	}
	if (rect_is_empty(g_tc.b)) return false;
	*out = g_tc.b;
	return true;
}

/* Corner, edge, or the rotation band (5 to 18 screen pixels outside); none inside or far away. */
static TfHit controls_hit(App *a, Rect b, int sx, int sy) {
	double q[4][2] = { {b.x0, b.y0}, {b.x1, b.y0}, {b.x1, b.y1}, {b.x0, b.y1} };
	double far_pivot[2] = { 1e18, 1e18 }, p[2];
	app_scr_to_doc(a, sx + 0.5, sy + 0.5, &p[0], &p[1]);
	double z = fmax(a->zoom, 0.05);
	TfHit h = tf_hit_test(q, far_pivot, p, 12.0 / z);
	if (h.kind == TF_HIT_OUTSIDE) {
		double close = 5.0 / z, band = 18.0 / z; /* not "near": windows.h defines it away */
		bool in_band = p[0] >= b.x0 - band && p[0] <= b.x1 + band && p[1] >= b.y0 - band && p[1] <= b.y1 + band;
		bool too_near = p[0] >= b.x0 - close && p[0] <= b.x1 + close && p[1] >= b.y0 - close && p[1] <= b.y1 + close;
		if (!in_band || too_near) h.kind = TF_HIT_NONE;
	}
	return h;
}

bool app_transform_controls_press(App *a, int sx, int sy, int button, int mods) {
	Rect b;
	if (button != 0 || !controls_frame(a, &b)) return false;
	TfHit h = controls_hit(a, b, sx, sy);
	if (h.kind != TF_HIT_CORNER && h.kind != TF_HIT_EDGE && h.kind != TF_HIT_OUTSIDE) return false;
	if (h.kind == TF_HIT_OUTSIDE && (mods & KMOD_ALT)) return false; /* Alt+drag selects layers, also from beside the box */
	if (!app_transform_start(a, TF_FREE)) return false; /* the reason is in the status bar */
	return app_transform_press(a, sx, sy, button, mods);
}

void app_transform_controls_draw(App *a) {
	Rect b;
	if (!controls_frame(a, &b)) return;
	Fb *fb = &a->ui.fb;
	float sc = a->ui.sc;
	double q[4][2] = { {b.x0, b.y0}, {b.x1, b.y0}, {b.x1, b.y1}, {b.x0, b.y1} }, sq[4][2];
	for (int i = 0; i < 4; i++) app_doc_to_scr(a, q[i][0], q[i][1], &sq[i][0], &sq[i][1]);
	int hs = S(&a->ui, 7);
	for (int i = 0; i < 4; i++) {
		int j = (i + 1) & 3;
		draw_line(fb, (float)sq[i][0], (float)sq[i][1], (float)sq[j][0], (float)sq[j][1], sc, a->ui.t.accent);
	}
	for (int i = 0; i < 4; i++) {
		int j = (i + 1) & 3;
		double pts[2][2] = { { sq[i][0], sq[i][1] }, { (sq[i][0] + sq[j][0]) * 0.5, (sq[i][1] + sq[j][1]) * 0.5 } };
		for (int k = 0; k < 2; k++) {
			Rect r = rect_xywh((int)lround(pts[k][0]) - hs / 2, (int)lround(pts[k][1]) - hs / 2, hs, hs);
			fill_rect(fb, r, rgb(255, 255, 255));
			stroke_rrect(fb, r, 0, sc, a->ui.t.accent);
		}
	}
}

LPCWSTR app_transform_controls_cursor(App *a) {
	Rect b;
	if (!controls_frame(a, &b)) return NULL;
	TfHit h = controls_hit(a, b, a->ui.mx, a->ui.my);
	if (h.kind == TF_HIT_CORNER) return (h.idx == 0 || h.idx == 2) ? IDC_SIZENWSE : IDC_SIZENESW;
	if (h.kind == TF_HIT_EDGE) return (h.idx == 0 || h.idx == 2) ? IDC_SIZENS : IDC_SIZEWE;
	if (h.kind == TF_HIT_OUTSIDE) return IDC_CROSS; /* rotate */
	return NULL;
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
