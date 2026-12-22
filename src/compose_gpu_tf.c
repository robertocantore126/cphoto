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

static struct {
	CompGpu *cg;
	GpuTfLayer *l;
	uint32_t *ht;   /* layer id -> index + 1, open addressing: every layer of the document asks */
	uint32_t cap;
	int n;
	uint64_t *hid_ht;
	uint32_t hid_cap;
	int nhid;
	uint64_t ver, hid_ver;
	bool failed, xf_owned, xf_multi;
	uint64_t xf_id, xf_rev;
} g_tf = { .ver = 1, .hid_ver = 1 };
/* Writers are all on the UI thread, which reads without it; compose_gpu_tf_layer_ver takes it shared
 * for the compositor workers (S1 CPU graph lookup), which must not see the tables being freed. */
static PlatRw g_tf_lock;

static uint32_t tf_hash(uint64_t id) { return (uint32_t)((id * 0x9E3779B97F4A7C15ull) >> 32) & (g_tf.cap - 1); }

static void tf_drop(void) {
	plat_rw_exclusive(&g_tf_lock);
	pc_free(g_tf.l); pc_free(g_tf.ht); pc_free(g_tf.hid_ht);
	g_tf.l = NULL; g_tf.ht = NULL; g_tf.hid_ht = NULL;
	g_tf.n = 0; g_tf.cap = 0; g_tf.nhid = 0; g_tf.hid_cap = 0; g_tf.cg = NULL;
	g_tf.xf_owned = false; g_tf.xf_id = 0; g_tf.xf_rev = 0; g_tf.xf_multi = false;
	g_tf.ver++; g_tf.hid_ver++;
	plat_rw_exclusive_done(&g_tf_lock);
}

/* A preview starts or ends: the compose worker must not be reading it. It never gets here itself: a view with a live
 * transform is composed on the UI thread (compose_gpu_view_frame). */
void compose_gpu_tf_set_hidden(const uint64_t *ids, int n) {
	compose_gpu_thread_wait_idle();
	plat_rw_exclusive(&g_tf_lock);
	pc_free(g_tf.hid_ht); g_tf.hid_ht = NULL; g_tf.hid_cap = 0; g_tf.nhid = 0;
	if (!ids || n <= 0) { g_tf.ver++; g_tf.hid_ver++; plat_rw_exclusive_done(&g_tf_lock); return; }
	uint32_t cap = 16u;
	while (cap < (uint32_t)n * 2u) cap *= 2u;
	g_tf.hid_ht = (uint64_t *)pc_calloc(cap, sizeof(uint64_t), MEM_CACHE);
	g_tf.hid_cap = cap; g_tf.nhid = n;
	for (int i = 0; i < n; i++) {
		if (!ids[i]) continue;
		uint32_t h = (uint32_t)((ids[i] * 0x9E3779B97F4A7C15ull) >> 32) & (cap - 1);
		while (g_tf.hid_ht[h]) h = (h + 1) & (cap - 1);
		g_tf.hid_ht[h] = ids[i];
	}
	g_tf.ver++; g_tf.hid_ver++;
	plat_rw_exclusive_done(&g_tf_lock);
}

bool compose_gpu_tf_hidden(uint64_t layer_id) {
	if (!g_tf.nhid || !layer_id) return false;
	for (uint32_t h = (uint32_t)((layer_id * 0x9E3779B97F4A7C15ull) >> 32) & (g_tf.hid_cap - 1);
	     g_tf.hid_ht[h]; h = (h + 1) & (g_tf.hid_cap - 1))
		if (g_tf.hid_ht[h] == layer_id) return true;
	return false;
}

