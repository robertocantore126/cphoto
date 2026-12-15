/* Curves' graph editor (port of crates/ui-egui/src/dialogs/adjust_editors/curves.rs): a square
 * graph with the quarter grid and the identity diagonal, the spline through the selected
 * channel's points and the points themselves. A click adds a point, a drag moves it, a drag off
 * the graph or Delete removes it; the Input and Output fields under the graph edit the selected
 * point in levels (0..255), as Photoshop's dialog does. No histogram behind the graph yet. */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include "job.h"
#include "trace/trace.h"
#include <stdio.h>

/* ---- graph geometry: input 0..1 left to right, output 0..1 bottom to top ---- */

static float curve_x_of(Rect g, int cx) { return fclamp((float)(cx - g.x0) / (float)imax(1, rect_w(g) - 1), 0, 1); }
static float curve_y_of(Rect g, int cy) { return 1.0f - fclamp((float)(cy - g.y0) / (float)imax(1, rect_h(g) - 1), 0, 1); }
static int curve_sx(Rect g, float x) { return g.x0 + (int)lroundf(fclamp(x, 0, 1) * (float)(rect_w(g) - 1)); }
static int curve_sy(Rect g, float y) { return g.y1 - 1 - (int)lroundf(fclamp(y, 0, 1) * (float)(rect_h(g) - 1)); }

/* A value kept inside lo..hi, the bounds swapped when two points crossed (their inputs can be
 * less than a level apart). */
static float between(float v, float lo, float hi) {
	if (lo > hi) { float t = lo; lo = hi; hi = t; }
	return fclamp(v, lo, hi);
}

static uint32_t g_hist[4][64];
static uint32_t g_hist_max[4];
static PlatRw g_hist_lock;
static uint64_t g_hist_doc_id, g_hist_gen;
static int g_hist_w, g_hist_h;
static volatile int64_t g_hist_req_seq;

typedef struct { uint8_t *rgba; int w, h; int64_t seq; } CurveHistJob;

static void curve_hist_worker(void *ctx, int i) {
	(void)i;
	CurveHistJob *j = (CurveHistJob *)ctx;
	if (plat_add64(&g_hist_req_seq, 0) != j->seq) return;
	uint32_t h_local[4][64] = { 0 }, h_max[4] = { 1, 1, 1, 1 };
	int sx = imax(1, j->w / 160), sy = imax(1, j->h / 160);
	for (int y = 0; y < j->h; y += sy) {
		const uint8_t *row = j->rgba + (size_t)y * (size_t)j->w * 4;
		for (int x = 0; x < j->w; x += sx) {
			const uint8_t *p = row + (size_t)x * 4;
			uint8_t al = p[3];
			if (al == 0) continue;
			int r = p[0], g = p[1], b = p[2];
			if (al < 255) { r = imin(255, (r * 255) / al); g = imin(255, (g * 255) / al); b = imin(255, (b * 255) / al); }
			int lum = (77 * r + 150 * g + 29 * b) >> 8;
			h_local[0][lum >> 2]++; h_local[1][r >> 2]++; h_local[2][g >> 2]++; h_local[3][b >> 2]++;
		}
	}
	for (int c = 0; c < 4; c++)
		for (int b = 0; b < 64; b++) if (h_local[c][b] > h_max[c]) h_max[c] = h_local[c][b];
	if (plat_add64(&g_hist_req_seq, 0) == j->seq) {
		plat_rw_exclusive(&g_hist_lock);
		memcpy(g_hist, h_local, sizeof g_hist);
		memcpy(g_hist_max, h_max, sizeof g_hist_max);
		plat_rw_exclusive_done(&g_hist_lock);
	}
}

static void curve_hist_done(void *ctx, bool cancelled) {
	(void)cancelled;
	CurveHistJob *j = (CurveHistJob *)ctx;
	xfree(j->rgba);
	xfree(j);
}

