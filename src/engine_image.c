/* Image menu operations (UX1, port of photocraft-engine image_cmds.rs & mode_cmds.rs). */
#define PC_MEM_TAG MEM_DOC
#include "raster_defer.h"
#include "engine.h"
#include "engine_fx_later.h"
#include "ops_recipe.h"
#include "ops_vector.h"
#include "psd_fx.h"
#include <stdio.h>
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

void engine_bake_offset(const Document *d, Layer *l) {
	if (!l || (!l->ox && !l->oy)) return;
	int dx = l->ox, dy = l->oy;
	if (l->kind == LAYER_RASTER) { if (l->recipe) ops_recipe_commit_deferred(l); surface_defer_shift(&l->pixels, dx, dy); }
	else if (l->kind == LAYER_SMART) {
		surface_defer_shift(&l->pixels, dx, dy);
		layer_smart_offset(l, dx, dy);
	} else if (l->kind == LAYER_TEXT && l->text) {
		surface_defer_shift(&l->pixels, dx, dy);
		text_translate(layer_text_mut(l), (double)dx, (double)dy);
	} else if (l->kind == LAYER_SHAPE && l->shape) {
		surface_defer_shift(&l->pixels, dx, dy);
		shape_translate(layer_shape_mut(l), (float)dx, (float)dy);
	}
	if (l->has_mask) surface_defer_shift(&l->mask, dx, dy);
	layer_fill_translate(l, dx, dy);
	if (l->fx && l->fx->has_ref) {
		Fx *fx = layer_fx_mut(l);
		fx->ref[0] += dx;
		fx->ref[1] += dy;
	}
	l->ox = l->oy = 0;
	bool sm_rebuilt = false;
	if (d && l->kind == LAYER_SMART) sm_rebuilt = layer_smart_after_move(d, l);
	else if (d && l->kind == LAYER_SHAPE && l->shape) sm_rebuilt = layer_shape_after_move(d, l, dx, dy);
	if (d && (sm_rebuilt || layer_fx_needs_rebuild_on_move(d, l))) {
		layer_rebuild_fx(d, l);
	} else if (l->fx_stack) {
		FxStack *st = layer_fx_stack_mut(l);
		for (int i = 0; i < st->next; i++) surface_defer_shift(&st->ext[i].pixels, dx, dy);
		for (int i = 0; i < st->nover; i++) surface_defer_shift(&st->over[i].pixels, dx, dy);
	}
}

/* A retained Move offset is exact while it stays on the layer; a file has no field for it, so
 * every layer is put back in place before a native save or a duplicate writes raw tiles. */
void engine_bake_all_offsets(Document *d) {
	if (!d) return;
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *c = d->layers[i];
		if (!c->ox && !c->oy) continue;
		engine_bake_offset(d, doc_layer_mut(d, i));
	}
}

void session_resize_cache(Session *s) {
	if (!s || !s->doc) return;
	cache_free(&s->cache);
	cache_init(&s->cache, s->doc->w, s->doc->h);
}

static void rebuild_all_smart(Session *s) {
	Document *d = s->doc;
	for (int i = 0; i < d->nlayers; i++) {
		LayerKind k = d->layers[i]->kind;
		if (k != LAYER_SMART && k != LAYER_TEXT && k != LAYER_SHAPE) continue; /* making it writable would load it */
		Layer *l = doc_layer_mut(d, i);
		if (l->kind == LAYER_SMART && l->smart) smart_rebuild_layer(d, l);
		else if (l->kind == LAYER_TEXT && l->text) layer_text_rebuild(s, l);
		else if (l->kind == LAYER_SHAPE && l->shape) layer_shape_rebuild(d, l);
	}
}

static void scale_fx_styles(Fx *fx, float k) {
	if (!fx || k == 1.0f || k <= 0.0f) return;
	for (int i = 0; i < fx->n; i++) {
		FxEffect *e = &fx->e[i];
		e->distance *= k;
		e->size *= k;
	}
}

/* A hidden layer still in the file: a change waits with it. */
static bool is_pending_raster(const Layer *l) { return l->kind == LAYER_RASTER && layer_is_pending(l) && !l->ox && !l->oy; }

typedef struct { double sx, sy; ResampleMode mode; Rect canvas; } ResizeLater;
static void resize_later(Layer *l, void *vp) {
	const ResizeLater *q = vp;
	op_resize_surface_deferred(&l->pixels, q->sx, q->sy, q->mode, q->canvas);
	if (l->has_mask) op_resize_surface_deferred(&l->mask, q->sx, q->sy, RESAMPLE_BILINEAR, q->canvas);
}

