# cphoto plan: performance up to 30,000 x 30,000 and 10,000 layers

The only plan in this repository. Written on 2026-12-21 from measurements of 20aa000.

**Limits, decided by Rob:** documents up to **30,000 x 30,000 px** and **10,000 layers**. Design for that, not for more.
Larger files must keep opening as they do today, but no work is done for them.

In numbers: 13,924 tiles per full layer, 3.5 GB of pixels per full 8-bit layer. Four full layers are already
more than this PC's memory (15.8 GB).

## Instructions for Gemini

- Read `docs/RULES.md` first. `build.bat` must pass after every item.
- Work in the order written. One commit per item on `main`, with the item number in the message. No branches,
  no worktrees, no push.
- Write code only. Do not write or change tests or benchmarks: they are done separately.
- **Stop at the end of each part** and report: what changed, where, what you left out, what you are unsure about.
  Do not start the next part until told to.
- Replace old code, do not keep it beside the new. Do not add `CPHOTO_*` switches.
- Pixels at 100% zoom and in saved or exported files must not change, except where an item says so.
- A new cache has a memory limit and counts hits, misses and evictions (RULES 2.4).
- A function that can run on a worker must not touch the window, `Session` or `Document` fields that the window's
  thread can change. Give it a snapshot (`doc_clone`) or a `Surface` clone: both share pixels and cost nothing.
- **PSD is out of scope.** Change `psd*.c` only if it no longer compiles.
- Line numbers refer to 20aa000. If the code does not match an item, stop on that item and report it. Do not guess.
- When an item is finished, delete it from this file in the same commit.

**Measured** means seen in numbers. **Read** means clear from the code, but its cost is not measured.

---

## Where cphoto is today, at the limits

i5-12400F, 15.8 GB RAM, RTX 3060, generated documents, one run per case. Treat differences under 20% as noise.
The aims are set again after Part 1, from new measurements.

One fully painted 30,000² layer (3.5 GB of pixels), 3 GB of memory for documents. **This is the biggest problem.**

| Operation | Today | With item 1.1 tried in a test copy | Aim |
|---|---|---|---|
| Rotate canvas 90° | **46 s** | 17 s | 8 s |
| Gaussian Blur | **42 s** | 32 s | 15 s |
| Flatten | **27 s** | not tried at this size | 5 s |
| Save | **21 s** (15 s after a single stroke) | not tried | in the background |
| Invert | **20 s** | not tried at this size | 3 s |
| Open | 10 s | not tried | picture in 1 s |
| Free Transform | 9.5 s | not tried | 6 s |
| Radial Blur, Twirl, 29 other filters | **refused** | the same | they work |

10,000 layers of 4 tiles each:

| | 22,000² on the GPU | 30,000² on the CPU (GPU refused) | Aim |
|---|---|---|---|
| First view | **5.6 s** | **2.9 s** | 0.5 s, first picture in 0.1 s |
| Pan, average / worst | 6.5 / 12 ms | 2.3 / 21 ms | under 8 / 16 ms |
| Brush move, average / worst | 4.9 / 11.5 ms | 4.9 / 7.4 ms | under 4 / 8 ms |
| Reorder one layer | 61 ms | **95 ms** | under 16 ms |
| Memory added by the first view | **5.2 GB** | 0.04 GB | under 1.5 GB |

Good already, do not touch: history and undo (under 1 ms before redrawing, about 0 MB per step), the layers
panel, the layer index's size (17 MB), brushes up to 2,000 px, crash-safe saving.

---

## Part 1: work on layers that do not fit in memory

Why it is slow (measured on a 16,000² layer with 850 MB allowed): nothing is written to disk and only 1 to 2 of
12 cores are busy. When memory is full, **one thread** compresses tiles one after another, sleeping between
rounds, and the workers sleep while they wait. The same tiles are compressed and unpacked several times: 13,600
compressions for a rotation that reads 3,969 tiles and writes as many.

