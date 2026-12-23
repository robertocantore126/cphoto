/* The coarse-to-fine completion driver: port of PhotoCraft crates/algo/src/inpaint.rs
 * (complete_cow, build_pyramid, copy_up_coarser, seed_matches) and content_aware.rs's sampling
 * window and colour levels, remove.rs's close_loops. See inpaint.h. */
#define PC_MEM_TAG MEM_SCRATCH
#include "inpaint.h"
#include <math.h>
#include <string.h>

#define MAX_LEVELS 32

void inpaint_params_default(InpaintParams *p) {
	p->patch_radius = 3; p->em_iters = 10; p->min_em_iters = 3; p->pm_iters = 2; p->refine_extent = 192;
	p->adapt = inpaint_color_level(0);
	p->seed = 1;
}

InpaintAdapt inpaint_color_level(int level) {
	static const InpaintAdapt L[4] = { { 1.0f, 1.0f, 0.0f }, { 0.9f, 1.1f, 0.04f }, { 0.8f, 1.25f, 0.08f }, { 0.67f, 1.5f, 0.14f } };
	return L[level < 0 ? 0 : level > 3 ? 3 : level];
}

typedef struct { int w, h; float *img; uint8_t *px; } ILevel;
typedef struct { int w, h; float *img; int *field; IBox tbox; } ICoarser;

static void field_at(const ICoarser *c, int x, int y, int *sx, int *sy) {
	IBox t = c->tbox;
	*sx = *sy = IPATCH_NONE;
	if (!c->field || x < t.x0 || x >= t.x1 || y < t.y0 || y >= t.y1) return;
	size_t k = (size_t)(y - t.y0) * ibox_w(t) + (x - t.x0);
	*sx = c->field[k * 2]; *sy = c->field[k * 2 + 1];
}

/* the hole starts from the coarser level's pixels, scaled up */
static void copy_up_coarser(float *img, const uint8_t *px, int w, int ch, IBox hb, const ICoarser *c) {
	for (int y = hb.y0; y < hb.y1; y++)
		for (int x = hb.x0; x < hb.x1; x++)
			if (px[(size_t)y * w + x] == IPX_HOLE) {
				int sx = x / 2 < c->w - 1 ? x / 2 : c->w - 1, sy = y / 2 < c->h - 1 ? y / 2 : c->h - 1;
				memcpy(img + ((size_t)y * w + x) * ch, c->img + ((size_t)sy * c->w + sx) * ch, sizeof(float) * (size_t)ch);
			}
}

/* NNF init: the coarser level's matches scaled up where they land on a valid source, random
 * otherwise. True when any came from the coarser level. */
static bool seed_matches(const ISolver *s, const ICoarser *c, const int *src, int nsrc, IRng *rng, int *nnf) {
	IBox tb = s->tb;
	int tw = ibox_w(tb);
	bool up = false;
	for (int y = tb.y0; y < tb.y1; y++)
		for (int x = tb.x0; x < tb.x1; x++) {
			size_t k = (size_t)(y - tb.y0) * tw + (x - tb.x0);
			if (!s->targets[k]) continue;
			bool got = false;
			if (c && c->field) {
				int cx = x / 2 < c->w - 1 ? x / 2 : c->w - 1, cy = y / 2 < c->h - 1 ? y / 2 : c->h - 1, sx, sy;
				field_at(c, cx, cy, &sx, &sy);
				if (sx != IPATCH_NONE) {
					int mx = x + 2 * (sx - cx), my = y + 2 * (sy - cy);
					if (isolver_valid(s, mx, my)) { nnf[k * 2] = mx; nnf[k * 2 + 1] = my; got = true; }
				}
			}
			up |= got;
			if (!got) {
				int j = (int)(irng_next(rng) % (uint64_t)nsrc);
				nnf[k * 2] = src[j * 2]; nnf[k * 2 + 1] = src[j * 2 + 1];
			}
		}
	return up;
}

typedef struct {
	ILevel lv[MAX_LEVELS];
	IBox box[MAX_LEVELS];
	int ext[MAX_LEVELS], n;
	bool thin;
} IPyramid;

