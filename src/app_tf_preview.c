/* Free Transform's live preview, as the document composes it.
 *
 * It used to draw a texture between two flattened caches (the layers under and the layers over),
 * laid with Normal: wrong wherever a layer above blends otherwise, is an adjustment, has effects
 * like Bevel & Emboss, or sits in a group (Rob's PSD, 2026-11-15). Now each transformed layer is
 * swapped, while the transform is open, for its transformed pixels, sampled only where the canvas
 * reads them (the pyramid level of the view, compose.c), and the document composes as it always
 * does over the kept backdrop of the layers under them. The layers are put back before the real
 * transform is applied (app_transform_commit) or on cancel. Effects are hidden while it is open. */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include <string.h>

#define TEX_MAX 4096

typedef struct {
	int idx;
	uint8_t *tex;          /* straight RGBA8 of the layer over src (document space), scaled to fit */
	int tw, th;
	Rect src;
	Surface base;          /* what stays where the layer was: nothing, or the unselected rest */
	Surface saved_px, saved_mask;
	bool saved_has_mask, saved_fx_on;
	int sox, soy;
} TfpLayer;

static struct {
	bool on;
	TfpLayer *l;
	int n;
	double quad[4][2];
	Rect last;             /* where the preview drew last */
	bool built;
} g;

/* The layer over its document rect sr into an RGBA8 texture of at most TEX_MAX a side, one source
 * row at a time (a full-canvas layer would not fit as floats). mask: its layer mask, in alpha. */
static void build_tex(TfpLayer *t, const Surface *px, const Layer *mask, int ox, int oy, Rect sr) {
	int sw = imax(1, rect_w(sr)), sh = imax(1, rect_h(sr));
	double k = fmin(1.0, (double)TEX_MAX / imax(sw, sh));
	t->tw = imax(1, (int)lround(sw * k));
	t->th = imax(1, (int)lround(sh * k));
	t->src = sr;
	t->tex = xmalloc((size_t)t->tw * t->th * 4);
	float *row = xmalloc((size_t)sw * 4 * sizeof(float));
	float *mrow = mask ? xmalloc((size_t)sw * sizeof(float)) : NULL;
	for (int y = 0; y < t->th; y++) {
		int sy = sr.y0 + iclamp((int)(((y + 0.5) / t->th) * sh), 0, sh - 1);
		surface_read_rgba_region(px, rect_make(sr.x0 - ox, sy - oy, sr.x1 - ox, sy - oy + 1), row);
		if (mrow) surface_read_mask_region(&mask->mask, rect_make(sr.x0 - ox, sy - oy, sr.x1 - ox, sy - oy + 1), mrow);
		uint8_t *o = t->tex + (size_t)y * t->tw * 4;
		for (int x = 0; x < t->tw; x++, o += 4) {
			int sx = iclamp((int)(((x + 0.5) / t->tw) * sw), 0, sw - 1);
			const float *p = row + (size_t)sx * 4;
			float al = p[3] * (mrow ? mrow[sx] : 1.0f);
			for (int c = 0; c < 3; c++) o[c] = (uint8_t)(fclamp(p[c], 0, 1) * 255.0f + 0.5f);
			o[3] = (uint8_t)(fclamp(al, 0, 1) * 255.0f + 0.5f);
		}
	}
	xfree(mrow);
	xfree(row);
}

/* Bilinear over premultiplied texels at texture position (fx, fy): straight RGBA in out. */
static void tex_sample(const TfpLayer *t, double fx, double fy, float out[4]) {
	int x0 = (int)floor(fx), y0 = (int)floor(fy);
	double ax = fx - x0, ay = fy - y0;
	double ws[4] = { (1 - ax) * (1 - ay), ax * (1 - ay), (1 - ax) * ay, ax * ay };
	int xs[4] = { x0, x0 + 1, x0, x0 + 1 }, ys[4] = { y0, y0, y0 + 1, y0 + 1 };
	double r = 0, gr = 0, b = 0, a = 0;
	for (int i = 0; i < 4; i++) {
		if (xs[i] < 0 || ys[i] < 0 || xs[i] >= t->tw || ys[i] >= t->th) continue;
		const uint8_t *p = t->tex + ((size_t)ys[i] * t->tw + xs[i]) * 4;
		double w = ws[i] * p[3];
		r += p[0] * w; gr += p[1] * w; b += p[2] * w; a += w;
	}
	if (a <= 1e-9) { out[0] = out[1] = out[2] = out[3] = 0; return; }
	out[0] = (float)(r / a / 255.0); out[1] = (float)(gr / a / 255.0); out[2] = (float)(b / a / 255.0);
	out[3] = (float)(a / 255.0);
}

