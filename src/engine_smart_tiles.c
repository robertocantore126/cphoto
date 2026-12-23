/* One Smart Filter over the result of the ones below it, left to be computed: tile by tile when a pixel
 * needs only its surroundings, else (and with a very wide reach) as a whole in the background. */
#define PC_MEM_TAG MEM_DOC
#include "engine_smart.h"
#include "raster_defer.h"
#include "spill.h"
#include "trace/arena.h"
#include "trace/trace.h"
#include <string.h>

typedef struct {
	FilterExParams p;
	GalleryStack gst;   /* instead of p */
	bool gallery, full; /* full: any pixel may need every other */
	int grow;
	Rect dom, region, only; /* the canvas, the filter's own area, the part asked for */
	SurfaceBox *box;    /* where the picture below has content */
	Surface masks[2];   /* for all filters, for this one */
	int nmasks;
	float opacity;
	BlendMode blend;
} SmartOp;
enum { SMART_NOW = 256 * 256, SMART_WHOLE_MOST = 64 << 20 /* pixels */, SMART_PAD = 64 };

static void op_load(SmartOp *o, const SmartFilterEntry *fe) {
	FilterKind k = (FilterKind)fe->kind;
	if (k == FILTER_GALLERY) {
		SmartGalleryBlob blob;
		memcpy(&blob, fe->params, sizeof blob);
		fg_smart_unpack(&blob, &o->gst);
		o->gallery = true;
		o->full = fg_stack_is_global(&o->gst);
		o->grow = fg_stack_reach(&o->gst);
		return;
	}
	memcpy(&o->p, fe->params, sizeof o->p);
	o->p.map_rgba = NULL; o->p.map_w = o->p.map_h = 0;
	o->p.base.kind = k;
	o->full = filter_ex_needs_full(k);
	o->grow = filter_ex_halo(&o->p);
}

int smart_filter_reach(const SmartFilterEntry *fe, bool *full) {
	SmartOp o = { 0 };
	op_load(&o, fe);
	*full = o.full;
	return o.grow;
}

static Rect grown(Rect r, int k) { return rect_make(r.x0 - k, r.y0 - k, r.x1 + k, r.y1 + k); }
static bool same(Rect a, Rect b) { return a.x0 == b.x0 && a.y0 == b.y0 && a.x1 == b.x1 && a.y1 == b.y1; }

/* What the filter changes when the picture below fills content; cut: the canvas or the area took something off. */
static Rect op_area(const SmartOp *o, Rect content, bool *cut) {
	if (o->full) { *cut = true; return o->dom; }
	if (rect_is_empty(content)) content = o->dom;
	Rect all = grown(content, imin(o->grow, SMART_PAD)), r = rect_isect(rect_isect(all, o->dom), o->region);
	if (!same(r, all) || !same(grown(r, o->grow), rect_isect(grown(r, o->grow), o->dom))) *cut = true;
	return r;
}

typedef struct { const SmartOp *o; const FilterPass *fp; const float *mask; float *wb; } MixJob;
enum { MIX_ROWS = 64 };

static void mix_rows(void *vp, int band) {
	const MixJob *j = vp;
	const FilterPass *fp = j->fp;
	float op = fclamp(j->o->opacity, 0.0f, 1.0f);
	for (int y = band * MIX_ROWS; y < imin((band + 1) * MIX_ROWS, fp->rh); y++) {
		const float *in = fp->in + ((size_t)(fp->ry + y) * fp->w + fp->rx) * 4, *out = fp->out + ((size_t)(fp->ry + y) * fp->w + fp->rx) * 4;
		float *wb = j->wb + (size_t)y * fp->rw * 4;
		const float *m = j->mask ? j->mask + (size_t)y * fp->rw : NULL;
		for (int x = 0; x < fp->rw; x++) {
			float cov = op * (m ? fclamp(m[x], 0.0f, 1.0f) : 1.0f);
			if (j->o->blend == BLEND_NORMAL) for (int c = 0; c < 4; c++) wb[x * 4 + c] = in[x * 4 + c] + (out[x * 4 + c] - in[x * 4 + c]) * cov;
			else composite(j->o->blend, in + x * 4, out + x * 4, cov, wb + x * 4);
		}
	}
}

