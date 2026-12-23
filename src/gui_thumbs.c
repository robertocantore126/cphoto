/* Layers panel previews, cached. A preview is drawn again only when it may have changed: after a
 * history step (s->edit_serial), and for the active layer also when the composite changed (a stroke
 * in progress), at most every ACTIVE_EVERY_MS.
 *
 * They are made from the tiles' small copies (tile_mini), so a preview of any size costs about its
 * own pixels and neither unpacks nor computes the layer. When the copies themselves have to be made
 * it goes to a job, on a clone of the surface, and the panel shows the last one meanwhile. What a
 * frame has no time for sets a->thumbs_pending, which keeps the 120 ms timer giving frames. */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include "job.h"
#include "plat.h"
#include "trace/trace.h"
#include "trace/alloc.h"

#define THUMB_SLOTS 1024
#define THUMB_BYTES (24 << 20) /* of previews kept; the least recently drawn go first */
#define ACTIVE_EVERY_MS 150.0
#define BUDGET_MS 4.0
#define NOW_WORK 24            /* tiles read here rather than in a job: under a millisecond */
#define LATER_MAX 4

typedef struct {
	uint64_t doc_id, layer_id;
	int kind;        /* 0 the layer's pixels, 1 its mask */
	int rw, rh;      /* the rect it was built for */
} ThumbKey;

/* What an image was made from, to tell whether it still holds. */
typedef struct {
	uint64_t serial; /* layer version */
	int gen;         /* s->cache.generation */
	int64_t refined; /* tile_mini_refined, when some copy was a deferred tile's stand-in; else -1 */
	bool mask_on;
} ThumbOf;

typedef struct {
	ThumbKey key;
	ThumbOf of;
	bool valid, busy;
	double built_ms;
	uint64_t used;   /* frame it was last drawn */
	uint32_t *px;    /* gui_thumb_rect's width x height for the key */
} Thumb;

typedef struct {
	volatile long state; /* 0 free, 1 running, 2 done */
	ThumbKey key;
	ThumbOf of;
	Surface src;
	int ox, oy, dw, dh, tw, th;
	uint32_t *px;
} Later;

static Thumb g_t[THUMB_SLOTS];
static Later g_later[LATER_MAX];
static uint64_t g_frame;
static double g_spent;
static size_t g_bytes;

static bool same_key(const ThumbKey *a, const ThumbKey *b) {
	return a->layer_id == b->layer_id && a->doc_id == b->doc_id && a->kind == b->kind && a->rw == b->rw && a->rh == b->rh;
}

static size_t key_bytes(const ThumbKey *k) { return (size_t)imax(1, k->rw) * (size_t)imax(1, k->rh) * 4; }

static void drop(Thumb *t) {
	if (!t->px) return;
	g_bytes -= key_bytes(&t->key);
	xfree(t->px);
	memset(t, 0, sizeof *t);
}

static Thumb *find(const ThumbKey *k) {
	for (int i = 0; i < THUMB_SLOTS; i++) if (g_t[i].px && same_key(&g_t[i].key, k)) return &g_t[i];
	return NULL;
}

static Thumb *slot_for(const ThumbKey *k) {
	Thumb *t = find(k);
	if (t) { PC_COUNT(C_THUMB_HIT, 1); return t; }
	PC_COUNT(C_THUMB_MISS, 1);
	for (;;) {
		Thumb *lru = NULL, *empty = NULL;
		for (int i = 0; i < THUMB_SLOTS; i++) {
			if (!g_t[i].px) empty = &g_t[i];
			else if (!lru || g_t[i].used < lru->used) lru = &g_t[i];
		}
		if (empty && (g_bytes + key_bytes(k) <= THUMB_BYTES || !lru || lru->used == g_frame)) { t = empty; break; }
		drop(lru);
		PC_COUNT(C_THUMB_EVICT, 1);
	}
	t->px = xmalloc(key_bytes(k));
	t->key = *k;
	g_bytes += key_bytes(k);
	return t;
}

