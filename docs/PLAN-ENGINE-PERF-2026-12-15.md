# cphoto — Next engine performance plan (2026-12-15)

Goal: make cphoto feel instant on enormous documents — thousands of layers, deep groups,
canvases of 30,000² and more — not only faster on 4K. This plan starts from what was
measured, not from the audit's ranking.

Sources:

- `docs/MEASURE-PERF-2026-12-14.md`: the 4K × 4,097-layer and the 1500×3000 × 7,900-layer runs.
- `docs/REVIEW-PERF-CONCERNS-2026-12-14.md`: what `gpu.sync` really is.
- `docs/AUDIT-PERF-2026-12-14.md`: the item list.
- The `perf/runtime-speed` review (2026-12-15).

The branch already did the micro work: SIMD kernels, `par_for` scratch, the CSR child index,
lock-free `tile_pin`, upload batching, parallel flip, move and flatten. Most of what remains is
algorithmic. It is about how many (layer, tile) pairs we touch, not how fast we touch each one.

## Where the time goes today (measured)

| What | 4K, 4,097 layers | 7,900 layers |
|---|---|---|
| First canvas frame after open | 2,213 ms, of which `gpu.sync` 2,165 | 2,929 ms, of which `gpu.sync` 2,898 |
| — `gpu.milestone` (per layer-tile pair, ~23 µs) | 659 ms | 2,112 ms |
| — `gpu.cpu_jobs` (whole tiles sent to the CPU) | 670 ms | 741 ms |
| — no zone at all | 795 ms | 19 ms |
| Open | 3.6 s | 2.0 s |
| Spill waits, first coarse composite | 6,440 | 7,818 |
| Allocations in a 25–27 frame replay | 39 k calls, 7.08 GB | 61 k calls, 5.30 GB |
| Layers touching one tile (median) | 115 | 1,203 |
| Steady drag frame | 13–18 ms (canvas) | 8–26 ms (chrome: panels, options, text) |

Three facts drive this plan:

1. **Cost is per (layer, tile) pair.** About 23 µs a pair on the GPU planner. The 7,900 file
   has 86 k pairs, so it is slow even though its whole canvas is 4.5 Mpx.
2. **One CPU-only layer costs the whole tile.** Knockout, colour blend-if, spatial looks, group
   FX and pass-through groups with a base all do this (`tile_needs_cpu`, `gpu_layer_needs_cpu`).
3. **"Group 83 %" is partly an instrument artefact.** `C_KIND_GROUP_TICKS` (`compose.c`, the
   `LAYER_GROUP` branch of `compose_range_impl`) times `compose_group_layer` including its
   children. The children are then counted again under their own kind. The group share is
   inclusive and double counted. Fix the instrument before ranking group work against
   anything else (P0).

## Order at a glance

| Phase | What | Why it is big | Size |
|---|---|---|---|
| P0 | Instruments that can rank the rest | Two of today's numbers mislead | S |
| P1 | Instant open and first frame | 2–3 s of black on every big open | M |
| P2 | GPU planner: cached plans, pipelined | 2.1 s of `gpu.milestone` is re-planning | M |
| P3 | No whole-tile CPU fallback | 0.7 s a frame, and the reason the GPU route breaks on real PSDs | L |
| P4 | Collapse what is not being edited | Changes 1,203 layers/tile into tens; the largest win of all | L |
| P5 | Fewer bytes per pixel | float32 RGBA is 16 B/px for 4 B of data | M |
| P6 | Spill and memory that keep up | Waits and 7 GB of allocations per replay | M |
| P7 | Enormous canvases (30k² to 100k²) | Memory scales with canvas, not with view | L |
| P8 | Commands at scale | Transform commit, filters, save | M |
| P9 | Chrome at scale | Steady 7,900 frames are chrome-bound | S |

After P9, **Tier X** (X1–X12) changes the architecture: a hot layer table, front-to-back
compositing, one incremental render graph, a frame-deadline scheduler, PGO, shuffled tile
compression, virtual GPU memory and count-based gates. X6 (build flags) can be done today.

