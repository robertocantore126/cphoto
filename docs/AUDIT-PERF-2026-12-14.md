# cphoto — Deep Performance Audit (2026-12-14)

Scope: `cphoto` C17 Win32/D3D11 photo editor. This report lists what is **still** a bottleneck after
the programme recorded in `docs/handoff/REPORT-PERF-PROGRAMME.md` (P0/K/L/C/H/M/G/U items). It does
not repeat items that programme already fixed and verified: K1, K2, K5, K6, L1-L7, C0-C7 (the C4/C6
decisions included), H2-H6, M1-M3, G1-G4 decisions, U1. Where an item there measured something and
left the code in place (for example G1 not wired, G2/H6 not wired), that is not re-reported as a
bottleneck of the shipped path.

Method: every finding names the function and `file:line` read in the current tree, the mechanism,
the asymptotic or byte-traffic cost, and the lock or allocation hazard. Nothing here was
benchmarked in this session; the numbers are costs computed from the code. Each claim was checked
against the source on 2026-12-14; the cited line is the function or the exact statement.

**Measured 2026-12-14** on the 4K (4096x4096, 4,097 raster layers) and the 7,900-layer
(1500x3000) documents: the dominators are the GPU sync-view build (`gpu.sync` = 2165 ms of a
2213 ms first frame on 4K, 2898 ms of 2929 ms on 7900), grouped-layer compose (83.6 % of compose
kind time on 7900), spill stalls (12,215 evicts + 6,440 waits in the 4K first composite), open
(1.96-3.59 s) and transform commit (271 ms on 4K). Ranked items 1, 3, 4, 5, 7, 11 and 12 were
**not** dominant in these runs; item 2 runs on a document change, not every frame (route 1 call,
tree 5 calls in the 27-frame 4K replay). Full numbers,
commands and limits: `docs/MEASURE-PERF-2026-12-14.md`.

Legend: **S1** per-frame / per-gesture UI cost; **S2** per-edit cost; **S3** one-shot open/save/commit
cost; **S4** memory-footprint or scaling risk. Rules: R4.1 layers L0-L6, R4.2 800 lines/file and 120
lines/function, R4.3 allocation only through `pc_alloc`/`xmalloc` and never per item inside a
parallel loop, R5.x behaviour.

---

## 0. Ranked short list

1. **`tile_pin` takes an OS RW lock per tile read and writes two fields unlocked** (`spill.c:381`).
2. **GPU view allocates O(nlayers) arrays per frame and re-hashes every layer on a layer change**
   (`compose_async.c:473-474`; `compose_gpu.c:547`, `:740`; measured: route 2.4 ms in 1 call,
   tree 3.35 ms in 5 calls over 27 frames, not per frame).
3. **`evict_old_slots` zeroes and rehashes a 65,536-slot table per eviction** (`compose_gpu.c:114`).
4. **`surface_read_mask_region` and `read_step` are scalar** (`raster.c:342`, `:392`).
5. **`surface_content_bounds` scans every tile on first touch under a global lock**
   (`raster_pyr.c:655`, `:618`).
6. **`compose_raster_subrect` copies the sub-rect out and back through scratch** (`compose.c:434`).
7. **Canvas render heap-allocates its index tables every frame** (`app_canvas.c:516`, `:519`).
8. **Transform/resample/filter/EDT allocate per tile or band inside `par_for`**
   (`ops_transform.c:457,484`; `ops_resample.c:504,515`; `filters.c:213`; `ops_select.c:185,199`).
9. **`op_extract_mask_boundary` is serial over all tiles** (`ops_boundary.c:114`).
10. **PSD merged decode is single-threaded** (`psd_load.c:626-654`).
11. **`surface_prune` scans every tile per call** (`raster.c:648`).
12. **`Gfx.fb_set_clip` creates and destroys a GDI region per call** (`gfx.c:36-40`), and
    `fill_rect` is scalar (`gfx.c:62`).

---

## 1. GPU resident compositor, view, present

### 1.1 `evict_old_slots` rebuilds a 65,536-slot table per eviction — S1 (measured minor: `gpu.evict` 1.8 ms total on 4K, 2.6 ms on 7900, 2 calls each)
`compose_gpu.c:114 evict_old_slots`. `slot_cache_acquire` calls it when residency reaches 75 %
(`if (cg->slot_count * 4u >= cg->slot_cap * 3u)`, `:174`), and `alloc_pool_slot` calls it when the
pool is full (`:164`). It does `pc_calloc(cg->slot_cap, sizeof(TileSlotEntry))` at `:116`
(`slot_cap = CG_HASH_CAP = 65536`, `:16`) and rehashes every live entry; the second pass may allocate
a **third** table at `:141` and rehash again. `TileSlotEntry` is a `Tile*` + 5 words, i.e. ~40 bytes,
so each eviction zeroes ~2.6 MB and rehashes O(slots). During a drag on many tiles this repeats.
Fix: tombstone-based open addressing with an in-place sweep (no fresh table), or a pre-allocated
probe slab; never allocate a table inside the view sync.

