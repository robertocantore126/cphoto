/* The canvas view: composite cache -> screen, selection outline, tool overlays.
 *
 * The view is kept in a persistent buffer (a->cbuf, the canvas without overlays). A frame redraws
 * it whole only when the view changed (zoom, pan, size, document, theme); otherwise only the
 * screen rect of what the compositor changed. Measured before: the whole canvas on every pointer
 * move, 5.5 ms per frame. `--verify-canvas` redraws whole as well and counts differing pixels
 * (docs/RULES.md 5.3: a narrowed invalidation is checked against the full one). */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include "io.h"
#include "app_drag_view.h"
#include "gui_dialog.h"
#include "trace/trace.h"

static bool g_hide_cursor;
bool app_cursor_hidden(void) { return g_hide_cursor; }

/* ---------------- selection outline (sparse boundary segments) ---------------- */

static void rebuild_sel_boundary(App *a) {
	Document *d = a->s.doc;
	if (!d || !d->has_selection) { boundary_free(&a->sel_bounds); return; }
	op_extract_mask_boundary(&d->selection, doc_bounds(d), 128, &a->sel_bounds);
}

/* ---------------- view tables ---------------- */

typedef struct {
	App *a;
	Rect cr;          /* canvas rect on screen */
	Rect reg;         /* screen region to redraw */
	uint32_t *out;    /* a->cbuf or a verification buffer, cr-sized */
	int *ix, *iy;     /* nearest doc pixel per column/row, -1 outside */
	int *x0, *x1, *fx, *y0, *y1, *fy; /* bilinear taps at the mip level, weights 0..256 */
	uint8_t *cx, *cy; /* checker parity per column/row */
	int level;
	bool nearest;
} CanvasJob;

#define BAND 16

static void build_tables(CanvasJob *j) {
	App *a = j->a;
	CompCache *c = &a->s.cache;
	Document *d = a->s.doc;
	int w = rect_w(j->cr), h = rect_h(j->cr);
	int chk = imax(4, S(&a->ui, 8));
	double ls = (double)c->lw[j->level] / d->w;
	int lw = c->lw[j->level], lh = c->lh[j->level];
	for (int i = 0; i < w; i++) {
		double dx = app_to_doc_x(a, j->cr.x0 + i + 0.5);
		int ix = (int)floor(dx);
		j->ix[i] = (ix >= 0 && ix < d->w) ? ix : -1;
		double lx = dx * ls - 0.5;
		int x0 = (int)floor(lx);
		j->fx[i] = (int)((lx - x0) * 256.0 + 0.5);
		j->x0[i] = iclamp(x0, 0, lw - 1);
		j->x1[i] = iclamp(x0 + 1, 0, lw - 1);
		j->cx[i] = (uint8_t)((i / chk) & 1);
	}
	for (int i = 0; i < h; i++) {
		double dy = app_to_doc_y(a, j->cr.y0 + i + 0.5);
		int iy = (int)floor(dy);
		j->iy[i] = (iy >= 0 && iy < d->h) ? iy : -1;
		double ly = dy * ls - 0.5;
		int y0 = (int)floor(ly);
		j->fy[i] = (int)((ly - y0) * 256.0 + 0.5);
		j->y0[i] = iclamp(y0, 0, lh - 1);
		j->y1[i] = iclamp(y0 + 1, 0, lh - 1);
		j->cy[i] = (uint8_t)((i / chk) & 1);
	}
}

static uint32_t current_chan_mask(const Session *s) {
	if (!s || !s->doc) return 7u;
	uint32_t m = (s->chan_rgb_vis[0] ? 1u : 0u) | (s->chan_rgb_vis[1] ? 2u : 0u) | (s->chan_rgb_vis[2] ? 4u : 0u);
	for (int i = 0; i < s->doc->nchannels && i < 16; i++)
		if (s->doc->channels[i].visible) m |= 1u << (3 + i);
	return m;
}

static inline uint32_t over_checker(uint32_t r, uint32_t g, uint32_t b, uint32_t a, uint32_t chk) {
	uint32_t ia = 255 - a, k = (chk * ia + 127) / 255;
	r += k; g += k; b += k;
	return 0xFF000000u | ((r > 255 ? 255 : r) << 16) | ((g > 255 ? 255 : g) << 8) | (b > 255 ? 255 : b);
}

static uint32_t apply_chan_view(const Document *d, uint32_t vis, uint32_t px, int doc_x, int doc_y) {
	uint32_t r = (px >> 16) & 255u, g = (px >> 8) & 255u, b = px & 255u;
	if (vis != 7u) {
		if (vis == 1u) g = b = r;
		else if (vis == 2u) r = b = g;
		else if (vis == 4u) r = g = b;
		else { if (!(vis & 1u)) r = 0; if (!(vis & 2u)) g = 0; if (!(vis & 4u)) b = 0; }
	}
	if (doc_x >= 0 && doc_y >= 0) {
		for (int c = 0; c < d->nchannels; c++) {
			if (!d->channels[c].visible || d->channels[c].data.count == 0) continue;
			float mv = surface_sample0(&d->channels[c].data, doc_x, doc_y);
			if (mv > 0.001f) {
				float oa = fclamp(mv * fclamp(d->channels[c].color[3], 0.1f, 1.0f), 0.0f, 0.85f);
				float cr = fclamp(d->channels[c].color[0], 0.0f, 1.0f) * 255.0f;
				float cg = fclamp(d->channels[c].color[1], 0.0f, 1.0f) * 255.0f;
				float cb = fclamp(d->channels[c].color[2], 0.0f, 1.0f) * 255.0f;
				r = (uint32_t)(r * (1.0f - oa) + cr * oa);
				g = (uint32_t)(g * (1.0f - oa) + cg * oa);
				b = (uint32_t)(b * (1.0f - oa) + cb * oa);
			}
		}
	}
	return 0xFF000000u | (r << 16) | (g << 8) | b;
}

static bool view_is_rot(const App *a) {
	return a->view_angle != 0.0;
}

