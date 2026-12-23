/* CPU compositor (port of photocraft-compose's reference path for pixel layers) and the
 * display cache: the composite kept as premultiplied RGBA8 per 256-tile, plus a mip pyramid
 * so a zoomed-out view samples a few pixels per screen pixel, not hundreds. */
#ifndef PC_COMPOSE_H
#define PC_COMPOSE_H

#include "doc.h"
#include "compose_tree.h"

/* Straight RGBA f32 of the visible layer stack over transparency, rect_w*rect_h*4 floats. */
void compose_region(const Document *d, Rect r, float *out);
void compose_region_shift(const Document *d, Rect r, int shift, float *out);
void compose_region_bits(const Document *d, Rect r, float *out, const uint64_t *bits, int words);
void compose_range_bits(const Document *d, int start_li, int end_li, Rect r, float *out, float *base_alpha, const uint64_t *bits, int words);
int compose_first_layer_bits(const Document *d, Rect r, const uint64_t *bits, int words);
/* D3D11 GPU compositor (E5): composites r on GPU if eligible, else falls back to CPU. */
bool compose_region_gpu(const Document *d, Rect r, float *out);
/* Zero-readback GPU view compositor (Step 4): uploads only dirty tiles and renders cr into g's view texture. */
struct PlatGpu;
bool compose_view_gpu(struct PlatGpu *g, const Document *d, Rect cr,
                      double pan_x, double pan_y, double zoom,
                      uint32_t bg_argb, int checker_sz);
/* A fill layer's straight RGBA over document rect dr, before its mask and blend. */
void compose_fill_layer(const Layer *l, const Document *d, Rect dr, float *src);
void compose_fill_layer_step(const Layer *l, const Document *d, int x0, int y0, int w, int h, int step, float *src);
/* A per-worker buffer of at least nfloats floats for compose_region's output, reused across calls:
 * valid until the same thread asks for it again. */
float *compose_scratch(size_t nfloats);
float *compose_scratch_slot(int slot, size_t nfloats);
void compose_group_tile_isolated(const Document *d, const Layer *g, Rect r, float *out);
void compose_blend_src_buf(float *out, const float *src, int w, int h, Rect r, BlendMode mode, float opacity);
bool compose_blend_subrect_inplace(BlendMode mode, float *out, int out_w, int ox, int oy, const float *src, int sw, int sh, float opacity);

/* P5.1: 16-bit premultiplied RGBA CPU compositing kernels (compose_u16.c). */
void compose_u16_pack_rgba8_premul(uint16_t *dst, const uint8_t *rgba8, size_t n);
void compose_u16_unpack_rgba8(uint8_t *dst_rgba8, const uint16_t *src, size_t n);
void compose_u16_over_premul(uint16_t *dst, const uint16_t *src, size_t n, uint16_t opacity);
bool compose_u16_blend(BlendMode m, uint16_t *dst, const uint16_t *src, size_t n, uint16_t opacity);
void compose_u16_over_f32_straight(float *out, const uint16_t *premul_u16, int tile_w, int x0, int y0, int w, int h);
void compose_read_fx_plane_buf(const FxPlane *p, Rect lr, int w, int h, float *dst);
bool compose_surface_touches_rect(const Surface *s, Rect r);
void compose_fx_planes_buf(const FxPlane *planes, int nplanes, Rect lr, Rect r, int w, int h,
	float layer_op, bool clipped, const float *base_alpha, bool mask_fx, const float *cov, float *src, float *out);
void compose_source_finish_buf(const Layer *l, int w, int h, Rect r, float *out, float *src,
	const float *knock_shallow, const float *knock_deep, bool masked, float *cov,
	bool clipped, float *base_alpha, bool *base_loaded, float opacity, const float *shape);
/* compose_fx.c: group FX bounds, isolated group composite via TreeCache, and group FX blending */
void compose_fx_set_tree(TreeCache *tc);
TreeCache *compose_fx_get_tree(void);
Rect compose_group_bounds(const Document *d, const Layer *g);
void compose_group_content(const Document *d, const Layer *g, Rect r, float *out, TreeCache *tree);
void compose_group_apply_fx(const Layer *l, Rect r, int w, int h, int shift, float *out, float *grp,
	const float *knock_shallow, const float *knock_deep, bool masked, float *cov,
	bool clipped, float *base_alpha, bool *base_loaded);
void compose_fx_iso_pass(const FxStack *st, Rect lr, int w, int h, Rect r, float *dst, float *pl, const float *shape, bool want_grp, bool grp_filter);
static inline bool compose_fx_blends_inside(const FxStack *st) {
	if (!st) return false;
	for (int k = 0; k < st->nover; k++)
		if (!st->over[k].shades_composite && st->over[k].blend != BLEND_NORMAL) return true;
	return false;
}
static inline bool compose_fx_use_isolated(const Layer *l) {
	if (!l || !l->fx_stack || l->fx_stack->nover == 0 || l->mask_hides_fx || l->knockout != 0) return false;
	if (l->blend_interior) return l->blend != BLEND_PASS_THROUGH && l->blend != BLEND_DISSOLVE;
	return (l->blend == BLEND_NORMAL || l->blend == BLEND_PASS_THROUGH) &&
		!(l->fill_opacity < 1.0f && compose_fx_blends_inside(l->fx_stack));
}
/* compose_look.c: a Photo Look layer with a spatial part. io: the backdrop over r, which it changes
 * by mix x cover. */