### 1.2 Per-frame O(nlayers) work in the GPU view — S1 (measured: `gpu.route` 2.4 ms in 1 call and `gpu.tree` 3.35 ms in 5 calls over 27 frames; not per frame; the per-frame arrays are ~50 KB/frame)
- `compose_async.c:473-474 compose_view_gpu`: `PlatGpuViewLayer *vlayers = xcalloc(max_layers, ...)`
  and `alloc_slots = xcalloc(max_layers * 2, ...)` with `max_layers = d->nlayers + 1` (`:471`), plus
  `tile_buf` and `base_alpha` `xmalloc` at `:476-477`. This is every frame (a few tens of KB per
  frame at 4,000 layers, so not a measured frame cost; fix it for allocation hygiene and for
  10,000-layer docs).
- `:462-467` a full `for (i < d->nlayers)` scan to find `last_cpu` every frame.
- `compose_gpu.c:547 plan_checkpoints` recomputes `prefix_fp[i] = layer_state_fp(layer i)` for every
  layer whenever `same_frame` is false (`compose_gpu.c` around `:735`), and
  `compose_gpu_build_tree` at `:740` walks every layer again. Measurement shows route ran once and
  the tree built 5 times over 27 frames that included a move drag (2.4 ms + 3.35 ms in total), so it
  is not per frame. It repeats
  whenever `gpu_dirty_gen` changes (a layer edit/visibility/order change), which is still O(nlayers)
  per such edit on a 10,000-layer document.
- `compose_gpu.c:66 choose_route_cached` sums `pixels.count + mask.count` over all layers on a doc
  change; the ±256 early-out only skips the sum when the doc id, layer count and VRAM are unchanged.

Fix: cache the GPU-eligible tail index (it only changes when a layer's visibility/blend/kind/effect
changes); keep the per-frame arrays in `CompGpu`/`CompCache` scratch and reuse them (R4.3); make
`prefix_fp` incremental from `last_changed` upward instead of all `n` when only the top changes.

### 1.3 Per-tile uploads and readbacks — S1/S3 (measured dominant: `gpu.milestone` 659 ms on 4K, 2,112 ms on 7900 inside the sync-view)
- `plat_gpu_res_win32.c:552-561`: each tile upload is `Map`/`memcpy`/`Unmap` into `upload_buf` then
  `CopySubresourceRegion`, or a direct `UpdateSubresource` at `:561`. One Map/Unmap per 256² tile.
  Batching N tiles into one upload buffer per sync removes N-1 Map calls.
- `plat_gpu_res_win32.c:721-724`: `compose_gpu_read_rect` does `CopySubresourceRegion` →
  `Map(D3D11_MAP_READ)` at `:724` → `Unmap`, a CPU↔GPU stall per readback. Batch the whole rect.
- `plat_present_win32.c:110` and `:132`: the non-GPU present path `UpdateSubresource`s the screen
  texture from the DIB each frame. Only when the CPU fallback presents; still a full-frame upload.
- `compose_gpu.c:638 upload_cpu_results` `pc_alloc`s `ncpu × 256 KB` per sync (`:641`), and
  `:702` a `tids` array per milestone pass. Both should be persistent scratch (R4.3).

### 1.4 16-bit upload is scalar
`compose_gpu.c:217` `SAMPLE_U16` upload converts 16→8 bit with a per-byte scalar loop
(`(p[i]*255u + 32768u)/65535u`) over the whole tile. Vectorise it or upload 16-bit directly.

### 1.5 Tiles uploaded through the fallback path
`ensure_tile_resident` (`compose_gpu.c:227`) calls `upload_tile_fast` (`:213`), which for a U8
RGBA8 tile uploads the pinned bytes directly, but for any other format calls
`pack_surface_rect_fallback` (`:199`; also called directly at `:279`), which reads the rect into
float and converts back to u8 per pixel. Grayscale, 16-bit and non-alpha layers pay this conversion on every upload.

---

## 2. CPU compositor and caches

### 2.1 Sub-rect compose copies through scratch twice — S1/S2
`compose.c:434 compose_raster_subrect`. For a layer whose content bbox `sr` is smaller than the
tile it: copies `sr` rows of `out` into `sub_out` (`:443-444`), prepares `sub_base`/`sub_cov`,
composites into `sub_out`, `memset(base_alpha, 0, n)` over the **full tile** (`:461`), then copies
`sr` rows of `sub_out` back into `out` (`:458-459`) and `sub_base` into `base_alpha` (`:462-463`). For a 64×64
layer in a 256² tile that is roughly four passes over the sub-rect plus a 256 KB `memset`. The
out-and-back copy can be removed with a row-stride pointer so the blend writes directly into `out`
at `(oy,ox)`; keep the base-alpha clear only when it was loaded.