void app_scr_to_doc(const App *a, double sx, double sy, double *dx, double *dy) {
	double ux = sx, uy = sy;
	if (view_is_rot(a)) {
		double cx = (a->canvas_r.x0 + a->canvas_r.x1) * 0.5;
		double cy = (a->canvas_r.y0 + a->canvas_r.y1) * 0.5;
		double c = cos(a->view_angle), s = sin(a->view_angle);
		double rx = sx - cx, ry = sy - cy;
		ux = cx + rx * c + ry * s;
		uy = cy - rx * s + ry * c;
	}
	*dx = (ux - a->canvas_r.x0) / a->zoom + a->panx;
	*dy = (uy - a->canvas_r.y0) / a->zoom + a->pany;
}

void app_doc_to_scr(const App *a, double dx, double dy, double *sx, double *sy) {
	double ux = (dx - a->panx) * a->zoom + a->canvas_r.x0;
	double uy = (dy - a->pany) * a->zoom + a->canvas_r.y0;
	if (view_is_rot(a)) {
		double cx = (a->canvas_r.x0 + a->canvas_r.x1) * 0.5;
		double cy = (a->canvas_r.y0 + a->canvas_r.y1) * 0.5;
		double c = cos(a->view_angle), s = sin(a->view_angle);
		double rx = ux - cx, ry = uy - cy;
		*sx = cx + rx * c - ry * s;
		*sy = cy + rx * s + ry * c;
		return;
	}
	*sx = ux;
	*sy = uy;
}

static void view_rot_step(const App *a, double sx, double sy, double *dx0, double *dy0, double *step_x, double *step_y) {
	app_scr_to_doc(a, sx, sy, dx0, dy0);
	double c = cos(a->view_angle), s = sin(a->view_angle), iz = 1.0 / a->zoom;
	*step_x = c * iz;
	*step_y = -s * iz;
}

static uint32_t sample_mip_bilerp(const CompCache *c, int level, double ls, double dx, double dy, uint32_t chk) {
	int lw = c->lw[level], lh = c->lh[level];
	const uint8_t *L = c->lvl[level];
	double lx = dx * ls - 0.5, ly = dy * ls - 0.5;
	int bx = (int)floor(lx), by = (int)floor(ly);
	uint32_t fx = (uint32_t)((lx - bx) * 256.0 + 0.5), fy = (uint32_t)((ly - by) * 256.0 + 0.5);
	uint32_t gx = 256 - fx, gy = 256 - fy;
	int x0 = iclamp(bx, 0, lw - 1), x1 = iclamp(bx + 1, 0, lw - 1);
	int y0 = iclamp(by, 0, lh - 1), y1 = iclamp(by + 1, 0, lh - 1);
	uint8_t b00[4], b10[4], b01[4], b11[4];
	const uint8_t *p00 = L ? L + ((size_t)y0 * lw + x0) * 4 : (cache_px_copy(c, level, x0, y0, b00), b00);
	const uint8_t *p10 = L ? L + ((size_t)y0 * lw + x1) * 4 : (cache_px_copy(c, level, x1, y0, b10), b10);
	const uint8_t *p01 = L ? L + ((size_t)y1 * lw + x0) * 4 : (cache_px_copy(c, level, x0, y1, b01), b01);
	const uint8_t *p11 = L ? L + ((size_t)y1 * lw + x1) * 4 : (cache_px_copy(c, level, x1, y1, b11), b11);
	uint32_t v[4];
	for (int k = 0; k < 4; k++) {
		uint32_t top = p00[k] * gx + p10[k] * fx, bot = p01[k] * gx + p11[k] * fx;
		v[k] = (top * gy + bot * fy + 32768) >> 16;
	}
	return over_checker(v[0], v[1], v[2], v[3], chk);
}

static void canvas_band_rot(CanvasJob *j, int band) {
	App *a = j->a;
	CompCache *c = &a->s.cache;
	const Document *doc = a->s.doc;
	uint32_t bg = a->ui.t.canvas | 0xFF000000u;
	int w = rect_w(j->cr), lw = c->lw[j->level];
	int ry0 = j->reg.y0 + band * BAND, ry1 = imin(ry0 + BAND, j->reg.y1);
	int c0 = j->reg.x0 - j->cr.x0, c1 = j->reg.x1 - j->cr.x0;
	const uint8_t *L = c->lvl[j->level];
	double ls = 1.0 / (1 << j->level);
	uint32_t cmask = current_chan_mask(&a->s);
	for (int sy = ry0; sy < ry1; sy++) {
		int r = sy - j->cr.y0;
		uint32_t *row = j->out + (size_t)r * w;
		uint32_t cyp = j->cy[r];
		double dx, dy, step_x, step_y;
		view_rot_step(a, j->cr.x0 + c0 + 0.5, sy + 0.5, &dx, &dy, &step_x, &step_y);
		for (int i = c0; i < c1; i++, dx += step_x, dy += step_y) {
			int ix = (int)floor(dx), iy = (int)floor(dy);
			if (ix < 0 || iy < 0 || ix >= doc->w || iy >= doc->h) { row[i] = bg; continue; }
			uint32_t chk = (j->cx[i] ^ cyp) ? 204u : 255u;
			uint32_t px;
			if (j->nearest) {
				uint8_t pb[4];
				const uint8_t *p = L ? L + ((size_t)iy * lw + ix) * 4 : (cache_px_copy(c, j->level, ix, iy, pb), pb);
				px = over_checker(p[0], p[1], p[2], p[3], chk);
			} else {
				px = sample_mip_bilerp(c, j->level, ls, dx, dy, chk);
			}
			row[i] = cmask != 7u ? apply_chan_view(doc, cmask, px, ix, iy) : px;
		}
	}
}

