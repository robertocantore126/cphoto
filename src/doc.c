#define PC_MEM_TAG MEM_DOC
#include "doc.h"
#include "doc_text.h"
#include "plat.h"
#include <stdio.h>

static volatile int64_t g_next_id = 1;
uint64_t next_id(void) { return (uint64_t)plat_add64(&g_next_id, 1); }

void doc_struct_changed(Document *d) {
	if (!d) return;
	d->struct_rev = next_id();
	d->topo_rev = d->struct_rev;
}

PixelFormat doc_layer_format(const Document *d) { return pf_make(d->mode, d->depth, true); }
Rect doc_bounds(const Document *d) { return rect_make(0, 0, d->w, d->h); }

void layer_init(Layer *l, const Document *d, const char *name) {
	memset(l, 0, sizeof *l);
	l->refs = 1;
	l->id = next_id();
	l->gen = next_id();
	snprintf(l->name, sizeof l->name, "%s", name);
	l->visible = true;
	l->blend = BLEND_NORMAL;
	l->opacity = 1.0f;
	l->fill_opacity = 1.0f;
	l->kind = LAYER_RASTER;
	l->adjust = adjust_default(ADJ_NONE);
	l->fill_kind = FILL_SOLID;
	l->fill_rgb[3] = 1.0f;
	l->fill_grad.scale = 1.0f;
	l->fill_grad.align = true;
	l->fill_pat_scale = 1.0f;
	l->fill_pat_link = true;
	l->fill_inv[0] = l->fill_inv[4] = l->fill_inv[8] = 1.0f;
	l->fill_pat_bg[0] = l->fill_pat_bg[1] = l->fill_pat_bg[2] = l->fill_pat_bg[3] = 1.0f;
	l->fill_pat_fg[3] = 1.0f;
	l->expanded = true;
	l->blend_clipped = true;
	l->trans_shapes = true;
	for (int c = 0; c < 4; c++) {
		l->blend_if[c][2] = 255; l->blend_if[c][3] = 255;
		l->blend_if[c][6] = 255; l->blend_if[c][7] = 255;
	}
	surface_init(&l->pixels, doc_layer_format(d), NULL);
	float shown[1] = { 1.0f }; /* a missing mask tile is "shown", so an empty mask reveals all */
	surface_init(&l->mask, pf_make(MODE_GRAYSCALE, SAMPLE_U8, false), shown);
}

void fx_stack_free(FxStack *st) {
	if (!st) return;
	for (int i = 0; i < st->next; i++) surface_free(&st->ext[i].pixels);
	for (int i = 0; i < st->nover; i++) surface_free(&st->over[i].pixels);
	memset(st, 0, sizeof *st);
}

void fx_stack_clone(FxStack *dst, const FxStack *src) {
	if (!dst || !src) return;
	*dst = *src;
	for (int i = 0; i < src->next; i++) surface_clone(&dst->ext[i].pixels, &src->ext[i].pixels);
	for (int i = 0; i < src->nover; i++) surface_clone(&dst->over[i].pixels, &src->over[i].pixels);
}

static Fx *fx_retain(Fx *f) { if (f) plat_inc(&f->refs); return f; }
void fx_release(Fx *f) { if (f && plat_dec(&f->refs) <= 0) xfree(f); }
static FxStack *fx_stack_retain(FxStack *st) { if (st) plat_inc(&st->refs); return st; }
void fx_stack_release(FxStack *st) {
	if (!st || plat_dec(&st->refs) > 0) return;
	fx_stack_free(st);
	xfree(st);
}

Fx *layer_fx_mut(Layer *l) {
	if (!l->fx) { l->fx = xcalloc(1, sizeof *l->fx); l->fx->refs = 1; return l->fx; }
	if (l->fx->refs <= 1) return l->fx;
	Fx *n = xmalloc(sizeof *n);
	*n = *l->fx;
	n->refs = 1;
	fx_release(l->fx);
	l->fx = n;
	return n;
}

void layer_fx_assign(Layer *l, const Fx *src) {
	Fx *d = layer_fx_mut(l);
	long r = d->refs;
	*d = *src;
	d->refs = r;
}

FxStack *layer_fx_stack_mut(Layer *l) {
	if (!l->fx_stack) { l->fx_stack = xcalloc(1, sizeof *l->fx_stack); l->fx_stack->refs = 1; return l->fx_stack; }
	if (l->fx_stack->refs <= 1) return l->fx_stack;
	FxStack *n = xcalloc(1, sizeof *n);
	fx_stack_clone(n, l->fx_stack);
	n->refs = 1;
	fx_stack_release(l->fx_stack);
	l->fx_stack = n;
	return n;
}