static void ensure_curve_histogram(const App *a) {
	if (!a->s.doc || a->s.cache.levels <= 0) return;
	uint64_t did = a->s.doc->id, gen = a->s.cache.generation;
	if (g_hist_doc_id == did && g_hist_gen == gen && g_hist_w == a->s.cache.w && g_hist_h == a->s.cache.h)
		return;
	int lvl = iclamp(imax(2, a->s.cache.dense_from), 0, a->s.cache.levels - 1);
	const uint8_t *buf = a->s.cache.lvl[lvl];
	int w = a->s.cache.lw[lvl], h = a->s.cache.lh[lvl];
	if (!buf || w <= 0 || h <= 0) return;
	g_hist_doc_id = did; g_hist_gen = gen; g_hist_w = a->s.cache.w; g_hist_h = a->s.cache.h;
	size_t bytes = (size_t)w * (size_t)h * 4;
	CurveHistJob *j = xmalloc(sizeof *j);
	j->rgba = xmalloc(bytes);
	memcpy(j->rgba, buf, bytes);
	j->w = w; j->h = h;
	j->seq = plat_add64(&g_hist_req_seq, 1);
	JobDesc jd = { JOB_PRIO_THUMB, 1, curve_hist_worker, curve_hist_done, j, (uint64_t)j->seq, &g_hist_req_seq };
	JobHandle jh = job_submit(&jd);
	if (jh.seq == 0) { curve_hist_worker(j, 0); curve_hist_done(j, false); }
}

static void apply_curve_preset(CurveChannel *c, int preset) {
	if (preset == 0) {
		curve_identity(c);
	} else if (preset == 1) {
		c->n = 3;
		c->p[0] = (CurvePoint){0.0f, 0.0f};
		c->p[1] = (CurvePoint){0.5f, 0.38f};
		c->p[2] = (CurvePoint){1.0f, 1.0f};
	} else if (preset == 2) {
		c->n = 3;
		c->p[0] = (CurvePoint){0.0f, 0.0f};
		c->p[1] = (CurvePoint){0.5f, 0.62f};
		c->p[2] = (CurvePoint){1.0f, 1.0f};
	} else if (preset == 3) {
		c->n = 2;
		c->p[0] = (CurvePoint){0.06f, 0.0f};
		c->p[1] = (CurvePoint){0.94f, 1.0f};
	} else if (preset == 4) {
		c->n = 4;
		c->p[0] = (CurvePoint){0.0f, 0.0f};
		c->p[1] = (CurvePoint){0.25f, 0.20f};
		c->p[2] = (CurvePoint){0.75f, 0.80f};
		c->p[3] = (CurvePoint){1.0f, 1.0f};
	} else if (preset == 5) {
		c->n = 4;
		c->p[0] = (CurvePoint){0.0f, 0.0f};
		c->p[1] = (CurvePoint){0.25f, 0.14f};
		c->p[2] = (CurvePoint){0.75f, 0.86f};
		c->p[3] = (CurvePoint){1.0f, 1.0f};
	} else if (preset == 6) {
		c->n = 2;
		c->p[0] = (CurvePoint){0.0f, 1.0f};
		c->p[1] = (CurvePoint){1.0f, 0.0f};
	}
}