static void canvas_band(void *ctx, int band) {
	CanvasJob *j = ctx;
	if (view_is_rot(j->a)) { canvas_band_rot(j, band); return; }
	App *a = j->a;
	CompCache *c = &a->s.cache;
	uint32_t bg = a->ui.t.canvas | 0xFF000000u;
	int w = rect_w(j->cr);
	int ry0 = j->reg.y0 + band * BAND, ry1 = imin(ry0 + BAND, j->reg.y1);
	int c0 = j->reg.x0 - j->cr.x0, c1 = j->reg.x1 - j->cr.x0;
	const uint8_t *L = c->lvl[j->level];
	int lw = c->lw[j->level];
	uint32_t cmask = current_chan_mask(&a->s);
	const Document *doc = a->s.doc;
	for (int sy = ry0; sy < ry1; sy++) {
		int r = sy - j->cr.y0;
		uint32_t *row = j->out + (size_t)r * w;
		int iy = j->iy[r];
		if (iy < 0) { for (int i = c0; i < c1; i++) row[i] = bg; continue; }
		uint32_t cyp = j->cy[r];
		if (j->nearest) {
			const uint8_t *src = L ? L + (size_t)iy * lw * 4 : NULL;
			for (int i = c0; i < c1; i++) {
				int ix = j->ix[i];
				if (ix < 0) { row[i] = bg; continue; }
				uint8_t pb[4];
				const uint8_t *p = src ? src + (size_t)ix * 4 : (cache_px_copy(c, j->level, ix, iy, pb), pb);
				uint32_t px = over_checker(p[0], p[1], p[2], p[3], (j->cx[i] ^ cyp) ? 204 : 255);
				row[i] = cmask != 7u ? apply_chan_view(doc, cmask, px, ix, iy) : px;
			}
			continue;
		}
		int y0r = j->y0[r], y1r = j->y1[r];
		const uint8_t *t0 = L ? L + (size_t)y0r * lw * 4 : NULL;
		const uint8_t *t1 = L ? L + (size_t)y1r * lw * 4 : NULL;
		uint32_t fy = (uint32_t)j->fy[r], gy = 256 - fy;
		for (int i = c0; i < c1; i++) {
			int ix = j->ix[i];
			if (ix < 0) { row[i] = bg; continue; }
			int x0c = j->x0[i], x1c = j->x1[i];
			uint8_t b00[4], b10[4], b01[4], b11[4];
			const uint8_t *p00 = t0 ? t0 + x0c * 4 : (cache_px_copy(c, j->level, x0c, y0r, b00), b00);
			const uint8_t *p10 = t0 ? t0 + x1c * 4 : (cache_px_copy(c, j->level, x1c, y0r, b10), b10);
			const uint8_t *p01 = t1 ? t1 + x0c * 4 : (cache_px_copy(c, j->level, x0c, y1r, b01), b01);
			const uint8_t *p11 = t1 ? t1 + x1c * 4 : (cache_px_copy(c, j->level, x1c, y1r, b11), b11);
			uint32_t fx = (uint32_t)j->fx[i], gx = 256 - fx, v[4];
			for (int k = 0; k < 4; k++) {
				uint32_t top = p00[k] * gx + p10[k] * fx, bot = p01[k] * gx + p11[k] * fx;
				v[k] = (top * gy + bot * fy + 32768) >> 16;
			}
			uint32_t px = over_checker(v[0], v[1], v[2], v[3], (j->cx[i] ^ cyp) ? 204 : 255);
			row[i] = cmask != 7u ? apply_chan_view(doc, cmask, px, ix, iy) : px;
		}
	}
}

static void run_bands(CanvasJob *j) {
	if (rect_is_empty(j->reg)) return;
	par_for((rect_h(j->reg) + BAND - 1) / BAND, canvas_band, j);
}

/* ---------------- marching ants as a list of edge pixels ---------------- */

static void ants_add(App *a, int x, int y) {
	if (a->nants == a->capants) {
		a->capants = a->capants ? a->capants * 2 : 4096;
		a->ants = xrealloc(a->ants, sizeof(uint32_t) * a->capants);
	}
	a->ants[a->nants++] = ((uint32_t)y << 16) | (uint32_t)x;
}

static Rect rot_scr_bounds(const App *a, Rect dr, Rect clip, int pad) {
	double xs[2] = { (double)dr.x0, (double)dr.x1 }, ys[2] = { (double)dr.y0, (double)dr.y1 };
	double minx = 1e18, miny = 1e18, maxx = -1e18, maxy = -1e18;
	for (int iy = 0; iy < 2; iy++) for (int ix = 0; ix < 2; ix++) {
		double sx, sy;
		app_doc_to_scr(a, xs[ix], ys[iy], &sx, &sy);
		if (sx < minx) minx = sx;
		if (sx > maxx) maxx = sx;
		if (sy < miny) miny = sy;
		if (sy > maxy) maxy = sy;
	}
	Rect sr = rect_make((int)floor(minx) - pad, (int)floor(miny) - pad, (int)ceil(maxx) + pad, (int)ceil(maxy) + pad);
	return rect_isect(sr, clip);
}

static Rect rot_doc_vis(const App *a, Rect cr) {
	double xs[2] = { (double)cr.x0, (double)cr.x1 }, ys[2] = { (double)cr.y0, (double)cr.y1 };
	double minx = 1e18, miny = 1e18, maxx = -1e18, maxy = -1e18;
	for (int iy = 0; iy < 2; iy++) for (int ix = 0; ix < 2; ix++) {
		double dx, dy;
		app_scr_to_doc(a, xs[ix], ys[iy], &dx, &dy);
		if (dx < minx) minx = dx;
		if (dx > maxx) maxx = dx;
		if (dy < miny) miny = dy;
		if (dy > maxy) maxy = dy;
	}
	return rect_make((int)floor(minx), (int)floor(miny), (int)ceil(maxx) + 1, (int)ceil(maxy) + 1);
}

static void ants_add_unique(App *a, Rect cr, uint8_t *seen, int cw, int x, int y) {
	size_t idx = (size_t)(y - cr.y0) * (size_t)cw + (size_t)(x - cr.x0);
	uint8_t bit = (uint8_t)(1u << (idx & 7u));
	if (seen[idx >> 3] & bit) return;
	seen[idx >> 3] |= bit;
	ants_add(a, x, y);
}

static void ants_add_rot_seg(App *a, Rect cr, uint8_t *seen, int cw, double sx0, double sy0, double sx1, double sy1) {
	double minx = fmin(sx0, sx1), maxx = fmax(sx0, sx1);
	double miny = fmin(sy0, sy1), maxy = fmax(sy0, sy1);
	if (maxx < cr.x0 || minx >= cr.x1 || maxy < cr.y0 || miny >= cr.y1) return;
	double dx = sx1 - sx0, dy = sy1 - sy0;
	int steps = (int)ceil(fmax(fabs(dx), fabs(dy)));
	if (steps < 1) steps = 1;
	double ix = dx / steps, iy = dy / steps;
	for (int k = 0; k <= steps; k++) {
		int px = (int)floor(sx0 + ix * k), py = (int)floor(sy0 + iy * k);
		if (px >= cr.x0 && px < cr.x1 && py >= cr.y0 && py < cr.y1) ants_add_unique(a, cr, seen, cw, px, py);
	}
}

