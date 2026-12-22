/* Free Transform's live preview on the resident GPU compositor: the transformed layers keep their
 * own pixels and the shader samples a texture of each through one homography (HLSL_RES_TF_FN), so
 * a drag uploads nothing. The state is bound to the compositor that holds the texture.
 *
 * Only the shader knows about it. A tile composed on the CPU (knockout, Equalize, the flattened
 * prefix of the partial route, a full tile pool) would show such a layer where it was before the
 * transform, so compose_gpu_tf_note_cpu raises `failed` and app_canvas.c puts the CPU preview in
 * its place in the same frame. */
#define PC_MEM_TAG MEM_CACHE
#include "compose.h"
#include "compose_gpu_thread.h"
#include "plat.h"
#include "trace/trace.h"
#include <string.h>

struct GpuTfSnap {
	volatile int64_t refs;
	GpuTfLayer *l;
	uint32_t *ht;
	uint32_t cap;
	int n;
	uint64_t *hid_ht;
	uint32_t hid_cap;
	int nhid;
	uint64_t ver, hid_ver;
	float inv_m[9], front;
};

static struct {
	CompGpu *cg;
	GpuTfSnap *snap;
	uint64_t ver, hid_ver;
	bool failed, xf_owned, xf_multi;
	uint64_t xf_id, xf_rev;
} g_tf = { .ver = 1, .hid_ver = 1 };
/* Writers are all on the UI thread, which swaps immutable GpuTfSnap pointers under g_tf_lock.
 * Workers hold a refcounted snapshot bound via t_tf_snap so they never race with UI updates. */
static PlatRw g_tf_lock;
static __declspec(thread) const GpuTfSnap *t_tf_snap = NULL;

static void tf_snap_free(GpuTfSnap *s) {
	if (!s) return;
	pc_free(s->l); pc_free(s->ht); pc_free(s->hid_ht); pc_free(s);
}

static GpuTfSnap *tf_snap_clone(const GpuTfSnap *src, bool copy_layers, bool copy_hid) {
	GpuTfSnap *s = (GpuTfSnap *)pc_calloc(1, sizeof(GpuTfSnap), MEM_CACHE);
	s->refs = 1; s->ver = g_tf.ver; s->hid_ver = g_tf.hid_ver;
	if (src) { memcpy(s->inv_m, src->inv_m, sizeof s->inv_m); s->front = src->front; }
	else { s->inv_m[0] = s->inv_m[4] = s->inv_m[8] = 1.0f; s->front = 1.0f; }
	if (src && copy_layers && src->n > 0) {
		s->n = src->n; s->cap = src->cap;
		s->l = (GpuTfLayer *)pc_alloc((size_t)s->n * sizeof(GpuTfLayer), MEM_CACHE);
		memcpy(s->l, src->l, (size_t)s->n * sizeof(GpuTfLayer));
		s->ht = (uint32_t *)pc_alloc((size_t)s->cap * sizeof(uint32_t), MEM_CACHE);
		memcpy(s->ht, src->ht, (size_t)s->cap * sizeof(uint32_t));
	}
	if (src && copy_hid && src->nhid > 0) {
		s->nhid = src->nhid; s->hid_cap = src->hid_cap;
		s->hid_ht = (uint64_t *)pc_alloc((size_t)s->hid_cap * sizeof(uint64_t), MEM_CACHE);
		memcpy(s->hid_ht, src->hid_ht, (size_t)s->hid_cap * sizeof(uint64_t));
	}
	return s;
}

GpuTfSnap *compose_gpu_tf_snap_hold(void) {
	plat_rw_shared(&g_tf_lock);
	GpuTfSnap *s = g_tf.snap;
	if (s) plat_add64(&s->refs, 1);
	plat_rw_shared_done(&g_tf_lock);
	return s;
}

void compose_gpu_tf_snap_release(GpuTfSnap *s) {
	if (s && plat_add64(&s->refs, -1) == 0) tf_snap_free(s);
}

void compose_gpu_tf_snap_bind(const GpuTfSnap *s) { t_tf_snap = s; }
bool compose_gpu_tf_snap_bound(void) { return t_tf_snap != NULL; }
void compose_gpu_tf_snap_apply(const GpuTfSnap *s, PlatGpuRes *res) {
	if (s && s->n > 0 && res) plat_gpu_res_set_tf(res, s->inv_m, s->front);
}

