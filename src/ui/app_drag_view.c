/* The canvas while many layers are moved or transformed.
 *
 * Composing thousands of layers again at every pointer move cannot be done in a frame: the canvas ran
 * behind, and showed tiles of several positions at once. Here a worker makes three pictures of the view
 * once (compose_drag.h: under, moving, over) and each frame lays them over one another, so it costs the
 * same for one layer and for ten thousand. On release the pictures stay until the document's own tiles
 * are done, and a second drag of the same layers in that time just goes on from them.
 *
 * The view never shows a mix of old and new tiles: until there is a complete picture of the new state, by
 * either way, the last complete one stays. A second, small set of pictures holds the whole document, so
 * that a far drag, a pan or a zoom does not run past the edge of the sharp ones. When something else ends
 * a drag early (undo, cancel, another transform), a picture of the plain document is made the same way.
 *
 * Each picture is flattened by itself: a layer that blends otherwise than Normal, an adjustment and a Photo
 * Look act inside their picture only until release, which shows as wrong colors. So the exact canvas is kept
 * as long as it keeps up with the pointer, and much longer where the pictures would look different (exact()). */
#define PC_MEM_TAG MEM_UI
#include "app_drag_view.h"
#include "compose_drag.h"
#include "job.h"
#include "trace/trace.h"

enum { MANY = 64, LATE_FRAMES = 3 }; /* from MANY layers on at once, else after LATE_FRAMES frames that ran behind */
enum { SLOW_MS = 40, TOO_SLOW_MS = 150 }; /* how long the canvas takes for a picture when it runs behind; and when wrong colors are better than that */
enum { MOVED_PIXELS = 16 << 20, WHOLE_PIXELS = 1 << 19 };
enum { ROUGH = 1000, ROUGH_SHIFT = 2 }; /* from ROUGH layers on, the first pictures are smaller: the exact ones take too long to wait for */
enum { RUNNING, DONE, DROPPED };

typedef struct {
	Document snap;
	uint8_t *moving;
	int shift, moved_shift;
	Rect fixed, moved;
	DragPic pic[DRAG_PICS];
	int at_x, at_y;     /* the drag's offset in snap */
	bool rough, whole;
	volatile long state, stop;
} PicturesJob;

static struct {
	bool exact;                /* the pictures over one another look like the document */
	bool use, transform, open; /* shown by pictures; Free Transform's; the button is down or the transform open */
	bool shown, whole;         /* the sharp pictures, and the small ones of everything, are on the graphics card */
	bool idle;                 /* the document's own tiles are done; kept for another drag of the same layers */
	uint64_t doc_id;
	uint64_t serial;           /* s->edit_serial, once released */
	uint64_t gen;              /* c->gpu_dirty_gen when the button was last up */
	uint8_t *moving;
	int nlayers, nmoving, late;
	Rect reach;                /* what the moving layers cover before the drag */
	int done_x, done_y;        /* earlier drags of the set */
	int shift;
	bool rough;
	Rect fixed, moved;         /* moved: where the layers were before the drag */
	Homography inv;            /* the transform's */
	float front;
	PicturesJob *job;
	PlatGpu *gpu;              /* device holding the uploaded drag textures */
} g;

static struct { PlatGpuViewParams vp; uint64_t doc_id; } g_last; /* the view on screen; dst_w 0: not drawn here */
static int g_tf_late;     /* frames the transform's own preview ran behind */
static bool g_tf_open;    /* asked since the last frame */

static bool same_view(const PlatGpuViewParams *v, uint64_t doc_id) {
	const PlatGpuViewParams *o = &g_last.vp;
	return o->dst_w == v->dst_w && o->dst_h == v->dst_h && o->pan_x == v->pan_x && o->pan_y == v->pan_y &&
		o->inv_zoom == v->inv_zoom && o->bg_argb == v->bg_argb && g_last.doc_id == doc_id;
}
static void on_screen(const App *a, const PlatGpuViewParams *v) { g_last.vp = *v; g_last.doc_id = a->s.doc->id; }