bool session_image_size(Session *s, int nw, int nh, float dpi, bool resample, ResampleMode mode, bool scale_styles) {
	if (!s || !s->doc) return false;
	Document *d = s->doc; ops_recipe_commit_doc_deferred(d);
	nw = iclamp(nw, 1, 300000);
	nh = iclamp(nh, 1, 300000);
	dpi = fclamp(dpi, 1.0f, 10000.0f);
	float old_dpi = d->dpi > 0.0f ? d->dpi : 72.0f;
	if (!resample) {
		if (fabsf(d->dpi - dpi) < 1e-4f) return false;
		d->dpi = dpi;
		double ds = (double)old_dpi / (double)dpi;
		engine_warm_bounds(d);
	for (int i = 0; i < d->nlayers; i++) {
			Layer *l = doc_layer_mut(d, i);
			if (l->kind == LAYER_TEXT && l->text) {
				TextData *td = layer_text_mut(l);
				for (int m = 0; m < 4; m++) td->mat[m] *= ds;
				layer_text_rebuild(s, l);
			}
		}
		history_push(s, "Image Size");
		return true;
	}
	d->dpi = dpi;
	if (nw == d->w && nh == d->h) {
		double ds = (double)old_dpi / (double)dpi;
		if (fabs(ds - 1.0) > 1e-5) {
			for (int i = 0; i < d->nlayers; i++) {
				Layer *l = doc_layer_mut(d, i);
				if (l->kind == LAYER_TEXT && l->text) {
					TextData *td = layer_text_mut(l);
					for (int m = 0; m < 4; m++) td->mat[m] *= ds;
					layer_text_rebuild(s, l);
				}
			}
		}
		history_push(s, "Image Size");
		return true;
	}
	double sx = (double)nw / (double)imax(d->w, 1);
	double sy = (double)nh / (double)imax(d->h, 1);
	double dpi_scale = (double)old_dpi / (double)dpi;
	Homography hs = {{ sx, 0.0, 0.0, 0.0, sy, 0.0, 0.0, 0.0, 1.0 }};
	int64_t ws_need = (int64_t)nw * (int64_t)nh * 16LL;
	char err_buf[256] = "";
	if (!spill_reserve_op(ws_need, err_buf, sizeof err_buf)) return false;
	float k = (float)((sx + sy) * 0.5);
	Rect canvas = doc_bounds(d);
	for (int i = 0; i < d->nlayers; i++) {
		if (is_pending_raster(d->layers[i])) {
			ResizeLater *q = xmalloc(sizeof *q);
			*q = (ResizeLater){ sx, sy, mode, canvas };
			Layer *m = doc_layer_meta_mut(d, i);
			if (layer_lazy_then(m, resize_later, q, op_scaled_rect(m->lazy->bounds, sx, sy))) {
				if (scale_styles && m->fx) scale_fx_styles(layer_fx_mut(m), k);
				continue;
			}
		}
		Layer *l = doc_layer_mut(d, i);
		engine_bake_offset(d, l);
		if (l->kind == LAYER_RASTER) {
			op_resize_surface_deferred(&l->pixels, sx, sy, mode, canvas);
		} else if (l->kind == LAYER_SMART && l->smart) {
			SmartData *sd = layer_smart_mut(l);
			for (int q = 0; q < 4; q++) { sd->quad[q][0] *= sx; sd->quad[q][1] *= sy; }
			if (sd->has_filter_mask) {
				Surface ms;
				op_resize_surface_in_canvas(&ms, &sd->filter_mask, sx, sy, RESAMPLE_BILINEAR, canvas);
				surface_free(&sd->filter_mask);
				sd->filter_mask = ms;
			}
		} else if (l->kind == LAYER_TEXT && l->text) {
			TextData *td = layer_text_mut(l);
			if (!td->has_persp) {
				td->x *= sx; td->y *= sy;
				td->mat[0] *= sx * dpi_scale; td->mat[2] *= sx * dpi_scale;
				td->mat[1] *= sy * dpi_scale; td->mat[3] *= sy * dpi_scale;
			} else {
				for (int m = 0; m < 4; m++) td->mat[m] *= dpi_scale;
				text_apply_homography(td, &hs);
			}
		} else if (l->kind == LAYER_SHAPE && l->shape) {
			shape_transform(layer_shape_mut(l), &hs, true);
		}
		if (l->has_mask) {
			op_resize_surface_deferred(&l->mask, sx, sy, RESAMPLE_BILINEAR, canvas);
		}
		if (scale_styles && l->fx) scale_fx_styles(layer_fx_mut(l), k);
	}
	if (d->has_selection) {
		Surface scaled;
		op_resize_surface_in_canvas(&scaled, &d->selection, sx, sy, RESAMPLE_BILINEAR, canvas);
		surface_free(&d->selection);
		d->selection = scaled;
		sel_normalize(d);
		s->sel_changed = true;
	}
	d->w = nw;
	d->h = nh;
	session_fx_carry_warp(s, &(Homography){{ sx, 0, 0, 0, sy, 0, 0, 0, 1 }});
	rebuild_all_smart(s);
	session_refresh_all_fx(s);
	session_resize_cache(s);
	history_push(s, "Image Size");
	spill_release(ws_need);
	return true;
}

static void ext_rgba(const Session *s, ExtColorKind ext, float rgba[4]) {
	switch (ext) {
	case EXT_FOREGROUND: memcpy(rgba, s->fg, 16); break;
	case EXT_WHITE: rgba[0] = rgba[1] = rgba[2] = rgba[3] = 1.0f; break;
	case EXT_BLACK: rgba[0] = rgba[1] = rgba[2] = 0.0f; rgba[3] = 1.0f; break;
	case EXT_GRAY: rgba[0] = rgba[1] = rgba[2] = 0.5f; rgba[3] = 1.0f; break;
	case EXT_TRANSPARENT: memset(rgba, 0, 16); break;
	default: memcpy(rgba, s->bg, 16); break;
	}
}

