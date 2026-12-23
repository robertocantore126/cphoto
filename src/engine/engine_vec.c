/* Commands on the shapes inside a Vector layer (L5). Each takes the layer's list, changes it and gives it back whole. */
#define PC_MEM_TAG MEM_DOC
#include "engine_vec.h"
#include "ops_vector.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

int vec_picked(const VecPick *p, int n) {
	int k = 0;
	for (int i = 0; i < n && i < VEC_MAX_ITEMS; i++) k += p->on[i] != 0;
	return k;
}

void vec_pick_only(VecPick *p, int i) {
	memset(p, 0, sizeof *p);
	if (i >= 0 && i < VEC_MAX_ITEMS) p->on[i] = 1;
}

bool vec_can_edit(const Session *s, int idx) {
	const Document *d = s ? s->doc : NULL;
	return d && idx >= 0 && idx < d->nlayers && d->layers[idx]->kind == LAYER_SHAPE && d->layers[idx]->shape && doc_layer_can(d, idx, LOCK_ACT_STYLE, false);
}

/* v goes into the layer; its references are given back. */
static bool put_list(Session *s, int idx, ShapeData **v, int n, const char *step) {
	ShapeData *all = shape_from_list(v, n);
	bool ok = all && layer_shape_put(s, idx, all, step);
	shape_release(all);
	shape_list_free(v, n);
	return ok;
}

static bool full(Session *s) {
	snprintf(s->status, sizeof s->status, "A Vector layer holds up to %d shapes", VEC_MAX_ITEMS);
	return false;
}

int vec_add(Session *s, const ShapeData *sd, bool new_layer, const char *name) {
	if (!s || !s->doc || !sd) return -1;
	int idx = s->doc->active, n = vec_can_edit(s, idx) ? shape_count(s->doc->layers[idx]->shape) : 0;
	if (new_layer || !n || n >= VEC_MAX_ITEMS) return (name ? layer_new_shape(s, sd, NULL) : layer_shape_begin(s, sd, NULL)) ? 0 : -1;
	ShapeData *v[VEC_MAX_ITEMS], *add = xcalloc(1, sizeof *add);
	shape_to_list(s->doc->layers[idx]->shape, v);
	add->refs = 1;
	shape_copy(add, sd);
	v[n] = add;
	return put_list(s, idx, v, n + 1, name) ? n : -1;
}

bool vec_delete(Session *s, int idx, const VecPick *p) {
	if (!vec_can_edit(s, idx)) return false;
	Document *d = s->doc;
	int n = shape_count(d->layers[idx]->shape), k = 0, gone = vec_picked(p, n);
	if (!gone) return false;
	if (gone == n) {
		if (d->nlayers < 2 || !doc_layer_can(d, idx, LOCK_ACT_DELETE, false)) return false;
		Rect r = layer_tile_bounds(d->layers[idx]);
		if (d->layers[idx]->fx) r = doc_bounds(d);
		doc_remove_layer(d, idx);
		layer_select(s, iclamp(idx - 1, 0, d->nlayers - 1));
		session_invalidate(s, rect_isect(r, doc_bounds(d)));
		history_push(s, "Delete Shape");
		return true;
	}
	ShapeData *v[VEC_MAX_ITEMS];
	shape_to_list(d->layers[idx]->shape, v);
	for (int i = 0; i < n; i++) {
		if (p->on[i]) shape_release(v[i]);
		else v[k++] = v[i];
	}
	return put_list(s, idx, v, k, "Delete Shape");
}

ShapeData *vec_with_copies(const ShapeData *all, VecPick *p) {
	ShapeData *v[VEC_MAX_ITEMS];
	int n = shape_count(all), m = n;
	if (!vec_picked(p, n) || n + vec_picked(p, n) > VEC_MAX_ITEMS) return NULL;
	shape_to_list(all, v);
	for (int i = 0; i < n; i++) if (p->on[i]) v[m++] = shape_retain(v[i]);
	memset(p, 0, sizeof *p);
	memset(p->on + n, 1, (size_t)(m - n));
	ShapeData *r = shape_from_list(v, m);
	shape_list_free(v, m);
	return r;
}