static void draw_curve_graph(App *a, Rect g, const CurveChannel *c, int ch, int sel) {
	Ui *u = &a->ui;
	fill_rrect(&u->fb, g, u->t.radius_sm, u->t.field);
	stroke_rrect(&u->fb, g, u->t.radius_sm, fmax2(1, u->sc), u->t.field_border);
	ensure_curve_histogram(a);
	uint32_t hbins[64], hmax = 0;
	plat_rw_shared(&g_hist_lock);
	hmax = g_hist_max[ch];
	if (hmax > 0) memcpy(hbins, g_hist[ch], sizeof hbins);
	plat_rw_shared_done(&g_hist_lock);
	if (hmax > 0) {
		Color hcol = ch == 0 ? rgba(165, 165, 175, 55)
		           : ch == 1 ? rgba(220, 80, 80, 70)
		           : ch == 2 ? rgba(80, 200, 100, 70)
		                     : rgba(80, 145, 235, 70);
		int gw = imax(1, rect_w(g) - 2), gh = imax(1, rect_h(g) - 4);
		for (int i = 0; i < 64; i++) {
			int bh = (int)((float)hbins[i] / (float)hmax * (float)gh * 0.75f);
			if (bh <= 0) continue;
			int x0 = g.x0 + 1 + (gw * i) / 64;
			int x1 = imax(x0 + 1, g.x0 + 1 + (gw * (i + 1)) / 64);
			fill_rect(&u->fb, rect_make(x0, g.y1 - 1 - bh, x1, g.y1 - 1), hcol);
		}
	}
	for (int i = 1; i < 4; i++) { /* the quarter grid */
		int x = g.x0 + rect_w(g) * i / 4, y = g.y0 + rect_h(g) * i / 4;
		fill_rect(&u->fb, rect_make(x, g.y0 + 1, x + 1, g.y1 - 1), u->t.separator);
		fill_rect(&u->fb, rect_make(g.x0 + 1, y, g.x1 - 1, y + 1), u->t.separator);
	}
	draw_line(&u->fb, (float)g.x0, (float)(g.y1 - 1), (float)(g.x1 - 1), (float)g.y0, fmax2(1, u->sc), u->t.separator);
	Color line_col = ch == 0 ? u->t.text
	               : ch == 1 ? rgb(235, 95, 95)
	               : ch == 2 ? rgb(95, 215, 115)
	                         : rgb(95, 160, 245);
	CurveSpline sp;
	curve_spline_init(&sp, c);
	float px = (float)curve_sx(g, 0), py = (float)curve_sy(g, curve_spline_at(&sp, 0));
	for (int x = 1; x < rect_w(g); x++) {
		float nx = curve_x_of(g, g.x0 + x), sx = (float)curve_sx(g, nx), sy = (float)curve_sy(g, curve_spline_at(&sp, nx));
		draw_line(&u->fb, px, py, sx, sy, fmax2(1.5f, u->sc * 1.5f), line_col);
		px = sx;
		py = sy;
	}
	for (int i = 0; i < c->n; i++) {
		float cx = (float)curve_sx(g, c->p[i].input), cy = (float)curve_sy(g, c->p[i].output);
		float rad = (float)S(u, i == sel ? 4.0f : 3.0f);
		fill_circle(&u->fb, cx, cy, rad, i == sel ? u->t.accent : line_col);
	}
}

/* A press grabs the nearest point within a few points, or adds one there; a drag moves the
 * grabbed point between its neighbours (a curve keeps its points in input order); a release
 * outside the graph removes it, and Delete removes it in place. One history step per gesture. */