static void job_free(PicturesJob *j) {
	for (int k = 0; k < DRAG_PICS; k++) drag_pic_free(&j->pic[k]);
	doc_free_fields_later(&j->snap);
	xfree(j->moving);
	xfree(j);
}

static void job_run(void *ctx, int i) {
	(void)i;
	PicturesJob *j = ctx;
	for (int k = 0; k < DRAG_PICS; k++) drag_pic_build(&j->snap, j->moving, k, k == DRAG_MOVED ? j->moved : j->fixed, k == DRAG_MOVED ? j->moved_shift : j->shift, &j->pic[k], &j->stop);
	if (plat_cas(&j->state, DONE, RUNNING) == DROPPED) job_free(j);
}

static void job_drop(void) {
	PicturesJob *j = g.job;
	if (!j) return;
	g.job = NULL;
	plat_xchg(&j->stop, 1);
	if (plat_cas(&j->state, DROPPED, RUNNING) == DONE) job_free(j);
}

void app_drag_view_drop(void) {
	job_drop();
	if (g.shown || g.whole) for (int k = 0; k < 2 * DRAG_PICS; k++) plat_gpu_drag_set(plat_present_gpu(), k, NULL, 0, 0, 0, 0, 1, 1);
	xfree(g.moving);
	memset(&g, 0, sizeof g);
}

void app_drag_view_off(void) {
	app_drag_view_drop();
	g_last.vp.dst_w = 0;
}

bool app_drag_view_busy(void) { return g.job || (g.moving && !g.open && !g.idle); }

bool app_drag_view_pending(void) { return g.use && !g.idle; }

/* ---- the drag ---- */

static bool move_drag(const Session *s) {
	return s->dragging && s->drag_tool == TOOL_MOVE && !s->move_marquee && !s->move_has_sel;
}

/* Do the three pictures laid over one another give what the document gives? */
static bool exact(const Document *d, const uint8_t *moving) {
	int hi = -1, lo = d->nlayers;
	for (int i = 0; i < d->nlayers; i++) if (moving[i] && d->layers[i]->kind != LAYER_GROUP) { hi = i; if (lo > i) lo = i; }
	for (int i = lo; i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		if (!l->visible) continue;
		if (l->kind == LAYER_GROUP) { /* its layers may be in more than one picture */
			if ((l->blend != BLEND_PASS_THROUGH && l->blend != BLEND_NORMAL) || l->opacity * l->fill_opacity < 1.0f || l->fx_stack || (l->has_mask && l->mask_enabled)) return false;
			continue;
		}
		if (i < hi && !moving[i]) return false; /* between them: it would go under */
		if (l->kind == LAYER_ADJUSTMENT || l->blend != BLEND_NORMAL || l->clipped || l->knockout || !layer_blend_if_is_default(l)) return false;
	}
	return true;
}

/* The canvas needs too long for a picture; want: what is too long. */
static bool canvas_slow(int want) { return compose_gpu_view_behind() && compose_gpu_view_took_ms() > want; }

/* So many layers that the canvas is not tried first. */
static bool at_once(void) { return g.nmoving >= ROUGH || (g.nmoving >= MANY && g.exact); }

static void begin(App *a, bool transform) {
	Document *d = a->s.doc;
	uint8_t *moving = xcalloc((size_t)imax(1, d->nlayers), 1);
	int n = 0;
	Rect reach = rect_make(0, 0, 0, 0);
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		if (!layer_in_move_set(d, i)) continue;
		moving[i] = 1;
		if (l->kind == LAYER_GROUP) continue;
		n++;
		reach = rect_union(reach, l->kind == LAYER_FILL || l->kind == LAYER_ADJUSTMENT ? doc_bounds(d) : rect_union(layer_tile_bounds(l), layer_fx_bounds(l)));
	}
	bool again = g.use && !transform && !g.transform && g.doc_id == d->id && g.nlayers == d->nlayers && g.serial == a->s.edit_serial &&
		!memcmp(g.moving, moving, (size_t)d->nlayers);
	if (again) { xfree(moving); g.open = true; g.idle = false; return; }
	app_drag_view_drop();
	g.moving = moving;
	g.nmoving = n;
	g.nlayers = d->nlayers;
	g.doc_id = d->id;
	g.reach = reach;
	g.transform = transform;
	g.open = true;
	g.exact = exact(d, moving);
	g.use = at_once();
	g.inv = (Homography){ { 1, 0, 0, 0, 1, 0, 0, 0, 1 } };
	g.front = 1.0f;
}

