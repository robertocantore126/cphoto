/* The built-in tracer (docs/RULES.md 2): zones, counters and gauges, aggregated per frame for the
 * HUD and recorded as Chrome Trace Event JSON for ui.perfetto.dev.
 *
 * Always compiled; trace_set_enabled turns it on. Off, a zone costs one load of a flag.
 * Zones are per call site: a static ZoneSite holds the name and the per-frame totals, so the hot
 * path never builds strings or allocates. Nested zones in one scope need distinct ids:
 *
 *   PC_ZONE_BEGIN("compose.update", CAT_CPU);
 *   PC_ZONE_BEGIN_ID(mip, "compose.mip", CAT_CPU);
 *   ...
 *   PC_ZONE_END_ID(mip);
 *   PC_ZONE_END();
 *
 * A zone opened right after a case label needs braces (C17 does not allow a declaration there). */
#ifndef PC_TRACE_H
#define PC_TRACE_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <wchar.h>
#include "alloc.h"
#include "log.h"

typedef enum { CAT_CPU, CAT_GPU, CAT_IO, CAT_UI, CAT_WORKER, CAT_COUNT } TraceCat;

typedef struct ZoneSite {
	const char *name;
	int cat;
	volatile long registered;
	struct ZoneSite *next;
	volatile int64_t frame_ticks, frame_count; /* accumulating in the current frame */
	int64_t last_ticks, last_count;            /* the previous frame */
	int64_t max_ticks;                         /* longest single run since the last frame */
	int64_t last_max_ticks;
	int64_t peak_ticks;                        /* all-time longest single run */
	int64_t total_ticks;                       /* cumulative ticks across all frames */
	double avg_ms;                             /* moving average of last_ticks, in ms */
	int64_t total_count;
	bool fine; /* gfx.*: thousands per frame; summed per frame in the capture, not one event each */
} ZoneSite;

extern volatile long g_trace_on;

uint64_t trace_zone_begin(ZoneSite *site);
void trace_zone_end(ZoneSite *site, uint64_t t0);

#define PC_ZONE_BEGIN_ID(id, name_, cat_) \
	static ZoneSite id##_site = { name_, cat_ }; \
	uint64_t id##_t0 = trace_zone_begin(&id##_site)
#define PC_ZONE_END_ID(id) trace_zone_end(&id##_site, id##_t0)
#define PC_ZONE_BEGIN(name_, cat_) PC_ZONE_BEGIN_ID(pcz_, name_, cat_)
#define PC_ZONE_END() PC_ZONE_END_ID(pcz_)

/* Context for a zone (tool, layer, level...), shown as its "detail" in the trace. Meant for rare
 * zones (a click, a history step): it formats a string. Call it between BEGIN and END. */
void trace_zone_note(const ZoneSite *site, uint64_t t0, const char *fmt, ...);
#define PC_ZONE_NOTE_ID(id, ...) do { if (id##_t0) trace_zone_note(&id##_site, id##_t0, __VA_ARGS__); } while (0)
#define PC_ZONE_NOTE(...) PC_ZONE_NOTE_ID(pcz_, __VA_ARGS__)

/* Thread-local caller attribution for shared ops (T6). */
typedef struct { const char *caller; int64_t id; } TraceCaller;
TraceCaller trace_caller_push(const char *caller, int64_t id);
void trace_caller_pop(TraceCaller prev);
TraceCaller trace_caller_get(void);

/* Slow zones on the UI thread (TRACE_SLOW_MS or longer) are kept with all their children in a
 * separate buffer the per-thread rings never overwrite, so a hitch a minute ago is still in the
 * next trace. */
#define TRACE_SLOW_MS 33