### 2.2 Masks are read with a scalar per-sample loop — S1/S2
`raster.c:342 surface_read_mask_region`: the inner loop is `*o++ = read_sample(t, fmt.sample, base)`
per pixel (`:353-357`). `raster.c:392 read_step` has the same scalar path for `chans == 1`. For the
dominant grayscale-u8 mask this is `u8 / 255`. It is used for every masked layer in compose
(`compose.c:76 read_mask`), for selection reads in paint (`paint.c:568`), and for filters/retouch.
Vectorise the gray8 (and u16) case as `surface_read_rgba_region` already does for RGBA8
(`raster.c:290` calls `raster_unpack_rgba8_avx2`).

### 2.3 Non-RGBA8 pixel reads are scalar — S2/S3
`raster.c:267-340 surface_read_rgba_region`: the AVX2 unpack at `:290` is gated on `is_rgba8`.
16-bit and grayscale documents fall to `read_sample`/`pf_to_rgba` per pixel. 16-bit editing pays a
scalar unpack on every composited tile.

### 2.4 Adjustment over the full tile — S1/S2
`compose.c:684-690` (inside `compose_range_impl`): a Normal adjustment applies
`adjust_apply(out, n, ...)` over all `n` pixels; a non-Normal one copies the tile to `adj` first
(`:688`). The only reduction is the masked-empty check earlier in the loop. `adjust.c` evaluates
`powf`/`expf` per pixel (`adjust.c:32,41,82-88,135-150,187-188,265-268`). A 1-D LUT per
(kind, params, quantum), applied with SIMD, removes the transcendentals; `adjust_lut.c` already
builds tables for several kinds (e.g. `adjust_lut.c:147`). Gate on the census before doing it (the
programme measured adjustments below 0.1 % of tile time on its docs).

### 2.5 Cache-controller scans all tiles up to three times per update — S1
`compose_cache.c cache_update`: `:706-707` scans for pending tiles, `:710` counts dirty tiles,
`:719` counts them again, and `:727-732` builds the list in up to two passes. Each is
`for (i < c->tw * c->th)`, so up to five full scans per update. Measured docs have only 72 and 256
tiles, so this is below the noise there; it matters when a document needs thousands of tiles (a
30K canvas is ~13.7k tiles). Keep a dirty count and a
dirty queue instead of rescanning. `compose_supersampled` (`compose.c:732`) composites at 2× per
axis (4× pixels) and averages; it is only for non-edit level>0 tiles but is 4× an area reduction.

### 2.6 `compose_first_layer_bits` scans pixels per candidate
`compose.c:223 compose_first_layer_bits` calls `surface_region_opaque` (`raster.c:609`), which
pins and scans candidate tiles until it finds opacity. The programme measured this at 0.039 % of
tile time on its docs, so it is not a current bottleneck; note that a stack of non-opaque top
layers walks down pinning each. Leave it unless a new census shows otherwise.

### 2.7 `compose_look.c` / `compose_fx.c` serial inner loops
`compose_look.c:49` and `:102` are serial per-pixel loops over the tile rect; they run inside the
per-tile compose, which is already parallel over tiles, so they do not need their own `par_for`.
`compose_fx.c:48` is a serial per-layer FX-map prep (`compose_fx_prepare`) and `:174` is the
parallel band worker. These are bounded by the FX-map rect, not the frame; no change proposed.

---

## 3. Transform, resample, geometry

### 3.1 Per-tile/band allocation inside `par_for` — S2/S3
`ops_transform.c:447 warp_tile_worker`, called from `par_for` at `:740`: every output tile does
`xmalloc_try(fw*fh*n*4)` for the footprint at `:457` and `xcalloc(tw*th*n)` for the output at
`:484`, then frees both. A 4K transform is 256 tiles × 2 allocations inside a parallel loop
(R4.3 forbids this). `ops_resample.c:489 compute_band`, called from `par_for` at `:570`: `xcalloc`
`res` at `:504` and `xrealloc` `rows`/`hrows` at `:515-516` per band. `filters.c:213 box_v_strip`
(§6.2) and `ops_select.c:185,199 edt_*_worker` (§7.4) have the same shape. Hoist per-worker
buffers (a `compose_scratch`-style pool) and reuse them across tiles/bands.

### 3.2 Double-precision per-pixel math — S2
`ops_transform.c` runs the inner pixel loop in `double`: `homography_apply`, `warp_sample_direct`
and `fast_floor_d`. The SSE2 fast path `warp_sample_rgba_fast_sse2` (`:380`) is gated on
`fast_rgba = dense && !use_crop_bi && n == 4 && a == 3 && interp != NEAREST` (`:492`), so grayscale
layers, masks and non-dense footprints stay scalar/double. Add a float path for the gray+alpha
case and for the sparse footprint (read the 2×2 neighbours as the dense path does).

