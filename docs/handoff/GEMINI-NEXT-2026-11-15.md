# cphoto — optimisation and improvement plan (for Gemini)

2026-11-15 · written by Claude after reviewing branch `audit/file-save-security` and the trace
`cphoto-trace-20261115-213835.json`.

## Where things stand

**Start from** `audit/file-save-security` with the review fixes committed on top (ask Rob if they are
not committed yet). Those fixes are: test_ai_select's document mode, the gradient fill layer taking
the selection as mask, presets following the live FG/BG colours, `.pcc` 13 (old files read through
`pcc_rd_grad` / `pcc_rd_shape` in `io_fx.c`), the transform auto-commit chain
(`engine_transform.c`, `TfChain`), the rolling trace export window and the Save As extension. All
17 gates pass and the PSB gate is at mean 4.503 / 73.01 % exact.

**What the trace says.** Between hitches the app is fine: median frame 4.9 ms, 29 of the last 512
frames over 16.7 ms. The cost is in a few places:

| Where | Cost | Source |
| --- | --- | --- |
| Free Transform commit on mouse release | `tool.up` 542 ms = `ops.transform` 194 + `ops.resample` 131 + `compose.update` 138 | `engine_transform.c` `warp_layer`, `ops_transform.c` `warp_impl` |
| UI chrome redrawn every frame | `ui.frame` 4.9 ms avg; `gfx.fill_rrect` 2.0 ms, `ui.panels` 1.3 ms, `ui.dock` 0.8 ms per frame | `gfx.c`, `gui_*.c` |
| Text cache | 74k misses in 4,804 frames; wiped completely 12 times | `gfx_text.c:137` (`TEXT_MAX` 6000) |
| Recompose after an edit | `compose.tile` peaks at 43 ms per tile, 602 MiB allocated in the worst frame | `compose.c` |

Since the review, auto-commit resamples the original pixels once, and a box moved by whole pixels
commits as an offset. Scale, rotate and distort still pay the full warp on every release, which is
why PF1 comes first.

## Rules for this round

- **Write code only.** Do not write new tests, benchmarks or measurements; Rob and Claude verify
  afterwards and write the gates.
- **It must build, and the existing gates must stay green.** Run `cmd /c "<abs path>\build.bat"` and
  `cmd /c "<abs path>\build.bat test"` before every commit. `build.bat test` stops at the first
  failing gate, so read its last lines. Never commit with a red gate, and never edit a gate to make
  it pass: write in the report what it caught. (Last round, three gates were red when committed, and
  `test_ai_select` built a Bitmap-mode document, so it tested nothing.)
- **Do not change what an existing tool does by default** unless the item says so. A new mode starts
  as an option. (Last round the Gradient tool silently started making fill layers.)
- **`cphoto_env_on("CPHOTO_X")` is opt-OUT**: an unset variable means ON. Use a flag as a kill switch
  (`CPHOTO_X=0` turns the new behaviour off) so it can be compared later.
- **Never write a C struct raw into a file.** New saved fields need a new `.pcc` format number and a
  reader for every older one. `io_fx.c` shows the pattern: length-prefixed records of packed words.
- **No `getenv`, no allocation and no per-pixel function-pointer dispatch on hot paths** (per pixel,
  per tile, per frame).
- Keep `docs/RULES.md`: 800 lines per file, 120 per function, tracer zones (`PC_ZONE_BEGIN`) on every
  new hot path.
- Port PhotoCraft's formulas and constants, do not invent them. The Rust clone is
  `Documents/XuanZhi9/photocraft`; read the file named in the item first.
- One branch per lane (`feat/perf-<topic>`, `fix/<topic>`, `feat/<topic>`), small commits, and a short
  report in `docs/handoff/` at the end: what changed, where, what is unfinished.

## Lane PF — performance

In this order; each item says where the time goes and what to change.

### PF1 — Free Transform commit without the freeze

Each release that scales, rotates or distorts blocks the UI thread for up to half a second on a big
layer.

1. **Crop the downscale prefilter.** When the transform shrinks the image, `warp_impl`
   (`ops_transform.c`, around line 415) calls `op_resize_surface(&reduced, cur, f, f, …)` on the
   **whole** source surface, then warps only `src_rect`. Resample only `src_rect` plus the kernel's
   margin: give `resize_impl` (`ops_resample.c`) a crop rect, or copy that area into a temporary
   surface first, and shift the homography by the crop origin. (`op_resize_surface_in_canvas`'s box
   is not a crop: it sets where the edge pixels extend.)
2. **Commit in the background.** In `app_transform_commit` (`app_transform.c`), keep the preview
   (`app_tf_preview.c`) on screen, run `engine_transform_apply_quad_layers`' warps as a job on the
   `par` pool, and swap the layers in, `session_invalidate` and `history_push` on the UI thread when
   the job ends. Until then, refuse edits to those layers (the status bar's job strip,
   `gui_status_jobs.c`, can show it). The chain (`TfChain`) must see the commit only once it lands.