static int step_for(int dw, int tw) { /* 2 to 4 samples across a preview pixel, each an average itself (surface_read_rgba_step) */
	int step = 1;
	while (step < 256 && (double)step * 4.0 * tw <= dw) step *= 2;
	return step;
}

/* The samples whose places fall in preview pixel i of n, a document side long; at least one. */
static void span(int i, int n, int side, int org, int step, int count, int *a, int *b) {
	double k = (double)side / n;
	*a = iclamp((int)((i * k - org) / step), 0, count - 1);
	*b = iclamp((int)(((i + 1) * k - org) / step), *a + 1, count);
}

typedef struct {
	const Surface *s;
	int kind;
	bool mask_on;
	int ox, oy, dw, dh, tw, th;
	uint32_t *px;
	int step, gx, gy, gw, gh; /* the samples: every step-th pixel of the layer from (gx, gy) */
} Small;

enum { BAND = 8 }; /* preview rows done together */

static void small_band(void *ctx, int band) {
	const Small *c = (const Small *)ctx;
	int y0 = band * BAND, y1 = imin(c->th, y0 + BAND), chans = c->kind ? 1 : 4, check = imax(5, c->tw / 12), top, end, j0, j1, i0, i1;
	span(y0, c->th, c->dh, c->gy + c->oy, c->step, c->gh, &top, &j1);
	span(y1 - 1, c->th, c->dh, c->gy + c->oy, c->step, c->gh, &j0, &end);
	size_t mark = job_arena_mark();
	size_t bytes = (size_t)c->gw * (end - top) * chans * sizeof(float);
	float *kept = job_arena_alloc(bytes), *g = kept ? kept : xmalloc(bytes); /* the arena is only full for a very odd shape */
	int gy = c->gy + top * c->step;
	if (c->kind) surface_read_mask_step(c->s, c->gx, gy, c->gw, end - top, c->step, g);
	else surface_read_rgba_step(c->s, c->gx, gy, c->gw, end - top, c->step, g);
	for (int y = y0; y < y1; y++) {
		span(y, c->th, c->dh, c->gy + c->oy, c->step, c->gh, &j0, &j1);
		for (int x = 0; x < c->tw; x++) {
			span(x, c->tw, c->dw, c->gx + c->ox, c->step, c->gw, &i0, &i1);
			float sum[4] = { 0 }, inv = 1.0f / (float)((i1 - i0) * (j1 - j0));
			for (int j = j0; j < j1; j++) {
				const float *p = g + ((size_t)(j - top) * c->gw + i0) * chans;
				for (int i = i0; i < i1; i++, p += chans) {
					if (c->kind) { sum[0] += p[0]; continue; }
					float a = fclamp(p[3], 0.0f, 1.0f);
					for (int k = 0; k < 3; k++) sum[k] += fclamp(p[k], 0.0f, 1.0f) * a;
					sum[3] += a;
				}
			}
			int v[3];
			if (c->kind) {
				float m = sum[0] * inv;
				if (!c->mask_on) m = m * 0.45f + 0.3f;
				v[0] = v[1] = v[2] = iclamp((int)(m * 255.0f + 0.5f), 0, 255);
			} else {
				float chk = (((x / check + y / check) & 1) ? 132.0f : 168.0f) * (1.0f / 255.0f) * (1.0f - sum[3] * inv);
				for (int k = 0; k < 3; k++) v[k] = iclamp((int)((sum[k] * inv + chk) * 255.0f + 0.5f), 0, 255);
			}
			c->px[(size_t)y * c->tw + x] = rgb(v[0], v[1], v[2]);
		}
	}
	if (!kept) xfree(g);
	job_arena_reset(mark);
}

