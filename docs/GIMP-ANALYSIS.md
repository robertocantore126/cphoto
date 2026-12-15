# GIMP 3.3.1 review - what to port into cphoto

Date: 2026-12-15.
GIMP tree: `C:\Users\39389\Documents\XuanZhi9\gimp`, GIMP 3.3.1, upstream commit `192c9cf`.
cphoto tree: this repository, `8d5df9e` plus the current working changes.

**License boundary.** GIMP is GPL-3.0-or-later. cphoto is MIT/Apache-2.0. Do not copy GIMP
code into cphoto. Use GIMP as a design reference: read the algorithm, then write our own
implementation and our own tests. This keeps the license clean and keeps the code small
enough for the 800-line rule.

This document lists what GIMP does that cphoto does not do yet, why it would help cphoto,
where it goes in `src/`, and how to check it.

---

## 1. Short answer

Ranked by value to cphoto. "S" is an afternoon, "M" a few days, "L" a week or more.

| # | What to take from GIMP | Why it matters in cphoto | Cost |
|---|---|---|---|
| 1 | Sampled multi-thread stack profiler + performance log (GIMP Dashboard + `gimpbacktrace`) | cphoto has zones and counters but no flame view of idle/waiting threads. This finds the 795 ms of "no zone at all" from the 4K plan. | M |
| 2 | Log domains + instance leak tracker (`GIMP_LOG=projection,xcf`, `instances`) | cphoto has no switchable subsystem log and no live-object leak report. Both are cheap and fix real debugging blind spots. | S |
| 3 | Smart filter model: per-filter graph node, crop to filter area, mask, blend/opacity/clip, split preview, typed persistence | cphoto smart filters rebuild the whole Smart Object surface (`engine_smart.c`). GIMP keeps a node stack over the layer and recomputes only dirty tiles. | L |
| 4 | Projection update details: 32x32 grid alignment, priority rectangle, merge-back on preemption, delayed preview invalidation | Removes dirty-region fragmentation and lost progress on re-render. Small, measurable. | S-M |
| 5 | Ordered parallel tile compression with double buffers (XCF save) | Direct fit for `.pcc` save and PSB RLE save (`PLAN-ENGINE-PERF` P8.3). Keeps workers busy and writes in file order. | S-M |
| 6 | Chunked, cancellable, cached apply (`gimp_gegl_apply_cached_operation`) | Gives filter commits a time-sliced path with valid-rect reuse, cancel, and progress. Ties into P8 and X4. | M |
| 7 | Paint loop fusion (one pass per tile over all paint stages) | Addresses audit 4.2/4.3 (scalar per channel, whole-rect temp buffers). GIMP fuses up to 9 algorithms in one loop. | M-L |
| 8 | Undo as region buffer + per-object memory account + memory budget | cphoto shares tiles, groups edits and trims oldest snapshots when global tile/scratch use passes 2x budget (keeps >= 6). GIMP adds per-step undo bytes, a dedicated budget with a min-level setting, expired events and lazy thumbnails. | S-M |
| 9 | Lazy brush mip maps | cphoto paints a procedural round tip per dab (no bitmap resample), so this waits for bitmap tips: GIMP builds each scaled tip cell once, on demand. | S-M |
| 10 | Async work model: one prioritized worker with cooperative yield, separate low-priority OS threads, nested progress, cancel | cphoto's commands block the UI. GIMP's pattern is the reference for P2.4/X4. | M |
| 11 | Stroke smoothing: Catmull-Rom + adaptive Bezier subdivision, velocity from the spline | Quality of curves and pen input. Adaptive subdivision avoids both oversampling and under-sampling. | S-M |
| 12 | Wand by scanline segments + parallel by-color; curve/histogram details; SIMD dispatch details | Focused wins with clear gates. | S each |

Three GIMP features that are nice but not priority: symmetry tools (mirror/tiling/mandala),
per-filter split preview UI, generic GObject-based filter config UI.

---

## 2. What cphoto already took from GIMP

Do not rebuild these. Extend them instead.

- `src/compose_simd.c`: SIMD non-Normal blend and composite, from
  `app/operations/layer-modes/gimpoperationlayermode-composite-sse2.c`.
- `src/compose_chunk.c` and `cache_async` chunking: adaptive time-sliced chunk controller,
  from `app/core/gimpchunkiterator.c` (3-sample sliding window, max 2x growth).
- `src/ops_boundary.c`: sparse tiled boundary extraction for marching ants, from
  `app/core/gimpboundary.c`.
- `src/color.c`: HSV/HSL/CIE LCh helpers from `app/operations/layer-modes/gimpoperationlayermode-blend.c`.
- Hot layer table (`HotLayer`, 64 bytes) and CSR child index (`doc.h`), matching plan X1/T4.
- `/GL`, `/LTCG`, `pgo.bat` present, matching X6.

The gaps below are measured against this baseline, not against an older cphoto.

---

## 3. How GIMP is put together

Read this first if you open the GIMP tree again. Five ideas explain most of the files.

1. **One graph over sparse tiled buffers.** GEGL buffers (external dependency, not in this
   tree) hold tiles with a tile cache and disk swap. Every drawable, filter, mask and the
   image projection is a GEGL node. Reading a tile evaluates only the nodes needed for that
   tile. Changing a property invalidates only that node and its downstream nodes.
2. **Projection.** `GimpProjection` (`app/core/gimpprojection.c`) keeps one buffer for an
   image. Invalidations are unioned into a region, rendered in idle slices with
   `GimpChunkIterator`, and validated through a tile handler that brackets rendering
   (`app/core/gimptilehandlerprojectable.c`).
3. **Non-destructive filters.** Every drawable owns a `GimpFilterStack`
   (`app/core/gimpfilterstack.c`). A `GimpDrawableFilter` (`app/core/gimpdrawablefilter.c`)
   is one node plus a small wrapper graph (`GimpApplicator`,
   `app/gegl/gimpapplicator.c`) that applies mode, opacity, mask and component mask.
4. **Parallel primitives.** Three layers: GEGL `gegl_parallel_distribute_*` for data-parallel
   loops, `GimpChunkIterator` for time-sliced UI work, `gimp_parallel_run_async*`
   (`app/core/gimp-parallel.cc`) plus `GimpAsync`/`GimpAsyncSet` for one cancelled-and-
   prioritized background worker and for groups of cancellable tasks.
5. **Mature tooling.** `GimpDashboard` (`app/widgets/gimpdashboard.c`) records variables and
   per-thread stack samples into an XML performance log; `app/core/gimpbacktrace-windows.c`
   captures threads, frames and CPU time on Windows with DbgHelp. `app/gimp-log.c` adds env
   log domains. `app/gimp-debug.c` tracks live object instances to print leaks.

Everything else (widgets, tools, plug-ins) is GTK/GLib glue we do not need.

---

## 4. Performance and scalability

### 4.1 Projection invalidation and render scheduling

What GIMP does (`app/core/gimpprojection.c`):

- `gimp_projection_add_update_area` aligns every incoming dirty rectangle to a fixed
  **32x32 grid** before it unions it into `update_region`. Small invalidations merge into
  few, stable rectangles, so the region stays cheap and tile work repeats less.
- `priority_rect` is the visible viewport. `GimpChunkIterator` renders the priority region
  first, then the rest (`gimp_chunk_iterator_set_priority_rect`).
- When a new invalidation arrives while a chunk render is in progress, GIMP stops the
  iterator with `merge = TRUE`. The unfinished part of `current_region` is merged back into
  the new `update_region`, so no dirty area is lost and no work is duplicated.
- Preview invalidation (thumbnails) is delayed until the projection has finished rendering
  (`invalidate_preview` flag). The preview is built from the finished projection.
- The idle callback holds a **weak reference** to the projection, so a projection deleted
  while idle returns `G_SOURCE_REMOVE` safely.
- Work is scheduled at `GIMP_PRIORITY_PROJECTION_IDLE + priority` so projection yields to
  user input.

What to do in cphoto:

1. In `cache_invalidate` / `cache_invalidate_layer` (`src/compose.c`), round the dirty rect
   to a small grid (16 or 32 px) before setting tile dirty bits. Add a counter for
   "invalidation rects before/after union" to prove the reduction.
