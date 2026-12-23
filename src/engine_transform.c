/* Free Transform & Edit > Transform engine operations (TO2). */
#define PC_MEM_TAG MEM_DOC
#include "engine.h"
#include "engine_fx_later.h"
#include "job.h"
#include "psd_fx.h"
#include "trace/trace.h"
#include <stdio.h>
#include <math.h>
#include <string.h>

Rect engine_transform_bounds(const Document *d, const Layer *l) {
	if (!d || !l) return rect_make(0, 0, 0, 0);
	if (l->kind == LAYER_GROUP) {
		Rect gb = rect_make(0, 0, 0, 0);
		for (int k = 0; k < d->nlayers; k++) {
			const Layer *c = d->layers[k];
			if (!doc_is_descendant(d, k, l->id)) continue;
			if (c->kind == LAYER_GROUP) {
				if (c->has_mask) {
					Rect mb = surface_bounds_seen(&c->mask);
					if (!rect_is_empty(mb)) {
						mb = rect_make(mb.x0 + c->ox, mb.y0 + c->oy, mb.x1 + c->ox, mb.y1 + c->oy);
						gb = rect_union(gb, mb);
					}
				}
				continue;
			}
			gb = rect_union(gb, engine_transform_bounds(d, c));
		}
		if (l->has_mask) {
			Rect mb = surface_bounds_seen(&l->mask);
			if (!rect_is_empty(mb)) {
				mb = rect_make(mb.x0 + l->ox, mb.y0 + l->oy, mb.x1 + l->ox, mb.y1 + l->oy);
				if (d->has_selection) mb = rect_isect(mb, sel_bounds(d));
				gb = rect_union(gb, mb);
			}
		}
		return gb;
	}
	bool is_smart = l->kind == LAYER_SMART;
	bool has_px = l->kind == LAYER_RASTER || is_smart || l->kind == LAYER_TEXT || l->kind == LAYER_SHAPE;
	Rect b = l->kind == LAYER_FILL ? engine_fill_transform_bounds(d, l)
	         : has_px              ? surface_bounds_seen(&l->pixels)
	         : l->has_mask         ? surface_bounds_seen(&l->mask)
	                               : rect_make(0, 0, 0, 0);
	if (l->kind != LAYER_FILL && rect_is_empty(b) && l->has_mask) b = surface_bounds_seen(&l->mask);
	if (rect_is_empty(b)) return rect_make(0, 0, 0, 0);
	b = rect_make(b.x0 + l->ox, b.y0 + l->oy, b.x1 + l->ox, b.y1 + l->oy);
	if (d->has_selection && !is_smart) b = rect_isect(b, sel_bounds(d));
	return b;
}

bool engine_transform_can_start(const Session *s, char *err, size_t err_cap) {
	if (!s || !s->doc) {
		if (err && err_cap) snprintf(err, err_cap, "No document open");
		return false;
	}
	const Document *d = s->doc;
	const Layer *l = (d->active >= 0 && d->active < d->nlayers) ? d->layers[d->active] : NULL;
	if (!l) {
		if (err && err_cap) snprintf(err, err_cap, "No active layer");
		return false;
	}
	if (layer_selected_count(d) > 1 || l->kind == LAYER_GROUP) {
		doc_hot_settle(d);
		bool any = false;
		for (int k = 0; k < d->nlayers; k++) {
			if (!layer_in_move_set(d, k)) continue;
			const Layer *m = d->layers[k];
			if (!doc_layer_can(d, k, LOCK_ACT_TRANSFORM, false)) {
				if (err && err_cap) snprintf(err, err_cap, "Group or a selected layer is locked");
				return false;
			}
			if (m->kind == LAYER_GROUP && !m->has_mask) continue;
			Rect cb;
			if (m->kind == LAYER_FILL) cb = engine_fill_transform_bounds(d, m);
			else {
				cb = (m->kind == LAYER_ADJUSTMENT || m->kind == LAYER_GROUP)
				     ? (m->has_mask ? surface_bounds_seen(&m->mask) : rect_make(0, 0, 0, 0))
				     : surface_bounds_seen(&m->pixels);
				if (rect_is_empty(cb) && m->has_mask) cb = surface_bounds_seen(&m->mask);
			}
			if (!rect_is_empty(cb)) any = true;
		}
		if (!any) {
			if (err && err_cap) snprintf(err, err_cap, "Could not transform: the selected layers are empty");
			return false;
		}
		return true;
	}
	if (!doc_layer_can(d, d->active, LOCK_ACT_TRANSFORM, false)) {
		if (err && err_cap) snprintf(err, err_cap, "Layer is locked");
		return false;
	}
	if (l->kind == LAYER_ADJUSTMENT && !l->has_mask) {
		if (err && err_cap) snprintf(err, err_cap, "Adjustment layers have nothing to transform");
		return false;
	}
	Rect b = engine_transform_bounds(d, l);
	if (rect_is_empty(b)) {
		if (err && err_cap) snprintf(err, err_cap, "Could not transform: the layer or selection is empty");
		return false;
	}
	return true;
}

