#define PC_MEM_TAG MEM_DOC
#include "engine.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool sel_same_as_hist(const Session *s) {
	if (!s || !s->doc || s->hist_pos < 0 || s->hist_pos >= s->nhist) return false;
	const Document *cur = s->doc;
	const Document *hd = &s->hist[s->hist_pos].doc;
	if (cur->has_selection != hd->has_selection) return false;
	if (!cur->has_selection) return true;
	const Surface *a = &cur->selection, *b = &hd->selection;
	if (a->slots == b->slots && a->defbytes[0] == b->defbytes[0]) return true;
	if (a->may_defer || b->may_defer) return false;
	if (cur->w != hd->w || cur->h != hd->h) return false;
	Rect u = rect_isect(rect_union(surface_tile_bounds(a), surface_tile_bounds(b)), doc_bounds(cur));
	if (rect_is_empty(u)) return a->defbytes[0] == b->defbytes[0];
	size_t nbytes = (size_t)TILE_SIZE * TILE_SIZE;
	for (int ty = tile_of(u.y0); ty <= tile_of(u.y1 - 1); ty++) {
		for (int tx = tile_of(u.x0); tx <= tile_of(u.x1 - 1); tx++) {
			Tile *ta = surface_tile_get(a, tx, ty), *tb = surface_tile_get(b, tx, ty);
			if (ta == tb) continue;
			if (ta && tb) {
				bool pa_pin = false, pb_pin = false;
				const uint8_t *pa = tile_peek_ro(ta, &pa_pin);
				const uint8_t *pb = tile_look(tb, 1, &pb_pin);
				bool eq = memcmp(pa, pb, nbytes) == 0;
				if (pa_pin) tile_unpin(ta);
				if (pb_pin) tile_unpin(tb);
				if (!eq) return false;
			} else {
				Tile *t = ta ? ta : tb;
				uint8_t def = ta ? b->defbytes[0] : a->defbytes[0];
				bool pin = false;
				const uint8_t *p = tile_peek_ro(t, &pin);
				bool eq = true;
				for (size_t i = 0; i < nbytes; i++) if (p[i] != def) { eq = false; break; }
				if (pin) tile_unpin(t);
				if (!eq) return false;
			}
		}
	}
	return true;
}

bool sel_push_if_changed(Session *s, const char *label) {
	if (!s || !s->doc) return false;
	if (sel_same_as_hist(s)) return false;
	s->sel_changed = true;
	history_push(s, label);
	return true;
}

void engine_select_reselect(Session *s) {
	if (!s || !s->doc || s->doc->has_selection) return;
	Document *d = s->doc;
	const Surface *prev = d->has_prev_selection ? &d->prev_selection : NULL;
	if (!prev) {
		for (int i = s->hist_pos - 1; i >= 0; i--) {
			const Document *hd = &s->hist[i].doc;
			if (hd && hd->has_selection) { prev = &hd->selection; break; }
		}
	}
	if (!prev) return;
	surface_assign(&d->selection, prev);
	d->has_selection = true;
	sel_normalize(d);
	sel_push_if_changed(s, "Reselect");
}

/* A selection operation that came back empty-handed: it had no memory for its buffers. */
static void sel_refused(Session *s) {
	if (!rect_is_empty(sel_bounds(s->doc)))
		snprintf(s->status, sizeof s->status, "Not enough free memory to modify this selection");
}

void engine_select_expand(Session *s, float radius) {
	if (!s || !s->doc || !s->doc->has_selection || radius <= 0.0f) return;
	if (rect_is_empty(op_select_expand(s->doc, radius))) { sel_refused(s); return; }
	sel_push_if_changed(s, "Expand Selection");
}

void engine_select_contract(Session *s, float radius, bool canvas_bounds) {
	if (!s || !s->doc || !s->doc->has_selection || radius <= 0.0f) return;
	if (rect_is_empty(op_select_contract(s->doc, radius, canvas_bounds))) { sel_refused(s); return; }
	sel_push_if_changed(s, "Contract Selection");
}

void engine_select_border(Session *s, float width) {
	if (!s || !s->doc || !s->doc->has_selection || width <= 0.0f) return;
	if (rect_is_empty(op_select_border(s->doc, width))) { sel_refused(s); return; }
	sel_push_if_changed(s, "Border Selection");
}

void engine_select_smooth(Session *s, float radius) {
	if (!s || !s->doc || !s->doc->has_selection || radius <= 0.0f) return;
	if (rect_is_empty(op_select_smooth(s->doc, radius))) { sel_refused(s); return; }
	sel_push_if_changed(s, "Smooth Selection");
}