/* The pixels of r of dst, from src. */
static void op_rect(const SmartOp *o, const Surface *src, Rect r, Surface *dst) {
	Rect g = o->full ? o->dom : rect_isect(grown(r, o->grow), o->dom);
	size_t n = (size_t)rect_area(g), m = (size_t)rect_area(r);
	Arena mem = { 0 };
	float *in = arena_floats(&mem, n * 4), *out = arena_floats(&mem, n * 4), *wb = arena_floats(&mem, m * 4);
	float *mask = o->nmasks ? arena_floats(&mem, m) : NULL, *other = o->nmasks > 1 ? arena_floats(&mem, m) : NULL;
	if (!in || !out || !wb || (o->nmasks && !mask) || (o->nmasks > 1 && !other)) { defer_whole_failed(); arena_free(&mem); return; }
	surface_read_rgba_region(src, g, in);
	if (mask) surface_read_mask_region(&o->masks[0], r, mask);
	if (other) {
		surface_read_mask_region(&o->masks[1], r, other);
		for (size_t i = 0; i < m; i++) mask[i] *= other[i];
	}
	FilterPass fp = { in, out, rect_w(g), rect_h(g), g.x0, g.y0, r.x0 - g.x0, r.y0 - g.y0, rect_w(r), rect_h(r) };
	if (o->gallery) fg_apply_stack(&o->gst, &fp, o->dom.x0, o->dom.y0, rect_w(o->dom), rect_h(o->dom));
	else filter_ex_apply(&o->p, &fp, rect_w(o->dom), rect_h(o->dom), o->dom.x0, o->dom.y0);
	MixJob j = { o, &fp, mask, wb };
	par_for((rect_h(r) + MIX_ROWS - 1) / MIX_ROWS, mix_rows, &j);
	surface_write_rgba_region(dst, r, wb);
	arena_free(&mem);
}

static void op_tile(Surface *dst, const Surface *src, Rect r, const void *vp) {
	const SmartOp *o = vp;
	bool cut = false;
	if (o->grow > 0 && !surface_has_tiles_in(src, grown(r, o->grow))) return; /* nothing within reach */
	if (!surface_box_holds(o->box, r)) r = rect_isect(r, op_area(o, surface_box_exact(o->box), &cut));
	if (!rect_is_empty(r)) op_rect(o, src, r, dst);
}

static void op_rough(const Surface *src, int tx, int ty, uint8_t *out, const void *vp) {
	const SmartOp *o = vp;
	engine_filter_mini(&o->p, o->dom, o->only, o->grow, src, tx, ty, out);
}

static void op_whole(Surface *s, void *vp) {
	const SmartOp *o = vp;
	bool cut = false;
	Rect r = rect_isect(op_area(o, surface_box_exact(o->box), &cut), o->only);
	if (rect_is_empty(r)) return;
	Surface src;
	surface_clone(&src, s);
	op_rect(o, &src, r, s);
	surface_free(&src);
	surface_prune(s);
}

static void op_free(void *vp) {
	SmartOp *o = vp;
	surface_box_release(o->box);
	for (int i = 0; i < o->nmasks; i++) surface_free(&o->masks[i]);
}

void smart_filter_defer(const Document *d, const SmartData *sd, Surface *s, const SmartFilterEntry *fe, const Rect *only, bool *cut) {
	SmartOp o = { .dom = doc_bounds(d), .opacity = fe->opacity, .blend = fe->blend };
	op_load(&o, fe);
	o.region = fe->has_region ? fe->region : o.dom;
	o.box = surface_box_new(s, false);
	o.only = op_area(&o, surface_box_outer(o.box), cut);
	if (only) o.only = rect_isect(o.only, *only);
	if (sd->has_filter_mask && sd->filter_mask_enabled) surface_clone(&o.masks[o.nmasks++], &sd->filter_mask);
	if (fe->has_mask && fe->mask_enabled) surface_clone(&o.masks[o.nmasks++], &fe->mask);
	int64_t area = rect_area(o.only);
	bool plain = !o.gallery && !o.nmasks && o.opacity >= 1.0f && o.blend == BLEND_NORMAL;
	if (area <= SMART_NOW) { op_whole(s, &o); op_free(&o); }
	else if (o.full || (o.grow > TILE_SIZE && area <= SMART_WHOLE_MOST))
		surface_defer_whole(s, o.only, &(WholeOp){ .fn = op_whole, .params = &o, .psize = sizeof o, .free_params = op_free, .all_tiles = true });
	else
		surface_defer_op(s, o.only, &(DeferOp){ .fn = op_tile, .params = &o, .psize = sizeof o, .free_params = op_free, .all_tiles = true,
			.rough_mini = plain ? op_rough : NULL });
}