void compose_gpu_tf_apply_current(PlatGpuRes *res) { compose_gpu_tf_snap_apply(g_tf.snap, res); }

static const GpuTfSnap *tf_cur(void) { return t_tf_snap ? t_tf_snap : g_tf.snap; }
static uint32_t tf_hash_cap(uint64_t id, uint32_t cap) { return (uint32_t)((id * 0x9E3779B97F4A7C15ull) >> 32) & (cap - 1); }

static void tf_drop(void) {
	plat_rw_exclusive(&g_tf_lock);
	GpuTfSnap *old = g_tf.snap;
	g_tf.snap = NULL; g_tf.cg = NULL;
	g_tf.xf_owned = false; g_tf.xf_id = 0; g_tf.xf_rev = 0; g_tf.xf_multi = false;
	g_tf.ver++; g_tf.hid_ver++;
	plat_rw_exclusive_done(&g_tf_lock);
	compose_gpu_tf_snap_release(old);
}

/* Updates the hidden layer set using an immutable snapshot swap (no UI thread wait). */
void compose_gpu_tf_set_hidden(const uint64_t *ids, int n) {
	plat_rw_exclusive(&g_tf_lock);
	GpuTfSnap *old = g_tf.snap;
	g_tf.ver++; g_tf.hid_ver++;
	GpuTfSnap *ns = tf_snap_clone(old, true, false);
	if (ids && n > 0) {
		uint32_t cap = 16u;
		while (cap < (uint32_t)n * 2u) cap *= 2u;
		ns->hid_ht = (uint64_t *)pc_calloc(cap, sizeof(uint64_t), MEM_CACHE);
		ns->hid_cap = cap; ns->nhid = n;
		for (int i = 0; i < n; i++) {
			if (!ids[i]) continue;
			uint32_t h = tf_hash_cap(ids[i], cap);
			while (ns->hid_ht[h]) h = (h + 1) & (cap - 1);
			ns->hid_ht[h] = ids[i];
		}
	}
	g_tf.snap = (ns->n > 0 || ns->nhid > 0) ? ns : NULL;
	if (!g_tf.snap) tf_snap_free(ns);
	plat_rw_exclusive_done(&g_tf_lock);
	compose_gpu_tf_snap_release(old);
}

static bool tf_snap_hidden(const GpuTfSnap *s, uint64_t layer_id) {
	if (!s || !s->nhid || !layer_id) return false;
	for (uint32_t h = tf_hash_cap(layer_id, s->hid_cap); s->hid_ht[h]; h = (h + 1) & (s->hid_cap - 1))
		if (s->hid_ht[h] == layer_id) return true;
	return false;
}

bool compose_gpu_tf_hidden(uint64_t layer_id) { return tf_snap_hidden(tf_cur(), layer_id); }