static void rebuild_ants(App *a, Rect cr) {
	PC_ZONE_BEGIN("canvas.ants_rebuild", CAT_UI);
	Document *d = a->s.doc;
	a->nants = 0;
	int cw = rect_w(cr), ch = rect_h(cr);
	if (d->has_selection && a->sel_bounds.n > 0 && cw > 0 && ch > 0) {
		uint8_t *seen = xcalloc(((size_t)cw * (size_t)ch + 7u) >> 3, 1);
		bool rot = view_is_rot(a);
		for (int i = 0; i < a->sel_bounds.n; i++) {
			BoundarySeg s = a->sel_bounds.segs[i];
			if (rot) {
				double sx0, sy0, sx1, sy1;
				app_doc_to_scr(a, (double)s.x0, (double)s.y0, &sx0, &sy0);
				app_doc_to_scr(a, (double)s.x1, (double)s.y1, &sx1, &sy1);
				ants_add_rot_seg(a, cr, seen, cw, sx0, sy0, sx1, sy1);
			} else if (s.y0 == s.y1) {
				int sy = (int)floor(app_to_scr_y(a, (double)s.y0));
				if (sy == cr.y1 && s.y0 == d->h) sy--; /* the page ends exactly at the viewport's edge */
				if (sy < cr.y0 || sy >= cr.y1) continue;
				int x0 = imax(cr.x0, (int)floor(app_to_scr_x(a, (double)s.x0)));
				int x1 = imin(cr.x1 - 1, (int)floor(app_to_scr_x(a, (double)s.x1)));
				for (int x = x0; x <= x1; x++) ants_add_unique(a, cr, seen, cw, x, sy);
			} else {
				int sx = (int)floor(app_to_scr_x(a, (double)s.x0));
				if (sx == cr.x1 && s.x0 == d->w) sx--;
				if (sx < cr.x0 || sx >= cr.x1) continue;
				int y0 = imax(cr.y0, (int)floor(app_to_scr_y(a, (double)s.y0)));
				int y1 = imin(cr.y1 - 1, (int)floor(app_to_scr_y(a, (double)s.y1)));
				for (int y = y0; y <= y1; y++) ants_add_unique(a, cr, seen, cw, sx, y);
			}
		}
		xfree(seen);
	}
	a->ants_valid = true;
	PC_ZONE_END();
}

static void draw_ants(App *a) {
	Fb *fb = &a->ui.fb;
	for (int i = 0; i < a->nants; i++) {
		int x = (int)(a->ants[i] & 0xFFFF), y = (int)(a->ants[i] >> 16);
		fb->px[(size_t)y * fb->w + x] = (((x + y + a->ants_phase) >> 2) & 1) ? 0xFF000000u : 0xFFFFFFFFu;
	}
}

/* ---------------- render ---------------- */

static bool same_view(App *a, Rect cr) {
	CanvasView *v = &a->cview;
	double ang = view_is_rot(a) ? a->view_angle : 0.0;
	return v->doc_id != 0 && v->zoom == a->zoom && v->panx == a->panx && v->pany == a->pany && v->angle == ang &&
		!memcmp(&v->cr, &cr, sizeof cr) && v->doc_id == a->s.doc->id && v->dw == a->s.doc->w && v->dh == a->s.doc->h &&
		v->lvl0 == a->s.cache.lvl[0] && v->bg == a->ui.t.canvas && v->sc == a->ui.sc && v->chan_mask == current_chan_mask(&a->s);
}

static void remember_view(App *a, Rect cr) {
	CanvasView *v = &a->cview;
	v->zoom = a->zoom; v->panx = a->panx; v->pany = a->pany; v->cr = cr;
	v->angle = view_is_rot(a) ? a->view_angle : 0.0;
	v->doc_id = a->s.doc->id; v->dw = a->s.doc->w; v->dh = a->s.doc->h;
	v->lvl0 = a->s.cache.lvl[0]; v->bg = a->ui.t.canvas; v->sc = a->ui.sc;
	v->chan_mask = current_chan_mask(&a->s);
}

static void verify(App *a, CanvasJob *j) {
	size_t n = (size_t)rect_w(j->cr) * rect_h(j->cr);
	uint32_t *full = xmalloc(n * 4);
	CanvasJob f = *j;
	f.out = full;
	f.reg = j->cr;
	run_bands(&f);
	int64_t bad = 0;
	for (size_t i = 0; i < n; i++) bad += full[i] != a->cbuf[i];
	PC_COUNT(C_CANVAS_MISMATCH, bad);
	if (bad) memcpy(a->cbuf, full, n * 4); /* show the truth; the counter reports the bug */
	xfree(full);
}

static void render_ants_standalone(App *a, Rect cr) {
	if (!same_view(a, cr)) { remember_view(a, cr); a->ants_valid = false; }
	if (a->s.sel_changed) { rebuild_sel_boundary(a); a->s.sel_changed = false; a->ants_valid = false; }
	if (!a->ants_valid && a->s.doc->has_selection) rebuild_ants(a, cr);
	if (a->s.doc->has_selection && a->dialog != DLG_COLOR_RANGE && a->show_selection_edges && a->show_extras) draw_ants(a);
}

/* Resolution of the canvas while a transform handle is dragged. It starts sharp (0 = the zoom's own
 * step) and goes to 1/4, then 1/16, only while the view keeps falling behind (3 frames in a row
 * that left on-screen tiles unfinished); 30 frames that keep up bring it back one step. It used to be a fixed
 * 1/4 (1/16 from 256 layers), which made every drag blocky even when the GPU kept up. */
static int drag_mip_shift(App *a, const Document *d) {
	static int s_shift, s_late, s_clean, s_need = 30, s_since_finer = 1000;
	if (!app_transform_dragging(a)) { s_shift = s_late = s_clean = 0; s_need = 30; s_since_finer = 1000; return 0; }
	if (compose_gpu_view_behind() && compose_gpu_view_took_ms() > 40.0) { s_clean = 0; s_late++; }
	else { s_late = 0; s_clean++; }
	s_since_finer++;
	int top = d->nlayers >= 256 ? 4 : 2;
	if (s_late >= 3 && s_shift < top) {
		if (s_since_finer < 12) s_need = imin(s_need * 2, 480); /* the finer step just failed: wait longer */
		s_shift = s_shift ? 4 : 2; s_late = 0;
	}
	if (s_clean >= s_need && s_shift > 0) { s_shift = s_shift == 4 ? 2 : 0; s_clean = 0; s_since_finer = 0; }
	return s_shift;
}

