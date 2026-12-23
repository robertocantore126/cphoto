/* A stroke of the Paint mode's brushes (engine_media.h).
 *
 * The layer is read into float, premultiplied cells when a dab first reaches them, so the colour a brush picks up and
 * drags along never goes through the layer's 8-bit samples. Each dab works on the cells; what it changed goes to the
 * layer, through the selection and Lock Transparency, both against the layer as it was before the stroke. */
#define PC_MEM_TAG MEM_STROKE
#include "engine_media.h"
#include "trace/trace.h"
#include <math.h>
#include <string.h>

enum { CELL = 64 };

typedef struct MediaStroke {
	SaiStroke st;
	Session *s;
	Surface pre;          /* the layer before the stroke (shares tiles) */
	const Surface *sel;
	bool lock_alpha;
	Rect clip;            /* the document */
	int cw;
	int ncells;
	float **cells;        /* CELL x CELL premultiplied RGBA, then how wet each pixel is; NULL: not reached yet */
	float fringe, tint[3];/* the color that gathers along the edge */
	Rect bounds;          /* everything changed so far */
	float *dab, *out;     /* the pixels under a dab; what of them goes to the layer */
	size_t dab_cap, out_cap;
} MediaStroke;

void engine_media_init(Session *s) {
	for (int i = 0; i < MEDIA_COUNT; i++) {
		const SaiParams *p = &media_brush(i)->p;
		BrushSettings *b = &s->media_brush[i];
		brush_default(b);
		b->size = p->size;
		b->hardness = p->hardness;
		b->opacity = p->density;
		b->pressure_size = p->pressure_size || p->pressure_density;
	}
}

static float *grow(float **buf, size_t *cap, size_t n) {
	if (n > *cap) {
		xfree(*buf);
		*cap = n + n / 2;
		*buf = xmalloc(*cap * sizeof(float));
	}
	return *buf;
}

static float *cell_get(MediaStroke *m, int cx, int cy) {
	float **slot = &m->cells[(size_t)cy * m->cw + cx];
	if (*slot) return *slot;
	float *w = *slot = xmalloc((size_t)CELL * CELL * 5 * sizeof(float));
	memset(w + CELL * CELL * 4, 0, (size_t)CELL * CELL * sizeof(float));
	surface_read_rgba_region(&m->pre, rect_xywh(cx * CELL, cy * CELL, CELL, CELL), w);
	for (int k = 0; k < CELL * CELL; k++, w += 4) { w[0] *= w[3]; w[1] *= w[3]; w[2] *= w[3]; }
	return *slot;
}

/* Between the cells and buf, which holds box; over r. */
static void cells_copy(MediaStroke *m, Rect r, float *buf, Rect box, bool to_cells) {
	for (int y = r.y0; y < r.y1; y++) {
		for (int x = r.x0; x < r.x1;) {
			int ox = x % CELL, run = imin(CELL - ox, r.x1 - x);
			float *c = cell_get(m, x / CELL, y / CELL) + ((size_t)(y % CELL) * CELL + ox) * 4;
			float *b = buf + ((size_t)(y - box.y0) * rect_w(box) + (x - box.x0)) * 4;
			memcpy(to_cells ? c : b, to_cells ? b : c, (size_t)run * 4 * sizeof(float));
			x += run;
		}
	}
}

/* o, a painted pixel, premultiplied -> straight in q; g: the pixel before the stroke, straight; k: how much is selected. */
static void put_px(const MediaStroke *m, const float *o, const float *g, float k, float *q) {
	float a = fclamp(o[3], 0.0f, 1.0f), c[3] = { 0, 0, 0 };
	if (a > 1e-6f) for (int i = 0; i < 3; i++) c[i] = fclamp(o[i] / a, 0.0f, 1.0f);
	if (m->lock_alpha) a = g[3];
	if (k < 1.0f) {
		float a1 = g[3] + (a - g[3]) * k;
		for (int i = 0; i < 3; i++) c[i] = a1 > 1e-6f ? (g[i] * g[3] * (1 - k) + c[i] * a * k) / a1 : 0.0f;
		a = a1;
	}
	q[0] = c[0]; q[1] = c[1]; q[2] = c[2]; q[3] = a;
}

/* The dab's coverage, box r, joins what the stroke has wetted; buf, which holds box, then shows the pigment that
 * gathers where the wet area ends: there the wetness is low, and it rises as soon as the brush goes further. */
static void fringe(MediaStroke *m, Rect r, float *buf, Rect box) {
	const float full = fmax2(m->st.p.density, 0.05f);
	for (int y = r.y0; y < r.y1; y++) {
		const float *v = m->st.mask + (size_t)(y - r.y0) * rect_w(r);
		float *o = buf + ((size_t)(y - box.y0) * rect_w(box) + (r.x0 - box.x0)) * 4;
		for (int x = r.x0; x < r.x1; x++, v++, o += 4) {
			float *wet = cell_get(m, x / CELL, y / CELL) + CELL * CELL * 4 + (y % CELL) * CELL + x % CELL;
			if (*v > 0) *wet += (1 - *wet) * *v;
			float t = fclamp(1 - fabsf(*wet / full - 0.32f) / 0.32f, 0.0f, 1.0f), k = m->fringe * t * t * (3 - 2 * t);
			for (int i = 0; i < 3; i++) o[i] *= 1 - k * (1 - m->tint[i]);
		}
	}
}

