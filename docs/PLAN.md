# cphoto plan: performance at any size

The only plan in this repository. Written on 2026-12-21 from measurements of 20aa000.

**Goal:** the work and memory for a frame depend on what is on screen, never on the size of the canvas or
the number of layers. A 100,000 x 100,000 document with thousands of layers should feel like a small one.

## How to work on it

- Read `docs/RULES.md` first. `build.bat` must pass after every item.
- Work in the order written. Each part needs the one before it, except where it says otherwise.
- One commit per item, with the item number in the message. Commit on `main`: no branches, no worktrees.
- Write code only. Do not write tests or benchmarks: they are done separately, after each part.
- **Stop after each part** and report. The next part starts after the measurements are checked.
- Do not add new `CPHOTO_*` switches unless an item asks for one. Replace old paths, do not add beside them.
- Every new cache counts hits, misses and evictions (RULES 2.4) and has a memory limit.
- Results must stay the same: at 100% zoom and in saved or exported files, pixels do not change.
- **PSD is out of scope.** `psd*.c` changes only if it no longer compiles.
- Line numbers refer to 20aa000. If the code does not match an item, stop on that item and report it.
- When an item is finished, delete it from this file in the same commit.

Each item is marked **Measured** (seen in numbers), **Read** (clear from the code, cost not measured) or
**Check first** (measure before changing anything).

---

## Where cphoto is today

PC: i5-12400F, 15.8 GB RAM, RTX 3060. Window 1920 x 1080. Generated documents, one run per case, so treat
differences under about 20% as noise. "GPU" times are the CPU side of the frame; the card's own time is not
measured yet (item 1.6).

**Canvas size is the main limit. Layer count is mostly fine.**

| Document | Canvas on | First view | Pan, average / worst | Brush move, average |
|---|---|---|---|---|
| 23,000², 200 layers | GPU | 0.13 s | 0.02 / 0.3 ms | 0.04 ms |
| 24,000², 200 layers | **GPU refused** | falls to the CPU | | |
| 100,000², 200 layers | CPU | 1.3 s | 0.25 / 2.4 ms | 0.7 ms |
| 20,000², 5,000 layers | GPU | 0.74 s | 0.6 / 4.6 ms | 1.1 ms |
| 20,000², 10,000 layers | GPU | **3.2 s** | 2.6 / 8.1 ms | 1.4 ms |
| 100,000², 5,000 layers | CPU | **13.9 s** | 0.65 / 6.0 ms | 0.8 ms |
| 300,000², 2,000 layers | CPU | **37.6 s** | 0.4 / 3.4 ms | **8.5 ms** |

One fully painted layer, memory for documents set to 3 GB:

| Operation | 16,000² (1 GB of pixels) | 40,000² (6 GB of pixels) |
|---|---|---|
| Invert | 1.7 s | **53.6 s** (5 times slower per pixel) |
| Gaussian Blur | 3.0 s | not finished in 55 s, setup included |
| Radial Blur, Twirl | **refused**: needs 7.9 GB | refused |
| Free Transform | 0.9 s | not measured |
| Rotate canvas 90° | 2.2 s | not measured |
| Save | 1.8 s | not measured |
| Save again after one stroke | **1.9 s**: writes the whole file again | not measured |
| Open | 0.6 s | not measured |

Already good, leave alone: undo and history (under 0.3 ms before redrawing, about 0 MB per step at 10,000 layers),
the layers panel (draws only visible rows), brushes up to 2,000 px, the memory tiers and scratch file.

## Targets

| | Target |
|---|---|
| Any view change (open, zoom, pan), up to 300,000² and 10,000 layers | something correct on screen in 100 ms, sharp in 500 ms |
| Pan, zoom, brush move | under 8 ms per frame, worst 16 ms |
| Video memory for the canvas | under 1.5 GB, whatever the document size |
| Memory used besides pixels | under 300 MB at 300,000² with 10,000 layers |
| Operation on a layer larger than RAM | same speed per pixel as in RAM, limited only by the disk |
| Any operation over 100 ms | runs in the background, shows progress, can be cancelled |
| Saving after a small edit | time depends on the edit, not on the file |

---

## Part 1: quick fixes

Independent of each other and of the later parts.

**1.1 Do not retry a refused GPU canvas on every frame.** Measured: 8 to 11 ms lost per frame when zoomed out.
Above 8,192 tiles (about 23,000²) `plat_gpu_res_ensure_target` (plat_gpu_res_win32.c:618) refuses, but
`compose_gpu_view_frame` prepares everything again on each frame first. Check the size at the start of
`compose_gpu_view_frame`, before any work, and return false. Part 3 removes the limit itself.