/* ---- auto-commit chains ---- */

struct TfChain {
	bool resumed, sel;      /* resumed: the layers hold orig, done holds the committed result */
	uint64_t doc_id;
	uint32_t serial;        /* edit_serial right after the chain's last commit */
	int n, *idx;
	uint64_t *ids;
	Layer **orig, **done;
	double rect[4], quad[4][2];
};

static bool chain_matches(const Session *s, const int *idx, int n) {
	const struct TfChain *c = s->tf_chain;
	if (!c || !s->doc || c->doc_id != s->doc->id || c->serial != s->edit_serial || c->n != n) return false;
	for (int i = 0; i < n; i++)
		if (c->idx[i] != idx[i] || idx[i] < 0 || idx[i] >= s->doc->nlayers || s->doc->layers[idx[i]]->id != c->ids[i]) return false;
	return true;
}

static Rect layer_doc_bounds(const Layer *l) { return layer_tile_bounds(l); }

/* Puts the committed result back in place of the originals; returns the area that changed. */
static Rect chain_unswap(Session *s, bool keep_done) {
	struct TfChain *c = s->tf_chain;
	Rect r = rect_make(0, 0, 0, 0);
	if (s->doc) doc_layers_detach(s->doc);
	for (int i = 0; i < c->n; i++) {
		int k = c->idx[i];
		if (!s->doc || k < 0 || k >= s->doc->nlayers || !s->doc->layers[k] || s->doc->layers[k]->id != c->ids[i]) {
			if (c->done[i]) layer_release(c->done[i]);
			c->done[i] = NULL;
			continue;
		}
		r = rect_union(r, layer_doc_bounds(s->doc->layers[k]));
		layer_release((Layer *)s->doc->layers[k]);
		if (keep_done) {
			s->doc->layers[k] = c->done[i];
			r = rect_union(r, layer_doc_bounds(c->done[i]));
		} else {
			s->doc->layers[k] = NULL;
			layer_release(c->done[i]);
		}
		c->done[i] = NULL;
	}
	if (s->doc) doc_struct_changed(s->doc);
	c->resumed = false;
	return r;
}

/* Keeps the originals in place to warp them again; the previous result is dropped (history has it). */
static Rect chain_drop_done(Session *s) {
	struct TfChain *c = s->tf_chain;
	Rect r = rect_make(0, 0, 0, 0);
	for (int i = 0; i < c->n; i++) {
		if (c->done[i]) {
			r = rect_union(r, layer_doc_bounds(c->done[i]));
			layer_release(c->done[i]);
			c->done[i] = NULL;
		}
	}
	c->resumed = false;
	return r;
}

void engine_transform_chain_abort(Session *s) {
	struct TfChain *c = s ? s->tf_chain : NULL;
	if (!c || !c->resumed) return;
	if (!s->doc || c->doc_id != s->doc->id) { /* the document went away: nothing to put back */
		for (int i = 0; i < c->n; i++) { layer_release(c->done[i]); c->done[i] = NULL; }
		c->resumed = false;
		engine_transform_chain_drop(s);
		return;
	}
	session_invalidate(s, rect_isect(chain_unswap(s, true), doc_bounds(s->doc)));
}

void engine_transform_chain_drop(Session *s) {
	struct TfChain *c = s ? s->tf_chain : NULL;
	if (!c) return;
	if (c->resumed) { engine_transform_chain_abort(s); c = s->tf_chain; if (!c) return; }
	for (int i = 0; i < c->n; i++) layer_release(c->orig[i]);
	xfree(c->idx); xfree(c->ids); xfree(c->orig); xfree(c->done);
	xfree(c);
	s->tf_chain = NULL;
}

/* A commit that does not go through the chain (CPHOTO_LIVE_XF): a resumed chain holds the originals,
 * which the live transform warps, so its previous result goes; then the chain ends. Left resumed, a
 * later drop put that stale result back over the live transform. */
void engine_transform_chain_settle(Session *s) {
	if (!s || !s->tf_chain) return;
	if (s->tf_chain->resumed) { Rect r = chain_drop_done(s); if (s->doc && !rect_is_empty(r)) session_invalidate(s, rect_isect(r, doc_bounds(s->doc))); }
	engine_transform_chain_drop(s);
}

bool engine_transform_chain_resume(Session *s, const int *idx, int n, double rect[4], double quad[4][2]) {
	if (!s || !s->doc || !s->tf_chain) return false;
	struct TfChain *c = s->tf_chain;
	if (c->resumed || !chain_matches(s, idx, n) || c->sel != (n == 1 && s->doc->has_selection)) {
		engine_transform_chain_drop(s);
		return false;
	}
	Rect r = rect_make(0, 0, 0, 0);
	doc_layers_detach(s->doc);
	for (int i = 0; i < n; i++) {
		const Layer *cur = s->doc->layers[idx[i]];
		r = rect_union(r, layer_doc_bounds(cur));
		c->done[i] = (Layer *)cur;
		Layer *orig_copy = layer_clone_new(c->orig[i]);
		s->doc->layers[idx[i]] = orig_copy;
		r = rect_union(r, layer_doc_bounds(orig_copy));
	}
	c->resumed = true;
	session_invalidate(s, rect_isect(r, doc_bounds(s->doc)));
	memcpy(rect, c->rect, sizeof c->rect);
	memcpy(quad, c->quad, sizeof c->quad);
	return true;
}

