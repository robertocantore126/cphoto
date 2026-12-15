/* Engine-side filter application on the active layer's pixels or mask (honouring the selection). */
#define PC_MEM_TAG MEM_SCRATCH
#include "engine.h"
#include "trace/trace.h"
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

static void blend_filter_chunk(const FilterPass *fp, const float *sel, FilterKind k, Rect cr, float *wb) {
	size_t rw = (size_t)rect_w(cr);
	bool keep_a = (k != FILTER_CLOUDS && k != FILTER_FIBERS);
	for (int y = 0; y < rect_h(cr); y++) {
		for (int x = 0; x < rect_w(cr); x++) {
			size_t si = ((size_t)(fp->ry + y) * (size_t)fp->w + (size_t)(fp->rx + x)) * 4;
			size_t di = ((size_t)y * rw + (size_t)x) * 4;
			float cov = sel ? sel[(size_t)y * rw + (size_t)x] : 1.0f;
			for (int c = 0; c < 3; c++) wb[di + c] = fp->in[si + c] + (fp->out[si + c] - fp->in[si + c]) * cov;
			float a = keep_a ? fp->in[si + 3] : fp->out[si + 3];
			wb[di + 3] = sel ? fp->in[si + 3] + (a - fp->in[si + 3]) * cov : a;
		}
	}
}

static bool apply_filter_chunked(const Document *d, Surface *sf, const FilterExParams *p, Rect r, Rect dom,
                                 int grow, Interrupt it, char *err, size_t err_cap) {
	PC_ZONE_BEGIN("filter.chunked", CAT_CPU);
	const int CHUNK = 512;
	int cw_max = imin(CHUNK, rect_w(r)), ch_max = imin(CHUNK, rect_h(r));
	size_t max_g = (size_t)(cw_max + 2 * grow) * (size_t)(ch_max + 2 * grow);
	size_t max_m = (size_t)cw_max * (size_t)ch_max;
	int64_t ws_need = (int64_t)(max_g * 8 * sizeof(float) + max_m * (d->has_selection ? 5 : 4) * sizeof(float));
	if (!spill_reserve_op(ws_need, err, err_cap)) { PC_ZONE_END(); return false; }
	float *in = xmalloc_try(max_g * 4 * sizeof(float));
	float *out = xmalloc_try(max_g * 4 * sizeof(float));
	float *wb = xmalloc_try(max_m * 4 * sizeof(float));
	float *sel = d->has_selection ? xmalloc_try(max_m * sizeof(float)) : NULL;
	if (!in || !out || !wb || (d->has_selection && !sel)) {
		xfree(in); xfree(out); xfree(wb); xfree(sel); spill_release(ws_need);
		if (err && err_cap > 0) snprintf(err, err_cap, "Not enough memory for filter chunk buffers.");
		PC_ZONE_END(); return false;
	}
	Surface tmp; surface_clone(&tmp, sf);
	int64_t total_px = (int64_t)rect_w(r) * (int64_t)rect_h(r), done_px = 0;
	bool cancelled = false;
	for (int cy = r.y0; cy < r.y1 && !cancelled; cy += CHUNK) {
		for (int cx = r.x0; cx < r.x1; cx += CHUNK) {
			if (interrupt_cancelled(it)) { cancelled = true; break; }
			Rect cr = rect_make(cx, cy, imin(cx + CHUNK, r.x1), imin(cy + CHUNK, r.y1));
			Rect g = rect_isect(rect_make(cr.x0 - grow, cr.y0 - grow, cr.x1 + grow, cr.y1 + grow), dom);
			surface_read_rgba_region(sf, g, in);
			if (sel) surface_read_mask_region(&d->selection, cr, sel);
			FilterPass fp = { in, out, rect_w(g), rect_h(g), g.x0, g.y0, cr.x0 - g.x0, cr.y0 - g.y0, rect_w(cr), rect_h(cr) };
			filter_ex_apply(p, &fp, rect_w(dom), rect_h(dom), dom.x0, dom.y0);
			blend_filter_chunk(&fp, sel, p->base.kind, cr, wb);
			surface_write_rgba_region(&tmp, cr, wb);
			done_px += (int64_t)rect_w(cr) * (int64_t)rect_h(cr);
			interrupt_progress(it, total_px > 0 ? (float)done_px / (float)total_px : 1.0f);
		}
	}
	xfree(in); xfree(out); xfree(wb); xfree(sel);
	spill_release(ws_need);
	if (cancelled) {
		surface_free(&tmp);
		PC_LOG(PC_LOG_FILTER, "chunked filter cancelled kind=%d", (int)p->base.kind);
		PC_ZONE_END();
		return false;
	}
	surface_free(sf);
	*sf = tmp;
	PC_ZONE_END();
	return true;
}

bool engine_filter_apply_ex(Session *s, const FilterExParams *pin, bool push_hist, Interrupt it, char *err, size_t err_cap) {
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
	if (!full && !cphoto_env_opt_in("CPHOTO_NO_CHUNKED_FILTER") && (int64_t)rect_w(r) * (int64_t)rect_h(r) > 512 * 512) {
		if (!apply_filter_chunked(d, sf, &p, r, dom, grow, it, err, err_cap)) return false;
		surface_prune(sf);
		session_invalidate(s, rect_isect(r, doc_bounds(d)));
		session_refresh_layer_fx(s, l);
		if (push_hist) history_push(s, filter_ex_name(k));
		return true;
	}
	if (interrupt_cancelled(it)) return false;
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
		blend_filter_chunk(&fp, sel, k, r, write_buf);
		surface_write_rgba_region(sf, r, write_buf);
	}
	surface_prune(sf);
	session_invalidate(s, rect_isect(r, doc_bounds(d)));
	session_refresh_layer_fx(s, l);
	if (push_hist) history_push(s, filter_ex_name(k));
	xfree(in); xfree(out); xfree(write_buf); xfree(sel);
	spill_release(ws_need);
	interrupt_progress(it, 1.0f);
	return true;
}

bool engine_filter_apply(Session *s, const FilterExParams *pin, bool push_hist, char *err, size_t err_cap) {
	return engine_filter_apply_ex(s, pin, push_hist, INTERRUPT_NONE, err, err_cap);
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
