# Review of the performance report: arithmetic, FPS, GPU sync, layer scaling, overlays

Date: 2026-12-14. Source of numbers: the retained outputs `obj/trace-4k.json`,
`obj/trace-7900.json`, `obj/bench-4k.log`, `obj/bench-7900.log`, `obj/census-4k.log`,
`obj/census-7900.log`. No new run was made for this review and no source file changed.
Every `file:line` below was read in this tree.

Short answer: the arithmetic is right, and three of the four concerns are real reporting
or attribution defects, not measurement defects.

---

## 1. Arithmetic

| Line in the report | Sum | Measured | Delta | Verdict |
|---|---|---|---|---|
| 4K chrome redraw | 25.8 + 8.5 + 0.3 = 34.6 ms | 34.59 ms (`ui.frame`) | 0.01 | correct |
| 7,900 overlays | 71.6 + 2.9 + 0.5 = 75.0 ms | 75.00 ms (`ui.frame`) | 0.00 | correct |
| 4K first frame, inside sync | 659.37 + 670.08 + 40.30 + 795.41 = 2165.16 | 2165.17 (`gpu.sync`) | 0.01 | correct |
| 4K first frame | 2165.16 + 47.95 = 2213.11 | 2213.11 (`ui.frame`) | 0.00 | correct |
| 7,900 first frame, inside sync | 2111.70 + 741.21 + 26.54 + 18.76 = 2898.21 | 2898.21 (`gpu.sync`) | 0.00 | correct |
| 7,900 first frame | 2898.21 + 31.09 = 2929.30 | 2929.30 (`ui.frame`) | 0.00 | correct |

All six lines hold. One line does not:

**The "whole run" third item is a residual, not panel time.** The report has
`2303 + 35.3 + 23 = 2361.3` (4K) and `2922 + 97.6 + 23.5 = 3043.1` (7,900). The middle
number is `sum(ui.frame) - sum(canvas.render) - sum(present)`:

- 4K: 2360.86 - 2302.62 - 22.98 = 35.26. Measured `sum(ui.panels)` is **43.46**, and
  `sum(canvas.overlays)` is **9.85**.
- 7,900: 3042.63 - 2921.50 - 23.54 = 97.59. Measured `sum(ui.panels)` is **44.01**, and
  `sum(canvas.overlays)` is **72.90**.

So 97.59 ms is not "panels + overlays". Panels plus overlays alone sum to 116.91 ms, and
`canvas.render + present + panels` already sum to 2988.0 ms of a 3042.6 ms run. The zone
sums overlap or nest across frames. The three-part budget adds up only because the third
number is defined as the remainder. Label it "other frame work (remainder)" and keep it
out of any claim about panel cost.

Same page, same class of defect: the 4K card says `ui.panels ... 25.8 ms` and the 7,900
card says `ui.panels 2.9 ms`, but those are single-frame `ui.panels` values from the
34.6 ms and 75.0 ms frames. They are correct as single-frame values. They are not the
whole-run panel cost.

---

## 2. FPS

The objection is correct. `1000 / latency` is a reciprocal latency. It is not a frame
rate. The report must use four different metrics, and it must not put them in one column.

| Metric | 4K (4096x4096, 4,097 layers) | 7,900 (1500x3000, 7,900 layers) | Source |
|---|---|---|---|
| Initial open latency | 3588.03 ms | 1958.51 ms | `bench-*.log` `open` |
| First canvas composite latency | 2213.11 ms | 2929.30 ms | `trace-*.json` max `ui.frame` |
| Steady-state frame work, median | 0.51 ms | 0.47 ms | `ui.frame`, first frame excluded |
| Steady-state frame work, p95 | 15.62 ms | 9.06 ms | same |
| Steady-state frame work, max | 34.59 ms | 75.00 ms | same |
| Present cost, median | 0.64 ms | 0.73 ms | `present` zone |
| Interaction latency, move drag p50/p95 | 5.70 / 12.22 ms | 38.85 / 147.90 ms | `bench-*.log` `move_drag` |
| Interaction latency, zoom p50/p95 | 31.86 / 54.24 ms | 199.23 / 629.94 ms | `zoom_in_out` |
| Interaction latency, hide/show p50/p95 | 11.69 / 33.01 ms | 48.84 / 59.63 ms | `hide_show` |
| Interaction latency, opacity drag p50/p95 | 10.83 / 12.24 ms | 29.92 / 33.50 ms | `opacity_drag` |
| Sustained FPS in a continuous drag | not measured | not measured | needs a timed run |

Rules for the report:

1. Delete "0.5 FPS" and "0.3 FPS". Write "first canvas composite: 2213 ms" and
   "2929 ms".
2. For a scenario `p50`, write the milliseconds. If a reciprocal is wanted, write
   "1/p50 = 175 ops/s" and say it is a reciprocal, not FPS.
3. Do not derive a frame rate from `ui.frame` without also reporting the interval between
   presents. `ui.frame` is CPU work per frame, and the replay trace has idle gaps. The
   median 0.47-0.51 ms above is frame work, not a 2,000 FPS claim.
4. The steady-state claim that is safe today: during the move drag, 21 of the 24 frames
   after the first in the 7,900 trace cost under 1 ms of CPU frame work, and the median
   is 0.47 ms. The
   first frame is 2,929 ms. Both facts are true and they are not the same metric.

A sustained-FPS number needs one run: hold a continuous drag for 5 s, record the present
timestamps, and report the p50/p95 interval and frames per second over that window.

---

## 3. `gpu.sync` is CPU planning, not a GPU wait

The concern is right to ask. The answer is unambiguous in this tree: **`gpu.sync` never
waits for the GPU.** It is the CPU planner `compose_gpu_sync_view`
(`src/compose_gpu.c:724-783`), and its zone opens at `src/compose_gpu.c:726`.

Evidence that no fence or readback is in the frame path:

- The only GPU-completion waits in `src/` are `WaitForSingleObject` on thread handles
  (`app.c:517`, `app_llm.c:275/332`, `app_transform.c:285`) and one in `app_llm.c`. None
  is in the render path. There is no `D3D11_QUERY_EVENT`, no `GetData`, no fence object
  and no `Flush` in the per-frame path. `ID3D11DeviceContext_Flush` appears only in
  `plat_gpu_res_win32.c:464` (destroy).
- The compute submit `plat_gpu_res_compose_step` (`src/plat_gpu_res_win32.c:668-709`)
  maps two constant buffers, binds resources, calls `Dispatch`, unbinds and returns.
- The present submit `plat_gpu_res_present_view`
  (`src/plat_gpu_res_win32.c:735-769`) does the same for the view shader.
- The only CPU readback is `plat_gpu_res_read_tile` (`plat_gpu_res_win32.c:716`), which
  copies to a staging buffer and maps with `D3D11_MAP_READ`. It is called only from
  `compose_gpu_read_rect` (`src/compose_gpu.c:785-795`), which tests and probes call.
  The view path does not call it.
- The lock is a `CRITICAL_SECTION`, not a GPU wait: `plat_gpu_lock`
  (`src/plat_gpu_win32.c:683`).

What is inside the zone for the two first frames (measured, nested):

| Part | 4K | 7,900 | Code |
|---|---|---|---|
| `gpu.milestone` | 659.37 (288 calls) | 2111.70 (81 calls) | `compose_gpu.c:672-722`, zone at `:682` |
| `gpu.cpu_jobs` | 670.08 (32 calls) | 741.21 (9 calls) | `compose_gpu.c:638-669`, zone at `:640` |
| `gpu.masks` | 40.30 (32 calls) | 26.54 (9 calls) | `compose_proxy.c:728`, zone at `compose_gpu.c:755` |
| `gpu.luts` | 0.01 | 8.53 | `compose_gpu.c:756` |
| remainder, no zone | 795.41 | 18.76 | see below |
| total `gpu.sync` | 2165.17 | 2898.21 | `compose_gpu.c:726` |

Answers to the seven questions:

1. **Are CPU upload conversions necessary on every frame?** There are no "upload
   conversions". `gpu.cpu_jobs` is a *whole-tile CPU composite* plus an upload:
   `upload_cpu_results` calls `compose_gpu_run_cpu_jobs`, which runs `cpu_tile_job`
   (`compose_proxy.c:386-429`, `:431`), then `plat_gpu_res_upload_out_tile`
   (`compose_gpu.c:646`). It runs only when `init_tile_states` found a layer that the
   GPU path cannot do (`tile_needs_cpu`, `compose_gpu.c:465-472`; predicates at
   `compose_proxy.c:527-537`: knockout, non-gray blend-if, equalize/spatial photo-look,
   group FX, pass-through group with a base). One such layer costs the whole 256x256
   tile, not one layer. On 4K that is 670 ms; on 7,900 it is 741 ms.