typedef enum {
	C_FRAMES,
	C_INPUT_EVENTS,
	C_COMMANDS,
	C_HISTORY_PUSH,
	C_TILES_COMPOSED,
	C_LAYERS_COVERED,   /* layer x tile pairs skipped: an opaque Normal layer above hides them */
	C_PIXELS_COMPOSED,
	C_MIP_TILES,
	C_TILE_CREATED,
	C_TILE_COW_COPY,
	C_TILE_FREED,
	C_SPILL_EVICT,      /* tiles moved to the scratch file */
	C_SPILL_RELOAD,     /* tiles read back from it */
	C_SPILL_WAIT,       /* pins that found their tile on disk and waited for the read */
	C_COMP_CACHE_HIT,   /* visible composite tiles that were clean */
	C_COMP_CACHE_MISS,  /* visible composite tiles that had to be recomposed */
	C_ADJUST_PIXELS,    /* pixels an adjustment layer evaluated */
	C_ADJ_LUT_HIT,      /* adjustment curves whose table was still the one for these params */
	C_ADJ_LUT_MISS,     /* adjustment tables rebuilt (once per worker and parameter set) */
	C_MASKED_PIXELS,    /* pixels read through a layer mask while composing */
	C_ICON_HIT,
	C_ICON_MISS,
	C_ICON_EVICT,       /* the icon cache never evicts; kept so a future limit shows up */
	C_DABS,
	C_STROKE_PIXELS,
	C_CANVAS_PIXELS,
	C_THUMB_PIXELS,
	C_THUMB_HIT,       /* layer panel previews (gui_thumbs.c) */
	C_THUMB_MISS,
	C_THUMB_EVICT,
	C_TEXT_HIT,
	C_TEXT_MISS,
	C_TEXT_EVICT,
	C_TEXT_FALLBACK,   /* too wide for its rect: drawn by GDI with an ellipsis */
	C_CANVAS_FULL,     /* canvas frames redrawn whole (view changed) */
	C_CANVAS_PARTIAL,  /* canvas frames that redrew only what the composite changed */
	C_CANVAS_MISMATCH, /* --verify-canvas: pixels where a partial redraw differs from a full one */
	C_ALLOCS,
	C_FREES,
	C_ALLOC_BYTES,
	C_LAYER_TILE_VISITS,
	C_PIXELS_BLENDED,
	C_CHUNK_HIT,
	C_CHUNK_MISS,
	C_CHUNK_PUT,
	C_TREE_EVICT_FULL,
	C_TREE_EVICT_BELOW,
	C_TREE_EVICT_ABOVE,
	C_TREE_EVICT_CHUNK,
	C_REFINE_TILES,
	C_REFINE_LAYERS,
	C_KIND_RASTER_TICKS,
	C_KIND_FILL_TICKS,
	C_KIND_TEXT_TICKS,
	C_KIND_SHAPE_TICKS,
	C_KIND_SMART_TICKS,
	C_KIND_ADJ_TICKS,
	C_KIND_GROUP_TICKS,
	C_KIND_FX_TICKS,
	C_UNIFORM_TILES,
	C_IO_DECODE_BATCHES,
	C_GALLERY_THUMB_HIT,
	C_GALLERY_THUMB_MISS,
	C_GALLERY_THUMB_EVICT,
	C_GROUP_PIC_HIT,       /* the kept picture of a group in one tile (compose_graph_cpu_group_get) */
	C_GROUP_PIC_MISS,
	C_BOUNDS_SCAN, /* surface_content_bounds that read the pixels (not its kept answer) */
	C_SUBRECT_COPY_BYTES, /* P0.3: bytes copied in compose_raster_subrect */
	C_PRUNE_SCANNED,      /* P0.3: tiles scanned in surface_prune */
	C_INTERN_MEMCMP,      /* P0.3: memcmp probes in TileInterner */
	C_PIN_MUT_LOADS,      /* P0.3: tile_pin_mut spill/pack loads on caller */
	C_GPU_FB_KO,          /* P3.3: GPU fallback layers by reason */
	C_GPU_FB_BIF,
	C_GPU_FB_BI,
	C_GPU_FB_ADJ,
	C_GPU_FB_GFX,
	C_GPU_FB_GPT,
	C_HIST_EXPIRED,       /* history snapshots evicted by memory budget */
	C_SMART_STAGE_HIT,    /* results kept between the filters of a Smart Object */
	C_SMART_STAGE_MISS,
	C_SMART_STAGE_EVICT,
	C_GPU_TILE_CPU,        /* P3: whole tiles sent to the CPU because a CPU-only layer touches them */
	C_GPU_TILE_PREFIX,     /* GPU partial route: tiles whose bottom stack is composed on the CPU */
	C_GPU_TILE_LATE,       /* GPU planner miss: whole tile composed on the CPU after the passes */
	C_SCRATCH_ALLOCS,      /* pooled per-worker scratch/arena blocks (kept out of the bench alloc ratchet) */
	C_SCRATCH_ALLOC_BYTES,
	C_TILE_DEFERRED,       /* tiles made without pixels (TileRecipe) */
	C_TILE_RECIPE_RUN,     /* deferred tiles computed */
	C_TILE_RECIPE_DROP,    /* computed tiles dropped under memory pressure, to compute again */
	C_VPOOL_HIT,           /* GPU view tile pool hit */
	C_VPOOL_MISS,          /* GPU view tile pool miss */
	C_VPOOL_EVICT,         /* GPU view tile pool LRU eviction */
	C_CP_HIT,              /* GPU layer checkpoint cache hit */
	C_CP_MISS,             /* GPU layer checkpoint cache miss */
	C_CP_EVICT,            /* GPU layer checkpoint cache eviction */
	C_RECIPE_HIT,          /* GPU recipe view-tile cache hit */
	C_RECIPE_MISS,         /* GPU recipe view-tile cache miss */
	C_RECIPE_EVICT,        /* GPU recipe view-tile cache eviction */
	C_COUNT
} CounterId;

typedef enum {
	G_INPUT_LATENCY_MS, /* last input event to the frame that showed it */
	G_FRAME_MS,
	G_TREE_CACHE_BYTES,
	G_HISTORY_BYTES,
	G_GPU_UPLOAD_MS,
	G_GPU_COMPOSE_MS,
	G_GPU_PRESENT_MS,
	G_GPU_VRAM_USED_MB,
	G_GPU_VRAM_BUDGET_MB,
	G_GPU_LAYER_MB,
	G_GPU_VIEW_MB,
	G_GPU_UPLOAD_MB,
	G_COUNT
} GaugeId;

void trace_count(CounterId c, int64_t n);
#define PC_COUNT(c, n) do { if (g_trace_on) trace_count((c), (n)); } while (0)
void trace_gauge(GaugeId g, double v);

void trace_init(void);
void trace_set_enabled(bool on);
bool trace_enabled(void);
void trace_thread_name(const char *name);
/* End of a UI frame: moves the frame totals to "last", updates averages, samples memory. */
void trace_frame_end(void);

/* Readers for the HUD. */
ZoneSite *trace_sites(void);
int64_t trace_counter_last(CounterId c);
int64_t trace_counter_total(CounterId c);
const char *trace_counter_name(CounterId c);
double trace_gauge_last(GaugeId g);
double trace_ticks_ms(int64_t ticks);
double trace_zone_cost_ns(void);  /* measured cost of one begin/end pair while enabled */

/* Capture / export to a Chrome Trace Event JSON file (ui.perfetto.dev + summary). */
void trace_mark(const char *name, TraceCat cat, const char *detail);
void trace_capture_start(void);
bool trace_capture_active(void);
bool trace_capture_stop(const wchar_t *path, char *summary, size_t cap);
bool trace_export_json(const wchar_t *path, char *summary, size_t cap);
#endif
