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

## The rule: milliseconds, always

**Rob never waits for pixels he cannot see.** A command returns at once, the part on screen is computed first, and
the rest is computed in the background or only when something needs it. No progress windows for editing commands.

| At 30,000² and 10,000 layers | Aim |
|---|---|
| Any editing command returns | **under 16 ms** |
| Its result on screen: adjustments, Invert, rotate, flip, fill, merge, simple filters | **under 16 ms** |
| Its result on screen: blurs and other heavy filters | **under 50 ms** |
| Pan, zoom, brush move | **under 8 ms**, worst 16 ms |
| Undo, redo, hide, reorder | **under 16 ms**, redraw included |
| Save: until Rob can continue | **under 16 ms**, writing goes on in the background |
| Open: first picture | **under 100 ms** |
| First view with 10,000 layers: first picture | **under 100 ms**, complete in 500 ms |

The time to finish *all* 900 million pixels is still seconds when memory is short. It must never be felt.

---

## Where cphoto is today, at the limits

i5-12400F, 15.8 GB RAM, RTX 3060, generated documents, one run per case. Treat differences under 20% as noise.

One fully painted 30,000² layer (3.5 GB of pixels). The window is frozen for the whole time. Measured with 3 GB allowed for documents,
which is what several full layers feel like with the app's default of about 7.5 GB on this PC. The prototype is explained in Part 1.

| Command | Today, window frozen | Prototype: command returns | Prototype: one screen of result |
|---|---|---|---|
| Rotate canvas 90° | **46 s** | **1.6 ms** | **1 to 7 ms** |
| Invert | **20 s** | **1.4 ms** | **under 2 ms** |
| Gaussian Blur | 42 s | not tried | today 60 ms for 2,048² |
| Flatten | 27 s | not tried | today 10 ms for 2,048², one layer |
| Free Transform | 9.5 s | not tried | today 250 ms for 2,048² |
| Save | 21 s | not tried | |
| Open | 10 s | not tried | |
| Radial Blur, Twirl, 29 other filters | refused | not tried | |

With one layer and the default memory it is less extreme: a 16,000² test with the same proportions gives about 9 s for Invert
and rotate, 2 s for Flatten and 12 s for blur at 30,000².

10,000 layers of 4 tiles each:

| | 22,000² on the GPU | 30,000² on the CPU (GPU refused) | Aim |
|---|---|---|---|
| First view | **5.6 s** | **2.9 s** | first picture 100 ms, complete 500 ms |
| Pan, average / worst | 6.5 / 12 ms | 2.3 / 21 ms | under 8 / 16 ms |
| Brush move, average / worst | 4.9 / 11.5 ms | 4.9 / 7.4 ms | under 4 / 8 ms |
| Reorder one layer | 61 ms | **95 ms** | under 16 ms |
| Memory added by the first view | **5.2 GB** | 0.04 GB | under 1.5 GB |

Good already, do not touch: history and undo (under 1 ms before redrawing, about 0 MB per step), the layers
panel, the layer index's size (17 MB), brushes up to 2,000 px, crash-safe saving.

---

## Part 1: deferred tiles

**The idea.** A command does not compute pixels. It makes a new layer surface whose tiles only hold a *recipe*: which
function to run on which input. A tile is computed the first time something reads it. Drawing reads only the visible
tiles, so only those are computed at once.

**It works.** A prototype in `E:\cphoto-lazy` (`src/spill.h`, `src/spill.c`, `probe/l.c`) did this for Invert and rotate. 40,000
random pixels per run were compared with the correct result: 0 wrong. All pixels of a 20,000² layer took 150 ms when memory was enough, and of
a 30,000² layer 6 to 11 s when it was not, in the background. It is only a prototype: it computes tiles without drawing them on
screen, and has no GPU, no zoomed-out view, no gates, and 8-bit RGBA only.

**1.1 Deferred tiles in `spill.c`.** Almost every read of pixels goes through `tile_pin`, which calls `load` (spill.c:355).
```c
typedef struct TileRecipe {
	volatile long refs;
	void (*fn)(void *ctx, int tx, int ty, uint8_t *out);
	void (*free_ctx)(void *ctx);
	void *ctx;               /* parameters and clones of the input surfaces */
	bool cheap;              /* faster to compute again than to compress */
} TileRecipe;
Tile *tile_new_deferred(size_t len, TileRecipe *r, int tx, int ty);   /* no pixel memory */
```
- `load`: data, uniform, packed and scratch copies first, then the recipe.
- **Cheap recipes are kept after computing.** When memory is short, `evict` just frees such a tile's pixels. It never compresses
  them. This is what makes full layers light: Invert on 3.5 GB costs almost no memory.
