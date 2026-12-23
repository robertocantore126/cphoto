# cphoto plan: performance up to 30,000 x 30,000 and 10,000 layers

**Architectural goal:** a demand-driven, GPU-accelerated, multiresolution tile evaluation engine with a persistent rendering graph,
selective invalidation, asynchronous scheduling, bounded memory, and an exact path (100% zoom, painting, saving, and export always
produce exact pixels).

**Roadmap:**
1. **Screen-sized GPU canvas and compose thread** *(done)*: 512 MB of view tiles (`compose_view_tiles.c`), whole view tiles made from
   the layers' small copies (`compose_gpu_vtile.c`), a thread of its own for composing (`compose_gpu_thread.c`).
2. **Layer recipes** *(done for Invert, adjustments, Fill, Gaussian Blur, Free Transform)*: a layer's real pixels are always the
   deferred tiles. While they are not there, the graphics card draws the zoomed-out view (1/4 and further) from the layer's recipe
   (`doc_recipe.c`, `compose_gpu_recipe.c`); when they are, `session_pixels_poll` redraws. At 100%, for painting and in files only
   the real pixels count.
3. **Remaining filters on recipes** *(done)*: Box, Motion, Surface and Radial Blur, Unsharp Mask, Distort (Twirl, Pinch, Spherize, Ripple,
   Polar, Shear, Wave, ZigZag), Liquify and Camera Raw. A filter keeps the layer's transparency, and so does its recipe
   (`test_edit_core`). Not compared with the real pixels yet: Liquify and Displace.
   Changing an earlier step of a chain has no command yet: it needs a panel first, so nothing of it is kept in the code.

The only plan in this repository. Written on 2026-12-21; Claude did most of it by 2026-12-22 and removed what is done (see
`git log --grep="Plan "`). What is below is still open.

**Limits, decided by Rob:** documents up to **30,000 x 30,000 px** and **10,000 layers**. Design for that, not for more. Ordinary
documents (about 6,000 px, a few hundred layers with effects) must be just as quick: measure both after every change.

## Working rules

- Read `docs/RULES.md` first. `build.bat` must pass after every item. One commit per item on `main`, with the item number. No push.
- Replace old code, do not keep it beside the new. Do not add `CPHOTO_*` switches.
- Pixels at 100% zoom and in saved or exported files must not change, except where an item says so. Compare with the version before.
- **PSD is out of scope.** Change `psd*.c` only if it no longer compiles.
- When an item is finished, delete it from this file in the same commit.

## The rule: milliseconds, always

**Rob never waits for pixels he cannot see.** A command returns at once, the part on screen is computed first, and the rest is
computed in the background or when something needs it. No progress windows for editing commands.

Aims: a command returns in 16 ms; its result is on screen in 16 ms (50 ms for heavy filters); pan, zoom and brush under 8 ms; first
picture of a document in 100 ms.

## Where cphoto is (2026-12-22)

i5-12400F, 15.8 GB RAM, RTX 3060, one run per case, measured on the engine without the window. "Zoomed out" is the time until the whole
canvas is up to date; it fills in progressively and the old picture stays meanwhile.

| One full 30,000² layer | Before, frozen | Command returns | On screen at 100% | Zoomed out |
|---|---|---|---|---|
| Invert | 5.5 s | 3 ms | 5 to 15 ms | **28 ms** (was 0.8 s) |
| Levels, Hue/Saturation | not measured | 4 to 6 ms | 5 to 16 ms | **40 to 75 ms** |
| Rotate 90° | 10 to 19 s | under 10 ms | not measured again | 0.3 s |
| Fill | 8 s | 4 ms | 47 to 79 ms | **37 to 60 ms** (was 0.3 to 5.5 s) |
| Free Transform | 3.5 s | 10 to 14 ms | 47 to 94 ms | **29 to 42 ms** (was 0.4 to 1.8 s) |
| Crop | not measured | 20 ms | 24 ms | 0.4 s |
| Image Size, Canvas Size | not measured | **0.1 / 0.3 s** | 65 / 93 ms | 0.5 s |
| 16 bit, grayscale | not measured | 17 to 38 ms | 60 ms | 0.5 to 2.5 s |
| Gaussian Blur, radius 4 / 20 / 60 | 42 s | 9 to 14 ms | 0.1 / 0.2 / **1.8 s** | **27 to 39 ms** (was 1.2 to 20 s) |
| Five commands in a row, with blur and transform | not measured | **0.13 s** | 0.13 to 0.16 s | **31 to 35 ms** (was 7 to 20 s) |