void layer_fx_drop(Layer *l) {
	if (!l) return;
	fx_stack_release(l->fx_stack);
	l->fx_stack = NULL;
	fx_release(l->fx);
	l->fx = NULL;
}

Rect layer_fx_bounds(const Layer *l) {
	Rect r = rect_make(0, 0, 0, 0);
	if (!l || !l->fx_stack) return r;
	for (int i = 0; i < l->fx_stack->next; i++) r = rect_union(r, surface_tile_bounds(&l->fx_stack->ext[i].pixels));
	for (int i = 0; i < l->fx_stack->nover; i++) {
		if (l->fx_stack->over[i].no_pixels) r = rect_union(r, surface_tile_bounds(&l->pixels));
		else r = rect_union(r, surface_tile_bounds(&l->fx_stack->over[i].pixels));
	}
	if (rect_is_empty(r)) return r;
	return rect_make(r.x0 + l->ox, r.y0 + l->oy, r.x1 + l->ox, r.y1 + l->oy);
}

Rect layer_tile_bounds(const Layer *l) {
	Rect r = l->recipe ? layer_recipe_bounds(l->recipe) : surface_tile_bounds(&l->pixels);
	if (l->fx_stack) {
		for (int i = 0; i < l->fx_stack->next; i++) r = rect_union(r, surface_tile_bounds(&l->fx_stack->ext[i].pixels));
		for (int i = 0; i < l->fx_stack->nover; i++) {
		if (l->fx_stack->over[i].no_pixels) r = rect_union(r, surface_tile_bounds(&l->pixels));
		else r = rect_union(r, surface_tile_bounds(&l->fx_stack->over[i].pixels));
	}
	}
	if (rect_is_empty(r)) return r;
	return rect_make(r.x0 + l->ox, r.y0 + l->oy, r.x1 + l->ox, r.y1 + l->oy);
}

bool fx_equal(const Fx *a, const Fx *b) {
	static const Fx zero = { 0 };
	if (!a) a = &zero;
	if (!b) b = &zero;
	if (a->on != b->on || a->n != b->n || a->has_ref != b->has_ref) return false;
	if (a->has_ref && (a->ref[0] != b->ref[0] || a->ref[1] != b->ref[1])) return false;
	return a->n == 0 || memcmp(a->e, b->e, (size_t)a->n * sizeof(FxEffect)) == 0;
}

SmartData *smart_retain(SmartData *s) {
	if (s) plat_inc(&s->refs);
	return s;
}

void smart_release(SmartData *s) {
	if (!s || plat_dec(&s->refs) > 0) return;
	surface_free(&s->source);
	surface_free(&s->filter_mask);
	for (int i = 0; i < s->n_filters; i++) if (s->filters[i].has_mask) surface_free(&s->filters[i].mask);
	shared_buf_release(s->raw_buf);
	xfree(s);
}

void smart_copy_filters(SmartData *dst, const SmartData *src) {
	int n = iclamp(src->n_filters, 0, SMART_MAX_FILTERS);
	dst->n_filters = n;
	for (int i = 0; i < n; i++) {
		dst->filters[i] = src->filters[i];
		if (src->filters[i].has_mask) surface_clone(&dst->filters[i].mask, &src->filters[i].mask);
		else memset(&dst->filters[i].mask, 0, sizeof dst->filters[i].mask);
	}
	for (int i = n; i < SMART_MAX_FILTERS; i++) memset(&dst->filters[i], 0, sizeof dst->filters[i]);
}

SmartData *layer_smart_mut(Layer *l) {
	if (!l || !l->smart) return NULL;
	if (l->smart->refs <= 1) return l->smart;
	SmartData *o = l->smart;
	SmartData *n = xcalloc(1, sizeof *n);
	*n = *o;
	n->refs = 1;
	surface_clone(&n->source, &o->source);
	surface_clone(&n->filter_mask, &o->filter_mask);
	smart_copy_filters(n, o);
	n->raw_buf = shared_buf_retain(o->raw_buf);
	n->raw = n->raw_buf ? n->raw_buf->data : NULL;
	n->raw_len = n->raw_buf ? n->raw_buf->len : 0;
	smart_release(o);
	l->smart = n;
	return n;
}