**1.2 Compose coarse levels in coarse tiles.** Measured: 13.9 s and 37.6 s first views.
`cache_update` (compose_cache.c:685) works in lists of full-size tiles even when it draws a level far smaller.
At level 6 each of the 152,881 tiles of a 100,000² document is a separate 4 x 4 pixel job, and each job walks
the layers. When L > 0, group the dirty tiles into 256 x 256 pixel blocks *of level L* and make one job per
block. Visible blocks first. Keep `slice_ms`, `pending`, `bg_dirty` and `lowres` correct for every tile in the block.

**1.3 Use the layer index at coarse levels too.** Read.
`compose_supersampled` (compose.c:730) walks the layers without the index. Give it the union of the index bits
of the tiles its block covers. `tmp_bits[256]` (compose.c:765) also stops working above 16,384 layers: size it
from `idx_words`.

**1.4 Run simple adjustments on all cores.** Measured: 1.7 s for 1 GB.
`adjust_layer` (engine.c:2289) handles tiles one by one. Make the tiles unique first on one thread, in batches
(see 5.1), then process each batch with `par_for`.

**1.5 Run filters in parallel by chunk.** Read.
`apply_filter_chunked` (engine_filter.c:47) runs 512² chunks one after another. Run several at once, with
one set of buffers per worker, reserved together in `spill_reserve_op`. Use `par_serial_nested_begin` inside, as
`smart_tile_worker` does. The output tiles must be made on one thread first. Keep the GPU filter path as it is.

**1.6 Measure the GPU's own time.** Read: RULES 2.2 asks for it and it does not exist.
Add D3D11 timestamp queries around tile upload, composing and presenting. Read them 2 or 3 frames later,
never waiting for them. Show them in the F12 overlay with video memory used and the budget from 3.4.

---

## Part 2: small copies of every layer (needed by Part 3)

Today a zoomed-out view reads full-size tiles and picks a few pixels from each. It loads gigabytes to
draw one screen, and it is why the first view of a big document is slow.

**2.1 A sparse pyramid per layer.** Extend `SurfacePyr` (raster_pyr.c), whose builder `surface_pyr_ensure` is
now empty, from two fixed levels to every level down to one tile. Each level is half the one before, in
normal 256² tiles, and only where the layer has pixels. The cost is about one third more tile memory.
- Average colours weighted by alpha, or edges turn dark.
- Pyramid tiles are ordinary `Tile`s, so they can be packed and spilled. They are cheaper to rebuild than
  to write to disk: evict them first and never write them to the scratch file.
- Same format as the layer (8, 16 or 32 bit, and masks). Shared between history states like other tiles.

**2.2 Keep it current cheaply.** An edited tile marks its parents as stale up to the top. Rebuild a stale tile
only when something reads it, or from a background job when the app is idle. A brush stroke must not wait
for the pyramid: while drawing, update only the level on screen.

**2.3 Use it everywhere a reduced picture is read:** the CPU composer at `t_shift` > 0, thumbnails, the document
preview, transform previews, and the GPU's layer tiles (compose_gpu_mip.c, which builds its own). Remove
the code it replaces.

**2.4 Save levels 4 and up in the .pcc file** in place of today's 1/16 preview, so a document shows a correct
picture before its full tiles are read. Older files must still open.

---

## Part 3: a GPU canvas with no size limit

The biggest change, and the one you will feel most. Today the card holds one full-size tile for **every tile of the
document**: 1.6 GB at 20,000², and above 2 GB the GPU canvas switches off.

**3.1 Address the screen in level tiles.** A view tile is (level, x, y): 256 x 256 *screen-scale* pixels. A level-6
tile covers 16,384 x 16,384 document pixels. A 4K window then needs about 600 tiles at most, at any zoom of any document.
Replace the document-sized `out_buf` with a pool of slots and a small table from view tile to slot. The
shaders (`cs_comp`, `cs_view`) look tiles up in the table. Remove `step` sampling inside full-size tiles.

**3.2 Keep recent view tiles.** Fixed budget (start at 512 MB), least recently used out first, never one that is
visible. Where a tile is not ready, draw the best coarser one that is. The canvas never shows a hole and
never goes back to blurry after being sharp unless its pixels changed.

**3.3 Replace the arrays sized by the document:** `s_ever_step`, `cp_tiles` (10 entries per tile, which would be about
330 MB at 300,000²) and the `nt`-sized loops in compose_gpu*.c and compose_proxy.c. Key them by view tile, in hash tables.

**3.4 Follow the real video memory budget.** Read: the pool size comes from the card's total memory
(`plat_gpu_vram_bytes`), so another program using the card is not seen. Use
`IDXGIAdapter3::QueryVideoMemoryInfo` and its change notification. When the budget falls, free caches in this
order: prefetched tiles, group results, layer tiles that are not visible. Never fail a frame because of it.