bool compose_look_is_spatial(const Layer *l);
bool compose_look_can_gpu_spatial(const Document *d, int li);
int compose_look_top_gpu_idx(const Document *d);
void compose_look_layer(const Document *d, uint64_t parent_id, int li, Rect r, float *io, float mix, const float *cover);
struct PlatGpuLook;
struct PlatGpuRes;
struct GpuLutSlot;
struct ViewTileStore;
bool compose_look_gpu_pass(struct PlatGpuLook **lk, struct PlatGpuRes *res, struct ViewTileStore *vt, struct GpuLutSlot *luts, uint64_t gen,
                           const Document *d, int look_li, const uint32_t *pre_tids, int npre,
                           uint8_t **pre_step, int *pre_nt, int *last_li, int tw, int th, int step, const uint8_t *dirty);
void compose_look_gpu_forget(uint8_t *pre_step, int pre_nt, const uint32_t *tids, int n);
/* The document area the composite of r over the layers below end_li reads, and the reverse: r plus
 * every tile whose composite reads something in r. Both return r when no look reads around itself. */
Rect compose_look_reach(const Document *d, int end_li, Rect r);
Rect compose_look_spread(const Document *d, Rect r);
/* A compose started in the middle of another on the same thread (compose.c): between begin and end it
 * has its own scratch and no tile caches, at the same pyramid level. Begin only with room. */
typedef struct { struct CompCache *c; int tx, ty, x0, y0; bool split, chunk, run, ro, fill; } ComposeNest;
int compose_shift(void);
bool compose_nest_room(void);
void compose_nest_begin(ComposeNest *s);
void compose_nest_end(const ComposeNest *s);
/* A composite of another document in the middle of anything: like a nest, at full size, and with none
 * of the state the running composite keeps for its own document. */
typedef struct { bool exact; TreeCache *fx_tree; DocKidTree kids; const Layer *look; float *look_px; Rect look_r; } ComposeSide;
typedef struct { ComposeNest nest; ComposeSide side; int shift; bool refine; Interrupt it; uint64_t kind_sub; } ComposeAlone;
void compose_alone_begin(ComposeAlone *s, bool exact);
void compose_alone_end(const ComposeAlone *s);
/* The tiles of idx whose pixels are computed, first; waits for the others at most wait_ms (compose_ready.c). */
int compose_ready_tiles(const Document *d, uint32_t *idx, int n, int tw, int step, double wait_ms);
/* The same for the graphics card, which reads whole tiles except where it can draw a layer before its pixels are there. */
int compose_ready_tiles_gpu(const Document *d, uint32_t *idx, int n, int tw, int step, double wait_ms);
bool compose_layer_approx_ok(const Layer *l, int step);
bool compose_layer_tile_waits(const Layer *l, int tx, int ty); /* pixels of canvas tile (tx, ty) are still to be computed, at a cost */
void compose_kids_swap(DocKidTree *k); /* the calling thread's child index <-> *k */
void compose_side_begin(ComposeSide *s, bool exact); /* what the other compose_*.c files keep per thread */
void compose_side_end(const ComposeSide *s);
void compose_children(const Document *d, uint64_t parent_id, int start_li, int end_li, Rect r, float *out, float *base_alpha);
void compose_kids_ensure(const Document *d);
bool compose_kids_get(const Document *d, uint64_t parent_id, const int **out_list, int *out_k0, int *out_k1);
bool compose_kids_ref(const Document *d, uint64_t parent_id, const DocKidTree **out_k, const int **out_list, int *out_k0, int *out_k1);
void compose_kids_unref(const DocKidTree *k);
bool compose_group_touches(const Document *d, int group_li, Rect r, int shift);
void compose_sample_xf_rgba(const Layer *l, Rect r, int shift, float *out);
bool compose_group_xf_cpu(const Document *d, const Layer *l, Rect r, float *out,
	const float *ks, const float *kd, bool masked, float *cov, bool clipped, float *base_alpha, bool *base_loaded);
void compose_make_doc_preview(const Document *d, int shift, int pw, int ph, uint8_t *out_rgba);
/* Skipping layers hidden under an opaque Normal layer at 100% (on by default). Off only for the
 * differential gate that compares both paths. */
