# cphoto plan

The only plan. It holds open work and the figures to beat; what is done is deleted from here and stays in git (`git log --grep="Plan "`,
the longer version of 2026-12-22 with every "before": `git show dae75f9:docs/PLAN.md`, the core review: `git show dae75f9:docs/FINDINGS.md`).

**Goal:** a demand-driven, GPU-accelerated, multiresolution tile engine with bounded memory. At 100% zoom, for painting, and in saved or
exported files the pixels are always the exact ones.

**Limits, decided by Rob:** documents up to **30,000 x 30,000 px** and **10,000 layers**, not more. Ordinary documents (about 6,000 px, a few
hundred layers with effects) must be just as quick: measure both after every change.

**The rule: nobody waits for pixels he cannot see.** A command returns in 16 ms; its result is on screen in 16 ms (50 ms for heavy filters);
pan, zoom and brush under 8 ms; first picture of a document in 100 ms. No progress windows for editing commands. How: `RULES.md` 4.4.

**Working rules.** Replace old code, do not keep it beside the new. No new `CPHOTO_*` switches. Pixels in files do not change, except where an
item says so. PSD is out of scope. Opening files faster is not a priority (Rob, 2026-12-22): editing comes first.

## Figures to beat

i5-12400F, 15.8 GB RAM, RTX 3060, the engine without the window. "Returns" is when the window is free again.

| One 5,000² layer (2026-12-23) | Returns | Right on the canvas |
|---|---|---|
| All 68 filters, all adjustments, Fill, Stroke, Content-Aware Fill, Shadows/Highlights, HDR Toning | within 16 ms, most within 5 | not measured one by one |
| Copy / Cut | 0.1 / 2 ms (17 with a selection) | |
| Object Selection, a second click on the same picture | 0.12 to 0.14 s (the first one on it 0.2 s) | |
| Layers panel: 12 previews of 112 px made anew | 3 to 6 ms, a large layer in the background | |
| Flip or rotate a selected area | 1 to 2 ms | |
| Smart Object: transform, add or edit a filter | 0.2 to 5 ms | 0.1 to 1.3 s |
| Layer style, one step of a slider, 4,500 px / 800 px layer | under 1 ms | 0.13 to 0.36 s / 0.05 to 0.11 s |

| One 30,000² layer (2026-12-22) | Returns | At 100% | Zoomed out |
|---|---|---|---|
| Invert, Levels, Hue/Saturation | 3 to 6 ms | 5 to 16 ms | 28 to 75 ms |
| Fill, Free Transform | 4 to 14 ms | 47 to 94 ms | 29 to 60 ms |
| Gaussian Blur, radius 4 / 20 / 60 | 9 to 14 ms | 0.1 / 0.2 / 1.8 s | 27 to 39 ms |
| Crop, Rotate 90° | 10 to 20 ms | 24 ms (Crop) | 0.3 to 0.4 s |
| 16 bit, grayscale | 17 to 38 ms | 60 ms | 0.5 to 2.5 s |

| Many layers (2026-12-22) | |
|---|---|
| 10,000 layers, first view, GPU 22,000² / CPU 30,000² | 1.8 / 2.5 s |
| 10,000 layers, pan average / worst, GPU | 8 / 20 ms |
| 7,900 layers moved: release / own tiles done | 11 to 18 ms / 2.4 to 4.2 s |
| 7,900 layers, one changed as with a slider, 100% | 3 to 7 ms, worst 10 (not selected: 26 to 89, worst 102) |

| Memory for tiles, made-up documents (2026-12-23) | Whole tiles | Used cells only (`spill_cells.c`) |
|---|---|---|
| 1,500 small layers, 3,000² | 1,719 MB | 679 MB |
| 240 layers with masks and effects, 4,000 x 5,000 | 1,114 MB | 729 MB |
| 30 full photo layers, 6,000 x 4,000 | 3,195 MB | 3,060 MB |

---

## 1. What still holds the window

**1.1 Selections** are made before the command returns, because their outline is drawn at once. At 5,000²: Select and Mask 0.8 to 1.2 s, Grow
0.5 s, Color Range 0.3 to 0.4 s, Load Selection 0.3 s, Convert to Shape and the Modify commands 0.13 to 0.25 s, Trim 0.18 s, Paste about 0.1 s.
They are the list `KNOWN` in `tests/test_fast_path.c`; take out what becomes quick. Idea: the mask as deferred tiles, and the outline from
the small copies until they are there.

**1.2 Unfinished effects.** Merge, Rasterize Style, Flatten, Copy Merged, Trim and Export wait only for the layers they use
(`session_fx_settle_layers`); saving at once, Select Subject, `engine_fx.c` and `llm_api.c` still wait for all. Not measured.

**1.3 Canvas Size on a full 30,000² layer** returns in 0.04 to 0.3 s, the first time slowest. Cause unknown: profile it first.

**1.4 The paint bucket** reads the whole area at once. Measure it at 30,000² first; the flood fill itself has to look at every pixel.

**1.5 After moving many layers.** The first selection box of a session takes 0.2 to 0.3 s, the next ones 10 ms. With 3,000 of 7,900 mixed layers
moved, the pictures shown while dragging have wrong colours (they are exact only when nothing from the moving layers up blends otherwise
than Normal, adjusts, or is a Photo Look), and the exact canvas takes 1 to 9 s after the release: `append_layer_list` reads tiles back one
at a time, about 1 ms each. Read them ahead on all cores.

**1.6 Zooming to 100% right after transforming thousands of layers**: 5.8 s until finished on the giant file, first new picture after 2.5 s.
Most of it is masks.