/* S2: sync live Layer.xf onto the GPU warp shader when no interactive preview owns it. */
void compose_gpu_xf_sync(CompGpu *cg, const Document *d) {
	if (!cg || !d || !CPHOTO_SW(CPHOTO_LIVE_XF)) return;
	if (g_tf.snap && g_tf.snap->n > 0 && !g_tf.xf_owned) return;
	const Layer *xl = NULL;
	int nact = 0;
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		if (l->visible && l->xf.active) { if (!xl) xl = l; nact++; }
	}
	/* One shader matrix serves every warp entry: with two or more live transforms, refuse the
	 * GPU preview and let the CPU path draw them (app_canvas drops the GPU canvas on failed). */
	if (nact > 1) {
		if (g_tf.xf_owned) compose_gpu_tf_end();
		g_tf.xf_multi = true;
		return;
	}
	g_tf.xf_multi = false;
	if (!xl) { if (g_tf.xf_owned) compose_gpu_tf_end(); return; }
	if (g_tf.xf_owned && g_tf.cg == cg && g_tf.xf_id == xl->id && g_tf.xf_rev == xl->xf.rev) return;
	Rect sr = xl->xf.src_bb;
	if (rect_is_empty(sr)) sr = xl->kind == LAYER_GROUP ? doc_bounds(d) : surface_content_bounds(&xl->pixels);
	if (rect_is_empty(sr)) { if (g_tf.xf_owned) compose_gpu_tf_end(); return; }
	int sw = imax(1, rect_w(sr)), sh = imax(1, rect_h(sr));
	double k = fmin(1.0, 2048.0 / imax(sw, sh));
	int tw = imax(1, (int)lround(sw * k)), th = imax(1, (int)lround(sh * k));
	uint32_t *atlas = (uint32_t *)pc_alloc((size_t)tw * th * 4u, MEM_SCRATCH);
	if (xl->kind == LAYER_GROUP) {
		/* in bands of 64 source rows: one float buffer of the whole group was 16 bytes a pixel on the UI thread */
		enum { BAND = 64 };
		float *fbuf = (float *)pc_alloc((size_t)sw * BAND * 4u * sizeof(float), MEM_SCRATCH);
		int band_y0 = -1;
		for (int y = 0; y < th; y++) {
			int sy = iclamp((int)(((y + 0.5) / th) * sh), 0, sh - 1);
			if (band_y0 < 0 || sy >= band_y0 + BAND) {
				band_y0 = sy - sy % BAND;
				Rect br = rect_make(sr.x0, sr.y0 + band_y0, sr.x1, sr.y0 + imin(sh, band_y0 + BAND));
				compose_group_tile_isolated(d, xl, br, fbuf);
			}
			uint8_t *o = (uint8_t *)(atlas + (size_t)y * tw);
			for (int x = 0; x < tw; x++, o += 4) {
				int sx = iclamp((int)(((x + 0.5) / tw) * sw), 0, sw - 1);
				const float *p = fbuf + ((size_t)(sy - band_y0) * sw + sx) * 4u;
				for (int c = 0; c < 4; c++) o[c] = (uint8_t)(fclamp(p[c], 0.0f, 1.0f) * 255.0f + 0.5f);
			}
		}
		pc_free(fbuf);
	} else {
		float *row = (float *)pc_alloc((size_t)sw * 4u * sizeof(float), MEM_SCRATCH);
		bool msk = xl->has_mask && xl->mask_enabled; /* the warp entry carries no mask: it goes in the alpha, as the preview's */
		float *mrow = msk ? (float *)pc_alloc((size_t)sw * sizeof(float), MEM_SCRATCH) : NULL;
		for (int y = 0; y < th; y++) {
			int sy = sr.y0 + iclamp((int)(((y + 0.5) / th) * sh), 0, sh - 1);
			Rect rr = rect_make(sr.x0 - xl->ox, sy - xl->oy, sr.x1 - xl->ox, sy - xl->oy + 1);
			surface_read_rgba_region(&xl->pixels, rr, row);
			if (mrow) surface_read_mask_region(&xl->mask, rr, mrow);
			uint8_t *o = (uint8_t *)(atlas + (size_t)y * tw);
			for (int x = 0; x < tw; x++, o += 4) {
				int sx = iclamp((int)(((x + 0.5) / tw) * sw), 0, sw - 1);
				const float *p = row + (size_t)sx * 4;
				for (int c = 0; c < 3; c++) o[c] = (uint8_t)(fclamp(p[c], 0.0f, 1.0f) * 255.0f + 0.5f);
				o[3] = (uint8_t)(fclamp(p[3] * (mrow ? mrow[sx] : 1.0f), 0.0f, 1.0f) * 255.0f + 0.5f);
			}
		}
		pc_free(mrow); pc_free(row);
	}
	GpuTfLayer gl = { xl->id, 0u, tw, th, sr, xl->xf.dst_bb };
	if (compose_gpu_tf_begin(cg, &gl, 1, atlas, (size_t)tw * th)) {
		if (xl->kind == LAYER_GROUP) {
			uint64_t *hids = (uint64_t *)pc_alloc((size_t)d->nlayers * sizeof(uint64_t), MEM_SCRATCH);
			int nh = 0;
			for (int i = 0; i < d->nlayers; i++)
				if (doc_is_descendant(d, i, xl->id)) hids[nh++] = d->layers[i]->id;
			compose_gpu_tf_set_hidden(hids, nh);
			pc_free(hids);
		}
		float inv_f[9];
		for (int j = 0; j < 9; j++) inv_f[j] = (float)xl->xf.inv[j];
		compose_gpu_tf_update(inv_f, xl->xf.front, &xl->xf.dst_bb, 1);
		g_tf.xf_owned = true; g_tf.xf_id = xl->id; g_tf.xf_rev = xl->xf.rev;
	}
	pc_free(atlas);
}

