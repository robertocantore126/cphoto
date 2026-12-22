/* The canvas while many layers are moved or transformed.
 *
 * Composing thousands of layers again at every pointer move cannot be done in a frame: the canvas ran
 * behind, and showed tiles of several positions at once. Here a worker makes three pictures of the view
 * once (compose_drag.h: under, moving, over) and each frame lays them over one another, so it costs the
 * same for one layer and for ten thousand. On release the pictures stay until the document's own tiles
 * are done, and a second drag of the same layers in that time just goes on from them.
 *
 * The moving layers are flattened together: one that blends otherwise than Normal, and an adjustment,
 * act inside their picture only until release. So a small set keeps the exact canvas as long as that
 * keeps up with the pointer. */
#define PC_MEM_TAG MEM_UI
#include "app_drag_view.h"
#include "compose_drag.h"
#include "job.h"
#include "trace/trace.h"

enum { MANY = 64, LATE_FRAMES = 3 }; /* from MANY layers on at once, else after LATE_FRAMES frames that ran behind */
enum { MOVED_PIXELS = 16 << 20 };
enum { ROUGH = 1000, ROUGH_SHIFT = 2 }; /* from ROUGH layers on, the first pictures are smaller: the exact ones take too long to wait for */
enum { RUNNING, DONE, DROPPED };

typedef struct {
	Document snap;
	uint8_t *moving;
	int shift, moved_shift;
	Rect fixed, moved;
	DragPic pic[DRAG_PICS];
	int at_x, at_y;     /* the drag's offset in snap */
	bool rough;
	volatile long state, stop;
} PicturesJob;

static struct {
	bool use, transform, open; /* this set is shown by pictures; Free Transform's; the button is down or the transform open */
	bool shown;                /* pictures are on the graphics card */
	bool idle;                 /* the document's own tiles are done; kept for another drag of the same layers */
	uint64_t doc_id;
	uint64_t serial;           /* s->edit_serial, once released */
	uint8_t *moving;
	int nlayers, nmoving, late;
	Rect reach;                /* what the moving layers cover, where the pictures were taken */
	int done_x, done_y;        /* earlier drags of the set */
	int at_x, at_y;            /* the offset the pictures were taken at */
	int shift;
	bool rough;
	Rect fixed, moved;
	Homography inv;            /* the transform's */
	float front;
	PicturesJob *job;
} g;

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
	if (g.shown) for (int k = 0; k < DRAG_PICS; k++) plat_gpu_drag_set(plat_present_gpu(), k, NULL, 0, 0, 0, 0, 1, 1);
	xfree(g.moving);
	memset(&g, 0, sizeof g);
}

bool app_drag_view_pending(void) { return g.use && !g.idle; }

/* ---- the drag ---- */

static bool move_drag(const Session *s) {
	return s->dragging && s->drag_tool == TOOL_MOVE && !s->move_marquee && !s->move_has_sel;
}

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
	g.use = n >= MANY;
	g.inv = (Homography){ { 1, 0, 0, 0, 1, 0, 0, 0, 1 } };
	g.front = 1.0f;
}

void app_drag_view_pressed(App *a) { if (a->s.doc && move_drag(&a->s)) begin(a, false); else if (g.use) app_drag_view_drop(); }

void app_drag_view_released(App *a, uint64_t serial_before) {
	if (!g.open || g.transform) return;
	if (a->s.edit_serial != serial_before) { g.done_x += a->s.move_dx; g.done_y += a->s.move_dy; } /* else it was put back */
	g.open = false;
	g.serial = a->s.edit_serial;
	if (!g.shown) app_drag_view_drop();
}


bool app_drag_view_transform(App *a, int n) {
	if (n < MANY || !a->gpu_canvas_active || !a->s.doc) return false;
	begin(a, true);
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
	if (!g.use || !g.transform) return;
	if (!applied || !g.shown) { app_drag_view_drop(); return; }
	g.open = false;
	g.serial = a->s.edit_serial;
}

/* ---- the pictures ---- */

static Rect grown(Rect r, int num, int den) { int x = rect_w(r) * num / den, y = rect_h(r) * num / den; return rect_make(r.x0 - x, r.y0 - y, r.x1 + x, r.y1 + y); }
static bool covers(Rect a, Rect b) { return rect_is_empty(b) || (b.x0 >= a.x0 && b.y0 >= a.y0 && b.x1 <= a.x1 && b.y1 <= a.y1); }

/* The part of the moving layers the view shows, in the place they had when the pictures were taken. */
static Rect moved_in_view(Rect vis, int dx, int dy) {
	if (!g.transform) return rect_make(vis.x0 - dx, vis.y0 - dy, vis.x1 - dx, vis.y1 - dy);
	return g.reach; /* a transform can bring any of it in */
}

