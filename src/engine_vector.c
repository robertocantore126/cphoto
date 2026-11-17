/* Engine operations for Type (TO7), Shapes (TO8), and Pen/Paths (TO9). */
#define PC_MEM_TAG MEM_DOC
#include "engine.h"
#include "ops_vector.h"
#include "psd_fx.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

void layer_text_rebuild(Session *s, Layer *l) {
	if (!s || !s->doc || !l || l->kind != LAYER_TEXT || !l->text) return;
	surface_clear(&l->pixels);
	if (s->sv.rasterize_text && l->text->content[0]) {
		uint8_t *rgba = NULL;
		int w = 0, h = 0, rx = 0, ry = 0;
		if (s->sv.rasterize_text(s->sv.app, l->text, s->doc->w, s->doc->h, &rgba, &w, &h, &rx, &ry) && rgba && w > 0 && h > 0) {
			float *fpx = xmalloc((size_t)w * h * 4 * sizeof(float));
			for (size_t i = 0; i < (size_t)w * h * 4; i++) fpx[i] = rgba[i] / 255.0f;
			surface_write_rgba_region(&l->pixels, rect_xywh(rx, ry, w, h), fpx);
			xfree(fpx);
			xfree(rgba);
		}
	}
	surface_prune(&l->pixels);
	session_refresh_layer_fx(s, l);
}

bool layer_new_text(Session *s, const TextData *td) {
	if (!s || !s->doc || !td || !cphoto_env_on("CPHOTO_TYPE_TOOL")) return false;
	Document *d = s->doc;
	Layer l;
	char nm[96] = "Text Layer";
	if (td->content[0]) snprintf(nm, sizeof nm, "%.48s", td->content);
	layer_init(&l, d, nm);
	l.kind = LAYER_TEXT;
	TextData *nt = layer_text_mut(&l);
	*nt = *td;
	nt->refs = 1;
	layer_text_rebuild(s, &l);
	d->active = doc_insert_layer(d, d->active + 1, &l);
	session_invalidate_layer(s, d->layers[d->active]);
	history_push(s, "Type Layer");
	return true;
}

bool layer_text_set(Session *s, int idx, const TextData *td, bool commit) {
	if (!s || !s->doc || !td || !cphoto_env_on("CPHOTO_TYPE_TOOL")) return false;
	Document *d = s->doc;
	if (idx < 0 || idx >= d->nlayers) return false;
	Layer *l = doc_layer_mut(d, idx);
	if (l->kind != LAYER_TEXT) return false;
	Rect old_b = layer_tile_bounds(l);
	TextData *nt = layer_text_mut(l);
	*nt = *td;
	nt->refs = 1;
	if (td->content[0]) snprintf(l->name, sizeof l->name, "%.48s", td->content);
	layer_text_rebuild(s, l);
	Rect nb = layer_tile_bounds(l);
	session_invalidate(s, rect_isect(rect_union(old_b, nb), doc_bounds(d)));
	if (commit) history_push(s, "Edit Type");
	return true;
}

bool layer_rasterize_text(Session *s, int idx) {
	if (!s || !s->doc || !cphoto_env_on("CPHOTO_TYPE_TOOL")) return false;
	Document *d = s->doc;
	if (idx < 0 || idx >= d->nlayers) return false;
	Layer *l = doc_layer_mut(d, idx);
	if (l->kind != LAYER_TEXT) return false;
	engine_bake_offset(l);
	text_release(l->text);
	l->text = NULL;
	l->kind = LAYER_RASTER;
	session_invalidate_layer(s, l);
	history_push(s, "Rasterize Type");
	return true;
}

void layer_shape_rebuild(const Document *d, Layer *l) {
	if (!d || !l || l->kind != LAYER_SHAPE || !l->shape) return;
	op_rasterize_shape_surface(d, l->shape, &l->pixels);
	surface_prune(&l->pixels);
}

bool layer_new_shape(Session *s, const ShapeData *sd, const char *name) {
	if (!s || !s->doc || !sd || !cphoto_env_on("CPHOTO_SHAPES_TOOL")) return false;
	Document *d = s->doc;
	Layer l;
	char nm[96];
	if (name && name[0]) snprintf(nm, sizeof nm, "%s", name);
	else doc_unique_layer_name(d, "Shape", nm, sizeof nm);
	layer_init(&l, d, nm);
	l.kind = LAYER_SHAPE;
	ShapeData *ns = layer_shape_mut(&l);
	*ns = *sd;
	ns->refs = 1;
	ns->custom_path = path_retain(sd->custom_path);
	layer_shape_rebuild(d, &l);
	d->active = doc_insert_layer(d, d->active + 1, &l);
	session_invalidate_layer(s, d->layers[d->active]);
	history_push(s, nm);
	return true;
}