void engine_select_feather(Session *s, float radius, bool canvas_bounds) {
	if (!s || !s->doc || !s->doc->has_selection || radius <= 0.0f) return;
	if (rect_is_empty(op_select_feather(s->doc, radius, canvas_bounds))) { sel_refused(s); return; }
	sel_push_if_changed(s, "Feather Selection");
}

static void sel_bake_active_off(Document *d) {
	const Layer *al = doc_active(d);
	if (al && (al->ox || al->oy)) engine_bake_offset(d, doc_active_mut(d));
}

void engine_select_grow(Session *s, float tolerance) {
	if (!s || !s->doc || !s->doc->has_selection) return;
	sel_bake_active_off(s->doc);
	op_select_grow(s->doc, doc_active(s->doc), tolerance, s->sample_all);
	sel_push_if_changed(s, "Grow Selection");
}

void engine_select_similar(Session *s, float tolerance) {
	if (!s || !s->doc || !s->doc->has_selection) return;
	sel_bake_active_off(s->doc);
	op_select_similar(s->doc, doc_active(s->doc), tolerance, s->sample_all);
	sel_push_if_changed(s, "Similar Selection");
}

void engine_select_color_range(Session *s, const ColorRangeOptions *o) {
	if (!s || !s->doc || !o) return;
	sel_bake_active_off(s->doc);
	/* Photoshop: with a selection active, Color Range looks only inside it */
	op_color_range(s->doc, doc_active(s->doc), o, s->doc->has_selection ? SEL_INTERSECT : SEL_NEW);
	sel_push_if_changed(s, "Color Range");
}

void engine_select_subject(Session *s) {
	if (!s || !s->doc) return;
	if (s->ai_sample_all) session_fx_settle_visible(s); else { int ai = s->doc->active; session_fx_settle_layers(s, &ai, 1); }
	op_select_subject_cached(s->doc, &s->cache, s->ai_sample_all, s->sel_op, s->sel_aa);
	sel_push_if_changed(s, "Select Subject");
}

bool engine_save_selection(Session *s, const char *name, int channel_idx, int op) {
	if (!s || !s->doc) return false;
	Document *d = s->doc;
	const Surface *src = d->has_selection ? &d->selection : NULL;
	if (channel_idx < 0 || channel_idx >= d->nchannels) {
		int idx = doc_add_channel(d, name, src);
		if (idx < 0) return false;
	} else {
		float *cur = xmalloc((size_t)d->w * TILE_SIZE * sizeof(float));
		float *sel = xmalloc((size_t)d->w * TILE_SIZE * sizeof(float));
		for (int y0 = 0; y0 < d->h; y0 += TILE_SIZE) {
			Rect band = rect_make(0, y0, d->w, imin(d->h, y0 + TILE_SIZE));
			size_t bn = (size_t)rect_w(band) * rect_h(band);
			surface_read_mask_region(&d->channels[channel_idx].data, band, cur);
			if (src) surface_read_mask_region(src, band, sel);
			else memset(sel, 0, bn * sizeof(float));
			for (size_t i = 0; i < bn; i++) {
				cur[i] = op == 1 ? fmax2(cur[i], sel[i])
				       : op == 2 ? fmax2(0.0f, cur[i] - sel[i])
				       : op == 3 ? fmin2(cur[i], sel[i])
				       : sel[i];
			}
			surface_write_mask_region(&d->channels[channel_idx].data, band, cur);
		}
		xfree(sel); xfree(cur);
	}
	history_push(s, "Save Selection");
	return true;
}

typedef struct {
	const Surface *sf;
	bool from_alpha;
	bool invert;
} ChanShapeCtx;

static void chan_shape_fn(void *ctx, Rect r, float *out) {
	const ChanShapeCtx *c = (const ChanShapeCtx *)ctx;
	size_t n = (size_t)rect_w(r) * rect_h(r);
	if (c->from_alpha) {
		float *rgba = xmalloc(n * 4 * sizeof(float));
		surface_read_rgba_region(c->sf, r, rgba);
		for (size_t i = 0; i < n; i++) out[i] = rgba[i * 4 + 3];
		xfree(rgba);
	} else {
		surface_read_mask_region(c->sf, r, out);
	}
	if (c->invert) for (size_t i = 0; i < n; i++) out[i] = 1.0f - out[i];
}