TextData *text_retain(TextData *t) {
	if (t) plat_inc(&t->refs);
	return t;
}

void text_release(TextData *t) {
	if (!t || plat_dec(&t->refs) > 0) return;
	text_data_free(t);
	xfree(t);
}

TextData *layer_text_mut(Layer *l) {
	if (!l) return NULL;
	if (!l->text) {
		l->text = xcalloc(1, sizeof *l->text);
		text_data_init(l->text);
		return l->text;
	}
	if (l->text->refs == 1) return l->text;
	TextData *n = xcalloc(1, sizeof *n);
	text_data_copy(n, l->text);
	text_release(l->text);
	l->text = n;
	return n;
}

ShapeData *shape_retain(ShapeData *s) {
	if (s) plat_inc(&s->refs);
	return s;
}

void shape_release(ShapeData *s) {
	if (!s || plat_dec(&s->refs) > 0) return;
	path_release(s->custom_path);
	xfree(s);
}

ShapeData *layer_shape_mut(Layer *l) {
	if (!l) return NULL;
	if (!l->shape) {
		l->shape = xcalloc(1, sizeof *l->shape);
		l->shape->refs = 1;
		l->shape->sides = 5;
		l->shape->inner_ratio = 0.45f;
		l->shape->fill_kind = 1;
		l->shape->fill_rgb[3] = 1.0f;
		l->shape->stroke_width = 2.0f;
		l->shape->stroke_rgb[3] = 1.0f;
		return l->shape;
	}
	if (l->shape->refs == 1) return l->shape;
	ShapeData *n = xmalloc(sizeof *n);
	*n = *l->shape;
	n->refs = 1;
	n->custom_path = path_retain(l->shape->custom_path);
	shape_release(l->shape);
	l->shape = n;
	return n;
}

PathData *path_retain(PathData *p) {
	if (p) plat_inc(&p->refs);
	return p;
}

void path_release(PathData *p) {
	if (!p || plat_dec(&p->refs) > 0) return;
	xfree(p);
}

PathData *doc_path_mut(Document *d, int idx) {
	if (!d || idx < 0 || idx >= d->npaths || !d->paths[idx]) return NULL;
	if (d->paths[idx]->refs == 1) return d->paths[idx];
	PathData *n = xmalloc(sizeof *n);
	*n = *d->paths[idx];
	n->refs = 1;
	path_release(d->paths[idx]);
	d->paths[idx] = n;
	return n;
}

void layer_free(Layer *l) {
	surface_free(&l->pixels);
	surface_free(&l->mask);
	layer_fx_drop(l);
	smart_release(l->smart);
	l->smart = NULL;
	text_release(l->text);
	l->text = NULL;
	shape_release(l->shape);
	l->shape = NULL;
	layer_lazy_release(l->lazy);
	l->lazy = NULL;
	layer_recipe_release(l->recipe);
	l->recipe = NULL;
}

static void layer_copy_fields(Layer *dst, const Layer *src) {
	*dst = *src;
	dst->refs = 1;
	surface_clone(&dst->pixels, &src->pixels);
	surface_clone(&dst->mask, &src->mask);
	dst->smart = smart_retain(src->smart);
	dst->text = text_retain(src->text);
	dst->shape = shape_retain(src->shape);
	dst->fx = fx_retain(src->fx);
	dst->fx_stack = fx_stack_retain(src->fx_stack);
	dst->recipe = layer_recipe_retain(src->recipe);
}

void layer_clone(Layer *dst, const Layer *src) {
	layer_ensure_loaded(src);
	layer_copy_fields(dst, src);
	if (src->lazy && src->lazy_state == 3) {
		dst->lazy = layer_lazy_retain(src->lazy);
		dst->lazy_state = 3;
	} else {
		dst->lazy = NULL;
		dst->lazy_state = 2;
	}
}

static void layer_clone_meta(Layer *dst, const Layer *src) {
	Layer *s = (Layer *)src;
	long st = 2;
	/* hold the source at "loading" while it is copied: a background load finishing in the middle
	 * would leave a copy that says loaded and has no pixels */
	if (s->lazy) while ((st = plat_cas(&s->lazy_state, 1, 0)) == 1) plat_sleep(0);
	layer_copy_fields(dst, src);
	bool pending = st == 0 || st == 3;
	dst->lazy = pending ? layer_lazy_retain(src->lazy) : NULL;
	dst->lazy_state = pending ? st : 2;
	if (st == 0) plat_xchg(&s->lazy_state, 0);
}