/* Shrinks until the hole is about four patches across (a thin hole: two patches thick). */
static void build_pyramid(IPyramid *py, int w, int h, int ch, float *img, const uint8_t *px, IBox hb0, int psz) {
	int thickness = inpaint_hole_thickness(w, hb0, px);
	int ext = ibox_w(hb0) > ibox_h(hb0) ? ibox_w(hb0) : ibox_h(hb0);
	py->thin = (int64_t)thickness * 4 <= ext;
	if (py->thin) ext = thickness;
	py->lv[0] = (ILevel){ w, h, img, (uint8_t *)px };
	py->box[0] = hb0; py->ext[0] = ext; py->n = 1;
	while (py->n < MAX_LEVELS) {
		ILevel *l = &py->lv[py->n - 1];
		if (ext <= (py->thin ? 2 : 4) * psz || l->w / 2 < 3 * psz || l->h / 2 < 3 * psz) break;
		ILevel d;
		inpaint_downsample(l->w, l->h, ch, l->img, l->px, &d.img, &d.px);
		d.w = (l->w + 1) / 2; d.h = (l->h + 1) / 2;
		IBox b = py->box[py->n - 1];
		py->box[py->n] = (IBox){ b.x0 / 2, b.y0 / 2, (b.x1 + 1) / 2, (b.y1 + 1) / 2 };
		ext = (ext + 1) / 2;
		py->ext[py->n] = ext;
		py->lv[py->n++] = d;
	}
}

static int *source_list(const uint8_t *valid, int w, int h, int n) {
	int *src = xmalloc((size_t)(n ? n : 1) * 2 * sizeof(int)), k = 0;
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++)
			if (valid[(size_t)y * w + x]) { src[k * 2] = x; src[k * 2 + 1] = y; k++; }
	return src;
}

/* the EM loop of one level, from its seeded match field */
static void solve_level(ISolver *s, int *nnf, float *cost, bool upsampled, int li, int nlev, bool refine_only,
	const InpaintParams *p) {
	int psz = 2 * s->r + 1;
	if (upsampled) { isolver_costs(s, nnf, cost); isolver_vote(s, nnf, cost); }
	int em = li + 1 == nlev ? p->em_iters : refine_only ? 1 : imax(p->em_iters >> (nlev - 1 - li), p->min_em_iters);
	int pm_iters = refine_only ? 1 : p->pm_iters;
	int full_search = s->w > s->h ? s->w : s->h;
	for (int it = 0; it < em; it++) {
		isolver_costs(s, nnf, cost);
		int radius = refine_only ? 2 : (li + 1 == nlev || it == 0) ? full_search : imin(4 * psz, full_search);
		for (int pass = 0; pass < pm_iters; pass++)
			isolver_patchmatch(s, nnf, cost, pass + it * pm_iters, p->seed + (uint64_t)(li * 1000 + it), radius);
		isolver_vote(s, nnf, cost);
	}
}

/* one level, coarse to fine: its first guess, then the EM loop; the result goes to *prev */
static bool run_level(IPyramid *py, int li, int ch, int r, const InpaintParams *p, ICoarser *prev) {
	ILevel *l = &py->lv[li];
	IBox hb = py->box[li];
	IBox tb = { imax(hb.x0 - r, 0), imax(hb.y0 - r, 0), imin(hb.x1 + r, l->w), imin(hb.y1 + r, l->h) };
	int nsrc = 0;
	uint8_t *valid = inpaint_valid_sources(l->w, l->h, r, l->px, &nsrc);
	if (li == 0 && nsrc == 0) { xfree(valid); return false; }
	int *src = source_list(valid, l->w, l->h, nsrc);
	bool have_coarser = prev->img != NULL;
	ICoarser coarser = *prev;
	if (have_coarser) copy_up_coarser(l->img, l->px, l->w, ch, hb, &coarser);
	else if (nsrc > 0 && (!py->thin || (uint64_t)ibox_area(hb) * (uint64_t)nsrc <= (1ull << 28)))
		inpaint_onion_peel(l->w, l->h, ch, r, l->img, l->px, hb, src, nsrc);
	else inpaint_membrane_init(l->w, l->h, ch, r, l->img, l->px, py->thin);
	memset(prev, 0, sizeof *prev);
	if (nsrc > 0) {
		ISolver s = { l->w, l->h, ch, r, l->img, l->px, valid, hb, tb, NULL, NULL, p->adapt,
			p->adapt.gain_lo != 1.0f || p->adapt.gain_hi != 1.0f || p->adapt.bias != 0.0f };
		s.targets = inpaint_targets(l->w, r, l->px, hb, tb);
		isolver_prepare(&s);
		size_t ta = ibox_area(tb) ? ibox_area(tb) : 1;
		int *nnf = xcalloc(ta * 2, sizeof(int));
		float *cost = xmalloc(ta * sizeof(float));
		for (size_t k = 0; k < ta; k++) cost[k] = INFINITY;
		IRng rng = irng_new(p->seed ^ ((uint64_t)li << 20));
		bool up = seed_matches(&s, have_coarser ? &coarser : NULL, src, nsrc, &rng, nnf);
		bool refine_only = li + 1 < py->n && py->ext[li] > p->refine_extent;
		solve_level(&s, nnf, cost, up, li, py->n, refine_only, p);
		if (li > 0) {
			for (size_t k = 0; k < ibox_area(tb); k++)
				if (!s.targets[k]) nnf[k * 2] = nnf[k * 2 + 1] = IPATCH_NONE;
			prev->field = nnf;
		} else xfree(nnf);
		xfree(cost); xfree(s.targets); xfree(s.full);
	}
	xfree(coarser.field);
	prev->w = l->w; prev->h = l->h; prev->img = l->img; prev->tbox = tb;
	xfree(valid); xfree(src);
	return true;
}

