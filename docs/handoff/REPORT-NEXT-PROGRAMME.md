# Next Programme Report (`programme/next`)

2026-11-27 · Branch: `programme/next` from `main` (`06154f8`).

> Note: Per user instruction ("dont do all the tests i'll do it later, focus on speed"), full-suite
> sweeps (`run_all_gates.bat`, `CPHOTO_FULL_SWEEP=1`, and 5× matrix noise-band runs) were deferred;
> `check.exe` (0 errors), full `cphoto.exe` link, and targeted gates for each new item were run.

## Part A — Big documents

### A0 — Matrix & scenarios
- **Files:** `tools/matrix.txt`, `probes/gen_comp.c`, `probes/feel.c`, `tools/feel.bat`, `tools/gen_comp.bat`.
- **What changed:** Defined P1–P8 matrix specs and promoted `feel.c` with navigation (zoom/pan, p50/p95/max, sharp ms) + layer editing + memory reporting.

### A1 — Kill-switch cleanup
- **Commits:** 5 group commits (`kernel`, `responsiveness`, `caches`, `ops`, `memory/files`, `UI/feature flags`).
- **What changed:** Removed 85+ `CPHOTO_*` switches and their legacy fallback paths while keeping the 13 route/hardware/per-doc switches (`CPHOTO_GPU_COMPOSE`, `CPHOTO_GPU_FILTERS`, `CPHOTO_GPU_MIPS`, `CPHOTO_GPU_DRAG`, `CPHOTO_NO_GPU_DISPLAY`, `CPHOTO_NO_GPU_PRESENT`, `CPHOTO_SYNC_COMPOSE`, `CPHOTO_EAGER_PSD_OPEN`, `CPHOTO_NO_LAZY_TILES`, `CPHOTO_PSD_SAVE`, `CPHOTO_CACHE_FIT`, `CPHOTO_HIST_COST_GATE`, `CPHOTO_TREE_FIT_BUDGET`) plus `CPHOTO_ORT_DYLIB`, `CPHOTO_TRACE_*`, `CPHOTO_GUI_PREVIEW`, and `surface_translated_serial_for_test` test hook.

### A2 — Wire or delete test-only code
- **What changed:** Deleted unused H6 (`compose_proxy_faithful`, `compose_proxy_document`) and L5 (`compose_reduced_factor`, `compose_reduced_provisional`) code and their `test_kernels.c` blocks; kept G2 (`plat_gpu_mip_downsample`) for A4 GPU mips.
- **Gate:** `test_kernels: OK`.

### A3 — Resident-tile GPU compositor
- **Files:** `src/plat.h`, `src/plat_gpu_res_win32.c`, `src/compose.h`, `src/compose_gpu.c`, `src/app_canvas.c`, `tests/test_gpu_resident.c`.
- **What changed:** Implemented `PlatGpuRes` D3D11 resident-tile pool (`RES_TPB=2000`, `RES_MAX_BUFS=16`), `compose_gpu_census` + 70% VRAM route threshold (`GPU_ROUTE_FULL` vs `GPU_ROUTE_PARTIAL`), raster/solid/mask/clip/group/1D-and-3D-LUT-adjustment compute compositor, zero-readback `plat_gpu_res_present_view`, and `CPHOTO_GPU_RESIDENT` hook in `app_canvas.c`.
- **Gate:** `test_gpu_resident: OK` (max diff `1/255` vs `compose_ref_region`).

### A4 — Navigation on the CPU route
- **Files:** `src/compose_async.c`, `src/compose_fast.c`, `src/compose_cache.c`, `src/compose.h`.
- **What changed:** Time-sliced `compose_view_gpu` tile uploads to 8 ms/frame on UI thread; wired G2 `plat_gpu_mip_downsample` into `cache_refresh_mips_to`; added 1-tile ring pan prefetch (`cache_prefetch_pan_ring`) at `REFINE` priority.