bool compose_gpu_tf_begin(CompGpu *cg, const GpuTfLayer *layers, int n, const uint32_t *atlas, size_t n_uints) {
	compose_gpu_tf_end();
	PlatGpuRes *res = compose_gpu_res(cg);
	if (!res || !layers || n <= 0 || !atlas || n_uints == 0) return false;
	for (int i = 0; i < n; i++) /* the shader entry packs the sizes in 16 bits */
		if (rect_w(layers[i].src) > 65535 || rect_h(layers[i].src) > 65535 || layers[i].tw > 65535 || layers[i].th > 65535) return false;
	PC_ZONE_BEGIN("gpu.tf_upload", CAT_UI);
	bool ok = plat_gpu_res_upload_tf(res, atlas, n_uints);
	PC_ZONE_END();
	if (!ok) return false;
	plat_rw_exclusive(&g_tf_lock);
	GpuTfSnap *old = g_tf.snap;
	g_tf.ver++;
	GpuTfSnap *ns = tf_snap_clone(NULL, false, false);
	ns->l = (GpuTfLayer *)pc_alloc((size_t)n * sizeof(GpuTfLayer), MEM_CACHE);
	memcpy(ns->l, layers, (size_t)n * sizeof(GpuTfLayer));
	ns->cap = 16u;
	while (ns->cap < (uint32_t)n * 2u) ns->cap *= 2u;
	ns->ht = (uint32_t *)pc_calloc(ns->cap, sizeof(uint32_t), MEM_CACHE);
	ns->n = n;
	for (int i = 0; i < n; i++) {
		uint32_t h = tf_hash_cap(layers[i].id, ns->cap);
		while (ns->ht[h]) h = (h + 1) & (ns->cap - 1);
		ns->ht[h] = (uint32_t)i + 1;
	}
	g_tf.snap = ns; g_tf.cg = cg;
	plat_rw_exclusive_done(&g_tf_lock);
	compose_gpu_tf_snap_release(old);
	static const float identity[9] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
	plat_gpu_res_set_tf(res, identity, 1.0f);
	return true;
}

/* inv_m maps document pixels back to the untransformed document; dst_bbs: where each layer lands. */
void compose_gpu_tf_update(const float inv_m[9], float front, const Rect *dst_bbs, int n) {
	if (!g_tf.cg) return;
	plat_rw_exclusive(&g_tf_lock);
	GpuTfSnap *old = g_tf.snap;
	if (!old || n != old->n) { plat_rw_exclusive_done(&g_tf_lock); return; }
	g_tf.ver++;
	GpuTfSnap *ns = tf_snap_clone(old, true, true);
	for (int i = 0; i < n; i++) ns->l[i].dst_bb = dst_bbs[i];
	memcpy(ns->inv_m, inv_m, 9 * sizeof(float));
	ns->front = front;
	g_tf.snap = ns;
	plat_rw_exclusive_done(&g_tf_lock);
	compose_gpu_tf_snap_release(old);
	/* a running request keeps the matrix it started with (compose_gpu_tf_snap_apply); the next brings this one */
	if (!compose_gpu_thread_busy()) plat_gpu_res_set_tf(compose_gpu_res(g_tf.cg), inv_m, front);
}

void compose_gpu_tf_end(void) {
	if (g_tf.cg) {
		compose_gpu_thread_wait_idle(); /* cancels it: a pass on its way reads the texture dropped here */
		plat_gpu_res_clear_tf(compose_gpu_res(g_tf.cg));
	}
	tf_drop();
	g_tf.failed = false;
}

/* The compositor is going away with the texture (device change). */
void compose_gpu_tf_forget(const CompGpu *cg) {
	if (!g_tf.cg || g_tf.cg != cg) return;
	tf_drop();
	g_tf.failed = true;
}

