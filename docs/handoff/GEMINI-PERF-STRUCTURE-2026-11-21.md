# cphoto — performance programme (for Gemini)

2026-11-21 · written by Claude. Supersedes the shorter round-2 draft of the same day.
Base: `feat/invariants` at `a859597` (all 25 gates + PSB green, reviewed).

This is a long programme, planned once and worked through in one go; Claude reviews at the end. It is
organised in **tracks** (what kind of work) and **milestones** (in what order). Each item says what
is wrong, with the evidence; what to build; its kill switch; its gate; and what it should buy.
PSB open/save speed is out of scope.

---

## 0. How to work

**Branch:** `perf/programme` from `a859597`. One branch for the whole programme, worked through without
stopping; Claude reviews and measures at the end. Do not touch `main` or
`dev`. Do not push.

**Build / gates:** `build.bat`; `tools\run_one_gate.bat <test>`; `tools\run_all_gates.bat` (log
`obj\gates_all.log`; it includes the PSB gate). `test_bench` is flaky under load: rerun it alone.

**Rules:**
1. One commit per item, item id first in the message, `Co-Authored-By: Gemini <noreply@google.com>`.
2. Every behaviour change has a `CPHOTO_*` kill switch read with `cphoto_env_on` (on by default,
   `=0` restores the old path). Pure bug fixes need none; say so in the report.
3. `tools\check.exe` 0 errors: 800 lines/file, 120/function, no raw allocation, document-sized
   buffers fallible or banded. Split files by moving whole functions.
4. **Every cache added has a staleness gate** against `compose_ref_region` (`tests/compose_ref.h`),
   the independent reference compositor. A cache gate that compares the cache with itself proves
   nothing.
5. **Large-document paths need large-document gates.** The chunk cache only runs above 128 layers,
   so no 10-layer fixture exercises it. M0 adds the fixture every later gate uses.
6. Report: `docs/handoff/REPORT-PERF-PROGRAMME.md`, one section per item (what changed, files, kill
   switch, gate, numbers from the bench where the item says so, what was left out).
7. **At the end of each milestone**, before starting the next: run all gates, the PSB gate and the
   fuzzer (P0.4) with the long seed set, run the bench on the three stress documents, and write that
   milestone's part of the report with the numbers. A milestone whose gates are not green is not
   finished. Do not stop to wait for a review.
8. **Kill switches stay until the end.** Keep every old path behind its switch through the whole
   programme; Claude's final review says which to delete (P0.6).
9. **Every fast path keeps its reference path reachable in the same binary**, and its gate compares
   the two (PhotoCraft's rule: `uniform` off composites every pixel and is the reference for the
   one-colour path; `render_page` composites every source pixel and is the reference for the
   reduced view). The kill switch selects the path in the app; tests call both directly through a
   test hook, since `cphoto_env_on` is cached per process.
10. **A cache is valid because its inputs are unchanged, not because someone invalidated it.** New
   caches key or validate their entries on what they were built from (layer pointers, which are
   copy-on-write, and the tile pointers they read), as PhotoCraft does (item C0). Invalidation calls
   may stay as an early drop, never as the only guard.
11. **Read PhotoCraft first.** Items marked *PhotoCraft:* port a design from the Rust clone at
   `C:\Users\39389\Documents\XuanZhi9\photocraft\crates`. Read the named files before writing C, keep
   their rules, and say in the report where cphoto differs and why.

**Measuring.** This programme has a deterministic bench (P0.2) whose **counters** are gates (layers
visited per tile, pixels composed, tiles composed): they do not flake. Wall-clock numbers from the
bench go in the report but are never gates. Claude re-measures in the real app at the end.

---

## 1. Where we are

### 1.1 Measured

The 7900-layer document (`E:\cphoto-stress\giant-mixed-1500x3000-7900.pcc`: raster 4240, group 192,
adjustment 707, fill 385, text 706, shape 706, smart 964):