**1.7 Ink right after a very big change.** While the picture of thousands of layers is drawn again, a new stroke appears with it, up to 13
frames late. Draw the ink over the kept picture meanwhile.

**1.8 Free Transform right after a blur** returns in 0.13 s at 30,000²: the tiles along the layer's edge are computed first (`scan_deferred`).

**1.9 Not measured at 30,000² yet:** large masks and Smart Objects in Free Transform; blur of radius 60 at 100% and Radial Blur zoomed out since
the visible tiles come first (`defer_fill_first`).

## 2. The canvas

**2.1 The first view of 10,000 layers** takes 1.8 s, the aim is 0.5 s. Show the document's saved preview until then. It also took about 5 GB:
measure the split again with the gauges `G_GPU_LAYER_MB`, `G_GPU_VIEW_MB`, `G_GPU_UPLOAD_MB`.

**2.2 A change to a layer that is not selected** draws its section of the stack again (`compose_below.c`): mostly 35 to 60 ms, the aim is 16.
Sections fit for about 40 tiles (256 MB); on a 4K screen part of the tiles goes the old way, and so do stacks with adjustments or modes
other than Normal, Multiply and Screen in every section.

**2.3 Layers only the processor can draw** (`gpu_layer_cpu_reason`): some knockouts, unsupported Blend If, `blend_interior` with effects,
Equalize, spatial Photo Look, isolated groups with effects. `GPU_ROUTE_PARTIAL` stays: without it the first view of 7,900 layers took 7 s.

**2.4 Small changes with 10,000 layers.** Reordering one takes about 65 ms. Later changes to `compose_idx_inc.c`, `compose_ready.c` and
`compose_gpu_cp.c` are not measured. Open: skipping whole groups in `compose_gpu_build_masks` (needs a version of a group's content).

**2.5 Zoomed out against exact.** Thousands of layers in Hard Mix or Hue differ by up to 15 of 255 until the pixels are there.
`test_compose_diff` allows 1 of 255, needed by about 100 of its 542 steps where a 70% layer is on screen. Cause not looked for.

**2.6 A quick coarse preview of a style** while its slider moves (a quarter of the size), if 0.1 to 0.4 s for the final look feels late in
the real window. Not tried there yet.

## 3. Filters

**3.1 Filters that take the whole picture in one buffer.** They return at once and are computed in the background, but above about 16,000²
the buffer does not fit in memory: then the layer stays as it was and the status bar says so. `filter_ex_needs_full` (filters_ex.c) minus
those in `filter_ex_by_position`, which are done:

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

**3.3 Recipes of Liquify and Displace** were not compared with the real pixels yet.

## 4. Files, after everything else

A mistake here can lose work: check every item before the next one.

**4.1 Do not unpack and compress again when saving.** Add a tile kind to `.pcc` for the form in memory (LZ4 after `spill_shuffle_rgba8`, or
cells) and write those bytes with their checksum. Raise the format version; older files must still open.

**4.2 Open now, load when needed.** 10 s for one full 30,000² layer. A tile not loaded yet is a deferred tile whose recipe reads the file. Show
the saved 1/16 copy at once, then the visible tiles, then the rest. Keep the rules of `layer_lazy_take` and `layer_lazy_share`
(doc_reclaim.c): layers that share a source share its tiles, and a layer still loading is never treated as empty.

**4.3 Import in bands.** `open_flat` (io.c) must not need a second full copy of the picture: 30,000² is 3.6 GB.

## 5. Only if measurements in the real app ask for it

- **Steady frames on 120 to 240 Hz screens:** a waitable swap chain with one frame of delay.
- **Large soft brushes on the card.** Zoomed out the picture is a frame behind from 2,000 px on; the soft eraser of the Fotox set still paints
  every tile at once.
- **Saving only what changed.** It needs a new file layout, the riskiest change possible in this app. Rob decides.

## 6. Needs a decision first

- **Splitting `engine.c`:** 2,306 lines, the limit is 800. Do it when no other work touches it.
- **Removing old switches:** about 50 `CPHOTO_*` switches keep older paths alive. Rob decides which new paths are accepted.
- **Colour profiles, camera rotation and 16-bit PNG/TIFF** when opening and exporting images.
- **Photo Look parity with LightCraft:** the panel exists; matching the maths is a project of its own.
- **UBSan** (integer overflow, bad shifts): only with LLVM installed, MSVC does not have it.

## Tests that are red for a known reason

Red in single runs on 2026-12-23, in the version of 2026-12-23 before this work as well:

- `test_tree_cache`, `test_engine_plan`: they check a cache that `CPHOTO_GRAPH` replaces.
- `test_perf_counters`: its limits were measured with the window features off.
- `test_invariants`, `test_chunks`: `CPHOTO_GRAPH` keeps each group at 8 bits per channel, so a pixel on screen can differ from the exact
  result by 1 of 255, and by up to 3 with deeply nested groups.
- `test_psd_lazy`: it reads a hidden layer of a `.pcc` without loading it first (not run again).

## Left out on purpose

- Anything only needed above the limits: a sparse layer index, sparse changed-tile lists, smaller layer records.
- Layers that live only in video memory: a lost device or a full card would lose work.
- DirectStorage and unpacking files on the card: nothing for editing.
- A tree of cached pictures over the layers: it can only merge runs of plain Normal layers, and the longest is 10 to 11 layers.
- Cached groups on the graphics card: without any cached groups a change takes the same time or less.
- Vulkan, DirectX 12 sparse textures, a new job scheduler, memory-mapped files, predicted pen input: no measurement points to them.
- Plugins, scripting, nodes, HDR, CMYK, RAW, new brush kinds, collaboration: they need a plan of their own.