static bool try_gpu_resident_view(App *a, const Document *d, Rect cr, int w, int h) {
	compose_set_mip_gpu(plat_present_gpu());
	if (!CPHOTO_SW(CPHOTO_GPU_RESIDENT)) return false;
	PlatGpuViewParams gvp = {
		.dst_w = w, .dst_h = h, .doc_w = d->w, .doc_h = d->h,
		.pan_x = app_to_doc_x(a, cr.x0), .pan_y = app_to_doc_y(a, cr.y0),
		.inv_zoom = 1.0 / a->zoom, .bg_argb = a->ui.t.canvas | 0xFF000000u, .checker_sz = 8,
		.mip_shift = drag_mip_shift(a, d)
	};
	int drag = app_drag_view_before(a, &gvp);
	if (drag == DRAG_VIEW_DRAWN) return true;
	if (drag == DRAG_VIEW_WHOLE) compose_gpu_view_whole();
	/* what else a frame has to do fits in the rest of its 16.7 ms while the pointer is in use */
	compose_gpu_view_budget(drag == DRAG_VIEW_HOLD ? 0.0 : a->s.dragging || a->gesture != GESTURE_NONE || app_drag_view_pending() ? 8.0 : 14.0);
	bool ok = compose_gpu_view_frame(plat_present_gpu(), &a->s.cache, d, &gvp);
	if (ok) app_drag_view_after(a, &gvp);
	return ok;
}

static bool prep_gpu_view_all(App *a, const Document *d, Rect cr, int w, int h, Rect vis) {
	int tw = (d->w + TILE_SIZE - 1) / TILE_SIZE, th = (d->h + TILE_SIZE - 1) / TILE_SIZE;
	int vx0 = iclamp(floor_div(vis.x0, TILE_SIZE), 0, imax(tw - 1, 0));
	int vy0 = iclamp(floor_div(vis.y0, TILE_SIZE), 0, imax(th - 1, 0));
	int vx1 = iclamp(floor_div(imax(vis.x1 - 1, vis.x0), TILE_SIZE), vx0, imax(tw - 1, 0));
	int vy1 = iclamp(floor_div(imax(vis.y1 - 1, vis.y0), TILE_SIZE), vy0, imax(th - 1, 0));
	int vnt = imax((vx1 - vx0 + 1) * (vy1 - vy0 + 1), 1);
	bool gpu_ok = try_gpu_resident_view(a, d, cr, w, h);
	for (int si = 0; si < 256 && gpu_ok && compose_gpu_view_pending(&a->s.cache); si++) {
		int rem = 0;
		if (a->s.cache.gpu_dirty)
			for (int ty = vy0; ty <= vy1; ty++)
				for (int tx = vx0; tx <= vx1; tx++)
					rem += a->s.cache.gpu_dirty[ty * tw + tx] != 0;
		if (rem == 0) break;
		io_progress(0.85f + 0.14f * fclamp(1.0f - (float)rem / (float)vnt, 0.0f, 1.0f), "Preparing canvas");
		gpu_ok = try_gpu_resident_view(a, d, cr, w, h);
	}
	return gpu_ok;
}