static void chain_start(Session *s, const int *idx, int n, const double src_rect[4], bool sel) {
	engine_transform_chain_drop(s);
	struct TfChain *c = xcalloc(1, sizeof *c);
	c->doc_id = s->doc->id;
	c->sel = sel;
	c->n = n;
	c->idx = xmalloc(sizeof(int) * (size_t)n);
	c->ids = xmalloc(sizeof(uint64_t) * (size_t)n);
	c->orig = xcalloc((size_t)n, sizeof(Layer *));
	c->done = xcalloc((size_t)n, sizeof(Layer *));
	for (int i = 0; i < n; i++) {
		c->idx[i] = idx[i];
		c->ids[i] = s->doc->layers[idx[i]]->id;
		c->orig[i] = layer_retain((Layer *)s->doc->layers[idx[i]]);
	}
	memcpy(c->rect, src_rect, sizeof c->rect);
	s->tf_chain = c;
}

/* Vector/text layers cannot be lifted by a partial marquee selection; full-layer affine & perspective warp are supported. */
static bool layers_have_unsupported_vector(const Document *d, const int *idx, int n, bool sel, const Homography *h) {
	(void)h;
	if (!sel) return false;
	for (int i = 0; i < n; i++) {
		LayerKind k = d->layers[idx[i]]->kind;
		if (k == LAYER_SHAPE || k == LAYER_TEXT) return true;
	}
	return false;
}

/* b == a moved by whole pixels: the commit is an offset, not a resample. */
static bool quad_shift(const double a[4][2], const double b[4][2], int *dx, int *dy) {
	double ex = b[0][0] - a[0][0], ey = b[0][1] - a[0][1];
	if (fabs(ex - round(ex)) > 1e-6 || fabs(ey - round(ey)) > 1e-6) return false;
	for (int i = 1; i < 4; i++)
		if (fabs(b[i][0] - a[i][0] - ex) > 1e-6 || fabs(b[i][1] - a[i][1] - ey) > 1e-6) return false;
	*dx = (int)round(ex);
	*dy = (int)round(ey);
	return true;
}

static Rect shift_layer(Session *s, Layer *l, int dx, int dy) {
	Rect old_b = layer_doc_bounds(l);
	engine_transform_ensure_alpha(s->doc, l);
	engine_bake_offset(s->doc, l);
	l->ox = dx;
	l->oy = dy;
	layer_commit_offset(s, l);
	return rect_union(old_b, layer_doc_bounds(l));
}

/* Several layers through one quad (Move > transform controls on several selected): one history
 * step. The selection lifts pixels only when one layer is transformed, as Free Transform opened.
 * A resumed chain warps the originals (src_rect is then the chain's frame); a move by whole
 * pixels only shifts the layers, so dragging the box commits without resampling. */