static void curve_graph_input(App *a, Rect g, Rect content, Adjust *next, int ch, bool *changed, bool *commit) {
	Ui *u = &a->ui;
	CurveChannel *c = &next->curve[ch];
	Rect hit_g = rect_isect(g, content);
	bool live = !rect_is_empty(hit_g);
	int hit = S(u, 7);
	if (live && u->pressed && !u->press_consumed && ui_hover(u, hit_g)) {
		int pick = -1;
		for (int i = 0; i < c->n; i++) {
			int dx = curve_sx(g, c->p[i].input) - u->mx, dy = curve_sy(g, c->p[i].output) - u->my;
			if (dx > -hit && dx < hit && dy > -hit && dy < hit) { pick = i; break; }
		}
		if (pick < 0 && c->n < ADJ_CURVE_MAX) { /* a new point, inserted in input order */
			float nx = curve_x_of(g, u->mx), ny = curve_y_of(g, u->my);
			pick = c->n++;
			while (pick > 0 && c->p[pick - 1].input > nx) { c->p[pick] = c->p[pick - 1]; pick--; }
			c->p[pick] = (CurvePoint){ nx, ny };
		}
		a->curve_point = pick;
		a->curve_drag = pick >= 0;
		u->press_consumed = true;
		u->active = uid("pp.curve", ch);
		if (a->curve_drag) *changed = true;
	}
	if (a->curve_drag && a->curve_point >= 0 && a->curve_point < c->n) {
		CurvePoint *p = &c->p[a->curve_point];
		float lo = a->curve_point > 0 ? c->p[a->curve_point - 1].input + 1e-4f : 0.0f;
		float hi = a->curve_point + 1 < c->n ? c->p[a->curve_point + 1].input - 1e-4f : 1.0f;
		float ni = between(curve_x_of(g, u->mx), lo, hi), no = curve_y_of(g, u->my);
		if (ni != p->input || no != p->output) {
			p->input = ni;
			p->output = no;
			*changed = true;
		}
	}
	if (a->curve_drag && (u->released || !u->down)) {
		a->curve_drag = false;
		if (u->released && !rect_contains(g, u->mx, u->my) && c->n > 2) { /* dragged off the graph: remove it */
			int i = iclamp(a->curve_point, 0, c->n - 1);
			memmove(&c->p[i], &c->p[i + 1], (size_t)(c->n - i - 1) * sizeof c->p[0]);
			c->n--;
			a->curve_point = iclamp(i, 0, c->n - 1);
			*changed = true;
		}
		*commit = true;
	}
	if (live && (ui_hover(u, hit_g) || u->active == uid("pp.curve", ch)) && u->focus == 0 && c->n > 2 &&
	    (ui_key(u, VK_DELETE) || ui_key(u, VK_BACK))) {
		int i = iclamp(a->curve_point, 0, c->n - 1);
		memmove(&c->p[i], &c->p[i + 1], (size_t)(c->n - i - 1) * sizeof c->p[0]);
		c->n--;
		a->curve_point = iclamp(i, 0, c->n - 1);
		*changed = *commit = true;
	}
}

/* ---- the selected point, in levels ---- */