2. Check `cache_update`'s slice loop (`cache.cache_update`, `slice_ms`): when it yields
   mid-update, confirm the remaining dirty tiles stay dirty for the next call. If any path
   clears the list, keep the unfinished part (GIMP's merge-back rule).
3. Prefer `view_rect` tiles first during background refine. cphoto already sorts GPU jobs
   center-out (`compose_gpu_sort_center_out`) and has `view_rect`; extend that to the CPU
   background chunk (`cache_step_bg` / `cache_refine_step`).
4. Delay `doc_preview` refresh until the coarse composite is clean, not on each invalidate.

Check: a count-based gate in `tests/test_work_budget.c` (dirty tiles composed once per
command; a second update composes 0); bench step for a 1 px brush stroke inside a large
layer, comparing dirty rect counts with and without alignment.

### 4.2 What remains of the chunk iterator

`app/core/gimpchunkiterator.c` details that `src/compose_chunk.c` does not have yet:

- **Tile alignment.** Chunk height and width are rounded to a multiple of the GEGL tile
  size (`calc_rect` with `tile_rect`), and the aspect ratio of the tile is preserved. A
  chunk then starts and ends on tile edges, so each chunk touches a whole number of tiles.
- **Mid-row height readjust.** Target area is the median of the last 3 samples
  (`TARGET_AREA_HISTORY_SIZE`), with `MAX_AREA_RATIO = 2.0`, `MIN_AREA_PER_ITERATION =
  4096`, max chunk 4096x4096, default interval 1/15 s. When the chunk height changes in the
  middle of a row, the rest of the row is put back in the region and re-cut with the new
  height.
- **`gimp_chunk_iterator_stop(iter, merge)`** returns the unfinished region when
  `merge = TRUE`. This is how callers cancel or preempt without losing work.
- **Interval change rescales history.** `set_interval` scales `target_area` and the history
  by the interval ratio, so switching from interactive (1/8 s) to non-interactive (1 s)
  does not start from stale estimates.
- **Area-filter exception.** In `gimp_gegl_apply_operation.c`, "area filter" ops (blur and
  other neighborhood ops) get the long interval even with progress, because small chunks
  cost a lot of halo re-reading. This reason applies directly to cphoto's
  `filter_ex_halo`.

What to do in cphoto: port the tile alignment and the merge-back return value into
`CompChunkCtrl`/`cache_refine_step`. Add a `stalled_filter` flag that uses a larger slice
when the pending filter's halo is large.

Check: `tests/test_gimp_engine.c` already covers chunk growth and shrink; add tile-aligned
rect assertions and a preempt/merge-back test.

### 4.3 Ordered parallel tile compression (XCF save)

What GIMP does (`app/xcf/xcf-save.c`, `xcf_save_level`):

- Only the writer thread touches the output stream. Workers compress batches of up to
  `XCF_TILE_SAVE_BATCH_SIZE = 128` tiles.
- Pool size is `num_processors`; `num_processors * 2` jobs are pushed first, so workers
  always have a next job while the writer is busy.
- Each job owns preallocated `tile_data` and `out_data` buffers (no allocation in the
  worker loop). Output buffers are double-buffered: a finished job hands its buffer to the
  writer and takes the spare one (`switch_out_data`), so the writer never waits for a
  malloc or a copy.
- Finished jobs go into a queue sorted by tile number. The writer pops the next in-order
  job, writes it, and immediately pushes the same job back for the next batch. Out-of-order
  results stay in the queue.
- On completion, the offset table (preallocated `ntiles + 1`) is written at the reserved
  position (`saved_pos`) with one seek per level.
- Each tile's compressed size is checked against `1.5 x uncompressed` on save and on load,
  and failed writes abort cleanly (`xcf_check_error` macros).

What to do in cphoto: replace the save path in `src/io.c` (`.pcc` writer) and the PSB RLE
writer with the same ticket-order pipeline: per-worker tile+output buffers, in-order commit
queue, double buffer swap, preallocated offset table, size limit check. It maps directly to
plan P8.3 ("PSB save was 109 s vs 12 s for .pcc"). Use LZ4 work units instead of RLE/zlib.

Check: bench step `save .pcc` / `save psb` with per-step time in `tools/bench-baseline.txt`
(ratchet only down), plus a gate that output bytes are byte-identical to the serial writer
on a varied document.

### 4.4 Chunked, cancellable, cached apply

What GIMP does (`app/gegl/gimp-gegl-apply-operation.c`,
`gimp_gegl_apply_cached_operation`):

- Takes `valid_rects[]` and a `cache` buffer. Valid rectangles are copied from the cache
  and subtracted from the work region; only the rest is computed. This is an incremental
  re-filter after a parameter or region change.
- Point and source operations may write into the same buffer they read (in place).
  Anything else reads and writes through a temporary buffer, then a single copy at the end,
  because chunked read+write on the same buffer is not safe for area filters.
- The chunk loop pumps the main context between chunks when a progress object exists, and
  checks a `cancel` flag set by the progress `cancel` signal. Chunks come from
  `GimpChunkIterator`; interactive interval is 1/8 s, non-interactive 1 s.
- Progress value is pixels done / total pixels, including pre-valid area.
- Source node is temporarily disconnected and reconnected afterwards if it was borrowed from
  another graph.

What to do in cphoto: the filter dialog path `gui_dlg_filter.c` calls `filter_apply`
synchronously. Build one helper, `filter_apply_job`, with: (a) a region iterator that pumps
messages and reads a cancel flag between chunks, (b) a cached-output surface with valid
rects for live slider previews, (c) in-place path for point filters (most adjustments),
temp-buffer path for halo filters. Point filters in cphoto have zero halo
(`filter_ex_halo == 0`) but still run as one whole-rect pass (`filter_ex_apply`); split that
pass by tile so the cached apply can skip valid tiles.

Check: count gate "re-preview after changing one slider recomputes only tiles whose input
changed"; cancel test asserts that cancelling mid-run leaves the document unchanged and
frees the temp surface (alloc counter returns to baseline).

### 4.5 Paint loop fusion

What GIMP does (`app/paint/gimppaintcore-loops.cc`): the paint core runs up to 9 algorithms
over the same ROI: paint buffer, paint mask, stipple, component mask, temp component mask,
component buffer, temp component buffer, canvas buffer iterator, mask buffer iterator. GIMP
uses C++ templates to generate one specialized kernel per valid combination and dispatches
once at runtime. The point is not the templates; the point is that all stages run in a
single pass over each pixel row, inside `gegl_parallel_distribute_area`.

What to do in cphoto: write 2-3 fused C kernels instead of the template machinery. Most
common combinations for `paint.c` / `paint_retouch.c`:

- brush: mask sample, color unpack, alpha lock, layer mask coverage, paint buffer write;
- eraser: mask sample, alpha multiply, mask coverage, paint buffer write;
- retouch: mask sample, canvas read, blend, paint buffer write.

Dispatch on flags: `has_mask`, `alpha_locked`, `has_stroke_buf`, format (RGBA8 vs RGBA32F).
Keep separate loops for rare combos. This attacks audit 4.2 and 4.3 and needs a differential
gate against the current multi-pass path.

Check: pixel-identical output versus the old path on varied alpha/mask data; count gate for
intermediate bytes touched per dab.

### 4.6 Lazy brush mip maps

What GIMP does (`app/core/gimpbrush-mipmap.cc`): each `GimpBrush` keeps an on-demand 2D grid
of mip maps, `n_horz = floor(log2(width)) + 1` by `n_vert = floor(log2(height)) + 1`. A
requested `(u,v)` cell is computed from the already-built neighbour cells: horizontal from
`(u-1,v)`, vertical from `(u,v-1)`, diagonal from `(u-1,v-1)`, whichever exists; each cell
is computed once. Mask and pixmap have separate mip sets. Downscale loops run in parallel
for big brushes (`gegl_parallel_distribute_range`). Mip memory is reported and cleared when
the brush's caches are cleared and on finalize (`gimpbrush.c`).

cphoto today draws a procedural round tip: `TipProfile` (`core`, `shoulder`, `reach` from
`tip_shape`) evaluated per pixel by `profile_coverage`, a thread-local tip LUT (`dab_lut_get`)
rebuilt when radius or hardness changes, and 64x64 coverage tiles (`COV_TILE`, `paint.h`).
It has no bitmap tip to resample, so GIMP's mip grid does not apply yet. Take the design
when bitmap or pattern brush tips are added: cache scaled tip bitmaps by
`(tip_id, scale_step, hardness)`, built on first use from the closest finer cached level,
with parallel downscale and clearing on brush change. Count hits/misses/evictions per
RULES 2.4.

Check (once bitmap tips exist): count gate "one size of a 500 px brush builds one mip cell,
not one per dab"; pixel tolerance against direct resample.

### 4.7 SIMD and runtime dispatch details

GIMP's layer-mode SIMD (`app/operations/layer-modes/gimpoperationnormal*.c`,
`gimpoperationlayermode-composite-sse2.c`, `app/gegl/gimp-gegl-loops-sse2.c`):