bool engine_transform_apply_quad_layers(Session *s, const int *idx, int n, const double src_rect[4], const double quad[4][2],
	InterpMode interp, const char *label) {
	if (!s || !s->doc || n <= 0) return false;
	Document *d = s->doc;
	for (int i = 0; i < n; i++) {
		if (!doc_layer_can(d, idx[i], LOCK_ACT_TRANSFORM, false)) {
			snprintf(s->status, sizeof s->status, "Layer is locked");
			if (s->tf_chain && s->tf_chain->resumed) engine_transform_chain_abort(s);
			return false;
		}
	}
	Homography h;
	if (!homography_rect_to_quad(src_rect, quad, &h)) {
		if (s->tf_chain && s->tf_chain->resumed) engine_transform_chain_abort(s);
		return false;
	}
	bool sel = n == 1 && d->has_selection;
	struct TfChain *c = s->tf_chain;
	bool chained = c && c->resumed && c->doc_id == d->id && c->n == n && memcmp(c->idx, idx, sizeof(int) * (size_t)n) == 0;
	int dx, dy;
	if (chained && quad_shift(c->quad, quad, &dx, &dy) && dx == 0 && dy == 0) {
		engine_transform_chain_abort(s); /* reopened and let go unchanged */
		return true;
	}
	double rq0[4][2] = { { src_rect[0], src_rect[1] }, { src_rect[2], src_rect[1] }, { src_rect[2], src_rect[3] }, { src_rect[0], src_rect[3] } };
	if (layers_have_unsupported_vector(d, idx, n, sel, &h) && (sel || !quad_shift(chained ? c->quad : rq0, quad, &dx, &dy))) {
		snprintf(s->status, sizeof s->status, "Text/shape layers cannot be transformed with an active selection");
		if (chained) engine_transform_chain_abort(s);
		return false;
	}
	if (!chained) {
		if (homography_is_identity(&h)) return true;
		chain_start(s, idx, n, src_rect, sel);
		c = s->tf_chain;
	}
	Rect touched = rect_make(0, 0, 0, 0), chain_area = rect_make(0, 0, 0, 0);
	double rq[4][2] = { { src_rect[0], src_rect[1] }, { src_rect[2], src_rect[1] }, { src_rect[2], src_rect[3] }, { src_rect[0], src_rect[3] } };
	if (chained && !sel && quad_shift(c->quad, quad, &dx, &dy)) {
		touched = chain_unswap(s, true); /* the committed result, moved */
		for (int i = 0; i < n; i++) touched = rect_union(touched, shift_layer(s, doc_layer_mut(d, idx[i]), dx, dy));
		chain_area = touched; /* originals out, the moved result in: nothing else marked it */
	} else {
		if (chained) chain_area = chain_drop_done(s);
		if (!sel && quad_shift(rq, quad, &dx, &dy)) {
			for (int i = 0; i < n; i++) {
				Layer *l = doc_layer_mut(d, idx[i]);
				session_invalidate_layer(s, l);
				Rect tr = shift_layer(s, l, dx, dy);
				session_invalidate_layer(s, l);
				if ((l->fx && l->fx->on) || l->kind != LAYER_RASTER)
					session_invalidate(s, l->kind == LAYER_GROUP ? doc_bounds(d) : rect_isect(tr, doc_bounds(d)));
				touched = rect_union(touched, tr);
			}
		} else {
			for (int i = 0; i < n; i++) {
				Layer *l = doc_layer_mut(d, idx[i]);
				session_invalidate_layer(s, l);
				TextBitmap text;
				TraceCaller tc = trace_caller_push(chained ? "tf.chain" : "tf.commit", idx[i]);
				engine_transform_text_prepare(s, l, &h, &text);
				Rect tr = engine_transform_warp_layer(d, l, &h, interp, sel, &text);
				trace_caller_pop(tc);
				session_refresh_layer_fx_own(s, l); /* parent groups: once, below */
				session_invalidate_layer(s, l);
				if ((l->fx && l->fx->on) || l->kind != LAYER_RASTER)
					session_invalidate(s, l->kind == LAYER_GROUP ? doc_bounds(d) : rect_isect(tr, doc_bounds(d)));
				touched = rect_union(touched, tr);
			}
		}
	}
	if (!rect_is_empty(chain_area)) session_invalidate(s, rect_isect(chain_area, doc_bounds(d)));
	session_refresh_parents_fx(s, idx, n);
	history_push(s, label ? label : "Free Transform");
	c->serial = s->edit_serial;
	memcpy(c->quad, quad, sizeof c->quad);
	return true;
}

/* The layers a group or multi-layer transform warps (the move set, minus groups without a mask and
 * empty layers) and the frame around them. Returns how many. */
static int transform_move_set(const Document *d, int *idx, Rect *frame) {
	doc_hot_settle(d);
	int n = 0;
	*frame = rect_make(0, 0, 0, 0);
	for (int k = 0; k < d->nlayers; k++) {
		const Layer *m = d->layers[k];
		if (!layer_in_move_set(d, k) || (m->kind == LAYER_GROUP && !m->has_mask)) continue;
		Rect cb = (m->kind == LAYER_ADJUSTMENT || m->kind == LAYER_FILL || m->kind == LAYER_GROUP)
		          ? (m->has_mask ? surface_bounds_seen(&m->mask) : rect_make(0, 0, 0, 0))
		          : surface_bounds_seen(&m->pixels);
		if (rect_is_empty(cb) && m->has_mask) cb = surface_bounds_seen(&m->mask);
		if (rect_is_empty(cb)) continue;
		idx[n++] = k;
		*frame = rect_union(*frame, rect_make(cb.x0 + m->ox, cb.y0 + m->oy, cb.x1 + m->ox, cb.y1 + m->oy));
	}
	return n;
}

bool engine_transform_apply_quad(Session *s, const double src_rect[4], const double quad[4][2], InterpMode interp, const char *label) {
	/* CPHOTO_TRANSFORM always on */
	char err[128];
	if (!engine_transform_can_start(s, err, sizeof err)) {
		if (s) snprintf(s->status, sizeof s->status, "%s", err);
		return false;
	}
	Document *d = s->doc;
	if (layer_selected_count(d) > 1 || doc_active(d)->kind == LAYER_GROUP) {
		/* a group (or several layers) transforms the layers holding pixels in it, as the app's
		 * Free Transform does: warping the group layer alone moves only its mask */
		int *idx = xmalloc(sizeof(int) * (size_t)d->nlayers);
		Rect b;
		int n = transform_move_set(d, idx, &b);
		bool ok = n > 0 && engine_transform_apply_quad_layers(s, idx, n, src_rect, quad, interp, label);
		xfree(idx);
		return ok;
	}
	int one = d->active;
	return engine_transform_apply_quad_layers(s, &one, 1, src_rect, quad, interp, label);
}