- Other recipes are released once the tile is computed, so their inputs can be freed.
- `tile_pin_mut` and `tile_pin_mut_discard` release the recipe: the pixels are now the tile's own.
- `tile_release` releases it. The last tile frees the context, possibly on any thread.
- If memory for computing is refused, the tile fails like an unreadable scratch tile does: never silently blank.

**Rules for a recipe function.** Breaking one gives wrong pixels or a deadlock:
- It reads only its context, which never changes: clones of surfaces, copies of parameters. Never `Session`, never the live document.
- It runs on one thread. No `par_for`, no waiting for a job. It can run on any thread, the window's included.
- It can run *in the middle of* composing, when a composer pins a tile. So it must not use the composer's per-thread buffers
  (`compose_scratch`, `scratch_get`), nor `work_buf` or `peek_buf`. Use `job_arena_mark` / `alloc` / `reset`, or its own memory.
- Its input may be deferred too. That is a chain, never a loop. Store the depth. At depth 8, compute the oldest level in the
  background first, and let a new command on that layer wait for it.

**1.2 The background filler.** One low-priority job computes the tiles that are not cheap, nearest to the view first. It stops
at once for a frame, a brush stroke or a new command, and uses at most half of the free budget. It takes its own reference to the
surface, so undo, closing or a new edit never wait for it. The status bar shows a small "working" sign while it runs. To cancel, undo.

**1.3 Move the commands to it**, one commit each, in this order:
1. Invert, Desaturate and every adjustment applied to pixels (`adjust_layer`, engine.c:2289, and the adjustment dialogs). Cheap. A selection is
   cloned into the context. Two adjustments in a row on one layer can share one recipe.
2. Flip, rotate by 90° and 180°, crop and canvas size (`rotate_surface_90`, engine_image.c). Cheap. Masks and the selection too.
3. Fill, clear and gradients.
4. Flatten, merge and stamp (`compose_doc_to_surface_par`, engine.c:2166). The context is a `doc_clone`. It needs its own composer buffers.
5. Filters that read a margin (`apply_filter_chunked`, engine_filter.c:49): one recipe per output tile. On the GPU path, compute the
   visible tiles together.
6. Free Transform, image resize, mode and bit depth.

Take care of these in each:
- **Which tiles exist** must be known without computing: the input's tiles, grown by the margin. Do not call `surface_prune` in the command. The filler
  removes empty tiles later.
- **Bounds:** `surface_content_bounds` reads pixels. After a pointwise or rotate command pass on the known bounds.
- **History size:** `surface_delta_bytes` (engine.c:293) counts every tile as full. Count a deferred tile as 0, or undo steps are thrown away.
- **Uniform tiles:** for a pointwise command compute the one value at once, without a recipe.
- Exact results: the same pixels as today, byte for byte.

**1.4 The same when zoomed out.** Seeing a whole 30,000² layer reads all of its tiles, so deferring alone does not help there.
`SurfacePyr` (raster_pyr.c:45) already has 1/4 and 1/16 copies of a layer, but `surface_pyr_ensure` is empty. A 1/16 copy of a full layer
is 64 tiles.
- Fill them: average colours weighted by alpha, same format as the layer, masks too. Build on first need or when idle. An edit marks
  only the tiles above it as stale. A brush stroke never waits for them. When memory is short, drop them first. Load the 1/16 level from the .pcc
  file, where it is already saved.
- **A command also makes deferred 1/4 and 1/16 copies**, by running the same function on the input's copies. A blur radius or an
  offset is divided by 4 or 16. This gives the zoomed-out picture in milliseconds. For blurs it is very close but not
  exact: it is replaced when the real tiles are ready.
- Use them in the CPU composer at `t_shift` >= 2, in thumbnails, in transform previews and in `gpu_mip_prepare` (compose_gpu_mip.c).

**1.5 Compress on several cores when memory is short.** Measured in a test copy: rotate, done the old way, went from 46 s to 17 s. Today one
thread compresses tiles one by one while the others sleep, and nothing is written to disk. In `sweep_ex` (spill.c:590), except for the
window's thread (`mode == 3`), collect up to 64 tiles and run `evict` + `tile_release` with `par_for`. Drop the limit of 256 tiles or 4 ms
per round. In `maybe_evict` (spill.c:216) replace `plat_sleep(1)` with waiting on an event. The window's thread never waits. Only from the
filler or the evictor's own thread: a recipe that needs memory must not start a `par_for`.