P0 comes first because it is small and it decides the order of P2–P5. P1 is the biggest
change you will feel. P4 is the biggest change in kind.

Each new behaviour goes behind a `CPHOTO_*` switch, so it can be compared with the old path in
the same build. When the new path is the default, the switch selects the old one.

---

## P0 — Instruments that can rank the rest

1. **Exclusive kind ticks.** In the `LAYER_GROUP` branch of `compose_range_impl`, subtract
   the children's time from the group's. For example, keep a thread-local "child ticks" counter
   that `compose_group_layer` brackets. Do the same for `compose_fx` and `compose_look`.
2. **Zones for the 795 ms remainder of `compose_gpu_sync_view`:**
   - `find_opaque_top_start`
   - `plan_checkpoints`
   - the array grow and `memset`
   - `ensure_target`
   - a timer around `upload_pool_bytes`: the ring-buffer `Map` and `UpdateSubresource`
     are the only places a driver can block.
3. **Counters with no current home:**
   - bytes copied by `compose_raster_subrect`
   - `surface_prune` tiles scanned
   - interning `memcmp`s
   - `tile_pin_mut` loads on the caller
   - allocations per frame, split by `PC_MEM_TAG`
4. **Fix `tools/perf.bat`.** Its inline engine list is stale; make it call `tools\sources.bat`
   like `build.bat` does.
5. **Note the CSR index fingerprint cost.** `compose_kids_ensure` hashes all layers on every
   depth-0 compose and once per chunk. Put a zone on it. If it shows on 7,900 layers, key it
   on a document *structure revision* (bumped by insert, delete, move and reparent) instead
   of rehashing. The revision also serves P2 and P4.

## P1 — Instant open and first frame

Today the user waits through open (2–3.6 s) and then through a 2.2–2.9 s first frame. Photoshop
reads only ~10 MB of a 54 MB merged image to show a 2.5 GB PSB.

1. **Save the display pyramid in `.pcc`.** On save, write the composite's mip levels as a
   chunk at the end (8-bit, LZ4, per-tile CRC), keyed by a document content hash. On open, map
   it straight into `CompCache.lvl[dense_from..]`. The first frame is then a texture upload,
   not a composite. If the hash does not match (edited elsewhere), fall back to today's path.
   This needs `.pcc` 08; older files simply lack the chunk.
2. **For PSD/PSB, show the merged image first.** Decode only the merged-image rows the view
   needs, at view level, into the display cache before any layer is parsed. Layer tiles then
   load lazily, as `.pcc` tiles do. The progress bar becomes background work, not a modal wait.
3. **Overlap open with compose.** Today the GPU route waits for open, then `prep_gpu_view_all`
   drains every tile under the loading bar. Instead, plan only the tiles in view, in view
   order, and let `cache_step_bg` fill the rest.
4. **Parallel decode with per-worker buffers.** `io.pcc.decode_batch` is 40 s of cumulative
   worker time for a 3.6 s open, so workers are starved, not busy. Keep one LZ4 output buffer
   per worker and read with a pool of file handles. One Windows handle runs reads at queue
   depth 1; pooling handles via `ReOpenFile` was 3.3× on Fotox.

## P2 — GPU planner: cached plans, pipelined

`gpu.milestone` is a near-constant cost per (layer, tile) pair, and the plan is rebuilt every time.

1. **Plan cache per tile.** Store each tile's entry list (`append_layer_list`), opaque start
   (`find_opaque_top_start`) and checkpoint plan. Key it on (tile, structure revision, the
   revisions of the layers in it). A drag then replans only the tiles whose key changed, and
   only from the moved layer up.
2. **Mask cache per layer revision.** `compose_gpu_build_masks` re-evaluates every layer on
   every sync. Cache each layer's per-tile mask bits by layer revision; propagate only from
   changed layers.
3. **Fix the pool-wide invalidation.** `evict_old_slots` bumps `pool_id`, and `pool_id` is part
   of every tile's hit test, so one eviction re-uploads every unchanged tile. Give each slot its
   own generation, and invalidate only the slots that were evicted.