### 3.3 Pre-reduce / intermediate surface churn — S2
`warp_prereduce` (`ops_transform.c:591`) resamples the whole source into a reduced surface;
`crop_surface_for_resize` (`:564`) does a full tile-by-tile read/write before that. A downscaled
large layer is touched read→resize→read→warp. Composing the pre-reduction into the warp footprint
read avoids the intermediate surface.

### 3.4 Resample dering uses double
`ops_resample.c:583 dering_pair` uses `double` for the per-sample edge test. The band loop is float
otherwise. Convert to float.

### 3.5 `ops_warp.c` per-pixel trig — S2
`ops_warp.c:23-26` calls `sinf` three times per source point inside the wave warp, and `:38-40`
calls `sqrtf`/`cosf`/`sinf` per point in the radial warp. These run per pixel for a warped text or
layer raster. Precompute the sine/sqrt on the separable axis or use a small LUT over the normalised
coordinate.

### 3.6 Transform preview allocates per tile inside `par_for` — S1
`app_tf_preview.c:226 par_for(n, build_tex_worker)`: each worker allocates `t->tex`
(`:52`), a row buffer (`:53`) and a mask row (`:54`) per texture, and `:138`/`:140` allocate the
atlas and `GpuTfLayer` array. This is the interactive 60 FPS preview path; the per-tile allocation
is exactly the R4.3 pattern. Reuse per-worker buffers across frames.

### 3.7 `engine_transform.c` per-run layer arrays
`engine_transform.c:213-216` allocates five arrays of `n` (the layer count) per transform chain, and
`:368`/`:392` allocate an `d->nlayers` index. A transform on a 10,000-layer doc allocates and
zeroes several 80 KB arrays per commit. Reuse a session scratch (the count is bounded by the
selection, not the whole doc).

---

## 4. Brush, eraser, retouch

### 4.1 Per-dab launch and coverage-tile growth — S1
`paint.c:357`: `par_for` runs only when `nb >= 4 && rect_w * rect_h >= 16384`; smaller dabs run
serially on the caller. `paint.c:70 paint_cov_tile` `xcalloc`s a 64² float tile on first touch and
never frees it until `stroke_end` (`paint.c` stroke teardown). A long stroke across an 8K layer keeps
every touched 64² tile (256 KB each) alive; the float coverage is the largest per-stroke allocation.
Consider u8/u16 coverage or a band-sparse structure. (The per-tile `xcalloc` itself is bounded and
acceptable.)

### 4.2 Generic apply path is scalar per channel — S1
`paint.c:478 apply_tile_rgba8`: SIMD exists only for `fast_norm` (`apply_row_norm_sse2`,
`paint.c:403`) and `fast_erase` (`apply_row_erase_classic`, `paint.c:451`), selected at `:491-492`.
Selections, other blend modes, lock-alpha, dissolve and non-classic erasers take the per-pixel
`composite()`/`paint_eraser_eval` loop after `:507`. A pre-multiplied SIMD path for the
selection-masked Normal case covers most painting with a selection active.

### 4.3 Whole-rect float buffers per apply — S1/S2
`paint.c:555 apply_mask` allocates `buf` (`:566`) and `sel` (`:567`) for the full rect on the
non-gray8 path; the RGBA apply (`:596`) allocates `buf` and `sel` again. `engine_retouch.c:133-135`
allocates `dst`/`src`/`sel` per stroke step, and `:170,194-195` more. Reuse per-worker scratch.

### 4.4 Retouch/heal per-dab cost
`engine_retouch.c` reads `c->work`/`c->pre` whole rects per dab (`:171,196,233,253,310,431,477`).
Clone/heal on a large brush reads and writes the whole dab rect in float each dab. This is the
remaining retouch hot spot after the coverage SIMD; band the read to the dab rect plus feather.

### 4.5 Inpaint uses document-sized `xcalloc`, not `xmalloc_try` — S4
`inpaint.c:147` (`nnf xcalloc`), `:211-212` (`outside xcalloc`, `stack xmalloc`);
`inpaint_level.c:13` (`(w+1)*(h+1)` prefix array), `:36`, `:52`, `:60`;
`inpaint_solver.c:33`. Their size is the selection box area, which on a gigapixel selection can be
a whole-document allocation through `xcalloc` (which aborts on failure). R4.3 requires
`xmalloc_try`/banding for a document-sized buffer. This is a commit-time (S3) path, not per-frame.

---

## 5. Raster, tiles, pyramids, bounds, spill

### 5.1 `tile_pin` per-tile RW lock and unlocked writes — S1/S2/S4
`spill.c:381 tile_pin`:
```
if (!t->referenced) t->referenced = 1;        // :383 unlocked write
uint32_t fg = (uint32_t)g_spill_frame;
if (t->frame_gen != fg) t->frame_gen = fg;    // :385 unlocked write
plat_rw_shared(&t->lock);                     // :386
uint8_t *d = t->data; if (d) return d;
```
The caller later calls `tile_unpin` → `plat_rw_shared_done`. Every tile read in compose, readback,
filters, paint and save pays two lock transitions per tile, and `referenced`/`frame_gen` are written
from many threads without atomics (a data race; benign in practice but UB). Fix: an atomic
`resident` flag checked before the lock (`if (atomic_load(&t->resident)) return t->data;`) and take
the RW lock only on the cold/mut path; make `frame_gen`/`referenced` atomic. Gate: `test_spill`,
`test_compose_diff`, `test_cache_fuzz`.