void app_render_canvas(App *a) {
	Document *d = a->s.doc;
	Fb *fb = &a->ui.fb;
	a->gpu_canvas_active = false;
	plat_present_clear_overlays();
	Rect cr = rect_isect(a->canvas_r, rect_make(0, 0, fb->w, fb->h));
	if (rect_is_empty(cr)) return;
	PC_ZONE_BEGIN("canvas.render", CAT_UI);
	static uint64_t g_prepared_doc_id;
	int doc_tiles = ((d->w + TILE_SIZE - 1) / TILE_SIZE) * ((d->h + TILE_SIZE - 1) / TILE_SIZE);
	bool show_prep = d->id != g_prepared_doc_id && (d->nlayers >= 16 || doc_tiles >= 64) && io_has_progress();
	if (show_prep) io_progress(0.85f, "Preparing canvas");
	int w = rect_w(cr), h = rect_h(cr);
	Rect vis = view_is_rot(a) ? rot_doc_vis(a, cr) :
		rect_make((int)floor(app_to_doc_x(a, cr.x0)), (int)floor(app_to_doc_y(a, cr.y0)),
			(int)ceil(app_to_doc_x(a, cr.x1)) + 1, (int)ceil(app_to_doc_y(a, cr.y1)) + 1);
	a->s.cache.view_rect = vis;
	if (a->s.cache.levels > 0)
		a->s.cache.preview_level = a->zoom < 1.0 ? iclamp((int)floor(log2(1.0 / a->zoom)), 0, a->s.cache.levels - 1) : 0;
	if (!CPHOTO_SW(CPHOTO_NO_GPU_DISPLAY) && !view_is_rot(a) &&
		current_chan_mask(&a->s) == 7u && !a->verify_canvas && plat_present_gpu()) {
		bool use_res = CPHOTO_SW(CPHOTO_GPU_RESIDENT);
		bool gpu_ok = use_res
			? (show_prep ? prep_gpu_view_all(a, d, cr, w, h, vis) : try_gpu_resident_view(a, d, cr, w, h))
			: compose_view_gpu(plat_present_gpu(), d, cr, app_to_scr_x(a, 0.0), app_to_scr_y(a, 0.0),
				a->zoom, a->ui.t.canvas | 0xFF000000u, 8);
		a->gpu_canvas_active = gpu_ok;
		/* a tile composed on the CPU shows the open transform's layers where they were; a
		 * refused multi-layer live transform has no GPU path, so draw the CPU canvas */
		if (gpu_ok && use_res && compose_gpu_tf_failed()) {
			if (tf_preview_to_cpu(a)) gpu_ok = a->gpu_canvas_active = try_gpu_resident_view(a, d, cr, w, h);
			else gpu_ok = false;
		}
		if (gpu_ok) {
			a->gpu_canvas_active = true;
			a->gpu_canvas_rect = cr;
			for (int y = cr.y0; y < cr.y1; y++) {
				uint32_t *row = fb->px + (size_t)y * fb->w + cr.x0;
				for (int x = 0; x < w; x++) row[x] = 0x011E1E1Eu;
			}
			render_ants_standalone(a, cr);
			if (show_prep) io_progress(1.0f, NULL);
			g_prepared_doc_id = d->id;
			PC_ZONE_END();
			return;
		}
	}
	if (show_prep) { io_progress(1.0f, NULL); g_prepared_doc_id = d->id; }
	app_drag_view_off();
	tf_preview_to_cpu(a);
	cache_count_visible(&a->s.cache, vis);
	/* zoomed out, edits compose at this level first and are refined in app_tick (compose_cache.c) */
	a->s.cache.progressive = true;
	a->s.cache.slice_ms = 8.0f;
	Rect changed = cache_update(&a->s.cache, d);
	bool need_cbuf = (a->cbw != w || a->cbh != h || !a->cbuf);
	bool full = !same_view(a, cr) || need_cbuf;
	if (need_cbuf) {
		xfree(a->cbuf);
		a->cbuf = xmalloc((size_t)w * h * 4);
		a->cbw = w;
		a->cbh = h;
	}
	CanvasJob j = { a, cr, cr, a->cbuf };
	j.level = a->zoom < 1.0 ? iclamp((int)floor(log2(1.0 / a->zoom)), 0, a->s.cache.levels - 1) : 0;
	j.nearest = a->zoom >= 1.0;
	if (full) {
		j.reg = cr;
		PC_COUNT(C_CANVAS_FULL, 1);
	} else if (!rect_is_empty(changed)) {
		j.reg = view_is_rot(a) ? rot_scr_bounds(a, changed, cr, 4) :
			rect_isect(rect_make((int)floor(app_to_scr_x(a, changed.x0)) - 3, (int)floor(app_to_scr_y(a, changed.y0)) - 3,
				(int)ceil(app_to_scr_x(a, changed.x1)) + 3, (int)ceil(app_to_scr_y(a, changed.y1)) + 3), cr);
		PC_COUNT(C_CANVAS_PARTIAL, 1);
	} else {
		j.reg = rect_make(0, 0, 0, 0);
	}
	bool need_tables = !rect_is_empty(j.reg) || full || a->verify_canvas; /* verify() redraws through them */
	int *ints = NULL;
	uint8_t *par = NULL;
	if (need_tables) {
		ints = xmalloc(sizeof(int) * (size_t)(w * 4 + h * 4));
		j.ix = ints; j.x0 = ints + w; j.x1 = ints + 2 * w; j.fx = ints + 3 * w;
		j.iy = ints + 4 * w; j.y0 = j.iy + h; j.y1 = j.iy + 2 * h; j.fy = j.iy + 3 * h;
		par = xmalloc((size_t)w + h);
		j.cx = par; j.cy = par + w;
		build_tables(&j);
		PC_ZONE_BEGIN_ID(px, "canvas.pixels", CAT_UI);
		run_bands(&j);
		PC_ZONE_END_ID(px);
	}
	PC_COUNT(C_CANVAS_PIXELS, (int64_t)rect_w(j.reg) * rect_h(j.reg));
	if (full) remember_view(a, cr);
	if (a->verify_canvas && !full) verify(a, &j);
	if (a->s.sel_changed) {
		rebuild_sel_boundary(a);
		a->s.sel_changed = false;
		a->ants_valid = false;
	}
	if (full) a->ants_valid = false;
	if (!a->ants_valid) rebuild_ants(a, cr);
	/* the view buffer onto the frame, then the outline */
	GdiFlush();
	PC_ZONE_BEGIN_ID(cp, "canvas.copy", CAT_UI);
	for (int y = 0; y < h; y++) memcpy(fb->px + (size_t)(cr.y0 + y) * fb->w + cr.x0, a->cbuf + (size_t)y * w, (size_t)w * 4);
	PC_ZONE_END_ID(cp);
	if (a->dialog != DLG_COLOR_RANGE && a->show_selection_edges && a->show_extras) draw_ants(a);
	xfree(ints);
	xfree(par);
	PC_ZONE_END();
}

/* ---------------- overlays ---------------- */

/* Marching ants along a segment (screen space). */
static void ants_line(App *a, float x0, float y0, float x1, float y1) {
	float len = hypotf(x1 - x0, y1 - y0);
	int n = (int)ceilf(len) + 1;
	for (int i = 0; i <= n; i++) {
		float t = n ? (float)i / n : 0;
		int x = (int)floorf(x0 + (x1 - x0) * t), y = (int)floorf(y0 + (y1 - y0) * t);
		Color c = (((x + y + a->ants_phase) >> 2) & 1) ? rgb(0, 0, 0) : rgb(255, 255, 255);
		blend_px(&a->ui.fb, x, y, c, 255);
	}
}

