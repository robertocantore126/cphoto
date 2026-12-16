/* Photo Look layers with a spatial part, in the compositor (L3). Distortion, CA, Detail and Lens
 * Blur write a pixel from others around it, so composing a tile needs the layer's backdrop over a
 * larger (or shifted) rect than the tile: it is composed here, on scratch of its own, rather than
 * clamped at the tile's edge, which showed as seams every 256 px. The same reach, read backwards,
 * says which tiles a change under such a layer touches (compose_look_spread). */
#define PC_MEM_TAG MEM_SCRATCH
#include "compose.h"
#include "trace/trace.h"
#include <string.h>

/* Set once a look that reads its surroundings has been composed: until then no kept tile depends on
 * its neighbours, and invalidation has nothing to look for. */
static volatile bool g_area_seen;

/* The backdrop of t_src.layer, already composed by look_backdrop for the range it starts there. */
typedef struct { const Layer *layer; float *px; Rect r; } LookSource;
static __declspec(thread) LookSource t_src;

enum { SLOT_BACKDROP = 25, SLOT_WORK = 26 };

static size_t rect_n(Rect r) { return (size_t)rect_w(r) * (size_t)rect_h(r); }

static bool rect_holds(Rect a, Rect b) {
	return rect_is_empty(b) || (b.x0 >= a.x0 && b.y0 >= a.y0 && b.x1 <= a.x1 && b.y1 <= a.y1);
}

static bool area_look(const Layer *l) {
	return l->kind == LAYER_ADJUSTMENT && l->visible && l->opacity * l->fill_opacity > 0.0f && adj_look_needs_area(&l->adjust);
}

bool compose_look_is_spatial(const Layer *l) {
	return l->kind == LAYER_ADJUSTMENT && l->adjust.kind == ADJ_PHOTO_LOOK && adj_look_has_spatial(&l->adjust);
}

/* While a Move or Transform drag runs, the GPU view shows a spatial look by its grade alone (its LUT):
 * the spatial part puts every tile under it on the CPU, ~220 layers each, and the drag fell to a few
 * frames a second. The view redraws everything when this changes (compose_gpu_view_frame). The CPU
 * compositor ignores it: saving, exporting and the CPU canvas always get the whole look. */
static volatile bool g_look_preview;
void compose_look_set_preview(bool on) { g_look_preview = on; }
bool compose_look_preview(void) { return g_look_preview; }
bool compose_look_gpu_spatial(const Layer *l) { return !g_look_preview && compose_look_is_spatial(l); }

/* What the layers of parent_id below index li compose to over r. A look below li is started from its
 * own backdrop, composed once over what it needs: composing straight through would have every look
 * of a stack compose all those under it again, twice the work per look. */
static void look_backdrop(const Document *d, uint64_t parent_id, int li, Rect r, float *out) {
	size_t n = rect_n(r);
	ComposeNest nest;
	compose_nest_begin(&nest);
	LookSource saved = t_src;
	int from = 0, lj = li - 1;
	while (lj >= 0 && (d->layers[lj]->parent_id != parent_id || d->layers[lj]->clipped || !area_look(d->layers[lj]))) lj--;
	if (lj >= 0 && compose_nest_room()) {
		Rect sr = rect_union(r, adj_look_source_rect(&d->layers[lj]->adjust, r, compose_shift(), d->w, d->h));
		float *px = compose_scratch_slot(SLOT_BACKDROP, rect_n(sr) * 4);
		look_backdrop(d, parent_id, lj, sr, px);
		for (int y = r.y0; y < r.y1; y++)
			memcpy(out + (size_t)(y - r.y0) * rect_w(r) * 4,
				px + ((size_t)(y - sr.y0) * rect_w(sr) + (r.x0 - sr.x0)) * 4, (size_t)rect_w(r) * 4 * sizeof(float));
		t_src = (LookSource){ d->layers[lj], px, sr };
		from = lj;
	} else {
		int gi = parent_id ? doc_find_layer_by_id(d, parent_id) : -1;
		const Layer *g = gi >= 0 ? d->layers[gi] : NULL;
		bool fx = g && g->fx && g->fx->on && g->opacity > 0.0f && g->fx_stack && (g->fx_stack->next + g->fx_stack->nover > 0);
		if (g && g->blend == BLEND_PASS_THROUGH && !fx && compose_nest_room()) look_backdrop(d, g->parent_id, gi, r, out);
		else memset(out, 0, n * 4 * sizeof(float));
	}
	compose_children(d, parent_id, from, li, r, out, compose_scratch_slot(2, n));
	t_src = saved;
	compose_nest_end(&nest);
}