*Stop here and report.*

---

## Part 2: the canvas

**2.1 Measure the GPU's own time.** Read: RULES 2.2 asks for it and it does not exist. Add D3D11 timestamp queries
around upload, composing and presenting. Read them 2 or 3 frames later and never wait for them. Show them in the F12
overlay, with the video memory in use.

**2.2 A GPU canvas at 30,000².** Measured: it works at 23,000² and is refused at 24,000².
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

**2.3 Less memory for the first view.** Measured: 5.2 GB added to the process with 10,000 layers at 22,000². First find
what it is (layer tiles in the pool, the output buffer, or upload copies kept by the graphics driver) and report the
split. Then: send uploads through the one 16 MB ring, limit what is in flight, and wait for the GPU between large
groups while no frame is due.

**2.4 Follow the real video memory budget.** Read: the pool's size comes from the card's total memory
(`plat_gpu_vram_bytes`), so other programs using the card are not seen. Use `IDXGIAdapter3::QueryVideoMemoryInfo`.
When the budget drops, free prefetched tiles, then group results, then layer tiles not visible. If all layers do not
fit, keep only what the view needs. Then remove the route that composes lower layers on the CPU (`GPU_ROUTE_PARTIAL`).

**2.5 First view with 10,000 layers.** Measured: 5.6 s on the GPU, 2.9 s on the CPU.
- CPU: `cache_update` (compose_cache.c:685) makes one job per full-size tile even when the level shown is 1/16, so 13,924
  tiny jobs each walk all the layers. When L > 0, group the tiles into blocks of 256 x 256 pixels of level L.
  Keep `pending`, `bg_dirty`, `lowres` and `slice_ms` correct for every tile of the block.
- CPU: `compose_supersampled` (compose.c:730) ignores the layer index. Give it the union of the index bits of its tiles.
- GPU: with 1.4 and 2.2, only small layer copies are uploaded. Show the document's saved preview until the first complete
  picture is ready.

**2.6 Small changes should cost little with 10,000 layers.** Measured: reordering one layer takes 61 to 95 ms.
- `cache_ensure_index` (compose_cache.c:235) is rebuilt when a layer is moved, added or removed. Shift the bits in the
  affected range instead.
- `plan_checkpoints` (compose_gpu.c:529) and `compose_gpu_build_tree` (compose_proxy.c:546) go through all layers after
  each edit. Keep one fingerprint per group and update only the changed layer and its parents.

*Stop here and report.*

---

## Part 3: filters that are refused

**3.1 Filters that need the whole picture.** Measured: refused at 16,000² (7.9 GB needed; 27 GB at 30,000²).
`filter_ex_needs_full` (filters_ex.c:117) lists 31. Make each a deferred recipe (1.1) and remove it from the list as it is done:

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
smaller copies (1.4) changes the look slightly, and Rob must agree first.

**3.2 Preview only what is on screen.** Filter dialogs compute the visible area at the zoom step shown, from the smaller copies,
and start again when a value changes. OK returns at once, with a deferred result (Part 1).

*Stop here and report.*

---

## Part 4: files

**4.1 Save in the background.** Measured: 21 s with the window frozen. Aim: under 16 ms until Rob can continue. Take a snapshot (`doc_clone`), save it on a worker, and let the
user continue. "Saved" refers to that snapshot: edits made meanwhile stay unsaved. A second Save waits for the first.
Closing the app waits, with progress. Share the code with autosave (app_autosave.c), which already does this, including
its handling of Move offsets and changed Smart Objects. Keep the write to a temporary file and the final replace as they are.
Tiles that are still deferred are computed as they are written.

**4.2 Do not unpack and compress again when saving.** Read. A tile already compressed in memory is unpacked, then compressed
again for the file. Add a tile kind to the .pcc format for the in-memory form (LZ4 after `spill_shuffle_rgba8`) and write
those bytes as they are, with their checksum. Raise the format version. Older files must still open.

**4.3 Open now, load when needed.** Measured: 10 s for one full layer. Aim: first picture in 100 ms. A tile not yet loaded
is a deferred tile (1.1) whose recipe reads the file, so it can be dropped and read again when memory is short. Hidden layers already load on demand (io_lazy.c). Do the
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