**1.1 Compress tiles on several cores.** Measured in a test copy: rotate 17.6 to 21 s became 4.7 s, Invert 7.6 to
11.8 s became 3.8 s, blur 14.4 s became 8.6 s, Flatten 5.7 s became 3.9 s.
The test copy was only timed. It has not been through the gates.
In `sweep_ex` (spill.c:590), except when it runs for the window's thread (`mode == 3`):
- collect up to 64 tiles, not 32, and run `evict` + `tile_release` on them with `par_for`. Each item first checks
  that memory is still above the target. Add up the freed bytes with `plat_add64`;
- drop the limit of 256 tiles or 4 ms per round. Keep the 2 ms limit for the window's thread;
- keep one sweep at a time (`g_sweeping`), and keep `g_reg_lock` only around choosing the tiles.

`work_buf` and `shuf_buf` must stay one per thread. When the user is only painting or panning, the evictor's work
must have a lower priority than the frame's jobs (`JOB_PRIO_*`).

**1.2 Wait for memory without sleeping.** Read. In `maybe_evict` (spill.c:216) a worker that finds a sweep already running
calls `plat_sleep(1)`, which on Windows can last much longer than 1 ms. Let it help with the running sweep, or wait on
an event set when memory is back under the budget. The window's thread never waits.

**1.3 Do not create all output tiles in advance.** Read. `compose_doc_to_surface_par` (engine.c:2166, Flatten) makes
every output tile before it computes the first one: 3.5 GB of empty tiles are pushed through memory, compressed, and
unpacked again. Make the tiles in batches (1.4). Look for the same pattern in the code 1.4 moves.

**1.4 One driver for operations on a whole layer.** Write it once, in its own file, for L2 and above. It takes the
input surface, the output surface, the list of output tiles, a per-tile function and the margin that function reads.
- It works in batches. A batch and its inputs use at most a quarter of the memory budget. All cores work inside a batch.
- Output tiles are made on the calling thread at the start of each batch, then filled in parallel.
- After a batch, mark its output and the input tiles no longer needed with `tile_mark_cold`, so they are the first
  to go. That stops the same tile being compressed several times.
- The order follows the input: for a rotation, go through the output so that the input is read in rows of tiles.
- It checks for cancel and reports progress between batches. When cancelled, the document stays as it was.

Move to it, one commit each: Invert and Desaturate (`adjust_layer`, engine.c:2289, now one tile at a time on one
core), `apply_filter_chunked` (engine_filter.c:49, now one chunk at a time), Flatten and merges, canvas rotation
and flips, image resize, mode and bit depth changes, fills.
In filters, each worker has its own buffers, reserved together with `spill_reserve_op`, and calls
`par_serial_nested_begin` like `smart_tile_worker` (engine_smart_tiles.c:129). Leave the GPU filter path as it is.

**1.5 Do not block the window.** Read: filters and whole-layer operations run on the window's thread.
Run the operations of 1.4 on a worker, on a clone of the surface. After 200 ms show progress with Cancel. Pan
and zoom keep working. Commands that change the document wait until it ends. The result goes in as one history step.
Closing the document or the app cancels it first.

*Stop here and report.*

---

## Part 2: the canvas

**2.1 Measure the GPU's own time.** Read: RULES 2.2 asks for it and it does not exist. Add D3D11 timestamp queries
around upload, composing and presenting. Read them 2 or 3 frames later and never wait for them. Show them in the F12
overlay, with the video memory in use.

**2.2 Fill the 1/4 and 1/16 copies of each layer.** `SurfacePyr` (raster_pyr.c:45) already has these two levels, but
`surface_pyr_ensure` is empty. Zoomed out, the app now reads full tiles and uses a few of their pixels: with several
full layers it unpacks gigabytes for one screen. A 30,000² layer is 1,875² at 1/16, so two
  levels are enough: steps 32 and 64 read the 1/16 level.
- Average colours weighted by alpha, or edges turn dark. Same format as the layer, masks included.
- Build a tile when it is first needed, or on a worker when the app is idle. An edit marks only the tiles above it as
  stale. A brush stroke never waits for them.
