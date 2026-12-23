/* The shapes of a shape layer (L1): shared data, copied when it is changed. One shape is the layer's own
 * ShapeData; a Vector layer has more of them in it, drawn over the first. */
#define PC_MEM_TAG MEM_DOC
#include "doc.h"
#include "plat.h"
#include <string.h>

ShapeData *shape_retain(ShapeData *s) {
	if (s) plat_inc(&s->refs);
	return s;
}

static void drop_parts(ShapeData *s) {
	path_release(s->custom_path);
	shape_list_free(s->more, s->nmore);
	xfree(s->more);
}

void shape_release(ShapeData *s) {
	if (!s || plat_dec(&s->refs) > 0) return;
	drop_parts(s);
	xfree(s);
}

void shape_copy(ShapeData *dst, const ShapeData *src) {
	ShapeData old = *dst;
	*dst = *src;
	dst->refs = old.refs;
	path_retain(dst->custom_path);
	dst->more = NULL;
	if (src->nmore) {
		dst->more = xmalloc((size_t)src->nmore * sizeof *dst->more);
		for (int i = 0; i < src->nmore; i++) dst->more[i] = shape_retain(src->more[i]);
	}
	drop_parts(&old); /* last: src may be what dst held */
}

ShapeData *shape_own(ShapeData **p) {
	if ((*p)->refs == 1) return *p;
	ShapeData *n = xcalloc(1, sizeof *n);
	n->refs = 1;
	shape_copy(n, *p);
	shape_release(*p);
	return *p = n;
}

ShapeData *layer_shape_mut(Layer *l) {
	if (!l) return NULL;
	if (l->shape) return shape_own(&l->shape);
	ShapeData *s = l->shape = xcalloc(1, sizeof *s);
	s->refs = 1;
	s->sides = 5;
	s->inner_ratio = 0.45f;
	s->fill_kind = 1;
	s->fill_rgb[3] = 1.0f;
	s->stroke_width = 2.0f;
	s->stroke_rgb[3] = 1.0f;
	return s;
}

void shape_list_free(ShapeData **v, int n) {
	for (int i = 0; i < n; i++) shape_release(v[i]);
}

int shape_to_list(const ShapeData *root, ShapeData **out) {
	ShapeData alone = *root;
	alone.more = NULL;
	alone.nmore = 0;
	out[0] = xcalloc(1, sizeof *out[0]);
	out[0]->refs = 1;
	shape_copy(out[0], &alone);
	for (int i = 0; i < root->nmore; i++) out[i + 1] = shape_retain(root->more[i]);
	return root->nmore + 1;
}

ShapeData *shape_from_list(ShapeData *const *v, int n) {
	if (n < 1 || n > VEC_MAX_ITEMS) return NULL;
	ShapeData *r = xcalloc(1, sizeof *r);
	r->refs = 1;
	shape_copy(r, v[0]);
	if (n == 1) return r;
	r->more = xmalloc((size_t)(n - 1) * sizeof *r->more);
	r->nmore = n - 1;
	for (int i = 1; i < n; i++) r->more[i - 1] = shape_retain(v[i]);
	return r;
}

bool shape_same(const ShapeData *a, const ShapeData *b) {
	if (a == b) return true;
	const size_t from = offsetof(ShapeData, kind), to = offsetof(ShapeData, whole_ver); /* the path is the same one or it is another */
	return !memcmp((const char *)a + from, (const char *)b + from, to - from) && a->rot == b->rot && a->stroke_along == b->stroke_along &&
		(a->stroke_kind != 2 || !memcmp(&a->stroke_grad, &b->stroke_grad, sizeof a->stroke_grad));
}