static void selection_previews(App *a) {
	Session *s = &a->s;
	if (s->dragging && (s->drag_tool == TOOL_RECT_MARQUEE || s->drag_tool == TOOL_ELLIPSE_MARQUEE ||
		s->drag_tool == TOOL_OBJECT_SELECT || (s->drag_tool == TOOL_MOVE && s->move_marquee))) {
		double dx0 = fmin(s->ax, s->px), dy0 = fmin(s->ay, s->py);
		double dx1 = fmax(s->ax, s->px), dy1 = fmax(s->ay, s->py);
		if (s->drag_tool == TOOL_RECT_MARQUEE || s->drag_tool == TOOL_OBJECT_SELECT ||
			(s->drag_tool == TOOL_MOVE && s->move_marquee)) {
			double x00, y00, x10, y10, x11, y11, x01, y01;
			app_doc_to_scr(a, dx0, dy0, &x00, &y00); app_doc_to_scr(a, dx1, dy0, &x10, &y10);
			app_doc_to_scr(a, dx1, dy1, &x11, &y11); app_doc_to_scr(a, dx0, dy1, &x01, &y01);
			const float q[4][2] = { { (float)x00, (float)y00 }, { (float)x10, (float)y10 }, { (float)x11, (float)y11 }, { (float)x01, (float)y01 } };
			bool whole = s->drag_tool == TOOL_MOVE && s->move_marquee_whole; /* solid: only what is fully inside */
			for (int i = 0; i < 4; i++) {
				const float *p0 = q[i], *p1 = q[(i + 1) & 3];
				if (whole) draw_line(&a->ui.fb, p0[0], p0[1], p1[0], p1[1], 2.0f * a->ui.sc, a->ui.t.accent);
				else ants_line(a, p0[0], p0[1], p1[0], p1[1]);
			}
		} else {
			double dcx = (dx0 + dx1) * 0.5, dcy = (dy0 + dy1) * 0.5;
			double drx = (dx1 - dx0) * 0.5, dry = (dy1 - dy0) * 0.5;
			int n = 96;
			for (int i = 0; i < n; i++) {
				double t0 = 6.283185307179586 * i / n, t1 = 6.283185307179586 * (i + 1) / n;
				double sx0, sy0, sx1, sy1;
				app_doc_to_scr(a, dcx + drx * cos(t0), dcy + dry * sin(t0), &sx0, &sy0);
				app_doc_to_scr(a, dcx + drx * cos(t1), dcy + dry * sin(t1), &sx1, &sy1);
				ants_line(a, (float)sx0, (float)sy0, (float)sx1, (float)sy1);
			}
		}
	}
	if ((s->dragging && s->drag_tool == TOOL_LASSO) || s->poly_active) {
		int draw_n = (s->poly_active && s->tool == TOOL_MAG_LASSO && s->nmag_preview > 0 && s->nlasso >= 2) ? s->nlasso - 1 : s->nlasso;
		for (int i = 1; i < draw_n; i++) {
			double sx0, sy0, sx1, sy1;
			app_doc_to_scr(a, s->lasso[2 * i - 2], s->lasso[2 * i - 1], &sx0, &sy0);
			app_doc_to_scr(a, s->lasso[2 * i], s->lasso[2 * i + 1], &sx1, &sy1);
			ants_line(a, (float)sx0, (float)sy0, (float)sx1, (float)sy1);
		}
		if (s->poly_active && s->tool == TOOL_MAG_LASSO) {
			if (s->nmag_preview > 0 && draw_n >= 1) {
				double px0, py0;
				app_doc_to_scr(a, s->lasso[2 * (draw_n - 1)], s->lasso[2 * (draw_n - 1) + 1], &px0, &py0);
				for (int k = 0; k < s->nmag_preview; k++) {
					double px1, py1;
					app_doc_to_scr(a, s->mag_preview[k * 2], s->mag_preview[k * 2 + 1], &px1, &py1);
					draw_line(&a->ui.fb, (float)px0, (float)py0, (float)px1, (float)py1, 1.5f, a->ui.t.accent);
					px0 = px1; py0 = py1;
				}
			}
			/* Draw fastening anchor dots & close-loop indicator */
			for (int i = 0; i < draw_n; i += imax(1, draw_n / 40)) {
				double ax, ay;
				app_doc_to_scr(a, s->lasso[2 * i], s->lasso[2 * i + 1], &ax, &ay);
				fill_circle(&a->ui.fb, (float)ax, (float)ay, (float)S(&a->ui, 2), rgb(255, 255, 255));
				stroke_circle(&a->ui.fb, (float)ax, (float)ay, (float)S(&a->ui, 2), 1.0f, rgb(20, 20, 24));
			}
			if (s->nlasso >= 3) {
				double fx, fy;
				app_doc_to_scr(a, s->lasso[0], s->lasso[1], &fx, &fy);
				if (hypot(fx - a->ui.mx, fy - a->ui.my) <= S(&a->ui, 12))
					stroke_circle(&a->ui.fb, (float)fx, (float)fy, (float)S(&a->ui, 6), 1.5f, a->ui.t.accent);
			}
		}
	}
	if (s->tool == TOOL_MAG_LASSO && app_canvas_hover(a, a->ui.mx, a->ui.my)) {
		float mr = (float)(s->mag_width * a->zoom);
		if (mr >= 3.0f && mr <= 200.0f) {
			stroke_circle(&a->ui.fb, (float)a->ui.mx + 0.5f, (float)a->ui.my + 0.5f, mr, 1.0f, rgba(255, 255, 255, 170));
			stroke_circle(&a->ui.fb, (float)a->ui.mx + 0.5f, (float)a->ui.my + 0.5f, mr + 1.0f, 1.0f, rgba(0, 0, 0, 120));
		}
	}
}