bool layer_shape_set(Session *s, int idx, const ShapeData *sd, bool commit) {
	if (!s || !s->doc || !sd || !cphoto_env_on("CPHOTO_SHAPES_TOOL")) return false;
	Document *d = s->doc;
	if (idx < 0 || idx >= d->nlayers) return false;
	Layer *l = doc_layer_mut(d, idx);
	if (l->kind != LAYER_SHAPE) return false;
	Rect old_b = layer_tile_bounds(l);
	ShapeData *ns = layer_shape_mut(l);
	PathData *cp = path_retain(sd->custom_path);
	path_release(ns->custom_path);
	*ns = *sd;
	ns->refs = 1;
	ns->custom_path = cp;
	layer_shape_rebuild(d, l);
	session_refresh_layer_fx(s, l);
	Rect nb = layer_tile_bounds(l);
	session_invalidate(s, rect_isect(rect_union(old_b, nb), doc_bounds(d)));
	if (commit) history_push(s, "Edit Shape");
	return true;
}

bool layer_rasterize_shape(Session *s, int idx) {
	if (!s || !s->doc || !cphoto_env_on("CPHOTO_SHAPES_TOOL")) return false;
	Document *d = s->doc;
	if (idx < 0 || idx >= d->nlayers) return false;
	Layer *l = doc_layer_mut(d, idx);
	if (l->kind != LAYER_SHAPE) return false;
	engine_bake_offset(l);
	shape_release(l->shape);
	l->shape = NULL;
	l->kind = LAYER_RASTER;
	session_invalidate_layer(s, l);
	history_push(s, "Rasterize Shape");
	return true;
}

int doc_add_path(Session *s, const char *name) {
	if (!s || !s->doc || !cphoto_env_on("CPHOTO_PEN_PATHS")) return -1;
	Document *d = s->doc;
	if (d->npaths >= DOC_MAX_PATHS) return -1;
	PathData *p = xcalloc(1, sizeof *p);
	p->refs = 1;
	if (name && name[0]) snprintf(p->name, sizeof p->name, "%s", name);
	else snprintf(p->name, sizeof p->name, "Path %d", d->npaths + 1);
	int idx = d->npaths++;
	d->paths[idx] = p;
	d->active_path = idx;
	return idx;
}

bool doc_delete_path(Session *s, int p_idx) {
	if (!s || !s->doc || !cphoto_env_on("CPHOTO_PEN_PATHS")) return false;
	Document *d = s->doc;
	if (p_idx < 0 || p_idx >= d->npaths) return false;
	path_release(d->paths[p_idx]);
	for (int i = p_idx; i + 1 < d->npaths; i++) d->paths[i] = d->paths[i + 1];
	d->npaths--;
	if (d->active_path >= d->npaths) d->active_path = imax(0, d->npaths - 1);
	history_push(s, "Delete Path");
	return true;
}

bool path_add_anchor(Session *s, int p_idx, float ax, float ay, float ix, float iy, float ox, float oy, bool has_handles, bool smooth) {
	if (!s || !s->doc || !cphoto_env_on("CPHOTO_PEN_PATHS")) return false;
	Document *d = s->doc;
	if (p_idx < 0 || p_idx >= d->npaths) return false;
	PathData *pd = doc_path_mut(d, p_idx);
	if (!pd) return false;
	if (pd->nsub == 0 || pd->subs[pd->nsub - 1].closed) {
		if (pd->nsub >= PATH_MAX_SUBPATHS) return false;
		memset(&pd->subs[pd->nsub], 0, sizeof pd->subs[0]);
		pd->nsub++;
	}
	PathSubpath *sp = &pd->subs[pd->nsub - 1];
	if (sp->n >= PATH_MAX_ANCHORS) return false;
	PathAnchor *a = &sp->pts[sp->n++];
	a->ax = ax; a->ay = ay;
	a->ix = has_handles ? ix : ax; a->iy = has_handles ? iy : ay;
	a->ox = has_handles ? ox : ax; a->oy = has_handles ? oy : ay;
	a->has_in = has_handles; a->has_out = has_handles; a->smooth = smooth;
	history_push(s, "Add Anchor Point");
	return true;
}