/* r of dst with the colour vp under it. */
static void colour_under(Surface *dst, const Surface *src, Rect r, const void *vp) {
	(void)src;
	const float *px = vp;
	int n = pf_channels(dst->fmt), a = n - 1;
	float pa = px[a];
	size_t np = (size_t)rect_w(r) * rect_h(r);
	float *d = xmalloc(np * n * sizeof(float));
	surface_read_region(dst, r, d);
	for (size_t i = 0; i < np; i++) {
		float *p = d + i * n;
		float ta = p[a], oa = ta + pa * (1.0f - ta);
		for (int c = 0; c < a; c++) p[c] = oa > 0.0f ? (p[c] * ta + px[c] * pa * (1.0f - ta)) / oa : 0.0f;
		p[a] = oa;
	}
	surface_write_region(dst, r, d);
	xfree(d);
}

static void fill_bg_extension(Surface *surf, Rect canvas, Rect old, const float rgba[4]) {
	float px[MAX_CHANNELS] = { 0 };
	pf_from_rgba(surf->fmt, rgba, px);
	Rect keep = rect_is_empty(old) ? old : rect_isect(rect_isect(surface_content_bounds(surf), old), canvas);
	Rect strips[4];
	int ns = 0;
	if (rect_is_empty(keep)) {
		strips[ns++] = canvas;
	} else {
		strips[ns++] = rect_make(canvas.x0, canvas.y0, canvas.x1, keep.y0);
		strips[ns++] = rect_make(canvas.x0, keep.y1, canvas.x1, canvas.y1);
		strips[ns++] = rect_make(canvas.x0, keep.y0, keep.x0, keep.y1);
		strips[ns++] = rect_make(keep.x1, keep.y0, canvas.x1, keep.y1);
	}
	for (int s = 0; s < ns; s++) {
		Rect r = strips[s];
		if (rect_is_empty(r)) continue;
		if (!surf->fmt.alpha || !surface_has_tiles_in(surf, r)) {
			surface_fill_rect(surf, r, px);
			continue;
		}
		DeferOp op = { .fn = colour_under, .params = px, .psize = sizeof px, .all_tiles = true, .cheap = true, .sampled = true };
		surface_defer_op(surf, r, &op);
	}
	defer_fill(surf);
}

static bool map_pending(Document *d, int i, PixMap m, const Rect *clip) {
	return is_pending_raster(d->layers[i]) && layer_lazy_map(doc_layer_meta_mut(d, i), m, clip);
}

static void translate_doc(Document *d, int dx, int dy) {
	if (!dx && !dy) return;
	for (int i = 0; i < d->nlayers; i++) {
		if (map_pending(d, i, (PixMap){ 1, 0, -dx, 0, 1, -dy }, NULL)) {
			const Layer *c = d->layers[i];
			if (c->fx && c->fx->has_ref) { Fx *fx = layer_fx_mut(doc_layer_meta_mut(d, i)); fx->ref[0] += dx; fx->ref[1] += dy; }
			continue;
		}
		Layer *l = doc_layer_mut(d, i);
		engine_bake_offset(d, l);
		if (l->kind == LAYER_RASTER) { if (l->recipe) ops_recipe_commit_deferred(l); surface_defer_shift(&l->pixels, dx, dy); }
		else if (l->kind == LAYER_SMART) {
			surface_defer_shift(&l->pixels, dx, dy);
			layer_smart_offset(l, dx, dy);
		} else if (l->kind == LAYER_TEXT && l->text) {
			surface_defer_shift(&l->pixels, dx, dy);
			text_translate(layer_text_mut(l), (double)dx, (double)dy);
		} else if (l->kind == LAYER_SHAPE && l->shape) {
			surface_defer_shift(&l->pixels, dx, dy);
			shape_translate(layer_shape_mut(l), (float)dx, (float)dy);
		}
		if (l->has_mask) surface_defer_shift(&l->mask, dx, dy);
		if (l->fx && l->fx->has_ref) {
			Fx *fx = layer_fx_mut(l);
			fx->ref[0] += dx;
			fx->ref[1] += dy;
		}
	}
	if (d->has_selection) surface_defer_shift(&d->selection, dx, dy);
	/* saved alpha channels are document pixels too: Load Selection reads them in place */
	for (int i = 0; i < d->nchannels; i++) surface_defer_shift(&d->channels[i].data, dx, dy);
}

void engine_doc_translate(Document *d, int dx, int dy) { translate_doc(d, dx, dy); }

static void unlock_background_layer(Layer *bg) {
	if (!bg || !bg->is_background) return;
	bg->is_background = false;
	bg->locks.position = false;
	bg->locks.transparent = false;
	snprintf(bg->name, sizeof bg->name, "Layer 0");
}