4. **Pipeline the planner.** Planning for frame N+1 runs on a worker while the GPU executes
   frame N. The device context stays on one thread (D3D11 immediate context). The worker
   produces command lists of (slot, layer, blend, params); the UI thread only submits. A
   long first frame then shows progressive tiles instead of freezing for 2.9 s.
5. **Upload without stalls.** Use `D3D11_MAP_WRITE_NO_OVERWRITE` on a ring sized from the
   measured peak, so it is not tied to the commit message's "32 MB" (the code says 16).
   Fall back to `UpdateSubresource` only when the ring is full.

## P3 — No whole-tile CPU fallback

On real Photoshop files, the GPU route keeps breaking because of a few features. Today one such
layer sends its whole tile, every layer, to the CPU.

1. **Per-layer fallback, not per-tile.** When a layer cannot run on the GPU, the CPU computes
   only that layer's contribution, and only over the tile part it covers. The result goes up as
   a texture layer in the GPU list (Normal over, or the layer's blend with the source
   precomputed). Only knockout and pass-through-with-base, which need the backdrop, still read
   back a checkpoint.
2. **Then move the features themselves to the GPU, in order of how often PSDs use them:**
   1. Colour blend-if (all channels, both ranges): a per-pixel range test in the compose shader.
   2. Pass-through group with a base: render the group isolated into a scratch slot, then
      apply it with the group's blend over the base. Compute shaders can do this as two steps.
   3. Group FX: the FX planes (`FxStack`) are already rasters. Upload them as layers at the
      right place in the list.
   4. Knockout (shallow, then deep): composite the backdrop checkpoint into the knocked area.
   5. Spatial photo-look (equalize and similar): CPU reduce, GPU apply.
3. **Report why a tile left the GPU.** Count fallbacks by reason, so the next feature to port
   is picked by count, not by guess.

## P4 — Collapse what is not being edited

This is the change in kind. A 7,900-layer document has a median of 1,203 layers on a tile, but a
user edits one layer at a time. Everything below and above the edit can be collapsed into a few
cached surfaces.

1. **Frozen-group surfaces.** Each group whose subtree revision has not changed keeps its
   composite tiles: isolated result, all mip levels, 16-bit premultiplied, spill-backed and
   evictable by rebuild cost. `TreeCache` already stores u16 premultiplied tiles. Make it the
   home of these surfaces, keyed by (group id, subtree revision, tile, level). Compose, the GPU
   planner and the display all treat a frozen group as one layer. With 192 groups the pairs per
   tile drop by roughly two orders of magnitude.
2. **Edit sessions.** When a stroke, drag or slider starts on layer *k*, build:
   - **below(k):** the composite under *k*. The dynamic checkpoint already does this at
     root level; extend it to *k*'s parent chain.
   - **above(k):** collapsed above *k*. Premultiplied Normal "over" is associative, so any
     run of Normal, unmasked, unclipped layers above *k* collapses into one layer. Today only
     root-level runs of eight or more are collapsed (`CompRun`, `compose.h`).
   - Extend the runs inside groups, across clipping stacks (base plus clipped set as one
     unit) and down to two layers.
   - Non-Normal layers above *k* split the above stack into a few pieces. Each piece is still
     cached.

   Each frame of the edit then composites three to a few surfaces instead of 1,203 layers.
   Interactive cost then stays flat as the layer count grows.
3. **Same model on the GPU.** Frozen groups and collapsed runs are resident textures. The
   planner's list for a tile becomes [below, k, above pieces]. P2's plan cache keys on them.
4. **Invalidation stays exact.** A change to layer *j* marks the surfaces that contain *j* dirty,
   and only over *j*'s changed tiles. The engine already computes changed tiles
   (`engine_inval.c`). The danger is full-invalidation habits: a narrow invalidation exposes
   every staleness bug that a full rebuild used to hide. The `test_compose_diff` differential is
   the guard that catches them.