static const GpuTfLayer *tf_snap_find(const GpuTfSnap *s, uint64_t layer_id) {
	if (!s || !s->n) return NULL;
	for (uint32_t h = tf_hash_cap(layer_id, s->cap); s->ht[h]; h = (h + 1) & (s->cap - 1))
		if (s->l[s->ht[h] - 1].id == layer_id) return &s->l[s->ht[h] - 1];
	return NULL;
}

const GpuTfLayer *compose_gpu_tf_find(uint64_t layer_id) { return tf_snap_find(tf_cur(), layer_id); }

uint64_t compose_gpu_tf_ver(void) { const GpuTfSnap *s = tf_cur(); return s ? s->ver : g_tf.ver; }
uint64_t compose_gpu_tf_hid_ver(void) { const GpuTfSnap *s = tf_cur(); return s ? s->hid_ver : g_tf.hid_ver; }
bool compose_gpu_tf_active(void) { const GpuTfSnap *s = tf_cur(); return s != NULL && (s->n > 0 || s->nhid > 0); }

bool compose_gpu_tf_is_hidden(uint64_t layer_id) {
	if (!layer_id) return false;
	if (t_tf_snap) return tf_snap_hidden(t_tf_snap, layer_id);
	plat_rw_shared(&g_tf_lock);
	bool h = tf_snap_hidden(g_tf.snap, layer_id);
	plat_rw_shared_done(&g_tf_lock);
	return h;
}

/* Any thread: the preview version when the layer is transformed or hidden by the preview, else
 * `otherwise`. Pointer-free, so nothing outlives the shared lock. */
uint64_t compose_gpu_tf_layer_ver(uint64_t layer_id, uint64_t otherwise) {
	if (t_tf_snap) return tf_snap_find(t_tf_snap, layer_id) ? t_tf_snap->ver : tf_snap_hidden(t_tf_snap, layer_id) ? t_tf_snap->hid_ver : otherwise;
	plat_rw_shared(&g_tf_lock);
	const GpuTfSnap *s = g_tf.snap;
	uint64_t v = s ? (tf_snap_find(s, layer_id) ? s->ver : tf_snap_hidden(s, layer_id) ? s->hid_ver : otherwise) : otherwise;
	plat_rw_shared_done(&g_tf_lock);
	return v;
}
bool compose_gpu_tf_failed(void) { return g_tf.failed || g_tf.xf_multi; }

bool compose_gpu_tf_note_cpu(const Document *d, const GpuCpuJob *jobs, int njobs) {
	const GpuTfSnap *s = tf_cur();
	if (!s || (!s->n && !s->nhid)) return false;
	if (g_tf.failed) return true;
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		if (!l->visible) continue;
		const GpuTfLayer *t = tf_snap_find(s, l->id);
		bool hid = !t && tf_snap_hidden(s, l->id);
		if (!t && !hid) continue;
		Rect was = layer_tile_bounds(l);
		Rect src = t ? t->src : rect_make(0, 0, 0, 0);
		Rect dst = t ? t->dst_bb : rect_make(0, 0, 0, 0);
		for (int j = 0; j < njobs; j++) {
			if (i < jobs[j].start_li || i >= jobs[j].end_li) continue;
			Rect tr = tile_rect(jobs[j].tx, jobs[j].ty);
			if (rect_is_empty(rect_isect(tr, dst)) && rect_is_empty(rect_isect(tr, was)) &&
				rect_is_empty(rect_isect(tr, src))) continue;
			g_tf.failed = true;
			return true;
		}
	}
	return false;
}

/* ---- P2.1: Per-tile GPU entry plan cache ---- */

enum { GPU_PLAN_SLOTS = 512 };

typedef struct {
	uint64_t key;
	uint32_t tidx;
	int count, cap;
	GpuResEntry *entries;
} GpuPlanSlot;

struct GpuPlanCache {
	GpuPlanSlot s[GPU_PLAN_SLOTS];
};

GpuPlanCache *gpu_plan_cache_create(void) {
	return (GpuPlanCache *)pc_calloc(1, sizeof(GpuPlanCache), MEM_CACHE);
}

