/* The canvas view: composite cache -> screen, selection outline, tool overlays.
 *
 * The view is kept in a persistent buffer (a->cbuf, the canvas without overlays). A frame redraws
 * it whole only when the view changed (zoom, pan, size, document, theme); otherwise only the
 * screen rect of what the compositor changed. Measured before: the whole canvas on every pointer
 * move, 5.5 ms per frame. `--verify-canvas` redraws whole as well and counts differing pixels
 * (docs/RULES.md 5.3: a narrowed invalidation is checked against the full one). */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include "trace/trace.h"

static bool g_hide_cursor;
bool app_cursor_hidden(void) { return g_hide_cursor; }

/* ---------------- selection outline ---------------- */

static void rebuild_selmask(App *a) {
	Document *d = a->s.doc;
	if (a->selw != d->w || a->selh != d->h) {
		xfree(a->selmask);
		a->selmask = xmalloc((size_t)d->w * d->h);
		a->selw = d->w;
		a->selh = d->h;
	}
	memset(a->selmask, 0, (size_t)d->w * d->h);
	if (!d->has_selection) return;
	const Surface *s = &d->selection;
	for (int i = 0; i < s->cap; i++) {
		const TileSlot *e = &s->slots[i];
		if (!e->t) continue;
		Rect r = rect_isect(tile_rect(e->x, e->y), doc_bounds(d));
		const uint8_t *data = tile_pin(e->t);
		for (int y = r.y0; y < r.y1; y++) {
			const uint8_t *src = data + (size_t)(y & 255) * TILE_SIZE + (r.x0 & 255);
			uint8_t *dst = a->selmask + (size_t)y * d->w + r.x0;
			for (int x = r.x0; x < r.x1; x++) *dst++ = *src++ >= 128;
		}
		tile_unpin(e->t);
	}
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

static inline uint32_t over_checker(uint32_t r, uint32_t g, uint32_t b, uint32_t a, uint32_t chk) {
	uint32_t ia = 255 - a, k = (chk * ia + 127) / 255;
	r += k; g += k; b += k;
	return 0xFF000000u | ((r > 255 ? 255 : r) << 16) | ((g > 255 ? 255 : g) << 8) | (b > 255 ? 255 : b);
}

static void canvas_band(void *ctx, int band) {
	CanvasJob *j = ctx;
	App *a = j->a;
	CompCache *c = &a->s.cache;
	uint32_t bg = a->ui.t.canvas | 0xFF000000u;
	int w = rect_w(j->cr);
	int ry0 = j->reg.y0 + band * BAND, ry1 = imin(ry0 + BAND, j->reg.y1);
	int c0 = j->reg.x0 - j->cr.x0, c1 = j->reg.x1 - j->cr.x0;
	const uint8_t *L = c->lvl[j->level];
	int lw = c->lw[j->level];
	for (int sy = ry0; sy < ry1; sy++) {
		int r = sy - j->cr.y0;
		uint32_t *row = j->out + (size_t)r * w;
		int iy = j->iy[r];
		if (iy < 0) { for (int i = c0; i < c1; i++) row[i] = bg; continue; }
		uint32_t cyp = j->cy[r];
		if (j->nearest) {
			const uint8_t *src = L + (size_t)iy * lw * 4;
			for (int i = c0; i < c1; i++) {
				int ix = j->ix[i];
				if (ix < 0) { row[i] = bg; continue; }
				const uint8_t *p = src + (size_t)ix * 4;
				row[i] = over_checker(p[0], p[1], p[2], p[3], (j->cx[i] ^ cyp) ? 204 : 255);
			}
			continue;
		}
		const uint8_t *t0 = L + (size_t)j->y0[r] * lw * 4, *t1 = L + (size_t)j->y1[r] * lw * 4;
		uint32_t fy = (uint32_t)j->fy[r], gy = 256 - fy;
		for (int i = c0; i < c1; i++) {
			if (j->ix[i] < 0) { row[i] = bg; continue; }
			const uint8_t *p00 = t0 + j->x0[i] * 4, *p10 = t0 + j->x1[i] * 4, *p01 = t1 + j->x0[i] * 4, *p11 = t1 + j->x1[i] * 4;
			uint32_t fx = (uint32_t)j->fx[i], gx = 256 - fx, v[4];
			for (int k = 0; k < 4; k++) {
				uint32_t top = p00[k] * gx + p10[k] * fx, bot = p01[k] * gx + p11[k] * fx;
				v[k] = (top * gy + bot * fy + 32768) >> 16;
			}
			row[i] = over_checker(v[0], v[1], v[2], v[3], (j->cx[i] ^ cyp) ? 204 : 255);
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

static void rebuild_ants(App *a, const CanvasJob *j) {
	PC_ZONE_BEGIN("canvas.ants_rebuild", CAT_UI);
	Document *d = a->s.doc;
	a->nants = 0;
	if (d->has_selection && a->selmask) {
		Rect sb = rect_isect(surface_tile_bounds(&d->selection), doc_bounds(d));
		Rect sr = rect_make((int)floor(app_to_scr_x(a, sb.x0)) - 1, (int)floor(app_to_scr_y(a, sb.y0)) - 1,
			(int)ceil(app_to_scr_x(a, sb.x1)) + 2, (int)ceil(app_to_scr_y(a, sb.y1)) + 2);
		sr = rect_isect(sr, j->cr);
		const uint8_t *m = a->selmask;
		int w = rect_w(j->cr), h = rect_h(j->cr);
		for (int sy = sr.y0; sy < sr.y1; sy++) {
			int r = sy - j->cr.y0, iy = j->iy[r];
			int iyn = r + 1 < h ? j->iy[r + 1] : -1, iyp = r > 0 ? j->iy[r - 1] : -1;
			for (int sx = sr.x0; sx < sr.x1; sx++) {
				int c = sx - j->cr.x0, ix = j->ix[c];
				if (iy < 0 || ix < 0) continue;
				bool in = m[(size_t)iy * d->w + ix];
				int ixr = c + 1 < w ? j->ix[c + 1] : -1, ixl = c > 0 ? j->ix[c - 1] : -1;
				bool edge = false;
				if (ixr != ix) edge = ixr < 0 ? in : m[(size_t)iy * d->w + ixr] != in;
				if (!edge && iyn != iy) edge = iyn < 0 ? in : m[(size_t)iyn * d->w + ix] != in;
				if (!edge && in && (ixl < 0 || iyp < 0)) edge = true; /* the document edge closes the outline */
				if (edge) ants_add(a, sx, sy);
			}
		}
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
	return a->cbuf && v->zoom == a->zoom && v->panx == a->panx && v->pany == a->pany && !memcmp(&v->cr, &cr, sizeof cr) &&
		v->doc_id == a->s.doc->id && v->dw == a->s.doc->w && v->dh == a->s.doc->h && v->lvl0 == a->s.cache.lvl[0] &&
		v->bg == a->ui.t.canvas && v->sc == a->ui.sc;
}

static void remember_view(App *a, Rect cr) {
	CanvasView *v = &a->cview;
	v->zoom = a->zoom; v->panx = a->panx; v->pany = a->pany; v->cr = cr;
	v->doc_id = a->s.doc->id; v->dw = a->s.doc->w; v->dh = a->s.doc->h;
	v->lvl0 = a->s.cache.lvl[0]; v->bg = a->ui.t.canvas; v->sc = a->ui.sc;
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

void app_render_canvas(App *a) {
	Document *d = a->s.doc;
	Fb *fb = &a->ui.fb;
	Rect cr = rect_isect(a->canvas_r, rect_make(0, 0, fb->w, fb->h));
	if (rect_is_empty(cr)) return;
	PC_ZONE_BEGIN("canvas.render", CAT_UI);
	int w = rect_w(cr), h = rect_h(cr);
	Rect vis = rect_make((int)floor(app_to_doc_x(a, cr.x0)), (int)floor(app_to_doc_y(a, cr.y0)),
		(int)ceil(app_to_doc_x(a, cr.x1)) + 1, (int)ceil(app_to_doc_y(a, cr.y1)) + 1);
	cache_count_visible(&a->s.cache, vis);
	Rect changed = cache_update(&a->s.cache, d);
	bool full = !same_view(a, cr);
	if (full && (a->cbw != w || a->cbh != h || !a->cbuf)) {
		xfree(a->cbuf);
		a->cbuf = xmalloc((size_t)w * h * 4);
		a->cbw = w;
		a->cbh = h;
	}
	CanvasJob j = { a, cr, cr, a->cbuf };
	int *ints = xmalloc(sizeof(int) * (size_t)(w * 4 + h * 4));
	j.ix = ints; j.x0 = ints + w; j.x1 = ints + 2 * w; j.fx = ints + 3 * w;
	j.iy = ints + 4 * w; j.y0 = j.iy + h; j.y1 = j.iy + 2 * h; j.fy = j.iy + 3 * h;
	uint8_t *par = xmalloc((size_t)w + h);
	j.cx = par; j.cy = par + w;
	j.level = a->zoom < 1.0 ? iclamp((int)floor(log2(1.0 / a->zoom)), 0, a->s.cache.levels - 1) : 0;
	j.nearest = a->zoom >= 1.0;
	build_tables(&j);
	if (full) {
		j.reg = cr;
		PC_COUNT(C_CANVAS_FULL, 1);
	} else if (!rect_is_empty(changed)) {
		Rect sr = rect_make((int)floor(app_to_scr_x(a, changed.x0)) - 3, (int)floor(app_to_scr_y(a, changed.y0)) - 3,
			(int)ceil(app_to_scr_x(a, changed.x1)) + 3, (int)ceil(app_to_scr_y(a, changed.y1)) + 3);
		j.reg = rect_isect(sr, cr);
		PC_COUNT(C_CANVAS_PARTIAL, 1);
	} else {
		j.reg = rect_make(0, 0, 0, 0);
	}
	PC_ZONE_BEGIN_ID(px, "canvas.pixels", CAT_UI);
	run_bands(&j);
	PC_ZONE_END_ID(px);
	PC_COUNT(C_CANVAS_PIXELS, (int64_t)rect_w(j.reg) * rect_h(j.reg));
	if (full) remember_view(a, cr);
	if (a->verify_canvas && !full) verify(a, &j);
	if (a->s.sel_changed) {
		rebuild_selmask(a);
		a->s.sel_changed = false;
		a->ants_valid = false;
	}
	if (full) a->ants_valid = false;
	if (!a->ants_valid) rebuild_ants(a, &j);
	/* the view buffer onto the frame, then the outline */
	GdiFlush();
	PC_ZONE_BEGIN_ID(cp, "canvas.copy", CAT_UI);
	for (int y = 0; y < h; y++) memcpy(fb->px + (size_t)(cr.y0 + y) * fb->w + cr.x0, a->cbuf + (size_t)y * w, (size_t)w * 4);
	PC_ZONE_END_ID(cp);
	draw_ants(a);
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
	if (s->dragging && (s->drag_tool == TOOL_RECT_MARQUEE || s->drag_tool == TOOL_ELLIPSE_MARQUEE)) {
		float x0 = (float)app_to_scr_x(a, fmin(s->ax, s->px)), y0 = (float)app_to_scr_y(a, fmin(s->ay, s->py));
		float x1 = (float)app_to_scr_x(a, fmax(s->ax, s->px)), y1 = (float)app_to_scr_y(a, fmax(s->ay, s->py));
		if (s->drag_tool == TOOL_RECT_MARQUEE) {
			ants_line(a, x0, y0, x1, y0); ants_line(a, x1, y0, x1, y1);
			ants_line(a, x1, y1, x0, y1); ants_line(a, x0, y1, x0, y0);
		} else {
			float cx = (x0 + x1) / 2, cy = (y0 + y1) / 2, rx = (x1 - x0) / 2, ry = (y1 - y0) / 2;
			int n = 96;
			for (int i = 0; i < n; i++) {
				float t0 = 6.2831853f * i / n, t1 = 6.2831853f * (i + 1) / n;
				ants_line(a, cx + rx * cosf(t0), cy + ry * sinf(t0), cx + rx * cosf(t1), cy + ry * sinf(t1));
			}
		}
	}
	if ((s->dragging && s->drag_tool == TOOL_LASSO) || s->poly_active) {
		for (int i = 1; i < s->nlasso; i++)
			ants_line(a, (float)app_to_scr_x(a, s->lasso[2 * i - 2]), (float)app_to_scr_y(a, s->lasso[2 * i - 1]),
				(float)app_to_scr_x(a, s->lasso[2 * i]), (float)app_to_scr_y(a, s->lasso[2 * i + 1]));
	}
}

static void brush_cursor(App *a) {
	Session *s = &a->s;
	Fb *fb = &a->ui.fb;
	BrushSettings *b = session_brush(s);
	bool painting_tool = b && !a->space && !a->hand_drag && !(a->ui.mods & KMOD_ALT && s->tool != TOOL_ERASER);
	if (!painting_tool || !rect_contains(a->canvas_r, a->ui.mx, a->ui.my) || ui_popup_open(&a->ui) || a->dialog) return;
	/* PhotoCraft cursor_outline: black 160 outside, white 235 inside */
	float r = (float)(b->size * a->zoom * 0.5);
	float cx = (float)a->ui.mx + 0.5f, cy = (float)a->ui.my + 0.5f;
	if (b->aliased && b->size <= 1.5f && a->zoom >= 4) { /* pencil: the pixel square */
		double dx = floor(app_to_doc_x(a, a->ui.mx + 0.5)), dy = floor(app_to_doc_y(a, a->ui.my + 0.5));
		Rect pr = rect_make((int)app_to_scr_x(a, dx), (int)app_to_scr_y(a, dy), (int)app_to_scr_x(a, dx + 1), (int)app_to_scr_y(a, dy + 1));
		stroke_rrect(fb, pr, 0, 1, rgba(0, 0, 0, 160));
	}
	if (r >= 3) {
		stroke_circle(fb, cx, cy, r + 0.5f, 1.0f, rgba(0, 0, 0, 160));
		stroke_circle(fb, cx, cy, r - 0.5f, 1.0f, rgba(255, 255, 255, 235));
	}
	if (r < 6) { /* small tips also get a crosshair */
		float k = 6 * a->ui.sc;
		draw_line(fb, cx - k, cy, cx + k, cy, 1, rgba(0, 0, 0, 200));
		draw_line(fb, cx, cy - k, cx, cy + k, 1, rgba(0, 0, 0, 200));
		draw_line(fb, cx - k + 1, cy + 1, cx + k + 1, cy + 1, 1, rgba(255, 255, 255, 160));
	}
	g_hide_cursor = true;
}

void app_draw_overlays(App *a) {
	PC_ZONE_BEGIN("canvas.overlays", CAT_UI);
	Session *s = &a->s;
	Fb *fb = &a->ui.fb;
	fb_set_clip(fb, a->canvas_r);
	selection_previews(a);
	if (s->dragging && s->drag_tool == TOOL_GRADIENT) {
		float x0 = (float)app_to_scr_x(a, s->ax), y0 = (float)app_to_scr_y(a, s->ay);
		float x1 = (float)app_to_scr_x(a, s->px), y1 = (float)app_to_scr_y(a, s->py);
		draw_line(fb, x0, y0, x1, y1, 3.0f * a->ui.sc, rgba(0, 0, 0, 160));
		draw_line(fb, x0, y0, x1, y1, 1.2f * a->ui.sc, rgb(255, 255, 255));
		fill_circle(fb, x0, y0, 3.5f * a->ui.sc, rgb(255, 255, 255));
		fill_circle(fb, x1, y1, 3.5f * a->ui.sc, rgb(255, 255, 255));
	}
	app_extra_overlays(a);
	g_hide_cursor = false;
	brush_cursor(a);
	fb_reset_clip(fb);
	PC_ZONE_END();
}