**3.5 Upload within a time limit.** Visible tiles first, then the ring around them, then the next zoom level. Stop
uploading when the frame's time is used up and continue in the next frame.

**3.6 Remove what this replaces:** the CPU prefix route (`GPU_ROUTE_PARTIAL`) if everything now fits, the size
check from 1.1, and the `COMP_DENSE_BUDGET` special cases. The CPU composer stays for PCs without a usable
card, in rotated views and for export. It should use the same level tiles, so both paths share one design.

**3.7 Memory committed by the graphics driver.** Check first. A document with 200 layers at 8,000² added 1.5 GB to
the process, and 10,000 layers added 4.3 GB. Find out how much is upload buffers the driver keeps.
Reuse one upload ring and limit what is in flight.

---

## Part 4: document structures that do not grow with canvas x layers

**4.1 A sparse layer index.** Measured: 92 MB at 100,000² with 5,000 layers, 335 MB at 300,000² with 2,000; about
1.6 GB at 300,000² with 10,000. `idx_tiles` (compose_cache.c:237) has one bit for every tile and layer.
Replace it with a sorted list of layers per block of 16 x 16 tiles, only for blocks that have layers, plus one
list for layers that cover everything. Inside a block, check the layer's own tile table.

**4.2 Update the index, do not rebuild it.** Reordering or adding one layer now rebuilds everything (57 ms on
the CPU and 60 ms on the GPU with 5,000 to 10,000 layers). Store layer ids, not positions, so moving a layer changes
nothing in the index.

**4.3 Changed-tile sets instead of whole-canvas arrays.** Measured: 8.5 ms per brush move, 33 ms on pen down and
42 ms on pen up at 300,000². `dirty`, `gpu_dirty`, `pending`, `lowres`, `bg_dirty` and `cell_dirty` have one entry
per tile and are scanned from start to end. Use a two-level bitmap: one bit per tile, and one summary bit
per 64 tiles. "Everything changed" is a single flag.

**4.4 Work per frame with many layers.** With 10,000 layers each edit still walks all of them for fingerprints
(`plan_checkpoints`, `compose_gpu_build_tree`, `doc_hot_ensure`). Keep one fingerprint per group, and update
only the changed layer and its parents.

**4.5 Smaller layers.** Read: a `Layer` takes 4,776 bytes, 3,680 of them adjustment settings that most layers do not use.
Keep `Adjust` in a shared block allocated only when a layer has one. Do the same in the file (item 6.1).

---

## Part 5: operations on layers larger than RAM

**5.1 One driver for every whole-layer operation.** Measured: Invert is 5 times slower per pixel at 6 GB.
The likely cause (check first with the tracer) is that once memory is full, tiles are compressed and written one at
a time while the operation waits. Write one function that takes a layer, an output and a per-tile function with its margin, and:
- works in batches that fit the budget, in tile order, all cores inside a batch;
- reads the next batch ahead while the current one runs;
- marks finished tiles as the first to evict;
- reports progress and stops between batches when cancelled, leaving the document as it was.

Then move Invert, adjustments, `apply_filter_chunked`, fill, flatten, merge, rotate, resize, mode and depth changes to it.

**5.2 Faster eviction.** Let several workers compress at once while an operation runs. Write tiles to the
scratch file in blocks of 1 to 4 MB, not one by one. Read runs of neighbouring tiles in one request, with several
requests in flight.

**5.3 Filters that need the whole picture.** Measured: refused at 16,000² (32 bytes per pixel).
`filter_ex_needs_full` (filters_ex.c:117) lists 31. Split them:
- *Move pixels around* (Twirl, Pinch, Polar, Ripple, Shear, Spherize, Wave, ZigZag, Offset, Displace, Lens
  Correction): run per output tile and read the source through a tile reader, as Free Transform does.
- *Cells* (Mosaic, Crystallize, Pointillize, Color Halftone, Tiles, Extrude): a margin of one or two cells is enough.
- *One value first* (Average): one pass to add up, one to write.
- *Wide blurs* (Radial, Field, Iris, Tilt-Shift, Path, Spin): read far samples from the pyramid of Part 2.
  Small visual differences are expected here: ask Rob before replacing the exact version.
- *The rest* (Wind, Oil Paint, Diffuse, Trace Contour, Lens Flare, Lighting, Acid): decide one by one. Report any
  that really need everything.

**5.4 Do not block the window.** Filters, whole-layer operations and opening files run on the window's
thread now. Run them on a copy of the document's layer in a worker. Show progress and Cancel after 200 ms. Allow
pan and zoom meanwhile. Other edits wait until it ends. When it ends, put the result in as one history step.