void gpu_plan_cache_clear(GpuPlanCache *pc) {
	if (!pc) return;
	for (int i = 0; i < GPU_PLAN_SLOTS; i++) { pc->s[i].key = 0; pc->s[i].count = 0; }
}

void gpu_plan_cache_destroy(GpuPlanCache *pc) {
	if (!pc) return;
	for (int i = 0; i < GPU_PLAN_SLOTS; i++) pc_free(pc->s[i].entries);
	pc_free(pc);
}

static uint32_t plan_slot_idx(uint32_t tidx, uint64_t key) {
	uint64_t h = (key ^ ((uint64_t)tidx * 0x9E3779B97F4A7C15ULL)) * 0xBF58476D1CE4E5B9ULL;
	return (uint32_t)(h >> 32) & (GPU_PLAN_SLOTS - 1u);
}

bool gpu_plan_cache_get(const GpuPlanCache *pc, uint32_t tidx, uint64_t key, const GpuResEntry **out, int *out_n) {
	if (!pc || !key || CPHOTO_SW(CPHOTO_NO_GPU_PLAN_CACHE)) return false;
	const GpuPlanSlot *sl = &pc->s[plan_slot_idx(tidx, key)];
	if (sl->key != key || sl->tidx != tidx) return false;
	*out = sl->entries; *out_n = sl->count;
	return true;
}

void gpu_plan_cache_put(GpuPlanCache *pc, uint32_t tidx, uint64_t key, const GpuResEntry *entries, int n) {
	if (!pc || !key || n < 0 || n > 4096 || CPHOTO_SW(CPHOTO_NO_GPU_PLAN_CACHE)) return;
	GpuPlanSlot *sl = &pc->s[plan_slot_idx(tidx, key)];
	if (n > sl->cap) {
		int nc = sl->cap < 32 ? 32 : sl->cap * 2;
		while (nc < n) nc *= 2;
		pc_free(sl->entries);
		sl->entries = (GpuResEntry *)pc_alloc((size_t)nc * sizeof(GpuResEntry), MEM_CACHE);
		sl->cap = nc;
	}
	if (n > 0) memcpy(sl->entries, entries, (size_t)n * sizeof(GpuResEntry));
	sl->key = key; sl->tidx = tidx; sl->count = n;
}

/* ---- P4.1 / P4.3: Frozen-group TreeCache tile -> RGBA8 straight for GPU ---- */

bool gpu_frozen_group_unpack(TreeCache *tc, uint64_t group_id, int tx, int ty, uint64_t *out_stamp, uint8_t *out_rgba8) {
	if (!tc || !out_stamp || !out_rgba8 || CPHOTO_SW(CPHOTO_NO_GPU_FROZEN_GROUP)) return false;
	TreeTile *tt = tree_cache_get(tc, group_id, tx, ty, 0, TREE_TILE_FULL);
	if (!tt) return false;
	if (tt->w != TILE_SIZE || tt->h != TILE_SIZE || !tt->px) { tree_tile_release(tt); return false; }
	*out_stamp = tt->stamp;
	const uint16_t *p = tt->px;
	for (size_t i = 0; i < (size_t)TILE_SIZE * TILE_SIZE; i++) {
		uint32_t a16 = p[i * 4 + 3];
		if (a16 == 0u) { out_rgba8[i * 4 + 0] = out_rgba8[i * 4 + 1] = out_rgba8[i * 4 + 2] = out_rgba8[i * 4 + 3] = 0u; continue; }
		uint32_t r = (uint32_t)p[i * 4 + 0] * 255u / a16;
		uint32_t g = (uint32_t)p[i * 4 + 1] * 255u / a16;
		uint32_t b = (uint32_t)p[i * 4 + 2] * 255u / a16;
		out_rgba8[i * 4 + 0] = (uint8_t)(r > 255u ? 255u : r);
		out_rgba8[i * 4 + 1] = (uint8_t)(g > 255u ? 255u : g);
		out_rgba8[i * 4 + 2] = (uint8_t)(b > 255u ? 255u : b);
		out_rgba8[i * 4 + 3] = (uint8_t)((a16 * 255u + 32767u) / 65535u);
	}
	tree_tile_release(tt);
	return true;
}