void compose_set_cover_skip(bool on);
void compose_set_layer_subrect(bool on);
void compose_set_fast_normal(bool on);
void compose_set_layer_batch(bool on);
void compose_set_uniform_areas(bool on);
void compose_set_in_refine(bool on);
void compose_set_interrupt(Interrupt it);
bool compose_area_is_uniform(const Document *d, Rect r, int shift, const uint64_t *bits);
bool compose_try_uniform_fill(const Document *d, Rect r, int shift, const uint64_t *bits, int words, float *out);
void compose_blend_normal_sse(float *out, const float *src, int w, int h, float opacity);
void compose_set_simd_blend(bool on);
bool compose_simd_blend_enabled(void);
bool compose_blend_simd_supported(BlendMode m);
bool compose_blend_simd(BlendMode m, float *out, const float *src, int w, int h, float opacity);
void compose_blend_rgba8_over_f32(float *out, int out_stride, const uint8_t *src_rgba8, int src_stride,
	const uint8_t *mask_g8, int mask_stride, int w, int h, float opacity);
void compose_fast_normal_tiles(const Layer *l, Rect sr, Rect r, float *out, bool masked);

typedef struct {
	const uint8_t *px;
	int stride;
	int tile_x0, tile_y0;
	Rect sr;
	float op_inv255;
} BatchLayer;
void compose_blend_batch_rgba8_over_f32(float *out, int out_stride, Rect r, const BatchLayer *layers, int nlayers);
int compose_try_batch_run(const Document *d, uint64_t parent_id, int li, int end_li, Rect r, float *out, bool in_refine);
void compose_store_premul_rgba8(uint8_t *base, int stride, int ox, int oy, int w, int h, const float *buf);
void compose_mip_row_simd(uint8_t *o, const uint8_t *p0, const uint8_t *p1, int count);
bool compose_try_direct_rgba8_tile(const Document *d, Rect r, const uint64_t *bits, int words,
	uint8_t *dst_base, int dst_stride, int dst_ox, int dst_oy);
Tile *compose_find_direct_rgba8_tile(const Document *d, Rect r, const uint64_t *bits, int words);

#define MIP_MAX 16

typedef struct {
	int lo, hi;
	uint64_t node_id;
	bool cacheable;
} CompChunk;

typedef struct {
	int lo, hi;        /* C4: maximal root Normal run [lo, hi), hi - lo >= 8 */
	uint64_t node_id;
} CompRun;

typedef struct {
	uint64_t hist_id, doc_id, doc_fp;
	int w, h;
	uint8_t *lvl0;
	size_t bytes;
	bool valid;
} HistCacheSlot;

typedef struct {
	const void *ptr;
	uint64_t id, gen, px_ver, mask_ver, parent_id, meta_hash;
	int ox, oy;
} LayerIdent;

#define COMP_CHUNK_HIST 3
typedef struct {
	double rate_hist[COMP_CHUNK_HIST];
	int hist_i, hist_n;
	int cur_batch, min_batch, max_batch;
} CompChunkCtrl;

void chunk_ctrl_init(CompChunkCtrl *cc, int init_batch, int min_batch, int max_batch);
int chunk_ctrl_batch(const CompChunkCtrl *cc, double target_ms);
void chunk_ctrl_record(CompChunkCtrl *cc, int units, double elapsed_ms);