bool tf_preview_begin(App *a, const int *idx, int n, bool use_sel, Rect frame) {
	Session *s = &a->s;
	Document *d = s->doc;
	tf_preview_end(a);
	g.l = xcalloc((size_t)n, sizeof(TfpLayer));
	g.n = n;
	int lo = d->nlayers, hi = -1;
	Rect area = rect_make(0, 0, 0, 0);
	float zero[4] = { 0, 0, 0, 0 };
	for (int i = 0; i < n; i++) {
		TfpLayer *t = &g.l[i];
		Layer *l = &d->layers[idx[i]];
		t->idx = idx[i];
		lo = imin(lo, idx[i]);
		hi = imax(hi, idx[i]);
		const Layer *mask = l->has_mask && l->mask_enabled ? l : NULL;
		if (use_sel && l->kind == LAYER_RASTER) { /* the selected pixels move, the rest stays */
			Surface lifted, rest;
			Surface px;
			surface_clone(&px, &l->pixels);
			if (!px.fmt.alpha) { Surface c; surface_convert_format(&c, &px, pf_make(d->mode, d->depth, true)); surface_free(&px); px = c; }
			/* ox/oy are 0 outside a Move drag, and a transform never opens during one */
			engine_transform_split_selected(&px, &d->selection, &lifted, &rest);
			surface_free(&px);
			build_tex(t, &lifted, NULL, 0, 0, frame);
			surface_free(&lifted);
			t->base = rest;
		} else {
			Rect sr = rect_isect(engine_transform_bounds(d, l), doc_bounds(d));
			if (n > 1 || d->has_selection) { /* the whole layer */
				Rect cb = surface_content_bounds(&l->pixels);
				sr = rect_make(cb.x0 + l->ox, cb.y0 + l->oy, cb.x1 + l->ox, cb.y1 + l->oy);
			}
			build_tex(t, &l->pixels, mask, l->ox, l->oy, rect_is_empty(sr) ? frame : sr);
			surface_init(&t->base, pf_make(d->mode, d->depth, true), zero);
		}
		area = rect_union(area, t->src);
		/* swap the layer for its preview: no offset, mask in the texture, effects hidden */
		t->saved_px = l->pixels;
		t->saved_mask = l->mask;
		t->saved_has_mask = l->has_mask;
		t->sox = l->ox; t->soy = l->oy;
		t->saved_fx_on = l->fx && l->fx->on;
		session_invalidate(s, rect_union(layer_tile_bounds(l), layer_fx_bounds(l)));
		surface_clone(&l->pixels, &t->base);
		l->ox = l->oy = 0;
		l->has_mask = false;
		if (l->fx) l->fx->on = false;
	}
	g.on = true;
	g.built = false;
	g.last = rect_isect(area, doc_bounds(d));
	session_invalidate(s, g.last);
	cache_backdrop_begin_range(&s->cache, d, lo, hi);
	return true;
}