## P5 — Fewer bytes per pixel

Compose works in float32 RGBA: 16 bytes for each pixel, which for an 8-bit document holds 4
bytes of information. Memory bandwidth, not arithmetic, limits wide documents.

1. **A u16 premultiplied compose path for 8- and 16-bit documents.** Normal, Multiply, Screen
   and the other separable modes are exact enough in 16-bit fixed point. Keep float32 for
   32-bit documents and for the non-separable modes. Use AVX2 kernels per mode, picked once per
   tile run. This halves cache traffic, and TreeCache surfaces are already u16.
2. **Content rects, not tiles.** On the 7,900 file, a stored tile's content covers 8 % of it
   on average. Compose only each layer's content rect inside the tile, keeping a content rect
   per stored tile (today `surface_content_bounds` caches one box per surface). Remove the out-and-back scratch copy in
   `compose_raster_subrect` (audit 2.1) by blending in place at an offset.
3. **SIMD for the remaining scalar paths:** mask reads (audit 2.2), non-RGBA8 reads (2.3),
   16-bit upload (1.4).
4. **Exact Photo Look where it is final.** Keep the 33³ LUT for the live view. Use the exact
   maths in flatten, merge, export and when the view is at 100 % or more, so speed never
   changes saved pixels (review finding C).

## P6 — Spill and memory that keep up

1. **Per-worker arenas.** A 27-frame replay allocates 7 GB. Give each `par_for` worker a bump
   arena for per-tile temporaries, reset per job. In a big, busy heap, per-item allocation
   stalls workers (Fotox Save As went from 18 to 8.5 s from this alone).
2. **View-driven prefetch.** Read ahead the spilled tiles the next frames will need:
   - the ring around the view in the pan direction
   - the next mip level while zooming
   - an edit session's layer stack

   Issue the reads as overlapped I/O on the handle pool from P1.4.
3. **Hold what the consumer reads next.** Pin a frame's working set until the frame ends, so
   the producer cannot evict a tile between being asked for it and composing it. Evicting it
   there livelocks under pressure. Evict by rebuild cost: a frozen-group surface (P4) costs
   far more to rebuild than a raster tile costs to reload.
4. **Interning by hash.** Replace the linear `memcmp` scan (audit 5.7) with a hash of the tile
   bytes.
5. **`tile_pin_mut` without loading on the caller.** A write that covers the whole tile does
   not need the old bytes; allocate fresh instead of reading from spill (audit 5.2).

## P7 — Enormous canvases (30k² to 100k²)

At 30,000 × 30,000 the display cache alone was 4.6 GB (2026-11-16 stress run). Memory must scale
with what is on screen, not with the canvas.

1. **Sparse display cache.** `cache_init` allocates dense levels from `dense_from` down; below
   that, level 0 and the next levels must be tiled, view-resident and LRU-evicted to spill.
   Only the coarse levels stay dense.
2. **Virtual textures on the GPU.** Keep resident only the tiles of the view's level, plus a
   one-ring margin. A zoomed-out view of a 100k² document then needs no level-0 tile at all.
3. **Layer pyramids built lazily and saved.** Compose a zoomed-out view from each layer's mip
   level (`compose_region_shift` already reads a level). Build a level when it is first needed
   and save it in `.pcc` 08, so reopening never rebuilds it.
4. **Previews at view level.** Filters, adjustments and transforms preview at the view's level
   and recompute at full resolution only on commit or zoom-in.
5. **64-bit tile indexes and offsets everywhere.** Audit any `int` tile count, especially in
   `nt` products, in `.pcc` offsets and in PSB row tables. At 100k² there are 152,000 tiles
   per layer.

## P8 — Commands at scale

1. **Transform commit (271 ms for 0.55 Mpx on 4K).** Split it with zones first (P0); then the
   per-band allocations (audit 3.1) and the pre-reduce churn (3.3). Run the commit on the GPU
   when the warp shader already did the preview.
