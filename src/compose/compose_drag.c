/* Pictures for a drag preview (compose_drag.h). */
#define PC_MEM_TAG MEM_CACHE
#include "compose_drag.h"
#include "compose.h"
#include "job.h"
#include "trace/trace.h"

typedef struct {
	const Document *sub;
	DragPic *out;
	const volatile long *stop;
	int nx, part;
} PicJob;

static void part_worker(void *ctx, int i) {
	const PicJob *j = ctx;
	if (j->stop && *j->stop) return;
	DragPic *o = j->out;
	int x0 = (i % j->nx) * j->part, y0 = (i / j->nx) * j->part, x1 = imin(x0 + j->part, o->w), y1 = imin(y0 + j->part, o->h);
	int ax = o->area.x0 >> o->shift, ay = o->area.y0 >> o->shift;
	float *f = xmalloc((size_t)(x1 - x0) * (size_t)(y1 - y0) * 4 * sizeof(float));
	compose_region_shift(j->sub, rect_make(ax + x0, ay + y0, ax + x1, ay + y1), o->shift, f);
	const float *p = f;
	for (int y = y0; y < y1; y++) {
		uint8_t *q = o->px + ((size_t)y * o->w + x0) * 4;
		for (int x = x0; x < x1; x++, p += 4, q += 4) {
			float a = fclamp(p[3], 0.0f, 1.0f) * 255.0f;
			for (int c = 0; c < 3; c++) q[c] = (uint8_t)(fclamp(p[c], 0.0f, 1.0f) * a + 0.5f);
			q[3] = (uint8_t)(a + 0.5f);
		}
	}
	xfree(f);
}

/* The layers of one part, with the groups they are in. */
static int part_flags(const Document *d, const uint8_t *moving, int part, uint8_t *in) {
	int hi = -1, n = 0;
	for (int i = 0; i < d->nlayers; i++) if (moving[i]) hi = i;
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		bool want = part == DRAG_MOVED ? moving[i] : !moving[i] && (part == DRAG_UNDER) == (hi < 0 || i < hi);
		if (!want || l->kind == LAYER_GROUP) continue; /* groups come with what is in them */
		in[i] = 1;
		n++;
	}
	for (int i = 0; i < d->nlayers; i++) { /* a group is above its layers: one pass reaches every ancestor */
		uint64_t pid = in[i] ? d->layers[i]->parent_id : 0;
		if (!pid) continue;
		int g = doc_find_layer_by_id(d, pid);
		if (g >= 0) in[g] = 1;
	}
	return n;
}

bool drag_pic_build(const Document *d, const uint8_t *moving, int part, Rect area, int shift, DragPic *out, const volatile long *stop) {
	int k = 1 << shift;
	*out = (DragPic){ .shift = shift };
	area = rect_make(floor_div(area.x0, k) * k, floor_div(area.y0, k) * k, -floor_div(-area.x1, k) * k, -floor_div(-area.y1, k) * k);
	if (rect_is_empty(area)) return false;
	uint8_t *in = xcalloc((size_t)imax(1, d->nlayers), 1);
	if (!part_flags(d, moving, part, in)) { xfree(in); return false; }
	PC_ZONE_BEGIN("drag.picture", CAT_WORKER);
	out->area = area;
	out->w = rect_w(area) >> shift;
	out->h = rect_h(area) >> shift;
	out->px = xcalloc((size_t)out->w * (size_t)out->h, 4);
	Document sub = *d;
	sub.layers = xmalloc((size_t)imax(1, d->nlayers) * sizeof *sub.layers);
	Layer *plain = xmalloc((size_t)imax(1, d->nlayers) * sizeof *plain);
	sub.nlayers = 0; sub.cap = d->nlayers; sub.llist = NULL; sub.hot = NULL; sub.hot_lock = 0; sub.kids = NULL; sub.kids_lock = 0;
	int np = 0;
	for (int i = 0; i < d->nlayers; i++) {
		if (!in[i]) continue;
		const Layer *l = d->layers[i];
		if (l->kind == LAYER_GROUP && part != DRAG_UNDER && !moving[i] && l->fx_stack) { /* its effects follow all of its layers: shown once */
			plain[np] = *l;
			plain[np].fx = NULL;
			plain[np].fx_stack = NULL;
			l = &plain[np++];
		}
		sub.layers[sub.nlayers++] = (Layer *)l;
	}
	xfree(in);
	compose_kids_ensure(&sub);
	int size = 256;
	while (size > 64 && (int64_t)out->w * out->h < (int64_t)size * size * 32) size /= 2; /* enough parts for every core */
	int nx = (out->w + size - 1) / size, ny = (out->h + size - 1) / size;
	PicJob j = { &sub, out, stop, nx, size };
	par_for(nx * ny, part_worker, &j);
	doc_kids_free(&sub);
	xfree(sub.layers);
	xfree(plain);
	PC_ZONE_NOTE("part %d, %d layers, %d x %d, shift %d", part, sub.nlayers, out->w, out->h, shift);
	PC_ZONE_END();
	if (stop && *stop) { drag_pic_free(out); return false; }
	return true;
}

void drag_pic_free(DragPic *p) { xfree(p->px); p->px = NULL; }