bool engine_transform_flip_rotate_layer(Session *s, bool flip_h, bool flip_v, double rot_deg_cw, const char *label) {
	/* CPHOTO_TRANSFORM always on */
	char err[128];
	if (!engine_transform_can_start(s, err, sizeof err)) {
		if (s) snprintf(s->status, sizeof s->status, "%s", err);
		return false;
	}
	Document *d = s->doc;
	const Layer *l = doc_active(d);
	bool multi = layer_selected_count(d) > 1 || l->kind == LAYER_GROUP;
	int *idx = NULL, n = 0;
	Rect b = rect_make(0, 0, 0, 0);
	if (multi) {
		idx = xmalloc(sizeof(int) * (size_t)d->nlayers);
		n = transform_move_set(d, idx, &b);
		if (n == 0 || rect_is_empty(b)) { xfree(idx); return false; }
	} else {
		b = engine_transform_bounds(d, l);
	}
	double sr[4] = { (double)b.x0, (double)b.y0, (double)b.x1, (double)b.y1 };
	double cx = (sr[0] + sr[2]) * 0.5, cy = (sr[1] + sr[3]) * 0.5;
	double corners[4][2] = { {sr[0], sr[1]}, {sr[2], sr[1]}, {sr[2], sr[3]}, {sr[0], sr[3]} };
	double rad = rot_deg_cw * (3.14159265358979323846 / 180.0);
	double sn = sin(rad), cs = cos(rad);
	double quad[4][2];
	for (int i = 0; i < 4; i++) {
		double dx = corners[i][0] - cx, dy = corners[i][1] - cy;
		if (flip_h) dx = -dx;
		if (flip_v) dy = -dy;
		quad[i][0] = cx + cs * dx - sn * dy;
		quad[i][1] = cy + sn * dx + cs * dy;
	}
	if (multi) {
		bool ok = engine_transform_apply_quad_layers(s, idx, n, sr, quad, INTERP_BICUBIC, label);
		xfree(idx);
		return ok;
	}
	return engine_transform_apply_quad(s, sr, quad, INTERP_BICUBIC, label);
}

/* ---- background commit ---- */

typedef struct {
	int idx;
	uint64_t id, cost;
	Layer *l;        /* the job's own copy */
	Rect touched;
	TextBitmap text;
	bool fx_late;    /* effects that need the live document: rebuilt when the job lands */
} TfBgLayer;

struct TfBgWork {
	Document doc;    /* the document without its layers: size, mode, light, patterns, selection */
	int n, *order;   /* order: the layers the batches below take, smart objects last */
	TfBgLayer *l;
	double src_rect[4], quad[4][2];
	InterpMode interp;
	Homography h;
	bool has_sel, ok, polls; /* polls: effects are moved along and built after it */
	char label[64], err[128];
	volatile long done, cancel, step;
	const int *batch;
};

#define TF_BG_BATCH_BYTES (512ull << 20) /* working memory of the layers warped side by side */

TfBgWork *engine_transform_bg_prepare(Session *s, const int *idx, int n, const double src_rect[4],
	const double quad[4][2], InterpMode interp, const char *label) {
	if (!s || !s->doc || n <= 0) return NULL;
	Document *d = s->doc;
	doc_hot_settle(d); /* it asks about every layer */
	bool sel = n == 1 && d->has_selection;
	for (int i = 0; i < n; i++) {
		if (idx[i] < 0 || idx[i] >= d->nlayers) return NULL;
		if (!doc_layer_can(d, idx[i], LOCK_ACT_TRANSFORM, false)) return NULL;
	}
	double rq[4][2] = { { src_rect[0], src_rect[1] }, { src_rect[2], src_rect[1] },
	                    { src_rect[2], src_rect[3] }, { src_rect[0], src_rect[3] } };
	int dx = 0, dy = 0;
	if (!sel && quad_shift(rq, quad, &dx, &dy)) return NULL;
	const struct TfChain *rc = s->tf_chain;
	if (rc && rc->resumed && !sel && quad_shift(rc->quad, quad, &dx, &dy)) return NULL; /* an offset, or unchanged */
	Homography h;
	if (!homography_rect_to_quad(src_rect, quad, &h)) return NULL;
	if (layers_have_unsupported_vector(d, idx, n, sel, &h)) return NULL; /* refused, with its message, by the caller's fallback */
	TfBgWork *w = xcalloc(1, sizeof *w);
	Document shell = *d;
	shell.layers = NULL;
	shell.llist = NULL;
	shell.nlayers = shell.cap = 0;
	doc_clone_into(&w->doc, &shell);
	w->doc.has_selection = sel;
	w->n = n;
	w->l = xcalloc((size_t)n, sizeof *w->l);
	w->order = xmalloc(sizeof(int) * (size_t)n);
	memcpy(w->src_rect, src_rect, sizeof w->src_rect);
	memcpy(w->quad, quad, sizeof w->quad);
	w->interp = interp;
	w->h = h;
	w->has_sel = sel; w->polls = s->sv.polls;
	snprintf(w->label, sizeof w->label, "%s", label ? label : "Free Transform");
	int at = 0;
	for (int i = 0; i < n; i++) {
		TfBgLayer *t = &w->l[i];
		const Layer *l = d->layers[idx[i]];
		t->idx = idx[i];
		t->id = l->id;
		t->l = layer_clone_new(l);
		if (t->l->fx) layer_fx_mut(t->l); /* its own: the preview turns the live layer's off again */
		t->fx_late = l->kind == LAYER_GROUP || !doc_layer_ancestors_visible(d, idx[i]);
		TraceCaller tc = trace_caller_push("tf.bg_text", idx[i]);
		engine_transform_text_prepare(s, t->l, &h, &t->text);
		trace_caller_pop(tc);
		if (l->kind != LAYER_SMART) w->order[at++] = i;
	}
	for (int i = 0; i < n; i++) if (d->layers[idx[i]]->kind == LAYER_SMART) w->order[at++] = i;
	return w;
}