### 5.2 `tile_pin_mut` loads a spilled tile on the caller
`spill.c:404 tile_pin_mut`: when `!t->data` it calls `load(t)` (`:411`), which LZ4-decompresses and
CRC-checks on the calling thread. With a tight budget a paint/filter on a cold layer stalls a frame
on disk. Prefetch the gesture's bbox (known at `tool_down`) on a worker, and extend the frame-epoch
protection to the next frame's predicted bbox.

### 5.3 `surface_content_bounds` first-touch scan and global lock — S2 (measured: 2 pixel scans on 4K, 1,116 on 7900; not dominant next to a 2.9 s frame)
`raster_pyr.c:655 surface_content_bounds`: on a miss it scans every tile with `scan_tile_bounds`
(per-pixel `memcmp` for non-4-byte formats), stores under `g_bounds_lock` (`:618`, exclusive at
`:634`) in a direct-mapped 65,536-slot table (`:617`, `BOUNDS_SLOTS`) keyed by `s->ver & 0xFFFF`.
It scans the four extreme tiles first, then every tile again. Two surfaces with the same low bits
of `ver` can evict each other's entry. Keep the bbox on the `Surface` (or a per-surface slot) and
maintain it in the write paths (`tile_expand_nz`/`tile_expand_rect_nz` already partly do) so a read
never scans pixels.

### 5.4 `surface_prune` scans all tiles — S2
`raster.c:648 surface_prune`: every call walks `s->cap`, calling `tile_meta_get` (or `tile_pin` for
non-metadata formats) per tile and dropping uniform ones. Called after filters, transforms, crops
and clips. For a large surface this is O(tiles) metadata work per edit. Keep a "has any uniform
tile" flag so a clean surface is O(1), and use `TileMeta.nd_x0/nd_x1` to skip the pin on the
metadata formats.

### 5.5 Move/translate allocations — S2
`raster_pyr.c:538 surface_translated_par` allocates `set`/`used` (capacity ≥ `count*8`), `dtx`/`dty`
(`count*4` each) and `out` (`nt` pointers) per Move. Move is frequent; reuse a scratch or size the
hash by `count`. `shift_tile_worker` allocating new output tiles is required for non-uniform tiles.

### 5.6 Spill registry lock during sweep — S1/S4
`spill.c:505 sweep` takes `g_reg_lock` and scans in batches of 32, dropping the lock to call
`evict`. Under a tight budget the evictor runs often and `tile_pin` on a cold tile contends with
it. The report's L7 already made the evictor hold the current frame's tiles; a lock-free clock hand
would remove the remaining contention.

### 5.7 Tile interning is a linear `memcmp` scan — S2
`raster.c:574 surface_share_uniform_in` compares each uniform tile against every interner entry
(`in->n`) with `memcmp`. `INTERN_MAX` bounds it, but a surface with many distinct solid colours is
O(tiles × interner). Hash by pixel value.

### 5.8 Tree-cache put allocates per entry
`compose_tree.c:221` and `:377` `xcalloc` a `TreeTile` per put, and `:223`/`:379` `pc_alloc` its
pixels. This is a cache put, not a per-pixel loop; it is acceptable throughput-wise but a pool would
avoid the allocator on the hot checkpoint path (C1 already sizes and evicts; this is only the
allocation side).

---

## 6. Filters and adjustments

### 6.1 Separable blur is scalar; vertical pass strides — S2
`filters.c:100 pass_h_rows`: inner `for i in -r..r` does three mults/adds per tap with no SIMD.
`filters.c:152 pass_v_rows`: for each output row it walks `i in -r..r` over source rows
(`stride = w*4`), so each output pixel touches `2r+1` rows spread across the image. Transpose or
use a sliding-column strip and SIMD the horizontal pass. `filters.c:185 box_h_rows` uses `double`
running sums (`s0,s1,s2`); a scalar add/subtract loop does not need double.

### 6.2 Per-strip allocation in a parallel loop
`filters.c:213 box_v_strip`: `xmalloc((h+1)*3*float)` per 32-column strip, called from `par_for` in
`box_v` (`:237-239`). R4.3: allocate once per worker. Hoist into a per-worker buffer.

### 6.3 Gaussian CPU threshold
`filters.c:15 filter_gpu_try` routes to the GPU only when `1 Mpx ≤ npx ≤ 64 Mpx` and
`cpu_taps >= GPU_FILTER_MIN_TAPS` (`24`, `filters.h:169`). A 4K layer at radius 1.5-3 (taps < 24)
stays scalar; the programme recorded Gaussian r1.5 at ~127 ms CPU vs 125 ms. Add a 3-tap/binomial
fast path for small radii.

