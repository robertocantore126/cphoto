#define PC_MEM_TAG MEM_DOC
#include "doc.h"
#include "plat.h"
#include <stdio.h>

static volatile int64_t g_next_id = 1;
uint64_t next_id(void) { return (uint64_t)plat_add64(&g_next_id, 1); }

PixelFormat doc_layer_format(const Document *d) { return pf_make(d->mode, d->depth, true); }
Rect doc_bounds(const Document *d) { return rect_make(0, 0, d->w, d->h); }

void layer_init(Layer *l, const Document *d, const char *name) {
	memset(l, 0, sizeof *l);
	l->id = next_id();
	snprintf(l->name, sizeof l->name, "%s", name);
	l->visible = true;
	l->blend = BLEND_NORMAL;
	l->opacity = 1.0f;
	l->fill_opacity = 1.0f;
	l->kind = LAYER_RASTER;
	l->adjust = adjust_default(ADJ_NONE);
	surface_init(&l->pixels, doc_layer_format(d), NULL);
	float shown[1] = { 1.0f }; /* a missing mask tile is "shown", so an empty mask reveals all */
	surface_init(&l->mask, pf_make(MODE_GRAYSCALE, SAMPLE_U8, false), shown);
}

void layer_free(Layer *l) {
	surface_free(&l->pixels);
	surface_free(&l->mask);
}

void layer_clone(Layer *dst, const Layer *src) {
	*dst = *src;
	surface_clone(&dst->pixels, &src->pixels);
	surface_clone(&dst->mask, &src->mask);
}

static void doc_reserve(Document *d, int n) {
	if (n <= d->cap) return;
	int c = d->cap ? d->cap * 2 : 8;
	while (c < n) c *= 2;
	d->layers = xrealloc(d->layers, sizeof(Layer) * c);
	d->cap = c;
}

Document *doc_new(int w, int h, ColorMode mode, SampleType depth, const float bg[4], const char *name) {
	Document *d = xcalloc(1, sizeof *d);
	d->id = next_id();
	snprintf(d->name, sizeof d->name, "%s", name);
	d->w = w;
	d->h = h;
	d->dpi = 72.0f;
	d->mode = mode;
	d->depth = depth;
	surface_init(&d->selection, pf_make(MODE_GRAYSCALE, SAMPLE_U8, false), NULL);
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
	return d;
}

Document *doc_clone(const Document *s) {
	Document *d = xmalloc(sizeof *d);
	*d = *s;
	d->layers = NULL;
	d->cap = 0;
	doc_reserve(d, s->nlayers > 0 ? s->nlayers : 1);
	for (int i = 0; i < s->nlayers; i++) layer_clone(&d->layers[i], &s->layers[i]);
	surface_clone(&d->selection, &s->selection);
	return d;
}

void doc_free(Document *d) {
	if (!d) return;
	for (int i = 0; i < d->nlayers; i++) layer_free(&d->layers[i]);
	xfree(d->layers);
	surface_free(&d->selection);
	xfree(d);
}

Layer *doc_active(Document *d) {
	if (d->nlayers == 0) return NULL;
	d->active = iclamp(d->active, 0, d->nlayers - 1);
	return &d->layers[d->active];
}

int doc_insert_layer(Document *d, int index, const Layer *l) {
	index = iclamp(index, 0, d->nlayers);
	doc_reserve(d, d->nlayers + 1);
	memmove(&d->layers[index + 1], &d->layers[index], sizeof(Layer) * (d->nlayers - index));
	d->layers[index] = *l;
	d->nlayers++;
	return index;
}

void doc_remove_layer(Document *d, int index) {
	if (index < 0 || index >= d->nlayers) return;
	layer_free(&d->layers[index]);
	memmove(&d->layers[index], &d->layers[index + 1], sizeof(Layer) * (d->nlayers - index - 1));
	d->nlayers--;
	if (d->active >= d->nlayers) d->active = d->nlayers - 1;
}

void doc_move_layer(Document *d, int from, int to) {
	if (from < 0 || from >= d->nlayers) return;
	to = iclamp(to, 0, d->nlayers - 1);
	if (from == to) return;
	Layer l = d->layers[from];
	if (from < to) memmove(&d->layers[from], &d->layers[from + 1], sizeof(Layer) * (to - from));
	else memmove(&d->layers[to + 1], &d->layers[to], sizeof(Layer) * (from - to));
	d->layers[to] = l;
}

void doc_unique_layer_name(const Document *d, const char *base, char *out, size_t cap) {
	for (int n = 1;; n++) {
		snprintf(out, cap, "%s %d", base, n);
		bool used = false;
		for (int i = 0; i < d->nlayers; i++) if (strcmp(d->layers[i].name, out) == 0) used = true;
		if (!used) return;
	}
}

bool layer_pixels_locked(const Layer *l) { return l->locks.all || l->locks.pixels || l->kind != LAYER_RASTER; }
bool layer_alpha_locked(const Layer *l) { return l->locks.transparent || l->locks.all; }
