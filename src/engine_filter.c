/* Engine-side filter application on the active layer's pixels or mask (honouring the selection). */
#define PC_MEM_TAG MEM_SCRATCH
#include "engine.h"
#include <stdio.h>
#include <string.h>

static const char FILTER_NO_TARGET[] =
	"Could not apply the filter because the target is hidden, locked or empty.";

bool engine_filter_target_rect(const Session *s, FilterKind k, Rect *out_r, bool *out_masked) {
	if (!s || !s->doc) return false;
	const Document *d = s->doc;
	const Layer *l = doc_active(d);
	if (!l) return false;
	bool masked = session_paints_mask(s, l);
	bool is_smart = !masked && l->kind == LAYER_SMART;
	if (!l->visible || !doc_layer_ancestors_visible(d, d->active) ||
		!doc_layer_can(d, d->active, is_smart ? LOCK_ACT_STYLE : LOCK_ACT_PAINT, masked))
		return false;
	if (!masked && l->kind != LAYER_RASTER && !is_smart) return false;
	const Surface *sf = masked ? &l->mask : &l->pixels;
	bool gen = k == FILTER_CLOUDS || k == FILTER_DIFF_CLOUDS || k == FILTER_FIBERS;
	Rect db = doc_bounds(d);
	Rect extent = (masked || gen) ? db : rect_isect(surface_tile_bounds(sf), rect_union(db, surface_content_bounds(sf)));
	if (rect_is_empty(extent) && !masked && !gen && sf->def[3] > 0.0f) extent = db;
	Rect r = d->has_selection ? rect_isect(sel_bounds(d), rect_isect(extent, db)) : extent;
	if (rect_is_empty(r)) return false;
	if (out_r) *out_r = r;
	if (out_masked) *out_masked = masked;
	return true;
}

bool engine_filter_apply(Session *s, const FilterExParams *pin, bool push_hist, char *err, size_t err_cap) {
	engine_xf_bake_wait(s);
	if (err && err_cap > 0) err[0] = 0;
	if (!s || !s->doc || !pin) return false;
	Layer *l = doc_active_mut(s->doc);
	if (!l) return false;
	engine_bake_offset(s->doc, l); /* the filter rect and the selection are in document coordinates */
	Rect r;
	bool masked = false;
	FilterKind k = pin->base.kind;
	if (!engine_filter_target_rect(s, k, &r, &masked)) {
		if (err && err_cap > 0) snprintf(err, err_cap, "%s", FILTER_NO_TARGET);
		return false;
	}
	Document *d = s->doc;
	l = doc_active_mut(d);
	if (!l) return false;
	FilterExParams p = *pin;
	memcpy(p.fg, s->fg, 16);
	memcpy(p.bg, s->bg, 16);
	if (!masked && l->kind == LAYER_SMART) {
		if (push_hist) layer_smart_add_filter(s, d->active, (int)k, filter_ex_name(k), &p, sizeof p);
		return true;
	}
	Surface *sf = masked ? &l->mask : &l->pixels;
	bool full = filter_ex_needs_full(k);
	if (!push_hist && !full && !rect_is_empty(s->cache.view_rect)) {
		Rect vr = rect_isect(r, s->cache.view_rect);
		if (!rect_is_empty(vr)) r = vr;
	}
	int grow = filter_ex_halo(&p);
	bool gen = k == FILTER_CLOUDS || k == FILTER_DIFF_CLOUDS || k == FILTER_FIBERS;
	Rect dom = (masked || gen) ? doc_bounds(d) : rect_union(doc_bounds(d), r);
	Rect g = full ? dom : rect_isect(rect_make(r.x0 - grow, r.y0 - grow, r.x1 + grow, r.y1 + grow), dom);
	size_t n = (size_t)rect_w(g) * (size_t)rect_h(g);
	size_t m = (size_t)rect_w(r) * (size_t)rect_h(r);
	bool direct_out = !d->has_selection && g.x0 == r.x0 && g.y0 == r.y0 && g.x1 == r.x1 && g.y1 == r.y1;
	int64_t ws_need = (int64_t)(n * 8 * sizeof(float) + (direct_out ? 0 : m * (d->has_selection ? 5 : 4) * sizeof(float)));
	if (!spill_reserve_op(ws_need, err, err_cap)) return false;
	float *in = xmalloc_try(n * 4 * sizeof(float));
	float *out = xmalloc_try(n * 4 * sizeof(float));
	float *write_buf = direct_out ? NULL : xmalloc_try(m * 4 * sizeof(float));
	float *sel = d->has_selection ? xmalloc_try(m * sizeof(float)) : NULL;
	if (!in || !out || (!direct_out && !write_buf) || (d->has_selection && !sel)) {
		xfree(in); xfree(out); xfree(write_buf); xfree(sel);
		spill_release(ws_need);
		if (err && err_cap > 0) snprintf(err, err_cap, "Not enough memory to apply the filter to an area this large.");
		return false;
	}
	surface_read_rgba_region(sf, g, in);
	if (sel) surface_read_mask_region(&d->selection, r, sel);
	FilterPass fp = { in, out, rect_w(g), rect_h(g), g.x0, g.y0, r.x0 - g.x0, r.y0 - g.y0, rect_w(r), rect_h(r) };
	filter_ex_apply(&p, &fp, rect_w(dom), rect_h(dom), dom.x0, dom.y0);
	if (direct_out) {
		if (k != FILTER_CLOUDS && k != FILTER_FIBERS)
			for (size_t i = 0; i < n; i++) out[i * 4 + 3] = in[i * 4 + 3];
		surface_write_rgba_region(sf, r, out);
	} else {
		size_t rw = (size_t)rect_w(r);
		for (int y = 0; y < rect_h(r); y++) {
			for (int x = 0; x < rect_w(r); x++) {
				size_t si = ((size_t)(fp.ry + y) * (size_t)fp.w + (size_t)(fp.rx + x)) * 4;
				size_t di = ((size_t)y * rw + (size_t)x) * 4;
				float cov = sel ? sel[(size_t)y * rw + (size_t)x] : 1.0f;
				for (int c = 0; c < 3; c++) write_buf[di + c] = in[si + c] + (out[si + c] - in[si + c]) * cov;
				write_buf[di + 3] = (k == FILTER_CLOUDS || k == FILTER_FIBERS) ? out[si + 3] : in[si + 3];
				if (sel) write_buf[di + 3] = in[si + 3] + (write_buf[di + 3] - in[si + 3]) * cov;
			}
		}
		surface_write_rgba_region(sf, r, write_buf);
	}
	surface_prune(sf);
	session_invalidate(s, rect_isect(r, doc_bounds(d)));
	session_refresh_layer_fx(s, l);
	if (push_hist) history_push(s, filter_ex_name(k));
	xfree(in); xfree(out); xfree(write_buf); xfree(sel);
	spill_release(ws_need);
	return true;
}