bool session_canvas_size(Session *s, int nw, int nh, int ax, int ay, ExtColorKind ext) {
	if (!s || !s->doc) return false;
	Document *d = s->doc; ops_recipe_commit_doc_deferred(d);
	nw = iclamp(nw, 1, 300000);
	nh = iclamp(nh, 1, 300000);
	ax = iclamp(ax, 0, 2);
	ay = iclamp(ay, 0, 2);
	int ow = d->w, oh = d->h;
	if (nw == ow && nh == oh) return false;
	int dx = (int)llround((double)(nw - ow) * (ax * 0.5));
	int dy = (int)llround((double)(nh - oh) * (ay * 0.5));
	uint8_t *keep = session_fx_movable(s, rect_xywh(-dx, -dy, nw, nh), false);
	translate_doc(d, dx, dy);
	d->w = nw;
	d->h = nh;
	float rgba[4];
	ext_rgba(s, ext, rgba);
	bool grew = nw > ow || nh > oh;
	for (int i = 0; i < d->nlayers; i++) {
		if (!d->layers[i]->is_background) continue; /* making it writable would load it */
		Layer *l = doc_layer_mut(d, i);
		if (ext == EXT_TRANSPARENT && grew) unlock_background_layer(l);
		else if (rgba[3] > 0.0f && l->kind == LAYER_RASTER)
			fill_bg_extension(&l->pixels, doc_bounds(d), rect_xywh(dx, dy, ow, oh), rgba);
		break;
	}
	sel_normalize(d);
	s->sel_changed = true;
	rebuild_all_smart(s);
	session_fx_moved(s, keep, dx, dy);
	session_resize_cache(s);
	history_push(s, "Canvas Size");
	return true;
}

static bool apply_crop_rect(Session *s, Rect r, bool delete_pixels, bool keep_background) {
	if (!s || !s->doc || rect_is_empty(r)) return false;
	Document *d = s->doc;
	int ow = d->w, oh = d->h;
	uint8_t *keep = session_fx_movable(s, r, delete_pixels);
	bool extends = r.x0 < 0 || r.y0 < 0 || r.x1 > ow || r.y1 > oh;
	for (int i = 0; i < d->nlayers; i++) {
		if (is_pending_raster(d->layers[i])) {
			if (!delete_pixels || (!d->layers[i]->has_mask && map_pending(d, i, (PixMap){ 1, 0, 0, 0, 1, 0 }, &r))) continue;
		}
		Layer *l = doc_layer_mut(d, i);
		engine_bake_offset(d, l);
		if (delete_pixels && l->kind == LAYER_RASTER) surface_defer_crop(&l->pixels, r);
	}
	if (delete_pixels)
		for (int i = 0; i < d->nchannels; i++) surface_defer_crop(&d->channels[i].data, r);
	translate_doc(d, -r.x0, -r.y0);
	d->w = rect_w(r);
	d->h = rect_h(r);
	if (extends) {
		float bg[4] = { s->bg[0], s->bg[1], s->bg[2], 1.0f };
		for (int i = 0; i < d->nlayers; i++) {
			if (!d->layers[i]->is_background) continue; /* making it writable would load it */
			Layer *l = doc_layer_mut(d, i);
			if (!delete_pixels && !keep_background) unlock_background_layer(l);
			else if (l->kind == LAYER_RASTER)
				fill_bg_extension(&l->pixels, doc_bounds(d), rect_xywh(-r.x0, -r.y0, ow, oh), bg);
			break;
		}
	}
	sel_none(d);
	s->sel_changed = true;
	rebuild_all_smart(s);
	session_fx_moved(s, keep, -r.x0, -r.y0);
	session_resize_cache(s);
	return true;
}

bool session_crop_rect(Session *s, Rect r, bool delete_pixels, bool keep_background, const char *label) {
	if (!apply_crop_rect(s, r, delete_pixels, keep_background)) return false;
	history_push(s, label ? label : "Crop");
	return true;
}

static PixMap turn_map(int ow, int oh, int turns) {
	return turns == 1 ? (PixMap){ 0, 1, 0, -1, 0, oh - 1 }
		: turns == 2 ? (PixMap){ -1, 0, ow - 1, 0, -1, oh - 1 }
		: (PixMap){ 0, -1, ow - 1, 1, 0, 0 };
}

static void rotate_surface_90(Surface *sf, int ow, int oh, int turns) {
	surface_defer_map(sf, turn_map(ow, oh, turns), NULL);
	defer_fill(sf);
}

