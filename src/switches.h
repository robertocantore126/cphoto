/* Runtime environment switches, read once at start into a plain bool struct (D2).
 * Call cphoto_switches_reload() after changing an environment variable at runtime. */
#ifndef PC_SWITCHES_H
#define PC_SWITCHES_H

#include <stdbool.h>

#define PC_SWITCH_LIST(X) \
	X(CPHOTO_CACHE_FIT, true) \
	X(CPHOTO_CPU_PYR, false) \
	X(CPHOTO_EAGER_PSD_OPEN, false) \
	X(CPHOTO_FIXED_GPU_BATCH, false) \
	X(CPHOTO_GPU_COMPOSE, false) \
	X(CPHOTO_GPU_DRAG, true) \
	X(CPHOTO_GPU_FILTERS, true) \
	X(CPHOTO_GPU_LAYER_MIPS, true) \
	X(CPHOTO_GPU_MIPS, true) \
	X(CPHOTO_GPU_NO_PARTIAL, false) \
	X(CPHOTO_GPU_NO_PREFIX_CACHE, false) \
	X(CPHOTO_GPU_RESIDENT, true) \
	X(CPHOTO_GRAPH, true) \
	X(CPHOTO_HIST_COST_GATE, true) \
	X(CPHOTO_KEEP_TF_CHAIN, false) \
	X(CPHOTO_KIDS_STRUCT_REV, false) \
	X(CPHOTO_LAZY_PCC, true) \
	X(CPHOTO_LIVE_MOVE, true) \
	X(CPHOTO_LIVE_XF, true) \
	X(CPHOTO_MOVE_BG_GROUP_FX, true) \
	X(CPHOTO_MOVE_SERIAL_COMMIT, false) \
	X(CPHOTO_NO_CELL_CULL, false) \
	X(CPHOTO_NO_CHUNKED_FILTER, false) \
	X(CPHOTO_NO_GPU_COLOR_BIF, false) \
	X(CPHOTO_NO_GPU_DISPLAY, false) \
	X(CPHOTO_NO_GPU_FROZEN_GROUP, false) \
	X(CPHOTO_NO_GPU_GROUP_FX, false) \
	X(CPHOTO_NO_GPU_KNOCKOUT, false) \
	X(CPHOTO_NO_GPU_LOOK, false) \
	X(CPHOTO_NO_GPU_MASK_CACHE, false) \
	X(CPHOTO_NO_GPU_PASS_BASE, false) \
	X(CPHOTO_NO_GPU_PLAN_CACHE, false) \
	X(CPHOTO_NO_GPU_PRESENT, false) \
	X(CPHOTO_NO_HOT_TABLE, false) \
	X(CPHOTO_NO_LARGE_PAGES, false) \
	X(CPHOTO_NO_LAZY_TILES, true) \
	X(CPHOTO_NO_SHUFFLE_SPILL, false) \
	X(CPHOTO_NO_SIMD, false) \
	X(CPHOTO_NO_TEXT_ELLIPSIS_CACHE, false) \
	X(CPHOTO_NO_WORKER_ARENA, false) \
	X(CPHOTO_OLD_PREVIEW_512, false) \
	X(CPHOTO_OLD_RUN_MIN, false) \
	X(CPHOTO_OLD_UPLOAD_RING, false) \
	X(CPHOTO_PSD_SAVE, true) \
	X(CPHOTO_RAM_TIER, true) \
	X(CPHOTO_RENDER_THREAD, true) \
	X(CPHOTO_SMART_TILES, true) \
	X(CPHOTO_SPILL_FULL_SWEEP, false) \
	X(CPHOTO_SPILL_IGNORE_GPU, false) \
	X(CPHOTO_SYNC_COMPOSE, false) \
	X(CPHOTO_TF_MAX64, false) \
	X(CPHOTO_TF_NO_FLAT_SET, false) \
	X(CPHOTO_TRACE_FINE_SUM, true) \
	X(CPHOTO_TRACE_KEEP_SLOW, true) \
	X(CPHOTO_TREE_FIT_BUDGET, true) \
	X(CPHOTO_TREE_NO_CHUNK_FLOOR, false) \
	X(CPHOTO_ZOOM_MAX_STEP8, false) \
	X(CPHOTO_ZOOM_PREFETCH, true) \
	X(CPHOTO_ZOOM_SYNC, false)

typedef struct {
#define PC_SW_FIELD(name, def) bool name;
	PC_SWITCH_LIST(PC_SW_FIELD)
#undef PC_SW_FIELD
} CphotoSwitches;

extern CphotoSwitches g_pc_sw;
extern volatile long g_pc_sw_loaded;
void cphoto_switches_reload(void);

static inline const CphotoSwitches *cphoto_switches(void) {
	if (!g_pc_sw_loaded) cphoto_switches_reload();
	return &g_pc_sw;
}

/* CPHOTO_SW(CPHOTO_GRAPH): the switch's value. A name missing from the list does not compile. */
#define CPHOTO_SW(name) (cphoto_switches()->name)

#endif