/* Draws tw x th pixels of the dw x dh document's view of s, which lies at (ox, oy) in it. */
static void draw_small(Small c) {
	c.step = step_for(c.dw, c.tw);
	c.gx = floor_div(-c.ox, c.step) * c.step; /* on the tiles' own grid, where the small copies have the pixels */
	c.gy = floor_div(-c.oy, c.step) * c.step;
	c.gw = (c.dw - c.ox - c.gx + c.step - 1) / c.step;
	c.gh = (c.dh - c.oy - c.gy + c.step - 1) / c.step;
	par_for((c.th + BAND - 1) / BAND, small_band, &c);
}

/* How many tiles would have to be read or computed (dear ones count more), up to a little over `most`;
 * *stand_in: some copy is not made of the tile's own pixels yet. */
static int tiles_to_read(const Surface *s, Rect r, bool small_copies, int most, bool *stand_in) {
	int work = 0;
	*stand_in = false;
	r = rect_isect(r, surface_tile_bounds(s));
	if (rect_is_empty(r)) return 0;
	for (int ty = tile_of(r.y0); ty <= tile_of(r.y1 - 1) && work <= most; ty++)
		for (int tx = tile_of(r.x0); tx <= tile_of(r.x1 - 1) && work <= most; tx++) {
			Tile *t = surface_tile_get(s, tx, ty);
			if (!t) continue;
			if (small_copies && t->mini) { *stand_in |= !t->mini_real; continue; }
			work += t->data ? (small_copies ? 1 : 0) : tile_is_deferred(t) ? NOW_WORK + 1 : 4;
		}
	return work;
}

static void later_run(void *ctx, int i) {
	(void)i;
	Later *w = (Later *)ctx;
	PC_ZONE_BEGIN("ui.preview_job", CAT_CPU);
	draw_small((Small){ &w->src, w->key.kind, w->of.mask_on, w->ox, w->oy, w->dw, w->dh, w->tw, w->th, w->px });
	bool stand_in;
	(void)tiles_to_read(&w->src, rect_make(-w->ox, -w->oy, w->dw - w->ox, w->dh - w->oy), true, 1 << 30, &stand_in);
	if (!stand_in) w->of.refined = -1;
	surface_free(&w->src);
	PC_ZONE_END();
	plat_barrier();
	plat_xchg(&w->state, 2);
}

static void installed(Thumb *t, ThumbOf of) {
	t->of = of;
	t->built_ms = now_ms();
	t->valid = true;
}

int gui_preview_px(PreviewSize s) { return s == PREVIEW_SMALL ? 40 : s == PREVIEW_LARGE ? 112 : 64; }

void gui_thumbs_frame(App *a) {
	g_frame++;
	g_spent = 0;
	a->thumbs_pending = false;
	for (int i = 0; i < LATER_MAX; i++) {
		Later *w = &g_later[i];
		if (w->state == 1) a->thumbs_pending = true;
		if (w->state != 2) continue;
		Thumb *t = find(&w->key);
		if (t) {
			memcpy(t->px, w->px, (size_t)w->tw * w->th * 4);
			t->busy = false;
			installed(t, w->of);
		}
		xfree(w->px);
		w->px = NULL;
		w->state = 0;
	}
}

static bool start_later(Thumb *t, const Surface *s, Later in) {
	Later *w = NULL;
	for (int i = 0; i < LATER_MAX && !w; i++) if (g_later[i].state == 0) w = &g_later[i];
	if (!w) return false;
	*w = in;
	w->state = 1;
	w->px = xmalloc((size_t)w->tw * w->th * 4);
	surface_clone(&w->src, s);
	t->busy = true;
	JobDesc jd = { JOB_PRIO_THUMB, 1, later_run, NULL, w, 0, NULL };
	if (job_submit(&jd).seq == 0) later_run(w, 0); /* no pool: done here */
	return true;
}