bool session_rotate_canvas_90(Session *s, int turns_cw) {
	if (!s || !s->doc) return false;
	int turns = ((turns_cw % 4) + 4) % 4;
	if (turns == 0) return false;
	Document *d = s->doc;
	int ow = d->w, oh = d->h;
	Homography rh = turns == 1
		? (Homography){{ 0.0, -1.0, (double)oh, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0 }}
		: (turns == 2
			? (Homography){{ -1.0, 0.0, (double)ow, 0.0, -1.0, (double)oh, 0.0, 0.0, 1.0 }}
			: (Homography){{ 0.0, 1.0, 0.0, -1.0, 0.0, (double)ow, 0.0, 0.0, 1.0 }});
	for (int i = 0; i < d->nlayers; i++) {
		if (map_pending(d, i, turn_map(ow, oh, turns), NULL)) continue;
		Layer *l = doc_layer_mut(d, i);
		engine_bake_offset(d, l);
		if (l->kind == LAYER_RASTER) { if (l->recipe) ops_recipe_commit_deferred(l); rotate_surface_90(&l->pixels, ow, oh, turns); }
		else if (l->kind == LAYER_SMART && l->smart) {
			SmartData *sd = layer_smart_mut(l);
			for (int q = 0; q < 4; q++) {
				double x = sd->quad[q][0], y = sd->quad[q][1];
				if (turns == 1) { sd->quad[q][0] = (double)oh - y; sd->quad[q][1] = x; }
				else if (turns == 2) { sd->quad[q][0] = (double)ow - x; sd->quad[q][1] = (double)oh - y; }
				else { sd->quad[q][0] = y; sd->quad[q][1] = (double)ow - x; }
			}
			if (sd->has_filter_mask) rotate_surface_90(&sd->filter_mask, ow, oh, turns);
		} else if (l->kind == LAYER_TEXT && l->text) {
			text_apply_homography(layer_text_mut(l), &rh);
		} else if (l->kind == LAYER_SHAPE && l->shape) {
			shape_transform(layer_shape_mut(l), &rh, false);
		}
		if (l->has_mask) rotate_surface_90(&l->mask, ow, oh, turns);
	}
	if (d->has_selection) {
		rotate_surface_90(&d->selection, ow, oh, turns);
		sel_normalize(d);
		s->sel_changed = true;
	}
	if (turns & 1) { d->w = oh; d->h = ow; }
	session_fx_carry_map(s, turn_map(ow, oh, turns), NULL);
	rebuild_all_smart(s);
	session_refresh_all_fx(s);
	session_resize_cache(s);
	history_push(s, turns == 1 ? "Rotate Canvas 90 CW" : turns == 2 ? "Rotate Canvas 180" : "Rotate Canvas 90 CCW");
	return true;
}

typedef struct { Homography h; InterpMode interp; } RotateLater;
static void rotate_later(Layer *l, void *vp) {
	const RotateLater *q = vp;
	Surface rot;
	op_warp_surface_deferred(&rot, &l->pixels, surface_content_bounds(&l->pixels), &q->h, q->interp, true);
	surface_free(&l->pixels);
	l->pixels = rot;
	if (l->has_mask) op_warp_mask_deferred(&l->mask, &q->h, q->interp);
}

static bool rotate_doc_geom(Session *s, double deg_cw, InterpMode interp, Homography *out_h) {
	if (!s || !s->doc || !isfinite(deg_cw)) return false;
	double rem = fmod(deg_cw, 360.0);
	if (rem < 0.0) rem += 360.0;
	if (fabs(rem) < 1e-9 || fabs(rem - 360.0) < 1e-9) return false;
	Document *d = s->doc;
	double rad = deg_cw * (M_PI / 180.0), sn = sin(rad), cs = cos(rad);
	double ow = d->w, oh = d->h;
	int nw = imax(1, (int)ceil(ow * fabs(cs) + oh * fabs(sn) - 1e-6));
	int nh = imax(1, (int)ceil(ow * fabs(sn) + oh * fabs(cs) - 1e-6));
	double cx = ow * 0.5, cy = oh * 0.5, nx = nw * 0.5, ny = nh * 0.5;
	Homography h = {{ cs, -sn, nx - (cs * cx - sn * cy), sn, cs, ny - (sn * cx + cs * cy), 0.0, 0.0, 1.0 }};
	float bg[4] = { s->bg[0], s->bg[1], s->bg[2], 1.0f };
	engine_warm_bounds(d);
	for (int i = 0; i < d->nlayers; i++) {
		if (is_pending_raster(d->layers[i]) && !d->layers[i]->is_background) {
			RotateLater *q = xmalloc(sizeof *q);
			*q = (RotateLater){ h, interp };
			if (layer_lazy_then(doc_layer_meta_mut(d, i), rotate_later, q, rect_make(0, 0, nw, nh))) continue;
		}
		Layer *l = doc_layer_mut(d, i);
		engine_bake_offset(d, l);
		if (l->kind == LAYER_RASTER) {
			Rect sb = surface_content_bounds(&l->pixels);
			Surface rot;
			op_warp_surface_deferred(&rot, &l->pixels, sb, &h, interp, true);
			if (l->is_background) fill_bg_extension(&rot, rect_make(0, 0, nw, nh), rect_make(0, 0, 0, 0), bg);
			surface_free(&l->pixels);
			l->pixels = rot;
		} else if (l->kind == LAYER_SMART && l->smart) {
			SmartData *sd = layer_smart_mut(l);
			for (int q = 0; q < 4; q++) {
				double nx = sd->quad[q][0], ny = sd->quad[q][1];
				homography_apply(&h, nx, ny, &sd->quad[q][0], &sd->quad[q][1]);
			}
			if (sd->has_filter_mask) op_warp_mask_deferred(&sd->filter_mask, &h, interp);
		} else if (l->kind == LAYER_TEXT && l->text) {
			text_apply_homography(layer_text_mut(l), &h);
		} else if (l->kind == LAYER_SHAPE && l->shape) {
			shape_transform(layer_shape_mut(l), &h, false);
		}
		if (l->has_mask) op_warp_mask_deferred(&l->mask, &h, interp);
	}
	if (d->has_selection) {
		op_warp_mask_deferred(&d->selection, &h, INTERP_BILINEAR);
		sel_normalize(d);
		s->sel_changed = true;
	}
	d->w = nw;
	d->h = nh;
	session_fx_carry_warp(s, &h);
	rebuild_all_smart(s);
	if (out_h) *out_h = h;
	return true;
}