### 6.4 `filters_ex.c` / gallery inner loops
`filters_ex.c`, `filters_distort.c`, `filters_liquify.c` are row-parallel (H2) but per-pixel use
`powf`/`sqrtf`/`expf` and division. Where the census shows one hot, build scalar LUTs over the
parameter range.

### 6.5 Live slider recompute
`gui_dlg_filter.c:57-58` and `engine_filter.c:68-79`/`:136-147` allocate full `in`/`out`/`sel`
float buffers per preview frame and re-read the whole surface. During a slider drag the source is
re-read and re-unpacked every frame. Cache the pre-filter source across frames when only parameters
change; preview on the proxy for large layers (H6 is written but not wired).

### 6.6 Look/adjust spatial passes
`adjust_look_spatial.c:452` allocates `done` and a work buffer sized from `adj_look_work_floats(...)`
per call, then runs full-frame passes (`:171,247,293,343,404,419`) with per-pixel
`sqrtf`/`powf`/`expf` (`:188,210,215,235,278,290,297,346,354`). Spatial Photo Look is expensive by
design; it should run on the proxy for preview and skip uniform tiles.

### 6.7 `ops_tone.c` and `ops_color_grade.c` — whole-image buffers and serial loops
`ops_tone.c:59` `xmalloc((size_t)w*h*sizeof(float))` per call, serial row loops at `:64,76`, and
per-pixel `powf`/`logf`/`expf` (`:9,14,62,105,220,249,259,269-270,370`). `ops_color_grade.c:193`
and `:219` `xmalloc(n*4*sizeof(float))` per call and per-pixel sRGB `powf` (`:10-11`). These are
one-shot operations on a selection/layer, but on a large layer they allocate the whole rect and run
single-threaded. Band them with `par_for` and add the LUT path.

---

## 7. Selections, masks, vector, text

### 7.1 Boundary extraction is serial and iterates all tiles — S1
`ops_boundary.c:114 op_extract_mask_boundary`: the sparse case (`def_in == false`) loops
`for (i < mask->cap)` and calls `extract_one_tile`, which does five `surface_tile_get` and up to
five `tile_pin`/unpin per tile. For a large rectangular selection this is thousands of tiles
serially on the UI thread whenever the selection changes or the view is rebuilt. Parallelise per
tile into per-thread segment lists, then concatenate. Gate: `test_wand`, `test_invariants`.

### 7.2 Marching-ants rebuild allocates a viewport bitmap — S1
`app_canvas.c:331 rebuild_ants`: `xcalloc(((cw*ch)+7)/8)` at `:337` per rebuild, then per-ant writes
and `draw_ants` per pixel. At an 8K viewport that is a multi-MB `calloc` and an O(viewport) ant
list. Keep a persistent buffer keyed by viewport size, or draw from the boundary segments with a
DDA without materialising every edge pixel.

### 7.3 Magic Wand is single-threaded — S2
`ops_select.c:31 tiled_flood_fill`: the contiguous BFS (`op_magic_wand`, `:113`, calls it at
`:129`) runs serially over tiles; the non-contiguous branch (`if (o->contiguous)` at `:122`, else
scan) scans every tile serially. The non-contiguous scan is trivially parallel (`par_for` over
tiles); the contiguous frontier is harder and can stay serial.

### 7.4 `edt_2d` allocates per block inside `par_for` — S2
`ops_select.c:185 edt_cols_worker` and `:199 edt_rows_worker` `xmalloc` four arrays each per
64-column/row block, called from `par_for` at `:215-216`. R4.3 violation; hoist to per-worker
scratch.

### 7.5 Magnetic Lasso and Quick Select are serial
`ops_mag_lasso.c:39` `xmalloc(w*h*4)`, and `:126-129` `cost`/`dist`/`prev`/`heap` sized `n`
(whole image) per run; the Dijkstra loops at `:131-166` are serial. `ops_quick_select.c:160` builds
`stk_u`/`stk_p`/`stk_fwd`/`stk_rev` over the graph and runs a serial DP. Make the document-sized
buffers `xmalloc_try`, and run the cost-map build on `par_for`. Lower-frequency tools.

### 7.6 Vector raster and trace use whole-bbox buffers
`ops_vector.c:352` and `:406` `xcalloc(w*rh*4)` / `xmalloc(rw*rh*4)` per shape raster;
`ops_vector_trace.c:241` `xmalloc(rw*rh*sizeof(float))` and `:243` `xcalloc(gw*gh)`. These are
bounded by the path bbox, but for a path spanning a gigapixel canvas they are document-sized
`xcalloc`s. Use `xmalloc_try`/banding.