2. **Filters by tile and on the GPU.** Gaussian, unsharp and similar filters run per tile with
   an apron, in parallel, and on the GPU where `CPHOTO_GPU_FILTERS` already has a kernel.
3. **Streaming save.** Write `.pcc` straight from spill in parallel compressed batches, without
   materialising layers. PSB save was 109 s vs 12 s for `.pcc` (2026-11-16); give `psd_save`
   per-worker channel buffers and parallel RLE.
4. **Commands that are O(layers) per call.** Find the commands that walk every layer for one
   change: menu enable checks, selection queries, lock checks per layer. Make them use the
   structure revision (P0.5) or an index.

## P9 — Chrome at scale

The steady 7,900-layer frames are chrome-bound: `ui.options` 18 ms, `ui.panels` 8–19 ms,
`gfx.text` up to 25 ms.

1. **Glyph-run cache.** Cache rasterised text runs by (string, font, size, colour); most labels
   never change between frames.
2. **Options bar and panels cached by revision.** Rebuild their draw lists only when the tool,
   the document revision or the hover target changes.
3. **The 71.6 ms `canvas.overlays` frame.** Its cause is still unknown (review §5). Zone it
   before fixing it.

---

# Tier X — extreme performance

P0–P9 remove the measured waste. Tier X changes how the engine is built, so speed stops
depending on document size. Each item is independent of the others, but most of them pay off
fully only on top of P2 and P4.

## X1 — Hot layer table (structure of arrays)

Measured on this tree (`sizeof`, MSVC x64):

| Struct | Bytes |
|---|---|
| `Layer` | 4,528 |
| `Fx` (behind a pointer) | 15,456 |
| `Adjust` (inline in every `Layer`, raster layers included) | 3,680 |
| `Document` | 5,280 |

The fields a per-layer loop reads are spread across the struct:

| Field | Offset (bytes) |
|---|---|
| `adjust` | 148 |
| `fx` | 4,208 |
| `pixels` | 4,256 |
| `mask` | 4,352 |
| `blend_if` | 4,476 |

Every `Layer` is its own allocation. A loop over 7,900 layers that reads `visible`,
`parent_id`, `blend` and `pixels.count` touches three or more cache lines per layer, scattered
over about 35 MB of structs, which is far more than L3. These loops run all the time: route,
census, masks, `compose_kids_ensure`, panel queries, menu enable checks and `layer_pick_at`.

1. Keep a per-document hot table, rebuilt on the structure revision and patched on property
   changes. Each layer gets about 64 bytes: id, parent slot, kind, flags (visible, clipped,
   locked, has_mask, has_fx), blend, opacity×fill, the bounds rect, tile count and a
   revision. All per-layer loops read only this table: 7,900 layers become 500 KB, which fits
   in L2.
2. Move `Adjust` out of line, behind a pointer like `Fx`. A raster layer then shrinks from
   4.5 KB to under 1 KB, and `doc_clone` and history copy less.

## X2 — Front-to-back compositing with early stop

For a run of Normal layers, compose from the top down with the "under" operator and stop a
pixel block as soon as its alpha reaches 1. Today `find_opaque_top_start` does this only for a
whole tile, and only when one layer is opaque across the tile. Make the stop per 32×32 cell:

- Keep a small per-tile cell map for each layer tile: empty, opaque or partial (64 cells, two
  bits each, built when the tile is written).
- Skip empty cells entirely.
- Once every cell of the accumulator is opaque, the rest of the stack below cannot change the
  tile.

On stacks where most tiles end up covered (photo collages, painted documents), this cuts the
work per tile from the layer count to the number of layers actually visible there. The same cell
maps give P5.2 its content rects for free.

## X3 — One incremental render graph

P2 (plan cache), P4 (frozen groups, edit sessions) and the display mips are three versions of
one idea. Build it once:

- **Nodes:** layer, clipping stack, Normal run, group (isolated or pass-through), adjustment,
  FX plane, display level.
- **Cache key:** each node's output per (tile, level) is cached with the revisions of its
  inputs.