typedef struct CompCache {
	int w, h;          /* document size */
	int levels;
	uint8_t *lvl[MIP_MAX]; /* premultiplied RGBA8, row-major */
	int lw[MIP_MAX], lh[MIP_MAX];
	int tw, th;
	uint8_t *dirty;    /* per tile of level 0 */
	uint8_t *gpu_dirty;/* per tile: content changed since the resident GPU compositor last composed it.
	                    * Set wherever a content change sets dirty; only the GPU view clears it, so
	                    * the CPU's own dirty flags survive for cache_update's lazy callers. */
	uint64_t gpu_dirty_gen;
	uint8_t *band_done;/* L2: per-tile completed band count during band-granular slicing */
	uint16_t *cell_dirty; /* C7: 4x4 64px cell damage mask per level-0 tile */
	int *list;         /* cache_update's work list, one slot per tile */
	Rect mip_dirty;    /* level-0 region whose mips are stale */
	int generation;    /* bumps on every update that changed pixels */
	/* Cached layer tree + splitting points (Step 2, premultiplied u16 RGBA). */
	TreeCache tree;
	bool edit_active;
	uint64_t edit_group;
	uint64_t edit_id;
	int edit_lo, edit_hi;
	int edit_ab_from;
	/* Groups whose content the edit changes: those inside the edited layers' own range and those
	 * around them. Their composed tiles (TREE_TILE_FULL) are dropped when the edit starts and not
	 * kept while it lasts: one taken before or during the drag shows the group as it was. */
	int edit_raw_lo, edit_raw_hi;
	uint64_t edit_anc[64];
	int edit_nanc;
	/* C3: persistent split metadata so BELOW/ABOVE survive across drags on the same layer. */
	bool split_valid;
	uint64_t split_id, split_group;
	int split_lo, split_hi, split_ab_from;
	/* The pyramid level the canvas shows (the app sets it every frame). A drag composes at it,
	 * sampling each document pixel nearest, straight into lvl[edit_level]; those tiles are marked in
	 * lowres and composed again at full resolution when the drag ends. */
	int preview_level;
	int edit_level;
	uint8_t *lowres;
	/* D1: tiled display cache for giant documents (>512 MB mip pyramid). */
	int dense_from;    /* finest level kept densely in lvl[] (0 when doc fits) */
	Rect view_rect;    /* last visible doc rect (for progressive priority) */
	uint8_t *bg_dirty; /* per level-0 tile: 1 if dense_from needs background recompose */
	void *tile_cache;  /* CompTileCache* for LRU tiles at levels 0..dense_from-1 */
	/* progressive display: per tile, the level its pixels were composed at when coarser than 0
	 * (refined later by cache_refine_step); the canvas turns it on each frame */
	uint8_t *pending;
	bool progressive;
	float refine_ms;   /* measured wall time per refined tile */
	Rect refined;      /* recomposed outside cache_update; the next update reports it */
	Rect refine_area;  /* refined at level 0, its shown levels still the preview until all are done */
	int idx_nlayers, idx_tw, idx_th, idx_words;
	uint64_t *idx_tiles;
	bool idx_dirty;
	bool idx_edit_dirty;
	int idx_edit_lo, idx_edit_hi;
	float slice_ms;    /* if > 0, cache_update yields after this many ms and sets slice_pending */
	bool slice_pending;
	bool preview_seeded;
	/* Wall ms per tile of the last whole-stack update (not in an edit), at tile_ms_level: a drag's
	 * first frame composes everything under it, so this predicts it (cache_edit_level). */
	float tile_ms;
	int tile_ms_level;
	/* The edit that just ended was shown coarser than the canvas (coarse_kept_level): its tiles are
	 * left to the background refine; an invalidation, a new edit or a zoom ends it. */
	bool coarse_kept;
	int coarse_kept_level;
	CompChunk *chunks; /* implicit root-layer chunks (~512 coarse + 32 fine in active block) */
	int nchunks;
	int chunks_active_root;
	uint64_t chunks_fp;
	CompRun *runs;     /* C4: cached maximal root Normal runs (>= 8 layers) */
	int nruns;
	bool refine_cached; /* C5 decided per document in cache_refine_step (cache_checkpoints_fit) */
	uint64_t runs_fp;
	/* C0: input-identity snapshot validating TreeCache, chunks, splits and display tiles. */
	uint64_t id_doc_id, id_inval_calls, id_last_inval_calls;
	int id_w, id_h, id_mode, id_depth, id_nlayers, id_cap;
	LayerIdent *id_snap;
	/* H5: 2-slot history display cache swap ring */
	HistCacheSlot hist_snap[2];
	uint64_t hist_cur_id;
	int hist_next;
	void *async;       /* CompAsync*: off-UI-thread background refinement worker */
	CompChunkCtrl bg_chunk;    /* GIMP GimpChunkIterator-style adaptive bg tile batching */
} CompCache;

#define COMP_CACHE_MAX_BYTES (512ULL << 20)
#define COMP_DENSE_BUDGET    (384ULL << 20)
size_t cache_budget_bytes(void);
void cache_edit_mark_groups(CompCache *c, const Document *d, int raw_lo, int raw_hi); /* compose.h edit_anc */
bool compose_layer_flat_ok(const Document *d, const Layer *l, int depth);
int compose_flat_from_in(const Document *d, uint64_t gid, int li);
void cache_chunks_build(CompCache *c, const Document *d);
void cache_chunks_inval_layer(CompCache *c, const Document *d, const Layer *l, Rect r);
void cache_runs_build(CompCache *c, const Document *d);
/* True when per_tile cached tiles for every level-0 tile (and their mips) fit in three quarters of
 * what the tree cache may hold now. C2 fine checkpoints, C4 runs and C5's cached refine only pay
 * when what they keep stays cached; on a document whose tiles fill the budget they only evict each
 * other (CPHOTO_CACHE_FIT, on by default). */
bool cache_checkpoints_fit(const CompCache *c, int per_tile);
void cache_runs_inval_layer(CompCache *c, const Document *d, const Layer *l, Rect r);
const CompRun *cache_find_run(const CompCache *c, int li, int start_li, int end_li);
bool chunk_has_bits(const uint64_t *bits, int lo, int hi);
Rect cache_edit_area(const Document *d, int lo, int hi);
int cache_edit_level(const CompCache *c, Rect area); /* the level a drag over area starting now is previewed at */
bool cache_has_tile(const CompCache *c, int level, int tx, int ty);
void cache_px_copy(const CompCache *c, int level, int x, int y, uint8_t out[4]);
int cache_step_bg(CompCache *c, const Document *d, int max_tiles); /* tiles composed */
bool cache_bg_pending(const CompCache *c); /* refinement left: the app keeps its timer running */
bool cache_refine_pending(const CompCache *c);
bool cache_refine_step(CompCache *c, const Document *d, double budget_ms);
void cache_refine_all(CompCache *c, const Document *d);
void cache_ensure_index(CompCache *c, const Document *d);
bool cache_idx_try_struct(CompCache *c, const Document *d);
void cache_validate_identity(CompCache *c, const Document *d);
/* H5: keeps the level-0 display of d as history state hist_id, only when d is that state (same
 * fingerprint as state); called by history restore, never per frame */