3. **Invalidate what the warp wrote.** `warp_layer` returns a bounding box (old ∪ new). Rotated layers
   leave most of that box untouched: collect the tiles `warp_impl` actually writes (the `tiles[]`
   array it already builds) plus the old tiles, and invalidate that set through `engine_inval.c`.

### PF2 — redraw only the chrome that changed

`app_frame` (`app.c`) redraws menu bar, toolbar, options bar, dock, panels and status bar into the
framebuffer every frame, even when only the canvas changed (brush strokes, Move drags, zoom).

1. **Keep the chrome between frames.** Draw each region (menu bar, toolbar, options, dock, status) into
   its place in the framebuffer only when its inputs change: hover/press inside it, a document or
   selection change (`Session.edit_serial`, `sel_changed`), a tool change, a resize, or a timer that
   region asked for. Otherwise leave last frame's pixels and redraw the canvas only.
   `canvas.copy` and `present` then cover the canvas rect, not the window.
2. **`fill_rrect` (`gfx.c:86`).** The two corner bands compute a signed distance (`rrect_sd`, with a
   square root) for every pixel of the **full width**. Only the four `ir × ir` corner squares need
   it; fill the rest of each band as a plain span.
3. **`GdiFlush()` per primitive.** `fill_rect`, `fill_rrect`, `stroke_rrect` and `draw_line` each
   call `GdiFlush` (83k + 182k + … calls in the trace). Flush once after GDI text drawing and once
   before present.
4. **Translucent fills.** `fill_rect` with alpha below 255 calls `blend_px` per pixel (the HUD panel,
   overlays, hover tints). Blend whole rows with the colour and alpha hoisted out of the loop.

### PF3 — the text cache

`gfx_text.c` clears **all** 6,000 entries when it is full (line 137), so the next frame rasterises
every visible label again with GDI (`gfx.text_raster` 0.03 ms each, hundreds at once).

1. Replace the wipe with eviction of the least recently used entries: stamp each entry with the frame
   number on use, and when full, drop the oldest quarter.
2. Numbers that change every frame (the HUD, zoom %, coordinates, sizes in the options bar) each
   create a new entry. Draw strings that are only digits, sign, `.`, `%`, `x` and spaces from cached
   per-glyph masks of the same font instead of caching the whole string.

### PF4 — feature flags off the hot paths

There are about 350 `cphoto_env_on` calls, each a CRT `getenv` (environment lock plus a scan). Some
sit on hot paths: `compose.c` checks `CPHOTO_BLEND_OPTIONS`, `CPHOTO_GROUPS` and `CPHOTO_FILL_LAYERS`
per layer per tile (lines ~340, 410, 414). `compose_tile` reads `CPHOTO_GPU_COMPOSE` per tile (line
~709). `app_canvas.c` `apply_chan_view` checks `CPHOTO_PANELS_REAL` per **pixel** whenever an RGB
channel is hidden (line 105).

Read every flag once: a table of flag names and a cached `bool` per flag, filled on first use (or
in `main` before any thread starts), with `cphoto_env_on` returning the cached value. Keep the
semantics: unset or anything but `"0"` means on.

### PF5 — Object Selection and Select Subject off the UI thread

`tool_up` (`engine.c`, `case TOOL_OBJECT_SELECT`) runs the EfficientSAM encoder synchronously, and the
first use also loads the models. `engine_ai_select.c` then builds its 1024² input from the whole
document at full resolution (`render_composite_rgb` calls `compose_region` over every strip of the
document).

1. **Embed ahead of time.** When the Object Selection tool becomes active (`engine_ai_prewarm`
   already starts a thread), also compute the image embedding in the background, keyed on
   `Session.edit_serial`. Tool-up then only runs the decoder, which is cheap; if the embedding is not
   ready, show the job in the status bar instead of freezing.
2. **Sample the display cache, not a full compose.** For the input image, read the composite from the
   cache's mip level closest to 1024 px (`CompCache.lvl[k]`, as `render_composite_rgb_cached`
   already does when the cache is clean). When tiles are dirty, compose only those tiles at that
   level (`surface_read_rgba_step` / the `preview_level` path), not the document at full size.
3. **Bounds.** `mask_nonzero_doc_bounds` takes every value > 0 after the sigmoid, so it nearly always
   returns the whole document and `sel_apply_shape` walks all of it. Threshold at 1/255.
4. **History.** It pushes a "Object Selection" step even when nothing changed (`|| d->has_selection`).
   Push only when the selection changed.

### PF6 — export in parallel again