| scenario | 11:29 stress log (before today's work) | app trace 17:46 (after `a00ab30`) |
|---|---|---|
| first full composite after open | 7.8 s | — |
| idle fps while refining | — | 60–220 (was 6–10 at 16:52) |
| worst UI frame | 1397 ms | 279 ms |
| brush on bottom layer, frame avg / worst | 254 / 1397 ms | — |
| brush on top layer, release | 1709 ms | Eraser on layer 7806: 57 ms |
| hide bottom layer + composite | 1374 ms | — |
| undo + composite | 589 ms | — |
| worker CPU after an edit | — | ~8 cores for ~10 s |
| one `compose.tile` | — | 170–255 ms |

The 30000×30000 document (`giant-30000x30000-5.pcc`, 5 layers, 800 MB tile budget; log of 11-16,
**stale**: re-measured in P0.3): open 30 s, first composite 3.9 s, Move drag 1.3 s/frame and 9.4 s
release, synchronous Free Transform 24 s, hide 2.3 s, undo 1.8 s, `.pcc` save 29 s.

The 4096×4096×4096 document (11-17): brush 28 ms/frame, move 6 ms/frame, hide/undo ~180 ms,
`.pcc` save 12 s, `.pcc` reopen 11.5 s + 3.4 s first composite.

### 1.2 What the code does today (the parts this programme changes)

- **Tiles** are 256×256, CoW, refcounted, spillable to `E:\cphoto-scratch` with an in-RAM LZ4 tier.
- **Compositing** (`compose.c`) works per 256² tile: for every layer whose bit is set for the tile,
  it reads the **whole tile rect** of the layer as straight float RGBA (`read_rgba` →
  `surface_read_rgba_region`), then blends the whole tile in float. A layer covering 30×30 pixels of
  a tile costs 65 536 pixels of unpack and blend. Adjustments run over the whole tile.
- **First opaque layer** (`compose_first_layer_bits`) scans pixels of candidate layers per compose.
- **Caches above the tile:** `TreeCache` (premultiplied u16 tiles, one fixed 256 MB LRU, kinds FULL /
  BELOW / ABOVE / CHUNK); the drag split (BELOW below the dragged layer, ABOVE when everything above
  is flat), alive only during one drag; prefix checkpoints every 512 layers (64 below 1024 layers),
  for documents with ≥ 128 layers.
- **Display cache** (`CompCache.lvl[]`): premultiplied RGBA8 mip pyramid, dense up to 384 MB, tiled
  LRU above (`dense_from`); progressive: coarse first, refined in the background.
- **Background refine** (`compose_async.c`, on by default since `f48df2c`): one job that composes 1–64
  pending tiles per step as 16 bands each; **with `t_cache == NULL`**, so it uses no tree tile and no
  checkpoint: every band composes the whole stack.
- **Scheduler** (`job.c`): priorities FRAME, COMMIT, REFINE, PREFETCH, THUMB; `par_for` runs on all
  workers, including from background jobs.
- **Ops:** `filters.c`, `ops.c`, `ops_transform.c`, `ops_resample.c` use `par_for`;
  `filters_ex.c` (49 filters), `filters_distort.c`, `filters_liquify.c`, `ops_select.c`, `paint.c`,
  `adjust.c` do not.
- **Tile budget:** half of physical RAM minus the 512 MB composite cache (~7.4 GB on this PC). The
  tree cache, display cache and scratch buffers are not counted in it.

### 1.3 What the notes on GPU and caching got right and wrong

Checked against the code:
- GPU as an **overlay for drags and as a filter engine: right.** A GPU compositor for the whole stack:
  only after the CPU work, behind a measured decision (G4).
- Checkpoint at the active layer, eviction by work saved, Normal runs: right (C2, C1, C4). The giant
  document has an adjustment every ~11 layers, so Normal runs will be short there; the census decides
  how much C4 is worth.
- Pre-baked layers with effects (C6) and cached first opaque layer (K3): worth it only if measured.
- "CoW `id_map` in history_push kills the 58 ms tool.up": **wrong**. There is no `id_map` copy in
  `doc_clone_into`; `history.push` measured 0.1 ms. The 57 ms has no zone yet (P0.1).
- Per-layer pyramids: not now (the last one cost 3–21 s per 30K layer and was dropped by any write).

---

## 2. Targets

On this PC (12 threads, 15.8 GB), at the end of the programme:

| | target |
|---|---|
| 7900-layer doc, any UI frame during brush, eraser, move, transform, hide, undo, zoom | ≤ 50 ms worst, ≤ 16 ms median |
| 7900-layer doc, worker CPU after a single edit | back to idle within 2 s |
| any document, nothing happening | ≤ 2 frames/s, ~0 % CPU |
| 7900-layer doc with a 1 GB tile budget | no frame > 100 ms, no spill livelock |
| 7900-layer doc, hide/show/opacity of any layer to a final sharp picture | ≤ 300 ms |
| 7900-layer doc, open to a first (coarse) picture | ≤ 1.5 s |
| 30K doc, Move drag frame / release | ≤ 50 ms / ≤ 1.5 s |
| 30K doc, Free Transform commit (background) | UI never blocked > 50 ms |
| 4K×4096 doc, `.pcc` open to first picture / save | ≤ 3 s / ≤ 6 s |
| Gaussian Blur 50 px on a 30K layer | ≤ 3 s (CPU), ≤ 0.5 s (GPU path) |

These are the numbers the milestones are judged by; an item that does not move its number is
reported as such, not hidden.

---

## 3. Tracks and items

### Track P — Measurement (first, everything depends on it)

**P0.1 — Zones and counters.**
- Zones: each step of `tool_up_impl` (stroke commit, flush, `cache_backdrop_end`, history), so the
  57 ms has a name; `compose.first_layer` (note: layers scanned); `compose.chunk` (note: checkpoint
  used, layers composed after it). Per-kind cost (raster, fill, text, shape, smart, adjustment, group,
  fx planes) as summed counters, not zones: 7900 zones per tile would swamp the rings.
- Counters: layer-tile visits; pixels blended (actual, after K1); chunk hits/misses/puts; tree-cache
  bytes and evictions per kind; refine tiles and layers per refine tile.
- Gate: `test_work_budget` passes (zones do not allocate).

**P0.2 — Scenario bench with counter ratchets** (`probes/bench_scenarios.c`, gate
`tests/test_perf_counters.c`).
- One program that opens a document (or builds one deterministically) and runs named scenarios
  through the engine API: open, first composite (coarse, then sharp), brush stroke on layer k (top,
  middle, bottom, inside a group, clipped), eraser, move drag, Free Transform, hide/show, opacity
  slider drag, blend mode change, undo/redo, zoom in/out, pan, a filter.
- Per scenario it prints wall time (p50/p95/max frame) and the P0.1 counters.
- `test_perf_counters` builds a deterministic 1200-layer document (the generator from `probe_giant`'s
  "mixed" mode, scaled down so the gate stays under a minute) and asserts **counter ceilings** per
  scenario (e.g. "brush on layer 1100: ≤ N layer-tile visits per frame"). Ceilings are written by
  `--write-baseline` and may only go down (shrink-only, like `check-baseline.txt`).
- This is the regression net for every item below: an item that claims to save work lowers a ceiling.
- *PhotoCraft:* `perf/budgets.toml`, `crates/testkit/src/perf.rs`, `xtask perf`. Wall-clock numbers
  get the same discipline outside the gates, in `tools\perf.bat` + `perf\budgets.txt` +
  `perf\baseline.txt`:
  - each scenario names its metric (p50, p95 or max) and a budget in ms; a budget the code does not
    meet yet is marked `enforce = false` and reported "over budget" without failing; a scenario the
    code cannot run yet says `not_measurable: <why>` instead of an invented number;
  - a regression is p50 more than 15 % **and** more than 1 ms over the baseline;
  - the baseline is the median p50 of at least 5 saved runs, plus the highest one as the noise
    ceiling; `--update-baseline` refuses a run that started with the machine busy (CPU above one
    core's worth per core in the first second), which is how `test_bench` keeps flaking today;
  - each scenario also records its peak working set (sampled every 2–5 ms on a thread) and page
    faults, so a scenario that maps fresh memory each run shows up.
  `test_bench`'s timing ratchet moves to this file; the gate keeps only its allocation count.

**P0.3 — Census and re-baseline.**
- `probes/probe_census.c`: per document, layers by kind; with effects (and which planes), masks,
  clipping; group depth; blend modes; Normal-run lengths (C4); per tile the number of layers whose
  bounds touch it (min/median/max) and the fraction of each layer's tile area its content actually
  covers (K1).
- Run census + bench on the three stress documents (7900 mixed, 30K, 4K×4096) and paste the numbers
  in the report as the baseline for every later item.

**P0.4 — Randomised differential fuzzer** (gate `tests/test_cache_fuzz.c`).
- Every item in tracks K, L and C adds a way for the cache to go stale. Hand-written scenarios only
  catch the sequences someone thought of. Build a seeded fuzzer on the 1200-layer fixture: each step
  picks a random action (brush/eraser/move drag on a random layer, hide/show, opacity, blend mode,
  mask paint, clip/unclip, reorder, group/ungroup, delete/duplicate, add/remove adjustment, undo,
  redo, zoom level change, pan, a short filter), lets the background worker run for a random 0–20 ms
  between steps (the async path is part of what is tested), and every N steps compares the display
  cache at levels 0 and 1 with `compose_ref_region`. On a mismatch it prints the seed and the step
  list so the failure replays.
- The gate runs a fixed set of seeds (≤ 60 s); `--seeds N --steps M` runs longer offline. Every
  later item runs it with its switch on and off.
- **Shrinking.** A failing sequence is reduced before it is printed: drop halves, then single steps,
  then simplify each remaining step (shorter drags, fewer layers touched), keeping only reductions
  that still fail (PhotoCraft's `proptest` does this for its raster and compose properties). The
  report gets a 3–10 step repro instead of a 400-step one, and it goes into `test_cache_fuzz` as a
  fixed case.
- **Long sweeps by date** (*PhotoCraft:* `crates/testkit/src/sweep.rs`). The long seed set is split
  into slices by a hash of the seed; a run takes the slice of today's date, so every seed runs at
  least once every N days without one run taking hours. `CPHOTO_FULL_SWEEP=1` runs all of them;
  `CPHOTO_SWEEP_PART=<n>` replays slice n. The end-of-milestone check (rule 7) runs the full sweep.
- **Properties beyond the cache.** The same seeded generator drives three cheaper properties that run
  in every gate run: the composite of a document equals the composite of its `.pcc` round trip; undo
  of any step restores the document hash; any tile-parallel operation equals its serial version.

**P0.5 — App input replay** (`--record file` / `--replay file`).
- The bench drives the engine; the app adds `main.c`, the frame pump, the GPU view, the UI thread
  and timers, which no gate sees (the release-capture bug of 2026-11-20 lived there). Record mouse,
  keyboard and wheel events with timestamps in the app; replay them into a fresh run with the same
  document and window size, then write a trace on exit. Claude uses it to compare milestones in the
  real app with identical input.
- Ship three recordings under `bench/replays/` for the 7900-layer document: painting on a low and a
  high layer, a Move drag, and zoom/pan.
- **Interaction gate** (*PhotoCraft:* `tests/interactions`, egui kittest). Replay also runs with a
  hidden window and `--replay-check`: at the end it prints the document hash, the active tool, the
  active layer and the history length, and compares them with values stored next to the recording.
  `tests\interactions\*.rec` (small, on a 512² document: toolbox clicks, a flyout, a brush stroke, a
  marquee, Ctrl+T and commit, undo) run in `tools\run_all_gates.bat`. This covers `main.c` and the
  UI, where the 2026-11-20 release-capture bug made every toolbox button dead with all gates green.

**P0.6 — Retire verified switches** (after Claude's final review, not before). Delete the old paths
and `CPHOTO_*` switches the review lists. Gates that
compared on/off now compare against `compose_ref_region` only.

### Track K — The compose kernel (less work per layer per tile)

**K1 — Blend only where the layer has pixels** (`CPHOTO_LAYER_SUBRECT`).
- Problem: every layer is unpacked and blended over the full 256² tile even when its content covers a
  corner of it.
- Build: keep on each stored tile a content rect (bounding box of non-default pixels, in tile
  coordinates), computed when a tile is written or loaded. For a raster/fill/text/shape/smart layer
  without effects, compose only `r ∩ content rect`: unpack, blend, and update `base_alpha` only there.
  Outside it the layer is transparent, a no-op for every blend mode; keep knockout and clipping-base
  semantics (outside the rect the base alpha is 0 for layers clipped to it).
- *PhotoCraft:* `crates/compose/src/bounds.rs`. Instead of storing the rect in `Tile` (and keeping
  it right on every write path), cache it per tile **by tile identity**: a hash table from the tile
  pointer to its tile-local content rect. A written tile is a new tile (copy-on-write) or the same
  pointer with new bytes; for the second case bump a per-tile write counter and key on
  (pointer, counter). Sweep dead entries when the table doubles. Layer bounds then cost one lookup
  per tile, not a scan.
- Masks: a mask whose default is 0 restricts the rect further to the mask's content.
- Gate: `test_compose_diff`, `test_invariants` (W1), `test_tree_cache`, `test_psd`, `test_psd_fx`,
  PSB gate, all with the switch on and off; `test_perf_counters` lowers "pixels blended".
- Expected: most layers of the giant document are small shapes and text: several-fold fewer pixels
  per tile. The census (P0.3) gives the real ratio.

**K2 — Premultiplied fast path for Normal layers** (`CPHOTO_FAST_NORMAL`).
- Problem: each layer goes RGBA8 → straight float → blend → straight float.
- Build: when the layer is Normal (or pass-through), no mask or an 8-bit mask, no knockout, default
  Blend If, document 8-bit: blend straight from the RGBA8 tile into the float accumulator with AVX2
  (8 pixels per iteration, "over" with opacity × fill as one factor, the accumulator layout the other
  modes expect). Skip fully transparent source rows with a 32-byte test.
- Gate: as K1, plus a differential case in `test_kernels` (fast path vs generic path, random tiles,
  identical 8-bit output).
- 16- and 32-bit documents keep the generic path in this item; P0.2 includes one 16-bit scenario so
  the programme's other items are measured on it too, and K2b (a 16-bit fast path) is added only if
  that scenario lags the 8-bit one by more than 2×.

**K3 — Tile flags for occlusion** (`CPHOTO_TILE_FLAGS`; only if P0.1 shows `compose.first_layer`
above 5 % of tile time).
- Store per tile "fully opaque" and "uniform" bits next to K1's content rect; then
  `compose_first_layer_bits` answers from the bits of the 1–4 tiles under r without pinning or scanning
  pixels. Invalidate on write.

**K5 — Several layers per pass** (`CPHOTO_LAYER_BATCH`). *PhotoCraft:* `crates/gpu/src/batch.rs`.
- PhotoCraft's GPU draws a run of up to 4 consecutive plain layers (Normal, unmasked, no gradient,
  no Dissolve) in one pass, each blended onto what the previous wrote. The CPU version: for a run of
  plain layers in a tile, load a row segment of the accumulator once, blend the run's layers into it
  while it stays in registers, and store it once (with K1, each layer only over its own sub-rect of
  the row). Memory traffic on the accumulator drops by the run length.
- The runs depend on the layer list alone, never on which caches hit, so a resumed checkpoint gives
  the same bits (PhotoCraft #5286); checkpoints are only taken at run starts.
- Gate: `test_kernels` batch vs one-by-one on random runs, identical 8-bit output; the fuzzer.

**K6 — One-colour areas** (`CPHOTO_UNIFORM_AREAS`). *PhotoCraft:* `crates/compose/src/uniform.rs`.
- When every layer over an area composites from its own pixels at the same place (no effects,
  feathered masks, Dissolve, dithering or canvas-laid-out content), an area where every surface holds
  one value (uniform tiles, missing tiles at their default) composites to one colour: composite one
  pixel per combination of surface values met (memoised) and fill the area with it.
- Used by the zoomed-out view and thumbnails first (L5): a sparse 30K document then costs what its
  painted tiles cost. Then by full-resolution composes of tiles where all touching layers are uniform.
- Gate: uniform path vs per-pixel path (the reference, `CPHOTO_UNIFORM_AREAS` off) on the census
  documents and random sparse fixtures, identical output; a counter proves one-colour tiles were not
  composited per pixel.

**K4 — Adjustment layers over their content only.**
- An adjustment whose mask default is 0 only touches the mask's content: restrict it as K1 does for
  pixels. One without a mask touches the whole tile (unavoidable). Vectorise the LUT kinds in
  `adjust_lut.c` if P0.1 shows adjustments above 10 % of tile time.

### Track L — Latency (no tile, no job, no step may block a frame)

**L1 — Intra-tile parallelism for foreground composes** (`CPHOTO_TILE_BANDS`).
- Problem: one tile of 7900 layers costs 170–255 ms; with fewer dirty tiles than threads, cores idle
  and the frame waits for the slowest tile.
- Build: when `cache_update` composes fewer tiles than workers, split each tile into horizontal bands
  (`clamp(threads / ntiles, 1, 16)`), as `refine_band` does. A band reads its rows from cached tree /
  checkpoint tiles (`tree_unpack_premul_u16` over a row range) and never `put`s; a whole-tile compose
  still puts.
- Gate: `test_compose_diff`, `test_tree_cache` on/off; a banded compose over a cached checkpoint must
  equal `compose_ref_region`.
- Expected: a 4-tile update at 200 ms/tile from ~220 ms to ~25 ms.

**L2 — Slices at band granularity** (`CPHOTO_SLICE_BANDS`).
- Check the slice budget after each band batch; keep per-tile band progress; finish the rest next
  frame, tiles in view first. Gate: 1200 layers, 1 ms budget, `cache_update` until empty, compared
  with `compose_ref_region`.

**L3 — Background work never takes the cores the frame needs** (`CPHOTO_BG_THREADS`).
- Problem: the refine job calls `par_for` across all 12 workers for ~10 s after an edit; a frame's
  `par_for` then queues behind it.
- Build: a `par_for` called from a REFINE/PREFETCH/THUMB job uses at most `threads - 2` workers and
  yields between bands when a FRAME job is queued (a scheduler flag checked per band). The UI's own
  `par_for` keeps all workers.
- Gate: `test_job_scheduler`: a long REFINE `par_for` running, a FRAME `par_for` submitted; the FRAME
  one starts within one band's time.

**L4 — Cancellation latency.**
- Every long background loop (refine, background Free Transform, AI, filter preview) checks its cancel
  flag at least every ~10 ms of work. Audit the loops and add checks where a step can exceed that.
- *PhotoCraft:* `crates/raster/src/interrupt.rs`. One small `Interrupt` struct (a cancel check and a
  progress sink, cheap to copy, safe from workers) passed to every heavy operation, checked once per
  tile, band or iteration; `INTERRUPT_NONE` for synchronous callers keeps today's behaviour. Filters,
  transforms, selections, saves and composes take it, so cancel and the status-bar progress bar come
  from one mechanism instead of one flag per feature.
- Report (not gate): a probe that starts each kind of background work on the giant fixture, cancels
  it, and times the wait (target ≤ 20 ms).

**L5 — Coarse first, everywhere.**
- Open, zoom, scrolling into an uncomposed area, hide/show of a layer under many tiles: show the
  coarsest level that composes within 16 ms first (decided by `tile_ms` per level), refine in the
  background. Some paths already do this; make it the rule.
- *PhotoCraft:* `crates/compose/src/reduced.rs`, `viewport.rs`. Three things cphoto's zoomed-out
  view lacks:
  - **area-averaged reduction** instead of nearest sampling (cphoto's drag and preview levels sample
    one pixel per cell, which aliases fine detail), rendered in bands so no full-size composite is
    held, with the reduction grid aligned globally so independently rendered pages match at their
    edges;
  - **damage-limited updates**: the reduced pixels a change can affect, recomputed from just their
    source areas, with the same values a whole reduction gives them;
  - **provisional pages**: a quick reduction that reads only the needed source rows, marked
    provisional and replaced by the exact one, visible pages first.
- Gate: reduced vs full composite then box-filtered (the reference), identical; damage-limited vs
  whole reduction, identical.
- Gate: `test_invariants` asserts the final picture after refinement (staleness 0) for each path.

**L6 — Idle means idle** (`CPHOTO_DAMAGE_PUMP`).
- Problem: with nothing happening the app still draws 100–300 frames per second (traces 17:16 and
  17:46: 325 frames in the first idle second), spending CPU and GPU on unchanged pictures.
- Build: the frame pump of `docs/STATE-MACHINES.md` (R5): draw only when something is damaged (canvas
  generation changed, a refined rect arrived, UI hover/animation, a timer that needs a frame such as
  marching ants or the caret), otherwise wait on messages. Every source of animation registers itself;
  nothing redraws "just in case".
- Gate: none headless; P0.5 replay of an idle minute must show ≤ 2 frames/s with no selection and no
  background work, and the marching ants still move with a selection. Claude verifies in the app.

**L7 — Low-memory behaviour.**
- Add a bench scenario that runs the 7900-layer and 30K documents with a tile budget of 1 GB, so the
  spill path is exercised under every later item (the caches of track C compete with tiles for RAM).
  Report frames and spill counters; fix livelocks or thrash the counters show (an evictable cache between a
  producer and a consumer livelocks under pressure when it evicts what the consumer reads next: the
  clock evictor must hold the current frame's tiles).

### Track C — Caches (less work per edit)

**C0 — Caches validated by their inputs** (`CPHOTO_CACHE_IDENTITY`). *PhotoCraft:*
`docs/gpu-composite-reuse.md`, `crates/gpu/src/prefix.rs`, `crates/compose/src/fx_cache.rs`.
- Problem: every cphoto cache (tree tiles, splits, checkpoints, display tiles) is kept right by
  invalidation calls placed in the right functions. Nearly every cache bug this month was one of
  those calls missing or in the wrong place.
- Build: each cache entry records what it was built from, and is used only if that is unchanged:
  - a checkpoint over layers `[0 .. k)` stores the `Layer*` pointers of those layers (layers are
    copy-on-write: any change to a layer gives a new pointer) plus the non-layer document state that
    affects compositing (mode, depth, profile, canvas size); it is valid while the current document
    has the same pointers below k. Compare pointers, not fingerprints: no collision, no dependence on
    declared damage;
  - a tile entry also stores the tile pointers it read (or a hash of them, with the tiles pinned
    weakly so a freed tile's address cannot be reused while the entry lives, as `fx_cache.rs` does);
  - accept invalidating more than needed (selection or metadata changes may drop entries) in exchange
    for never missing one: "completeness matters more than a clever key".
- Existing invalidation calls stay as early drops (they free memory sooner), never as the guard.
- Gate: the fuzzer (P0.4) with every invalidation call disabled by a test hook must still show 0
  stale bytes: that proves the identity check alone keeps the caches right.

**C1 — One cache budget, evicting by work saved** (`CPHOTO_TREE_COST_EVICT`).
- Problem: one fixed 256 MB LRU for all tree tiles; the giant document's 15 checkpoints alone need
  ~550 MB at level 0, so cheap group tiles evict expensive checkpoints.
- Build: size the tree cache from the unified budget (default `min(25 % of the tile budget, 2 GB)`,
  ~1.8 GB here); record on each tile the layers it stands for and its compose µs; evict the lowest
  µs-per-byte, LRU among equals; keep `tree_cache_reserve` for drag splits. Show tree-cache bytes in
  the status bar's memory readout and the HUD.
- Gate: `test_tree_cache` eviction case; `test_unified_budget` counts the tree cache.

**C2 — Checkpoints that follow the work** (`CPHOTO_ACTIVE_CHECKPOINT`).
- Problem: one checkpoint every 512 layers; editing layer 7670 recomposes 7168..7900.
- Build: two levels. The coarse checkpoints stay (every 512). Inside the 512-block that holds the
  active layer's root, add fine checkpoints every 32 layers and one exactly at `root(active)`. Create
  them lazily on the first compose after the active layer changes; the previous block's fine ones are
  left to C1's eviction. `cache_chunks_inval_layer` already invalidates every checkpoint above an
  edited layer.
- *PhotoCraft:* `crates/gpu/src/prefix.rs`. Two rules from there:
  - **follow the edit**: every render captures the composite at the highest checkpoint below the
    layer being changed, also when it resumed from a lower cached one, so the cache moves up the
    stack with the edit and repeating an edit high in the stack skips everything below it;
  - **admit whole grid chunks only**: entries are chunk-aligned rectangles keyed by grid position,
    never the damage rectangle of a frame (a brush paints a new partial rectangle every frame and
    those entries would never hit again). A partial request is served as a sub-rect of the chunk;
    a partial capture merges into its chunk.
- Gate: `test_chunks` (new): the 1200-layer fixture, active layer moved around, edits on, below and
  above it, staleness 0 at levels 0 and 1, hit counts proving the fine checkpoints were used.

**C3 — The drag split outlives the drag** (`CPHOTO_PERSISTENT_SPLIT`).
- Problem: BELOW/ABOVE are built at the start of every drag (first frame ~270 ms on the giant
  document) and dropped at its end.
- Build: keep BELOW (= C2's checkpoint at `root(active)`) and ABOVE (when everything above is flat)
  keyed by the active layer id, across and between drags; drop them when the active layer changes or
  when `cache_invalidate_layer` hits another layer (below → BELOW, above → ABOVE). Any edit of the
  active layer (brush, filter, opacity, blend) then costs the layer itself plus two cached tiles.
- Gate: `test_chunks`: two consecutive drags on the same layer reuse BELOW/ABOVE (hit counts); an
  edit on another layer between them invalidates the right one (staleness 0).

**C4 — Cached Normal runs** (`CPHOTO_NORMAL_RUNS`; value decided by the census).
- For edits low in the stack with non-flat layers above. Partition the root layers above the last
  valid checkpoint into maximal runs (≥ 8) of run-safe layers: root, visible, Normal, unclipped and not
  clipped into, default Blend If, no knockout, no effects, not adjustment or group. Cache each as a
  premultiplied tile (`TREE_TILE_RUN`, keyed by first/last layer id) composited with one "over".
  Invalidate a run when any member changes; rebuild the partition with the chunk fingerprint extended
  by visibility, blend, clipping and effect state.
- Gate: runs bordered by hidden, clipped-into, masked and Multiply layers; staleness 0.

**C5 — Background refine through the caches** (`CPHOTO_REFINE_CACHED`).
- Problem: `refine_band` composes with `t_cache == NULL`: 7900 layers per band, ~10 s of all cores
  after each edit.
- Build: give refine bands the tile context (`t_cache`, `t_tx`, `t_ty`, `t_shift = 0`) so they read
  checkpoint/run/split tiles by rows (as L1); refine whole tiles when there are at least as many
  pending tiles as threads, and only then `put`.
- Gate: `check_async_refine` on the 1200-layer fixture with chunk hits asserted; `test_perf_counters`
  lowers "layers per refine tile".

**C6 — Effective-layer tiles** (`CPHOTO_EFFECTIVE_LAYER`; only if the census shows layers with effects
or clipping groups above 5 % of tile time).
- Cache per tile the composite of a layer with its effects, mask and clipped layers as one
  premultiplied tile plus its blend mode, so the stack sees one layer. Only for interiors composed in
  isolation (`compose_isolated`); planes flagged `shades_composite` read the backdrop and are excluded.
  Invalidate on any change to the layer, its effects, its mask, or a clipped child.
- Gate: `test_psd_fx` and the PSB gate unchanged; staleness after editing the base, a clipped child,
  and an effect parameter.
- *PhotoCraft:* `crates/compose/src/fx_cache.rs`. Effect maps are cached per layer state with a
  byte budget, and a big layer whose effects are local builds them over the rectangle being rendered
  padded by twice the effect's reach, not over the whole layer (PhotoCraft #1909: 25 stroked type
  layers on a 1920×103675 page held 60 GB of maps). Do the same independently of C6: it bounds
  effect memory on giant documents.

**C7 — Sub-tile damage for painting** (`CPHOTO_SUBTILE_DAMAGE`).
- Problem: a dab dirties whole 256² tiles; on the bottom layer of the giant document every dab
  recomposes all layers above for those tiles (frame avg 254 ms, worst 1.4 s).
- Build: during a paint drag, track damage in 64×64 cells per tile (a 16-bit mask); compose only
  damaged cells (with K1 the per-layer work shrinks with the cell); BELOW/ABOVE/checkpoint tiles are
  read by sub-rect.
- Gate: `test_compose_diff` paint scenarios on/off; `test_work_budget` dab budget tightened; staleness
  after a stroke at levels 0 and 1.

### Track H — Edits, history and operations

**H1 — Name and fix the 57 ms `tool.up`** (after P0.1). Fix if local; otherwise describe.

**H2 — Parallel filters and distortions** (`CPHOTO_PAR_FILTERS`).
- `filters_ex.c` (49 filters), `filters_distort.c` and `filters_liquify.c` run single-threaded. Band
  them with `par_for` over the target rect (each band reads its halo from `in`, writes only its rows of
  `out`). Filters with a global pass (histograms, a noise seed) keep a serial pre-pass.
- Gate: `test_invariants` already applies every `FilterKind` to pixels and masks; add a serial-vs-
  parallel byte-equality check per kind through a test hook (the env value is cached per process).

**H3 — Selection operations without document-sized buffers, in parallel.**
- `op_magic_wand` and `op_select_grow` are in the `doc-alloc` baseline (flood fills over a document
  buffer). Replace them with a tiled scanline flood fill (frontier queue of tile edges); band
  Similar / Color Range / Contract / Expand / Feather with `par_for`.
- Gate: `test_invariants` selection checks; the two baseline lines removed.

**H4 — Free Transform and Move on giant documents.**
- 30K (stale numbers, re-measured in P0.3): synchronous Free Transform 24 s, Move release 9.4 s. Make
  the commit always background above a size threshold, tile-parallel (each output tile resampled
  independently from the source quad), the preview staying at the canvas level.
- Gate: `test_transform_chain` unchanged; a 4096² case compares background vs synchronous commit
  byte for byte.
- *PhotoCraft:* `crates/raster/src/shift.rs`. A Move by whole pixels builds each target tile from
  the 1–4 source tiles it reads, one tile per step (so it can run sliced or in the background), and
  shares one tile for targets that read only solid source tiles; a move by whole tiles just
  re-keys tiles. This is the Move release that took 9.4 s on the 30K document.

**H6 — Previews on a reduced copy** (`CPHOTO_PROXY_PREVIEW`). *PhotoCraft:*
`crates/compose/src/proxy.rs`.
- A filter or adjustment dialog previewing a 30K document recomputes at full size. Build a proxy
  document: every surface scaled down by an integer k (same layer ids, so a previewed adjustment can
  be swapped in), selection included, and run previews on it at about the view's resolution. A
  proxy is used only when it is faithful: no layer effects (their sizes are in document pixels) and
  no non-empty vector masks; otherwise the preview runs at full size as today. OK applies at full
  size as today.
- Gate: proxy composite vs full composite box-reduced by k, within 1/255 on faithful fixtures; the
  faithfulness check refuses fixtures with effects or vector masks.

**H5 — Undo and redo as cache swaps.**
- Undo/redo pay a composite (589 ms on the giant document, 1.8 s on 30K). After C2/C3 most of it is
  cached; additionally keep, for the last 2 history states, the checkpoint tiles that differ (keyed by
  history state id) so undoing the last edit reuses them.
- Gate: staleness after undo/redo chains on the 1200-layer fixture.

### Track M — Memory and files

**M1 — One memory budget for everything** (`CPHOTO_UNIFIED_BUDGET2`).
- Today the tile budget (half RAM − 512 MB) excludes the tree cache, the display cache and scratch.
  Put them under one budget with shares that move with use, evicting by rebuild cost (C1), and show it
  in Preferences as one number the user can set ("Memory for documents: 7.0 GB"), defaulting to
  today's behaviour.
- Gate: `test_unified_budget` extended; `test_spill` with a tight budget still passes.
- *PhotoCraft:* `crates/raster/src/memory.rs`. Before an operation that needs a whole buffer (a
  filter over a large selection, a resample, an AI input), admit it against the budget plus the
  process's current working set and the working sets of other operations in flight, and refuse with
  a message the user can act on instead of letting the OS page. Streaming workers reserve a smaller
  working-set allowance each.

**M2 — `.pcc` open to a first picture fast** (`CPHOTO_PCC_PROGRESSIVE_OPEN`).
- 7900 layers: 4.8 s open + 7.8 s first composite; 4K×4096: 11.5 s + 3.4 s; 30K: 30 s.
- Build: read the layer table and tile directory first; make the existing lazy-tile path the default
  for large files and find what still reads eagerly; show the document at the coarse level as soon as
  the directory is in; fill tiles in the background by view priority. Store per layer a small embedded
  preview (1/16) at save time so the first picture needs no tile reads (new `.pcc` version with a
  legacy reader, as `io_fx.c` does for 12).
- Gate: `test_pcc_legacy` for the old version; a round-trip gate for the new one; staleness once all
  tiles are in.

**M3 — `.pcc` save in parallel and streaming.**
- 4K×4096: 12 s; 30K: 29 s. Compress tiles with `par_for` (each tile's LZ4 is independent), write in
  order from a bounded queue, never materialise a whole layer; keep the atomic save.
- Gate: `test_compact`, `test_pcc_legacy`, and a round trip byte-equal to the serial writer's output.

### Track G — GPU

**G1 — Drag overlay on the GPU view** (`CPHOTO_GPU_DRAG`).
- During a Move / Free Transform drag with a flat ABOVE and a Normal, effect-free moved layer: upload
  BELOW, ABOVE and the moving layer (or its transformed preview) once; the view shader draws
  `BELOW + moved (offset/quad) + ABOVE` each frame, with no CPU compose and no readback. Release
  composes on the CPU as today.
- Gate: `test_gpu_compose` compares the overlay frame with the CPU drag frame (1/255).

**G2 — Display pyramid on the GPU.**
- The CPU builds mips (`compose.mip`) and the GPU view uploads every level. Upload level-0 tiles only
  and build mips on the GPU (box filter in a compute shader, matching `mip_rows`' rounding).
- Gate: `test_gpu_compose` compares GPU mips with CPU mips (exact).

**G3 — GPU filters** (`CPHOTO_GPU_FILTERS`).
- Compute shaders for the heavy neighbourhood filters (Gaussian, Box, Motion, Surface and Lens blur,
  Unsharp, Median/Minimum/Maximum, Displace, the Liquify warp) on tiles with halos; the CPU path stays
  the reference; previews use the GPU path when available.
- Gate: per filter, GPU vs CPU on random tiles within 1/255 at 8 bits.

**G4 — Decision gate for a GPU compositor** (a spike, not a feature).
- After tracks K, L and C: port Normal, the separable blend modes, masks and opacity to a
  resident-tile compositor (VRAM tile pool with LRU, layers uploaded once, per-tile command lists), run
  the bench's compose scenarios on the documents it supports, and compare with the CPU. Go only if it
  is ≥ 3× faster on the giant document's full composite **after** the CPU tracks, with a credible path
  to adjustments, groups and effects. Report the result; do not merge the spike.

### Track U — Interface under load

**U1 — Panels on 7900 layers.** Check with the bench that the Layers panel, Properties and the
thumbnail pipeline stay under 2 ms per frame with 7900 rows (the trace shows ~0.4 ms average today);
fix only what the bench shows.

---

## 4. Milestones

| milestone | items | why in this order |
|---|---|---|
| **M0 — See** | P0.1, P0.2, P0.3, P0.4, P0.5, H1 | every later decision needs the census, the counters, the fuzzer and the replay; H1 is small once zones exist |
| **M1 — Cheaper kernel** | K1, K2, K5, K6, (K3), (K4) | every compose, cache build and refine gets cheaper |
| **M2 — Never block** | L1, L2, L3, L4, L5, L6, L7 | turns the remaining cost into background work, and idle into idle |
| **M3 — Reuse** | C0 first, then C1, C2, C3, C5, C7, then (C4), (C6) | removes work per edit |
| **M4 — Operations** | H2, H3, H4, H5, H6 | filters, selections, transforms, undo |
| **M5 — Memory and files** | M1, M2, M3 | one budget, `.pcc` open and save |
| **M6 — GPU** | G1, G2, G3, then the G4 spike | display and filters first; the compositor only by measurement |
| **M7 — UI check** | U1 | last, on the finished engine |

Claude reviews and measures in the app at the end of M7; P0.6 follows that review. Items in
parentheses depend on a measurement named in the item: decide them yourself from that measurement,
and write the decision with its numbers in the report (doing them or skipping them).

## 5. Out of scope

PSB open/save speed; text layout speed; AI model speed; anything not reachable from the scenarios in
P0.2.