2. **Are unchanged raster layers uploaded repeatedly?** No, by design. A tile upload
   happens only when the tile sequence differs: `slot_cache_acquire` sets
   `need_upload = (slot.seq != seq)` (`compose_gpu.c:181`), and `ensure_tile_resident`
   returns the cached slot when `gpu_pool_id`, `gpu_tag` and `gpu_seq` all match
   (`compose_gpu.c:232`, `:241`). But `evict_old_slots` bumps `pool_id`
   (`compose_gpu.c:151`), and `pool_id` is part of that test, so one eviction invalidates
   the per-tile hit for every tile: the next touch re-uploads even an unchanged tile.
   Eviction is not hot on these documents (`gpu.evict` 1.75 ms / 2 calls on 4K, 2.58 ms /
   2 calls on 7,900), so this is a correctness-of-cache issue, not the current cost.
3. **Are GPU resources recreated unnecessarily?** No. The target is reused
   (`plat_gpu_res_ensure_target`, `plat_gpu_res_win32.c:603`); slots are pooled and
   reused (`:470-492`); dynamic buffers grow only when capacity is short
   (`ensure_dyn_sbuf`, `:648`). Shader and LUT buffers are created once.
4. **Does `gpu.sync` wait for GPU completion?** No. It submits and returns. The one
   place where a driver call can block is the upload path: `upload_pool_bytes`
   maps a 16 MiB ring buffer or calls `UpdateSubresource`
   (`plat_gpu_res_win32.c:546-563`). That is an implicit driver-side copy, not a fence
   wait, and the zone has no timer around it. It is a candidate for the 795 ms
   remainder, not a proven cause.
5. **Do fences or readbacks force CPU/GPU sync?** No fences. No readback in the view
   path (see above). Readback exists only for tests.
6. **Can uploads and conversions happen asynchronously?** Not now. The whole sync is
   serial on the calling thread: masks, LUTs, CPU jobs, milestones
   (`compose_gpu.c:755-774`). The CPU tile jobs do use `par_for`
   (`compose_proxy.c:431-435`), but the submit loop is serial and the caller waits for
   `compose_gpu_run_cpu_jobs` to return. The GPU dispatch itself is already async; the
   CPU planner is not.
7. **Can unchanged masks be cached?** Per-tile masks are rebuilt on every sync call.
   `compose_gpu_build_masks` walks every layer (`propagate_masks`,
   `compose_proxy.c:699-726`) and calls `eval_layer_mask` per layer
   (`:653-696`). It has two shortcuts only: `ndirty > 64` sets all bits
   (`:735-736`), and `min_root` skips roots below the dynamic checkpoint
   (`:738-745`). No per-layer result is cached across calls. Cost is 40 ms on 4K and
   27 ms on 7,900 for the first frame, so this is not a dominator, but it is O(layers)
   per sync by construction.

Two more facts about the 4K first frame, from the `gpu.sync` notes in the trace
(`compose_gpu.c:757`):

- The route is `route=1` = `GPU_ROUTE_PARTIAL` (`compose.h:312-313`) on both documents.
  The 4K note shows `step=8` and `slots=` rising to **5287** and then staying flat.
  `max_slots_vram` is 60 % of reported VRAM divided by 256 KiB, floor 1024
  (`plat_gpu_res_win32.c:404-406`), against 35,072 pool slots
  (`POOL_CAPS`, `plat_gpu_res_win32.c:295-298`). The census counts 26,531 stored pixel
  tiles on 4K, i.e. 6.5 GiB. They cannot fit. Once the slot cap is reached,
  `alloc_pool_slot` fails (`:470`), `cg->miss` is set, and the tile is composed on the
  CPU in the late pass (`compose_gpu.c:777-781`). That cost lands in `gpu.cpu_jobs`,
  not in a GPU wait.
- The 795 ms remainder has no zone. Inside it: `find_opaque_top_start` per dirty tile
  scans the root list from the top until it finds an opaque layer
  (`compose_gpu.c:517-536`); `plan_checkpoints` hashes every layer
  (`:547-603`); arrays grow and `memset` (`:758-766`); `ensure_target`. Do not assign
  this 795 ms to any one of them yet.

Conclusion for the report: `gpu.sync` at 97-99 % of a *first* frame is a true
measurement of CPU planner time. It is not proof of a GPU bottleneck, and it is not a
per-frame cost: on 4K, 18 of the 92 sync calls in the trace cost 0.1 ms or less and do no
work, because the requested tiles are already at the step.

---

## 4. Layer count and the 3.2x milestone

The 7,900 document is not slower because of its pixels. The census gives the reason:

| | 4K | 7,900 |
|---|---|---|
| Tiles | 256 (16x16) | 72 (6x12) |
| Layers touching one tile: median (max) | 115 (159) | 1,203 (1,383) |
| Stored pixel tiles | 26,531 | 11,533 |
| Mean bbox coverage of a stored tile | 37.2 % | 8.1 % |
| `gpu.milestone`, first frame | 659.37 ms | 2111.70 ms |
| `gpu.milestone` per tile | 2.58 ms | 29.33 ms |

Multiply layers-per-tile by tiles:

- 4K: 115 x 256 = 29,440 layer-tile pairs.
- 7,900: 1,203 x 72 = 86,616 layer-tile pairs.
- Ratio: 2.94.

The milestone ratio is 2111.70 / 659.37 = 3.20. Cost per pair is 22.4 us on 4K and
24.4 us on 7,900 (+9 %). So `gpu.milestone` is close to a constant per (layer, tile)
pair. It is not a per-pixel cost, and the "3.2x" is not a mystery: it is 2.94x more
layer-tile pairs plus a small per-pair penalty.

Does the renderer have O(n) overhead per layer? **Yes, per layer per dirty tile**, in
three places:

1. `append_layer_list` walks the tree and appends one entry per visible layer that
   touches the tile (`compose_gpu.c:474-515`); groups recurse (`:486-501`).
2. `compose_gpu_build_masks` evaluates every layer on every sync call
   (`compose_proxy.c:699-726`, `:653-696`).
3. `find_opaque_top_start` scans roots from the top per dirty tile
   (`compose_gpu.c:517-534`).

Trivial layers are filtered cheaply, but they are still visited: the `layer_mask` bit
test skips an invisible or non-touching layer (`compose_gpu.c:484`), and a lazy layer
with no bounds hit is cut before loading (`compose_proxy.c:671-681`). The loops remain
O(nlayers x ndirty). There is no cached render plan per tile: checkpoints cache the
*composited result* at a layer prefix (`plan_checkpoints`, `compose_gpu.c:547-603`),
not the entry list, and the checkpoint copy itself runs per tile per pass
(`:709-719`).

Also note what the GPU cannot do at all. `gpu_layer_needs_cpu` sends a layer to the CPU
for knockout, non-gray blend-if, equalize or spatial photo-look, group FX, and
pass-through groups with a base (`compose_proxy.c:527-537`). The 7,900 document has
2,593 non-normal blends, 192 groups, 707 adjustments, 643 clipped layers and 1,155
masks (`census-7900.log`). Any tile that touches one of those layers is composed whole
on the CPU (`compose_gpu.c:465-472`, `:605-635`). This is why the 7,900 first frame has
741 ms of `gpu.cpu_jobs` on a document whose whole canvas is 4.5 M pixels.

The measured ranking does not change, but its reason does: group/fill compose is not
only a CPU-compositor cost. On the resident path, layer count multiplies the planner
work per tile and the CPU fallback per affected tile.

---

## 5. Overlays: 71.6 ms is one frame, cause not yet known

Measured, 7,900 trace: `canvas.overlays` has 25 calls. One costs **71.6 ms**, one costs
0.263 ms, one 0.240 ms, and 22 cost 7-40 us. Total is 72.90 ms, so the 71.6 ms frame is
98 % of all overlay time in the run. It is not a steady cost.

That frame is `ui.frame` 75.00 ms: `canvas.render` 0.25 ms, `canvas.overlays` 71.60 ms,
`ui.panels` 2.92 ms. So the canvas had nothing to do and the overlay draw did all the
work. The zone has no child zones and no counters in that frame, so the cause cannot be
attributed from the trace. The report must not say "overlays cost 71.6 ms" without that
qualifier.

What the zone actually does (`app_draw_overlays`, `app_canvas.c:725-745`):

1. `fb_set_clip` to the canvas rect;
2. `draw_pixel_grid` (`:699-723`), only when `show_pixel_grid`, zoom >= 8 and not
   rotated, and then one `fill_rect` per doc pixel row and column in view;
3. `selection_previews` (`:561-624`);
4. the active tool's extra overlays (`app_extra_overlays`, `app_image.c:497-509`:
   crop, perspective crop, transform, transform controls, puppet, type, shapes, pen,
   gradient, guides, search);
5. `brush_cursor` (`:635-697`);
6. `fb_reset_clip`.

Answers to the five overlay questions:

1. **Are selection outlines regenerated from scratch?** The boundary is extracted only
   when the selection changes (`rebuild_sel_boundary`, `app_canvas.c:19-23`, called at
   `:529-532`). The screen-space ant list is rebuilt only when the view changes or the
   selection changes (`rebuild_ants`, `:331-366`; called at `:535` and `:409-412`). The
   per-frame work is `draw_ants`, one store per ant pixel (`:368-375`), not a rebuild.
