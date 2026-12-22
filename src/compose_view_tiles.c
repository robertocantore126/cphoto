/* Single door in front of the GPU canvas tile storage (Plan 2.2, Step 3). */
#define PC_MEM_TAG MEM_CACHE
#include "compose_view_tiles.h"
#include "trace/trace.h"
#include <string.h>

struct ViewTileStore {
	uint64_t doc_id;
	int doc_w, doc_h;
	int tw, th, nt;
	uint8_t *ever_step;
};

ViewTileStore *view_tiles_create(void) {
	return (ViewTileStore *)pc_calloc(1, sizeof(ViewTileStore), MEM_CACHE);
}

void view_tiles_destroy(ViewTileStore *vt) {
	if (!vt) return;
	pc_free(vt->ever_step);
	pc_free(vt);
}

bool view_tiles_ensure_doc(ViewTileStore *vt, uint64_t doc_id, int doc_w, int doc_h) {
	if (!vt || doc_w <= 0 || doc_h <= 0) return false;
	int tw = (doc_w + TILE_SIZE - 1) / TILE_SIZE;
	int th = (doc_h + TILE_SIZE - 1) / TILE_SIZE;
	int nt = tw * th;
	if (vt->doc_id == doc_id && vt->doc_w == doc_w && vt->doc_h == doc_h && vt->nt == nt && vt->ever_step)
		return false;
	pc_free(vt->ever_step);
	vt->ever_step = nt > 0 ? (uint8_t *)pc_calloc((size_t)nt, 1, MEM_CACHE) : NULL;
	vt->doc_id = doc_id;
	vt->doc_w = doc_w;
	vt->doc_h = doc_h;
	vt->tw = tw;
	vt->th = th;
	vt->nt = nt;
	return true;
}

void view_tiles_reset(ViewTileStore *vt) {
	if (!vt) return;
	if (vt->ever_step && vt->nt > 0) memset(vt->ever_step, 0, (size_t)vt->nt);
	vt->doc_id = 0;
}

uint32_t view_tiles_slot_doc(const ViewTileStore *vt, uint32_t doc_tidx) {
	if (!vt || vt->nt <= 0) return doc_tidx;
	return (int)doc_tidx < vt->nt ? doc_tidx : VIEW_TILE_NONE;
}

uint8_t view_tiles_get_step(const ViewTileStore *vt, uint32_t doc_tidx) {
	if (!vt || !vt->ever_step || (int)doc_tidx >= vt->nt) return 0;
	return vt->ever_step[doc_tidx];
}

void view_tiles_set_step(ViewTileStore *vt, uint32_t doc_tidx, uint8_t step_flag) {
	if (!vt || !vt->ever_step || (int)doc_tidx >= vt->nt) return;
	vt->ever_step[doc_tidx] = step_flag;
}

uint8_t *view_tiles_ever_step_raw(ViewTileStore *vt) {
	return vt ? vt->ever_step : NULL;
}

int view_tiles_doc_nt(const ViewTileStore *vt) {
	return vt ? vt->nt : 0;
}