bool vec_duplicate(Session *s, int idx, VecPick *p, float dx, float dy) {
	if (!vec_can_edit(s, idx) || !vec_picked(p, shape_count(s->doc->layers[idx]->shape))) return false;
	ShapeData *all = vec_with_copies(s->doc->layers[idx]->shape, p);
	if (!all) return full(s);
	for (int i = 0; i < all->nmore; i++) if (p->on[i + 1]) shape_translate(shape_own(&all->more[i]), dx, dy);
	bool ok = layer_shape_put(s, idx, all, "Duplicate Shape");
	shape_release(all);
	return ok;
}

bool vec_order(Session *s, int idx, VecPick *p, VecOrder how) {
	if (!vec_can_edit(s, idx)) return false;
	ShapeData *v[VEC_MAX_ITEMS];
	int n = shape_to_list(s->doc->layers[idx]->shape, v), rounds = how == VEC_TO_BOTTOM || how == VEC_TO_TOP ? n : 1;
	bool up = how == VEC_UP || how == VEC_TO_TOP, moved = false;
	while (rounds--)
		for (int k = 1; k < n; k++) { /* each one past its neighbour, unless that one goes the same way */
			int from = up ? n - 1 - k : k, to = up ? from + 1 : from - 1;
			if (!p->on[from] || p->on[to]) continue;
			ShapeData *t = v[from]; v[from] = v[to]; v[to] = t;
			p->on[from] = 0; p->on[to] = 1;
			moved = true;
		}
	if (!moved) { shape_list_free(v, n); return false; }
	return put_list(s, idx, v, n, "Arrange Shape");
}

bool vec_combine(Session *s, int idx, VecPick *p, PathOp op) {
	if (!vec_can_edit(s, idx)) return false;
	ShapeData *v[VEC_MAX_ITEMS];
	int n = shape_count(s->doc->layers[idx]->shape), low = -1, k = 0;
	if (vec_picked(p, n) < 2) { snprintf(s->status, sizeof s->status, "Select two or more shapes first"); return false; }
	shape_to_list(s->doc->layers[idx]->shape, v);
	PathData *acc = xcalloc(1, sizeof *acc), *tmp = xmalloc(sizeof *tmp);
	bool room = true;
	for (int i = 0; i < n && room; i++) {
		if (!p->on[i]) continue;
		if (low < 0) { low = i; op_shape_to_path(v[i], acc); continue; }
		op_shape_to_path(v[i], tmp);
		room = acc->nsub + tmp->nsub <= PATH_MAX_SUBPATHS;
		for (int j = 0; j < tmp->nsub && room; j++) {
			acc->subs[acc->nsub] = tmp->subs[j];
			if (j == 0 || tmp->subs[j].op != PATH_OP_JOIN) acc->subs[acc->nsub].op = (uint8_t)op;
			acc->nsub++;
		}
	}
	xfree(tmp);
	if (!room) {
		xfree(acc);
		shape_list_free(v, n);
		snprintf(s->status, sizeof s->status, "These shapes have more than %d outlines together", PATH_MAX_SUBPATHS);
		return false;
	}
	ShapeData *one = shape_own(&v[low]);
	path_release(one->custom_path);
	one->custom_path = acc;
	one->kind = SHAPE_CUSTOM;
	one->rot = 0.0f;
	shape_bounds_from_path(one, acc);
	for (int i = 0; i < n; i++) {
		if (p->on[i] && i != low) shape_release(v[i]);
		else v[k++] = v[i];
	}
	vec_pick_only(p, low); /* the ones below it stay where they are */
	return put_list(s, idx, v, k, "Combine Shapes");
}