- **On a change:** only the cone above the changed (node, tile) recomputes. The cost of
  recomputing each entry decides what gets evicted (spill-backed, as in P6.3).
- **CPU or GPU:** the planner chooses per node, not per tile, so P3's per-layer fallback is
  just a CPU node feeding a GPU node.

This replaces several caches that each have their own invalidation (`TreeCache`, chunks, runs,
checkpoints, the display tiles) with one. That also removes most of the places where staleness
bugs come from.

## X4 — A frame-deadline scheduler for everything

`job.c` has priorities and cancellation, but commands still block the UI thread (transform
commit, filters, merge, open).

- Every operation produces a preview at the view's level within the frame budget, then
  refines in the background.
- Input is handled every frame, whatever is running.
- Each work unit carries a deadline and a priority: view centre first, coarse level first.
- A new input cancels units whose result it makes obsolete; the scheduler reuses the job
  generation counter for this.
- A commit that takes 2 s finishes in the background, while the canvas already shows the
  result at view level. Undo is available as soon as the command is accepted.

## X5 — Work stealing instead of one locked queue

`job.c` dequeues items from one global queue under one lock (`dequeue_next_locked`). With
fine items (layer × tile, cells), that lock becomes the bottleneck at 12 or more threads.

- Give each worker its own deque and let idle workers steal from the others.
- Hand out `par_for` items in batches by atomic counter.
- Keep the FRAME priority as a separate deque that workers always check first.

## X6 — Build-level speed (cheap, immediate)

`build.bat` compiles with `/O2` only: no whole-program optimisation, and SSE2 as the baseline,
with AVX2 picked at run time.

1. Add `/GL` and `/LTCG`. Cross-file inlining matters here, because blend, unpack and pin
   helpers live in other `.c` files than their hot loops.
2. Profile-guided optimisation (`/GENPROFILE`, then `/USEPROFILE`), trained on the existing
   replays (`bench\replays\*.rec`) and the scenario bench. MSVC PGO usually gives 10–20 % on
   branchy C like the planner and the compose dispatch.
3. Build the hot kernel files a second time with `/arch:AVX2` and dispatch to them once at
   start-up, instead of per-call `cpu_has_avx2()` checks. Add AVX-512 kernels for blend,
   unpack and LZ4 where the CPU has them.
4. Use `__restrict` on blend and kernel pointers so the compiler vectorises the remaining
   scalar loops.

## X7 — Faster tile storage: shuffle, then compress

Spill and `.pcc` use plain LZ4 on interleaved RGBA. Split each tile into byte planes before
LZ4: all R, then all G, then B, then A. Optionally store the delta from the left pixel. This
is the Blosc "shuffle" method. Each plane compresses much better: alpha planes are mostly 0 or
255, and colour planes are smooth. LZ4 stays the codec, so decode speed stays.

- On image data this usually gives 1.5–2× smaller tiles.
- That means 1.5–2× less spill I/O, more tiles in the in-RAM LZ4 tier, and smaller files.
- Choose the format per tile and record it in the tile header: uniform, raw, LZ4, or
  shuffle+LZ4.

## X8 — Virtual GPU memory, then DirectStorage

1. **D3D11.2 tiled resources** (`ID3D11Device2`, Tier 1 or 2). Make the layer pool and the
   display target sparse virtual textures. Only the pages the view needs are mapped, so the
   GPU route stops capping slots at a fixed number (5,287 on the 4K run) and P7.2 comes almost
   for free.
2. **Longer term: D3D12** with a copy queue and async compute, and DirectStorage with GPU
   decompression (GDeflate). Tiles then stream from the NVMe spill or `.pcc` straight into
   VRAM, with no CPU copy or decode. That is the path to 100k² documents that pan like small
   ones. It is a large port; do it only after X3, so that only the planner's backend changes.

## X9 — Prepare before the user acts

Idle time is wasted today, apart from `cache_step_bg`.

- When the user selects a layer, a brush or the Move tool, build that layer's edit-session
  surfaces (P4.2) in the background before the first click.