- They are ordinary tiles, but cheap to make again: when memory is short, drop them first instead of compressing them.
- Use them in the CPU composer at `t_shift` >= 2, in thumbnails, in transform previews and in `gpu_mip_prepare`
  (compose_gpu_mip.c). The 1/16 level is already saved in .pcc files: load it from there.
- Zoomed-out views may change slightly here (averaged instead of picked pixels). That is intended.

**2.3 A GPU canvas at 30,000².** Measured: it works at 23,000² and is refused at 24,000².
`plat_gpu_res_ensure_target` (plat_gpu_res_win32.c:618) reserves a full-size tile of video memory for **every tile of the
document**: 3.6 GB at 30,000², over its limit of 2 GB. Then every zoomed-out frame loses about 11 ms trying again.
Replace the document-sized `out_buf`:
- A view tile is (step, x, y): 256 x 256 pixels *at the zoom step shown* (1, 2, 4 ... 64). At step 16 it covers
  4,096 x 4,096 document pixels, so a whole 30,000² canvas is 64 view tiles.
- View tiles live in a pool with a fixed budget of 512 MB, least recently used out first, never a visible one. A small table
  gives each view tile's slot to `cs_comp` and `cs_view`.
- When a view tile is not ready, draw the best other step that covers it. Never a hole, and never back to blurry after
  sharp unless the pixels changed.
- An edit marks the view tiles it touches, at all steps, as stale.
- Move to the same key everything that is now stored per document tile: `s_ever_step` (compose_proxy.c:202), the
  checkpoints (`cp_tiles`, compose_gpu.c:529), the live transform and the Photo Look pass. Do this as separate commits.

This is the largest item. Do it in steps that each build and draw correctly.

**2.4 Less memory for the first view.** Measured: 5.2 GB added to the process with 10,000 layers at 22,000². First find
what it is (layer tiles in the pool, the output buffer, or upload copies kept by the graphics driver) and report the
split. Then: send uploads through the one 16 MB ring, limit what is in flight, and wait for the GPU between large
groups while no frame is due.

**2.5 Follow the real video memory budget.** Read: the pool's size comes from the card's total memory
(`plat_gpu_vram_bytes`), so other programs using the card are not seen. Use `IDXGIAdapter3::QueryVideoMemoryInfo`.
When the budget drops, free prefetched tiles, then group results, then layer tiles not visible. If all layers do not
fit, keep only what the view needs. Then remove the route that composes lower layers on the CPU (`GPU_ROUTE_PARTIAL`).

**2.6 First view with 10,000 layers.** Measured: 5.6 s on the GPU, 2.9 s on the CPU.
- CPU: `cache_update` (compose_cache.c:685) makes one job per full-size tile even when the level shown is 1/16, so 13,924
  tiny jobs each walk all the layers. When L > 0, group the tiles into blocks of 256 x 256 pixels of level L.
  Keep `pending`, `bg_dirty`, `lowres` and `slice_ms` correct for every tile of the block.
- CPU: `compose_supersampled` (compose.c:730) ignores the layer index. Give it the union of the index bits of its tiles.
- GPU: with 2.2 and 2.3, only small layer copies are uploaded. Show the document's saved preview until the first complete
  picture is ready.

**2.7 Small changes should cost little with 10,000 layers.** Measured: reordering one layer takes 61 to 95 ms.
- `cache_ensure_index` (compose_cache.c:235) is rebuilt when a layer is moved, added or removed. Shift the bits in the
  affected range instead.
- `plan_checkpoints` (compose_gpu.c:529) and `compose_gpu_build_tree` (compose_proxy.c:546) go through all layers after
  each edit. Keep one fingerprint per group and update only the changed layer and its parents.

*Stop here and report.*

---

## Part 3: filters that are refused

**3.1 Filters that need the whole picture.** Measured: refused at 16,000² (7.9 GB needed; 27 GB at 30,000²).
`filter_ex_needs_full` (filters_ex.c:117) lists 31. Use the driver of 1.4 and remove each from the list as it is done:

