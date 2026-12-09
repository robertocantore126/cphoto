/* Free Transform & Edit > Transform engine operations (TO2). */
#define PC_MEM_TAG MEM_DOC
#include "engine.h"
#include "ops_vector.h"
#include <stdio.h>
#include <math.h>
#include <string.h>

static void ensure_alpha_layer(Document *d, Layer *l) {
	if (!l->is_background) return;
	l->is_background = false;
	l->locks.position = false;
	l->locks.transparent = false;
	snprintf(l->name, sizeof l->name, "Layer 0");
	if (!l->pixels.fmt.alpha) {
		Surface conv;
		surface_convert_format(&conv, &l->pixels, pf_make(d->mode, d->depth, true));
		surface_free(&l->pixels);
		l->pixels = conv;
	}
}

Rect engine_transform_bounds(const Document *d, const Layer *l) {
	if (!d || !l) return rect_make(0, 0, 0, 0);
	if (l->kind == LAYER_GROUP) {
		Rect gb = rect_make(0, 0, 0, 0);
		for (int k = 0; k < d->nlayers; k++) {
			const Layer *c = d->layers[k];
			if (!doc_is_descendant(d, k, l->id)) continue;
			if (c->kind == LAYER_GROUP) {
				if (c->has_mask) {
					Rect mb = surface_content_bounds(&c->mask);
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
			Rect mb = surface_content_bounds(&l->mask);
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
	Rect b = has_px         ? surface_content_bounds(&l->pixels)
	         : l->has_mask  ? surface_content_bounds(&l->mask)
	                        : rect_make(0, 0, 0, 0);
	if (rect_is_empty(b) && l->has_mask) b = surface_content_bounds(&l->mask);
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
		bool any = false;
		for (int k = 0; k < d->nlayers; k++) {
			if (!layer_in_move_set(d, k)) continue;
			const Layer *m = d->layers[k];
			if (!doc_layer_can(d, k, LOCK_ACT_TRANSFORM, false)) {
				if (err && err_cap) snprintf(err, err_cap, "Group or a selected layer is locked");
				return false;
			}
			if (m->kind == LAYER_GROUP && !m->has_mask) continue;
			Rect cb = (m->kind == LAYER_ADJUSTMENT || m->kind == LAYER_FILL || m->kind == LAYER_GROUP)
			          ? (m->has_mask ? surface_content_bounds(&m->mask) : rect_make(0, 0, 0, 0))
			          : surface_content_bounds(&m->pixels);
			if (rect_is_empty(cb) && m->has_mask) cb = surface_content_bounds(&m->mask);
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

void engine_transform_split_selected(const Surface *src, const Surface *sel, Surface *lifted, Surface *rest) {
	PixelFormat lfmt = pf_make(src->fmt.mode, src->fmt.sample, true);
	float zero[4] = { 0, 0, 0, 0 };
	surface_init(lifted, lfmt, zero);
	surface_init(rest, src->fmt, src->def);
	surface_assign(rest, src);
	Rect area = surface_content_bounds(sel);
	if (rect_is_empty(area)) return;
	for (int ty = tile_of(area.y0); ty <= tile_of(area.y1 - 1); ty++) {
		for (int tx = tile_of(area.x0); tx <= tile_of(area.x1 - 1); tx++) {
			Rect tr = rect_isect(tile_rect(tx, ty), area);
			if (rect_is_empty(tr)) continue;
			int np = rect_w(tr) * rect_h(tr);
			float *rgba = xmalloc((size_t)np * 4 * sizeof(float));
			float *lpx = xmalloc((size_t)np * 4 * sizeof(float));
			float *mask = xmalloc((size_t)np * sizeof(float));
			surface_read_rgba_region(src, tr, rgba);
			surface_read_mask_region(sel, tr, mask);
			for (int i = 0; i < np; i++) {
				float k = fclamp(mask[i], 0.0f, 1.0f);
				lpx[i * 4 + 0] = rgba[i * 4 + 0];
				lpx[i * 4 + 1] = rgba[i * 4 + 1];
				lpx[i * 4 + 2] = rgba[i * 4 + 2];
				lpx[i * 4 + 3] = rgba[i * 4 + 3] * k;
				rgba[i * 4 + 3] *= (1.0f - k);
			}
			surface_write_rgba_region(lifted, tr, lpx);
			surface_write_rgba_region(rest, tr, rgba);
			xfree(mask);
			xfree(lpx);
			xfree(rgba);
		}
	}
	surface_prune(lifted);
	surface_prune(rest);
}

static void composite_over_surface(Surface *dst, const Surface *src) {
	Rect b = surface_tile_bounds(src);
	if (rect_is_empty(b)) return;
	for (int ty = tile_of(b.y0); ty <= tile_of(b.y1 - 1); ty++) {
		for (int tx = tile_of(b.x0); tx <= tile_of(b.x1 - 1); tx++) {
			Rect tr = rect_isect(tile_rect(tx, ty), b);
			if (rect_is_empty(tr) || !surface_has_tiles_in(src, tr)) continue;
			int np = rect_w(tr) * rect_h(tr);
			float *spx = xmalloc((size_t)np * 4 * sizeof(float));
			float *dpx = xmalloc((size_t)np * 4 * sizeof(float));
			surface_read_rgba_region(src, tr, spx);
			surface_read_rgba_region(dst, tr, dpx);
			for (int i = 0; i < np; i++) {
				float out[4];
				composite(BLEND_NORMAL, dpx + i * 4, spx + i * 4, 1.0f, out);
				memcpy(dpx + i * 4, out, 4 * sizeof(float));
			}
			surface_write_rgba_region(dst, tr, dpx);
			xfree(dpx);
			xfree(spx);
		}
	}
	surface_prune(dst);
}

static void warp_gray_preserve(Surface *sf, const Homography *h, InterpMode interp) {
	Rect sb = surface_content_bounds(sf);
	if (rect_is_empty(sb)) return;
	PixelFormat ga = pf_make(MODE_GRAYSCALE, sf->fmt.sample, true);
	float zero[4] = { 0, 0, 0, 0 };
	Surface tmp, warped, out;
	surface_init(&tmp, ga, zero);
	for (int ty = tile_of(sb.y0); ty <= tile_of(sb.y1 - 1); ty++) {
		for (int tx = tile_of(sb.x0); tx <= tile_of(sb.x1 - 1); tx++) {
			Rect tr = rect_isect(tile_rect(tx, ty), sb);
			if (rect_is_empty(tr)) continue;
			int np = rect_w(tr) * rect_h(tr);
			float *m = xmalloc((size_t)np * sizeof(float));
			float *px = xmalloc((size_t)np * 2 * sizeof(float));
			surface_read_mask_region(sf, tr, m);
			for (int i = 0; i < np; i++) { px[i * 2 + 0] = m[i]; px[i * 2 + 1] = 1.0f; }
			surface_write_region(&tmp, tr, px);
			xfree(px);
			xfree(m);
		}
	}
	op_warp_surface(&warped, &tmp, sb, h, interp);
	surface_free(&tmp);
	surface_init(&out, sf->fmt, sf->def);
	Rect wb = surface_tile_bounds(&warped);
	if (!rect_is_empty(wb)) {
		for (int ty = tile_of(wb.y0); ty <= tile_of(wb.y1 - 1); ty++) {
			for (int tx = tile_of(wb.x0); tx <= tile_of(wb.x1 - 1); tx++) {
				Rect tr = rect_isect(tile_rect(tx, ty), wb);
				if (rect_is_empty(tr) || !surface_has_tiles_in(&warped, tr)) continue;
				int np = rect_w(tr) * rect_h(tr);
				float *px = xmalloc((size_t)np * 2 * sizeof(float));
				float *m = xmalloc((size_t)np * sizeof(float));
				surface_read_region(&warped, tr, px);
				for (int i = 0; i < np; i++) m[i] = px[i * 2] * px[i * 2 + 1] + sf->def[0] * (1.0f - px[i * 2 + 1]);
				surface_write_mask_region(&out, tr, m);
				xfree(m);
				xfree(px);
			}
		}
	}
	surface_free(&warped);
	surface_prune(&out);
	surface_free(sf);
	*sf = out;
}

void engine_warp_mask_preserve(Surface *sf, const Homography *h, InterpMode interp) {
	warp_gray_preserve(sf, h, interp);
}

/* One layer through h: its pixels (only the selected ones when sel), mask, smart object, effects.
 * Returns the area it covered before and after. */
static Rect warp_layer(Session *s, Document *d, Layer *l, const Homography *h, const double src_rect[4], const double quad[4][2],
	InterpMode interp, bool sel) {
	Rect old_b = layer_tile_bounds(l);
	ensure_alpha_layer(d, l);
	engine_bake_offset(d, l);
	if (l->kind == LAYER_RASTER) {
		if (sel) {
			Surface lifted, rest, moved;
			engine_transform_split_selected(&l->pixels, &d->selection, &lifted, &rest);
			Rect lsb = surface_content_bounds(&lifted);
			op_warp_surface(&moved, &lifted, lsb, h, interp);
			composite_over_surface(&rest, &moved);
			surface_free(&lifted);
			surface_free(&moved);
			surface_free(&l->pixels);
			l->pixels = rest;
		} else {
			Rect sb = surface_content_bounds(&l->pixels);
			Surface moved;
			op_warp_surface(&moved, &l->pixels, sb, h, interp);
			surface_free(&l->pixels);
			l->pixels = moved;
		}
	} else if (s && l->kind == LAYER_SMART) {
		layer_smart_transform_quad_ex(s, l, src_rect, quad, interp);
	} else if (s && l->kind == LAYER_TEXT && l->text) {
		text_apply_homography(layer_text_mut(l), h);
		layer_text_rebuild(s, l);
	} else if (l->kind == LAYER_SHAPE && l->shape) {
		shape_transform(layer_shape_mut(l), h, true);
		layer_shape_rebuild(d, l);
	}
	if (l->has_mask) warp_gray_preserve(&l->mask, h, interp);
	if (s) session_refresh_layer_fx_own(s, l); /* parent groups: once, by the caller */
	return rect_union(old_b, layer_tile_bounds(l));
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
	for (int i = 0; i < c->n; i++) {
		int k = c->idx[i];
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

bool engine_transform_chain_resume(Session *s, const int *idx, int n, double rect[4], double quad[4][2]) {
	if (!s || !s->doc || !s->tf_chain) return false;
	struct TfChain *c = s->tf_chain;
	if (c->resumed || !chain_matches(s, idx, n) || c->sel != (n == 1 && s->doc->has_selection)) {
		engine_transform_chain_drop(s);
		return false;
	}
	Rect r = rect_make(0, 0, 0, 0);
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
	ensure_alpha_layer(s->doc, l);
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
				Rect tr = warp_layer(s, d, l, &h, src_rect, quad, interp, sel);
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
	int n = 0;
	*frame = rect_make(0, 0, 0, 0);
	for (int k = 0; k < d->nlayers; k++) {
		const Layer *m = d->layers[k];
		if (!layer_in_move_set(d, k) || (m->kind == LAYER_GROUP && !m->has_mask)) continue;
		Rect cb = (m->kind == LAYER_ADJUSTMENT || m->kind == LAYER_FILL || m->kind == LAYER_GROUP)
		          ? (m->has_mask ? surface_content_bounds(&m->mask) : rect_make(0, 0, 0, 0))
		          : surface_content_bounds(&m->pixels);
		if (rect_is_empty(cb) && m->has_mask) cb = surface_content_bounds(&m->mask);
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

#define TF_BG_MAX 64
struct TfBgWork {
	uint64_t doc_id;
	int doc_w, doc_h;
	ColorMode mode;
	SampleType depth;
	int n;
	int idx[TF_BG_MAX];
	uint64_t ids[TF_BG_MAX];
	Layer *layers[TF_BG_MAX];
	Rect touched[TF_BG_MAX];
	double src_rect[4];
	double quad[4][2];
	InterpMode interp;
	Homography h;
	bool has_sel;
	Surface sel;
	char label[64];
	bool ok;
	volatile long done, cancel, step;
};

TfBgWork *engine_transform_bg_prepare(Session *s, const int *idx, int n, const double src_rect[4],
	const double quad[4][2], InterpMode interp, const char *label) {
	if (!s || !s->doc || n <= 0 || n > TF_BG_MAX) return NULL;
	Document *d = s->doc;
	for (int i = 0; i < n; i++) {
		if (idx[i] < 0 || idx[i] >= d->nlayers) return NULL;
		const Layer *l = d->layers[idx[i]];
		if (!doc_layer_can(d, idx[i], LOCK_ACT_TRANSFORM, false)) return NULL;
		if (l->kind == LAYER_SMART || l->kind == LAYER_TEXT || l->kind == LAYER_SHAPE) return NULL;
	}
	double rq[4][2] = { { src_rect[0], src_rect[1] }, { src_rect[2], src_rect[1] },
	                    { src_rect[2], src_rect[3] }, { src_rect[0], src_rect[3] } };
	bool sel = n == 1 && d->has_selection;
	int dx = 0, dy = 0;
	if (!sel && quad_shift(rq, quad, &dx, &dy)) return NULL;
	const struct TfChain *rc = s->tf_chain;
	if (rc && rc->resumed && !sel && quad_shift(rc->quad, quad, &dx, &dy)) return NULL; /* an offset, or unchanged */
	Homography h;
	if (!homography_rect_to_quad(src_rect, quad, &h)) return NULL;
	TfBgWork *w = xcalloc(1, sizeof *w);
	w->doc_id = d->id;
	w->doc_w = d->w;
	w->doc_h = d->h;
	w->mode = d->mode;
	w->depth = d->depth;
	w->n = n;
	memcpy(w->src_rect, src_rect, sizeof w->src_rect);
	memcpy(w->quad, quad, sizeof w->quad);
	w->interp = interp;
	w->h = h;
	w->has_sel = sel;
	if (sel) surface_clone(&w->sel, &d->selection);
	snprintf(w->label, sizeof w->label, "%s", label ? label : "Free Transform");
	for (int i = 0; i < n; i++) {
		w->idx[i] = idx[i];
		w->ids[i] = d->layers[idx[i]]->id;
		w->layers[i] = layer_clone_new(d->layers[idx[i]]);
	}
	return w;
}

static bool tf_bg_cancel_cb(void *ctx) {
	TfBgWork *w = ctx;
	return plat_cas(&w->cancel, 0, 0) != 0;
}

void engine_transform_bg_run(TfBgWork *w) {
	if (!w) return;
	Document tmp_d = { 0 };
	tmp_d.w = w->doc_w;
	tmp_d.h = w->doc_h;
	tmp_d.mode = w->mode;
	tmp_d.depth = w->depth;
	tmp_d.has_selection = w->has_sel;
	tmp_d.selection = w->sel;
	ops_set_interrupt((Interrupt){ tf_bg_cancel_cb, NULL, w });
	for (int i = 0; i < w->n; i++) {
		if (plat_cas(&w->cancel, 0, 0)) break;
		w->touched[i] = warp_layer(NULL, &tmp_d, w->layers[i], &w->h, w->src_rect, w->quad, w->interp, w->has_sel);
		plat_inc(&w->step);
	}
	ops_set_interrupt(INTERRUPT_NONE);
	w->ok = !plat_cas(&w->cancel, 0, 0);
	plat_xchg(&w->done, 1);
}

bool engine_transform_bg_finish(Session *s, TfBgWork *w) {
	if (!w || !s || !s->doc || s->doc->id != w->doc_id || !w->ok) return false;
	Document *d = s->doc;
	for (int i = 0; i < w->n; i++) {
		int k = w->idx[i];
		if (k < 0 || k >= d->nlayers || d->layers[k]->id != w->ids[i]) return false;
		if (!doc_layer_can(d, k, LOCK_ACT_TRANSFORM, false)) return false;
	}
	/* a reopened chain: the layers hold the originals the job warped, the previous result is
	 * dropped (history has it), exactly as engine_transform_apply_quad_layers does */
	struct TfChain *c = s->tf_chain;
	Rect chain_area = rect_make(0, 0, 0, 0);
	if (c && c->resumed) {
		if (!chain_matches(s, w->idx, w->n)) return false; /* the caller puts the result back */
		chain_area = chain_drop_done(s);
	} else {
		engine_transform_chain_drop(s);
		chain_start(s, w->idx, w->n, w->src_rect, w->has_sel);
		c = s->tf_chain;
	}
	if (!rect_is_empty(chain_area)) session_invalidate(s, rect_isect(chain_area, doc_bounds(d)));
	for (int i = 0; i < w->n; i++) {
		int k = w->idx[i];
		session_invalidate_layer(s, d->layers[k]);
		Layer *old = (Layer *)d->layers[k];
		Layer *nl = w->layers[i];
		d->layers[k] = nl;
		w->layers[i] = old;
		if (nl->fx && nl->fx->on) session_refresh_layer_fx_own(s, nl);
		session_invalidate_layer(s, nl);
		if ((nl->fx && nl->fx->on) || nl->kind != LAYER_RASTER)
			session_invalidate(s, rect_isect(w->touched[i], doc_bounds(d)));
	}
	session_refresh_parents_fx(s, w->idx, w->n);
	history_push(s, w->label[0] ? w->label : "Free Transform");
	if (c) {
		c->serial = s->edit_serial;
		memcpy(c->quad, w->quad, sizeof c->quad);
	}
	return true;
}

void engine_transform_bg_free(TfBgWork *w) {
	if (!w) return;
	if (w->has_sel) surface_free(&w->sel);
	for (int i = 0; i < w->n; i++) layer_release(w->layers[i]);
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