static int point_field(App *a, Rect body, int y, int pad, int fh, const char *label, int which, float *v, float lo, float hi) {
	Ui *u = &a->ui;
	draw_text(&u->fb, rect_make(body.x0 + pad, y, body.x1 - pad - S(u, 80), y + fh), label, FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	Rect field = rect_make(body.x1 - pad - S(u, 74), y, body.x1 - pad, y + fh);
	return ui_number(u, uid("pp.curvefield", which), field, v, lo, hi, (hi - lo) / 300.0f, "", 0);
}

static void point_fields(App *a, Rect body, Rect content, int *y, int pad, int fh, Adjust *next, int ch, bool *changed, bool *commit) {
	Ui *u = &a->ui;
	CurveChannel *c = &next->curve[ch];
	int idx = iclamp(a->curve_point, 0, imax(0, c->n - 1));
	CurvePoint *p = &c->p[idx];
	float in = p->input * 255.0f, out = p->output * 255.0f;
	float lo = idx > 0 ? c->p[idx - 1].input * 255.0f + 0.5f : 0.0f;
	float hi = idx + 1 < c->n ? c->p[idx + 1].input * 255.0f - 0.5f : 255.0f;
	int y1 = *y, y2 = *y + fh + S(u, 8);
	int ri = (y1 >= content.y0 && y1 + fh <= content.y1) ? point_field(a, body, y1, pad, fh, "Input", 1, &in, lo, hi) : 0;
	int ro = (y2 >= content.y0 && y2 + fh <= content.y1) ? point_field(a, body, y2, pad, fh, "Output", 2, &out, 0, 255) : 0;
	*y += 2 * (fh + S(u, 8));
	if (!ri && !ro) return;
	float ni = between(in / 255.0f, 0, 1), no = fclamp(out / 255.0f, 0, 1);
	if (ni != p->input || no != p->output) {
		p->input = ni;
		p->output = no;
		*changed = true;
	}
	if (ri == 2 || ro == 2) *commit = true;
}

static void curve_auto_channel(App *a, CurveChannel *c, int ch) {
	ensure_curve_histogram(a);
	uint64_t total = 0;
	for (int i = 0; i < 64; i++) total += g_hist[ch][i];
	if (total < 16) { curve_identity(c); return; }
	uint64_t lo_cut = total / 200, hi_cut = total - lo_cut, acc = 0;
	int lo_b = 0, hi_b = 63;
	for (int i = 0; i < 64; i++) {
		acc += g_hist[ch][i];
		if (acc >= lo_cut) { lo_b = i; break; }
	}
	acc = 0;
	for (int i = 0; i < 64; i++) {
		acc += g_hist[ch][i];
		if (acc >= hi_cut) { hi_b = i; break; }
	}
	if (hi_b <= lo_b) { curve_identity(c); return; }
	c->n = 2;
	c->p[0] = (CurvePoint){ fclamp((float)lo_b / 63.0f, 0.0f, 0.45f), 0.0f };
	c->p[1] = (CurvePoint){ fclamp((float)hi_b / 63.0f, 0.55f, 1.0f), 1.0f };
}

void app_props_curves(App *a, Rect body, Rect content, int *y, Adjust *next, bool *changed, bool *commit) {
	Ui *u = &a->ui;
	int pad = S(u, 12), fh = S(u, 24);
	int ch = iclamp(a->adj_channel, 0, 3);
	CurveChannel *c = &next->curve[ch];
	if (c->n < 2) curve_identity(c);
	static const char *k_presets[] = {
		"Default", "Darker", "Lighter", "Linear Contrast", "Medium Contrast", "Strong Contrast", "Negative"
	};
	static int g_preset = 0;
	static const Document *g_pdoc = NULL;
	static int g_play = -1;
	int cur_lay = a->s.doc ? a->s.doc->active : -1;
	if (g_pdoc != a->s.doc || g_play != cur_lay) { g_pdoc = a->s.doc; g_play = cur_lay; g_preset = 0; }
	int row_w = body.x1 - body.x0 - pad * 2;
	int auto_w = S(u, 42), rst_w = S(u, 46), gap = S(u, 4);
	Rect pr = rect_xywh(body.x0 + pad, *y, imax(S(u, 60), row_w - auto_w - rst_w - gap * 2), fh);
	Rect ar = rect_xywh(pr.x1 + gap, *y, auto_w, fh);
	Rect rr = rect_xywh(ar.x1 + gap, *y, rst_w, fh);
	bool top_live = *y >= content.y0 && *y + fh <= content.y1;
	if (top_live && ui_dropdown(u, uid("curves.preset", ch), pr, k_presets, 7, &g_preset, NULL)) {
		apply_curve_preset(c, g_preset);
		a->curve_point = 0;
		*changed = *commit = true;
	}
	if (top_live && ui_text_button(u, uid("curves.auto", ch), ar, "Auto", false, true)) {
		curve_auto_channel(a, c, ch);
		g_preset = 0;
		a->curve_point = 0;
		*changed = *commit = true;
	}
	if (top_live && ui_text_button(u, uid("curves.reset", ch), rr, "Reset", false, true)) {
		curve_identity(c);
		g_preset = 0;
		a->curve_point = 0;
		*changed = *commit = true;
	}
	*y += fh + S(u, 8);
	int size = imax(imin(body.x1 - body.x0 - pad * 2, S(u, 190)), S(u, 60));
	Rect g = rect_make(body.x0 + pad, *y, body.x0 + pad + size, *y + size);
	draw_curve_graph(a, g, c, ch, iclamp(a->curve_point, 0, c->n - 1));
	curve_graph_input(a, g, content, next, ch, changed, commit);
	*y += size + S(u, 10);
	a->curve_point = iclamp(a->curve_point, 0, c->n - 1);
	point_fields(a, body, content, y, pad, fh, next, ch, changed, commit);
}
