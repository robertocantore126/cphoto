/* Layers panel thumbnails, cached. They used to be resampled from the layer's tiles on every frame:
 * one tile pin per thumbnail pixel, which kept every tile it touched marked as referenced and
 * unpacked spilled or LZ4-packed tiles back into RAM, frame after frame, to read one sample each.
 *
 * A thumbnail is rebuilt only when it may have changed: after a history step (s->edit_serial), and
 * for the active layer also when the composite changed (a stroke in progress), at most every
 * ACTIVE_EVERY_MS. Rebuilds share a per-frame time budget; what is left stale sets
 * a->thumbs_pending, which keeps the 120 ms timer giving frames until they catch up. */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include "trace/trace.h"

#define THUMB_SLOTS 1024
#define ACTIVE_EVERY_MS 150.0
#define BUDGET_MS 4.0

typedef struct {
	uint64_t doc_id, layer_id;
	int kind;        /* 0 the layer's pixels, 1 its mask */
	int rw, rh;      /* the rect it was built for */
	uint64_t serial; /* layer version when built */
	int gen;         /* s->cache.generation when built */
	bool mask_on;
	bool valid;
	double built_ms;
	uint64_t used;   /* frame it was last drawn: the least recent slot is reused */
	int tw, th;      /* the image inside the rect */
	uint32_t *px;
} Thumb;

static Thumb g_t[THUMB_SLOTS];
static uint64_t g_frame;
static double g_spent;

void gui_thumbs_frame(App *a) {
	g_frame++;
	g_spent = 0;
	a->thumbs_pending = false;
}

static Thumb *slot_for(uint64_t doc_id, uint64_t layer_id, int kind, int rw, int rh) {
	Thumb *lru = &g_t[0];
	for (int i = 0; i < THUMB_SLOTS; i++) {
		Thumb *t = &g_t[i];
		if (t->px && t->doc_id == doc_id && t->layer_id == layer_id && t->kind == kind && t->rw == rw && t->rh == rh) return t;
		if (t->used < lru->used) lru = &g_t[i];
	}
	lru->doc_id = doc_id; lru->layer_id = layer_id; lru->kind = kind;
	lru->rw = rw; lru->rh = rh;
	lru->valid = false;
	lru->px = xrealloc(lru->px, (size_t)imax(1, rw) * imax(1, rh) * 4);
	return lru;
}

static void build_pixels(const Document *d, const Layer *l, Thumb *t) {
	double sc = fmin((double)t->rw / d->w, (double)t->rh / d->h);
	t->tw = imax(1, (int)(d->w * sc));
	t->th = imax(1, (int)(d->h * sc));
	double inv_sc = 1.0 / sc;
	int ss = inv_sc >= 3.0 ? 3 : (inv_sc >= 1.5 ? 2 : 1);
	float inv_n = 1.0f / (float)(ss * ss);
	for (int y = 0; y < t->th; y++) {
		for (int x = 0; x < t->tw; x++) {
			float ar = 0, ag = 0, ab = 0, aa = 0;
			for (int sy = 0; sy < ss; sy++) {
				int dy = iclamp((int)((y + (sy + 0.5) / ss) * inv_sc), 0, d->h - 1) - l->oy;
				for (int sx = 0; sx < ss; sx++) {
					int dx = iclamp((int)((x + (sx + 0.5) / ss) * inv_sc), 0, d->w - 1) - l->ox;
					float px[4];
					surface_read_rgba(&l->pixels, dx, dy, px);
					float a = fclamp(px[3], 0.0f, 1.0f);
					ar += fclamp(px[0], 0.0f, 1.0f) * a;
					ag += fclamp(px[1], 0.0f, 1.0f) * a;
					ab += fclamp(px[2], 0.0f, 1.0f) * a;
					aa += a;
				}
			}
			ar *= inv_n; ag *= inv_n; ab *= inv_n; aa *= inv_n;
			float chk = (((x / 5 + y / 5) & 1) ? 132.0f : 168.0f) * (1.0f / 255.0f);
			int r = iclamp((int)((ar + (1.0f - aa) * chk) * 255.0f + 0.5f), 0, 255);
			int g = iclamp((int)((ag + (1.0f - aa) * chk) * 255.0f + 0.5f), 0, 255);
			int b = iclamp((int)((ab + (1.0f - aa) * chk) * 255.0f + 0.5f), 0, 255);
			t->px[(size_t)y * t->tw + x] = rgb(r, g, b);
		}
	}
}