static bool tf_bg_cancel_cb(void *ctx) {
	TfBgWork *w = ctx;
	return plat_cas(&w->cancel, 0, 0) != 0;
}

static void tf_bg_cost(void *ctx, int i) {
	TfBgWork *w = ctx;
	w->l[i].cost = w->has_sel ? engine_transform_warp_cost(w->l[i].l, &w->h) : 0; /* without one the pixels are left for later */
}

static void tf_bg_layer_worker(void *ctx, int i) {
	TfBgWork *w = ctx;
	if (tf_bg_cancel_cb(w)) return;
	TfBgLayer *t = &w->l[w->batch[i]];
	ops_set_interrupt((Interrupt){ tf_bg_cancel_cb, NULL, w });
	TraceCaller tc = trace_caller_push("tf.bg_commit", t->idx);
	t->touched = engine_transform_warp_layer(&w->doc, t->l, &w->h, w->interp, w->has_sel, &t->text);
	trace_caller_pop(tc);
	ops_set_interrupt(INTERRUPT_NONE);
	/* the next transform box asks for these on the UI thread: have them ready, then mark
	 * these off-screen tiles cold so spill packs them instead of evicting live viewport tiles */
	surface_bounds_seen(&t->l->pixels);
	surface_mark_cold(&t->l->pixels);
	if (t->l->has_mask) { surface_bounds_seen(&t->l->mask); surface_mark_cold(&t->l->mask); }
	plat_inc(&w->step);
}

/* Layers side by side while their working memory fits, smart objects (filters) and effects one at
 * a time: those take the whole pool by themselves and their buffers are large. */
void engine_transform_bg_run(TfBgWork *w) {
	if (!w) return;
	par_for(w->n, tf_bg_cost, w);
	for (int at = 0; at < w->n && !tf_bg_cancel_cb(w);) {
		int k = 1;
		uint64_t sum = w->l[w->order[at]].cost;
		bool alone = w->l[w->order[at]].l->kind == LAYER_SMART;
		while (!alone && at + k < w->n && w->l[w->order[at + k]].l->kind != LAYER_SMART &&
			sum + w->l[w->order[at + k]].cost <= TF_BG_BATCH_BYTES) sum += w->l[w->order[at + k++]].cost;
		w->batch = w->order + at;
		par_for(k, tf_bg_layer_worker, w);
		at += k;
	}
	for (int i = 0; i < w->n && !tf_bg_cancel_cb(w); i++) {
		TfBgLayer *t = &w->l[i];
		char err[128] = "";
		if (t->fx_late || !engine_layer_has_fx(t->l)) continue;
		if (w->polls && !w->has_sel && t->l->visible && t->l->opacity > 0.0f && t->l->fx && t->l->fx->on) { layer_fx_carry_warp(t->l, &w->h); continue; }
		if (!layer_rebuild_fx_err(&w->doc, t->l, err, sizeof err) && err[0]) snprintf(w->err, sizeof w->err, "%s", err);
	}
	w->ok = !tf_bg_cancel_cb(w);
	plat_xchg(&w->done, 1);
}