/* S2: sync live Layer.xf onto the GPU warp shader when no interactive preview owns it. */
void compose_gpu_xf_sync(CompGpu *cg, const Document *d) {
	if (!cg || !d || !CPHOTO_SW(CPHOTO_LIVE_XF)) return;
	if (g_tf.n > 0 && !g_tf.xf_owned) return;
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
	compose_gpu_thread_wait_idle();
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
	g_tf.l = (GpuTfLayer *)pc_alloc((size_t)n * sizeof(GpuTfLayer), MEM_CACHE);
	memcpy(g_tf.l, layers, (size_t)n * sizeof(GpuTfLayer));
	g_tf.cap = 16u;
	while (g_tf.cap < (uint32_t)n * 2u) g_tf.cap *= 2u;
	g_tf.ht = (uint32_t *)pc_calloc(g_tf.cap, sizeof(uint32_t), MEM_CACHE);
	for (int i = 0; i < n; i++) {
		uint32_t h = tf_hash(layers[i].id);
		while (g_tf.ht[h]) h = (h + 1) & (g_tf.cap - 1);
		g_tf.ht[h] = (uint32_t)i + 1;
	}
	g_tf.cg = cg; g_tf.n = n; g_tf.ver++;
	plat_rw_exclusive_done(&g_tf_lock);
	static const float identity[9] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
	plat_gpu_res_set_tf(res, identity, 1.0f);
	return true;
}

/* inv_m maps document pixels back to the untransformed document; dst_bbs: where each layer lands. */
void compose_gpu_tf_update(const float inv_m[9], float front, const Rect *dst_bbs, int n) {
	if (!g_tf.cg || n != g_tf.n) return;
	plat_rw_exclusive(&g_tf_lock);
	for (int i = 0; i < n; i++) g_tf.l[i].dst_bb = dst_bbs[i];
	g_tf.ver++;
	plat_rw_exclusive_done(&g_tf_lock);
	plat_gpu_res_set_tf(compose_gpu_res(g_tf.cg), inv_m, front);
}

void compose_gpu_tf_end(void) {
	compose_gpu_thread_wait_idle();
	if (g_tf.cg) plat_gpu_res_clear_tf(compose_gpu_res(g_tf.cg));
	tf_drop();
	g_tf.failed = false;
}

/* The compositor is going away with the texture (device change). */
void compose_gpu_tf_forget(const CompGpu *cg) {
	if (!g_tf.cg || g_tf.cg != cg) return;
	tf_drop();
	g_tf.failed = true;
}

const GpuTfLayer *compose_gpu_tf_find(uint64_t layer_id) {
	if (!g_tf.n) return NULL;
	for (uint32_t h = tf_hash(layer_id); g_tf.ht[h]; h = (h + 1) & (g_tf.cap - 1))
		if (g_tf.l[g_tf.ht[h] - 1].id == layer_id) return &g_tf.l[g_tf.ht[h] - 1];
	return NULL;
}

uint64_t compose_gpu_tf_ver(void) { return g_tf.ver; }
uint64_t compose_gpu_tf_hid_ver(void) { return g_tf.hid_ver; }
bool compose_gpu_tf_active(void) { return *(volatile int *)&g_tf.n > 0 || *(volatile int *)&g_tf.nhid > 0; }

bool compose_gpu_tf_is_hidden(uint64_t layer_id) {
	if (!*(volatile int *)&g_tf.nhid || !layer_id) return false;
	plat_rw_shared(&g_tf_lock);
	bool h = compose_gpu_tf_hidden(layer_id);
	plat_rw_shared_done(&g_tf_lock);
	return h;
}

/* Any thread: the preview version when the layer is transformed or hidden by the preview, else
 * `otherwise`. Pointer-free, so nothing outlives the shared lock. */
uint64_t compose_gpu_tf_layer_ver(uint64_t layer_id, uint64_t otherwise) {
	if (!*(volatile int *)&g_tf.n && !*(volatile int *)&g_tf.nhid) return otherwise;
	plat_rw_shared(&g_tf_lock);
	uint64_t v = compose_gpu_tf_find(layer_id) ? g_tf.ver : compose_gpu_tf_hidden(layer_id) ? g_tf.hid_ver : otherwise;
	plat_rw_shared_done(&g_tf_lock);
	return v;
}
bool compose_gpu_tf_failed(void) { return g_tf.failed || g_tf.xf_multi; }

bool compose_gpu_tf_note_cpu(const Document *d, const GpuCpuJob *jobs, int njobs) {
	if (!g_tf.n && !g_tf.nhid) return false;
	if (g_tf.failed) return true;
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		if (!l->visible) continue;
		const GpuTfLayer *t = compose_gpu_tf_find(l->id);
		bool hid = !t && compose_gpu_tf_hidden(l->id);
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