| Kind | Filters | How |
|---|---|---|
| Move pixels | Twirl, Pinch, Polar, Ripple, Shear, Spherize, Wave, ZigZag, Offset, Displace, Lens Correction | for each output tile, read the source at the computed positions, as Free Transform does |
| Cells | Mosaic, Crystallize, Pointillize, Color Halftone, Tiles, Extrude | a margin of one or two cells |
| One value first | Average | one pass to add up, one to write |
| Short reach | Diffuse, Oil Paint, Trace Contour, Wind | a margin equal to the reach; Wind reads along the row |
| Depends on position only | Lens Flare, Lighting Effects | the position is enough; check Lighting's height map |
| Wide blurs | Radial Blur, Field, Iris, Tilt-Shift, Path, Spin Blur | below |
| Everything | Acid | leave it, and give a clear message with the largest size that works |

The result must be the same as the whole-picture version, tile edges included. For the wide blurs, first list which can be
exact with a margin or a position-based read. For the others **do not decide alone**: reading far samples from the
smaller copies (2.2) changes the look slightly, and Rob must agree first.

**3.2 Preview only what is on screen.** Filter dialogs compute the visible area at the zoom step shown, from the smaller copies,
and start again when a value changes. The full result is computed on OK, in the background (1.5).

*Stop here and report.*

---

## Part 4: files

**4.1 Save in the background.** Measured: 21 s with the window frozen. Take a snapshot (`doc_clone`), save it on a worker, and let the
user continue. "Saved" refers to that snapshot: edits made meanwhile stay unsaved. A second Save waits for the first.
Closing the app waits, with progress. Share the code with autosave (app_autosave.c), which already does this, including
its handling of Move offsets and changed Smart Objects. Keep the write to a temporary file and the final replace as they are.

**4.2 Do not unpack and compress again when saving.** Read. A tile already compressed in memory is unpacked, then compressed
again for the file. Add a tile kind to the .pcc format for the in-memory form (LZ4 after `spill_shuffle_rgba8`) and write
those bytes as they are, with their checksum. Raise the format version. Older files must still open.

**4.3 Open now, load when needed.** Measured: 10 s for one full layer. Hidden layers already load on demand (io_lazy.c). Do the
same for visible layers: show the saved 1/16 copy at once, then load the tiles the view needs, visible ones first, and the
rest in the background. An operation that needs a layer loads it first. Keep the rules of `layer_lazy_take` and
`layer_lazy_share` (doc_reclaim.c): layers that share a source share its tiles, and a layer that is still loading is never
treated as empty.

**4.4 Export and import in bands.** Export already works in bands. Import (`open_flat`, io.c:607) must not need a second full copy of
the picture in memory: 30,000² is 3.6 GB.

*Stop here and report.* A mistake in this part can lose work, so every item is checked before the next one.

---

## Part 5: smoothness, only if the numbers ask for it

Do not start without new measurements from the real app (2.1).

- **Steady frames on 120 to 240 Hz screens.** `Present(0, 0)` shows frames as soon as they are ready. Try a waitable swap chain
  with one frame of delay.
- **Brushes over 2,000 px.** Measured: 64 ms on pen down and up to 20 ms per move at 5,000 px.
- **Saving only what changed.** Saving after one stroke writes the whole file (3.7 GB). It needs a new file layout, and it is the
  riskiest change possible in this app. With 4.1 and 4.2 it may not be needed. Rob decides.

---

## Left out on purpose

- Anything only needed above 30,000² or 10,000 layers: a sparse layer index, sparse changed-tile lists, smaller
  layer records.
- Vulkan, DirectX 12, a new job scheduler, memory-mapped files, predicted pen input: no measurement points to them.
- New features from Rob's list of 2026-12-21 (plugins, scripting, nodes, HDR, CMYK, RAW, new brush kinds, AI,
  collaboration). They need a plan of their own.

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