Layer *layer_retain(Layer *l) {
	if (l) plat_inc(&l->refs);
	return l;
}

void layer_release(Layer *l) {
	if (!l || plat_dec(&l->refs) > 0) return;
	pc_track_del(l);
	layer_free(l);
	xfree(l);
}

Layer *layer_clone_new(const Layer *src) {
	Layer *dst = xmalloc(sizeof *dst);
	layer_clone(dst, src);
	pc_track_add(dst, "Layer", dst->id, dst->name);
	return dst;
}

/* Moves the layers marked in[] together to slot (group reorder and re-parent); array only. */
void doc_partition_layers_to_slot(Document *d, const bool *in, int slot, uint64_t target_pid) {
	int n = d->nlayers;
	const Layer **tmp = xmalloc(sizeof(const Layer *) * (size_t)n);
	int o = 0;
	for (int k = 0; k < slot; k++) if (!in[k]) tmp[o++] = d->layers[k];
	int moved_start = o;
	for (int k = 0; k < n; k++) if (in[k]) tmp[o++] = d->layers[k];
	int moved_end = o;
	for (int k = slot; k < n; k++) if (!in[k]) tmp[o++] = d->layers[k];
	doc_layers_detach(d);
	memcpy(d->layers, tmp, sizeof(const Layer *) * (size_t)n);
	xfree(tmp); doc_struct_changed(d);
	for (int k = moved_start; k < moved_end; k++) {
		uint64_t lp = d->layers[k]->parent_id;
		bool internal = false;
		for (int j = moved_start; j < moved_end; j++)
			if (d->layers[j]->id == lp) { internal = true; break; }
		if (!internal && lp != target_pid) doc_set_parent(d, k, target_pid);
	}
}

Document *doc_new(int w, int h, ColorMode mode, SampleType depth, const float bg[4], const char *name) {
	Document *d = xcalloc(1, sizeof *d);
	d->id = next_id();
	snprintf(d->name, sizeof d->name, "%s", name);
	d->w = w;
	d->h = h;
	d->dpi = 72.0f;
	d->global_light_angle = 120.0f;
	d->global_light_altitude = 30.0f;
	d->mode = mode;
	d->depth = depth;
	surface_init(&d->selection, pf_make(MODE_GRAYSCALE, SAMPLE_U8, false), NULL);
	surface_init(&d->prev_selection, pf_make(MODE_GRAYSCALE, SAMPLE_U8, false), NULL);
	Layer l;
	if (bg && bg[3] > 0) {
		layer_init(&l, d, "Background");
		l.is_background = true;
		l.locks.position = true;
		l.locks.transparent = true;
		float px[MAX_CHANNELS];
		pf_from_rgba(l.pixels.fmt, bg, px);
		surface_fill_rect(&l.pixels, doc_bounds(d), px);
	} else {
		layer_init(&l, d, "Layer 1");
	}
	doc_insert_layer(d, 0, &l);
	d->active = 0;
	pc_track_add(d, "Document", d->id, d->name);
	return d;
}

DocPreview *doc_preview_retain(DocPreview *p) { if (p) plat_inc(&p->refs); return p; }
void doc_preview_release(DocPreview *p) { if (p && plat_dec(&p->refs) <= 0) { xfree(p->rgba); xfree(p); } }

Document *doc_clone(const Document *s) {
	Document *d = xmalloc(sizeof *d);
	doc_clone_into(d, s);
	pc_track_add(d, "Document", d->id, d->name);
	return d;
}

static void pattern_release(DocPattern *p) {
	if (!p || plat_dec(&p->refs) > 0) return;
	xfree(p->rgba);
	xfree(p);
}

#define DOC_MAX_PATTERNS 256

bool doc_pattern_add(Document *d, const char *id, const char *name, int w, int h, uint8_t *rgba) {
	if (!d || !id || !id[0] || !rgba || w <= 0 || h <= 0 || d->npatterns >= DOC_MAX_PATTERNS || doc_pattern_find(d, id)) {
		xfree(rgba);
		return false;
	}
	DocPattern *p = xcalloc(1, sizeof *p);
	p->refs = 1;
	snprintf(p->id, sizeof p->id, "%s", id);
	snprintf(p->name, sizeof p->name, "%s", name ? name : "");
	p->w = w; p->h = h; p->rgba = rgba;
	DocPattern **grown = xmalloc(sizeof *grown * (size_t)(d->npatterns + 1));
	if (d->npatterns) memcpy(grown, d->patterns, sizeof *grown * (size_t)d->npatterns);
	grown[d->npatterns++] = p;
	xfree(d->patterns);
	d->patterns = grown;
	return true;
}