### 7.7 Text rasterization
`engine_vector.c:238 layer_text_rebuild` is the raster path; `plat_text_glyphs_win32.c:271 glyphs`
extracts outlines with `GetGlyphRunOutline`. There is no per-frame glyph cache in
`plat_text_glyphs_win32.c` (it is an outline extractor, not a frame renderer); repeated text
rasterization happens on every layer rebuild. Ensure a parameter change that does not change layout
does not call `layer_text_rebuild`; separate DirectWrite layout from the AA raster.

---

## 8. File I/O and PSD/native

### 8.1 PSD merged composite is single-threaded — S3
`psd_load.c:626 merged_row` reads `fread(row, w)` at `:627` when `comp == 0`, and decode of PackBits
runs per row on the caller; the zlib path at `:653-654` inflates the whole plane on one thread
(`psd_zlib_inflate`). A 30K RGB8 merged image is ~3.6 GB; open is dominated by this serial loop.
Decode in tile-aligned bands on `par_for` (PSD zlib frames are per-row, so each band can inflate
its own rows).

### 8.2 Native `.pcc` open still eager in parts — S3/S1
`io.c:534` reads **every layer** through `open_native_layer` in a loop on the calling thread. Tile
payloads are lazy (`io_tiles.c:14`, `:202`), but layer headers, adjust records, effects, text and
shape data are parsed serially. Then `io_preview.c:28 doc_rebuild_all_fx_par` rebuilds every FX
layer at the end of open (leaves in parallel, group FX serially through a temporary `TreeCache`).
Defer FX rebuild to first visibility (mark `fx_dirty`, build in the background), and skip-scan layer
records to record offsets, then parse in parallel.

### 8.3 Many tiny stdio calls
`io.c:42-43 wr/rd` are called per scalar field. The 4 MB `setvbuf` (`:320`, `:489`) makes them
buffered, but the call overhead per field remains on a 10,000-layer file. Batch a layer's header
into one `rd`.

### 8.4 PSD save copies channel temp files back
`psd_save.c:420` and `:490` pack channels in parallel into temp per-channel files; `:517-521`
`fflush`/`_fseeki64`/`fread` copies them back serially in 64 KB chunks. That is a second full pass
over all channel bytes. Since channel lengths are known after packing, write at the final offsets
instead of a temp file plus copy (keep the atomic save by writing the final file only after the
directory is complete, as the native writer already does).

---

## 9. UI chrome, layers panel, frame overhead

### 9.1 Per-frame heap allocations in the canvas render — S1
`app_canvas.c:516-519 app_render_canvas`: `ints = xmalloc(sizeof(int) * (w*4 + h*4))` and
`par = xmalloc(w + h)` **every frame** where `need_tables` is true (the damage rect is non-empty or
the view changed). At a 4K viewport that is ~96 KB allocated/freed per frame, plus `build_tables`.
`:494` keeps `a->cbuf` across frames; keep these tables the same way (grow on viewport resize
only). The `xfree(ints)`/`xfree(par)` at the end of the function are the matching frees.

### 9.2 `GdiFlush()` per draw — S1
`app_canvas.c:537` flushes before the DIB copy. `gfx_text.c:206,323,337`, `gui_dialog.c:52`,
`gui_panels_real.c:29`, `gui_dlg_color.c:87` also call it per draw. Each `GdiFlush` submits the GDI
batch. Submit once at present (`plat_present`) instead.

### 9.3 `fb_set_clip` creates/destroys a GDI region per call — S1 (measured: not above noise; canvas/panel frames are dominated by GPU sync, and the chrome peak is text raster)
`gfx.c:36-40 fb_set_clip`: `CreateRectRgn` → `SelectClipRgn` → `DeleteObject` on every call, and
`fb_set_clip` is called from ~25 sites (e.g. `app_canvas.c:729`, `app.c:241,:303`,
`gui_panel_layers.c:613`, `gui_panels_real.c:354,398,563,616`). At a few dozen calls per frame that is
a GDI object create/delete per clip. Track the current clip rect and skip the GDI calls when the
rect is unchanged, or use `IntersectClipRect`/`ExtSelectClipRgn` with a cached region.

### 9.4 `fill_rect` and `stroke_rrect` are scalar — S1 (measured: `gfx.fill_rrect` 11.3 ms/347 calls, `gfx.stroke_rrect` 5.2 ms/298 calls over 27 frames; `fill_rect` itself has no zone, so this is a lower bound)
`gfx.c:62 fill_rect`: the opaque case is a per-pixel 32-bit store loop, the translucent case is a
per-pixel read/modify/write loop with integer divides. It fills every layer row, panel background
and separator each frame. Use a 32-bit `memset`-style fill (`memset`/`__stosd`) for the opaque case
and SIMD for the blend; the panel area is millions of pixels per frame at 4K.

### 9.5 Navigator draws per pixel with `double` — S1
`gui_panels_real.c:19 nav_draw_thumb`: `:29` calls `GdiFlush`, then per pixel computes
`(int)(((double)(x - tr.x0) + 0.5) * sw / tw)` (`:31`, `:35`) and `nav_checker` per pixel (`:37`).
The divisions are constant per row/column and can be precomputed into a step, and the checker is a
simple XOR pattern. The panel is small but this is a fixed per-frame cost whenever the doc changes.

