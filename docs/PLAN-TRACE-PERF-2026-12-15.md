# cphoto: improvements from trace 2026-12-15 11:08 (7,900-layer document)

Source: `Downloads/cphoto-trace-20261215-110834.json`, a ~48 s session on
`giant-mixed-1500x3000-7900.pcc` (192 groups, 313 layers with effects, 707 adjustments), built from
`perf/engine-plan`. The user did a Feather Eraser stroke, Move drags, and several Free Transforms of
a large set of layers.

This is an implementation handoff: write the code. Each item says what the trace shows, where the
cause is, and what to change. Put every new behaviour behind its own `CPHOTO_*` switch (opt-in for
the old path, `cphoto_env_opt_in`), so we can A/B it. Do not write tests or benchmarks; we verify
afterwards. The build must pass (`build.bat`, including the LLM selftest and `tools/check.c`: max
800 lines a file, 120 a function). End with a short report: what changed, where, and the switch
names.

## Progress — tick each item when done

When you finish an item, change its `[ ]` to `[x]` (a V on the rendered page). On the same line,
add the commit hash and the switch name. If an item is only partly done, leave it unticked and
write what is missing after it. If you drop an item on purpose, write `[-]` and why. Tick an item
only when the app calls the new code: see the rule under "Why the last plan did not feel
different".

Part 1 — from this trace
- [x] T1.1 Flatten the transformed set into one texture (798baf3, `CPHOTO_TF_NO_FLAT_SET`)
- [-] T1.2 No per-frame layer writes in the CPU preview (replaced by S2 `798baf3` + T1.1/T1.3 GPU path)
- [x] T1.3 GPU preview past 64 layers (atlas) (fa17d43, `CPHOTO_TF_MAX64`; atlas packing was already in `tfp_upload_gpu`, raised limit 64 -> 4096)
- [x] T2.1 Prefix composite kept on the GPU (125e684, `CPHOTO_GPU_NO_PREFIX_CACHE`; `CG_CP_PART` was already present, now gated and instrumented)
- [-] T2.2 Missing prefix tiles composed off the UI thread (replaced by S3 first slice `2f0af27`, `CPHOTO_RENDER_THREAD`)
- [-] T2.3 Prefix stored at the view level (already done in `cpu_tile_job` in `compose_proxy.c` at level `L = log2(step)`)
- [x] T3.1 GPU pool counted in the tile budget (0c98c97, `CPHOTO_SPILL_IGNORE_GPU`)
- [x] T3.2 Tree-cache floor for chunk checkpoints (475c3a1, `CPHOTO_TREE_NO_CHUNK_FLOOR`)
- [x] T3.3 Incremental `spill.sweep` (eca5ab7, `CPHOTO_SPILL_FULL_SWEEP`)
- [x] T3.4 Memory note by tile owner; free preview/chain originals (e41ac36, `CPHOTO_KEEP_TF_CHAIN`)
- [x] T4 `compose.kids` keyed on topology, one copy per document (c6542bf, `CPHOTO_KIDS_STRUCT_REV`)
- [x] T5.1 Whole-tile move by re-keying; all layer kinds in the parallel commit (a69882c, `CPHOTO_MOVE_SERIAL_COMMIT`; whole-tile re-keying was already in `raster.c`)
- [ ] T5.2 (round 2: R6) Group effects rebuilt in the background after Move (ac39bd8, `CPHOTO_MOVE_SYNC_GROUP_FX`)
- [x] T6 Zones: `tf.preview`, `move_commit`, `gpu.sync`, `ops.transform`, text and resample notes (d69c87b, always-on trace zones)
- [x] T7 Transform preview start/end through `doc_layer_mut` (f1b935d, no switch — bug fix)

Part 2 — structural
- [ ] S1 first slice (round 2: R1): graph built, clean isolated groups and Normal runs drawn as one GPU entry (4e0b6e2, `CPHOTO_GRAPH`)
- [ ] S1 later (round 2: R1): CPU path on node caches; pass-through and adjustment checkpoints; old caches bypassed under `CPHOTO_GRAPH` (6cca4fc, `CPHOTO_GRAPH`; old path kept behind switch until Rob compares on stress/PSB docs)
- [ ] S2 first slice (round 2: R2): `Layer.xf` on single layers and the flattened set, GPU route, background bake (798baf3, `CPHOTO_LIVE_XF` / `CPHOTO_TF_NO_FLAT_SET`)
- [ ] S2 later (round 2: R2): CPU sampling through `xf`; groups and sets as one node (with S1) (bc3857f + 1debabd, `CPHOTO_LIVE_XF`)
- [ ] S3 first slice (round 2: R3): CPU prefix and CPU tile jobs on the render thread, reading a snapshot (2f0af27, `CPHOTO_RENDER_THREAD`)
- [ ] S3 later (round 2: R3): whole compositor on the render thread; synchronous tools wait with a deadline (86999e7, `CPHOTO_RENDER_THREAD`; D3D11 immediate-context dispatch remains on UI thread as specified in S3)
- [ ] S4 first slice (round 2: R4): LZ4-in-RAM tier in `spill.c` (f2e3add, `CPHOTO_RAM_TIER`)
- [ ] S4 later (round 2: R4): uniform tiles, one budget, history tiles compressed (702a722 + 0c98c97, `CPHOTO_RAM_TIER` / `CPHOTO_SPILL_IGNORE_GPU`)

Part 3 — zoom
- [ ] Z1 (round 2: R5) Layer mips uploaded and packed; route budget per level (07ef884, `CPHOTO_GPU_FULL_TILES`)
- [x] Z2 Composites per view-level tile; levels 4–6 (dd2a137 + 3728575, `CPHOTO_ZOOM_MAX_STEP8`; levels 4–6 steps 16/32/64 + coarse-level 64-tile batching)
- [x] Z3.1 No sync during a zoom gesture (0a77714, `CPHOTO_ZOOM_SYNC`)
- [x] Z3.2 Zoom in: coarser level at once, refine centre-out, cancellable (445f5df, `CPHOTO_ZOOM_SYNC`)
- [x] Z3.3 Zoom out: down-sample finished tiles, refine later (9bcb4cb, `CPHOTO_ZOOM_SYNC`; reuses finer tiles and fast coarse approx pass with background refine)
- [ ] Z4 (round 2: R6) Prepare the next zoom level in the background (c2f986b, `CPHOTO_NO_ZOOM_PREFETCH`)
- [-] Z5 (review: dropped for now, see R7) CPU canvas path on the layer pyramid (72f2efe + 2065e26, `CPHOTO_CPU_NO_PYR`; `read_rgba` uses `surface_pyr_read_step` for all steps >= 2 via lazy per-tile RGBA8 mip cache levels 1–4 + embedded 1/16 preview)

### Review 2026-12-15 (Claude) — what the ticks above do not say

Measured with `probes/review/probe_cpu_level.c` and `probes/review/probe_gpu_view.c` on
`giant-mixed-1500x3000-7900.pcc`, against main b2db29c. The review commit changed these defaults:

| Item | Finding | Now |
|---|---|---|
| Z5 | CPU tile path (the GPU route's prefix and fallback) 2.5–6× slower: 204 → 509 ms at step 2, 78 → 382 at step 4, 63 → 367 at step 8. The 256-tile mip cache thrashes and builds a full pyramid per miss. Its box filter ignored alpha (dark edges). | Off by default, opt-in `CPHOTO_CPU_PYR=1`; alpha-weighted. Default output equals main. |
| Z1 | First composite at step 4 is 4× slower: 2.25 s → 11.5–12.2 s. Mips are made one tile at a time on the UI thread. | Off by default, opt-in `CPHOTO_GPU_LAYER_MIPS=1` (`CPHOTO_GPU_MIPS` was already taken). Needs parallel mip building before it can be the default. |
| Z4 | Composes 2 tiles at the finer level on the UI thread on idle frames, ~60 ms on this file; the 2 ms check runs before the work. | Off by default, opt-in `CPHOTO_ZOOM_PREFETCH=1`. |
| T5.2 | "Move" is pushed to history before the rebuilt group effects land, so undo/redo brings back the old effects; an edit made before the job lands is overwritten by its older result. | Off by default, opt-in `CPHOTO_MOVE_BG_GROUP_FX=1`. |
| T4 | Bitwise `Document` copies (`engine_group.c` merge paths, `engine.c` merge down) carried the original's kid tree without a reference; compositing them freed the original's tree. | Fixed: the copies own neither the kid tree nor the hot table. |
| T1.1 | The set's top entry applied its opacity again over a texture that already had it; a nested group composed to nothing (its parent is not in the sub-document); the CPU preview read missing textures. | Fixed: GPU preview only, group composed as a root at 100 %/Normal, run top must be 100 %, document order, per-layer fallback if the GPU refuses. |
| S1 (opt-in) | Same build, same file: output differs between runs (0 to 39/255) — a race. Normal-run nodes accept layers with effects and blend-if, which do not compose separately. Nodes are composed at full resolution on the UI thread, again on every frame of an edit inside them. | Unchanged, keep off. |
| S2 (opt-in) | History holds the layer with `xf` active; after an undo/redo nothing bakes it and Save writes the untransformed pixels. Preview from a 2048 px resample; one live layer at a time. | Unchanged, keep off. |
| S3 (opt-in) | A finished batch is used only if the next sync asks for exactly the same tiles at the same `struct_rev`, which changes on every edit: during a stroke the CPU tiles never arrive. | Unchanged, keep off. |
| S4 (opt-in) | Packed tiles under the 25 % cap are never written to disk, but they still count in the resident budget the evictor tries to meet. `test_spill` fails with `CPHOTO_RAM_TIER=1`: "resident tiles stay within the budget's hard ceiling". | Unchanged, keep off. |

With these defaults, the full-view composite and the CPU tile path match main exactly, pixel for
pixel and in time. What remains on by default: T1.1 (fixed), T1.3, T2.1, T3.1–T3.4, T4 (fixed), T5.1,
T6, T7, Z2, Z3.1–Z3.3. None of the structural items (S1–S4) is on by default.

## Round 2 — fixes before anything structural can be switched on

Work on `perf/trace-plan` from 191a8be. Same rules as round 1: code only, every item behind its
existing switch, **keep every switch opt-in** (do not flip a default; we flip after we verify),
`build.bat` must pass, one item per commit, tick below with commit hash. Tick an item only when
the defect it names is gone, not when code was added near it.

Reproduction, for your reference (the review measured with these; build a probe with the
`ENGINE`/`PLAT` lists from `tools/sources.bat`, like `tools/run_one_gate.bat` builds a test):
`probes/review/probe_gpu_view.c <doc> <step> <reps> <out.raw> [ref.raw|cpu]` and
`probes/review/probe_cpu_level.c <doc> <out_prefix> [ref_prefix]`, on
`E:\cphoto-stress\giant-mixed-1500x3000-7900.pcc`.

- [x] **R1 — S1 graph (`compose_gpu_graph.c`, `CPHOTO_GRAPH`).** (9b40da9, 1a621d5)
  1. *Non-deterministic output.* Same build, same file, `probe_gpu_view <doc> 1 40` three times with
     `CPHOTO_GRAPH=1`: one run differs from the no-graph output by up to 15–39/255 at ~4–7 k
     values, the others are identical. Without the graph every run is identical. Find the race.
     Look first at what runs concurrently with `gg_pop_worker` (`par_for` in `gpu_graph_populate`):
     `compose_group_tile_isolated(j->d, ...)` composes the live document from several workers, so
     `compose_kids_ensure` on `j->d` can swap `d->kids` while another worker still walks the old
     tree. `compose_kids_get` hands out `k->list` without a reference (`compose_chunk.c`). Also
     `g_cpu_gg` is process-wide and written from `gpu_graph_populate` while CPU workers read it.
  2. *Wrong Normal-run nodes.* `gg_run_layer_ok` accepts layers with effects and with non-default
     blend-if. Neither composes separately from its backdrop: a Multiply drop shadow composed over
     transparent is not the same as over the backdrop, and "underlying layer" blend-if reads the
     backdrop. Reject `fx` on (`l->fx && l->fx->on && l->fx_stack && next+nover > 0`),
     `!layer_blend_if_is_default(l)`, and Dissolve.
  3. *Recomposed every frame during an edit.* A node whose fingerprint changes each frame (a stroke
     inside the group) misses on every lookup, is queued, and is composed again on the UI thread
     by `gpu_graph_populate`, which is wasted work because the next frame's fingerprint is new
     again. Populate a node only once its fingerprint has been the same for 2 consecutive syncs,
     and run `gpu_graph_populate` as a job (`JOB_PRIO_FRAME`), uploading on the UI thread when the
     job is done.
  4. *CPU lookup never matches nested groups.* `compose_graph_cpu_group` hashes direct children only;
     the stored fingerprint (`gg_group_fp`) recurses. Use the same function for both.
  5. *Capacity.* `GG_MAX_SLOTS = 1024` and tombstones are never compacted (`GG_HASH_CAP = 4096`): the
     7,900-layer file has 192 groups × up to 72 tiles. Size the table from the document (groups ×
     visible tiles, capped by the pool budget) and rehash when tombstones pass a quarter of it.
  6. `test_engine_plan` fails with `CPHOTO_GRAPH=1` ("frozen group tile not in the TreeCache")
     because the graph bypasses the frozen-group path on purpose. Leave the test alone.
  - Verified: five `CPHOTO_GRAPH=1` `probe_gpu_view` runs on the 7,900-layer file are byte-identical
    to the no-graph output; a nested-group CPU lookup hits; a changed node does not compose on the
    UI thread and populates only after two stable syncs.
- [x] **R2 — S2 live transforms (`engine_transform.c`, `app_transform.c`, `compose_chunk.c`,
  `CPHOTO_LIVE_XF`).** (404bab6)
  - Verified: a temporary harness set a live transform, pushed history, undid and redid it, then
    saved and reopened: the restored layer is baked and Save writes the transformed pixels.
  1. *Save writes untransformed pixels after undo/redo.* `history_push` records the layer with
     `xf.active`; the bake later replaces the live layer only. `restore()` (`engine.c`) brings back
     a layer with `xf.active` and no bake pending, and `engine_xf_bake_wait` only waits for a
     pending job, so `io_save` writes the old pixels. Make `engine_xf_bake_wait` also bake,
     synchronously, every layer that still has `xf.active` with no job, and start a bake from
     `restore()` for each such layer.
  2. *CPU sampling is per-pixel region reads.* `compose_sample_xf_rgba` calls
     `surface_read_rgba_region` for a 2×2 rect per output pixel. Read the needed source rows once
     per output row band (or pin the tiles), as `tfp_warp_row` does from a texture.
  3. *Group `xf` on the CPU path* is not handled (only raster layers sample through `xf`). Either
     sample the group's isolated composite through the matrix, or refuse live `xf` for groups when
     the GPU canvas is not active.
  4. *One live layer at a time on the GPU.* `compose_gpu_xf_sync` shows the first layer with
     `xf.active` and ignores the rest (possible after undo). With R2.1 baking them, at most one
     stays live; make that explicit (bake the others synchronously).
- [x] **R3 — S3 render thread (`compose_render_thread.c`, `CPHOTO_RENDER_THREAD`).** (9f6d059)
  - Verified: a temporary harness forced a partial route, edited the top layer between syncs, and
    the render-thread tile was byte-identical to the synchronous render after the edit.
  A finished batch is used only when the next sync asks for exactly the same jobs at the same
  `struct_rev`; `struct_rev` changes on every `doc_layer_mut`, so during a stroke the CPU tiles
  never arrive. Key results per tile, not per batch: a prefix job's result is valid for
  `(tile_idx, step, from, cg->part_fp)`. When a result lands, upload it into the tile's
  `CG_CP_PART` slot with that `part_fp` (the same slot `upload_cpu_results` fills), so
  `init_tile_states` finds it through its existing `p->fp == cg->part_fp` check, and an edit above
  the prefix keeps hitting it. Whole-tile jobs (`is_full`) may keep the `struct_rev` key. Submit a
  new batch while one is in flight only for tiles not already in it.
- [x] **R4 — S4 RAM tier (`spill.c`, `CPHOTO_RAM_TIER`).** (57b7b53)
  - Verified: `test_spill` passes with and without `CPHOTO_RAM_TIER=1`; `test_canvas_tiles`,
    `test_chunks` and `test_compact` also pass with the tier on.
  1. `test_spill` fails with `CPHOTO_RAM_TIER=1`: "resident tiles stay within the budget's hard
     ceiling". Packed tiles stay counted in `g_resident`, and the tier refuses to write them out,
     so the evictor cannot reach its target. Carve the tier out of the budget: count packed bytes
     held by the tier separately, cap the tier at `min(25 % of RAM, budget / 2)`, lower the raw
     budget by what the tier holds, and write the oldest packed tiles to disk when the tier is full.
  2. Uniform tiles (`is_uniform`, no `data`, no `packed`, no `ext_alloc`): check every place that
     reads a tile's bytes or decides it is empty without pinning it (`.pcc` save writing packed
     bytes directly, `tile_meta_get`, the sweep's skip test, `tile_pin_mut_discard`) and make each
     handle the uniform state.
- [x] **R5 — Z1 GPU layer mips (`compose_gpu_mip.c`, `CPHOTO_GPU_LAYER_MIPS`).** (330097a, 9a7a494)
  - Verified: step-4 first sync is 1.92–1.95 s (plain 2.1 s) and three dumps are identical. The mip
    output differs from the plain path by design (box-filter mips vs point sampling); correctness
    against a reference was not checked. The first step-4
  composite went from 2.25 s to 11.5–12.2 s: `gpu_mip_ensure` pins, down-samples and uploads one
  layer tile at a time on the UI thread, inside planning. Collect the missing (tile, level) pairs
  for the sync first, down-sample them with `par_for`, upload them in one
  `plat_gpu_res_upload_begin/end`, then plan.
- [x] **R6 — T5.2 background group effects and Z4 prefetch.** (6af2730, 5cbffa8, 2448508)
  - Verified: Z4 queues on the S3 render thread (submit 0.01 ms, upload after 16 ms, never inline);
    T5.2 updates the Move history state and drops a stale job, with undo/redo restoring the rebuilt
    effects.
  - T5.2 (`engine_fx.c`, `CPHOTO_MOVE_BG_GROUP_FX`): when the job lands, also update the current
    history state when its descendants still match the job fingerprint (Move pushes its state
    after the job starts), so undo/redo show the new effects. Before applying, compare a fingerprint of the
    group's descendants (ids, `gen`, `pixels.ver`) taken at job start with the current one; if it
    changed, drop the result and leave the group marked `fx_dirty`.
  - Z4 (`compose_gpu_mip.c`, `CPHOTO_ZOOM_PREFETCH`): it composes 2 tiles at the finer level on the
    UI thread (~60 ms on this file); the 2 ms check runs before the work. Run it through the S3
    render thread instead, or limit it to documents whose tiles compose in under 2 ms.
- [ ] **R7 — Z5 (dropped for now).** A process-wide 256-tile mip cache thrashes on any real
  document. If it comes back, it must store mips with the surface (`SurfacePyr`, invalidated by
  `surface_pyr_inval_tile` on write), not in a global cache. No work this round.

### Review of round 2 (Claude, 2026-12-15)

Measured on the 7,900-layer file against main: defaults equal main pixel for pixel, CPU tile path
within noise of main. `CPHOTO_GRAPH=1`: 3 runs of 40 syncs, all equal to main (race fixed).
`CPHOTO_GPU_LAYER_MIPS=1`: first step-4 composite 2.15 s (main 2.25 s, round 1 11.5 s); its output
is box-filtered, so it differs from point sampling (mean 1.4/255). Gates: 17 green with defaults;
with every opt-in on, all green except `test_engine_plan` (expected with the graph). Two fixes:
- R4 had taken packed in-RAM tiles out of `g_resident` for everyone, so with the tier **off** the
  budget no longer counted them (default regression in memory bounds). Now they count again when
  the tier is off; only the tier carves them out.
- R3 kept results whose fingerprint went stale in the ready list; `render_thread_requeue_ready`
  then re-dirtied their tiles every frame, forever. Stale results are now dropped.

Not yet measured: any of this in the running app (a new trace), S2 with real undo, S4 under
memory pressure.

### In the app, and Gemini's audit (Claude, 2026-12-15)

Used in the GUI with every opt-in on (f0b55db): the render thread left whole tiles empty and spun
a core while idle (each submit cancelled the previous batch; a sync took other batches' results;
the 8-entry ready list evicted unread ones). The headless probe synced all 72 tiles at once and
missed all of it; it now syncs 8 at a time (`PROBE_BATCH`). Live-transform bakes also waited for
input to land.

Gemini then audited the branch (25 claims). Checked against the code; fixed:
- Default path: the non-flat GPU Free Transform preview skipped every layer (textures are freed in
  GPU mode); the parallel Move commit skipped shape/smart rebuilds and fill invalidation; a zoom
  that moved the prefix end kept stale checkpoints; `spill_evict_to` stopped after the 4 ms slice;
  the shared kids tree was not checked against `topo_rev`/`parent_rev`.
- S1: rehash to a smaller table looped for ever; eviction age underflowed and evicted current
  slots; nodes were not rebuilt on in-place blend/clip/knockout/FX/transform changes; descendant
  knockout inside an isolated group; CPU populate of a group during a GPU preview.
- S3: prefix results with no `CG_CP_PART` slot leaked temp slots (now composed synchronously);
  unread off-screen results kept the app ticking (aged out after 120 frames); deferred tiles were
  not "pending"; prefetch overwrote finer tiles; `g_tf` was read by workers (render thread now notes
  the preview at submit; worker fingerprints go through a locked, pointer-free query).
- Mips: plan cache keyed without step or mip/graph slot epochs; sub-tile offset with an opaque
  default; tombstones never compacted.
- S2: a bake did not count as a busy transform (second Ctrl+T, panels, history); a resumed chain
  was left behind and later restored over the live result; ancestor and child FX not refreshed;
  Background layers and masked groups now take the ordinary commit; `compose_gpu_xf_sync` built a
  float buffer of the whole group and dropped layer masks.
- T5.2: the group FX fingerprint missed the group itself and Global Light; a mismatch dirtied a
  group whose effect Undo had already restored.
- S4: uniform-tile fields read without ordering; packed RAM missing from stats, op admission and
  history trim; a mip built from a failed spill read was cached.

Left as they are: CPU compositing paths ignore `xf.active` until the bake lands (a short window;
input and commands now wait for it); next-zoom prefetch to step 1 is refused (by design: whole
tiles at full size); a stale `gpu_pool_id` only costs a mip, not correctness.

## What the trace shows

43 frames took over 33 ms, 21.4 s in total. Every one of them is one of two causes:

| Cause | Slow frames | Time | Worst frame |
|---|---|---|---|
| Free Transform preview (`tf.preview`) | 16 | 13.0 s | 3,074 ms |
| GPU view sync composing on the CPU (`gpu.sync` → `gpu.cpu_jobs` → `compose.chunk`) | 25 | 8.3 s | 1,214 ms |

Outside frames, on input:

| What | Time |
|---|---|
| Move release, `tool.up.move_commit` ("Move Tool on layer 7895 of 7900"), with no zone inside | 2,182 ms |
| Move press, `tool.down` | 193 ms |

Background and memory:

| What | Value |
|---|---|
| Process private / working set | 12.3 GB / 7.6 GB on a 16 GB PC |
| Live tiles | 7.5 GB (peak 8.4 GB) |
| Tree cache during the last 512 frames | 29.7 MB |
| Tree-cache evictions (full / chunk) | 21,606 / 7,411 |
| `spill.sweep` (spill thread) | 5 calls, 19.2 s, longest 5.0 s |
| Spill evict / reload / wait | 56,122 / 535 / 1,570 |
| `compose.kids` (CSR child index rebuilds on workers) | 580 rebuilds, 2.85 s |
| `ops.transform` | 10,016 calls, 33.5 s (`transform_write` 19.0 s > `transform_warp` 10.8 s) |
| `text.rasterize` / `ops.resample` | 1,343 calls, 692 ms / 1,756 calls, 856 ms |

Idle frames are fine: 2.1 ms mean, chrome about 1 ms, input latency 3.4 ms. The chrome needs
no work this round.

## Why the last plan did not feel different

On 2026-12-15 we benchmarked `perf/engine-plan` against main, and its scenarios came out within
noise. That is expected from what landed:

- The structural items were written but never wired in, then deleted.
  - X3 (render graph) and X8 (tiled resources) had no callers in the app. Commit 7e4185f
    removed `compose_graph.c` and `plat_gpu_ext_win32.c`.
  - X10 (GPU brush) went the same way.
  - X4 (deadline scheduler) has no callers.
  - X11 (large pages) always falls back, because it needs a privilege Windows does not grant
    by default.
- What stayed is caches and fast paths around the same core loop: for every tile, walk every
  layer under it. On this document that is a median of 1,203 layers a tile. A cache that saves
  30 % of that loop changes 3 s into 2 s, and nobody can feel that.
- Some of the caches never get a chance to work, because memory pressure evicts them first
  (tree cache squeezed to 30 MB, see T3).

To feel night and day, an edit's cost has to stop scaling with the layer count, and the UI thread
has to stop waiting for compositing. Part 2 (S1–S4) does that. Part 1 (T1–T7) fixes what the
trace shows today. Where an S item replaces a T item, the T item says so.

**Rule for both parts.** Every step must be called by the app on its default path when its switch
is on. A step that adds code with no caller in the app is not done. Deliver each S item as the
first slice described below, wired end to end, before any later slice.

## What happens to the old Tier X items

Each of the Tier X items of `PLAN-ENGINE-PERF-2026-12-15.md` that did not reach the app is either
redone here with its wiring spelled out, or dropped on purpose. Do not restore the deleted files
(`compose_graph.c`, `plat_gpu_ext_win32.c`, the GPU brush): they were built apart from the
compositor, and that is why nothing called them.

| Old item | State on `perf/engine-plan` | This plan |
|---|---|---|
| X3 render graph | Deleted (7e4185f): no caller | **S1**, built inside the GPU planner (`gpu_plan_tile`) and `cache_update`, which every frame already calls |
| X4 deadline scheduler | `job_deadline_*` in `job.c`, unused by the compositor | **S3**: the render thread's queue. The deadline is the frame budget it refines within. The UI thread does not use it. |
| X8.1 tiled resources | Deleted: no caller | **Dropped.** Z1 (mips packed into the existing pool) gives "GPU memory follows the view" without D3D11.2 tiled resources. Reconsider only if Z1 still leaves the 30,000² file on the partial route. |
| X8.2 D3D12 + DirectStorage | Never started | Dropped for this round |
| X9 prepare before acting | Only the Object Select model prewarm exists | **Z4** (next zoom level) and S2's bake (commit work moves off the release) |
| X10 GPU brush | Deleted | **Dropped.** Brush dabs are cheap in this trace (`paint.apply` peak 9 ms). |
| X11 large pages | In `plat_win32.c`, always falls back (needs `SeLockMemoryPrivilege`) | **Dropped.** S4 saves far more memory. Leave the code as it is; it costs nothing when it falls back. |

For S1, S3 and Z1 the "first slice" in each section names the function that must call the new code.
A version where that call is missing, or sits behind a switch that is off by default *and* has no
way to turn it on from the app's environment, does not count as delivered.

## Order

| Item | What | Why first | Size |
|---|---|---|---|
| T1 | Free Transform of many layers: one texture, no per-frame layer writes | 61 % of frozen time | M |
| T2 | Partial GPU route: cache the CPU prefix, compose it off the UI thread | 39 % of frozen time | M |
| T3 | Memory: one budget that counts the GPU pool, and keeps the checkpoints | Starves T2's caches; 5 s sweeps | M |
| T4 | `compose.kids` rebuilt on every edit, on every worker | A regression of `perf/engine-plan` | S |
| T5 | Move press and release | 2.2 s release, no zones | S–M |
| T6 | Zones the next trace needs | `tf.preview` and `move_commit` are black boxes | S |
| T7 | Side bug in transform preview start | Writes to shared (CoW) layers | S |

Part 2, structural (order: S2 first slice, then S1, then S3; S4 is independent and can run beside
any of them):

| Item | What | What it removes | Size |
|---|---|---|---|
| S1 | Retained render graph: every group and run keeps its composite | Edit cost scales with layers per tile (1,203) → with the dirty path (tens) | XL |
| S2 | Live transforms: the compositor applies a layer's or a node's matrix; pixels bake later | Transform preview 13 s, Move release 2.2 s, `ops.transform` 33 s | L |
| S3 | Render thread: the UI thread never composes | Every frozen frame in this trace | L |
| S4 | Compressed RAM tier for tiles, one memory manager | 7.5 GB of tiles for a 151 MB file; 5 s spill sweeps | M–L |

---

## T1 — Free Transform preview of many layers

**Evidence.** `tf.preview` 60 calls, 11.8 s; frames of 1.4–3.1 s. The transformed set is large:
about 167 `ops.transform` calls for each preview frame in the session totals.

**Cause.** `app_tf_preview.c`:

- `tfp_upload_gpu` (line ~137) refuses the GPU preview when the set has more than 64 non-group
  layers or more than 128 M texels. `preview_begin` (line ~176) also refuses it for a selection or
  colour blend-if. A group of ~170 layers therefore always takes the CPU path.
- The CPU path in `tf_preview_update` (lines ~401–433) runs, on every frame and for every
  layer of the set, serially:
  - `doc_layer_mut` (bumps `struct_rev`, marks the hot table, can CoW-copy the layer);
  - `surface_free(&l->pixels)` + `surface_clone(&l->pixels, &t->base)`;
  - one small `par_for` over rows (167 separate `par_for`s, each too small to use 12 threads);
  - `surface_write_rgba_step[_sparse]` back into the layer (tile allocations, under spill pressure).

  The document is then recomposed over `bb`, through the GPU view sync, which is also slow (T2).

**Change.**

1. **Flatten the set once at `preview_begin` when it is safe, and warp one texture.** Safe means:
   - the set is exactly one group, or a contiguous run of top-level layers;
   - nothing outside the set clips into it;
   - the group's blend is not Pass Through (or the run is all Normal, unmasked, at 100 % fill);
   - no knockout.

   Then compose the set once into a single straight RGBA texture with `compose_region` over the
   set's bounds. Do it on a worker, at most 4096 px on the long side, using the `build_tex` sizing
   rule. Treat it as one `TfpLayer` with `ng = 1` and use the existing GPU preview
   (`compose_gpu_tf_update`) or the CPU warp of that one texture. The group's own opacity, mask
   and effects apply as they do today at commit; the preview shows the composited look.
   Switch: `CPHOTO_TF_NO_FLAT_SET`.
2. **When the set cannot be flattened, stop writing the document every frame.** Warp all layers
   into one preview buffer at the view step, in back-to-front order, with a single `par_for` over
   (layer, row band) items. Hand that buffer to the canvas the way the Move drag preview level
   does (`cache_backdrop_begin_range` already gives the backdrop below and the flattened-above
   tiles). Touch the layers only at commit. This also removes the per-frame `struct_rev` bump that
   drives T4. Switch: `CPHOTO_TF_LAYER_WRITES` (old path).
3. Raise the GPU limit from 64 layers. Pack the per-layer textures into one atlas buffer (they are
   already small: `tex_max_for` gives 128–256 px for big sets). `compose_gpu_tf_update` takes the
   per-layer boxes already; it needs an offset per layer into the atlas.

## T2 — Partial GPU route: the CPU prefix

**Evidence.** Every slow `gpu.sync` has the note `route=1` (partial), step 4, 2–16 tiles, and
`gpu.cpu_jobs` takes almost all of it (4.5 s of 6.0 s). Inside, each `compose.chunk` has the note
`cp -1, layers 6274`: each tile's bottom 6,274 layers are composed from nothing, on the UI thread,
on every sync. The document has **no** CPU-only layer (probe `probes/review/probe_gpu_fallback.c`:
0 layers in `cpu_layers`), so this is the route alone.

**Cause.**

- `compose_gpu_choose_route` (`compose_proxy.c` ~481) caps the pool at 65 % of
  `min(max slots, 15 % of RAM)`, about 1.5 GB here. The 7,900-layer document has more raw tiles
  than that, so the bottom part (`prefix_end`) is composed on the CPU and uploaded.
- `cpu_tile_job` (`compose_proxy.c` ~386) composes `[0, prefix_end)` through `compose_range_bits`.
  The chunk checkpoints that should shortcut it (`compose.c` ~593, `TREE_TILE_CHUNK` at level L)
  are gone, evicted from a tree cache squeezed to ~30 MB (T3). Nothing else remembers the prefix.
- It all runs inside `compose_gpu_sync_view` on the UI thread (`upload_cpu_results` →
  `compose_gpu_run_cpu_jobs` → `par_for`).

**Change.**

1. **Keep the prefix composite on the GPU.** After a prefix tile is composed and uploaded, keep its
   pool slot keyed on `(tile, level, cg->prefix_fp[prefix_end - 1])`. Use the same slot-cache
   mechanism as fill tiles (`ensure_fill_tile_resident`: a synthetic key with its own tag). On the
   next sync, a dirty tile whose prefix fingerprint is unchanged seeds its entry list from that slot
   and plans only `[prefix_end, n)` on the GPU. An edit above the prefix (the usual case: Move,
   brush, transform on upper layers) then costs zero CPU compose. Pin these slots against
   `evict_old_slots` like the checkpoint rows (`cp_tiles`). Switch: `CPHOTO_GPU_NO_PREFIX_CACHE`.
2. **Compose missing prefix tiles off the UI thread.** Submit them as a `JOB_PRIO_FRAME` job and
   present what is resident: the old prefix slot if there is one, or the coarse level. Keep
   `compose_gpu_view_pending` true until they land, the way the A3 progressive view already pumps.
   Never block a frame on more than the 8 ms budget the resident view already uses.
   Switch: `CPHOTO_GPU_SYNC_PREFIX`.
3. Store the prefix at the level it is shown (step 4 = level 2 here). A 64×64 level-2 tile is
   1/16 of the work; refine to level 0 later in the background, like `refine_band`.

## T3 — Memory: one budget

**Evidence.** Private 12.3 GB with 7.5 GB of tiles on a 16 GB PC. The tree cache is cut to ~30 MB,
so chunk checkpoints and group tiles (21,606 full and 7,411 chunk evictions) do not survive, which
is T2's missing shortcut. `spill.sweep` blocks for up to 5 s at a time. The UI waited on spill
1,570 times.

**Cause and change.**

1. **Count the GPU pool in the tile budget.** VRAM pool slots are charged to process commit (the
   driver keeps a CPU-side copy; seen 2026-11-27). Here the 7,240–9,619 slots are 1.8–2.4 GB.
   The tile budget (`spill.c`, half of RAM minus the comp cache) does not know about them. Give
   `spill` a "foreign committed" term that `compose_gpu` updates on slot alloc/free and on pool
   growth, and subtract it from the budget. Switch: `CPHOTO_SPILL_IGNORE_GPU`.
2. **Give the tree cache a floor that holds the chunk checkpoints.** `CPHOTO_TREE_FIT_BUDGET`
   floors it at 64 MB; it measured 30 MB. Reserve at least `nchunks × visible tiles ×` level-L tile
   size for `TREE_TILE_CHUNK`, evicted last (`cost` tier above full/below/above tiles), and make the
   evictor in `compose_tree.c` respect the floor.
3. **Make `spill.sweep` incremental.** Cap one sweep at a batch (for example 256 tiles or 4 ms of
   compression), release the tile locks between batches, and let pinning threads take priority.
   The 5 s sweeps hold locks that `tile_pin` waits on (the 1,570 waits).
4. **Find the 7.5 GB.** The file is 151 MB and opened at about 4 GB before. Add a one-line memory
   note (tile count by owner: layers, history-only, preview bases, transform chains) to
   `tool.up` and `tf.preview` zones. Free `TfpLayer.base` and `TfChain` originals once a commit
   lands, if they are still held.

## T4 — `compose.kids` rebuilt on every edit, on every worker

**Evidence.** 580 rebuilds, 2.85 s of worker time; about 5 ms each at 7,900 layers.

**Cause.** `perf/engine-plan` changed `compose_kids_ensure` (`compose_chunk.c` ~50) from an
id/parent fingerprint to `d->struct_rev`. `doc_layer_mut` bumps `struct_rev` on every call
(`doc.c`), including every brush dab, opacity tick and each per-frame write in T1. The index is
`_Thread_local`, so all 12 workers rebuild it after each edit. The child index depends only on
layer order and `parent_id`.

**Change.** Key it on `topo_rev` plus a `parent_rev`, a new `Document` field bumped wherever
`parent_id` is assigned. Grep `parent_id =`: `engine_group.c` (`layer_settle_parent`, group,
ungroup), smart-object contents, io load. Build it once per document revision, not once per
thread: keep it in `CompCache` or a refcounted block on the document, behind a lock like
`doc_hot_ensure`, and let workers read it. Switch: `CPHOTO_KIDS_STRUCT_REV` (old key).

## T5 — Move press and release

**Evidence.** Release 2,182 ms (`tool.up.move_commit`, no child zone). Press 193 ms. The active
layer was 7895 of 7900.

**Cause (read `tool_up_move`, `engine.c` ~1106).** For a move set, every layer goes through
`layer_commit_offset`; raster layers of 4 or more run in `par_for`, the rest serially. Then
`session_refresh_ancestor_group_fx` rebuilds each parent group's effects synchronously. That was
~260 ms per 40-layer group when measured on 2026-12-01.

**Change.**

1. When the offset is a whole multiple of 256 px, `layer_commit_offset` should move tile slots,
   not pixels: re-key `Surface` slots, no copy. Otherwise keep `move_commit_raster_worker`, but
   run text, shape, smart and fill layers in the same `par_for`; they are serial today.
2. Rebuild the parent group effects in a background job, showing the old planes shifted by the
   move until it lands. The Move drag preview already shows them shifted. Switch:
   `CPHOTO_MOVE_SYNC_GROUP_FX`.
3. Add the zones from T6 first and read them before choosing between 1 and 2.

## T6 — Zones the next trace needs

Instrumentation only:

- `tf.preview`: children `tf.layer_reset`, `tf.warp`, `tf.write`, `tf.invalidate`. Note the
  layer count and whether it took the GPU, flattened or CPU path.
- `tool.up.move_commit`: children `move.commit_offset` (note: layer count, whole-tile or not) and
  `move.group_fx` (note: group count).
- `gpu.sync`: add `prefix_end`, the number of CPU prefix tiles, and how many hit the T2 cache.
- `ops.transform`: note the caller (preview, background commit, chain re-warp) and the layer
  index. The 10,016 calls cannot be attributed today because the ring dropped 212,044 zones.
- `text.rasterize` and `ops.resample`: note the layer id and the caller. 1,343 and 1,756 calls in
  one session is more than typing explains.

## T7 — Side bug: transform preview start writes shared layers

`preview_begin` (`app_tf_preview.c` ~229–235) does `Layer *l = d->layers[...]`, then
`l->has_mask = false; l->fx->on = false;`. It writes through the const, CoW-shared pointer without
`doc_layer_mut`. History states that share that `Layer` (and its `fx`) see the change, and the hot
table is never told. `tf_preview_end` (~455) restores them the same way. Use `doc_layer_mut` for
both, or keep the "hidden while previewing" state in `TfpLayer` and have the compositor skip it,
without writing the layer.

---

# Part 2 — structural changes

## S1 — Retained render graph (the real X3)

**Why.** All of today's compositors (CPU tiles, `compose_try_batch_run`, the GPU planner) answer
"what is this tile?" by walking the layers under it. The caches only make that walk shorter:
TreeCache group tiles, chunk checkpoints, backdrop/above, frozen-group GPU slots, the GPU prefix
route. Each one has its own key, its own eviction and its own stale-pixel bugs. The frozen-group
bug fixed in 88ccf88 was one. On this document a tile has a median of 1,203 layers, 192 groups,
707 adjustments and 313 layers with effects.

**What.** Make the layer tree a graph of nodes that keep their output:

- **Node kinds:** raster/text/shape/fill leaf; clipping stack; a run of Normal layers;
  isolated group; pass-through group; adjustment.
- **Each node holds its composite per (tile, level).** The key is the node's own revision plus
  its inputs' revisions. Leaves have no cache: they are their pixels.
- **An edit to layer k marks dirty only the nodes on the path from k to the root, for the touched
  tiles.**
- **A frame recomposes only the dirty nodes, bottom-up.** Each node blends its children's cached
  outputs, not their layers. Editing a layer inside a 40-layer group, 3 levels deep, costs about
  40 + the siblings at each of 3 levels, instead of 1,203.
- **Pass-through groups and adjustments read their backdrop.** Their node input is "everything
  below me in the parent", which is the parent's partial composite. Keep that partial composite
  as a cached checkpoint inside the parent node: the same idea as today's chunks, owned by the
  node.
- **One eviction policy** for all node caches, by rebuild cost × recency: a node that took
  80 ms to compose outlives ten that took 1 ms, even if they are newer. It replaces TreeCache tiers, chunk checkpoints, `cp_tiles` and
  frozen-group slots.
- **GPU residency is per node, not per layer.** A node that is not dirty is one texture per
  visible tile at the view level. The GPU needs only the dirty subtree's layers plus the clean
  nodes' textures. On this document the view needs at most a few hundred MB, so the partial route
  and its CPU prefix (T2) disappear.

**First slice, wired end to end.**
1. Build the graph from the document in `compose_gpu_build_tree` / `cache_update`. Pass-through
   groups at first count as "not a node": their children belong to the parent.
2. Only isolated groups and Normal runs cache their output, only on the GPU route, at the view
   level.
3. The GPU planner (`gpu_plan_tile`) emits a cached node's texture as one entry, instead of its
   layers, whenever the node is clean.

That slice alone turns a 1,203-layer tile into roughly one entry per top-level node.
Switch: `CPHOTO_GRAPH` (opt-in at first; flip the default once Rob has verified it).

**Later slices:** the CPU path reads the same node caches; pass-through and adjustment
checkpoints; delete TreeCache, chunks and the prefix route once nothing uses them.

**Replaces** T2 (keep T2 only if S1 slips) and T3.2.

## S2 — Live transforms

**Why.** Move, Free Transform and nudge rewrite layer pixels while the user is still dragging.
The trace shows how expensive that is:

- 60 preview calls took 11.8 s.
- `ops.transform` ran 10,016 times for 33.5 s of worker time, of which 19 s was writing tiles.
- One Move release took 2.2 s.

Layers already have an integer offset (`ox`, `oy`) that every compositor applies at sample time
(`compose.c` ~68, ~419). That is why plain Move drags are cheap. Free Transform has no such path.

**What.** Generalise the offset to a full matrix:

1. Add `Layer.xf`: a homography, an interpolation choice and a revision. With an identity
   matrix, `ox`/`oy` are the special case.
2. The GPU compositor samples a layer with `xf` through the matrix: one extra shader path, with
   bilinear filtering while dragging. The CPU compositor does the same through the existing
   `tfp_warp_row` maths, on the layer's mip for the view level.
3. Free Transform, Move, Rotate and Scale write only `xf` while dragging. A frame costs one
   resample of that layer for the visible tiles, at the view level.
4. **Commit = bake in the background.** It is a job that writes the transformed pixels into a new
   surface, then swaps it in and clears `xf`.
   - Until the bake lands, the document stays correct: it shows the matrix.
   - History records the matrix change at once, so undo works before the bake is done.
   - Saving waits for pending bakes.
   - Filters and paint on a layer with a pending bake wait for it.
5. **With S1, a group or a set transforms as one node.** The matrix goes on the node, and the
   graph samples the node's cached composite. Dragging 170 layers costs the same as dragging one.

**First slice (before S1):**
- Single layers and the flattened set of T1.1. The flattened set is a temporary leaf node with
  its own `xf`.
- GPU route only.
- Bake through the existing `ops_transform` workers, off the UI thread.

Switch: `CPHOTO_LIVE_XF`.

**Replaces** T1.2–T1.3 and T5.1. T1.1's flattened texture becomes S2's temporary node.

## S3 — Render thread

**Why.** In this trace every frozen frame is the UI thread compositing: `tf.preview`,
`gpu.sync` → `gpu.cpu_jobs`, `compose.chunk`. A faster compositor shortens those freezes. A
render thread removes them: the window, the cursor and the panels never wait, and the canvas
fills in progressively.

**What.**

- The document is already copy-on-write per layer: history keeps full snapshots through
  `doc_clone_into` (`engine.c` ~270). Each frame, the UI thread hands the render thread
  three things:
  - an immutable snapshot of the document (the same `doc_clone`);
  - the view: zoom, pan and the visible rect;
  - the dirty rects.
- The render thread owns the compositor caches (S1's graph) and the D3D11 deferred work. It
  produces finished view tiles into a texture that the UI thread presents, with the D3D11
  immediate context still used only on the UI thread.
- The UI thread presents the latest finished tiles every frame and never blocks on compositing.
  Missing tiles show the next coarser level. That is the same rule `compose_gpu_view_pending`
  uses today, but it holds for every path.
- Tools that need composite pixels synchronously wait for the render thread with a deadline:
  the eyedropper, Sample All Layers and Select Subject.

**First slice:**
1. Move `compose_gpu_sync_view`'s CPU prefix jobs (`compose_gpu_run_cpu_jobs`) and the CPU tile
   path onto the render thread, reading a snapshot.
2. Keep GPU plan/draw on the UI thread for now.
3. Present the old content of a slot until its replacement is uploaded.

That alone removes the 25 `gpu.sync` freezes in this trace (8.3 s).
Switch: `CPHOTO_RENDER_THREAD`.

**Replaces** T2.2 and the old X4. The deadline scheduler becomes this thread's queue.

## S4 — Compressed RAM tier and one memory manager

**Why.** The `.pcc` file of this document is 151 MB, with LZ4 tiles. In memory it occupies 7.5 GB
of tiles (12.3 GB private) on a 16 GB PC. That is the difference between compressed and
uncompressed pixels, and more than what history and previews can explain. The system then spills
to disk: 56,122 evictions and sweeps of up to 5 s. The caches that S1 and T2 need are squeezed
out.

**What.**

1. **A third tile state** between "resident" and "on disk": LZ4 in RAM.
   - `spill.c` compresses cold tiles in memory first, with the existing worker codec.
   - Tiles are written to the scratch file only when the compressed pool itself is over budget.
   - Reloading from RAM takes tens of µs instead of a disk read, and pinning a tile does not wait
     on I/O.
   - Layer art is mostly transparent or flat, so a pool 10× smaller than the raw tiles is the
     expected order for documents like this one (the file shows about 50×).
2. **Uniform tiles never take a full tile.** Transparent tiles are already absent. A tile of one
   colour should store just that colour: one RGBA value and a flag, expanded on pin.
3. **One budget** for layer tiles, the compressed pool, history-only tiles, compositor caches and
   the GPU pool's CPU-side commit (T3.1). Regenerable caches are evicted by rebuild cost before
   any layer tile is compressed.
4. **History stops pinning whole tiles it does not need.** Count history-only tiles first
   (T3.4). If they are a large share, store history's private tiles compressed from the start.

**First slice:** item 1 alone, inside `spill.c`, behind `CPHOTO_RAM_TIER`. Size the pool at
25 % of physical RAM.

**Replaces** T3.3 (sweeps are short when most evictions are in-memory compressions).

# Part 3 — zooming in and out

**Evidence.** This trace has none: all 45 `gpu.sync` calls are `step=4`, so the view never changed
level. Everything below comes from reading the code. For us, not the implementer: record a zoom
trace (25 % ↔ 200 % on the 7,900-layer file, and fit ↔ 100 % on `giant-30000x30000-5.pcc`) before
and after.

How the GPU view works today (`compose_proxy.c` `compose_gpu_view_frame`, `compose_gpu.c`):

- The view picks a step from the zoom: 1, 2, 4 or 8 (`compose_gpu_view_step`, `compose.h` ~382).
  Below 12.5 % it stays at 8.
- The composite is kept per **document** tile (256² doc px). `s_ever_step[tile]` remembers the
  finest step that tile was composed at. Zooming out reuses it. Zooming in past it marks every
  visible tile dirty, and they are recomposed through all layers at the new step, inside the
  14 ms frame budget, over as many frames as that takes.
- Layer tiles always go to the GPU at full resolution: `upload_tile_fast` uploads the 256² level-0
  tile whatever the step. At step 4, 15/16 of the uploaded bytes are never sampled.
- The route budget (`compose_gpu_choose_route`, `compose_proxy.c` ~481) counts full-resolution
  tiles. It does not depend on the zoom. That is why the 7,900-layer file is on the partial route,
  with the 6,274-layer CPU prefix of T2, even zoomed out to 25 %.
- Layer pyramids exist (`SurfacePyr`, the 1/2 + 1/4 RGBA8 levels in `raster.h`, saved in `.pcc`),
  but only `io_tiles.c` uses them. No compositor reads them.

## Z1 — Upload layer mips, not full tiles (largest zoom win)

1. At step s > 1, upload each layer tile at level log2(s): 128², 64² or 32² texels.
   - Read them from the surface pyramid (`surface_pyr_ensure` / `surface_pyr_read_step`). Build
     missing levels on workers, per tile, on demand.
   - Pack several mip tiles into one 256² pool slot: 4, 16 or 64 of them, an atlas sub-rect per
     entry.
   - Give `plat_gpu_res_compose_step` a per-entry UV rect instead of assuming one tile per slot.
2. Key slot residency on (tile, level). A finer level can serve a coarser request, as `cp->step`
   does now.
3. Compute the route budget per level: `raw_tiles >> (2·level)`. At 25 % the whole 7,900-layer
   document fits (8–9 k slots become ~550), so it takes the full GPU route with no CPU prefix.
   That removes most of T2 at the zooms where people look at a whole document.
4. Uploads and VRAM shrink 4×, 16× or 64× at the same step. The driver's CPU-side copy of the
   pool (process commit, see T3.1) shrinks with them.

Switch: `CPHOTO_GPU_FULL_TILES` (old path).

## Z2 — Composite in level space, and more levels

1. Keep view composites per **view-level** tile. A level-2 composite tile is 256² texels
   covering 1,024² doc px. Zoomed out, a view then needs 16× (level 2) or 64× (level 3) fewer
   composite tiles, draws and plan entries than per-doc-tile composites sampled at a step.
2. Add levels 4–6 (steps 16, 32, 64) to `compose_gpu_view_step` and to the pyramid, built lazily
   from level 3.
   - A 30,000² canvas fit to a 1,500 px window is ~5 %. Today that composes at step 8: 3,750²,
     14 Mpx, for a 2 Mpx window.
   - At step 16 or 32 it composes 3.5 or 0.9 Mpx. This is the P7 "enormous canvas" lever.
3. S1's node caches use the same (tile, level) key, so the render graph and zoom share one cache
   shape.

## Z3 — Never block a zoom on compositing

1. **While a zoom gesture is active** (wheel or pinch events less than ~120 ms apart), do not sync.
   Present the last composite scaled by the GPU; the present already takes `mip_shift` and a view
   transform. Resync once the gesture settles, or when the target level is two or more away from
   what is shown.
2. **Zooming in:** present the coarser level upscaled at once. Then refine the visible tiles from
   the centre outwards, on S3's render thread, at most the frame budget per frame. A further zoom
   cancels refinement that has not started. Today `vis_dirty` keeps the sync going inside the
   frame.
3. **Zooming out:** composite tiles of the coarser level that have never been composed (outside the
   old view) come from the level pyramid of the composites already done (a 2×2 box down-sample).
   Compose from layers only where there is nothing to down-sample. Mark down-sampled tiles
   "approximate" so the refine pass replaces them; blend modes make the box filter not exact.

Switch: `CPHOTO_ZOOM_SYNC` (old blocking behaviour).

## Z4 — Prepare the next zoom

After the view settles and nothing else is queued, compose the next coarser and the next finer
level of the visible area in the background (S3 thread, lowest priority). Stop at the memory
budget (S4's single budget counts these as regenerable). Pressing `Ctrl +`, `Ctrl −` or the wheel
then always finds a level ready.

## Z5 — CPU canvas path

When the GPU canvas is off, or a document is forced onto the CPU tile path, the same rules
apply:
- compose from the layer pyramid at the view level (`preview_level`), not by sampling level-0
  tiles with a stride;
- present the coarser cached level while refining.

Check `compose_set_band_ctx` / the `L` band levels in `cpu_tile_job`: today they compose at level
L by reading level-0 layer pixels.

**Order:** Z1 first: it is local to `compose_gpu.c` / `plat_gpu_res_*` and removes the partial
route for zoomed-out views. Then Z3.1 (cheap). Z2 and Z3.2–Z3.3 go with S1/S3, because they share
their cache key and thread. Z4 and Z5 last.

## Expected effect (targets, not promises)

| Interaction on the 7,900-layer document | Today (this trace) | After S1–S3 |
|---|---|---|
| Free Transform drag frame, 170 layers | 0.7–3.1 s | one node resample, under 16 ms on the GPU |
| Move release | 2.2 s | 0 on the UI thread (bake in background) |
| View sync after an edit, partial route | up to 1.2 s frozen | no frozen frame; tiles fill in within a few frames |
| Layers composed for an edit in a nested group | ~1,203 per tile | tens per tile |
| Tile memory | 7.5 GB | 1–3 GB, depending on history (S4) |
| GPU slots for the 25 % view | 7–9 k full tiles (1.8–2.4 GB), partial route | ~550 slots of level-2 mips, full route (Z1) |
| Zoom in or out | recompose all visible tiles through all layers, in the frame | scaled old level at once, refine in background (Z3) |
| 30,000² canvas fit to window | composed at step 8 (14 Mpx) | step 16–32 (0.9–3.5 Mpx) (Z2) |

## Risks

- **S1 is where stale pixels will come from.** Every revision that a node's output depends on must
  be in its key, including:
  - the visibility, blend mode, opacity and mask of every child;
  - for pass-through groups and adjustments, the backdrop.

  Keep the old path behind the switch until Rob has compared both on the stress and PSB documents.
- **S2 changes when pixels exist.** Every consumer of layer pixels must either wait for a
  pending bake or sample through `xf`: filters, save, copy, selection from layer, thumbnails. List
  them before coding (grep `->pixels`), and wait by default.
- **S3 needs the snapshot to be truly immutable.** T7 is exactly the kind of in-place write that
  would break it. Writes through `d->layers[i]` without `doc_layer_mut` must go first (grep for
  casts away from `const Layer *`).
- **S4 costs CPU on eviction.** Compress on the spill thread, never on the thread that pins.

---

Untouched by this plan, and fine in this trace: chrome (about 1 ms a frame), brush dabs, history
push (under 3 ms), idle frames.