const DocPattern *doc_pattern_find(const Document *d, const char *id) {
	if (!d || !id || !id[0]) return NULL;
	for (int i = 0; i < d->npatterns; i++) if (!strcmp(d->patterns[i]->id, id)) return d->patterns[i];
	return NULL;
}

void doc_set_icc(Document *d, const uint8_t *data, size_t len, const char *name) {
	if (!d) return;
	shared_buf_release(d->icc_buf);
	d->icc_buf = shared_buf_copy(data, len);
	d->icc_data = d->icc_buf ? d->icc_buf->data : NULL;
	d->icc_size = d->icc_buf ? d->icc_buf->len : 0;
	snprintf(d->icc_name, sizeof d->icc_name, "%s", (name && name[0]) ? name : "sRGB IEC61966-2.1");
}

void doc_free_fields(Document *d) {
	if (!d) return;
	doc_hot_free(d);
	doc_kids_free(d);
	if (d->llist) doc_layer_list_release(d->llist, d->nlayers);
	else {
		for (int i = 0; i < d->nlayers; i++) layer_release((Layer *)d->layers[i]);
		xfree(d->layers);
	}
	d->llist = NULL;
	d->layers = NULL;
	surface_free(&d->selection);
	surface_free(&d->prev_selection);
	for (int i = 0; i < d->npaths; i++) path_release(d->paths[i]);
	for (int i = 0; i < d->nchannels; i++) surface_free(&d->channels[i].data);
	for (int i = 0; i < d->npatterns; i++) pattern_release(d->patterns[i]);
	xfree(d->patterns);
	shared_buf_release(d->icc_buf);
	doc_preview_release(d->preview);
	memset(d, 0, sizeof *d);
}

void doc_free(Document *d) {
	if (!d) return;
	pc_track_del(d);
	doc_free_fields(d);
	xfree(d);
}

const Layer *doc_active(const Document *d) {
	if (d->nlayers == 0) return NULL;
	int a = iclamp(d->active, 0, d->nlayers - 1);
	return d->layers[a];
}

Layer *doc_layer_mut(Document *d, int index) {
	if (!d || index < 0 || index >= d->nlayers) return NULL;
	doc_layers_detach(d);
	layer_ensure_loaded(d->layers[index]);
	Layer *l = (Layer *)d->layers[index];
	if (l->refs > 1) {
		Layer *copy = layer_clone_new(l);
		layer_release(l);
		d->layers[index] = copy;
		l = copy;
	}
	l->gen = next_id();
	d->struct_rev = l->gen;
	doc_hot_mark(d, index);
	return l;
}

Layer *doc_layer_meta_mut(Document *d, int index) {
	if (!d || index < 0 || index >= d->nlayers) return NULL;
	doc_layers_detach(d);
	Layer *l = (Layer *)d->layers[index];
	if (l->refs > 1) {
		Layer *copy = xmalloc(sizeof *copy);
		layer_clone_meta(copy, l);
		pc_track_add(copy, "Layer", copy->id, copy->name);
		layer_release(l);
		d->layers[index] = copy;
		l = copy;
	}
	l->gen = next_id();
	d->struct_rev = l->gen;
	doc_hot_mark(d, index);
	return l;
}

Layer *doc_active_mut(Document *d) {
	if (!d || d->nlayers == 0) return NULL;
	d->active = iclamp(d->active, 0, d->nlayers - 1);
	return doc_layer_mut(d, d->active);
}

int doc_insert_layer(Document *d, int index, const Layer *l) {
	index = iclamp(index, 0, d->nlayers);
	doc_layers_detach(d);
	doc_layers_reserve(d, d->nlayers + 1);
	memmove(&d->layers[index + 1], &d->layers[index], sizeof(const Layer *) * (size_t)(d->nlayers - index));
	Layer *lp = xmalloc(sizeof *lp);
	*lp = *l;
	lp->refs = 1;
	lp->gen = next_id();
	pc_track_add(lp, "Layer", lp->id, lp->name);
	d->layers[index] = lp;
	d->nlayers++;
	d->struct_rev = lp->gen;
	d->topo_rev = d->struct_rev;
	return index;
}