bool session_rotate_canvas_arbitrary(Session *s, double deg_cw, InterpMode interp) {
	if (!rotate_doc_geom(s, deg_cw, interp, NULL)) return false;
	session_refresh_all_fx(s);
	session_resize_cache(s);
	history_push(s, "Rotate Canvas");
	return true;
}

bool engine_crop_with_angle(Session *s, Rect r, double frame_deg_cw, bool delete_pixels, InterpMode interp) {
	if (!s || !s->doc || rect_is_empty(r)) return false;
	Document *d = s->doc;
	double cw = rect_w(r), ch = rect_h(r);
	if (fabs(frame_deg_cw) > 1e-4) {
		if (!delete_pixels) {
			for (int i = 0; i < d->nlayers; i++)
				if (d->layers[i]->is_background) unlock_background_layer(doc_layer_mut(d, i));
		}
		Homography h;
		if (rotate_doc_geom(s, -frame_deg_cw, interp, &h)) {
			double rx = (r.x0 + r.x1) * 0.5, ry = (r.y0 + r.y1) * 0.5, ncx = rx, ncy = ry;
			homography_apply(&h, rx, ry, &ncx, &ncy);
			int x0 = (int)llround(ncx - cw * 0.5), y0 = (int)llround(ncy - ch * 0.5);
			r = rect_xywh(x0, y0, (int)llround(cw), (int)llround(ch));
		}
	}
	if (!apply_crop_rect(s, r, delete_pixels, false)) return false;
	history_push(s, "Crop");
	return true;
}

bool session_trim(Session *s, TrimBasedOn based, bool top, bool bottom, bool left, bool right) {
	if (!s || !s->doc) return false;
	session_fx_settle(s);
	Document *d = s->doc;
	int w = d->w, h = d->h;
	float ref[4] = { 0 };
	if (based == TRIM_TOP_LEFT) compose_region(d, rect_make(0, 0, 1, 1), ref);
	else if (based == TRIM_BOTTOM_RIGHT) compose_region(d, rect_make(w - 1, h - 1, w, h), ref);
	float half = d->depth == SAMPLE_U8 ? 0.5f / 255.0f : d->depth == SAMPLE_U16 ? 0.5f / 65535.0f : 0.0f;
	float *rowbuf = xmalloc((size_t)w * TILE_SIZE * 4 * sizeof(float));
	int bx0 = w, by0 = h, bx1 = -1, by1 = -1;
	for (int y0 = 0; y0 < h; y0 += TILE_SIZE) {
		int y1 = imin(y0 + TILE_SIZE, h);
		compose_region(d, rect_make(0, y0, w, y1), rowbuf);
		for (int y = y0; y < y1; y++) {
			const float *p = rowbuf + (size_t)(y - y0) * w * 4;
			for (int x = 0; x < w; x++, p += 4) {
				bool diff = false;
				if (based == TRIM_TRANSPARENT) {
					diff = half > 0.0f ? (p[3] >= half) : (p[3] > 0.0f);
				} else {
					if (fabsf(p[3] - ref[3]) > 0.5f / 255.0f) diff = true;
					else for (int c = 0; c < 3; c++)
						if (fabsf(p[c] * p[3] - ref[c] * ref[3]) > 0.5f / 255.0f) diff = true;
				}
				if (diff) {
					if (x < bx0) bx0 = x;
					if (y < by0) by0 = y;
					if (x + 1 > bx1) bx1 = x + 1;
					if (y + 1 > by1) by1 = y + 1;
				}
			}
		}
	}
	xfree(rowbuf);
	if (bx1 <= bx0 || by1 <= by0) return false;
	Rect r = rect_make(left ? bx0 : 0, top ? by0 : 0, right ? bx1 : w, bottom ? by1 : h);
	if (r.x0 == 0 && r.y0 == 0 && r.x1 == w && r.y1 == h) return false;
	return session_crop_rect(s, r, true, true, "Trim");
}

bool session_reveal_all(Session *s) {
	if (!s || !s->doc) return false;
	Document *d = s->doc; ops_recipe_commit_doc_deferred(d);
	Rect b = doc_bounds(d);
	for (int i = 0; i < d->nlayers; i++) {
		Layer *l = doc_layer_mut(d, i);
		if (l->kind == LAYER_GROUP || l->kind == LAYER_ADJUSTMENT || l->kind == LAYER_FILL) continue;
		if (l->smart_dirty) smart_rebuild_layer_force(d, l);
		Rect cb = rect_make(0, 0, 0, 0);
		if (l->kind == LAYER_SHAPE && l->shape) {
			float pad = l->shape->stroke_width + 2.0f;
			cb = rect_make((int)floorf(l->shape->x - pad), (int)floorf(l->shape->y - pad),
				(int)ceilf(l->shape->x + l->shape->w + pad), (int)ceilf(l->shape->y + l->shape->h + pad));
		} else {
			cb = surface_content_bounds(&l->pixels);
		}
		if (rect_is_empty(cb)) continue;
		b = rect_union(b, rect_make(cb.x0 + l->ox, cb.y0 + l->oy, cb.x1 + l->ox, cb.y1 + l->oy));
	}
	if (b.x0 == 0 && b.y0 == 0 && b.x1 == d->w && b.y1 == d->h) return false;
	if (rect_w(b) > 32768 || rect_h(b) > 32768) {
		snprintf(s->status, sizeof s->status, "Reveal All: result (%dx%d) exceeds 32768 px limit", rect_w(b), rect_h(b));
		return false;
	}
	return session_crop_rect(s, b, false, true, "Reveal All");
}