| 10,000 layers | GPU, 22,000² | CPU, 30,000² |
|---|---|---|
| First view, complete | **1.8 s** (was 7.8) | **2.5 s** |
| Pan, average / worst | 8 / 20 ms | 1.3 ms |
| Reorder one layer | **66 ms** | **64 ms** |

A real document, 3,806 x 4,978, 228 layers with effects (engine without the window; "all right" is until the effects are the final ones):

| Command | Before | Command returns | All right |
|---|---|---|---|
| Flip, rotate 90° | not measured | 4 to 15 ms | 0.7 s |
| Crop | 1.5 to 4.5 s | 25 to 30 ms | 0.5 to 0.6 s |
| Canvas Size | 1 s | 15 to 25 ms | 0.5 s |
| Image Size 50% | 2 to 3.6 s | 16 to 20 ms | 0.4 s |
| 16 bit, grayscale | 3.6 to 4.1 s | 10 to 40 ms | 1.1 to 2.5 s |
| Rotate by an angle | 8.2 s | 2 to 11 ms | 1.5 s (CPU canvas), 2.1 s (GPU) |

Many layers moved or transformed at once (made-up documents, the engine and the drag view without the window; the limit is the memory
for tiles). While the pointer moves, the graphics card lays three pictures over one another (`app_drag_view.c`), so a frame costs the
same for any number of layers; after the release they stay until the document's own tiles are done:

| | 600 layers, 6 GB | 600 layers, 450 MB | 7,900 layers, 3.5 GB |
|---|---|---|---|
| A frame of the drag, average / worst | 0.2 / 14 ms | 0.2 / 7 ms | 2 / 11 ms |
| Picture there after the press | 66 ms | 59 ms | 55 ms (coarse at first) |
| Release | 10 to 14 ms | 15 to 20 ms (was over 35 s) | 11 to 18 ms (Rob's file: 81 s) |
| The document's own tiles done | 0.5 s | 2.4 to 3.8 s | 3 to 4.2 s, frames up to 35 ms |
| Free Transform: commit returns / done | 4 ms / 0.9 s | not measured | 14 ms / 9 s |

One layer changed again and again, as with a slider (2,048 MB for tiles, times until the picture is right; "ready" is the preparation in
the background after the layer is selected, `compose_gpu_split.c`; for one that is not, the sections of the stack are, `compose_below.c`):

| | Before | First change | Next ones, mean / worst | Ready |
|---|---|---|---|---|
| 7,900 layers, 100% zoom, one of the lower layers | 130 to 420 ms each | 3 to 6 ms | 4 to 7 / 10 ms | 0.2 to 1.3 s |
| 7,900 layers, 25% | 3 to 28 ms | 4 to 6 ms | 3 to 6 / 10 ms | 0.05 to 0.6 s |
| The same at 100%, a layer that is not selected | 166 to 306 ms, worst 486 | 6 to 131 ms, mostly 35 to 60 | 26 to 89 / 102 ms | 1 to 2 s |
| The same at 25%, a layer that is not selected | 10 to 42 ms, worst 757 | 10 to 43 ms | 6 to 45 / 184 ms | not measured |
| 228 layers with effects, a real document | not measured | 0.4 to 6 ms | 1 to 5 / 8 ms | 0.05 s |

Brush, 8,000² document (pen down / worst move; zoomed out it is the same work plus more of the picture to show):

| Soft tip, 100% | Before | Now |
|---|---|---|
| 1,000 px | 10 to 19 / 17 ms | 7 to 11 / 6 ms |
| 2,000 px | 22 to 30 / 18 ms | under 6 / 5 ms |
| 5,000 px | 103 to 134 / 72 ms | 4 to 6 / 5 ms |

Brushes from 256 px paint the tiles on screen, the others become deferred tiles (`paint_late.c`, `test_brush_late`). Zoomed out, 5,000 px:
4 to 20 ms on pen down, 7 to 13 ms per dab, the picture one frame behind in about half of the frames.

Adjustments, fill, filters and Free Transform return in 0 to 22 ms; Save lets Rob continue after 0.1 ms (was 2.4 s).

---

## Part 1: what still holds the window

**1.1 What waits for unfinished effects.** *Code ready, unmeasured:* `session_fx_settle_layers`, `session_fx_settle_range`, and
`session_fx_settle_visible` (`engine_fx_later.c`) are wired into Merge Down, Merge Group, Rasterize Style, Flatten, Copy Merged, Trim,
Export Layer As, Duplicate Merged, and `tool_reads_picture`. An immediate save, Select Subject, and `engine_fx.c` / `llm_api.c` still
call full `session_fx_settle` until measured.

**1.2 Large masks and Smart Objects in Free Transform.** Masks are deferred now; not measured at 30,000².

**1.3 Canvas Size on a full 30,000² layer** returns in 0.04 to 0.3 s, the first time slowest. The cause is not known yet: profile it first.

**1.5 After moving many layers.** Measured with 7,900 layers and 2 GB for tiles (engine without the window): release 11 to 18 ms (was 0.36 to
1.4 s), the document's own tiles done after 2.4 s, no frame over 10 ms meanwhile. The first selection box of a session takes 0.2 to 0.3 s
(was 1.5 to 7 s), the next ones 10 ms; "completely inside" 0.2 s the first time (was 0.8 s). Still open: the 16 ms aim for
the first box, frame times in the
real window, Rob's own file, and `spill_follow` on a PC short of memory. The three pictures are exact only when nothing from the moving layers up blends
otherwise than Normal, adjusts, or is a Photo Look; elsewhere the exact canvas is kept up to 150 ms a picture (from 1,000 layers on the
pictures always). `test_canvas_frames` judges every frame of small documents. With 3,000 of the 7,900 mixed layers moved, those pictures
have wrong colors and the exact canvas takes 1 to 9 s after the release: it reads the tiles of effects, masks and layers back one at a
time, about 1 ms each (`append_layer_list`). Read them ahead on all cores.

**1.5b One way to look at a layer from far.** Done: the processor and the graphics card draw every kind of layer the same zoomed out
(`test_same_from_far`). A tile's small copy (`tile_mini`) is now the average of 4 x 4 pixels, the very copy the card uses, so the card also
takes it from there without unpacking the tile. Left: with thousands of layers in modes like Hard Mix or Hue, a rounding step of 1 can still
grow to 5 to 12 of 255 where the line between the two moves.

**1.5c Ink right after a very big change.** While the whole picture of a document of thousands of layers is being drawn again, a new stroke
appears with it, not before (up to 13 frames after a transform of 4,048 layers). Draw the ink over the kept picture meanwhile.

**1.6 Free Transform right after a blur** returns in 0.13 s at 30,000²: it must know where the pixels end, so the tiles along the
layer's edge are computed first (`scan_deferred`, raster_bounds.c).

**1.7 Blur with a radius of 60 at 100% zoom** took 1.8 s to be on screen before Step 9 (zoomed out: 30 ms). *Code ready, unmeasured:*
`engine_filter.c:filter_defer` now queues deferred tiles intersecting `s->cache.view_rect` via `defer_fill_first` before `defer_fill`.

**1.4 The paint bucket** reads the whole area at once. Measure it at 30,000² first; the flood fill itself has to look at every pixel.

---

## Part 2: the canvas

**2.3 Less memory for the first view.** Measured before Step 6: about 5 GB added to the process with 10,000 layers at 22,000². *Code ready, unmeasured:*
added `G_GPU_LAYER_MB`, `G_GPU_VIEW_MB`, and `G_GPU_UPLOAD_MB` gauges; capped upload batch flushes at 64 tiles (16 MB) and flush D3D11 on
upload ring wrap (`D3D11_MAP_WRITE_DISCARD`) to cap in-flight driver staging copies. Still open: measure the RAM/VRAM split on the
10,000-layer document and report it.

**2.4 Video memory: what is left.** `GPU_ROUTE_PARTIAL` (the lower layers of a tile come from the CPU) has to stay for now: without it the
first view of 7,900 layers took 7 s instead of 1 s and 2 GB more. A change of a lower layer no longer pays for it (`compose_gpu_split.c`,
`test_edit_split`). For a layer that is not selected, such as hiding it in the panel, only its section of the stack is drawn again
(`compose_below.c`, `test_below`): mostly 35 to 60 ms, 131 ms for a large one, the aim is 16 ms. Its share is the section itself, some 40
layers drawn twice. The pictures of the sections fit for about 40 tiles (256 MB); on a 4K screen at 100% part of the tiles goes the old way,
and so do stacks with adjustments or modes other than Normal, Multiply and Screen in every section.
Remaining CPU-only layer cases (`gpu_layer_cpu_reason`): knockout with fx/group/adjustment/background deep knockout, unsupported
blend-if, `blend_interior` with fx, Equalize, unsupported spatial Look, and group fx with `blend_interior`/isolated.

**2.5 The first view of 10,000 layers.** 1.8 s to be complete, the aim is 0.5 s. Show the document's saved preview until then.

**2.6 Small changes should cost little with 10,000 layers.** Measured before Step 4: reordering one layer takes about 65 ms. *Code ready, unmeasured:*
- `cache_ensure_index` (`compose_cache.c`) uses `idx_edit_lo..idx_edit_hi` for in-place root raster edits even outside `edit_active`, and
  `cache_idx_try_struct` (`compose_idx_inc.c`) performs in-place bit shifts on single root insert, remove, and reorder within the same word count.
- `compose_ready.c` pre-filters to visible layers with `may_defer` once per `ready_tiles` call and allows zoomed-out GPU recipes on layers with active effects.
- `compose_gpu_cp.c` (`gpu_cp_update_prefix_fp`) and `compose_gpu_graph.c` (`gpu_graph_sync`) cache per-layer fingerprints and skip
  recomputing unchanged prefixes and Normal runs / backdrop checkpoints. Per-group subtree skipping in `compose_gpu_build_masks` (needs
  a doc-level descendant dirty version to avoid stale bboxes) and incremental-vs-full fuzz verification remain open.

---

## Part 3: filters

**3.1 Filters still refused when the picture does not fit in memory as one buffer** (about 16,000² and more). `filter_ex_needs_full`
(filters_ex.c) minus those in `filter_ex_by_position`, which are done:

| Kind | Filters | How |
|---|---|---|
| Move pixels | Offset, Displace, Lens Correction | work out each tile alone, as Twirl does |
| Cells | Mosaic, Crystallize, Pointillize, Color Halftone, Tiles, Extrude | a margin of one or two cells |
| One value first | Average | one pass to add up, one to write |
| Short reach | Diffuse, Oil Paint, Trace Contour, Wind | a margin equal to the reach; Wind reads along the row |
| Depends on position only | Lens Flare, Lighting Effects | the position is enough; check Lighting's height map |
| Wide blurs | Field, Iris, Tilt-Shift, Path, Spin Blur | exact if possible; otherwise Rob decides, because the look changes slightly |
| Everything | Acid | leave it, with a clear message |

**3.2 Preview only what is on screen.** Filter dialogs compute the visible area at the zoom step shown, from the small copies
(`tile_mini`), and start again when a value changes.

**3.3 Radial Blur zoomed out** took 14 s to be complete at 30,000² before Steps 8.5 & 9 (it fills in progressively). *Code ready, unmeasured:*
Radial Blur now has a GPU recipe preview (`RECIPE_RADIAL_BLUR`) and visible-first `defer_fill_first` tile scheduling.

---

## Part 4: files, after everything else

Opening faster is not a priority (Rob, 2026-12-22): editing comes first.

A mistake here can lose work: check every item before the next one.

**4.2 Do not unpack and compress again when saving.** Read. A tile already compressed in memory is unpacked, then compressed
again for the file. Add a tile kind to the .pcc format for the in-memory form (LZ4 after `spill_shuffle_rgba8`) and write
those bytes as they are, with their checksum. Raise the format version. Older files must still open.

**4.3 Open now, load when needed.** Measured: 10 s for one full layer. Aim: first picture in 100 ms. A tile not yet loaded
is a deferred tile (`tile_new_deferred`, spill.h) whose recipe reads the file, so it can be dropped and read again when memory is short. Hidden layers already load on demand (io_lazy.c). Do the
same for visible layers: show the saved 1/16 copy at once, then load the tiles the view needs, visible ones first, and the
rest in the background. An operation that needs a layer loads it first. Keep the rules of `layer_lazy_take` and
`layer_lazy_share` (doc_reclaim.c): layers that share a source share its tiles, and a layer that is still loading is never
treated as empty.

**4.4 Export and import in bands.** Export already works in bands. Import (`open_flat`, io.c:607) must not need a second full copy of
the picture in memory: 30,000² is 3.6 GB.

---

## Part 5: smoothness, only if the numbers ask for it

Do not start without new measurements from the real app (2.1).

- **Steady frames on 120 to 240 Hz screens.** `Present(0, 0)` shows frames as soon as they are ready. Try a waitable swap chain
  with one frame of delay.
- **Large soft brushes on the card.** What is left: zoomed out the picture is a frame behind for 2,000 px and more, and the soft eraser of
  the Fotox set (the feather sweep) still paints every tile at once.
- **Saving only what changed.** Saving after one stroke writes the whole file (3.7 GB). It needs a new file layout, and it is the
  riskiest change possible in this app. With saving in the background and 4.2 it may not be needed. Rob decides.

---

## Left out on purpose

- Anything only needed above 30,000² or 10,000 layers: a sparse layer index, sparse changed-tile lists, smaller
  layer records.
- Layers that live only in video memory: a lost device or a full card would lose work, and pixels at 100% would no longer be the exact ones.
- DirectStorage and unpacking files on the card: opening is not a priority, and it does nothing for editing.
- A tree of cached pictures over the layers. It can only merge runs of plain Normal layers at the top level, and there are none to speak of:
  the longest is 11 layers in a real document of 228, and 10 in the made-up one of 7,900. Counted on 2026-12-22.
- Making the cached groups on the graphics card. With no cached groups at all, a change takes the same time or less (7,900 layers: 5 to
  8 ms without, 5 to 10 ms with them), so making them faster gains nothing. Measured on 2026-12-22.
- Snapshots of the document in constant time and wide blurs on a coarser grid: both are there (`doc_clone_into`, `eval_tile`).
- Vulkan, DirectX 12 with sparse textures, a new job scheduler, memory-mapped files, predicted pen input: no measurement points to them.
- New features from Rob's list of 2026-12-21 (plugins, scripting, nodes, HDR, CMYK, RAW, new brush kinds, AI,
  collaboration). They need a plan of their own.