2. **Are paths tessellated every frame?** The marquee preview is: `ants_line` steps one
   pixel at a time along each edge (`:550-559`), and the ellipse preview uses a fixed 96
   segments (`:581-593`). The lasso preview walks every stored point. There is no
   tessellation cache for the in-progress preview. The committed selection is not
   re-tessellated per frame.
3. **Are guides rebuilt even when unchanged?** `app_guides_draw` redraws guides and the
   grid every frame from the small `g_ux.guides` array (`app_guides.c:64-99`). It does
   not rebuild geometry, and its cost scales with grid spacing and doc size, not layer
   count.
4. **Are thousands of layer boundaries evaluated?** No. There is no layer loop anywhere
   in `app_draw_overlays`. The transform controls box is cached per layer state and
   serial (`app_transform.c:610-635`). Nothing in this zone iterates all layers.
5. **Are overlay geometries uploaded to the GPU repeatedly?** No. Overlays draw into the
   CPU framebuffer (`a->ui.fb`) and the frame is presented from that buffer. The only
   GPU overlay primitive is the brush-cursor circle list
   (`plat_present_add_overlay`, `app_canvas.c:662-677`), a handful of items, and it is
   not used on the CPU path.

So four of the five suspicions are contradicted by the source. The 71.6 ms has to come
from one of the primitives above, most plausibly a large-radius `stroke_circle` in
`brush_cursor` (`:681-687`) or the pixel grid, but this is a hypothesis, not a finding.
Add four sub-zones (`overlay.grid`, `overlay.select`, `overlay.extra`, `overlay.cursor`)
before any optimisation, then reproduce that one frame.

---

## 6. Exact corrections for the report and the HTML page

1. `docs/MEASURE-PERF-2026-12-14.md` and `docs/AUDIT-PERF-2026-12-14.md`: replace every
   "FPS" derived from `1000 / p50` with the latency, or with "1/p50 (reciprocal)".
2. Delete the 0.5 FPS and 0.3 FPS lines. Write "first canvas composite latency".
3. The whole-run rows become: canvas 2302.62 / 2921.50 ms, other frame work
   (remainder) 35.26 / 97.59 ms, present 22.98 / 23.54 ms. Do not label the remainder
   `ui.panels`.
4. Keep the `gpu.sync` shares, but add: "this share holds only for frames that sync
   dirty tiles; the median frame in the same trace is 0.51 ms (4K) and 0.47 ms
   (7,900)".
5. Replace "CPU upload conversion jobs consume 60 % of the frame" with "a whole-tile
   CPU fallback composite (`gpu.cpu_jobs`) is 60 % of that frame".
6. `docs/PERF-FRAME-BREAKDOWN.html` is generated by `obj/gen_frame_html.py`. Change the
   generator labels and values, then regenerate. Do not hand-edit the HTML.

The code-derived ranking in the audit stands. The measured order stands. What changes
is the explanation of the top two items: the 4K first frame is dominated by CPU planning
plus CPU fallback when the resident pool is full, and the 7,900 milestone is dominated
by layer-tile pairs, not by pixels or by a GPU wait.

---

## 7. What to measure next (probes only)

1. Sub-zones in `app_draw_overlays`, then reproduce the 71.6 ms frame.
2. Split the `gpu.sync` remainder: opaque-top scan, entry build, argument growth,
   allocation failure, `ensure_target`.
3. Count in each sync: tiles requested, tiles uploaded, bytes uploaded, `alloc_pool_slot`
   failures, late CPU tiles. This answers question 2 with a number.
4. One 5 s continuous drag with present timestamps, for a real sustained FPS.
5. Count CPU-only layers per document and the tiles they force to the CPU, to size the
   `gpu.cpu_jobs` exposure before changing the fallback design.

---

## 8. How this document was checked

- All `file:line` citations were read in this tree.
- The trace values come from `obj/trace-4k.json` and `obj/trace-7900.json`:
  `ui.frame` totals and percentiles, `gpu.sync` and child zone sums, and the
  `gpu.sync` note text (`tiles`, `step`, `route`, `slots`, `cps`, `dyn`).
- The scenario numbers come from `obj/bench-4k.log` and `obj/bench-7900.log`.
- The layer-per-tile and stored-tile numbers come from `obj/census-4k.log` and
  `obj/census-7900.log`.
- Working tree: this document only. No source edit, no new benchmark run.