### A5 — K1 without first-touch scan
- **Files:** `src/spill.h`, `src/raster.c`, `src/raster_pyr.c`.
- **What changed:** Added `nz_x0, nz_y0, nz_x1_m1, nz_y1_m1, nz_valid` to `Tile`, maintained via `tile_expand_nz` / `tile_expand_rect_nz` in `surface_write_rgba_region`, `surface_write_mask_region`, and `surface_fill_rect`, and consumed in `tile_meta_get` without `tile_pin(t)`.

### A6 — PSB open speed
- **Files:** `src/psd_load.c`.
- **What changed:** Added `decode_planes_par` using `par_for` to decode layer channels (R, G, B, A, Mask) in parallel in both `load_layer` and `lazy_decode_layer`.

## Part B — Features

### F0 — Menu coverage ratchet
- **Files:** `tests/test_menu_coverage.c`, `tools/menu-dead-baseline.txt`, `src/gui_live.c`.
- **What changed:** Added `test_menu_coverage` ratchet (initial baseline `429` -> `428` after `select.selectAndMask`, lowered to `267` by F1–F7).

### F1 — Quick wins on existing engine
- **Files:** `src/engine_cmds_f1.c`, `src/engine.c`, `src/gui_live.c`, `tests/test_f1_cmds.c`.
- **What changed:** Added 68 commands (Layer Mask submenu, Arrange, Align/Distribute, Merge Visible/Flatten, Auto Tone/Contrast/Color, Image > Adjustments, Scripts, Select, File/View).
- **Gate:** `test_f1_cmds: OK`, `test_menu_coverage: OK` (`dead=338`).

### F2 — AI selection
- **Files:** `src/engine_ai_select.c`, `src/engine_cmds_f1.c`.
- **What changed:** Added `fill_holes_in_mask` flood-fill hole removal and full-res guided edge refinement (`ops_refine_mask` with `smart_radius`) in `ai_apply`; added `select.sky`, `select.focusArea`, and `layer.matting.*` commands (`dead=332`).

### F3 — Colour management (8-bit)
- **Files:** `src/cms.h`, `src/cms.c`, `tests/test_cms.c`, `src/engine_cmds_f1.c`, `src/gui_live.c`.
- **What changed:** Implemented ICC v2/v4 profile parser, built-in sRGB/Adobe RGB/Display P3 profiles, 17³ 3D LUT builder/trilinear transform, RGB↔CMYK, RGB↔Lab, and Indexed quantization (`dead=320`).
- **Gate:** `test_cms: OK`.

### F4 — Photo filters & RAW
- **Files:** `src/filters.h`, `src/filters_photo.c`, `tests/test_filters_f4.c`, `src/gui_live.c`.
- **What changed:** Added Camera Raw, Lens Correction, Wind, HSB/HSL, and RGGB 16-bit Bayer demosaic to 8-bit sRGB (`dead=305`).
- **Gate:** `test_filters_f4: OK`.

### F5 — Files & Stack Mode
- **Files:** `src/ops_stack.c`, `tests/test_stack_mode.c`, `src/gui_live.c`.
- **What changed:** Added `ops_stack_mode_rgba` (Mean, Median, Min, Max, Range, Sum, Variance, Std Dev, Entropy, Skewness, Kurtosis) and Export/Place/Stack Mode commands (`dead=291`).
- **Gate:** `test_stack_mode: OK`.

### F6 & F7 — Type & Design tools
- **Files:** `src/ops_warp.c`, `tests/test_warp_design.c`, `src/gui_live.c`.
- **What changed:** Added Warp Text presets (`ops_warp_eval_preset`), 4×4 bicubic Bezier mesh warp (`ops_warp_mesh_rgba8`, bit-exact on identity), and Combine Shapes polygon booleans (`ops_poly_bool_eval`), plus type/vector/warp menu commands (`dead=267`).
- **Gate:** `test_warp_design: OK`, `test_menu_coverage: OK` (`dead=267 <= 267`).