---

## Gates that are red for a known reason

These gates differ because the nine window features are now on everywhere (D1). They pass with those
features set to 0. The gates have not been changed yet:

- `test_tree_cache`, `test_engine_plan`: they check a cache that `CPHOTO_GRAPH` replaces.
- `test_perf_counters`: its limits were measured with the features off.
- `test_psd_lazy`: it reads a hidden layer of a .pcc without loading it first.
- `test_cache_fuzz`: was red before this plan was started; green in single runs on 2026-12-22.
- `test_invariants`, `test_chunks`: `CPHOTO_GRAPH` keeps each group at 8 bits per channel, so a pixel on
  screen can differ from the exact result by 1 of 255, and by up to 3 with deeply nested groups.

---

`test_compose_diff` is green but allows 1 of 255: about 100 of its 542 steps differ by that much where a 70% layer is on screen, with
`CPHOTO_GRAPH` on or off. Older than the move work: the layers used to drift out of the picture during the gate, which hid it. Cause
not looked for.

---

## Later: not for this round

These need a decision or a fresh measurement first.

- **Splitting `engine.c`.** It has 2,660 lines and the limit is 800. Do it when no other work touches it.
- **Removing old switches.** About 50 `CPHOTO_*` switches keep older code paths alive. Rob decides which
  new paths are accepted; then the old ones go.
- **Colour profiles, camera rotation and 16-bit PNG/TIFF** when opening and exporting images.
- **Photo Look parity with LightCraft.** The panel exists. Matching the maths is a project of its own.
- **PSD.** Not a priority; see `RULES.md` section 1. Known problems: a damaged file can freeze the app, and
  saving over the open PSD fails.

Older plans, audits and reports are in git history: `git show 0e744ba:docs/<name>`.
