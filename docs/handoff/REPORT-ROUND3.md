# Round 3 Lane D Report (`feat/round3`)

Implemented Lane D (D1–D5) on branch `feat/round3` (branched from `feat/fe-round2`, with pre-existing review fixes committed as `09221e3`). Each optimization is guarded by its `CPHOTO_*` kill switch (enabled by default; set `=0` to disable and fall back to the previous path).

> **Note:** Per Round 3 instructions, no test gates or benchmarks were run. Only `cmd /c "build.bat"` (which runs `tools\check.exe` and compiles `cphoto.exe`) was executed after each commit.

## Summary of Changes

### D1 — Tiled LRU Display Cache & Progressive Update (`CPHOTO_TILED_DISPLAY`, commit `6580ac6`)
- **What changed:**
  - Capped dense `CompCache` mip allocations (`COMP_DENSE_BUDGET` = 384 MB) in `cache_init` so levels `0 .. dense_from - 1` stay `NULL` on giant documents while coarser mips (`dense_from .. levels - 1`) remain dense.
  - Added a 512-tile (`128 MB`) LRU tile cache (`CompTileCache`) in [src/compose_cache.c](file:///c:/Users/39389/Documents/XuanZhi9/cphoto/src/compose_cache.c) for levels `0 .. dense_from - 1` (`COMP_CACHE_MAX_BYTES` = 512 MB total).
  - Updated `cache_update` in [src/compose.c](file:///c:/Users/39389/Documents/XuanZhi9/cphoto/src/compose.c) to compose only the visible viewport tiles (`c->view_rect`) at `disp_L` when zoomed into tiled levels, and added `cache_step_bg` (called from `app_tick` in [src/app.c](file:///c:/Users/39389/Documents/XuanZhi9/cphoto/src/app.c)) to refine `c->dense_from` in the background (visible tiles first).
  - Subtracted `cache_budget_bytes()` from the default scratch-disk tile budget in `start_scratch` ([src/main.c](file:///c:/Users/39389/Documents/XuanZhi9/cphoto/src/main.c)) when `--tile-budget-mb` is not explicitly specified.
  - Updated canvas and panel readers to use `cache_px` or `c->dense_from`.
- **Files:** `build.bat`, `src/compose.h`, `src/compose.c`, `src/compose_cache.c`, `src/app_canvas.c`, `src/app.c`, `src/main.c`, `src/app_props_curves.c`, `src/gui_panels_real.c`, `src/engine_ai_select.c`.
- **Caveats / Left out:** `CompTileCache` uses a single fixed 512-entry pool per `CompCache`; if `app_render_canvas` is zoomed in on a giant document with `dense_from > 0`, off-screen tiles are only populated in `c->lvl[dense_from]` as `app_tick` advances `cache_step_bg`.

### D2 — Parallel `map_pixels` per Tile (`CPHOTO_PAR_FILL`, commit `ebb5796`)
- **What changed:**
  - Replaced per-pixel `PixelFn` callback with per-row `RowFn(ctx, x0, y, n, px, cov)` in [src/ops.c](file:///c:/Users/39389/Documents/XuanZhi9/cphoto/src/ops.c).
  - Parallelized `map_pixels` per band-tile via `par_for` + `map_tile_worker`.
  - Updated `fill_row`, `clear_row`, and `grad_row` (linear stepping along rows), and passed `g.atop = layer_alpha_locked(l)` into `GradCtx` to avoid full-document buffer allocations.
- **Files:** `src/ops.c`.

### D3 — Refcounted CoW Surface Tile Tables (`CPHOTO_HIST_SHARE`, commit `2a91e43`)
- **What changed:**
  - Added `volatile long *slot_refs` to `Surface` in [src/raster.h](file:///c:/Users/39389/Documents/XuanZhi9/cphoto/src/raster.h) and CoW sharing/detach (`surface_detach`, `surface_drop_slots`) in [src/raster.c](file:///c:/Users/39389/Documents/XuanZhi9/cphoto/src/raster.c) so `surface_clone` and `surface_free` are O(1) for unchanged surfaces across history snapshots.
  - Added O(1) pointer fast paths in `surface_tile_shared` ([src/raster.c](file:///c:/Users/39389/Documents/XuanZhi9/cphoto/src/raster.c)) and `mark_diff` ([src/engine_inval.c](file:///c:/Users/39389/Documents/XuanZhi9/cphoto/src/engine_inval.c)).
- **Files:** `src/raster.h`, `src/raster.c`, `src/engine_inval.c`.
- **Caveats / Left out:** `Layer` structs themselves are still stored by value in `Document.layers[]` and `Fx`/`FxStack` are still cloned per layer in `layer_clone` (though `FxStack` surfaces now share `slot_refs` in O(1)).

### D4 — Parallel PackBits PSD Save (`CPHOTO_PAR_PSD_SAVE`, commit `bff7e34`)
- **What changed:**
  - Parallelized PackBits row compression across height bands using `par_for` in `write_channel` (`PackChanCtx` / `pack_chan_worker`) and `write_merged` (`PackMergedCtx` / `pack_merged_worker`) in [src/psd_save.c](file:///c:/Users/39389/Documents/XuanZhi9/cphoto/src/psd_save.c).
- **Files:** `src/psd_save.c`.

### D5 — Per-Layer Pyramid & Non-Blocking Backdrop End (`CPHOTO_LAYER_PYRAMID`, commit `39f57be`)
- **What changed:**
  - Added refcounted `SurfacePyr` (`1/4` and `1/16` RGBA8 sparse `Surface` levels) in [src/raster_pyr.c](file:///c:/Users/39389/Documents/XuanZhi9/cphoto/src/raster_pyr.c), hooked into `Surface` lifecycle and `surface_read_rgba_step` ([src/raster.c](file:///c:/Users/39389/Documents/XuanZhi9/cphoto/src/raster.c)).
  - Built pyramids for moving layers in `backdrop_start` ([src/compose.c](file:///c:/Users/39389/Documents/XuanZhi9/cphoto/src/compose.c)) and for active layers >= 4096 px in `app_tick` ([src/app.c](file:///c:/Users/39389/Documents/XuanZhi9/cphoto/src/app.c)).
  - Updated `cache_backdrop_end` in [src/compose.c](file:///c:/Users/39389/Documents/XuanZhi9/cphoto/src/compose.c) to defer off-screen lowres/ab_slab tile recomposition to `c->bg_dirty` instead of blocking release.
- **Files:** `build.bat`, `tools/check.c`, `src/raster.h`, `src/raster.c`, `src/raster_pyr.c`, `src/compose.c`, `src/app.c`.