/* Rebuild the preview pixels when the quad moved (or the view's level changed). */
void tf_preview_update(App *a, const double rect[4], const double quad[4][2]) {
	if (!g.on) return;
	Session *s = &a->s;
	Document *d = s->doc;
	CompCache *c = &s->cache;
	bool relevel = c->bd && c->preview_level != c->bd_level;
	if (g.built && !relevel && !memcmp(g.quad, quad, sizeof g.quad)) return;
	if (relevel) { /* zoomed while transforming: keep the backdrop at the new level */
		int lo = d->nlayers, hi = -1;
		for (int i = 0; i < g.n; i++) { lo = imin(lo, g.l[i].idx); hi = imax(hi, g.l[i].idx); }
		cache_backdrop_begin_range(c, d, lo, hi);
	}
	memcpy(g.quad, quad, sizeof g.quad);
	g.built = true;
	Homography h, inv;
	if (!homography_rect_to_quad(rect, quad, &h) || !homography_inverse(&h, &inv)) return;
	double minx = 1e18, miny = 1e18, maxx = -1e18, maxy = -1e18;
	for (int i = 0; i < 4; i++) {
		minx = fmin(minx, quad[i][0]); maxx = fmax(maxx, quad[i][0]);
		miny = fmin(miny, quad[i][1]); maxy = fmax(maxy, quad[i][1]);
	}
	Rect bb = rect_isect(rect_make((int)floor(minx) - 1, (int)floor(miny) - 1, (int)ceil(maxx) + 1, (int)ceil(maxy) + 1), doc_bounds(d));
	int step = (c->bd && c->bd_layer > 0 && c->bd_layer < d->nlayers &&
	            d->layers[c->bd_layer].id == c->bd_id && c->bd_level > 0)
	         ? (1 << c->bd_level) : 1;
	int gx0 = ((bb.x0 + step - 1) / step) * step, gy0 = ((bb.y0 + step - 1) / step) * step;
	int gw = bb.x1 > gx0 ? (bb.x1 - 1 - gx0) / step + 1 : 0, gh = bb.y1 > gy0 ? (bb.y1 - 1 - gy0) / step + 1 : 0;
	double cx = (quad[0][0] + quad[2][0]) * 0.5, cy = (quad[0][1] + quad[2][1]) * 0.5;
	double front = (inv.m[6] * cx + inv.m[7] * cy + inv.m[8]) >= 0.0 ? 1.0 : -1.0;
	float *buf = gw > 0 && gh > 0 ? xmalloc((size_t)gw * gh * 4 * sizeof(float)) : NULL;
	for (int i = 0; i < g.n; i++) {
		TfpLayer *t = &g.l[i];
		Layer *l = &d->layers[t->idx];
		surface_free(&l->pixels);
		surface_clone(&l->pixels, &t->base);
		if (!buf) continue;
		surface_read_rgba_step(&t->base, gx0, gy0, gw, gh, step, buf);
		double sw = fmax(rect_w(t->src), 1), sh = fmax(rect_h(t->src), 1);
		for (int y = 0; y < gh; y++)
			for (int x = 0; x < gw; x++) {
				double dx = gx0 + x * step + 0.5, dy = gy0 + y * step + 0.5;
				if (front * (inv.m[6] * dx + inv.m[7] * dy + inv.m[8]) <= 1e-9) continue;
				double u, v;
				homography_apply(&inv, dx, dy, &u, &v);
				double fx = (u - t->src.x0) / sw * t->tw - 0.5, fy = (v - t->src.y0) / sh * t->th - 0.5;
				if (fx < -1.0 || fy < -1.0 || fx > t->tw || fy > t->th) continue;
				float sp[4], *o = buf + ((size_t)y * gw + x) * 4;
				tex_sample(t, fx, fy, sp);
				if (sp[3] > 0.0f) composite(BLEND_NORMAL, o, sp, 1.0f, o);
			}
		surface_write_rgba_step(&l->pixels, gx0, gy0, gw, gh, step, buf);
	}
	xfree(buf);
	session_invalidate(s, rect_union(g.last, bb));
	g.last = bb;
}

void tf_preview_end(App *a) {
	if (!g.on) { xfree(g.l); g.l = NULL; g.n = 0; return; }
	Session *s = &a->s;
	Document *d = s->doc;
	Rect area = g.last;
	for (int i = 0; i < g.n; i++) {
		TfpLayer *t = &g.l[i];
		if (d && t->idx < d->nlayers) {
			Layer *l = &d->layers[t->idx];
			surface_free(&l->pixels);
			l->pixels = t->saved_px;
			l->mask = t->saved_mask;
			l->has_mask = t->saved_has_mask;
			l->ox = t->sox; l->oy = t->soy;
			if (l->fx) l->fx->on = t->saved_fx_on;
			area = rect_union(area, rect_union(layer_tile_bounds(l), layer_fx_bounds(l)));
		}
		xfree(t->tex);
		surface_free(&t->base);
	}
	xfree(g.l);
	g.l = NULL;
	g.n = 0;
	g.on = false;
	if (d) {
		cache_backdrop_end(&s->cache);
		session_invalidate(s, rect_isect(area, doc_bounds(d)));
	}
}

void tf_preview_swap_saved(App *a, bool to_saved) {
	if (!g.on || !a || !a->s.doc) return;
	Document *d = a->s.doc;
	(void)to_saved;
	for (int i = 0; i < g.n; i++) {
		TfpLayer *t = &g.l[i];
		if (t->idx < 0 || t->idx >= d->nlayers) continue;
		Layer *l = &d->layers[t->idx];
		Surface spx = l->pixels; l->pixels = t->saved_px; t->saved_px = spx;
		Surface sm = l->mask; l->mask = t->saved_mask; t->saved_mask = sm;
		bool hm = l->has_mask; l->has_mask = t->saved_has_mask; t->saved_has_mask = hm;
		int ox = l->ox; l->ox = t->sox; t->sox = ox;
		int oy = l->oy; l->oy = t->soy; t->soy = oy;
		/* the preview hides the effects: a commit must clone them as the layer had them */
		if (l->fx) { bool on = l->fx->on; l->fx->on = t->saved_fx_on; t->saved_fx_on = on; }
	}
}
