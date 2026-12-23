/* M5: Edit > Content-Aware Fill, as PhotoCraft's content_aware.rs fill with its defaults: the
 * selection is completed patch by patch (inpaint.c, PatchMatch + voting, coarse to fine) from
 * Photoshop's sampling window around it, with the Default colour adaptation; a membrane where
 * nothing in the window can be copied. Not ported: the Auto sampling area (the whole window is
 * the source) and the rotation / scale / mirror variants, which have no options here. */
#define PC_MEM_TAG MEM_DOC
#include "engine.h"
#include "filters.h"
#include "inpaint.h"
#include "paint.h"
#include "raster_defer.h"
#include "trace/arena.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

typedef struct { Surface sel; Rect b; } CafOp;
enum { CAF_NOW = 256 * 256 };

static void caf_free(void *vp) { surface_free(&((CafOp *)vp)->sel); }

static void caf_run(Surface *sf, void *vp) {
	const CafOp *o = vp;
	Rect b = o->b;
	int w = rect_w(b), h = rect_h(b);
	size_t n = (size_t)w * h;
	Arena mem = { 0 };
	float *sel = arena_floats(&mem, n), *img = arena_floats(&mem, n * 4);
	uint8_t *px = arena_try(&mem, n);
	if (!sel || !img || !px) { defer_whole_failed(); arena_free(&mem); return; }
	surface_read_mask_region(&o->sel, b, sel);
	for (size_t i = 0; i < n; i++) px[i] = sel[i] >= 0.5f ? IPX_HOLE : IPX_SOURCE;
	surface_read_rgba_region(sf, b, img);
	InpaintParams p;
	inpaint_params_default(&p);
	p.adapt = inpaint_color_level(1);   /* FillOptions::default: colour adaptation "default" */
	if (!inpaint_complete(w, h, 4, img, px, &p)) {   /* nothing to copy from in the window: the membrane */
		uint8_t *mask = arena_try(&mem, n);
		float *m = arena_floats(&mem, n * 4);
		if (!mask || !m) { defer_whole_failed(); arena_free(&mem); return; }
		for (size_t i = 0; i < n; i++) mask[i] = px[i] == IPX_HOLE;
		poisson_membrane_fill(w, h, 4, img, mask, m);
		for (size_t i = 0; i < n; i++) if (mask[i]) memcpy(img + i * 4, m + i * 4, 4 * sizeof(float));
	}
	for (size_t i = 0; i < n * 4; i++) img[i] = img[i] < 0.0f ? 0.0f : img[i] > 1.0f ? 1.0f : img[i];
	surface_write_rgba_region(sf, b, img);
	arena_free(&mem);
}

/* A pixel at least half selected inside r. */
static bool sel_has_inside(const Surface *sel, Rect r) {
	float *row = xmalloc((size_t)imax(1, rect_w(r)) * sizeof(float));
	bool any = false;
	for (int y = r.y0; y < r.y1 && !any; y++) {
		surface_read_mask_region(sel, rect_make(r.x0, y, r.x1, y + 1), row);
		for (int x = 0; x < rect_w(r) && !any; x++) any = row[x] >= 0.5f;
	}
	xfree(row);
	return any;
}

bool m5_content_aware_fill(Session *s) {
	if (!s || !s->doc) return false;
	Document *d = s->doc;
	int idx = d->active;
	if (idx < 0 || idx >= d->nlayers) return false;
	if (!d->has_selection) { snprintf(s->status, sizeof s->status, "Content-Aware Fill: make a selection first"); return false; }
	session_auto_rasterize(s); /* a placed image becomes pixels first */
	if (!doc_layer_can(d, idx, LOCK_ACT_PAINT, false)) { session_auto_raster_settle(s, false); return false; }
	Layer *l = doc_layer_mut(d, idx);
	if (l->kind != LAYER_RASTER) {
		snprintf(s->status, sizeof s->status, "Content-Aware Fill: rasterize the layer first");
		session_auto_raster_settle(s, false);
		return false;
	}
	engine_bake_offset(d, l); /* the selection is in document coordinates */
	Rect canvas = doc_bounds(d), hole = rect_isect(surface_content_bounds(&d->selection), canvas);
	CafOp o = { .b = inpaint_sampling_window(hole, canvas) };
	if (rect_is_empty(o.b) || !sel_has_inside(&d->selection, hole)) {
		snprintf(s->status, sizeof s->status, "Content-Aware Fill: the selection is empty here");
		session_auto_raster_settle(s, false);
		return false;
	}
	surface_clone(&o.sel, &d->selection);
	if ((int64_t)rect_w(o.b) * rect_h(o.b) <= CAF_NOW) { caf_run(&l->pixels, &o); caf_free(&o); }
	else surface_defer_whole(&l->pixels, o.b, &(WholeOp){ .fn = caf_run, .params = &o, .psize = sizeof o, .free_params = caf_free, .all_tiles = true });
	session_invalidate_layer(s, l);
	history_push(s, "Content-Aware Fill");
	session_auto_raster_settle(s, false);
	snprintf(s->status, sizeof s->status, "Content-Aware Fill: the selection is filled from its surroundings");
	return true;
}