bool vec_merge_layers(Session *s) {
	Document *d = s ? s->doc : NULL;
	int sum = 0, top = -1, layers = 0, n = 0;
	for (int i = 0; d && i < d->nlayers; i++) {
		if (!layer_is_selected(d, i) || !vec_can_edit(s, i)) continue;
		sum += shape_count(d->layers[i]->shape); top = i; layers++;
	}
	if (layers < 2) { if (s) snprintf(s->status, sizeof s->status, "Select two or more shape layers first"); return false; }
	if (sum > VEC_MAX_ITEMS) return full(s);
	ShapeData *v[VEC_MAX_ITEMS];
	Rect r = rect_make(0, 0, 0, 0);
	for (int i = 0; i <= top; i++) {
		if (!layer_is_selected(d, i) || !vec_can_edit(s, i)) continue;
		engine_bake_offset(d, doc_layer_mut(d, i));
		r = rect_union(r, d->layers[i]->fx ? doc_bounds(d) : layer_tile_bounds(d->layers[i]));
		n += shape_to_list(d->layers[i]->shape, v + n);
	}
	if (!put_list(s, top, v, n, NULL)) return false;
	for (int i = top - 1; i >= 0; i--)
		if (layer_is_selected(d, i) && vec_can_edit(s, i)) { doc_remove_layer(d, i); top--; }
	layer_select(s, top);
	session_invalidate(s, rect_isect(r, doc_bounds(d)));
	history_push(s, "Merge Into Vector Layer");
	return true;
}

ShapeData *vec_transformed(const ShapeData *all, const VecPick *p, const Homography *h, bool scale_stroke) {
	ShapeData *v[VEC_MAX_ITEMS];
	int n = shape_to_list(all, v);
	for (int i = 0; i < n; i++) if (p->on[i]) shape_transform(shape_own(&v[i]), h, scale_stroke);
	ShapeData *r = shape_from_list(v, n);
	shape_list_free(v, n);
	return r;
}

ShapeData *vec_repeated(const ShapeData *all, const VecPick *p, const VecRepeat *r, VecPick *made) {
	ShapeData *v[VEC_MAX_ITEMS];
	int n = shape_count(all), many = vec_picked(p, n), m = n;
	if (r->n < 1 || !many || n + many * (r->n - 1) > VEC_MAX_ITEMS) return NULL;
	shape_to_list(all, v);
	double step = r->angle / (fabsf(fabsf(r->angle) - 360.0f) < 0.01f ? r->n : imax(r->n - 1, 1)) * (3.14159265358979323846 / 180.0);
	for (int k = 1; k < r->n; k++) {
		double z = pow(r->scale > 0.0f ? r->scale : 1.0, k), c = cos(step * k) * z, sn = sin(step * k) * z;
		Homography h = { { c, -sn, r->x - c * r->x + sn * r->y, sn, c, r->y - sn * r->x - c * r->y, 0, 0, 1 } };
		for (int i = 0; i < n; i++) {
			if (!p->on[i]) continue;
			v[m] = shape_retain(v[i]);
			shape_transform(shape_own(&v[m++]), &h, true);
		}
	}
	*made = *p;
	memset(made->on + n, 1, (size_t)(m - n));
	ShapeData *all2 = shape_from_list(v, m);
	shape_list_free(v, m);
	return all2;
}

int selection_to_vec(Session *s, const ShapeData *style, float smooth, bool new_layer) {
	if (!s || !s->doc || !s->doc->has_selection) return -1;
	PathData *pd = xcalloc(1, sizeof *pd);
	if (!op_selection_to_path(s->doc, pd, smooth)) { xfree(pd); return -1; }
	ShapeData sd;
	shape_init_from_session(s, &sd, NULL, 1);
	if (style) {
		sd = *style;
		sd.kind = SHAPE_CUSTOM;
		sd.rot = 0.0f;
		sd.more = NULL;
		sd.nmore = 0;
		sd.fill_grad.has_vec = sd.stroke_grad.has_vec = false;
	}
	sd.custom_path = pd;
	shape_bounds_from_path(&sd, pd);
	sel_none(s->doc);
	s->sel_changed = true;
	int at = vec_add(s, &sd, new_layer, "Shape From Selection");
	path_release(pd);
	return at;
}