bool engine_transform_bg_finish(Session *s, TfBgWork *w) {
	if (!w || !s || !s->doc || s->doc->id != w->doc.id || !w->ok) return false;
	Document *d = s->doc;
	int *idx = xmalloc(sizeof(int) * (size_t)w->n);
	bool fits = true;
	for (int i = 0; i < w->n && fits; i++) {
		int k = idx[i] = w->l[i].idx;
		fits = k >= 0 && k < d->nlayers && d->layers[k]->id == w->l[i].id && doc_layer_can(d, k, LOCK_ACT_TRANSFORM, false);
	}
	/* a reopened chain: the layers hold the originals the job warped, the previous result is
	 * dropped (history has it), exactly as engine_transform_apply_quad_layers does */
	struct TfChain *c = s->tf_chain;
	bool resumed = c && c->resumed;
	if (!fits || (resumed && !chain_matches(s, idx, w->n))) { xfree(idx); return false; } /* the caller puts the result back */
	Rect chain_area = rect_make(0, 0, 0, 0);
	if (resumed) {
		chain_area = chain_drop_done(s);
	} else {
		engine_transform_chain_drop(s);
		chain_start(s, idx, w->n, w->src_rect, w->has_sel);
		c = s->tf_chain;
	}
	if (!rect_is_empty(chain_area)) session_invalidate(s, rect_isect(chain_area, doc_bounds(d)));
	doc_layers_detach(d);
	for (int i = 0; i < w->n; i++) {
		TfBgLayer *t = &w->l[i];
		session_invalidate_layer(s, d->layers[t->idx]);
		Layer *old = (Layer *)d->layers[t->idx], *nl = t->l;
		d->layers[t->idx] = nl;
		t->l = old;
		nl->gen = next_id();
		if (t->fx_late) session_fx_later_one(s, t->idx);
		session_invalidate_layer(s, nl);
		if ((nl->fx && nl->fx->on) || nl->kind != LAYER_RASTER)
			session_invalidate(s, nl->kind == LAYER_GROUP ? doc_bounds(d) : rect_isect(t->touched, doc_bounds(d)));
	}
	doc_struct_changed(d);
	if (w->err[0]) snprintf(s->status, sizeof s->status, "%s", w->err);
	session_refresh_parents_fx(s, idx, w->n);
	if (w->polls) session_fx_later_kick();
	xfree(idx);
	history_push(s, w->label[0] ? w->label : "Free Transform");
	c->serial = s->edit_serial;
	memcpy(c->quad, w->quad, sizeof c->quad);
	return true;
}

void engine_transform_bg_free(TfBgWork *w) {
	if (!w) return;
	for (int i = 0; i < w->n; i++) {
		layer_release(w->l[i].l);
		xfree(w->l[i].text.rgba); /* left only when the job was cancelled before this layer */
	}
	doc_free_fields(&w->doc);
	xfree(w->l);
	xfree(w->order);
	xfree(w);
}

bool engine_transform_bg_done(const TfBgWork *w) {
	return w && plat_cas((volatile long *)&w->done, 0, 0) != 0;
}

float engine_transform_bg_progress(const TfBgWork *w) {
	if (!w || w->n <= 0) return 0.0f;
	return (float)plat_cas((volatile long *)&w->step, 0, 0) / (float)w->n;
}

void engine_transform_bg_cancel(TfBgWork *w) {
	if (w) plat_xchg(&w->cancel, 1);
}

/* ---- S2: Live Layer.xf background bake (single layer or group node) ---- */
typedef struct {
	uint64_t doc_id, layer_id, xf_rev;
	bool is_group;
	Document snap;
	uint64_t *child_ids;
	Layer **child_baked;
	int nchildren;
	Surface src_px, src_mask, dst_px, dst_mask;
	bool has_mask;
	Homography h;
	InterpMode interp;
	Rect src_bb;
	volatile long done;
} XfBakeJob;

static XfBakeJob *g_xf_bake;

static void xf_bake_child_worker(void *ctx, int i) {
	XfBakeJob *j = (XfBakeJob *)ctx;
	if (!j->child_baked[i]) return;
	TraceCaller tc = trace_caller_push("xf.bg_group_bake", (int64_t)j->child_ids[i]);
	engine_transform_warp_layer(&j->snap, j->child_baked[i], &j->h, j->interp, false, NULL);
	trace_caller_pop(tc);
}

static void xf_bake_worker(void *ctx, int i) {
	(void)i;
	XfBakeJob *j = (XfBakeJob *)ctx;
	if (j->is_group) {
		par_for(j->nchildren, xf_bake_child_worker, j);
	} else {
		TraceCaller tc = trace_caller_push("xf.bg_bake", (int64_t)j->layer_id);
		op_warp_surface(&j->dst_px, &j->src_px, j->src_bb, &j->h, j->interp);
		if (j->has_mask) {
			surface_clone(&j->dst_mask, &j->src_mask);
			op_warp_mask_deferred(&j->dst_mask, &j->h, j->interp);
		}
		trace_caller_pop(tc);
	}
	plat_xchg(&j->done, 1);
}