void cache_hist_save(CompCache *c, const Document *d, uint64_t hist_id, const Document *state);
/* H5 per edit: lvl[0] still shows a finished picture (nothing dirty or pending), checked before a
 * restore marks tiles dirty */
bool cache_hist_clean(const CompCache *c);
/* H5 per edit: whether keeping the state just left is cheaper than recomposing it on the way back:
 * the tiles now dirty times the measured cost of a tile against two copies of lvl[0] */
bool cache_hist_worth(const CompCache *c, bool swapped);
void cache_hist_set_cost_gate(int mode); /* test hook: -1 env (CPHOTO_HIST_COST_GATE), 0 off (always keep), 1 on */
bool cache_hist_has(const CompCache *c, const Document *d, uint64_t hist_id); /* a kept picture matches d */
bool cache_hist_try_swap(CompCache *c, const Document *d, uint64_t hist_id);
void cache_hist_free(CompCache *c);
void cache_refresh_mips(CompCache *c, int from_level, Rect r);
void cache_split_inval_layer(CompCache *c, const Document *d, const Layer *l, Rect r);
void cache_set_skip_manual_inval(bool on);
bool cache_skip_manual_inval(void);
void cache_async_kick(CompCache *c, const Document *d);
void cache_async_wait(CompCache *c);
void cache_async_stop(CompCache *c);
bool cache_async_poll(CompCache *c);
bool cache_async_busy(const CompCache *c);
bool cache_async_cancelled(const CompCache *c);
Rect cache_async_take_refined(CompCache *c);
void comp_tile_cache_free(CompCache *c);
void comp_tile_cache_inval(CompCache *c, Rect r);
void comp_tile_cache_inval_all(CompCache *c);
uint8_t *comp_tile_cache_put_pin(CompCache *c, int level, int tx, int ty, int *slot_out);
void comp_tile_cache_unpin(CompCache *c, int slot);
void cache_compose_level_tile(CompCache *c, const Document *d, int tx, int ty, int L, uint8_t *dst, int dst_stride);
void cache_compose_level_band(CompCache *c, const Document *d, int tx, int ty, int L, int band_y0, int band_h);
void compose_set_band_ctx(CompCache *c, int tx, int ty, int shift, int band_y0, bool band_ro);
void compose_set_subrect_ctx(CompCache *c, int tx, int ty, int shift, int x0, int y0, bool ro);
void cache_mark_cell_dirty(CompCache *c, Rect r);
bool cache_compose_tile_cells(CompCache *c, const Document *d, int tx, int ty, uint16_t mask);
void compose_set_tile_bands(bool on);
bool compose_tile_bands_enabled(void);
int cache_slice_bands_run(CompCache *c, const Document *d, const int *list, int count, uint64_t t0, uint64_t budget);
int cache_prefetch_pan_ring(CompCache *c, int max_n);

const uint64_t *cache_tile_bits(const CompCache *c, const Document *d, int tx, int ty, int L, uint64_t *tmp, int tmp_words);
void cache_refresh_mips(CompCache *c, int L, Rect changed);

void cache_init(CompCache *c, int w, int h);

/* A3: Resident-tile GPU compositor (compose_gpu.c). */
typedef enum {
	GPU_ROUTE_CPU = 0,
	GPU_ROUTE_PARTIAL = 1, /* the lower layers of a tile come from the CPU: what does not fit on the card */
	GPU_ROUTE_FULL = 2
} GpuRoute;

typedef struct CompGpu CompGpu;
struct PlatGpuRes;
#define CG_LUT_SLOTS 1024u /* = RES_MAX_LUTS: 707+ adjustment layers */
typedef struct GpuLutSlot { uint64_t hash, sync_gen; Adjust adj; uint32_t lut_idx; bool is_3d, used; } GpuLutSlot;
enum { BELOW_CUTS = 8 };
/* Layers lo to hi - 1, and how they use what is below them (compose_below.c). few: not worth a picture. */
typedef enum { BELOW_ALONE, BELOW_MIX, BELOW_READS } BelowUse;
typedef struct { int lo, hi; uint64_t id, fp, all_fp; BelowUse use; bool few; } BelowPart;
typedef struct { int tx, ty, start_li, end_li, step; uint32_t tile_idx; bool is_full; int npart; BelowPart part[BELOW_CUTS + 1]; } GpuCpuJob;
typedef struct { uint64_t id, key, mask_fp, mask_val; int ox, oy; int16_t x0, y0, x1, y1; } GpuLayerBox;
typedef struct GpuTreeState {
	uint8_t *need_base;
	int *kid_start, *kid_list, tree_cap;
	int *cpu_layers, ncpu_layers, cpu_layers_cap;
	int *adj_layers, nadj_layers, adj_layers_cap;
	uint64_t *layer_mask, tree_fp, dirty_fp; int layer_mask_cap;
	uint64_t tree_doc_id, tree_struct_rev, tree_topo_rev, tree_parent_rev;
	int tree_nlayers; uint8_t tree_sw_bits;
	uint64_t *lfp, *lfp_key; int lfp_cap;
	int16_t *tile_bit; int tile_bit_cap;
	GpuLayerBox *lbox; int lbox_cap;
} GpuTreeState;