void doc_remove_layer(Document *d, int index) {
	if (index < 0 || index >= d->nlayers) return;
	doc_layers_detach(d);
	layer_release((Layer *)d->layers[index]);
	memmove(&d->layers[index], &d->layers[index + 1], sizeof(const Layer *) * (size_t)(d->nlayers - index - 1));
	d->nlayers--;
	d->struct_rev = next_id();
	d->topo_rev = d->struct_rev;
	if (d->active >= d->nlayers) d->active = d->nlayers - 1;
}

void doc_keep_layers(Document *d, int lo, int hi) {
	if (lo < 0 || hi >= d->nlayers || lo > hi) return;
	doc_layers_detach(d);
	for (int i = 0; i < d->nlayers; i++) if (i < lo || i > hi) layer_release((Layer *)d->layers[i]);
	memmove(d->layers, d->layers + lo, sizeof(const Layer *) * (size_t)(hi - lo + 1));
	d->nlayers = hi - lo + 1;
	d->struct_rev = next_id();
	d->topo_rev = d->struct_rev;
	d->active = iclamp(d->active - lo, 0, d->nlayers - 1);
}

void doc_move_layer(Document *d, int from, int to) {
	if (from < 0 || from >= d->nlayers) return;
	to = iclamp(to, 0, d->nlayers - 1);
	if (from == to) return;
	doc_layers_detach(d);
	const Layer *l = d->layers[from];
	if (from < to) memmove(&d->layers[from], &d->layers[from + 1], sizeof(const Layer *) * (size_t)(to - from));
	else memmove(&d->layers[to + 1], &d->layers[to], sizeof(const Layer *) * (size_t)(from - to));
	d->layers[to] = l;
	d->struct_rev = next_id();
	d->topo_rev = d->struct_rev;
}

void doc_unique_layer_name(const Document *d, const char *base, char *out, size_t cap) {
	size_t blen = strlen(base);
	int lim = d->nlayers + 1;
	uint8_t stack_seen[512];
	uint8_t *seen = (size_t)lim + 1 <= sizeof stack_seen ? stack_seen : xcalloc((size_t)lim + 1, 1);
	if (seen == stack_seen) memset(seen, 0, (size_t)lim + 1);
	for (int i = 0; i < d->nlayers; i++) {
		const char *nm = d->layers[i]->name;
		if (strncmp(nm, base, blen) != 0 || nm[blen] != ' ') continue;
		const char *p = nm + blen + 1;
		if (*p < '1' || *p > '9') continue;
		long v = 0;
		while (*p >= '0' && *p <= '9' && v <= lim) v = v * 10 + (*p++ - '0');
		if (*p == '\0' && v >= 1 && v <= lim) seen[v] = 1;
	}
	int n = 1;
	while (n <= lim && seen[n]) n++;
	if (seen != stack_seen) xfree(seen);
	snprintf(out, cap, "%s %d", base, n);
}

static Locks effective_locks(const Document *d, int idx) {
	Locks k = { 0 };
	if (!d || idx < 0 || idx >= d->nlayers) return k;
	k = d->layers[idx]->locks;
	uint64_t pid = d->layers[idx]->parent_id;
	for (int hop = 0; hop < 32 && pid != 0; hop++) {
		int p = doc_find_layer_by_id(d, pid);
		if (p < 0) break;
		const Locks *pl = &d->layers[p]->locks;
		k.transparent |= pl->transparent;
		k.pixels |= pl->pixels;
		k.position |= pl->position;
		k.all |= pl->all;
		pid = d->layers[p]->parent_id;
	}
	return k;
}

static bool lock_check_single(const Layer *l, Locks k, LayerLockAction act, bool on_mask) {
	if (!l || k.all) return false;
	switch (act) {
	case LOCK_ACT_STYLE: return true;
	case LOCK_ACT_PAINT: return on_mask ? true : (!k.pixels && l->kind == LAYER_RASTER);
	case LOCK_ACT_MOVE: return !l->is_background && !k.position;
	case LOCK_ACT_TRANSFORM: {
		if (l->is_background) return !k.pixels; /* its built-in position lock does not stop Free Transform (it becomes Layer 0); a pixel lock does */
		if (k.position) return false;
		bool has_px = (l->kind == LAYER_RASTER || l->kind == LAYER_SMART || l->kind == LAYER_TEXT || l->kind == LAYER_SHAPE);
		return !(has_px && k.pixels);
	}
	case LOCK_ACT_DELETE: return !l->is_background;
	default: return false;
	}
}

