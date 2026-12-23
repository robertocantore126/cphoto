/* Edit > Stroke: a line along the edge of the selection, from the distance to it. */
#define PC_MEM_TAG MEM_SCRATCH
#include "ops.h"
#include "raster_defer.h"
#include "trace/arena.h"
#include <math.h>
#include <string.h>

typedef struct {
	Surface sel;
	Rect r, lr; /* in the document, in the layer */
	float width, rgba[4], opacity;
	int position;
	BlendMode mode;
	bool atop;
} StrokeOp;
enum { STROKE_NOW = 512 * 512 };

static void stroke_free(void *vp) { surface_free(&((StrokeOp *)vp)->sel); }

static void stroke_run(Surface *s, void *vp) {
	const StrokeOp *o = vp;
	int w = rect_w(o->r), h = rect_h(o->r);
	size_t n = (size_t)w * h;
	Arena mem = { 0 };
	float *mask = arena_floats(&mem, n), *d_in = arena_floats(&mem, n), *d_out = arena_floats(&mem, n), *dst = arena_floats(&mem, n * 4);
	if (!mask || !d_in || !d_out || !dst) { defer_whole_failed(); arena_free(&mem); return; }
	surface_read_mask_region(&o->sel, o->r, mask);
	for (size_t i = 0; i < n; i++) {
		d_in[i] = mask[i] < 0.5f ? 0.0f : 1e20f;
		d_out[i] = mask[i] >= 0.5f ? 0.0f : 1e20f;
	}
	edt_2d(d_in, w, h);
	edt_2d(d_out, w, h);
	surface_read_rgba_region(s, o->lr, dst);
	float width = o->width, hw = width * 0.5f;
	for (size_t i = 0; i < n; i++) {
		float sd = d_in[i] > 0.0f ? d_in[i] - 0.5f : 0.5f - d_out[i];
		float cov = o->position == 0 ? fclamp(fmin2(sd + 0.5f, width + 0.5f - sd), 0.0f, 1.0f)
		          : o->position == 2 ? fclamp(fmin2(-sd + 0.5f, width + 0.5f + sd), 0.0f, 1.0f)
		          : fclamp(hw + 0.5f - fabsf(sd), 0.0f, 1.0f);
		float eff = cov * o->opacity;
		if (eff <= 0.0f) continue;
		float out[4];
		if (o->atop) composite_atop(o->mode, dst + i * 4, o->rgba, eff, out);
		else composite(o->mode, dst + i * 4, o->rgba, eff, out);
		memcpy(dst + i * 4, out, sizeof out);
	}
	surface_write_rgba_region(s, o->lr, dst);
	arena_free(&mem);
}

Rect op_stroke_selection(Document *d, Layer *l, float width, int position, const float rgba[4], BlendMode mode, float opacity, bool preserve_alpha) {
	if (!d || !l || !d->has_selection || !doc_ptr_can(d, l, LOCK_ACT_PAINT) || width <= 0.0f) return rect_make(0, 0, 0, 0);
	Rect r = sel_work_rect(d, (int)ceilf(width) + 3);
	if (rect_is_empty(r)) return rect_make(0, 0, 0, 0);
	StrokeOp o = { .r = r, .lr = rect_make(r.x0 - l->ox, r.y0 - l->oy, r.x1 - l->ox, r.y1 - l->oy), .width = width, .opacity = opacity,
		.position = position, .mode = mode, .atop = preserve_alpha || doc_ptr_alpha_locked(d, l) };
	memcpy(o.rgba, rgba, sizeof o.rgba);
	surface_clone(&o.sel, &d->selection);
	if ((int64_t)rect_w(r) * rect_h(r) <= STROKE_NOW) { stroke_run(&l->pixels, &o); stroke_free(&o); }
	else surface_defer_whole(&l->pixels, o.lr, &(WholeOp){ .fn = stroke_run, .params = &o, .psize = sizeof o, .free_params = stroke_free, .all_tiles = true });
	return r;
}