void compose_look_layer(const Document *d, uint64_t parent_id, int li, Rect r, float *io, float mix, const float *cover) {
	const Layer *l = d->layers[li];
	const Adjust *a = &l->adjust;
	int shift = compose_shift();
	size_t n = rect_n(r);
	PC_ZONE_BEGIN("compose.look", CAT_CPU);
	bool area = adj_look_needs_area(a);
	if (area && !g_area_seen) g_area_seen = true;
	if (!area && !(t_src.layer == l && rect_holds(t_src.r, r))) {
		size_t wn = adj_look_work_floats(a, r, shift, d->w, d->h);
		float *work = compose_scratch_slot(SLOT_WORK, wn + n * 4);
		float *done = work + wn;
		memcpy(done, io, n * 4 * sizeof(float));
		adj_look_grade_full(done, (int)n, a);
		adj_look_spatial(done, r, done, r, shift, d->w, d->h, a, work);
		adj_look_mix(io, done, n, a, mix, cover);
		PC_ZONE_END();
		return;
	}
	Rect need = area ? adj_look_source_rect(a, r, shift, d->w, d->h) : r, sr = r;
	float *src, *done;
	bool prepared = t_src.layer == l && rect_holds(t_src.r, need);
	if (prepared) {
		src = t_src.px; sr = t_src.r;
		t_src.layer = NULL; /* graded in place below: good for one use */
	} else {
		if (area && compose_nest_room() && !rect_is_empty(need)) sr = need;
		src = compose_scratch_slot(SLOT_BACKDROP, rect_n(sr) * 4);
		if (sr.x0 == r.x0 && sr.y0 == r.y0 && sr.x1 == r.x1 && sr.y1 == r.y1) memcpy(src, io, n * 4 * sizeof(float));
		else look_backdrop(d, parent_id, li, sr, src);
	}
	size_t wn = adj_look_work_floats(a, r, shift, d->w, d->h);
	float *work = compose_scratch_slot(SLOT_WORK, wn + n * 4);
	done = work + wn;
	adj_look_grade_full(src, (int)rect_n(sr), a);
	if (rect_holds(sr, r)) {
		for (int y = r.y0; y < r.y1; y++)
			memcpy(done + (size_t)(y - r.y0) * rect_w(r) * 4,
				src + ((size_t)(y - sr.y0) * rect_w(sr) + (r.x0 - sr.x0)) * 4, (size_t)rect_w(r) * 4 * sizeof(float));
	} else {
		memcpy(done, io, n * 4 * sizeof(float));
		adj_look_grade_full(done, (int)n, a);
	}
	adj_look_spatial(done, r, src, sr, shift, d->w, d->h, a, work);
	adj_look_mix(io, done, n, a, mix, cover);
	PC_ZONE_END();
}

/* ---- which tiles depend on which ---- */

Rect compose_look_reach(const Document *d, int end_li, Rect r) {
	if (!g_area_seen) return r;
	for (int i = imin(end_li, d->nlayers) - 1; i >= 0; i--)
		if (area_look(d->layers[i])) r = rect_union(r, adj_look_source_rect(&d->layers[i]->adjust, r, 0, d->w, d->h));
	return r;
}

Rect compose_look_spread(const Document *d, Rect r) {
	if (!d || !g_area_seen || rect_is_empty(r)) return r;
	int hi = d->nlayers;
	while (hi > 0 && !area_look(d->layers[hi - 1])) hi--;
	if (!hi) return r;
	Rect out = r, b = doc_bounds(d);
	for (int ty = 0; ty <= tile_of(d->h - 1); ty++)
		for (int tx = 0; tx <= tile_of(d->w - 1); tx++) {
			Rect t = rect_isect(tile_rect(tx, ty), b);
			if (!rect_is_empty(rect_isect(compose_look_reach(d, hi, t), r))) out = rect_union(out, t);
		}
	return out;
}