bool doc_layer_can(const Document *d, int idx, LayerLockAction act, bool on_mask) {
	if (!d || idx < 0 || idx >= d->nlayers) return false;
	const Layer *l = d->layers[idx];
	Locks k = effective_locks(d, idx);
	if (!lock_check_single(l, k, act, on_mask)) return false;
	if (l->kind == LAYER_GROUP && (act == LOCK_ACT_MOVE || act == LOCK_ACT_TRANSFORM || act == LOCK_ACT_DELETE)) {
		uint64_t gid = l->id;
		for (int i = idx - 1; i >= 0 && doc_is_descendant(d, i, gid); i--) {
			if (!doc_layer_can(d, i, act, false)) return false;
		}
	}
	return true;
}

bool doc_layer_alpha_locked(const Document *d, int idx) {
	Locks k = effective_locks(d, idx);
	return k.all || k.transparent;
}

bool doc_ptr_can(const Document *d, const Layer *l, LayerLockAction act) {
	if (!d || !l) return false;
	int idx = doc_find_layer_by_id(d, l->id);
	if (idx >= 0) return doc_layer_can(d, idx, act, d->layers[idx] != l);
	return lock_check_single(l, l->locks, act, false);
}

bool doc_ptr_alpha_locked(const Document *d, const Layer *l) {
	if (!d || !l) return false;
	int idx = doc_find_layer_by_id(d, l->id);
	if (idx >= 0) return (d->layers[idx] == l) ? doc_layer_alpha_locked(d, idx) : false;
	return l->locks.all || l->locks.transparent;
}

int doc_insert_above_active(Document *d, Layer *l) {
	if (!d || !l) return 0;
	if (d->nlayers <= 0) { l->parent_id = 0; return doc_insert_layer(d, 0, l); }
	int act = iclamp(d->active, 0, d->nlayers - 1);
	const Layer *al = d->layers[act];
	uint64_t pid = (al->kind == LAYER_GROUP && al->expanded) ? al->id : al->parent_id;
	int ins = (al->kind == LAYER_GROUP && al->expanded) ? act : act + 1;
	for (int hop = 0; hop < 32 && pid != 0; hop++) {
		int pg = doc_find_layer_by_id(d, pid);
		if (pg < 0 || doc_layer_can(d, pg, LOCK_ACT_STYLE, false)) break;
		ins = pg + 1;
		pid = d->layers[pg]->parent_id;
	}
	l->parent_id = pid;
	/* Photoshop: a layer made inside a clipping group (under a clipped layer) joins it; unclipped it
	 * would become the base of the layers above and hide them */
	if (l->kind != LAYER_GROUP && ins < d->nlayers && d->layers[ins]->clipped && d->layers[ins]->parent_id == pid)
		l->clipped = true;
	return doc_insert_layer(d, ins, l);
}

int doc_add_channel(Document *d, const char *name, const Surface *src) {
	if (!d || d->nchannels >= MAX_ALPHA_CHANNELS) return -1;
	int idx = d->nchannels++;
	AlphaChannel *ch = &d->channels[idx];
	memset(ch, 0, sizeof *ch);
	if (name && name[0]) snprintf(ch->name, sizeof ch->name, "%s", name);
	else snprintf(ch->name, sizeof ch->name, "Alpha %d", idx + 1);
	ch->visible = false;
	ch->color[0] = 1.0f; ch->color[1] = 0.0f; ch->color[2] = 0.0f; ch->color[3] = 0.5f;
	if (src) surface_clone(&ch->data, src);
	else surface_init(&ch->data, pf_make(MODE_GRAYSCALE, SAMPLE_U8, false), NULL);
	return idx;
}

void doc_remove_channel(Document *d, int idx) {
	if (!d || idx < 0 || idx >= d->nchannels) return;
	surface_free(&d->channels[idx].data);
	memmove(&d->channels[idx], &d->channels[idx + 1], sizeof(AlphaChannel) * (d->nchannels - idx - 1));
	d->nchannels--;
}

/* id -> index, per thread for the last two documents. An entry is only a hint: it is used when the
 * layer at that index still has that id, and the map is rebuilt otherwise, so no layer edit has to
 * keep it in step. The linear scan made every parent walk O(n): 162 ms of a Move's mouse-down on
 * 7900 layers went to layer_in_move_set alone. Per thread, so compose workers need no lock. */
typedef struct { const Document *d; uint64_t *keys; int *vals; int cap; } IdMap;
static __declspec(thread) IdMap t_idmap[2];
static __declspec(thread) int t_idmap_next;