static void xf_bake_apply(Session *s, XfBakeJob *j) {
	if (s && s->doc && s->doc->id == j->doc_id) {
		int idx = doc_find_layer_by_id(s->doc, j->layer_id);
		if (idx >= 0) {
			const Layer *cl = s->doc->layers[idx];
			if (cl->xf.active && cl->xf.rev == j->xf_rev) {
				Layer *l = doc_layer_mut(s->doc, idx);
				Rect old_b = rect_union(layer_tile_bounds(l), l->xf.dst_bb);
				if (j->is_group) {
					for (int k = 0; k < j->nchildren; k++) {
						int ci = doc_find_layer_by_id(s->doc, j->child_ids[k]);
						if (ci >= 0 && j->child_baked[k]) {
							Layer *clm = doc_layer_mut(s->doc, ci);
							surface_free(&clm->pixels); clm->pixels = j->child_baked[k]->pixels;
							memset(&j->child_baked[k]->pixels, 0, sizeof clm->pixels);
							if (clm->has_mask) { surface_free(&clm->mask); clm->mask = j->child_baked[k]->mask; memset(&j->child_baked[k]->mask, 0, sizeof clm->mask); }
							clm->ox = clm->oy = 0;
							session_refresh_layer_fx_own(s, clm);
						}
					}
					memset(&l->xf, 0, sizeof l->xf);
					session_refresh_layer_fx_own(s, l);
					session_refresh_parents_fx(s, &idx, 1); /* as the ordinary commit does */
					session_invalidate(s, doc_bounds(s->doc));
				} else {
					surface_free(&l->pixels);
					l->pixels = j->dst_px; memset(&j->dst_px, 0, sizeof j->dst_px);
					if (j->has_mask) { surface_free(&l->mask); l->mask = j->dst_mask; memset(&j->dst_mask, 0, sizeof j->dst_mask); }
					l->ox = l->oy = 0;
					memset(&l->xf, 0, sizeof l->xf);
					session_refresh_layer_fx_own(s, l);
					session_refresh_parents_fx(s, &idx, 1); /* as the ordinary commit does */
					session_invalidate(s, rect_isect(rect_union(old_b, layer_tile_bounds(l)), doc_bounds(s->doc)));
				}
			}
		}
	}
	if (j->is_group) {
		for (int k = 0; k < j->nchildren; k++) layer_release(j->child_baked[k]);
		xfree(j->child_ids); xfree(j->child_baked);
		doc_free_fields_later(&j->snap);
	}
	surface_free(&j->src_px); surface_free(&j->src_mask);
	surface_free(&j->dst_px); surface_free(&j->dst_mask);
	xfree(j);
}

static void xf_bake_wait_pending(Session *s) {
	while (g_xf_bake) {
		if (plat_cas(&g_xf_bake->done, 0, 0) != 0) { engine_xf_bake_poll(s); break; }
		plat_sleep(1);
	}
}

void engine_xf_bake_start(Session *s, int idx) {
	if (!s || !s->doc || idx < 0 || idx >= s->doc->nlayers) return;
	xf_bake_wait_pending(s);
	const Layer *l = s->doc->layers[idx];
	if (!l->xf.active || (l->kind != LAYER_RASTER && l->kind != LAYER_GROUP)) return;
	XfBakeJob *j = xcalloc(1, sizeof *j);
	j->doc_id = s->doc->id; j->layer_id = l->id; j->xf_rev = l->xf.rev;
	memcpy(j->h.m, l->xf.m, sizeof j->h.m);
	j->interp = (InterpMode)l->xf.interp;
	if (l->kind == LAYER_GROUP) {
		j->is_group = true;
		doc_clone_into(&j->snap, s->doc);
		int cnt = 0;
		for (int i = 0; i < s->doc->nlayers; i++)
			if (doc_is_descendant(s->doc, i, l->id) && s->doc->layers[i]->kind == LAYER_RASTER) cnt++;
		j->child_ids = xmalloc((size_t)imax(1, cnt) * sizeof(uint64_t));
		j->child_baked = xcalloc((size_t)imax(1, cnt), sizeof(Layer *));
		for (int i = 0; i < s->doc->nlayers; i++) {
			if (doc_is_descendant(s->doc, i, l->id) && s->doc->layers[i]->kind == LAYER_RASTER) {
				j->child_ids[j->nchildren] = s->doc->layers[i]->id;
				j->child_baked[j->nchildren] = layer_clone_new(s->doc->layers[i]);
				j->nchildren++;
			}
		}
	} else {
		surface_clone(&j->src_px, &l->pixels);
		j->has_mask = l->has_mask;
		if (l->has_mask) surface_clone(&j->src_mask, &l->mask);
		j->src_bb = rect_is_empty(l->xf.src_bb) ? surface_content_bounds(&l->pixels) : l->xf.src_bb;
	}
	g_xf_bake = j;
	JobDesc desc = { JOB_PRIO_COMMIT, 1, xf_bake_worker, NULL, j, 0, NULL };
	JobHandle h = job_submit(&desc);
	if (h.seq == 0 && plat_cas(&j->done, 0, 0) == 0) xf_bake_worker(j, 0);
}

bool engine_bg_bake_pending(void) { return g_xf_bake != NULL || session_fx_later_pending(); }
bool engine_xf_bake_running(void) { return g_xf_bake != NULL; }

void engine_xf_bake_poll(Session *s) {
	if (!g_xf_bake || plat_cas(&g_xf_bake->done, 0, 0) == 0) return;
	XfBakeJob *j = g_xf_bake;
	g_xf_bake = NULL;
	xf_bake_apply(s, j);
}

void engine_xf_bake_wait(Session *s) {
	xf_bake_wait_pending(s);
	if (!s || !s->doc) return;
	for (int i = 0; i < s->doc->nlayers; i++) {
		if (!s->doc->layers[i]->xf.active) continue;
		engine_xf_bake_start(s, i);
		xf_bake_wait_pending(s);
	}
}