static void build_mask(const Document *d, const Layer *l, Thumb *t) {
	t->tw = t->rw;
	t->th = t->rh;
	double sx_step = (double)d->w / t->tw, sy_step = (double)d->h / t->th;
	int ss = (sx_step >= 2.0 || sy_step >= 2.0) ? 2 : 1;
	float inv_n = 1.0f / (float)(ss * ss);
	for (int y = 0; y < t->th; y++) {
		for (int x = 0; x < t->tw; x++) {
			float v = 0.0f;
			for (int sy = 0; sy < ss; sy++) {
				int dy = iclamp((int)((y + (sy + 0.5) / ss) * sy_step), 0, d->h - 1);
				for (int sx = 0; sx < ss; sx++) {
					int dx = iclamp((int)((x + (sx + 0.5) / ss) * sx_step), 0, d->w - 1);
					v += surface_sample0(&l->mask, dx, dy);
				}
			}
			v *= inv_n;
			if (!l->mask_enabled) v = v * 0.45f + 0.3f;
			int g = iclamp((int)(fclamp(v, 0.0f, 1.0f) * 255.0f + 0.5f), 0, 255);
			t->px[(size_t)y * t->tw + x] = rgb(g, g, g);
		}
	}
}

/* Is t's image still the layer's? Rebuild it if not and the frame allows; false: nothing to show. */
static bool refresh(App *a, const Layer *l, Thumb *t) {
	Session *s = &a->s;
	Document *d = s->doc;
	bool active = d->nlayers && d->layers[d->active] == l;
	bool mask_on = t->kind == 1 && l->mask_enabled;
	uint64_t lver = (t->kind == 0)
		? (l->pixels.ver ^ (l->gen * 0x9E3779B97F4A7C15ULL) ^ ((uint64_t)(uint32_t)l->ox << 32) ^ (uint32_t)l->oy)
		: (l->mask.ver ^ (l->gen * 0x9E3779B97F4A7C15ULL));
	bool fresh = t->valid && t->serial == lver && t->mask_on == mask_on;
	bool moving = fresh && active && t->gen != s->cache.generation; /* the active layer being edited */
	if (fresh && !moving) return true;
	double now = now_ms();
	if (moving && now - t->built_ms < ACTIVE_EVERY_MS) { a->thumbs_pending = true; return true; }
	if (t->valid && g_spent >= BUDGET_MS) { a->thumbs_pending = true; return true; }
	if (!t->valid && g_spent >= BUDGET_MS * 4) { a->thumbs_pending = true; return false; }
	layer_ensure_loaded(l);
	if (t->kind == 0) build_pixels(d, l, t);
	else build_mask(d, l, t);
	PC_COUNT(C_THUMB_PIXELS, (int64_t)t->tw * t->th);
	double after = now_ms();
	g_spent += after - now;
	t->built_ms = after;
	t->serial = lver;
	t->gen = s->cache.generation;
	t->mask_on = mask_on;
	t->valid = true;
	return true;
}

/* Draws the cached thumbnail of l's pixels (kind 0) or mask (kind 1) centred in r, clipped to the
 * frame buffer's clip. Returns false when it is not built yet (the caller leaves r empty). */
bool gui_thumb_draw(App *a, Rect r, const Layer *l, int kind) {
	Ui *u = &a->ui;
	Document *d = a->s.doc;
	if (!d || rect_is_empty(r)) return false;
	Thumb *t = slot_for(d->id, l->id, kind, rect_w(r), rect_h(r));
	t->used = g_frame;
	if (!refresh(a, l, t)) return false;
	Rect tr = rect_xywh(r.x0 + (rect_w(r) - t->tw) / 2, r.y0 + (rect_h(r) - t->th) / 2, t->tw, t->th);
	Rect c = rect_isect(tr, u->fb.clip);
	if (rect_is_empty(c)) return true;
	for (int y = c.y0; y < c.y1; y++)
		memcpy(u->fb.px + (size_t)y * u->fb.w + c.x0, t->px + (size_t)(y - tr.y0) * t->tw + (c.x0 - tr.x0), (size_t)rect_w(c) * 4);
	return true;
}

/* The rect the pixel thumbnail occupies inside r (for the border around it). */
Rect gui_thumb_rect(const Document *d, Rect r) {
	double sc = fmin((double)rect_w(r) / d->w, (double)rect_h(r) / d->h);
	int tw = imax(1, (int)(d->w * sc)), th = imax(1, (int)(d->h * sc));
	return rect_xywh(r.x0 + (rect_w(r) - tw) / 2, r.y0 + (rect_h(r) - th) / 2, tw, th);
}