static uint32_t idmap_hash(uint64_t id) { id *= 0x9e3779b97f4a7c15ULL; return (uint32_t)(id >> 32); }

static void idmap_build(IdMap *m, const Document *d) {
	int cap = 64;
	while (cap < d->nlayers * 2) cap <<= 1;
	if (cap > m->cap) {
		pc_free(m->keys); pc_free(m->vals);
		m->keys = pc_alloc(sizeof(uint64_t) * (size_t)cap, MEM_DOC);
		m->vals = pc_alloc(sizeof(int) * (size_t)cap, MEM_DOC);
		m->cap = cap;
	}
	memset(m->keys, 0, sizeof(uint64_t) * (size_t)m->cap);
	for (int i = 0; i < d->nlayers; i++) {
		uint64_t id = d->layers[i]->id;
		if (!id) continue;
		uint32_t h = idmap_hash(id) & (uint32_t)(m->cap - 1);
		while (m->keys[h] && m->keys[h] != id) h = (h + 1) & (uint32_t)(m->cap - 1);
		if (!m->keys[h]) { m->keys[h] = id; m->vals[h] = i; } /* a repeated id keeps its lowest index, as the scan did */
	}
	m->d = d;
}

static int idmap_get(const IdMap *m, uint64_t id) {
	uint32_t h = idmap_hash(id) & (uint32_t)(m->cap - 1);
	while (m->keys[h]) {
		if (m->keys[h] == id) return m->vals[h];
		h = (h + 1) & (uint32_t)(m->cap - 1);
	}
	return -1;
}

int doc_find_layer_by_id(const Document *d, uint64_t id) {
	if (!d || id == 0) return -1;
	if (d->nlayers < 64) {
		for (int i = 0; i < d->nlayers; i++)
			if (d->layers[i]->id == id) return i;
		return -1;
	}
	IdMap *m = t_idmap[0].d == d ? &t_idmap[0] : t_idmap[1].d == d ? &t_idmap[1] : NULL;
	if (m) {
		int i = idmap_get(m, id);
		if (i >= 0 && i < d->nlayers && d->layers[i]->id == id) return i;
	} else {
		m = &t_idmap[t_idmap_next];
		t_idmap_next ^= 1;
	}
	idmap_build(m, d); /* stale, or another document: the layers say where everything is now */
	int i = idmap_get(m, id);
	return i >= 0 && i < d->nlayers && d->layers[i]->id == id ? i : -1;
}

/* doc_layer_depth, doc_is_descendant, doc_layer_ancestors_visible, doc_has_groups
 * live in doc_reclaim.c alongside the X1 hot layer table (doc_hot_ensure). */

bool layer_blend_if_is_default(const Layer *l) {
	if (!l) return true;
	for (int c = 0; c < 4; c++) {
		if (l->blend_if[c][0] != 0 || l->blend_if[c][1] != 0 || l->blend_if[c][2] != 255 || l->blend_if[c][3] != 255) return false;
		if (l->blend_if[c][4] != 0 || l->blend_if[c][5] != 0 || l->blend_if[c][6] != 255 || l->blend_if[c][7] != 255) return false;
	}
	return true;
}

bool doc_layer_init_smart(const Document *d, Layer *l) {
	if (!d || !l || l->kind == LAYER_SMART) return false;
	Rect sb = surface_content_bounds(&l->pixels);
	if (rect_is_empty(sb)) sb = doc_bounds(d);
	SmartData *sd = xcalloc(1, sizeof *sd);
	sd->refs = 1;
	sd->src_w = imax(1, rect_w(sb));
	sd->src_h = imax(1, rect_h(sb));
	surface_translated(&sd->source, &l->pixels, -sb.x0, -sb.y0);
	float one[1] = { 1.0f };
	surface_init(&sd->filter_mask, pf_make(MODE_GRAYSCALE, SAMPLE_U8, false), one);
	sd->filters_enabled = true; sd->filters_expanded = true; sd->filter_mask_enabled = true;
	sd->quad[0][0] = sb.x0; sd->quad[0][1] = sb.y0; sd->quad[1][0] = sb.x1; sd->quad[1][1] = sb.y0;
	sd->quad[2][0] = sb.x1; sd->quad[2][1] = sb.y1; sd->quad[3][0] = sb.x0; sd->quad[3][1] = sb.y1;
	l->kind = LAYER_SMART; l->smart = sd; l->is_background = false;
	l->locks.position = false; l->locks.transparent = false;
	return true;
}