- When the pointer hovers a layer row, warm its group's frozen surface.
- While idle, fill every mip level of the view, then of the whole document, then the
  saved-pyramid chunk (P1.1) for the next save.

The first stroke or drag after a selection then starts at steady-state speed instead of
paying the build.

## X10 — The brush on the GPU

The brush is CPU SIMD today. For big brushes on enormous canvases:

- Accumulate dabs into a stroke texture on the GPU, and composite the stroke over the layer in
  the view shader during the stroke.
- Commit to tiles on stroke end, or every N dabs in the background.
- Pressure, spacing and the SAI-style curve stay on the CPU; only coverage moves to the GPU.

## X11 — Large pages and an arena for tiles

The spill slabs (`SLAB_TILES` 4096) and tile memory are many 256 KB blocks. Where the user has
the "Lock pages in memory" privilege, allocate the slabs with `MEM_LARGE_PAGES` (2 MB pages).
That cuts TLB misses on the random tile access that compose does, at no other cost. Fall back
silently when the privilege is missing.

## X12 — Gates that keep it fast

Speed regresses silently unless something checks it. Gates that count work, not time, are
stable on any machine:

- Extend `test_work_budget` with per-scenario ceilings on layer-tile visits, pixels blended,
  allocations and spill waits, for the 4K and 7,900 stress documents.
- Add a planner gate: pairs planned per drag frame ≤ k × layers changed.
- Add a P4 gate: a stroke on one layer touches a fixed number of surfaces, whatever the
  layer count.

A change that brings back O(layers) work then fails the build, instead of being found a month
later.

## Tier X order

| Item | Payoff | Cost | When |
|---|---|---|---|
| X6 build flags and PGO | 10–20 % everywhere | hours | now, any time |
| X1 hot layer table | every per-layer loop on big stacks | small | with P0/P2 |
| X2 front-to-back and cell maps | the layers-per-tile multiplier | medium | with P5 |
| X5 work stealing | scaling past 12 threads | small | before X2/X3 |
| X7 shuffle + LZ4 | 1.5–2× less I/O | small | with P6 |
| X12 count gates | keeps the rest | small | alongside every phase |
| X3 render graph | replaces five caches, enables X4/X9 | large | after P2 and P4 prove the pieces |
| X4 deadline scheduler | nothing blocks the UI | large | after X3 |
| X9 prepare before acting | first stroke at full speed | small | after P4/X3 |
| X8.1 tiled resources | GPU memory follows the view | medium | with P7 |
| X10 GPU brush | huge brushes on huge canvases | medium | after X3 |
| X11 large pages | fewer TLB misses | small | any time |
| X8.2 D3D12 + DirectStorage | NVMe to VRAM | very large | last |

---

## Expected effect (targets, not promises)

| Scenario | Now | Target |
|---|---|---|
| Open 1 GB `.pcc`, first frame visible | 3.6 s + 2.2 s | < 0.5 s for a frame from the saved pyramid; layers load in the background |
| First full-quality frame, 7,900 layers | 2.9 s | < 0.5 s after P2 and P4, progressive meanwhile |
| Brush or drag on one layer inside 7,900 | 34–39 ms p50, 150–180 ms p95 | under one 60 Hz frame, independent of layer count (P4) |
| Pan or zoom on 30k² × 100 layers | RAM-bound, spill waits | constant memory per view; no level-0 work zoomed out (P7) |
| Allocations per drag frame | ~2,400 calls, ~200 MB | near zero in steady state (P6.1) |

## Risks

- **P4 is the riskiest.** Exact invalidation of cached surfaces is where stale-pixel bugs live.
  Keep each collapse behind its switch, and keep the compose-versus-fresh differential running
  on every layer kind.
- **P5's u16 path changes results at the last bit.** Compare it with float32 per blend mode, and
  keep float32 where they differ visibly.
- **`.pcc` 08 adds chunks.** Older readers must ignore them; newer readers must handle files
  without them.
- **The D3D11 immediate context is single-threaded.** P2.4 pipelines the planning, never the
  submission.