- Dispatch is done **once** at class init: `gimp_cpu_accel_get_support()` picks
  `gimp_operation_normal_process_sse4` or `sse2` for the class `process` slot. No
  `cpu_has_avx2()` check per call or per tile.
- Each SIMD function first checks 16-byte alignment of all pointers and component count;
  on mismatch it falls back to the scalar function.
- Fast paths skip work: if source alpha after mask and opacity is 0, copy input unchanged.
- `safe_div` in `gimpoperationlayermode-blend.c` returns 0 when `|a| <= 1e-6` and clamps
  the result to +-1e6, so blend inputs never produce Inf/NaN. cphoto already ports these
  formulas; keep the same guard in any new SIMD path.

What to do in cphoto: if not already so, make blend kernel selection a per-run function
pointer chosen once per tile run or per document (not per pixel), and compile the hot
kernels in separate translation units if per-function AVX2 attributes are not used. Add a
command-line/env switch `CPHOTO_NO_SIMD=1` (like GIMP's `--no-cpu-accel`) that forces all
scalar paths, used by differential gates.

### 4.8 Histogram and curves

Histogram (`app/core/gimphistogram.c`): calculate is split over areas in parallel
(`gegl_parallel_distribute_area`, same 64x64 px per thread cost constant) with an optional
mask; async calculation runs as a cancellable `GimpAsync` that copies the buffer first; a
new request cancels and waits for the previous one; results can be duplicated safely (waits
if async pending). GIMP does not cache histograms across calls: each request runs the full
calculation. (`gimp_histogram_unique_colors`, a separate function, hashes color bytes only
to count unique colors.) For cphoto (`app_props_curves.c` keeps a 4x64-bin histogram,
sampled from a lower-resolution composite level, cached on document pointer, history
position and cache size, and computed synchronously on the UI thread): key the cache by
surface revision and rect instead (hit/miss counters), and run the compute on a worker so
opening the Curves panel never blocks the UI.

Curves (`app/core/gimpcurve.c`, `gimpcurve-map.c`):

- Curve points are expanded once into a fixed 256-entry `samples[]` table (`n-samples`
  min/max/default all 256) using cubic Bezier segments. `gimp_curve_plot` picks tangents from neighbours; corner points
  cut the neighbour influence (`p1 = p2` / `p4 = p3`), so sharp corners stay sharp. For
  uniform x spacing the Bezier x control points are fixed at 1/3 and 2/3, so y(t) can be
  evaluated with evenly spaced t without solving for x. Samples are clamped to [0,1].
- `gimp_curve_map_pixels` computes a bitmask of non-identity curves (colors, R, G, B, A)
  and switches to specialized loops that skip identity channels and skip the composite
  colors curve when not used. `gimp_curve_map_value_inline` checks `isfinite` first, so a
  broken driver value never reaches the interpolation, clamps outside [0,1], and evaluates
  with a clamped index.
- Curves operate in a selected TRC space (linear, non-linear, perceptual) by asking the
  point filter for that source format (`gimpoperationpointfilter.c`).

What to do in cphoto: cphoto's curves already use a spline. Two details worth taking:
(1) build the LUT once per curve change and skip identity channels with a bitmask in the
CPU adjust loop (cphoto has per-worker curve tables; confirm whether identity channels
still run); (2) guard NaN and out-of-range before table lookup (N2 in LEZIONI applies).
Corner points in curves: cphoto's `CurveChannel` (`adjust.h`: points with input/output
only) has no corner flag yet; if PSD import brings curve corners, this is the reference.

### 4.9 Wand: scanline segments and parallel by color

`app/core/gimppickable-contiguous-region.cc`:

- Seed-based contiguous selection does not push single pixels. `find_contiguous_segment`
  scans a whole horizontal run per queue item (`push_segment`/`pop_segment`) and writes the
  run to the mask in one `gegl_buffer_set`. With antialias on, `pixel_difference` returns
  partial coverage (`1.5 - max/threshold`, clamped to 0..1) and the run stops only where
  coverage is 0. Less queue traffic and better cache behaviour than pixel BFS.
- "Select by color" runs over the whole scan rect in parallel per area
  (`gegl_parallel_distribute_area`), since pixels are independent.
- Line-art mode carries a per-pixel level in the queue so the fill can grow under line art
  by bounded steps without crossing dark strokes.

What to do in cphoto (`ops_select.c` / wand): keep tolerance and antialias semantics, use
segment queue for wand, parallel independent regions for by-color/global select. Add a
count gate on queue pushes and a differential test against current wand on thin diagonals,
1 px gaps and checker patterns (`tests/test_wand.c` exists).

### 4.10 Thread classes and the async worker

What GIMP does (`app/core/gimp-parallel.cc`, `app/core/gimpasync.c`):

- `gimp_parallel_run_async_full(priority, func, data, destroy)` queues a task on **one**
  worker thread (`GIMP_PARALLEL_RUN_ASYNC_MAX_THREADS = 1`). The queue is sorted by
  priority (lower is more urgent). A task function returns `TRUE` to yield: if a more
  urgent task is waiting, the worker re-enqueues the current task and picks the urgent one.
  This gives cooperative preemption without cancellation tokens.
- `gimp_parallel_run_async_independent_full` starts a dedicated thread for long tasks that
  must not block the queue, and maps priority to OS priority: on Windows negative priority
  -> `THREAD_PRIORITY_ABOVE_NORMAL`, positive -> `THREAD_MODE_BACKGROUND_BEGIN` (Linux:
  `nice`). Background jobs do not steal CPU from the UI.
- `GimpAsync` is a small state machine: running -> stopped via `finish/abort`; callbacks
  run from the main loop once the task finishes; cancellation emits through `Cancelable`;
  `wait`, `try_wait`, `wait_until` exist; `GimpAsyncSet` tracks a group of tasks, has an
  `empty` property plus wait and cancel, and is used by the data and font factories and the
  text tool.
- `GimpSubProgress` divides a parent progress range among nested operations.

What to do in cphoto: add a priority class to each background worker (`render_thread`,
prefetch, thumbnail, filter preview): interactive > coarse refine > prefetch. On Windows
set background mode on prefetch/refine threads. Add `cancel` checks in long loops and a
`waitable`-style completion with callbacks posted to the UI thread. cphoto already has
`job.c` priorities and generation counters; this adds OS-level priority and a standard
cancel/completion contract.

### 4.11 Buffer loop helpers worth copying

- `PIXELS_PER_THREAD = 64*64`: do not split a loop across threads below 4096 pixels per
  thread; thread wake cost is higher than the work. `par_for` in cphoto (`src/job.c`) has
  no such floor: for `n > 1` it queues all items to workers. Callers split by rows or
  tiles; add a pixel floor before waking workers.
- Lock two buffers in address order before locking both (`gimp_gegl_buffer_copy`):
  `if (src_buffer < dest_buffer) lock(src), lock(dst) else lock(dst), lock(src)`. Avoids
  deadlock when two threads copy in opposite directions.
- `gimp_gegl_convolve`: alpha-weighted convolution divides by the sum of weights times
  alpha, so transparent pixels do not darken edges; runs per-area in parallel.
- `gimp_gegl_clear` only writes the alpha component; `gimp_gegl_apply_mask` multiplies a
  float buffer by mask*opacity in place. Component-only ops avoid full-pixel format
  conversion.

---

## 5. Smart filters and non-destructive editing (deep dive)

This is the biggest design difference between GIMP and cphoto.

### 5.1 The GIMP model

- `GimpDrawable` owns a `GimpFilterStack` (`app/core/gimpfilterstack.c`). The stack is a
  linked list of `GimpFilter`s and also a GEGL sub-graph: input -> filter1 -> filter2 -> ...
  -> output. Inactive filters are removed from the graph; reordering removes the node and
  re-inserts it between its new neighbours.
- A `GimpDrawableFilter` (`app/core/gimpdrawablefilter.c`) wraps one GEGL operation node and
  a wrapper graph built by `GimpApplicator` (`app/gegl/gimpapplicator.c`). Simplified:

  ```
  drawable buffer -> [translate] -> [crop_before] -> operation -> [crop_after]
      -> applicator(input, aux = filter result, aux2 = filter mask)
      -> [gegl:convert-format] -> [gegl:cache] -> [crop] -> layer output / projection
  ```