bool session_puppet_warp(Session *s, const PuppetWarpParams *p) {
	if (!s || !s->doc || !p) return false;
	Document *d = s->doc;
	int idx = d->active;
	if (idx < 0 || idx >= d->nlayers) return false;
	session_auto_rasterize(s);
	if (!doc_layer_can(d, idx, LOCK_ACT_PAINT, false)) { session_auto_raster_settle(s, false); return false; }
	Layer *l = doc_layer_mut(d, idx);
	if (l->kind != LAYER_RASTER) {
		snprintf(s->status, sizeof s->status, "Puppet Warp: rasterize the layer first");
		session_auto_raster_settle(s, false);
		return false;
	}
	Rect dirty = op_puppet_warp_layer(d, l, p, INTERP_BICUBIC);
	if (rect_is_empty(dirty)) { session_auto_raster_settle(s, false); return false; }
	session_invalidate(s, dirty);
	session_refresh_layer_fx(s, l);
	history_push(s, "Puppet Warp");
	session_auto_raster_settle(s, false);
	snprintf(s->status, sizeof s->status, "Puppet Warp applied (%d pin%s)", p->npins, p->npins == 1 ? "" : "s");
	return true;
}

bool session_mesh_warp(Session *s, const float cp[16][2]) {
	if (!s || !s->doc || !cp) return false;
	Document *d = s->doc;
	int idx = d->active;
	if (idx < 0 || idx >= d->nlayers) return false;
	session_auto_rasterize(s);
	if (!doc_layer_can(d, idx, LOCK_ACT_PAINT, false)) { session_auto_raster_settle(s, false); return false; }
	Layer *l = doc_layer_mut(d, idx);
	if (l->kind != LAYER_RASTER) {
		snprintf(s->status, sizeof s->status, "Warp: rasterize the layer first");
		session_auto_raster_settle(s, false);
		return false;
	}
	Rect dirty = op_mesh_warp_layer(d, l, cp);
	if (rect_is_empty(dirty)) { session_auto_raster_settle(s, false); return false; }
	session_invalidate(s, dirty);
	session_refresh_layer_fx(s, l);
	history_push(s, "Warp");
	session_auto_raster_settle(s, false);
	snprintf(s->status, sizeof s->status, "Mesh Warp applied");
	return true;
}

void layer_set_color_tag(Session *s, int idx, uint8_t tag) {
	if (!s || !s->doc || tag >= LCOLOR_COUNT) return;
	Document *d = s->doc;
	if (idx < 0 || idx >= d->nlayers) idx = d->active;
	if (idx < 0 || idx >= d->nlayers) return;
	bool changed = false;
	if (layer_is_selected(d, idx) && layer_selected_count(d) > 1) {
		for (int i = 0; i < d->nlayers; i++) {
			if (layer_is_selected(d, i) && d->layers[i]->color_tag != tag) {
				doc_layer_meta_mut(d, i)->color_tag = tag;
				changed = true;
			}
		}
	} else if (d->layers[idx]->color_tag != tag) {
		doc_layer_meta_mut(d, idx)->color_tag = tag;
		changed = true;
	}
	if (changed) history_push(s, "Set Layer Color");
}

bool session_copy_color_grade(Session *s) {
	if (!s || !s->doc) return false;
	const Document *d = s->doc;
	const Layer *l = doc_active((Document *)d);
	if (!l || l->kind != LAYER_RASTER) {
		snprintf(s->status, sizeof s->status, "Copy Color Grade: select a raster layer");
		return false;
	}
	if (!op_color_grade_extract_layer(d, l, true, &s->color_grade)) {
		snprintf(s->status, sizeof s->status, "Copy Color Grade: layer has no opaque pixels");
		return false;
	}
	snprintf(s->status, sizeof s->status, "Copied color grade & %d-color palette from '%s'",
		s->color_grade.npalette, s->color_grade.source_name);
	return true;
}

bool session_apply_color_grade(Session *s, const ColorGrade *grade, ColorMatchMode mode,
	float luminance, float intensity, float fade, float palette_smooth, bool neutralize) {
	if (!s || !s->doc || !grade || !grade->valid) return false;
	Document *d = s->doc;
	int idx = d->active;
	if (idx < 0 || idx >= d->nlayers) return false;
	session_auto_rasterize(s);
	if (!doc_layer_can(d, idx, LOCK_ACT_PAINT, false)) { session_auto_raster_settle(s, false); return false; }
	Layer *l = doc_layer_mut(d, idx);
	if (l->kind != LAYER_RASTER) {
		snprintf(s->status, sizeof s->status, "Match Color: rasterize the layer first");
		session_auto_raster_settle(s, false);
		return false;
	}
	Rect dirty = op_color_grade_apply(d, l, grade, mode, luminance, intensity, fade, palette_smooth, neutralize);
	if (rect_is_empty(dirty)) { session_auto_raster_settle(s, false); return false; }
	session_invalidate(s, dirty);
	session_refresh_layer_fx(s, l);
	const char *hname = mode == COLOR_MATCH_PALETTE ? "Match Palette"
		: (mode == COLOR_MATCH_HISTOGRAM ? "Histogram Match" : "Match Color");
	history_push(s, hname);
	session_auto_raster_settle(s, false);
	snprintf(s->status, sizeof s->status, "%s applied from '%s'", hname, grade->source_name);
	return true;
}
