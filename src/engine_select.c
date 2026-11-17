#define PC_MEM_TAG MEM_DOC
#include "engine.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
	s->sel_changed = true;
	history_push(s, "Reselect");
}

void engine_select_expand(Session *s, float radius) {
	if (!s || !s->doc || !s->doc->has_selection || radius <= 0.0f) return;
	op_select_expand(s->doc, radius);
	s->sel_changed = true;
	history_push(s, "Expand Selection");
}

void engine_select_contract(Session *s, float radius, bool canvas_bounds) {
	if (!s || !s->doc || !s->doc->has_selection || radius <= 0.0f) return;
	op_select_contract(s->doc, radius, canvas_bounds);
	s->sel_changed = true;
	history_push(s, "Contract Selection");
}

void engine_select_border(Session *s, float width) {
	if (!s || !s->doc || !s->doc->has_selection || width <= 0.0f) return;
	op_select_border(s->doc, width);
	s->sel_changed = true;
	history_push(s, "Border Selection");
}

void engine_select_smooth(Session *s, float radius) {
	if (!s || !s->doc || !s->doc->has_selection || radius <= 0.0f) return;
	op_select_smooth(s->doc, radius);
	s->sel_changed = true;
	history_push(s, "Smooth Selection");
}

void engine_select_feather(Session *s, float radius, bool canvas_bounds) {
	if (!s || !s->doc || !s->doc->has_selection || radius <= 0.0f) return;
	op_select_feather(s->doc, radius, canvas_bounds);
	s->sel_changed = true;
	history_push(s, "Feather Selection");
}

void engine_select_grow(Session *s, float tolerance) {
	if (!s || !s->doc || !s->doc->has_selection) return;
	op_select_grow(s->doc, doc_active(s->doc), tolerance, s->sample_all);
	s->sel_changed = true;
	history_push(s, "Grow Selection");
}

void engine_select_similar(Session *s, float tolerance) {
	if (!s || !s->doc || !s->doc->has_selection) return;
	op_select_similar(s->doc, doc_active(s->doc), tolerance, s->sample_all);
	s->sel_changed = true;
	history_push(s, "Similar Selection");
}

void engine_select_color_range(Session *s, const ColorRangeOptions *o) {
	if (!s || !s->doc || !o) return;
	op_color_range(s->doc, doc_active(s->doc), o, SEL_NEW);
	s->sel_changed = true;
	history_push(s, "Color Range");
}

void engine_select_subject(Session *s) {
	if (!s || !s->doc) return;
	bool had_sel = s->doc->has_selection;
	Rect r = op_select_subject_cached(s->doc, &s->cache, s->ai_sample_all, s->sel_op, s->sel_aa);
	if (!rect_is_empty(r) || (had_sel && !s->doc->has_selection)) {
		s->sel_changed = true;
		history_push(s, "Select Subject");
	}
}

bool engine_save_selection(Session *s, const char *name, int channel_idx, int op) {
	if (!s || !s->doc) return false;
	Document *d = s->doc;
	const Surface *src = d->has_selection ? &d->selection : NULL;
	if (channel_idx < 0 || channel_idx >= d->nchannels) {
		int idx = doc_add_channel(d, name, src);
		if (idx < 0) return false;
	} else {
		Rect db = doc_bounds(d);
		int np = rect_w(db) * rect_h(db);
		float *cur = xmalloc((size_t)np * sizeof(float));
		float *sel = xcalloc((size_t)np, sizeof(float));
		surface_read_mask_region(&d->channels[channel_idx].data, db, cur);
		if (src) surface_read_mask_region(src, db, sel);
		for (int i = 0; i < np; i++) {
			cur[i] = op == 1 ? fmax2(cur[i], sel[i])
			       : op == 2 ? fmax2(0.0f, cur[i] - sel[i])
			       : op == 3 ? fmin2(cur[i], sel[i])
			       : sel[i];
		}
		surface_write_mask_region(&d->channels[channel_idx].data, db, cur);
		xfree(sel); xfree(cur);
	}
	history_push(s, "Save Selection");
	return true;
}

typedef struct {
	int w, h;
	float *buf;
} ChanShapeCtx;

static void chan_shape_fn(void *ctx, Rect r, float *out) {
	const ChanShapeCtx *c = (const ChanShapeCtx *)ctx;
	int rw = rect_w(r), rh = rect_h(r);
	for (int y = 0; y < rh; y++)
		memcpy(out + (size_t)y * rw, c->buf + (size_t)(r.y0 + y) * c->w + r.x0, (size_t)rw * sizeof(float));
}

bool engine_load_selection(Session *s, int channel_idx, bool invert, SelOp op) {
	if (!s || !s->doc) return false;
	Document *d = s->doc;
	Rect db = doc_bounds(d);
	int np = rect_w(db) * rect_h(db);
	float *buf = xmalloc((size_t)np * sizeof(float));
	if (channel_idx >= 0 && channel_idx < d->nchannels) {
		surface_read_mask_region(&d->channels[channel_idx].data, db, buf);
	} else if (channel_idx == -2) {
		Layer *l = doc_active_mut(d);
		if (!l || !l->has_mask) { xfree(buf); return false; }
		surface_read_mask_region(&l->mask, db, buf);
	} else {
		Layer *l = doc_active_mut(d);
		if (!l) { xfree(buf); return false; }
		float *rgba = xmalloc((size_t)np * 4 * sizeof(float));
		surface_read_rgba_region(&l->pixels, db, rgba);
		for (int i = 0; i < np; i++) buf[i] = rgba[i * 4 + 3];
		xfree(rgba);
	}
	if (invert) for (int i = 0; i < np; i++) buf[i] = 1.0f - buf[i];
	ChanShapeCtx ctx = { d->w, d->h, buf };
	sel_apply_shape(d, db, chan_shape_fn, &ctx, op);
	xfree(buf);
	s->sel_changed = true;
	history_push(s, "Load Selection");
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
		s->sel_changed = true;
		history_push(s, "Select and Mask");
	} else {
		Layer *target = doc_active_mut(d);
		if (output_mode == 2 && target) {
			Layer cp;
			layer_clone(&cp, target);
			cp.id = next_id();
			cp.is_background = false;
			snprintf(cp.name, sizeof cp.name, "%.85s Masked", target->name);
			int ins = d->active + 1;
			d->active = doc_insert_layer(d, ins, &cp);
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