void compose_gpu_tree_free(GpuTreeState *ts);
void compose_gpu_build_tree(GpuTreeState *ts, const Document *d);
void compose_gpu_build_masks(GpuTreeState *ts, const Document *d, const uint32_t *dirty_tiles, int ndirty, int tw, int th, int min_root);
void compose_gpu_prebake_luts(struct PlatGpuRes *res, GpuLutSlot *luts, uint64_t gen,
                              const Document *d, const GpuTreeState *ts);
uint32_t compose_gpu_ensure_lut(struct PlatGpuRes *res, GpuLutSlot *luts, uint64_t gen,
                                const Layer *l, bool *out_3d, bool *out_miss);

/* P2.1: Per-tile GPU entry plan cache (compose_gpu_tf.c). */
typedef struct GpuPlanCache GpuPlanCache;
typedef struct GpuMipCache GpuMipCache;
GpuMipCache *gpu_mip_cache_create(void);
uint64_t gpu_mip_epoch(const GpuMipCache *mc);
void gpu_mip_cache_clear(GpuMipCache *mc, PlatGpuRes *res);
void gpu_mip_cache_destroy(GpuMipCache *mc, PlatGpuRes *res);
bool gpu_mip_ensure(GpuMipCache *mc, PlatGpuRes *res, uint64_t cur_gen,
                    const Surface *s, int tx, int ty, int step, GpuResEntry *out_e);
void gpu_mip_prepare(GpuMipCache *mc, PlatGpuRes *res, uint32_t pool_id, uint64_t cur_gen,
                     const Document *d, const uint64_t *layer_mask, const uint32_t *dirty_tiles, int ndirty, int tw, int th, int step, int from);
/* The same for the fill layers with a gradient or a pattern, at any step. */
void gpu_mip_fills(GpuMipCache *mc, PlatGpuRes *res, uint64_t gen, const Document *d, const uint64_t *layer_mask,
                   const uint32_t *dirty, int ndirty, int tw, int step, int from);
bool gpu_mip_fill_entry(GpuMipCache *mc, PlatGpuRes *res, uint64_t gen, const Document *d, const Layer *l, int tx, int ty, int step, GpuResEntry *out);
GpuRoute compose_gpu_choose_route_step(const Document *d, uint64_t vram_bytes, int step, int *out_prefix_end);
/* Z3.1: defer GPU view sync while a zoom gesture is active (< 120 ms between events) */
void compose_gpu_note_zoom(void);
bool compose_gpu_zoom_defer(int cur_step, int shown_step);
void compose_gpu_sort_center_out(uint32_t *tiles, int n, int tw, int cx, int cy);
int compose_gpu_adaptive_batch(uint64_t doc_id, int step, uint64_t rem_ticks, int max_limit);
void compose_gpu_note_batch_time(uint64_t doc_id, int step, int ntiles, uint64_t dt_ticks);
/* Z4: Idle-frame prefetch of next finer zoom level (respects spill_room budget) */
bool compose_gpu_prefetch_next_zoom(CompGpu *cg, CompCache *c, const Document *d, struct ViewTileStore *vt,
                                    int tw, int vtx0, int vty0, int vtx1, int vty1, int cur_step, uint64_t t0, uint64_t freq);
/* S1: Retained GPU render graph (CPHOTO_GRAPH) */
typedef struct GpuGraph GpuGraph;
GpuGraph *gpu_graph_create(void);
uint64_t gpu_graph_epoch(const GpuGraph *gg);
void gpu_graph_clear(GpuGraph *gg, PlatGpuRes *res);
uint32_t gpu_graph_evict(GpuGraph *gg, PlatGpuRes *res, uint32_t target, uint64_t cur_gen);
void gpu_graph_destroy(GpuGraph *gg, PlatGpuRes *res);
void gpu_graph_sync(GpuGraph *gg, const Document *d, const GpuTreeState *ts, bool same_frame);
bool gpu_graph_lookup(GpuGraph *gg, int li, int tx, int ty, int step, uint64_t cur_gen,
                      uint32_t *out_buf, uint32_t *out_slot, int *out_skip_k);
void gpu_graph_populate(GpuGraph *gg, PlatGpuRes *res, const Document *d, const GpuTreeState *ts, uint64_t cur_gen);
bool gpu_graph_seed_tile(GpuGraph *gg, int tx, int ty, int step, uint64_t cur_gen,
                         int *io_best_li, uint32_t *out_buf, uint32_t *out_slot, bool *out_has_seed);