- The filter's own state: `opacity`, `paint_mode` (blend mode), `blend_space`,
  `composite_space`, `composite_mode`, `clip` (keep result inside drawable/filter area),
  `region` (apply to whole drawable or selection only), `crop_rect` + `crop_enabled`
  (bounding box), `preview_enabled`, `preview_split_enabled/alignment/position`, a per-filter
  `mask` (`GimpDrawableFilterMask`), `add_alpha`, `override_constraints`, `temporary` (tool
  previews), `to_be_merged`.
- `gimp_drawable_filter_apply(filter, area)` puts a filter to work: it adds the filter to
  the drawable's filter stack, syncs clip, updates the drawable bounding box, and
  invalidates `area`. The node and wrapper graph are built in `gimp_drawable_filter_new`.
  Pixels in the drawable buffer are never changed while the filter stays on the stack.
  `gimp_drawable_filter_commit(filter, non_destructive, progress, cancellable)` keeps the
  filter on the stack when `non_destructive` is TRUE, and merges it into the drawable when
  it is FALSE.

### 5.2 How the optimizations work

1. **Tile-lazy graph evaluation.** The projection asks for tiles it needs; GEGL computes
   only the dirty tiles through the node chain. No full-surface copy is made per filter.
2. **Crop the work to the affected area.** `filter_area` comes from
   `gimp_item_mask_intersect` on the drawable (selection bounds intersected with the item),
   narrowed to the filter mask bounds when a per-filter mask is set. `crop_before`/
   `crop_after` nodes restrict the working rectangle; `clip` crops the result to the filter
   area. A filter on a small selection never touches the rest of the layer.
3. **Disabled stages are `gegl:nop`, not disconnected.** `set_output_format`, `set_cache`
   and `crop` swap the node's `operation` property between `gegl:nop` and the real op
   instead of relinking the graph. Same for `crop_after` when clipping is off. Enabling and
   disabling costs one property set, not a graph rebuild.
4. **Cache node between stages.** `gimp_applicator_set_cache(TRUE)` puts `gegl:cache` after
   the applicator. Changing a later filter's parameter invalidates from that node downward;
   the cached prefix tiles above it stay valid.
5. **Param change = property set.** GEGL invalidates the changed node and downstream. No
   C-side cache keys, no manual prefix hashing. Reordering or toggling one filter relinks
   only that node (`add_node`/`remove_node` find the active neighbour above and reconnect).
6. **Split preview.** `preview_split_enabled` clips the filter's region to one side of a
   line; dragging the line computes `gegl_rectangle_xor(old_rect, new_rect)` (at most 4
   rectangles) and updates only the strip that changed (`sync_crop`).
7. **Keep precision while non-destructive.** `sync_format`: the output is converted back to
   the drawable format only when the filter is planned to be merged (`to_be_merged`), to
   preview how the merge will look. A persistent filter can output a higher bit depth
   without demoting until the final stage.
8. **Mask and component affect in the same pass.** `GimpApplicator` feeds the filter mask
   as `aux2` to the mode node and a component mask (`gimp:mask-components`) selects which
   of R/G/B/A the result may change (`affect`). The mode node applies blend, opacity,
   composite mode/space and mask in one GEGL point-composer pass per tile.
9. **Per-filter mask.** `GimpDrawableFilterMask` is a `GimpChannel` created per filter
   (new in GIMP 3.x, file dated 2024; `app/core/gimpdrawablefiltermask.c`). It is a real
   drawable channel: users paint on it to hide the filter locally, and it is undoable like
   a layer mask.
10. **Generic parameter model.** `app/operations/gimp-operation-config.c` creates GObject
    config types per GEGL operation (or uses registered custom configs like
    `GimpCurvesConfig`) and syncs properties to the node. The same property list drives
    the tool UI (`gimpfiltertool`), settings persistence, and XCF saving. Saved XCF filter
    properties are typed (`FILTER_PROP_INT/UINT/BOOL/FLOAT/STRING/ENUM/CONFIG/COLOR/
    GRADIENT`; `app/xcf/xcf-private.h`, `xcf_save_effect_props`).
11. **Tool layer.** `app/tools/gimpfiltertool.c` is the base for on-canvas filters: it
    creates a temporary `GimpDrawableFilter`, updates one property live on slider motion,
    supports before/after split, and shows a "Presets:" combo (`GimpSettingsBox`,
    `gimpfiltertool-settings.c`). On OK it adds the current settings to the recent list
    (`gimp_settings_box_add_current`, capped by `config->filter_tool_max_recent`) and
    commits either non-destructively (keeps filter on stack) or destructively (merge).

### 5.3 What cphoto has now

- `Layer.kind == LAYER_SMART` with `SmartData` (`src/doc.h`): source surface, quad
  transform, up to 8 `SmartFilterEntry` filters (`kind`, `enabled`, `opacity`, `blend`,
  `params[384]`), and one shared `filter_mask`.
- `src/engine_smart.c`: `smart_eval_stages` walks the filter list, builds a chain of hash
  keys `(placed source, filter 1, ...)`, and looks up a global LRU cache
  (`SMART_STAGE_SLOTS`). On a hit at stage k it resumes from the cached surface; it then
  rebuilds full surfaces for the remaining stages (`apply_one_smart_filter`). This already
  gives prefix reuse across edits on the same Smart Object.
- `apply_one_smart_filter` (`src/engine_smart.c`) computes coverage from the content
  bounds plus `pad` (halo capped at 64), or the whole document when the filter needs full
  range; it applies the entry's `opacity`, `blend`, and the shared filter mask in its
  combine loop.
- Non-smart filters: `src/engine_filter.c` / `src/filters.c` compute a rectangle with
  `filter_ex_halo`; point filters have halo 0 and still run as one whole-rect pass in
  `filter_ex_apply`. `gui_dlg_filter_apply` applies the dialog synchronously on OK; the
  dialog has no live preview.
- `src/compose.c` / `TreeCache` / `compose_tree.c` cache composites; `compose_fx.c`
  handles layer styles.

### 5.4 Gaps and what to take

| GIMP property | cphoto today | Value of taking it |
|---|---|---|
| Evaluation over layer graph, per tile, lazy | each edit rebuilds full-size stage surfaces (`smart_eval_stages`, global LRU of whole surfaces) | A filter change on a 4K Smart Object rebuilds full surfaces until a stage-cache hit; lazy per-tile evaluation at view level is plan P7.4/P4 in spirit and saves large work. |
| Per-filter mask (paintable channel) | one mask for the whole Smart Object | Local control of one filter without erasing the others. Also matches PSD smart filter masks. |
| Filter region = selection bounds, crop before/after | non-smart filter dialog clips to the selection at apply time; smart filter entries store no region, so each covers the whole object (only content bounds + pad) | Big win for filters on selections: work and temp memory scale with the selection. |
| Filter blend/opacity/composite space/component mask through applicator | `apply_one_smart_filter` already applies `opacity`, `blend` and the shared filter mask; no per-filter mask, no composite space/mode, no clip region | Uniform contract: every filter is (operation, mask, blend, opacity, clip), applied in one pass per tile. |
| Split preview (before/after line) | not present: dialog has no live preview and applies on OK | UX plus an optimization pattern: only the XOR strip between old and new split is recomputed. |
| Keep higher bit depth until merge | filter params operate on float RGBA inside; output stored per layer format | Avoids keeping a full-resolution surface at merged format per stage. |
| Typed property serialization in file | fixed `params[384]` blob + `SMART_PARAM_BYTES` | Versioning and forward compatibility are easier with typed (name, type, value) records; old blob still readable. |
| Intermediate cache node | stage LRU cache (global, whole surfaces) | Key stage caches by `(stage key, tile, level)` and keep them spill-backed, like `TreeCache`; avoids one huge surface per stage staying resident. |

### 5.5 Proposed design for cphoto

Keep the Smart Object data model (source, quad, filter list, PSD compatibility). Change
**how it is evaluated**:

1. **Per-tile filter chain, behind `CPHOTO_SMART_TILES`.**
   - Add a function that, for a tile `(tx,ty)` at shift `s` of a smart layer, gets the
     source tile (from `SmartData.source` after the quad transform; `smart_warp_source`
     already warps the whole source with bicubic, so reuse it as a cached warped source at
     the needed level or adapt it per tile),
     then applies each enabled filter over the tile plus its halo.
   - Halo: a filter with radius R needs R pixels from neighbours. Choose tile size for
     intermediate steps large enough to hold `tile + 2R`, or split into a pre-pass that
     computes halo against the cached upstream tile. For point filters (`halo == 0`) use
     the tile directly.
   - Cache each stage's tile in a tile cache keyed by `(smart_doc_id, stage_key, level,
     tx, ty)`, counted with hit/miss/evictions. This replaces whole-surface stage slots.
   - Compose asks for these tiles like any other layer source; if the filter chain has a
     filter that needs the full image (`filter_ex_needs_full`), fall back to the current
     whole-surface path with its stage cache. Count fallbacks by filter kind, like plan P3.3
     counts GPU fallbacks.
2. **Crop to filter region.** For `SmartFilterEntry`, add `Rect region` (selection at add
   time or "whole layer"), `bool clipped`, and apply the filter only on the intersection of
   tile and region (+halo), masking output outside the region like `crop_after`. Reuse the
   same rectangle for preview splitting.
3. **Per-filter mask and blend.**
   - Extend `SmartFilterEntry` with a refcounted gray mask surface (CoW, same as layer
     masks) and an `enabled` flag; apply mask, opacity and blend in the same per-tile
     combine loop (the combine loop in `apply_one_smart_filter` already applies `opacity`,
     `blend` and the shared mask; `compose_blend_src_buf` in `compose.h` is the reusable
     blend helper).
   - Persist in `.pcc` with a new chunk version; keep reading PSD smart filter mask data if
     present.
4. **Live preview with valid rects.** The dialog keeps the last output surface plus a list
   of valid tiles for the current parameters. Moving a slider marks only tiles whose
   computation depends on the changed parameter (for paged filters, all; for point ops, none
   of the upstream). This is the direct port of `gimp_gegl_apply_cached_operation`'s
   `valid_rects` and GIMP's graph invalidation.
5. **Split preview.** Add a view-only clip: while dragging, compose the "before" side from
   the unfiltered source and the "after" side from the filtered tiles. Recompute only tiles
   crossing the moved line.
6. **Typed serialization.** Add a small TLV list `(name, type, value)` per filter for new
   saves. On load: if the blob exists, use the current path; if TLV exists, map by name.
   This is GIMP's `FILTER_PROP_*` model without GObject.

Gates and metrics (RULES 2.4: every cache counts hit/miss/evictions):

- **Differential gate:** per-tile filtered result versus current `smart_eval_stages` result
  at the same level, on varied alpha/color data, tolerance equal to the existing tests.
- **Count gate:** editing one filter on a smart layer with N tiles at the view level
  computes <= K tiles (K = tiles touched by the change, not all tiles of the layer).
- **Fallback counters:** number of filters routed to the full-surface path, by kind.
- **Bench step:** change one slider parameter on a 4K Smart Object; watch tiles computed
  and p50/p95 time against baseline.

Start with point filters (curves, levels, brightness) and common pixel filters; keep the
full-image fallback until the tile chain has proven equal on every filter kind.

---

## 6. Large documents, undo and file format

### 6.1 Undo model

What GIMP does:

- `GimpDrawableUndo` (`app/core/gimpdrawableundo.c`) stores a `GeglBuffer` of only the
  changed rectangle (`buffer`, `x`, `y`). Pop swaps that rectangle back
  (`gimp_drawable_swap_pixels`). Undo of a 10x10 stroke does not duplicate the 4K layer.
- `GimpUndo` is a `GimpViewable`: the undo history panel shows a thumbnail, and the
  thumbnail is generated lazily on idle (`gimp_undo_create_preview`); it is part of the
  undo object's memory size.
- Every object reports `get_memsize` recursively (container sums children; buffer uses
  `gimp_gegl_buffer_get_memsize`). The undo stack, image and dashboard all read these
  numbers.
- `gimp_image_undo_free_space` (`app/core/gimpimage-undo.c`) trims from the **bottom** (oldest)
  while stack memsize > configured `undo_size` (derived from physical memory in
  `app/config/gimpcoreconfig.c`) or steps > 1024, but never below `levels_of_undo` minimum.
  It emits an "undo expired" event for each freed step.
- `gimp_image_undo_freeze/thaw` groups many edits into one undo step; `undo_freeze_count`.
- Redo is cleared on the next edit; dirty flag counts undo/redo depth so returning to the
  saved state restores "clean".
- `DEBUG_IMAGE_UNDO` compile flag prints steps and bytes on each push/trim.

What cphoto already does (`src/engine.c`): step-based snapshots that share tiles and
layer objects, `history_group_begin`/`history_group_end` to fold edits into one step,
a hard cap of `HISTORY_STATES` (50), and trimming of the oldest snapshots when global
tile/scratch use exceeds 2x budget, always keeping at least 6. Trimming is driven by
global spill pressure, not by a history budget.

What to do in cphoto:

1. Add a per-snapshot byte account and a history bytes gauge (a new `MEM_HISTORY` tag or
   a field on `HistState`); show it in F12 HUD and trace. Move trimming from the global
   spill-pressure rule to a dedicated history budget with an explicit minimum level count
   (GIMP's `levels_of_undo`), and count trimmed states.
2. Keep the existing snapshot/CoW model. `tests/test_history_cow.c` proves layer-object
   sharing and p95 times at 4096 layers; it does not count tile copies, so add a tile-copy
   gate before relying on that claim.
3. Lazy undo thumbnails: generate on a worker after the undo step is pushed; cache by undo
   id; count in memory. UI advantage for the History panel.
4. "Undo expired" counter and event (for HUD and tests that assert the budget works).

### 6.2 XCF format lessons for `.pcc`

What GIMP's XCF does (`app/xcf/`):

- 64x64 tiles, per-level tile offset table (`ntiles + 1` offsets, 0 terminates). Loader
  checks: offsets non-negative and non-decreasing; compressed tile size <= 1.5x
  uncompressed; unknown compression rejected with a message; width/height/bpp must match
  the buffer; parasite length cap 256 MB (`MAX_XCF_PARASITE_DATA_LEN`).
- `bytes_per_offset` is 4 or 8 depending on file version; read/write helpers switch once.
  Property list with explicit `PROP_*` ids and forward-compatible skip of unknown props.
- Header carries width/height/type/precision; every drawable buffer has a **level table**
  sized by `xcf_calc_levels(size, 64)` (halving until <= tile size). Important: GIMP
  currently writes real data only for level 0 and writes empty dummy levels for the rest
  (`xcf-save.c` line ~2700, with a note that using higher levels needs a version bump).
  So the format slot exists as prior art, not as a working pyramid.
- Filter stack saved with typed `FILTER_ARGUMENT` properties, plus filter region, clip,
  mask, opacity, mode, blend/composite space/mode, visibility.
- Save safety macros: every write is checked (`xcf_check_error`), on failure the function
  unwinds and returns FALSE with a message; the parallel writer also validates each tile
  length before advancing offsets.
- Loader reads tiles into buffer via `gegl_buffer_set` per tile; `GIMP_LOG(XCF, ...)` logs
  each tile when the `xcf` log domain is on.

What to do in cphoto:

- `.pcc` 08 already planned to store the display pyramid (P1.1) and per-layer levels (P7.3).
  XCF shows the shape: per-level offset table, level count from size, 4/8-byte offsets by
  version, bounded tile lengths, and a marker per level so an empty level is legal. Add the
  same length bound and offset monotonicity checks to the `.pcc` reader and to PSB/PSD
  readers (cphoto has such checks in some paths; make them uniform).
- Store typed filter records (5.5.6).
- Keep the file version check strict but skip unknown chunks, as XCF skips unknown props.

### 6.3 Preview generation

`app/core/gimpdrawable-preview.c`: sub-previews are chunked with `GimpChunkIterator` and
run asynchronously: through `gimp_idle_run_async_full(GIMP_PRIORITY_VIEWABLE_IDLE, ...)`
when the buffer has an assigned tile-handler validator, else through
`gimp_parallel_run_async_full(+1, ...)`; or synchronously when
`GIMP_NO_ASYNC_DRAWABLE_PREVIEWS` is set. `GimpAsyncSet` is not used for previews; it
belongs to the data and font factories. cphoto's thumbnail code can use the same pattern:
static thumbnails on a low-priority worker, cancel pending ones by key when the layer
changes, and never run them on the UI frame.

### 6.4 Cache and swap telemetry

GIMP exposes GEGL tile-cache and swap stats through the Dashboard: occupied, max, limit,
compression ratio, hit/miss, swap occupied/size/limit/queued/stalls/queue-full,
read/written bytes and throughput, total tile alloc, scratch total, temp buf total,
mipmapped data ("zoom-total"), assigned/active threads, async running. Settings live in
`app/config/gimpgeglconfig.c`: tile cache size, swap compression (`fast` default),
swap path, num processors (default min(CPU count, GEGL max)), use OpenCL.

cphoto already has spill stats and HUD. Add the missing rates that showed up as problems
in the plan: compression ratio, queued-bytes peak, queue-stall count, spill read/write
throughput, and "mip map bytes built". Use them in the HUD and in the trace JSON. This is
cheap and tells whether P6 spill is winning.

---

## 7. Software maturity: debugging and diagnostics we do not have

cphoto has: zone tracer with ring buffers, counters, gauges, memory categories, F12 HUD,
Chrome trace export, headless bench with p95 and ratchet baseline, `--verify-canvas`,
LLM contract gate, deterministic check.c. That is already stronger than GIMP in zones and
benchmarks. GIMP has three things cphoto lacks: **sampled stack profiles**, **subsystem log
switches**, and **an object leak tracker**.

### 7.1 Sampled multi-thread stack profiler

GIMP's pieces:

- `app/core/gimpbacktrace-windows.c`: DbgHelp functions are loaded dynamically
  (`LoadLibraryW("mgwhelp.dll")` fallback to normal DbgHelp imports) so a missing debug helper
  never prevents start; `SymSetOptions`, `SymInitialize`, `SymFromAddr`,
  `SymGetLineFromAddr64`. It enumerates all threads; thread names come from the MSVC
  debugger exception `EXCEPTION_SET_THREAD_NAME` (`0x406D1388`), caught by a vectored
  exception handler (`gimp_backtrace_exception_handler`) and stored by
  `gimp_backtrace_set_thread_name`. `gimp_backtrace_init` names the current thread with
  `g_get_prgname()`. It captures frames per thread, records whether each thread is
  running (`gimp_backtrace_is_thread_running`), and takes per-thread kernel+user CPU time
  from `GetThreadTimes`.
- `GimpDashboard` records samples at a configurable frequency (default in
  `LOG_DEFAULT_SAMPLE_FREQUENCY`): variables, markers, log messages, and optionally a
  **backtrace per thread at each sample**. It writes only changes from the previous
  sample (thread stack diff) to keep the file small, and writes an address map (module
  bases and names) at the start/end so addresses resolve to symbols later.
- `tools/performance-log-viewer.py` (GUI) and `performance-log-expand/coalesce/resolve/
  deduce/progressive-coalesce/close-tags.py` turn the XML log into a timeline and call
  graphs; resolve uses the address map, coalesce merges identical stacks, deduce computes
  per-function cost.

What to build in cphoto:

1. New `src/trace/stack.c` (platform code under `src/plat_*.c` for thread enumeration and
   capture, since engine layers must stay free of Windows headers):
   - `stack_sampler_start(hz)`: a timer thread samples all cphoto threads at 50-200 Hz.
   - Capture: `RtlCaptureStackBackTrace(0, 64, frames, &hash)` for the current thread;
     for other threads use `SuspendThread` + `GetThreadContext` + `StackWalk64`
     (`dbghelp.dll`, dynamically loaded) or, simpler and safer, record only the sampled
     thread's own stack by having each worker thread register a sampling queue: a timer
     sets a flag, each thread captures its own stack at its next safe point. Start with
     the self-sampling variant; it needs no thread suspension and no deadlock risk.
   - Symbol resolution offline: save module list + base addresses with the trace, then a
     small tool (`tools/symresolve.py`) uses `dbghelp`/`llvm-symbolizer` with `cphoto.pdb`
     to map addresses to `function (file:line)`. cphoto already emits a PDB.
   - Thread names: set names for UI, render thread, workers (`SetThreadDescription` on
     Win10+ and thread-name exception for debuggers).
2. Output into the existing Chrome trace JSON: add "thread_name" metadata events and
   "stack sample" complete events (type "sample", stacked flame view in Perfetto /
   speedscope). Keep the existing zones and counters unchanged.
3. HUD/action: `Ctrl+Alt+Shift+P` toggles sampling on/off; the status shows samples taken
   and dropped. Measure sampler overhead in a zone (`trace.sample`) and gate it below 1%
   of frame time (stricter than the 5% ceiling RULES 2.1 sets for the tracer).
4. Also take a sample on long-frame warnings: if a UI frame exceeds e.g. 100 ms, record
   one stack sample of the UI thread and all workers into the trace ring with a marker.
   This explains the "795 ms with no zone" case directly.

Check: gate `tests/test_stack_sampler.c`: start sampler, burn CPU in a named worker for
50 ms, stop, assert samples exist for that thread, addresses are inside the worker
function's module, no crash with 0 threads; and a bench step that enables sampling and
checks frame time overhead.

### 7.2 Performance log variables

GIMP's variable set is a good checklist for cphoto. Already in cphoto: tiles composed, mip
tiles, COW copies, cache hit/miss, memory by category, allocations, GPU timings. Add:

- tile cache occupied/max/limit, compression ratio (compressed vs raw bytes),
- spill read/written bytes total, throughput, queued bytes, stalls, queue-full,
- worker threads assigned/active, async tasks running,
- mip bytes rebuilt ("zoom total"),
- undo bytes and history depth,
- object counts: documents, layers, surfaces, tiles resident, live surface bytes.

Record all in the trace JSON as counters; sample the ones that are cheap to read every
N frames. Non-GEGL parts should not spin on GEGL stats per frame; read the counters cphoto
already keeps in structs.

### 7.3 Log domains

`app/gimp-log.c`:

- `GIMP_LOG` (fallback `GIMP_DEBUG`) env string selects domains: `projection`, `xcf`,
  `brush-cache`, `image-scale`, `shadow-tiles`, `tool-events`, `menus`, `instances`, etc.
  `list-all` prints the keys. Unknown value prints help.
- `GIMP_LOG(flags, "fmt", ...)` macro compiles to `if (gimp_log_flags & flags)` before
  calling the logger; off means one global load and branch. Messages include function and
  line: `function(line): message`. Domains map to GLog log domains (`Gimp-Core`,
  `Gimp-XCF`, ...) so external filters/tools can split them.
- `GIMP_LOG=instances` turns on the leak tracker (see 7.4).
- Debug flag `GIMP_LOG=help` prints usage; `--debug-handlers` and `--g-fatal-warnings` are
  CLI counterparts for signal/warning behavior.

Port to cphoto: create `PC_LOG(PC_LOG_PROJECTION, "tile %d,%d load")` with a global
`uint32_t pc_log_flags` parsed once from `CPHOTO_LOG` at startup. Begin with domains that
match real bug hunts: `tiles`, `cache`, `spill`, `projection`, `gpu`, `pcc`, `psd`,
`history`, `paint`, `select`, `bench`, `leaks`. Add `CPHOTO_LOG=help` listing keys.
Write to stderr, or to a file with `CPHOTO_LOG_FILE`. Each line has thread id and
monotonic time. Off cost is one branch, acceptable in hot paths like tile load.

### 7.4 Instance leak tracker

`app/gimp-debug.c`: when `GIMP_LOG=instances`, every constructed GObject registers in a
hash table per type name; finalize removes it. At exit, `gimp_debug_instances()` prints
"Leaked <Type> instances: N" and each instance's name and ref count (in debug builds the
ref count is visible on the struct).

Port to cphoto: in `src/trace/alloc.c` (the only place that allocates), add an optional
registry enabled by `CPHOTO_LOG=leaks` or `PC_TRACK_OBJECTS(ptr, kind, name)`: track
Document, Layer, Surface tile blocks, SmartData, TextData, ShapeData, Fx, FxStack,
LayerList, DocKidTree, GpuGraph with a small hash of pointer -> (type id, id, name, size).
On free, remove. At shutdown (and at the end of each test binary) print any remaining
objects with type and id. This is cheap when off and finds the reference-count bugs that
`test_history_cow`/`test_invariants` currently catch only by explicit assertions.

Check: a test injects a deliberate leak (a test hook that retains one extra layer) and
asserts the leak report names it; then removes the injection. Also run `cphoto.exe
--bench` with leak tracking on and expect zero.

### 7.5 Startup sanity and diagnostic switches

GIMP (`app/sanity.c`, `app/main.c`) checks library versions at start, runs an operation
init sanity pass, and offers switches useful in bug reports:

- `--no-cpu-accel` (force scalar code),
- `--debug-handlers` (non-fatal debug signal handlers),
- `--g-fatal-warnings` (make warnings fatal; tests do this),
- `--stack-trace-mode=never|query|always`,
- `--verbose`, `--console-messages`,
- `--no-interface`, `--batch`, `--dump-gimprc` (print default config),
- `--show-playground` (experimental features page).

For cphoto (headless bench already exists): add
`--dump-config` (print resolved switches and their source, so a bug report shows exactly
which CPHOTO_* paths were active), `--no-simd` (or document `CPHOTO_NO_SIMD=1`),
`--warnings-fatal` for test runs if not already default, `--stack-sample[=hz]` alias.
`--verify-canvas` already covers one invariant; a `--verify-all` in debug could also run
cache-vs-full compose differential on every command (LEZIONI S1 says this is missing).

### 7.6 Crash handling

GIMP on Windows installs an unhandled-exception filter and writes a crash log (Dr. MinGW
when present); on Unix it installs fatal signal handlers and prints a crash dialog/stack.
cphoto can do a lighter version: `SetUnhandledExceptionFilter` + `AddVectoredExceptionHandler`
writing a small text file next to `traces/` with exception code, faulting address, module
list, and the current thread stack (DbgHelp `SymFromAddr` if `cphoto.pdb` is found).
Keep the handler minimal (no allocation-heavy formatting in a crashed process; preallocate
the buffer at startup). Optional: `MiniDumpWriteDump` for local crash dumps if the user
opts in. Never send anything automatically.

### 7.7 Progress, cancel and sub-progress

GIMP's `GimpProgress` interface: `start(text, cancelable)`, `end()`, `set_value(0..1)`,
`set_text()`, `pulse()`, signal `cancel`. `GimpSubProgress` maps a child's 0..1 range onto
a sub-range of its parent and forwards cancel/pulse. Long operations check cancellation
and pump the main loop between chunks (see 4.4). The status bar progress widget has a
cancel button; only one modal progress at a time ("if already active, take over text, not
cancellable").

cphoto has `app_job_update` progress in the status bar. To close the gap:

- make every long command (open, save, filter commit, flatten, transform commit, PSB save)
  report a structured job with `start/update/cancel_requested/end`;
- check `cancel_requested` at chunk boundaries and roll back cleanly (temp buffers freed,
  document untouched);
- a nested progress range type for sub-steps (e.g. decode 60%, composite 40%);
- add a `ui.job` zone and a job counter so `test_work_budget` can assert a cancelled job
  does zero further tiles.

### 7.8 Testing and CI practices

What GIMP does that cphoto can reuse:

- **Hermetic test home.** Tests point the app's user directory to a checked-in
  `app/tests/gimpdir` via `GIMP3_DIRECTORY` (resolved from `GIMP_TESTING_ABS_TOP_SRCDIR`),
  so config/resource state never leaks between tests or touches the user's data. cphoto tests run engine-only already; if any test touches user
  config/paths, isolate it the same way.
- **Skip code 77 and explicit test result states.** GIMP uses the automake/glib convention
  success=0, skip=77, hard error=99 and says why (glib reports skip as success). cphoto's
  gates use 1 for fail and currently have no skip code: `test_gpu_resident.c` and
  `test_gpu_transform.c` print `SKIP` and return 0 when D3D11 is absent. If a gate needs a
  missing optional asset (e.g. a big PSB fixture for `test_psb.c`), print `SKIP` with a
  reason and adopt exit 77 in the test runner.
- **Warnings are fatal in tests.** `g_test_init` makes warnings fatal; on Windows GIMP
  relaxes only "always fatal" bits for platform quirks. cphoto compiles with `/we4013`
  only; consider `/we` on a few warning classes in test builds.
- **Real-file corpus tests.** GIMP CI clones `gimp-test-images` and runs Python batch
  import/export tests through the real `gimp-console` binary, producing JUnit XML with
  pass/fail/skip per file (`plug-ins/python/tests/test-file-plug-ins/`,
  `.gitlab-ci.yml` job `file-plug-in-tests`). cphoto has `tests/test_psd.c`,
  `test_psb.c`, `test_psd_roundtrip.c`; extend with a corpus script that runs the real
  `cphoto.exe --bench` or a new `--corpus` mode over a folder of real PSD/PSB/PNG files,
  reports per-file result and pixel hash/PSNR, and keeps failures in a baseline. Store the
  corpus path externally (E:\ rule), commit only the manifest and expected hashes.
- **Static analysis in CI.** GIMP runs `cppcheck`, clang-format diff check, commit message
  check, ABI diff, `ninja test` with JUnit output. cphoto already has `check.c`; cheap
  additions: a `tools/style_check` (trailing whitespace, tabs, to-do comments without an
  owner) run in `build.bat check`, and an optional weekly clang-cl `-fsanitize=address`
  gate build.
- **Test naming and self-checks.** GIMP's `test-core.c`, `test-xcf.c`, `test-gimpidtable.c`
  are small unit tests around one invariant each. cphoto already does this and adds bug
  injection; keep it.

---

## 8. Stability and quality details worth taking

1. **Bound every untrusted file size.** XCF checks compressed tile length, offsets,
   dimensions, bpp, and parasite cap; unknown compression is rejected with a message.
   Apply the same rule set to every `.pcc`, PSD, PSB reader field (some exist; make a
   shared `r_bound` helper and a test fixture for each bound).
2. **NaN and domain guards at the pixel boundary.** GIMP's curve map checks `isfinite`
   before table interpolation; its blend `safe_div` returns 0 near zero and clamps to
   +-1e6. These come from real driver and file inputs.
3. **Lock ordering on buffers.** Address-ordered locks in `gimp_gegl_buffer_copy` (see
   4.11).
4. **Delayed preview invalidation.** Build the preview from finished pixels, never mid
   composite.
5. **Merge-back on preemption.** Never drop pending dirty area when a render is restarted
   (4.1).
6. **Weak references in idle callbacks.** Any timer/idle callback that captures a document,
   layer or projection must validate it still exists. cphoto's app already does this in
   places; make it a rule for new async paths.
7. **Stroke geometry.** `app/core/gimpcoords-interpolate.c`: smooth strokes with a
   Catmull-Rom spline through sample points; `gimp_coords_interpolate_bezier_at` returns
   position and velocity at t, so dynamics get speed from the same curve. Bezier segments
   subdivide adaptively until the control polygon is "straight" within a pixel precision
   (recursive de Casteljau, max depth 10), which gives many points on curves and few on
   straight moves. This directly answers LEZIONI N3 ("fixed samples miss long segments"):
   segment count scales with curvature, not only length. Port to `paint.c` stroke
   interpolation (check its current spacing logic); compare dab counts and a dense
   pressure/tilt ramp on curved input.
8. **Curve interpolation with corners.** GIMP curve points have "smooth" or "corner" type.
   Corner cuts the neighbour tangent. Needed for accurate PSD curves with corners.
9. **Symmetry as coordinate transform.** `app/core/gimpsymmetry.c` and subclasses
   (`gimpsymmetry-mirror.c`, `-tiling.c`, `-mandala.c`): a symmetry object returns a
   transform (angle, reflect, matrix) for each of N strokes, applied to the dab/paint
   buffer via `gimp_symmetry_get_operation` (a GEGL transform node). It is serialized as a
   parasite in the image. A later feature for cphoto; the design is clean: generate N
   stroke coordinates per point, render each with the same paint core. Not performance,
   but a visible feature gap.
10. **Named presets for filter dialogs.** cphoto's filter dialog already remembers its
    option values between openings (`gui_dlg_filter.c` header; fields on `App`). GIMP adds
    a "Presets:" combo (`GimpSettingsBox`, `gimpfiltertool-settings.c`) filled from recent
    settings (`gimp_settings_box_add_current`, capped by `config->filter_tool_max_recent`)
    with import/export to text files (`gimpsettings.c`, `libgimpconfig`). Cheap UX quality
    if named presets are wanted.

---

## 9. What NOT to port

- **GEGL/GLib/GObject/GTK architecture.** cphoto's value is a tiny dependency-free C
  engine. Take the dataflow ideas, not the framework. GEGL source is not even in this
  GIMP tree (external dependency).
- **GIMP's filter UI framework** (`gimp-operation-config` reflection, GObject properties).
  Replace with a plain C static table per filter kind: id, name, params with type/range/
  default/unit, halo, needs-full, blend/opacity defaults. That one table can feed the
  dialog, `.pcc` persistence, the bench script, the LLM selftest and the menu catalog.
- **XCF format itself.** cphoto has `.pcc`, which is better suited (already has pyramid,
  smart objects, PSD round-trip). Use XCF only as prior art for structs.
- **Plug-in process model** (separate processes + shared memory + PDB over pipes). cphoto
  is monolithic by design; not needed.
- **OpenCL toggle** (legacy) or GIMP's GEGL swap (cphoto spill is more advanced).
- **The C++ template metaprogramming of `gimppaintcore-loops.cc`**, unless a small
  combo-table in C gives the same fusion.
- **GIMP's global tile cache policy** (single global GEGL cache, least-recently-used by
  bytes); cphoto's spill tiers and budget rules are already richer.
- **GIMP's slow XCF open** (serial tile loop, no lazy layer decode). cphoto is ahead with
  lazy PSB and planned `.pcc` lazy load; do not copy the serial loop.

Where cphoto is ahead and should not regress to GIMP's model: GPU resident compositor,
D3D11 view path, tree cache/mip pyramid, hot layer table, PSD/PSB lazy layer loading,
bench baseline as a build gate, in-engine tracer with Chrome trace export.

---

## 10. Suggested order

Phase A - diagnostic foundation and cheap wins (no rendering behavior change):

1. `CPHOTO_LOG` domains + `help` + `CPHOTO_LOG_FILE`. (S)
2. Instance leak tracker on `pc_alloc` + test gate with injected leak. (S-M)
3. Sampled stack profiler into trace JSON + `Ctrl+Alt+Shift+P` + overhead zone. (M)
4. `--dump-config`, `CPHOTO_NO_SIMD=1` / scalar switch, crash log handler. (S-M)
5. History bytes gauge + expired counter + memory budget constants. (S)
6. Projection dirty-rect alignment grid, priority-first background refine, merge-back check. (S-M)
7. Thread priority classes (background mode on prefetch/refine workers). (S)

Phase B - measured engine speedups (each behind a `CPHOTO_*` switch with a gate):

8. Ordered parallel compression for `.pcc` save and PSB RLE save. (M)
9. Chunked, cancellable, cached filter apply (valid rects) + status progress. (M)
10. Tile-aligned chunk sizing + merge-back in `CompChunkCtrl`; area-filter larger chunks. (S)
11. Paint loop fusion for the 3 common combos; differential gate. (M-L)
12. Scaled brush-tip cache with hit/miss counters, for bitmap tips (GIMP-style lazy mip
    maps; the current procedural round tip does not need it). (S-M)
13. Histogram content cache + async compute; curve identity/NaN guards. (S)
14. Wand scanline segments + parallel by-color. (S-M)
15. Catmull-Rom + adaptive subdivision stroke interpolation. (S-M)

Phase C - architecture features:

16. Smart filter per-tile chain, per-filter mask/opacity/blend, region crop, split preview,
    typed persistence. Start with point filters, keep full-surface fallback. (L)
17. Symmetry tools (mirror/tiling/mandala) on top of the paint core. (M)
18. Filter metadata table as the single source for dialog, persistence, LLM, menu. (M)
19. Real-file import/export corpus runner with baseline results. (M)

Every Phase B item follows RULES: a count gate first (stable on any machine), then p50/p95
in the bench baseline which may only shrink, and a differential comparison against the old
path on varied data.

---

## 11. Reference map

| Topic | GIMP files read |
|---|---|
| Parallel worker, priorities, cooperative yield | `app/core/gimp-parallel.cc` |
| Async state machine, cancel, wait | `app/core/gimpasync.c`, `app/core/gimpasync.h`, `app/core/gimpcancelable.h` |
| Chunk iterator (time-sliced region slicing) | `app/core/gimpchunkiterator.c` |
| Projection buffer, invalidation, idle render, priority | `app/core/gimpprojection.c`, `app/core/gimptilehandlerprojectable.c` |
| Chunked/cached apply with progress and cancel | `app/gegl/gimp-gegl-apply-operation.c` |
| Non-destructive filter node and sync logic | `app/core/gimpdrawablefilter.c`, `app/core/gimpdrawablefilter.h` |
| Filter stack graph, reorder/toggle | `app/core/gimpfilterstack.c` |
| Filter applicator (mode/opacity/mask/affect/format/cache/crop) | `app/gegl/gimpapplicator.c` |
| Per-filter effect mask | `app/core/gimpdrawablefiltermask.c` |
| Filter tool UI hooks (split preview, presets/settings) | `app/tools/gimpfiltertool.c`, `app/tools/gimpfiltertool-settings.c` |
| Filter metadata/config generation | `app/operations/gimp-operation-config.c`, `app/operations/gimpoperationpointfilter.c` |
| Drawable filter attach/detach | `app/core/gimpdrawable-filters.c` |
| Parallel buffer loops, masks, convolve, smudge SSE2 | `app/gegl/gimp-gegl-loops.cc`, `app/gegl/gimp-gegl-loops-sse2.c` |
| Mask combine rect/ellipse | `app/gegl/gimp-gegl-mask-combine.cc` |
| Layer modes, composite modes, SIMD dispatch, safe_div | `app/operations/layer-modes/gimpoperationlayermode*.c`, `gimpoperationnormal-sse2.c`, `gimpoperationnormal-sse4.c` |
| Node graph helpers | `app/gegl/gimp-gegl-nodes.c` |
| Curves sampling and map loops | `app/core/gimpcurve.c`, `app/core/gimpcurve-map.c`, `app/operations/gimpoperationcurves.c` |
| Histogram parallel + async + duplicate + unique colors | `app/core/gimphistogram.c` |
| Undo object, region buffer, memory size | `app/core/gimpundo.c`, `app/core/gimpdrawableundo.c`, `app/core/gimpundostack.c`, `app/core/gimpimage-undo.c` |
| Presets/settings storage | `app/tools/gimpfiltertool-settings.c`, `app/core/gimpsettings.c`, `libgimpconfig/` |
| XCF save (tile table, parallel compress, levels, properties) | `app/xcf/xcf-save.c`, `app/xcf/xcf-write.c`, `app/xcf/xcf-private.h` |
| XCF load (tile seek, compression, validation) | `app/xcf/xcf-load.c`, `app/xcf/xcf-seek.c` |
| Brush mip maps | `app/core/gimpbrush-mipmap.cc`, `app/core/gimpbrush-transform.cc` |
| Paint loop fusion | `app/paint/gimppaintcore-loops.cc`, `app/paint/gimpbrushcore-loops.cc`, `app/paint/gimppaintcore.c` |
| Stroke smoothing, Bezier subdivision, velocity | `app/core/gimpcoords-interpolate.c` |
| Symmetry | `app/core/gimpsymmetry.c`, `app/core/gimpsymmetry-*.c` |
| Magic wand and line art flood | `app/core/gimppickable-contiguous-region.cc` |
| Path rasterization | `app/core/gimpscanconvert.c` |
| ID table | `app/core/gimpidtable.c` |
| Preview async generation | `app/core/gimpdrawable-preview.c` |
| Dashboard variables, XML performance log, backtraces | `app/widgets/gimpdashboard.c`, `app/core/gimpbacktrace-windows.c` |
| Log domains, debug instances | `app/gimp-log.c`, `app/gimp-debug.c` |
| Crash/signal handling | `app/signals.c` |
| Startup sanity checks | `app/sanity.c` |
| CLI switches and debug options | `app/main.c` |
| GEGL config defaults (cache, swap, threads) | `app/config/gimpgeglconfig.c`, `app/gegl/gimp-gegl.c` |
| Test harness and test home | `app/tests/tests.h`, `app/tests/tests.c`, `app/tests/gimp-app-test-utils.c` |
| Build options | `meson.build`, `meson_options.txt` |
| CI analysis/test jobs | `.gitlab-ci.yml`, `.gitlab/` |
| Performance log tools | `tools/performance-log-viewer.py`, `tools/performance-log-*.py` |
| Size of the tree | `app/`: about 2,400 files in 21 subdirectories; `app/core` 491, `app/widgets` 501, `app/tools` 234, `app/display` 182; `plug-ins/` 37 entries |

Note on GEGL and babl: both are external dependencies and are not present in this
repository. Statements about tile cache, swap internals, graph caching, and `gegl:cache`
come from how GIMP calls and configures them (`gimp-gegl.c`, `gimp-gegl-apply-operation.c`,
`gimpapplicator.c`, `gimpdashboard.c`). Before porting any assumption about GEGL behavior,
check the GEGL source for that exact behavior.