**5.5 Preview only what is visible.** Filter dialogs compute the visible area at the level on screen, from the
pyramid, and start again when a value changes. The full result is computed only on OK.

---

## Part 6: files

**6.1 A .pcc format made of parts.** Measured: 1.9 s and 1 GB written after a single stroke.
New version: tiles are appended in blocks, and one directory at the end of the file lists every layer and where
its tiles are. Saving writes only new tiles and a new directory. The file's header has two slots, written in
turn, with a checksum: if the PC stops while saving, the previous save still opens. Older versions still open.
- When over 30% of the file is no longer used, write it again completely, in the background.
- Save As, and saving over a file opened by another window, always write a complete file.

This is where a mistake loses work. Do it alone, in small commits, and stop for a check after it.

**6.2 Save in the background.** Take a snapshot (it costs nothing), save it in a worker, and let the user
continue. "Saved" refers to the snapshot. Closing the app waits for it. Autosave uses the same path.

**6.3 Open at once, load when needed.** Only hidden layers load on demand now; visible ones are read completely.
Read the directory, show the saved pyramid levels, and load full tiles when a view or an operation needs
them. A tile not yet loaded points to its place in the file. It can then also be dropped without being
written to the scratch file, because the file already has it.

**6.4 PNG, TIFF and JPEG in bands** in both directions, with compression on several cores where the format
allows it. Export already writes in bands. Import must not need a second full copy in memory.

---

## Part 7: smoothness

Check first, all of it: measure in the real app with 1.6 before changing anything. Do only what the numbers support.

**7.1 Steady frames on 120 to 240 Hz screens.** The window now presents as soon as it can (`Present(0, 0)`).
Use a waitable swap chain with one frame of delay, and draw at most once per screen refresh.

**7.2 Very large brushes.** Measured: 64 ms on pen down and up to 20 ms on a move at 5,000 px; 12 ms and 3 ms at
2,000 px. While drawing above about 1,500 px, paint the level on screen first and the full pixels in a job.

**7.3 Drawing without waiting for the canvas.** Pen samples go to a queue read by a painting worker. The window
thread only shows results.

**7.4 Predicted pen position.** A short predicted end of the stroke, drawn only on screen and replaced at the
next frame. Off by default. Try it only if 7.1 and 7.3 do not make the delay small enough.

**7.5 First view of 10,000 layers.** Measured: 3.2 s. Parts 2 to 4 should fix it. Measure again before more work.

---

## Order and size

| Part | Depends on | Size | What Rob notices |
|---|---|---|---|
| 1 Quick fixes | nothing | small | big documents open much faster |
| 2 Pyramid | 1 | medium | zoomed-out views are fast and look better |
| 3 GPU canvas | 2 | **large** | no more limit at 23,000² |
| 4 Structures | 3 | medium | 300,000² and 10,000 layers feel light |
| 5 Large operations | 1 (5.3 and 5.5 need 2) | large | filters work on any size, nothing freezes |
| 6 Files | 2 | **large, risky** | instant save and open |
| 7 Smoothness | 3 | small to medium | steadier drawing |

---

## Topics considered and left out

From Rob's list of 2026-12-21. Most of the performance topics are in the parts above or already exist.

- **Already there:** copy-on-write tiles, packed and disk-backed tiles, shared duplicate tiles, partial redraw, job
  priorities, history that shares pixels, crash-safe saving, autosave, a list that draws only visible layers,
  pressure, tilt, rotation and all recorded pen points, the built-in profiler (F12, Ctrl+Alt+P).
- **Not worth it now:** Vulkan, DirectX 12 or Metal (the limits are in our design, not in D3D11; one graphics
  path is easier to make fast); a work-stealing or lock-free scheduler (no measurement shows waiting there);
  an infinite canvas (300,000² with a sparse canvas covers it); memory-mapped files (6.3 does the same with
  control over memory); automatic quality changes beyond the coarser level shown while dragging.
- **Features, not performance:** plugins, scripting, node editing, new brush types, wet media, HDR, CMYK, RAW,
  AI tools, command palette, dockable panels, collaboration. They need a plan of their own.

---

## Gates that are red for a known reason

These gates differ because the nine window features are now on everywhere (D1). They pass with those
features set to 0. The gates have not been changed yet:

- `test_tree_cache`, `test_engine_plan`: they check a cache that `CPHOTO_GRAPH` replaces.
- `test_perf_counters`: its limits were measured with the features off.
- `test_psd_lazy`: it reads a hidden layer of a .pcc without loading it first.
- `test_invariants`, `test_chunks`: `CPHOTO_GRAPH` keeps each group at 8 bits per channel, so a pixel on
  screen can differ from the exact result by 1 of 255, and by up to 3 with deeply nested groups.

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