Since `da87d0a`, `io_save`'s flat path (`io.c`, around line 729) composes PNG/JPEG bands one after
another on the UI thread; before, `par_for` composed them in parallel. Compose a group of bands
(`par_threads()` of them) in parallel, then feed them to the WIC encoder in order. Run Save / Export
as a background job with `io_set_progress`, as opening already does.

### PF7 — the D3D11 compositor: park it

`plat_gpu_win32.c` uploads every layer of a tile, dispatches once per layer and reads the result back
synchronously, under one lock that all compose workers share. That is slower than the CPU path. It
also ignores the level and `t_shift` that `compose_tile` uses during a Move drag, so with
`CPHOTO_GPU_COMPOSE=1` a low-res drag composes the wrong area. Do not extend it this round: remove
the per-tile `getenv` (PF4), leave it off, and make `compose_tile` never take it while `L > 0`.

## Lane CR — correctness

### CR1 — gradient midpoints, method and smoothness in PSD

The gradient engine (`118cee8`) added colour/opacity midpoints, Classic/Perceptual/Linear and
smoothness, but `psd_save_fx.c` and `psd_fx_parse.c` neither write nor read them. A Gradient Overlay,
Gradient Stroke or gradient fill layer therefore loses them through a PSD round trip. Port the
descriptor keys from `photocraft/crates/psd/src/grd.rs`: `Mdpn` for the midpoint of each stop, `Intr`
for smoothness, and the interpolation-method enum. Map them both ways.

### CR2 — channel overlay coordinates and cost

`apply_chan_view` (`app_canvas.c:104`) samples `d->channels[c]` at `ix, iy`. Check what those are at
lines 218 and 249: when they are display-cache coordinates at a mip level, the channel overlay is
offset or scaled when zoomed out. Convert to document coordinates (`<< level`). Hoist the
per-channel colour maths out of the per-pixel loop.

### CR3 — pasted effects that reference another document's patterns

Copy/Paste now carries the source layer's effects (`engine_clip.c:52`). An effect that paints a
document pattern refers to it by id (`FxEffect.pat_id`). Pasted into another document that lacks that
pattern, the effect is dropped. On copy, keep the referenced patterns with the clipboard state; on
paste, add any missing ones to the target's pattern store (`psd_patt.c`).

### CR4 — `docs/CONFRONTO-PHOTOCRAFT.md` is wrong about the flags

Its table says filters, Smart Objects, Type, Shapes and PSD save are "not active by default". They
are all on unless set to `0`, PSD/PSB save included (`CPHOTO_PSD_SAVE`). Fix the table and the
paragraph above it.

## Lane FE — features

In this order. Each names the PhotoCraft source.

| # | Feature | cphoto today | Port from |
| --- | --- | --- | --- |
| FE1 | **Drag several selected rows in Layers** and move them all, keeping their order. | Reorders only the row under the pointer (`gui_panel_layers.c:238`, `layer_reorder`) | `crates/ui-egui/src/panels` (layers panel) |
| FE2 | **Free Transform on a group**: transforms its pixel children as one set, as Move already does with `layer_in_move_set`. Keep `TfChain` working for the set. | `transform_set` (`app_transform.c`) collects selected layers; group handles are limited | `crates/engine` transform controls |
| FE3 | **Quick Selection tool** (brush that grows a selection by colour/edges). | Wand, lassos, Object Selection | `crates/algo/src/segment/quick.rs`, `maxflow.rs` |
| FE4 | **Select and Mask / Refine Edge**: radius, smooth, feather, contrast, shift edge, decontaminate. | Feather only | `crates/algo/src/matting.rs`, `crates/algo/src/matting/` |
| FE5 | **Brush dynamics**: size/opacity/flow jitter, tilt, rotation, scattering, from the tablet input already read through `WM_POINTER`. | Pressure only | `crates/paint/src/dynamics.rs` |
| FE6 | **Colour management**: read embedded ICC profiles (PNG, JPEG, PSD), convert to the sRGB working space on open, Assign / Convert to Profile. | No ICC | `crates/cms/src/pipeline.rs`, `curve.rs`, `clut.rs` |
| FE7 | **Headless command runner**: `cphoto.exe --run file.txt doc.psd`, executing command ids (`cmd_run`) and tool strokes line by line, then saving. Rob and Claude use it to verify features without the GUI. | `--bench` only | `crates/automation/src/headless.rs`, `files.rs` |

## Questions for Rob (not for Gemini)

- **Copy/Paste carrying layer effects.** Photoshop does not carry a layer style when you copy and
  paste pixels. Keep it as is, or make it an option?
- **Non-destructive Gradient by default.** Photoshop's current Gradient tool also makes a fill layer.
  Keep it as the default, or default to painting?
- **PSD/PSB save** is on by default. Keep it?