### 9.6 Layers panel iterates from the top of the stack every frame — S1
`gui_panel_layers.c:615 gui_panel_layers`: it starts at `k = 0` (topmost layer) with
`ry = list.y0 - a->layer_scroll` and walks until `ry > list.y1`, calling `layer_row_visible` for
each and `draw_layer_row` only when the row overlaps the viewport. With a large `layer_scroll`
(scrolled near the bottom of 10,000 layers) it iterates every visible row above the viewport before
drawing the first one: O(rows above viewport) per frame, up to O(nlayers). A prefix sum of row
heights (rebuilt in `vis_compute`, `:117`, which is already O(n) per edit) lets it start at the
first visible index. The U1 fix cached visibility and broke the draw loop early, but the start
index is still the top of the stack.

### 9.7 Idle and chrome
`app.c:246 app_frame` draws chrome only when `app_chrome_redraw_reason` (`:300`) returns non-NULL;
`app_tick` (`app.c:710`) is damage-driven. `gui_thumbs_frame` (`gui_thumbs.c:35`) only resets the
per-frame budget; thumbnails are built on demand and cached. The remaining idle-frame costs are the
`GdiFlush` calls and the allocations in 9.1.

---

## 10. Cross-cutting

- **`_Thread_local` compose scratch is never shrunk.** `compose.c:10` (`Scratch` with `buf[28]`,
  `cap[28]`) and `scratch_get` grow a slot to the largest request and keep it for the process life.
  A single 8K-tile request keeps that buffer. Trim on idle.
- **`.pcc` streaming writer.** `io_tiles.c` has the M3 streaming writer; confirm it is the default
  for all large layers, not gated by a size the stress documents exceed, or the save is serial on
  the UI thread.
- **`compose.c` is 792 lines** (`wc -l`), 8 under the 800 check limit. Any split must move whole
  functions to another file, never trim lines (R4.2).

---

## 11. Suggested order of work (per item, gate)

**Order by measurement (2026-12-14, `docs/MEASURE-PERF-2026-12-14.md`):**
(1) GPU sync-view internals (1.3: milestones and upload conversion, `gpu.sync` is 98 % of the
first canvas frame); (2) grouped/fill compose on many-layer documents (not in this list: 83.6 % of
compose kind time at 7,900 layers); (3) spill stalls (5.2: 12,215 evicts + 6,440 waits in the 4K
first composite, 4,192 waits in the 7900 zoom); (4) open/parse (8.2); (5) transform commit (3.1
and 3.3: 271 ms on 4K); (6) chrome text raster (9.x: 25 ms peak). Items 1, 3, 4, 5, 7, 11 and 12
below did not dominate in the measurement; keep them as scaling guards and do them after the six
above. The list below is the code-derived order and still carries the right gates.

1. `tile_pin` atomic hit path + atomic `frame_gen`/`referenced` (5.1). Gate: `test_spill`,
   `test_compose_diff`, `test_cache_fuzz`; tighten `tools/perf-counters-baseline.txt` visits.
2. `surface_read_mask_region` / `read_step` SIMD gray8-u16 (2.2). Gate: `test_kernels`,
   `test_compose_diff`.
3. GPU `evict_old_slots` in-place (1.1) and GPU-view persistent arrays / incremental prefix (1.2).
   Gate: `test_gpu_compose`, `test_work_budget` (no allocations per frame).
4. Canvas persistent tables + one `GdiFlush` + cached GDI clip (9.1, 9.2, 9.3). Gate: P0.5 replay
   idle ≤ 2 fps.
5. Per-worker scratch in transform/resample/filter/EDT/preview (3.1, 3.6, 6.2, 7.4). Gate:
   `test_transform_chain`, `test_invariants`, `test_ops`; allocation counters.
6. `compose_raster_subrect` direct write (2.1) + `surface_prune` flag/metadata skip (5.4). Gate:
   `test_compose_diff`, `test_cache_fuzz`.
7. `surface_content_bounds` per-surface / incremental (5.3). Gate: `test_transform_bg`, 4K
   first-sharp at or below the pre-programme number.
8. Parallel boundary extraction + persistent ants buffer (7.1, 7.2). Gate: `test_wand`, UI replay.
9. PSD merged parallel decode (8.1) and `.pcc` FX deferral (8.2). Gate: `test_psd`,
   `test_pcc_legacy`.
10. Layers-panel start index (9.6), `fill_rect` SIMD (9.4), Navigator precompute (9.5). Gate: P0.5
    replay of panel scroll on the 7,900-layer doc.

Every item must reuse a tracer zone/counter (RULES §2.4) and be validated with the differential
gates (`compose_ref_region`, serial-vs-parallel) and the shrink-only baselines
(`tools/check-baseline.txt`, `tools/perf-counters-baseline.txt`, `tools/bench-baseline.txt`).