static void convert_later(Layer *l, void *vp) { surface_defer_convert(&l->pixels, *(const PixelFormat *)vp); }

static bool convert_pending(Document *d, int i, PixelFormat dst) {
	if (!is_pending_raster(d->layers[i])) return false;
	Layer *m = doc_layer_meta_mut(d, i);
	PixelFormat *q = xmalloc(sizeof *q);
	*q = dst;
	return layer_lazy_then(m, convert_later, q, m->lazy->bounds);
}

static void convert_layer_format(const Document *d, Layer *l, PixelFormat dst) {
	if (l->kind == LAYER_RASTER) { if (l->recipe) ops_recipe_commit_deferred(l); surface_defer_convert(&l->pixels, dst); }
	else if (l->kind == LAYER_SMART && l->smart) {
		SmartData *sd = layer_smart_mut(l);
		surface_defer_convert(&sd->source, dst);
		smart_rebuild_layer(d, l);
	}
}

bool session_convert_mode(Session *s, ColorMode mode) {
	if (!s || !s->doc) return false;
	Document *d = s->doc; ops_recipe_commit_doc_deferred(d);
	if (d->mode == mode) return false;
	d->mode = mode;
	PixelFormat dst = doc_layer_format(d);
	for (int i = 0; i < d->nlayers; i++)
		if (!convert_pending(d, i, dst)) convert_layer_format(d, doc_layer_mut(d, i), dst);
	session_refresh_all_fx(s);
	session_resize_cache(s);
	history_push(s, mode == MODE_GRAYSCALE ? "Grayscale" : "RGB Color");
	return true;
}

bool session_convert_depth(Session *s, SampleType depth) {
	if (!s || !s->doc) return false;
	Document *d = s->doc; ops_recipe_commit_doc_deferred(d);
	if (d->depth == depth) return false;
	d->depth = depth;
	PixelFormat dst = doc_layer_format(d);
	/* masks stay at 8 bits: new masks are, and so is the file (a 16-bit one could not be opened again) */
	for (int i = 0; i < d->nlayers; i++)
		if (!convert_pending(d, i, dst)) convert_layer_format(d, doc_layer_mut(d, i), dst);
	session_refresh_all_fx(s);
	session_resize_cache(s);
	history_push(s, sample_name(depth));
	return true;
}

void engine_mask_from(Surface *mask, const Surface *src, Rect r, MaskFrom from) {
	if (rect_is_empty(r)) return;
	float *cov = xmalloc((size_t)TILE_SIZE * TILE_SIZE * sizeof(float));
	float *px = from == MASK_FROM_ALPHA ? xmalloc((size_t)TILE_SIZE * TILE_SIZE * 4 * sizeof(float)) : NULL;
	for (int ty = tile_of(r.y0); ty <= tile_of(r.y1 - 1); ty++)
		for (int tx = tile_of(r.x0); tx <= tile_of(r.x1 - 1); tx++) {
			Rect t = rect_isect(tile_rect(tx, ty), r);
			int n = rect_w(t) * rect_h(t);
			if (px) surface_read_rgba_region(src, t, px);
			else surface_read_mask_region(src, t, cov);
			for (int i = 0; px && i < n; i++) cov[i] = px[i * 4 + 3];
			for (int i = 0; from == MASK_FROM_GRAY_INVERTED && i < n; i++) cov[i] = 1.0f - cov[i];
			surface_write_mask_region(mask, t, cov);
		}
	xfree(px);
	xfree(cov);
}

void layer_new_fill(Session *s, FillKind kind, const float rgba[4], const FxGradient *grad, int pat_kind, float pat_scale, float pat_angle) {
	Document *d = s ? s->doc : NULL;
	if (!d) return;
	const char *base = kind == FILL_GRADIENT ? "Gradient Fill" : kind == FILL_PATTERN ? "Pattern Fill" : "Color Fill";
	char name[96];
	doc_unique_layer_name(d, base, name, sizeof name);
	Layer l;
	layer_init(&l, d, name);
	l.kind = LAYER_FILL;
	l.fill_kind = kind;
	if (rgba) memcpy(l.fill_rgb, rgba, sizeof l.fill_rgb);
	else { memcpy(l.fill_rgb, s->fg, 3 * sizeof(float)); l.fill_rgb[3] = 1.0f; }
	if (grad) l.fill_grad = *grad;
	else {
		op_gradient_init_preset(&l.fill_grad, 0, s->fg, s->bg);
		l.fill_grad.angle = 90.0f; l.fill_grad.scale = 1.0f; l.fill_grad.align = true; l.fill_grad.dither = true;
	}
	l.fill_pat_kind = pat_kind;
	l.fill_pat_scale = fmaxf(pat_scale, 0.05f);
	l.fill_pat_angle = pat_angle;
	memcpy(l.fill_pat_fg, s->fg, sizeof l.fill_pat_fg);
	memcpy(l.fill_pat_bg, s->bg, sizeof l.fill_pat_bg);
	if (d->has_selection) { /* as Photoshop: the selection becomes the fill layer's mask */
		l.has_mask = true;
		l.mask_enabled = true;
		surface_clear(&l.mask);
		engine_mask_from(&l.mask, &d->selection, doc_bounds(d), MASK_FROM_GRAY);
		surface_prune(&l.mask);
	}
	d->active = doc_insert_above_active(d, &l);
	session_invalidate(s, doc_bounds(d));
	history_push(s, base);
}