static void layer_put(MediaStroke *m, const float *buf, Rect box, Rect r) {
	size_t n = (size_t)rect_w(r) * rect_h(r);
	bool held = m->sel || m->lock_alpha;
	float *q = grow(&m->out, &m->out_cap, n * 9), *g = q + n * 4, *k = g + n * 4;
	if (held) surface_read_rgba_region(&m->pre, r, g);
	if (m->sel) surface_read_mask_region(m->sel, r, k);
	static const float NONE[4];
	size_t at = 0;
	for (int y = r.y0; y < r.y1; y++) {
		const float *o = buf + ((size_t)(y - box.y0) * rect_w(box) + (r.x0 - box.x0)) * 4;
		for (int x = r.x0; x < r.x1; x++, o += 4, at++) put_px(m, o, held ? g + at * 4 : NONE, m->sel ? k[at] : 1.0f, q + at * 4);
	}
	surface_write_rgba_region(&doc_active_mut(m->s->doc)->pixels, r, q);
}

static void place_dab(void *user, double x, double y, float pressure) {
	MediaStroke *m = user;
	Rect r = rect_isect(sai_dab_reach(&m->st, x, y, pressure), m->clip);
	if (rect_is_empty(r)) return;
	SaiRegion rg = { r.x0, r.y0, rect_w(r), rect_h(r), grow(&m->dab, &m->dab_cap, (size_t)rect_w(r) * rect_h(r) * 4) };
	cells_copy(m, r, rg.data, r, false);
	Rect d = sai_stroke_dab(&m->st, x, y, pressure, &rg);
	if (rect_is_empty(d)) return;
	PC_COUNT(C_DABS, 1);
	cells_copy(m, d, rg.data, r, true);
	if (m->fringe > 0) fringe(m, d, rg.data, r);
	layer_put(m, rg.data, r, d);
	m->bounds = rect_union(m->bounds, d);
	session_invalidate(m->s, d);
}

static void stroke_free(Session *s) {
	MediaStroke *m = s->media_stroke;
	for (int i = 0; i < m->ncells; i++) xfree(m->cells[i]);
	xfree(m->cells);
	xfree(m->dab);
	xfree(m->out);
	sai_stroke_end(&m->st);
	surface_free(&m->pre);
	xfree(m);
	s->media_stroke = NULL;
}

bool engine_media_down(Session *s, double x, double y, float pressure, int mods) {
	if (s->tool != TOOL_MEDIA) return false;
	const MediaBrush *br = media_brush(s->media);
	if (mods & KMOD_ALT) return false; /* the eyedropper, as with every brush */
	if (!session_can_edit_pixels(s, br->name)) return true;
	Document *d = s->doc;
	Layer *l = doc_active_mut(d);
	if (session_paints_mask(s, l)) {
		session_status(s, "Pencils and watercolors paint the layer, not its mask: click the layer's picture first", NULL);
		return true;
	}
	engine_bake_offset(d, l);
	const BrushSettings *b = &s->media_brush[s->media];
	SaiParams p = br->p;
	p.size = b->size;
	p.density = b->opacity;
	if (!b->pressure_size) p.pressure_size = p.pressure_density = false;
	else if (!p.pressure_size && !p.pressure_density) p.pressure_size = p.pressure_density = true;
	for (int i = 0; i < 3; i++) p.color[i] = fclamp(s->fg[i], 0.0f, 1.0f);
	p.form = media_paper(br->form);
	p.texture = media_paper(br->texture);
	MediaStroke *m = s->media_stroke = xcalloc(1, sizeof *m);
	m->s = s;
	m->fringe = br->fringe;
	memcpy(m->tint, p.color, sizeof m->tint);
	sai_stroke_begin(&m->st, &p);
	surface_clone(&m->pre, &l->pixels);
	m->clip = doc_bounds(d);
	m->sel = d->has_selection ? &d->selection : NULL;
	m->lock_alpha = doc_layer_alpha_locked(d, d->active);
	m->cw = (d->w + CELL - 1) / CELL;
	m->ncells = m->cw * ((d->h + CELL - 1) / CELL);
	m->cells = xcalloc((size_t)m->ncells, sizeof *m->cells);
	s->dragging = true;
	s->drag_tool = TOOL_MEDIA;
	sai_stroke_walk(&m->st, x, y, fclamp(pressure, 0.0f, 1.0f), place_dab, m);
	return true;
}

void engine_media_move(Session *s, double x, double y, float pressure) {
	MediaStroke *m = s->media_stroke;
	if (m && s->doc) sai_stroke_walk(&m->st, x, y, fclamp(pressure, 0.0f, 1.0f), place_dab, m);
}

void engine_media_up(Session *s) {
	MediaStroke *m = s->media_stroke;
	if (!m || !s->doc) return;
	if (!rect_is_empty(m->bounds)) {
		Layer *l = doc_active_mut(s->doc);
		session_record_fade(s, l, &m->pre, false);
		session_refresh_layer_fx(s, l);
		history_push(s, media_brush(s->media)->name);
	}
	stroke_free(s);
}

void engine_media_cancel(Session *s) {
	MediaStroke *m = s->media_stroke;
	if (!m || !s->doc) return;
	session_invalidate(s, m->bounds);
	surface_assign(&doc_active_mut(s->doc)->pixels, &m->pre);
	stroke_free(s);
}