bool engine_load_selection(Session *s, int channel_idx, bool invert, SelOp op) {
	if (!s || !s->doc) return false;
	Document *d = s->doc;
	ChanShapeCtx ctx = { NULL, false, invert };
	if (channel_idx >= 0 && channel_idx < d->nchannels) {
		ctx.sf = &d->channels[channel_idx].data;
	} else if (channel_idx == -2) {
		sel_bake_active_off(d);
		const Layer *l = doc_active(d);
		if (!l || !l->has_mask) return false;
		ctx.sf = &l->mask;
	} else {
		sel_bake_active_off(d);
		const Layer *l = doc_active(d);
		if (!l) return false;
		ctx.sf = &l->pixels;
		ctx.from_alpha = true;
	}
	sel_apply_shape(d, doc_bounds(d), chan_shape_fn, &ctx, op);
	sel_push_if_changed(s, "Load Selection");
	return true;
}

/* The refined alpha covers wr only: outside the selection's bounds (plus what the filters reach)
 * it is 0, so neither the work nor the memory scale with the document. */
typedef struct { Rect wr; const float *buf; } RefineShapeCtx;

static void refine_shape_fn(void *ctx, Rect r, float *out) {
	const RefineShapeCtx *c = (const RefineShapeCtx *)ctx;
	int rw = rect_w(r), ww = rect_w(c->wr);
	for (int y = r.y0; y < r.y1; y++)
		memcpy(out + (size_t)(y - r.y0) * rw, c->buf + (size_t)(y - c->wr.y0) * ww + (r.x0 - c->wr.x0), (size_t)rw * sizeof(float));
}

bool engine_select_refine(Session *s, const RefineParams *p, int output_mode) {
	if (!s || !s->doc || !p || !s->doc->has_selection) return false;
	Document *d = s->doc;
	Rect db = doc_bounds(d), sb = sel_bounds(d);
	const int margin = 160; /* guided radius 64 + feather kernel 64 + smooth 12 + decontaminate 6 */
	Rect wr = rect_isect(rect_make(sb.x0 - margin, sb.y0 - margin, sb.x1 + margin, sb.y1 + margin), db);
	if (rect_is_empty(wr)) return false;
	int w = rect_w(wr), h = rect_h(wr);
	size_t n = (size_t)w * h;
	float *alpha = xmalloc(n * sizeof(float));
	surface_read_mask_region(&d->selection, wr, alpha);
	uint8_t *rgba = xmalloc(n * 4);
	op_read_source_region_u8(d, doc_active(d), wr, true, rgba);
	ops_refine_mask(rgba, alpha, w, h, p);
	RefineShapeCtx ctx = { wr, alpha };
	if (output_mode == 0) {
		sel_apply_shape(d, wr, refine_shape_fn, &ctx, SEL_NEW);
		sel_push_if_changed(s, "Select and Mask");
	} else {
		Layer *target = doc_active_mut(d);
		if (output_mode == 2 && target) {
			Layer cp;
			layer_clone(&cp, target);
			cp.id = next_id();
			cp.is_background = false;
			snprintf(cp.name, sizeof cp.name, "%.85s Masked", target->name);
			memset(&cp.locks, 0, sizeof cp.locks);
			d->active = doc_insert_above_active(d, &cp);
			target = doc_active_mut(d);
		}
		if (target) {
			/* the output replaces any mask: hidden everywhere but the refined area */
			float hidden[4] = { 0, 0, 0, 0 };
			surface_free(&target->mask);
			surface_init(&target->mask, pf_make(MODE_GRAYSCALE, SAMPLE_U8, false), hidden);
			target->has_mask = true;
			target->mask_enabled = true;
			surface_write_mask_region(&target->mask, wr, alpha);
			bool decont = p->decontaminate && p->decontam_amount > 0.0f && target->kind == LAYER_RASTER;
			if (decont && d->depth != SAMPLE_U8) {
				snprintf(s->status, sizeof s->status, "Decontaminate Colors skipped: it works on 8-bit documents");
				decont = false;
			}
			if (decont) {
				uint8_t *lrgba = xmalloc(n * 4);
				op_read_source_region_u8(d, target, wr, false, lrgba);
				ops_decontaminate_rgba(lrgba, alpha, w, h, p->decontam_amount);
				float *flt = xmalloc(n * 4 * sizeof(float));
				for (size_t i = 0; i < n * 4; i++) flt[i] = lrgba[i] * (1.0f / 255.0f);
				surface_write_rgba_region(&target->pixels, wr, flt);
				surface_prune(&target->pixels);
				xfree(flt);
				xfree(lrgba);
			}
			sel_none(d);
			s->sel_changed = true;
			session_invalidate(s, db);
			history_push(s, "Select and Mask");
		}
	}
	xfree(rgba);
	xfree(alpha);
	return true;
}