bool path_close_subpath(Session *s, int p_idx) {
	if (!s || !s->doc || !cphoto_env_on("CPHOTO_PEN_PATHS")) return false;
	PathData *pd = doc_path_mut(s->doc, p_idx);
	if (!pd || pd->nsub <= 0) return false;
	PathSubpath *sp = &pd->subs[pd->nsub - 1];
	if (sp->n < 2 || sp->closed) return false;
	sp->closed = true;
	history_push(s, "Close Path");
	return true;
}

bool path_move_anchor(Session *s, int p_idx, int sub, int pt, float ax, float ay, int handle_mode) {
	if (!s || !s->doc || !cphoto_env_on("CPHOTO_PEN_PATHS")) return false;
	PathData *pd = doc_path_mut(s->doc, p_idx);
	if (!pd || sub < 0 || sub >= pd->nsub) return false;
	PathSubpath *sp = &pd->subs[sub];
	if (pt < 0 || pt >= sp->n) return false;
	PathAnchor *a = &sp->pts[pt];
	if (handle_mode == 0) {
		float dx = ax - a->ax, dy = ay - a->ay;
		a->ax = ax; a->ay = ay;
		a->ix += dx; a->iy += dy;
		a->ox += dx; a->oy += dy;
	} else if (handle_mode == 1) {
		a->ix = ax; a->iy = ay; a->has_in = true;
		if (a->smooth) { a->ox = 2 * a->ax - ax; a->oy = 2 * a->ay - ay; a->has_out = true; }
	} else if (handle_mode == 2) {
		a->ox = ax; a->oy = ay; a->has_out = true;
		if (a->smooth) { a->ix = 2 * a->ax - ax; a->iy = 2 * a->ay - ay; a->has_in = true; }
	}
	return true;
}

bool path_delete_anchor(Session *s, int p_idx, int sub, int pt) {
	if (!s || !s->doc || !cphoto_env_on("CPHOTO_PEN_PATHS")) return false;
	PathData *pd = doc_path_mut(s->doc, p_idx);
	if (!pd || sub < 0 || sub >= pd->nsub) return false;
	PathSubpath *sp = &pd->subs[sub];
	if (pt < 0 || pt >= sp->n) return false;
	for (int i = pt; i + 1 < sp->n; i++) sp->pts[i] = sp->pts[i + 1];
	sp->n--;
	if (sp->n < 2) sp->closed = false;
	history_push(s, "Delete Anchor Point");
	return true;
}

bool path_to_selection(Session *s, int p_idx, SelOp op, bool aa) {
	if (!s || !s->doc || !cphoto_env_on("CPHOTO_PEN_PATHS")) return false;
	Document *d = s->doc;
	if (p_idx < 0 || p_idx >= d->npaths || !d->paths[p_idx]) return false;
	op_path_to_selection(d, d->paths[p_idx], op, aa);
	sel_normalize(d);
	s->sel_changed = true;
	history_push(s, "Make Selection");
	return true;
}

bool path_fill(Session *s, int p_idx) {
	if (!s || !s->doc || !cphoto_env_on("CPHOTO_PEN_PATHS")) return false;
	Document *d = s->doc;
	Layer *l = doc_active_mut(d);
	if (!l || layer_pixels_locked(l) || p_idx < 0 || p_idx >= d->npaths || !d->paths[p_idx]) return false;
	op_rasterize_path_fill(d, d->paths[p_idx], &l->pixels, s->fg);
	session_refresh_layer_fx(s, l);
	session_invalidate(s, rect_isect(op_path_bounds(d->paths[p_idx]), doc_bounds(d)));
	history_push(s, "Fill Path");
	return true;
}

bool path_stroke(Session *s, int p_idx, float width) {
	if (!s || !s->doc || !cphoto_env_on("CPHOTO_PEN_PATHS")) return false;
	Document *d = s->doc;
	Layer *l = doc_active_mut(d);
	if (!l || layer_pixels_locked(l) || p_idx < 0 || p_idx >= d->npaths || !d->paths[p_idx]) return false;
	op_rasterize_path_stroke(d, d->paths[p_idx], &l->pixels, width > 0 ? width : 2.0f, s->fg);
	session_refresh_layer_fx(s, l);
	session_invalidate(s, doc_bounds(d));
	history_push(s, "Stroke Path");
	return true;
}