/* The document as it is now, nothing moving: until its own tiles are done. */
static void begin_plain(App *a) {
	Document *d = a->s.doc;
	app_drag_view_drop();
	if (!d) return;
	g.moving = xcalloc((size_t)imax(1, d->nlayers), 1);
	g.nlayers = d->nlayers;
	g.doc_id = d->id;
	g.serial = a->s.edit_serial;
	g.gen = a->s.cache.gpu_dirty_gen;
}

void app_drag_view_pressed(App *a) { if (a->s.doc && move_drag(&a->s)) begin(a, false); }

void app_drag_view_released(App *a, uint64_t serial_before) {
	if (!g.open || g.transform) return;
	if (a->s.edit_serial != serial_before) { g.done_x += a->s.move_dx; g.done_y += a->s.move_dy; } /* else it was put back */
	g.open = false;
	g.serial = a->s.edit_serial;
	g.gen = a->s.cache.gpu_dirty_gen;
}

void app_drag_view_keep(App *a) { if (g.moving && !g.open) g.gen = a->s.cache.gpu_dirty_gen; }

bool app_drag_view_late(void) {
	g_tf_open = true;
	g_tf_late = canvas_slow(SLOW_MS) ? g_tf_late + 1 : 0;
	return g_tf_late >= LATE_FRAMES;
}

bool app_drag_view_transform(App *a, int n, bool late) {
	g_tf_late = 0;
	bool slow = late && canvas_slow(TOO_SLOW_MS);
	if (!a->s.doc || (!late && (n < MANY || !a->gpu_canvas_active))) return false;
	begin(a, true);
	g.use = g.nmoving > 0 && (g.exact || slow || g.nmoving >= ROUGH);
	if (!g.use) app_drag_view_drop();
	return g.use;
}

void app_drag_view_quad(const double rect[4], const double quad[4][2]) {
	Homography h, inv;
	if (!g.use || !g.transform || !homography_rect_to_quad(rect, quad, &h) || !homography_inverse(&h, &inv)) return;
	double cx = (quad[0][0] + quad[2][0]) * 0.5, cy = (quad[0][1] + quad[2][1]) * 0.5;
	g.inv = inv;
	g.front = inv.m[6] * cx + inv.m[7] * cy + inv.m[8] >= 0.0 ? 1.0f : -1.0f;
}

void app_drag_view_transform_end(App *a, bool applied) {
	if (applied && g.use && g.transform && g.shown) {
		g.open = false;
		g.serial = a->s.edit_serial;
		g.gen = a->s.cache.gpu_dirty_gen;
	} else if (a->s.doc && g_last.vp.dst_w) begin_plain(a);
	else app_drag_view_drop();
}

/* ---- the pictures ---- */

static Rect grown(Rect r, int num, int den) { int x = rect_w(r) * num / den, y = rect_h(r) * num / den; return rect_make(r.x0 - x, r.y0 - y, r.x1 + x, r.y1 + y); }
static Rect moved_by(Rect r, int dx, int dy) { return rect_make(r.x0 + dx, r.y0 + dy, r.x1 + dx, r.y1 + dy); }
static bool covers(Rect a, Rect b) { return rect_is_empty(b) || (b.x0 >= a.x0 && b.y0 >= a.y0 && b.x1 <= a.x1 && b.y1 <= a.y1); }
static int shift_for(Rect r, int shift, int64_t most) {
	while (shift < 6 && ((int64_t)rect_w(r) >> shift) * ((int64_t)rect_h(r) >> shift) > most) shift++;
	return shift;
}