static void brush_cursor(App *a) {
	Session *s = &a->s;
	Fb *fb = &a->ui.fb;
	BrushSettings *b = session_brush(s);
	bool painting_tool = b && !a->space && a->gesture != GESTURE_PAN && !(a->ui.mods & KMOD_ALT && !tool_is_eraser(s->tool));
	if (!painting_tool || !app_canvas_hover(a, a->ui.mx, a->ui.my)) return;
	/* PhotoCraft cursor_outline: black 160 outside, white 235 inside */
	float r = (float)(b->size * a->zoom * 0.5);
	float cx = (float)a->ui.mx + 0.5f, cy = (float)a->ui.my + 0.5f;
	if (b->aliased && b->size <= 1.5f && a->zoom >= 4) { /* pencil: the pixel square */
		double dx, dy;
		app_scr_to_doc(a, a->ui.mx + 0.5, a->ui.my + 0.5, &dx, &dy);
		dx = floor(dx); dy = floor(dy);
		if (view_is_rot(a)) {
			double qx[4], qy[4];
			app_doc_to_scr(a, dx, dy, &qx[0], &qy[0]);
			app_doc_to_scr(a, dx + 1, dy, &qx[1], &qy[1]);
			app_doc_to_scr(a, dx + 1, dy + 1, &qx[2], &qy[2]);
			app_doc_to_scr(a, dx, dy + 1, &qx[3], &qy[3]);
			for (int i = 0; i < 4; i++)
				draw_line(fb, (float)qx[i], (float)qy[i], (float)qx[(i + 1) & 3], (float)qy[(i + 1) & 3], 1, rgba(0, 0, 0, 160));
		} else {
			Rect pr = rect_make((int)app_to_scr_x(a, dx), (int)app_to_scr_y(a, dy), (int)app_to_scr_x(a, dx + 1), (int)app_to_scr_y(a, dy + 1));
			stroke_rrect(fb, pr, 0, 1, rgba(0, 0, 0, 160));
		}
	}
	float dr = fmaxf(r, 3.0f);
	if (a->gpu_canvas_active) {
		PlatGpuOverlay ov = { cx, cy, dr, 235.0f / 255.0f, 160.0f / 255.0f, 1.0f, 0, 0 };
		plat_present_add_overlay(&ov);
		if (s->tool == TOOL_FEATHER_ERASER && b->feather > 0.0f) {
			float ro = (float)((b->size * 0.5 + b->feather) * a->zoom);
			if (ro >= r + 3.0f && ro < 4000.0f) {
				PlatGpuOverlay ov2 = { cx, cy, ro, 130.0f / 255.0f, 90.0f / 255.0f, 1.0f, 0, 0 };
				plat_present_add_overlay(&ov2);
			}
		}
		if (r < 6) {
			float k = 6 * a->ui.sc;
			PlatGpuOverlay l1 = { cx - k, cy, cx + k, cy, 1.0f, 0, rgba(0, 0, 0, 200), 1 };
			PlatGpuOverlay l2 = { cx, cy - k, cx, cy + k, 1.0f, 0, rgba(0, 0, 0, 200), 1 };
			PlatGpuOverlay l3 = { cx - k + 1, cy + 1, cx + k + 1, cy + 1, 1.0f, 0, rgba(255, 255, 255, 160), 1 };
			plat_present_add_overlay(&l1); plat_present_add_overlay(&l2); plat_present_add_overlay(&l3);
		}
		return;
	}
	stroke_circle(fb, cx, cy, dr + 0.5f, 1.0f, rgba(0, 0, 0, 160));
	stroke_circle(fb, cx, cy, dr - 0.5f, 1.0f, rgba(255, 255, 255, 235));
	if (s->tool == TOOL_FEATHER_ERASER && b->feather > 0.0f) {
		float ro = (float)((b->size * 0.5 + b->feather) * a->zoom);
		if (ro >= r + 3.0f && ro < 4000.0f) {
			stroke_circle(fb, cx, cy, ro + 0.5f, 1.0f, rgba(0, 0, 0, 90));
			stroke_circle(fb, cx, cy, ro - 0.5f, 1.0f, rgba(255, 255, 255, 130));
		}
	}
	if (r < 6) { /* small tips also get a crosshair */
		float k = 6 * a->ui.sc;
		draw_line(fb, cx - k, cy, cx + k, cy, 1, rgba(0, 0, 0, 200));
		draw_line(fb, cx, cy - k, cx, cy + k, 1, rgba(0, 0, 0, 200));
		draw_line(fb, cx - k + 1, cy + 1, cx + k + 1, cy + 1, 1, rgba(255, 255, 255, 160));
	}
	g_hide_cursor = true;
}

static void draw_pixel_grid(App *a) {
	if (!a->s.doc || !a->show_pixel_grid || !a->show_extras || a->zoom < 8.0 || view_is_rot(a)) return;
	const Document *d = a->s.doc;
	Rect cr = rect_isect(a->canvas_r, rect_make(0, 0, a->ui.fb.w, a->ui.fb.h));
	if (rect_is_empty(cr)) return;
	int dx0 = imax(0, (int)floor(app_to_doc_x(a, cr.x0)));
	int dx1 = imin(d->w, (int)ceil(app_to_doc_x(a, cr.x1)));
	int dy0 = imax(0, (int)floor(app_to_doc_y(a, cr.y0)));
	int dy1 = imin(d->h, (int)ceil(app_to_doc_y(a, cr.y1)));
	if (dx0 >= dx1 || dy0 >= dy1) return;
	int sx0 = imax(cr.x0, (int)floor(app_to_scr_x(a, dx0)));
	int sx1 = imin(cr.x1, (int)floor(app_to_scr_x(a, dx1)));
	int sy0 = imax(cr.y0, (int)floor(app_to_scr_y(a, dy0)));
	int sy1 = imin(cr.y1, (int)floor(app_to_scr_y(a, dy1)));
	int alpha = iclamp((int)(48 + (a->zoom - 5.0) * 14.0), 48, 92);
	Color col = rgba(128, 128, 128, alpha);
	for (int dx = dx0; dx <= dx1; dx++) {
		int sx = (int)floor(app_to_scr_x(a, dx));
		if (sx >= cr.x0 && sx < cr.x1) fill_rect(&a->ui.fb, rect_make(sx, sy0, sx + 1, sy1), col);
	}
	for (int dy = dy0; dy <= dy1; dy++) {
		int sy = (int)floor(app_to_scr_y(a, dy));
		if (sy >= cr.y0 && sy < cr.y1) fill_rect(&a->ui.fb, rect_make(sx0, sy, sx1, sy + 1), col);
	}
}

void app_draw_overlays(App *a) {
	PC_ZONE_BEGIN("canvas.overlays", CAT_UI);
	Session *s = &a->s;
	Fb *fb = &a->ui.fb;
	fb_set_clip(fb, a->canvas_r);
	{ PC_ZONE_BEGIN("overlays.grid", CAT_UI); draw_pixel_grid(a); PC_ZONE_END(); }
	{ PC_ZONE_BEGIN("overlays.sel", CAT_UI); selection_previews(a); PC_ZONE_END(); }
	if (s->dragging && s->drag_tool == TOOL_GRADIENT) {
		double x0, y0, x1, y1;
		app_doc_to_scr(a, s->ax, s->ay, &x0, &y0);
		app_doc_to_scr(a, s->px, s->py, &x1, &y1);
		draw_line(fb, (float)x0, (float)y0, (float)x1, (float)y1, 3.0f * a->ui.sc, rgba(0, 0, 0, 160));
		draw_line(fb, (float)x0, (float)y0, (float)x1, (float)y1, 1.2f * a->ui.sc, rgb(255, 255, 255));
		fill_circle(fb, (float)x0, (float)y0, 3.5f * a->ui.sc, rgb(255, 255, 255));
		fill_circle(fb, (float)x1, (float)y1, 3.5f * a->ui.sc, rgb(255, 255, 255));
	}
	{ PC_ZONE_BEGIN("overlays.extra", CAT_UI); app_extra_overlays(a); PC_ZONE_END(); }
	g_hide_cursor = false;
	{ PC_ZONE_BEGIN("overlays.brush", CAT_UI); brush_cursor(a); PC_ZONE_END(); }
	fb_reset_clip(fb);
	PC_ZONE_END();
}