static void job_start(App *a, Rect vis, int shift, int off_x, int off_y) {
	Document *d = a->s.doc;
	PicturesJob *j = xcalloc(1, sizeof *j);
	doc_clone_into(&j->snap, d);
	j->moving = xmalloc((size_t)imax(1, g.nlayers));
	memcpy(j->moving, g.moving, (size_t)g.nlayers);
	j->rough = !g.shown && g.nmoving >= ROUGH;
	j->shift = shift + (j->rough ? ROUGH_SHIFT : 0);
	j->at_x = off_x;
	j->at_y = off_y;
	j->fixed = rect_isect(vis, doc_bounds(d));
	Rect all = rect_make(g.reach.x0 + off_x, g.reach.y0 + off_y, g.reach.x1 + off_x, g.reach.y1 + off_y);
	j->moved = rect_isect(g.transform ? all : grown(vis, 1, 4), all);
	j->moved_shift = j->shift; /* a transform's holds all of them, also what is outside the view */
	while (((int64_t)rect_w(j->moved) >> j->moved_shift) * ((int64_t)rect_h(j->moved) >> j->moved_shift) > MOVED_PIXELS && j->moved_shift < 6) j->moved_shift++;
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
		ok = plat_gpu_drag_set(plat_present_gpu(), k, p->px, p->w, p->h, p->area.x0, p->area.y0, imax(1, rect_w(p->area)), imax(1, rect_h(p->area)));
	}
	if (ok) {
		g.shown = true;
		g.at_x = j->at_x; g.at_y = j->at_y;
		g.shift = j->shift;
		g.rough = j->rough;
		g.fixed = j->fixed; g.moved = j->moved;
	}
	job_free(j);
	if (!ok) app_drag_view_drop();
}

static bool draw(const PlatGpuViewParams *vp, int dx, int dy) {
	float inv[9] = { 1, 0, (float)-dx, 0, 1, (float)-dy, 0, 0, 1 };
	if (g.transform) for (int i = 0; i < 9; i++) inv[i] = (float)g.inv.m[i];
	return plat_gpu_drag_draw(plat_present_gpu(), vp, inv, g.transform ? g.front : 1.0f, g.transform);
}

static int offset_x(const App *a) { return g.done_x + (g.open && !g.transform ? a->s.move_dx : 0); }
static int offset_y(const App *a) { return g.done_y + (g.open && !g.transform ? a->s.move_dy : 0); }

int app_drag_view_before(App *a, const PlatGpuViewParams *vp) {
	Session *s = &a->s;
	if (!g.moving) return DRAG_VIEW_NONE;
	if (!s->doc || s->doc->id != g.doc_id || s->doc->nlayers != g.nlayers || (g.open && !g.transform && !move_drag(s)) ||
		(!g.open && (s->edit_serial != g.serial || s->dragging || a->ui.down))) { /* a press anywhere may begin another edit */
		app_drag_view_drop();
		return DRAG_VIEW_NONE;
	}
	if (!g.use) { /* a small set: only when the exact canvas cannot follow */
		g.late = compose_gpu_view_behind() ? g.late + 1 : 0;
		if (g.late < LATE_FRAMES) return DRAG_VIEW_NONE;
		g.use = true;
	}
	doc_hot_settle(s->doc); /* no compose does it for this frame, and the panels ask about layers */
	job_take();
	if (!g.use) return DRAG_VIEW_NONE;
	int dx = offset_x(a) - g.at_x, dy = offset_y(a) - g.at_y;
	int shift = vp->inv_zoom > 1.0 ? iclamp((int)floor(log2(vp->inv_zoom)), 0, 5) : 0;
	Rect vis = rect_make((int)floor(vp->pan_x), (int)floor(vp->pan_y), (int)ceil(vp->pan_x + vp->dst_w * vp->inv_zoom), (int)ceil(vp->pan_y + vp->dst_h * vp->inv_zoom));
	Rect all = rect_make(g.reach.x0 + g.at_x, g.reach.y0 + g.at_y, g.reach.x1 + g.at_x, g.reach.y1 + g.at_y);
	bool fits = g.shown && !g.rough && shift == g.shift && covers(g.fixed, rect_isect(vis, doc_bounds(s->doc))) &&
		(g.transform || covers(g.moved, rect_isect(moved_in_view(vis, dx, dy), all)));
	if (!fits && !g.job && g.open) job_start(a, vis, shift, offset_x(a), offset_y(a));
	if (!g.open || g.idle) return DRAG_VIEW_NONE; /* the document's own tiles, then app_drag_view_after */
	if (!g.shown) return g.nmoving >= MANY ? DRAG_VIEW_HOLD : DRAG_VIEW_NONE;
	PC_ZONE_BEGIN("drag.view", CAT_UI);
	bool ok = draw(vp, dx, dy);
	PC_ZONE_END();
	if (!ok) app_drag_view_drop();
	return ok ? DRAG_VIEW_DRAWN : DRAG_VIEW_NONE;
}

void app_drag_view_after(App *a, const PlatGpuViewParams *vp) {
	if (!g.use || g.open || g.idle || !g.shown) return;
	if (!compose_gpu_view_behind()) { if (g.transform) app_drag_view_drop(); else g.idle = true; }
	else if (!draw(vp, offset_x(a) - g.at_x, offset_y(a) - g.at_y)) app_drag_view_drop();
}