static void job_start(App *a, Rect vis, int shift, int off_x, int off_y, bool whole) {
	Document *d = a->s.doc;
	PicturesJob *j = xcalloc(1, sizeof *j);
	doc_clone_into(&j->snap, d);
	j->moving = xmalloc((size_t)imax(1, g.nlayers));
	memcpy(j->moving, g.moving, (size_t)g.nlayers);
	j->whole = whole;
	j->rough = !whole && !g.shown && (g.nmoving ? g.nmoving : g.nlayers) >= ROUGH;
	j->shift = shift + (j->rough ? ROUGH_SHIFT : 0);
	j->at_x = off_x;
	j->at_y = off_y;
	Rect all = moved_by(g.reach, off_x, off_y);
	j->fixed = whole ? doc_bounds(d) : rect_isect(vis, doc_bounds(d));
	j->moved = rect_isect(whole ? grown(doc_bounds(d), 1, 1) : g.transform ? all : grown(vis, 1, 4), all);
	if (whole) j->shift = shift_for(j->fixed, shift, WHOLE_PIXELS);
	j->moved_shift = shift_for(j->moved, j->shift, whole ? WHOLE_PIXELS : MOVED_PIXELS); /* a transform's holds all of them, also what is outside the view */
	g.job = j;
	JobDesc desc = { JOB_PRIO_COMMIT, 1, job_run, NULL, j, 0, NULL };
	JobHandle h = job_submit(&desc);
	if (h.seq == 0 && plat_cas(&j->state, RUNNING, RUNNING) == RUNNING) job_run(j, 0);
}

static void job_take(void) {
	PicturesJob *j = g.job;
	if (!j || plat_cas(&j->state, DONE, DONE) != DONE) return;
	g.job = NULL;
	bool ok = true;
	for (int k = 0; k < DRAG_PICS && ok; k++) {
		const DragPic *p = &j->pic[k];
		int dx = k == DRAG_MOVED ? j->at_x : 0, dy = k == DRAG_MOVED ? j->at_y : 0; /* placed where it was before the drag */
		ok = plat_gpu_drag_set(plat_present_gpu(), k + (j->whole ? DRAG_PICS : 0), p->px, p->w, p->h, p->area.x0 - dx, p->area.y0 - dy,
			imax(1, rect_w(p->area)), imax(1, rect_h(p->area)));
	}
	if (ok) g.gpu = plat_present_gpu();
	if (ok && j->whole) g.whole = true;
	else if (ok) {
		g.shown = true;
		g.shift = j->shift;
		g.rough = j->rough;
		g.fixed = j->fixed;
		g.moved = moved_by(j->moved, -j->at_x, -j->at_y);
	}
	job_free(j);
	if (!ok) app_drag_view_drop();
}

static int offset_x(const App *a) { return g.done_x + (g.open && !g.transform ? a->s.move_dx : 0); }
static int offset_y(const App *a) { return g.done_y + (g.open && !g.transform ? a->s.move_dy : 0); }

static bool draw(App *a, const PlatGpuViewParams *vp) {
	float inv[9] = { 1, 0, (float)-offset_x(a), 0, 1, (float)-offset_y(a), 0, 0, 1 };
	if (g.transform) for (int i = 0; i < 9; i++) inv[i] = (float)g.inv.m[i];
	bool ok = plat_gpu_drag_draw(plat_present_gpu(), vp, inv, g.transform ? g.front : 1.0f, g.transform);
	if (ok) on_screen(a, vp); else app_drag_view_drop();
	return ok;
}

/* Something else than the drag changed the document, or took over. */
static bool overtaken(const App *a) {
	const Session *s = &a->s;
	if (g.open) return !g.transform && !move_drag(s);
	return s->edit_serial != g.serial || s->dragging || (a->ui.down && s->cache.gpu_dirty_gen != g.gen);
}

static bool g_covered; /* the pictures reach over the whole view */