/* Is t's image still the layer's? Draws it again if not and the frame allows; false: nothing to show. */
static bool refresh(App *a, const Layer *l, Thumb *t) {
	Session *s = &a->s;
	Document *d = s->doc;
	bool active = d->nlayers && d->layers[d->active] == l, is_mask = t->key.kind == 1;
	const Surface *src = is_mask ? &l->mask : &l->pixels;
	uint64_t at = is_mask ? 0 : ((uint64_t)(uint32_t)l->ox << 32) ^ (uint32_t)l->oy;
	ThumbOf of = { src->ver ^ (l->gen * 0x9E3779B97F4A7C15ULL) ^ at, s->cache.generation, tile_mini_refined(), is_mask && l->mask_enabled };
	bool fresh = t->valid && t->of.serial == of.serial && t->of.mask_on == of.mask_on;
	/* the active layer being edited, or pixels that were only estimated when it was drawn */
	bool moving = fresh && ((active && t->of.gen != of.gen) || (t->of.refined >= 0 && t->of.refined != of.refined));
	if (fresh && !moving) return true;
	double now = now_ms();
	if (t->busy || (moving && now - t->built_ms < ACTIVE_EVERY_MS) || g_spent >= (t->valid ? BUDGET_MS : BUDGET_MS * 4)) {
		a->thumbs_pending = true;
		return t->valid;
	}
	Rect tr = gui_thumb_rect(d, rect_make(0, 0, t->key.rw, t->key.rh));
	int ox = is_mask ? 0 : l->ox, oy = is_mask ? 0 : l->oy, tw = rect_w(tr), th = rect_h(tr), step = step_for(d->w, tw);
	/* a layer still in the file: its embedded preview will do, if there is one */
	if (!(step >= 16 && !is_mask && surface_pyr_has_lvl1(src))) layer_ensure_loaded(l);
	bool stand_in;
	int work = tiles_to_read(src, rect_make(-ox, -oy, d->w - ox, d->h - oy), step >= MINI_STEP, NOW_WORK, &stand_in);
	if (work > NOW_WORK) {
		Later w = { 0, t->key, of, { 0 }, ox, oy, d->w, d->h, tw, th, NULL };
		start_later(t, src, w);
		a->thumbs_pending = true;
		g_spent += now_ms() - now;
		return t->valid;
	}
	draw_small((Small){ src, t->key.kind, of.mask_on, ox, oy, d->w, d->h, tw, th, t->px });
	if (!stand_in) of.refined = -1;
	PC_COUNT(C_THUMB_PIXELS, (int64_t)tw * th);
	installed(t, of);
	g_spent += now_ms() - now;
	return true;
}

/* Draws the cached preview of l's pixels (kind 0) or mask (kind 1) centred in r, clipped to the
 * frame buffer's clip. Returns false when it is not built yet (the caller leaves r empty). */
bool gui_thumb_draw(App *a, Rect r, const Layer *l, int kind) {
	Ui *u = &a->ui;
	Document *d = a->s.doc;
	if (!d || rect_is_empty(r)) return false;
	ThumbKey k = { d->id, l->id, kind, rect_w(r), rect_h(r) };
	Thumb *t = slot_for(&k);
	t->used = g_frame;
	if (!refresh(a, l, t)) return false;
	Rect tr = gui_thumb_rect(d, r), c = rect_isect(tr, u->fb.clip);
	if (rect_is_empty(c)) return true;
	for (int y = c.y0; y < c.y1; y++)
		memcpy(u->fb.px + (size_t)y * u->fb.w + c.x0, t->px + (size_t)(y - tr.y0) * rect_w(tr) + (c.x0 - tr.x0), (size_t)rect_w(c) * 4);
	return true;
}

/* The rect the preview occupies inside r (for the border around it): the document's shape. */
Rect gui_thumb_rect(const Document *d, Rect r) {
	double sc = fmin((double)rect_w(r) / d->w, (double)rect_h(r) / d->h);
	int tw = imax(1, (int)(d->w * sc)), th = imax(1, (int)(d->h * sc));
	return rect_xywh(r.x0 + (rect_w(r) - tw) / 2, r.y0 + (rect_h(r) - th) / 2, tw, th);
}