static bool fill_equal(const Layer *a, const Layer *b) {
	if (a->fill_kind != b->fill_kind) return false;
	if (memcmp(a->fill_rgb, b->fill_rgb, sizeof a->fill_rgb) != 0) return false;
	if (memcmp(&a->fill_grad, &b->fill_grad, sizeof a->fill_grad) != 0) return false;
	return a->fill_pat_kind == b->fill_pat_kind && a->fill_pat_scale == b->fill_pat_scale &&
		a->fill_pat_angle == b->fill_pat_angle && a->fill_pat_link == b->fill_pat_link &&
		memcmp(a->fill_pat_fg, b->fill_pat_fg, sizeof a->fill_pat_fg) == 0 &&
		memcmp(a->fill_pat_bg, b->fill_pat_bg, sizeof a->fill_pat_bg) == 0 &&
		memcmp(a->fill_inv, b->fill_inv, sizeof a->fill_inv) == 0;
}

void layer_fill_set(Session *s, int i, const Layer *src, bool commit) {
	Document *d = s ? s->doc : NULL;
	if (!d || !src || i < 0 || i >= d->nlayers || !doc_layer_can(d, i, LOCK_ACT_STYLE, false)) return;
	Layer *l = doc_layer_mut(d, i);
	if (l->kind != LAYER_FILL) return;
	if (!fill_equal(l, src)) {
		l->fill_kind = src->fill_kind;
		memcpy(l->fill_rgb, src->fill_rgb, sizeof l->fill_rgb);
		l->fill_grad = src->fill_grad;
		l->fill_pat_kind = src->fill_pat_kind;
		l->fill_pat_scale = fmaxf(src->fill_pat_scale, 0.05f);
		l->fill_pat_angle = src->fill_pat_angle;
		l->fill_pat_link = src->fill_pat_link;
		memcpy(l->fill_pat_fg, src->fill_pat_fg, sizeof l->fill_pat_fg);
		memcpy(l->fill_pat_bg, src->fill_pat_bg, sizeof l->fill_pat_bg);
		memcpy(l->fill_inv, src->fill_inv, sizeof l->fill_inv);
		session_invalidate(s, doc_bounds(d));
	}
	if (commit) history_push(s, "Modify Fill Layer");
}

bool session_tone_shadows_highlights(Session *s, const ShadowsHighlightsParams *p) {
	if (!s || !s->doc || !p) return false;
	Layer *l = doc_active_mut(s->doc);
	if (!l || !doc_layer_can(s->doc, s->doc->active, LOCK_ACT_PAINT, false)) return false;
	Rect dm = op_shadows_highlights(s->doc, l, p);
	if (rect_is_empty(dm)) return false;
	session_refresh_layer_fx(s, l);
	session_invalidate(s, dm);
	history_push(s, "Shadows/Highlights");
	return true;
}

bool session_tone_hdr_toning(Session *s, const HdrToningParams *p) {
	if (!s || !s->doc || !p) return false;
	Layer *l = doc_active_mut(s->doc);
	if (!l || !doc_layer_can(s->doc, s->doc->active, LOCK_ACT_PAINT, false)) return false;
	Rect dm = op_hdr_toning(s->doc, p);
	if (rect_is_empty(dm)) return false;
	session_refresh_layer_fx(s, l);
	session_invalidate(s, dm);
	history_push(s, "HDR Toning");
	return true;
}

bool session_tone_match_color(Session *s, const MatchColorParams *p) {
	if (!s || !s->doc || !p) return false;
	Layer *l = doc_active_mut(s->doc);
	if (!l || !doc_layer_can(s->doc, s->doc->active, LOCK_ACT_PAINT, false)) return false;
	Rect dm = op_match_color(s->doc, l, p);
	if (rect_is_empty(dm)) return false;
	session_refresh_layer_fx(s, l);
	session_invalidate(s, dm);
	history_push(s, "Match Color");
	return true;
}

bool session_tone_replace_color(Session *s, const ReplaceColorParams *p) {
	if (!s || !s->doc || !p) return false;
	Layer *l = doc_active_mut(s->doc);
	if (!l || !doc_layer_can(s->doc, s->doc->active, LOCK_ACT_PAINT, false)) return false;
	Rect dm = op_replace_color(s->doc, l, p);
	if (rect_is_empty(dm)) return false;
	session_refresh_layer_fx(s, l);
	session_invalidate(s, dm);
	history_push(s, "Replace Color");
	return true;
}

bool session_tone_equalize(Session *s) {
	if (!s || !s->doc) return false;
	Layer *l = doc_active_mut(s->doc);
	if (!l || !doc_layer_can(s->doc, s->doc->active, LOCK_ACT_PAINT, false)) return false;
	Rect dm = op_equalize(s->doc, l);
	if (rect_is_empty(dm)) return false;
	session_refresh_layer_fx(s, l);
	session_invalidate(s, dm);
	history_push(s, "Equalize");
	return true;
}