bool engine_filter_apply_gallery(Session *s, const GalleryStack *st, bool push_hist, char *err, size_t err_cap) {
	engine_xf_bake_wait(s);
	if (err && err_cap > 0) err[0] = 0;
	if (!s || !s->doc || !st) return false;
	Layer *l = doc_active_mut(s->doc);
	if (!l) return false;
	engine_bake_offset(s->doc, l);
	Rect r;
	bool masked = false;
	if (!engine_filter_target_rect(s, FILTER_GALLERY, &r, &masked)) {
		if (err && err_cap > 0) snprintf(err, err_cap, "%s", FILTER_NO_TARGET);
		return false;
	}
	Document *d = s->doc;
	l = doc_active_mut(d);
	if (!l) return false;
	if (!masked && l->kind == LAYER_SMART) {
		SmartGalleryBlob blob;
		fg_smart_pack(st, &blob);
		if (push_hist) layer_smart_add_filter(s, d->active, (int)FILTER_GALLERY, "Filter Gallery", &blob, sizeof blob);
		return true;
	}
	Surface *sf = masked ? &l->mask : &l->pixels;
	bool full = fg_stack_is_global(st);
	int grow = fg_stack_reach(st);
	Rect dom = masked ? doc_bounds(d) : rect_union(doc_bounds(d), r);
	Rect g = full ? dom : rect_isect(rect_make(r.x0 - grow, r.y0 - grow, r.x1 + grow, r.y1 + grow), dom);
	size_t n = (size_t)rect_w(g) * (size_t)rect_h(g);
	size_t m = (size_t)rect_w(r) * (size_t)rect_h(r);
	int64_t ws_need = (int64_t)(n * 8 * sizeof(float) + m * (d->has_selection ? 5 : 4) * sizeof(float));
	if (!spill_reserve_op(ws_need, err, err_cap)) return false;
	float *in = xmalloc_try(n * 4 * sizeof(float));
	float *out = xmalloc_try(n * 4 * sizeof(float));
	float *write_buf = xmalloc_try(m * 4 * sizeof(float));
	float *sel = d->has_selection ? xmalloc_try(m * sizeof(float)) : NULL;
	if (!in || !out || !write_buf || (d->has_selection && !sel)) {
		xfree(in); xfree(out); xfree(write_buf); xfree(sel);
		spill_release(ws_need);
		if (err && err_cap > 0) snprintf(err, err_cap, "Not enough memory to apply the filter to an area this large.");
		return false;
	}
	surface_read_rgba_region(sf, g, in);
	if (sel) surface_read_mask_region(&d->selection, r, sel);
	FilterPass fp = { in, out, rect_w(g), rect_h(g), g.x0, g.y0, r.x0 - g.x0, r.y0 - g.y0, rect_w(r), rect_h(r) };
	bool ok = fg_apply_stack(st, &fp, dom.x0, dom.y0, rect_w(dom), rect_h(dom));
	if (!ok) {
		xfree(in); xfree(out); xfree(write_buf); xfree(sel);
		spill_release(ws_need);
		if (err && err_cap > 0) snprintf(err, err_cap, "Not enough memory to apply Filter Gallery.");
		return false;
	}
	size_t rw = (size_t)rect_w(r);
	for (int y = 0; y < rect_h(r); y++) {
		for (int x = 0; x < rect_w(r); x++) {
			size_t si = ((size_t)(fp.ry + y) * (size_t)fp.w + (size_t)(fp.rx + x)) * 4;
			size_t di = ((size_t)y * rw + (size_t)x) * 4;
			float cov = sel ? sel[(size_t)y * rw + (size_t)x] : 1.0f;
			for (int c = 0; c < 3; c++) write_buf[di + c] = in[si + c] + (out[si + c] - in[si + c]) * cov;
			write_buf[di + 3] = in[si + 3];
		}
	}
	surface_write_rgba_region(sf, r, write_buf);
	surface_prune(sf);
	session_invalidate(s, rect_isect(r, doc_bounds(d)));
	session_refresh_layer_fx(s, l);
	if (push_hist) history_push(s, "Filter Gallery");
	xfree(in); xfree(out); xfree(write_buf); xfree(sel);
	spill_release(ws_need);
	return true;
}