bool compose_graph_cpu_group_get(const Document *d, const Layer *g, int tx, int ty, int shift, int w, int h, float *out_rgba, uint64_t *out_fp);
void compose_graph_cpu_group_put(const Document *d, const Layer *g, int tx, int ty, int shift, int w, int h, uint64_t fp, const float *rgba);
/* S3: Asynchronous render thread for CPU prefix & CPU tile jobs (CPHOTO_RENDER_THREAD) */
void render_thread_drop(void);
bool render_thread_pending(void);
void render_thread_requeue_ready(CompCache *c, const Document *d);
void render_thread_upload_ready(CompGpu *cg, const Document *d, const uint32_t *tiles, int ntiles, int from, int step, uint64_t part_fp);
/* Reorders jobs: [0, return) are the render thread's; a prefix job with no CG_CP_PART slot to land in
 * is left after them for the caller to compose synchronously. */
int render_thread_submit_missing(CompGpu *cg, const Document *d, GpuCpuJob *jobs, int njobs,
                                 int from, int step, uint64_t part_fp);
bool compose_gpu_upload_render_tile(CompGpu *cg, const GpuCpuJob *job, int step, uint64_t part_fp, const uint8_t *rgba);
bool render_thread_submit_prefetch(const Document *d, const uint32_t *tiles, int ntiles, int step, int tw);
struct ViewTileStore;
void render_thread_upload_prefetch(CompGpu *cg, const Document *d, struct ViewTileStore *vt, int tw);
bool render_thread_wait_deadline(double timeout_ms);
GpuPlanCache *gpu_plan_cache_create(void);
void gpu_plan_cache_destroy(GpuPlanCache *pc);
void gpu_plan_cache_clear(GpuPlanCache *pc);
bool gpu_plan_cache_get(const GpuPlanCache *pc, uint32_t tidx, uint64_t key, const GpuResEntry **out, int *out_n);
void gpu_plan_cache_put(GpuPlanCache *pc, uint32_t tidx, uint64_t key, const GpuResEntry *entries, int n);
/* P4.1/P4.3: Frozen-group TreeCache tile -> RGBA8 for GPU planner. */
bool gpu_frozen_group_unpack(TreeCache *tc, uint64_t group_id, int tx, int ty, uint64_t *out_stamp, uint8_t *out_rgba8);
void compose_gpu_run_cpu_jobs(CompCache *c, const Document *d, const GpuCpuJob *jobs, int njobs, uint8_t *out_rgba);
void compose_gpu_run_cpu_jobs_bg(const Document *d, const GpuCpuJob *jobs, int njobs, uint8_t *out_rgba); /* render thread */