bool inpaint_complete(int w, int h, int ch, float *img, const uint8_t *px, const InpaintParams *p) {
	if (w <= 0 || h <= 0 || ch <= 0 || ch > 16) return w > 0 && h > 0;
	IBox hb0;
	if (!inpaint_hole_bounds(w, h, px, &hb0)) return true;
	int r = imin(imax(p->patch_radius, 1), 15), psz = 2 * r + 1;
	IPyramid py;
	memset(&py, 0, sizeof py);
	build_pyramid(&py, w, h, ch, img, px, hb0, psz);
	ICoarser prev;
	memset(&prev, 0, sizeof prev);
	bool ok = true;
	for (int li = py.n - 1; li >= 0; li--) {
		if (!run_level(&py, li, ch, r, p, &prev)) { ok = false; break; }
	}
	xfree(prev.field);
	for (int li = 1; li < py.n; li++) { xfree(py.lv[li].img); xfree(py.lv[li].px); }
	return ok;
}

/* The square of side 4*sqrt(max(w,50)*max(h,50)) centred on the hole's box, slid inside the
 * canvas (clipped only where the canvas is smaller); a longer selection keeps its whole length. */
static void window_span(int64_t c2, int extent, int lo, int hi, int64_t side, int *a0, int *a1) {
	if (side < extent) side = extent;
	if (side >= (int64_t)hi - lo) { *a0 = lo; *a1 = hi; return; }
	int64_t a = (c2 - side) / 2;
	if (a < lo) a = lo;
	if (a > hi - side) a = hi - side;
	*a0 = (int)a; *a1 = (int)(a + side);
}

Rect inpaint_sampling_window(Rect hole, Rect canvas) {
	Rect e = { 0, 0, 0, 0 };
	if (rect_is_empty(hole) || rect_is_empty(canvas)) return e;
	double w = (double)imax(rect_w(hole), 50), h = (double)imax(rect_h(hole), 50);
	int64_t side = (int64_t)llround(4.0 * sqrt(w * h));
	Rect o;
	window_span((int64_t)hole.x0 + hole.x1, rect_w(hole), canvas.x0, canvas.x1, side, &o.x0, &o.x1);
	window_span((int64_t)hole.y0 + hole.y1, rect_h(hole), canvas.y0, canvas.y1, side, &o.y0, &o.y1);
	return o;
}

void inpaint_close_loops(int w, int h, uint8_t *mask) {
	if (w <= 0 || h <= 0) return;
	size_t n = (size_t)w * h;
	uint8_t *outside = xcalloc(n, 1);
	int *stack = xmalloc(n * sizeof(int));
	size_t sp = 0;
#define VISIT(i) do { size_t i_ = (i); if (!mask[i_] && !outside[i_]) { outside[i_] = 1; stack[sp++] = (int)i_; } } while (0)
	for (int x = 0; x < w; x++) { VISIT((size_t)x); VISIT((size_t)(h - 1) * w + x); }
	for (int y = 0; y < h; y++) { VISIT((size_t)y * w); VISIT((size_t)y * w + w - 1); }
	while (sp > 0) {
		size_t i = (size_t)stack[--sp];
		int x = (int)(i % w), y = (int)(i / w);
		if (x > 0) VISIT(i - 1);
		if (x + 1 < w) VISIT(i + 1);
		if (y > 0) VISIT(i - w);
		if (y + 1 < h) VISIT(i + w);
	}
#undef VISIT
	for (size_t i = 0; i < n; i++) mask[i] = !outside[i];
	xfree(outside); xfree(stack);
}