int app_drag_view_before(App *a, const PlatGpuViewParams *vp) {
	Session *s = &a->s;
	bool tf = g_tf_open && g_tf_late < LATE_FRAMES;
	g_tf_open = false;
	if (g.moving && (!s->doc || s->doc->id != g.doc_id || ((g.shown || g.whole) && g.gpu != plat_present_gpu()))) app_drag_view_drop();
	if (!s->doc) return DRAG_VIEW_NONE;
	bool same = same_view(vp, s->doc->id);
	if (g.moving && (s->doc->nlayers != g.nlayers || overtaken(a))) {
		if (s->dragging || a->ui.down) app_drag_view_drop(); /* the user works on: tile by tile, as it comes */
		else begin_plain(a);
	}
	if (!g.moving) return tf && same ? DRAG_VIEW_WHOLE : DRAG_VIEW_NONE;
	if (!a->ui.down) g.gen = s->cache.gpu_dirty_gen;
	if (g.idle) return DRAG_VIEW_NONE;
	if (!g.use) { /* a small set, or none: only when the exact canvas cannot follow */
		g.late = canvas_slow(g.nmoving && !g.exact ? TOO_SLOW_MS : SLOW_MS) ? g.late + 1 : 0;
		if (g.late < LATE_FRAMES) return same ? DRAG_VIEW_WHOLE : DRAG_VIEW_NONE;
		g.use = true;
	}
	doc_hot_settle(s->doc); /* no compose does it for this frame, and the panels ask about layers */
	job_take();
	if (!g.use) return DRAG_VIEW_NONE;
	int dx = offset_x(a), dy = offset_y(a), shift = vp->inv_zoom > 1.0 ? iclamp((int)floor(log2(vp->inv_zoom)), 0, 5) : 0;
	Rect vis = rect_make((int)floor(vp->pan_x), (int)floor(vp->pan_y), (int)ceil(vp->pan_x + vp->dst_w * vp->inv_zoom), (int)ceil(vp->pan_y + vp->dst_h * vp->inv_zoom));
	Rect doc = doc_bounds(s->doc);
	bool reach = g.shown && covers(g.fixed, rect_isect(vis, doc)) && (g.transform || covers(g.moved, rect_isect(moved_by(rect_isect(vis, doc), -dx, -dy), g.reach)));
	g_covered = reach || g.whole;
	if (g.transform && !g.open && !g_covered) { begin_plain(a); return DRAG_VIEW_NONE; } /* the layers are not where they were: no new picture of them */
	if (!g.job && (g.open || !g.transform)) {
		if (!reach || g.rough || shift != g.shift) job_start(a, vis, shift, dx, dy, false);
		else if (!g.whole) job_start(a, vis, shift, dx, dy, true);
	}
	if (!g.open) return same ? DRAG_VIEW_WHOLE : DRAG_VIEW_NONE; /* the document's own tiles, then app_drag_view_after */
	if (!g_covered && same) return g.shown || at_once() || g.transform ? DRAG_VIEW_DRAWN : DRAG_VIEW_WHOLE; /* the picture on screen stays */
	if (!g.shown) return at_once() || g.transform ? DRAG_VIEW_HOLD : DRAG_VIEW_NONE;
	PC_ZONE_BEGIN("drag.view", CAT_UI);
	bool ok = draw(a, vp);
	PC_ZONE_END();
	return ok ? DRAG_VIEW_DRAWN : DRAG_VIEW_NONE;
}

void app_drag_view_after(App *a, const PlatGpuViewParams *vp) {
	if (!a->s.doc) return;
	on_screen(a, vp);
	if (!g.moving || g.open || g.idle) return;
	g.gen = a->s.cache.gpu_dirty_gen; /* composing marks tiles too: no edit either */
	if (!compose_gpu_view_behind()) {
		if (g.transform || !g.shown || !g.nmoving) app_drag_view_drop(); else g.idle = true;
	} else if (g.shown && g_covered) draw(a, vp);
}