size_t compose_gpu_census(const Document *d, int *out_unique_tiles);
GpuRoute compose_gpu_choose_route(const Document *d, uint64_t vram_bytes, int *out_prefix_end);
CompGpu *compose_gpu_create(PlatGpu *g);
void compose_gpu_destroy(CompGpu *cg);
void compose_gpu_reset_doc(CompGpu *cg);
void compose_gpu_warm_below(CompGpu *cg, const Document *d, const uint32_t *tiles, int nt, int tw, int step);
void compose_gpu_warm(CompGpu *cg, const Document *d, int li, const uint32_t *tiles, int nt, int step);
void compose_gpu_note_todo(CompGpu *cg, int ntiles); /* how many tiles the coming syncs are going to draw */
GpuRoute compose_gpu_route(const CompGpu *cg);
void compose_gpu_set_vram_for_test(CompGpu *cg, uint64_t bytes);
bool compose_gpu_sync(CompGpu *cg, const Document *d, const uint32_t *dirty_tiles, int ndirty);
bool compose_gpu_sync_view(CompGpu *cg, CompCache *c, const Document *d, const uint32_t *dirty_tiles, int ndirty, int step);
bool compose_gpu_read_rect(CompGpu *cg, const Document *d, Rect r, uint8_t *out_rgba8, int out_stride_px);
bool compose_gpu_present(CompGpu *cg, PlatGpu *g, const PlatGpuViewParams *vp);
bool compose_gpu_view_frame(PlatGpu *g, CompCache *c, const Document *d, const PlatGpuViewParams *vp);
bool compose_gpu_view_pending(const CompCache *c);
bool compose_gpu_view_active(void);
/* The last GPU view frame left on-screen tiles unfinished (its time budget ran out). */
bool compose_gpu_view_behind(void);
/* How long the last complete picture took from the edit, or the one under way has taken so far. */
double compose_gpu_view_took_ms(void);
/* For the next frame only: what it may spend on tiles; 0: none, it shows the last picture again. */
void compose_gpu_view_budget(double ms);
/* For the next frame only: while tiles are missing, leave the picture on screen as it is. */
void compose_gpu_view_whole(void);
typedef struct { uint64_t id; uint32_t off; int tw, th; Rect src, dst_bb; } GpuTfLayer;
typedef struct GpuTfSnap GpuTfSnap;
/* compose_gpu_tf.c: the open Free Transform sampled by the shader */
bool compose_gpu_tf_begin(CompGpu *cg, const GpuTfLayer *layers, int n, const uint32_t *atlas, size_t n_uints);
void compose_gpu_tf_set_hidden(const uint64_t *ids, int n);
bool compose_gpu_tf_hidden(uint64_t layer_id);
bool compose_gpu_tf_is_hidden(uint64_t layer_id); /* any thread */
void compose_gpu_xf_sync(CompGpu *cg, const Document *d);
void compose_gpu_tf_update(const float inv_m[9], float front, const Rect *dst_bbs, int n);
void compose_gpu_tf_end(void);
const GpuTfLayer *compose_gpu_tf_find(uint64_t layer_id);
uint64_t compose_gpu_tf_ver(void);
uint64_t compose_gpu_tf_hid_ver(void);
uint64_t compose_gpu_tf_layer_ver(uint64_t layer_id, uint64_t otherwise); /* any thread */
bool compose_gpu_tf_active(void);
void compose_gpu_tf_forget(const CompGpu *cg);
bool compose_gpu_tf_note_cpu(const Document *d, const GpuCpuJob *jobs, int njobs);
bool compose_gpu_tf_failed(void); /* a tile composed on the CPU would have shown a layer untransformed */
GpuTfSnap *compose_gpu_tf_snap_hold(void);
void compose_gpu_tf_snap_release(GpuTfSnap *snap);
void compose_gpu_tf_snap_bind(const GpuTfSnap *snap);
bool compose_gpu_tf_snap_bound(void);
void compose_gpu_tf_snap_apply(const GpuTfSnap *snap, PlatGpuRes *res);
void compose_gpu_tf_apply_current(PlatGpuRes *res); /* UI thread, nothing composing */
CompGpu *compose_gpu_view_cg(void);
int compose_gpu_view_shown_step(void); /* one pixel of the card's canvas is step x step of the document; 1 when it is not in use */
struct ViewTileStore *compose_gpu_view_tiles(CompGpu *cg);
enum { CG_FLAG_MASK = 1u, CG_FLAG_CLIP = 2u, CG_FLAG_PASS = 4u, CG_FLAG_SOLID = 8u, CG_FLAG_PLANE = 16u, CG_FLAG_MASK_G8 = 32u, CG_FLAG_SRC_G8 = 64u, CG_FLAG_SHIFTED = 128u, CG_FLAG_BLEND_IF = 256u, CG_FLAG_WARP = 512u, CG_FLAG_KO_SHALLOW = 1024u, CG_FLAG_KO_DEEP = 2048u, CG_FLAG_MIP = 4096u }; /* GpuResEntry.flags, as the shader reads them */
void compose_gpu_set_frame(CompGpu *cg, uint64_t key); /* for syncs without a CompCache: the document stays the same until another key */
struct GpuRecipeCache *compose_gpu_recipe_cache(CompGpu *cg);
GpuLutSlot *compose_gpu_luts(CompGpu *cg, uint64_t *out_gen);
void compose_set_mip_gpu(PlatGpu *g);
void compose_gpu_view_drop(void); /* before the PlatGpu it was made with is destroyed */
PlatGpuRes *compose_gpu_res(const CompGpu *cg);
static inline int compose_gpu_view_step(double inv_zoom) {
	if (!CPHOTO_SW(CPHOTO_ZOOM_MAX_STEP8)) {
		if (inv_zoom >= 48.0) return 64;
		if (inv_zoom >= 24.0) return 32;
		if (inv_zoom >= 12.0) return 16;
	}
	return inv_zoom >= 6.0 ? 8 : inv_zoom >= 3.0 ? 4 : inv_zoom >= 1.5 ? 2 : 1;
}
void cache_free(CompCache *c);
void cache_invalidate(CompCache *c, Rect r);
void cache_invalidate_layer(CompCache *c, const Document *d, const Layer *l, Rect r);
void cache_invalidate_all(CompCache *c);
/* Recompose the dirty tiles (in parallel) and refresh their mips. Returns the document rect that
 * changed (empty if nothing did). */
Rect cache_update(CompCache *c, const Document *d);
Rect cache_update_tiled(CompCache *c, const Document *d, int L); /* compose_tiled.c */
bool cache_keep_ready(CompCache *c, const Document *d, int *list, int *count, int *in_view, int L);
void cache_seed_preview(CompCache *c, const Document *d);
/* While only layer li changes (a Move drag), compose each tile from li up over a kept composite of
 * the layers below it. Off when li is in a group, clipped, or 0. End it before anything else edits
 * the document; cache_free ends it too. */
void cache_backdrop_begin(CompCache *c, const Document *d, int li);
void cache_backdrop_end(CompCache *c);
/* The same when the layers at indices lo..hi may change: a group with its contents, several
 * selected layers, a layer inside a group. */
void cache_backdrop_begin_range(CompCache *c, const Document *d, int lo, int hi);
/* Counts the tiles of doc rect r that are clean (hit) or still dirty (miss), before an update. */
void cache_count_visible(const CompCache *c, Rect r);

#endif
