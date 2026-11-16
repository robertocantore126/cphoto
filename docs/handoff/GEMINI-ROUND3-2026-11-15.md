# cphoto — round 3 plan (for Gemini): write the code, we test later

2026-11-15 · written by Claude after reviewing round 2 (`1e5a99f..2d029f4`) and fixing what it found.

## Start here

**Branch:** create `feat/round3` from `feat/fe-round2` *after* Claude's review fixes are committed
there (ask Rob if `git status` still shows them uncommitted). Those fixes:

- Background Free Transform commit:
  - The chain ends as the synchronous commit leaves it.
  - Effects keep their state.
  - Input waits for the commit.
- The text cache deletes without tombstones.
- The status bar redraws over the canvas.
- PSD gradients use Photoshop's `gradientsInterpolationMethod` key.
- The channel overlay coordinates were reverted.
- Copy/Paste carries patterns.
- Quick Selection uses ROI-relative indexing.
- ICC: a profile tag always matches the pixels, and a PSD keeps its profile with no conversion on open.
- `--run` saves only to `--out`.
- Text and shape layers refuse warps (move only).
- Select and Mask works on the selection bounds.

## Rules for this round

1. **Write code only.** Do not write tests. Do not run the gates, benchmarks or measurements:
   Claude and Rob test everything afterwards. Two things are still required:
   - `build.bat` must compile.
   - `tools\check.exe` must report 0 errors (800 lines per file, 120 per function).
2. **Every new path gets a `CPHOTO_*` kill switch.** Switches are on by default and `=0` turns them
   off, read through `cphoto_env_on`. Keep the old path working behind it.
3. **No default behaviour changes** beyond what an item asks for.
4. **`.pcc` changes bump the format** (to 14) and keep a reader for 13. Never write a struct raw.
5. **One commit per item**, with the item id in the message.
6. **At the end, a short report** in `docs/handoff/REPORT-ROUND3.md`. Per item: what changed, which
   files, and what you left out or were unsure about. No pass/fail claims, since nothing was run.

### Mistakes from round 2 not to repeat

Each one was a real bug in round 2.

- **Callback rects are in document coordinates.** `sel_apply_shape` hands its shape callback
  document rects. A buffer that covers only an ROI must subtract the ROI origin
  (`ops_quick_select.c`).
- **Check what a coordinate means before shifting it.** `app_canvas.c` `ix/iy` were already document
  coordinates; `<< level` broke them. Read how a value is computed before "fixing" its units.
- **Restore what the preview changes before cloning a layer.** The transform preview
  (`app_tf_preview.c`) swaps a layer's pixels and mask, zeroes its offset and turns `fx->on` off. Put
  all of that back before cloning the layer for a commit.
- **Background jobs must finish like the synchronous path.** A job that commits off the UI thread
  must leave shared state (`Session.tf_chain`, history, selection) exactly as the synchronous path
  does. Write the finish step by reading the synchronous function line by line.
- **Never invent file-format keys.** Take every PSD descriptor key from a real Photoshop file (grep
  the ones in `C:\Users\39389\Downloads`) or from `photocraft/crates/psd` / `crates/io`.
- **Hash tables with deletes must not leave tombstones forever** (`gfx_text.c` hung the UI).
- **Converting pixels changes what the profile tag means.** Update the tag in the same place.
- **Never overwrite a file the user gave as input** unless they asked for it.

PhotoCraft (the Rust source to port from) is at `C:\Users\39389\Documents\XuanZhi9\photocraft`.
Read its crate before writing a feature, and keep its formulas.

---

## Lane A — finish what round 2 left half done

### A1 — Free Transform on text and shape layers

Today `engine_transform.c` `layers_have_vector` refuses any warp of a text or shape layer, because
`warp_layer` only warps `LAYER_RASTER` pixels: the warp was lost on the next re-render. Make text
and shape layers transform as data, as Photoshop does:

- `TextData` (`doc.h`) has `x, y, font_size` and no transform. Add a 2×3 affine (`double m[6]`,
  identity by default). Have the text rasteriser draw through it. Scale, rotate and skew update it;
  Distort and Perspective stay refused for text, as in Photoshop. Read PhotoCraft
  `crates/text/src/psd/import.rs` for how a PSD text layer's transform maps, and use the same matrix
  for PSD read and write of `TySh`.
- `ShapeData` is `x, y, w, h` plus line endpoints and an optional `custom_path`. Apply the
  homography to the geometry. Rect, ellipse and polygon become a custom path once the transform is
  not a pure translate and scale, so the shape stays editable as a path.
- Then remove the refusal in `engine_transform_apply_quad_layers` and
  `engine_transform_bg_prepare`. The background commit must then handle these layers too, or keep
  sending them to the synchronous path.
- Save both through `.pcc` 14.

### A2 — colour management, the real thing

Round 2 decodes the embedded profile and has a stub Assign/Convert. Port from PhotoCraft
`crates/cms/src`: `profile.rs`, `transform.rs`, `builtin.rs`, `pipeline.rs`. Keep WIC only as a
fallback.

- **Built-in profiles:** sRGB, Adobe RGB (1998), Display P3, ProPhoto RGB (`builtin.rs`).
- **Edit > Convert to Profile… dialog:** destination profile, rendering intent (Perceptual / Relative
  colorimetric) and black-point compensation.
  - Convert in float at the document's depth, not through 8 bits.
  - Convert every colour the document holds: raster pixels, fill layer colours and gradient stops,
    text and shape colours, and effect colours.
  - Use one history step. Remove the 8-bit-RGB-only refusal in `engine_cmds.c` `c_convert_profile`.
- **Edit > Assign Profile… dialog:** pick a profile and change the tag only.
- **Display transform:** compose stays in document space. The canvas maps document profile → sRGB
  monitor once per display-cache tile, never per frame. Use PhotoCraft
  `crates/engine/src/display_color.rs` for the shape of it. Without this, an Adobe RGB PSD (now kept
  unconverted) shows wrong colours on screen.
- **Export:** PNG and JPEG embed the document's profile (WIC `SetColorContexts`); PSD already writes
  `0x040F`.
- Kill switch: `CPHOTO_CMS`.

### A3 — gradient methods Smooth and Stripes

Photoshop's `gradientInterpolationMethodType` also has `Smoo` and `Stri`. cphoto reads them as
Classic (`psd_fx_parse.c`).

- Add `GRAD_METHOD_SMOOTH` and `GRAD_METHOD_STRIPES` to `doc.h`, then implement them in `ops.c`
  `grad_px` and the gradient UI (`app_gradient.c`, `gui_opts_fill.c`).
- Map them both ways in `psd_fx_parse.c` and `psd_save_fx.c` (`methods[]`).
- Take the curves from PhotoCraft's gradient code. Grep `Smoo` / `Stripes` under `crates/` and
  `crates/psd/src/grd.rs`.

### A4 — Select and Mask off the UI thread; Quick Selection without recursion

- **Select and Mask in the background.** `engine_select_refine` (`engine_select.c`) runs the guided
  filter, blurs and decontaminate on the UI thread, which takes seconds on a large selection. Run it
  as a background job:
  - Follow the pattern of `AiBgWork` (`engine_ai_select.c`, `app.c` `app_ai_start`/`app_ai_poll`).
  - Snapshot the inputs on the UI thread (`wr`, the selection, the guide RGBA), refine in the job,
    and apply plus push history in finish.
  - Show progress and support Esc cancel.
  - Blur with a separable box approximation or a recursive Gaussian instead of the O(r) kernel in
    `ops_matting.c` `gauss_blur_f`.
- **Quick Selection without recursion.** `ops_quick_select.c` `gf_dfs` is recursive: on a 384×384
  grid a winding augmenting path can exhaust the 1 MB UI-thread stack. Make it iterative, with an
  explicit stack of `(node, dir)`.

### A5 — one AI-selection core

`engine_ai_select.c` now has two copies of each operation:

- `op_select_subject_cached` / `op_object_select_box_cached` / `op_object_select_point_cached`
  (synchronous);
- `ai_bg_subject` / `ai_bg_sam` (background).

They already differ in small ways. Make the synchronous functions `prepare → run → finish` on the
same `AiBgWork`, so there is one implementation.

### A6 — background threads and per-worker scratch

`par_worker_index()` (`plat_win32.c`) returns 0 for every thread that is not a pool worker: the UI
thread and the `cphoto_tf_commit` / `cphoto_ai_sel` threads all share slot 0. That slot is used by
the per-worker scratch in `compose.c` (`g_scratch`), `psd_load.c`, `adjust.c:579` and
`psd_fx_map.c`.

- **Give each non-pool thread its own slot.** Have `plat_thread_start` assign an index above
  `par_threads()`, and size the scratch arrays for `PAR_MAX_THREADS + 4`.
- **Stop background work from stalling the UI.** `par_for` runs one job at a time under
  `g_job_lock`, so a background warp blocks the UI's canvas compose until it ends. Pick one fix:
  1. Let `par_for` called from a non-UI thread run inline when the pool is busy.
  2. Give background jobs a lower-priority path that yields between items.

---

## Lane B — performance

### B1 — layer effects for the background transform commit

`engine_transform_bg_finish` calls `session_refresh_layer_fx` on the UI thread. For bevel, shadow
and stroke that is most of the commit time. Build the effect planes in the job, on the warped clone,
and only swap them in during finish. Keep a synchronous fallback when the layer has Smart Objects or
the job is cancelled.

### B2 — Save and Export as background jobs

Save (`.pcc`, PSD/PSB) and Export (PNG/JPEG) still run on the UI thread.

- Snapshot the document with `doc_clone` (copy-on-write tiles, cheap) and write from the snapshot on
  a thread.
- Show progress through `app_job_begin`/`app_job_update` and support Esc cancel; a cancelled save
  leaves no partial file (`plat_file_win32.c` atomic writes).
- Mark the document clean only if the edit serial is unchanged when the save finishes.
- Kill switch `CPHOTO_BG_SAVE`.

### B3 — feature flags with no lookup

`cphoto_env_on_cached` (`trace/alloc.c`) still scans up to 128 names with `strcmp` under an SRW lock
on every call, some per tile or per pixel. Flags never change while the app runs, so cache each one
at its call site, for example:

```c
#define CPHOTO_ON(name) (__extension__ ({ static int v_ = -1; if (v_ < 0) v_ = cphoto_env_on_cached(name); v_; }))
```

That is a GNU extension MSVC lacks. For MSVC, use an inline function taking a `static int *` the
macro declares, or a small enum-indexed table filled once at start-up. Convert the hot callers first
(`compose.c`, `engine_inval.c`, `paint.c`, `app_canvas.c`).

### B4 — chrome redraw outside the canvas

Today any mouse move outside the canvas redraws every panel (`app.c` `need_chrome`). Redraw only the
panel under the mouse, plus the one that owned the last hover. Hover state lives in `Ui`
(`u->hot`/`u->active`). Panels draw into their own rect, so clipping to that rect is enough. Round 2's dirty-chrome
redraw has no kill switch: add `CPHOTO_DIRTY_CHROME` (`=0` redraws everything every frame, as
before round 2) and put this item behind it too.

---

## Lane C — features (port from PhotoCraft)

### C1 — OpenRaster (.ora) open and save

Port `crates/io/src/ora.rs` and `crates/io/src/ora/`. ORA is a zip of PNG layers plus `stack.xml`;
cphoto already has zip deflate in `psd_zip.c` and PNG through WIC. Map groups, opacity, visibility,
blend modes and offsets. Add the extension to the Open and Save As dialogs (`main.c` `pick_save` /
open filter).

### C2 — layered TIFF

Port `crates/io/src/tiff_layers.rs`: read the Photoshop layer data in TIFF tag 37724, which is the
same layer-and-mask block PSD uses (reuse `psd.c` / `psd_load.c`). Save it the same way, with the
flattened image in the main IFD.

### C3 — Krita (.kra) open

Port `crates/io/src/kra.rs` and `crates/io/src/kra/`, read only: zip with `maindoc.xml` and tiled
layer data.

### C4 — soft proof and gamut warning

This comes after A2. Port from PhotoCraft:

- `crates/cms/src/gamut.rs`;
- the proof parts of `crates/engine/src/display_color.rs` and `crates/engine/src/cmd/color_cmds.rs`.

Add **View > Proof Setup** (a profile and intent), **View > Proof Colors** (Ctrl+Y) and **View >
Gamut Warning** (Shift+Ctrl+Y, grey overlay on out-of-gamut pixels). Apply both in the display
transform from A2, never in compose.

---

## Lane D — giant documents

Claude ran a stress probe on 2026-11-16 (`probes/probe_giant.c`, logs in `E:\cphoto-stress`):
4096×4096 with 4,096 layers, and 30000×30000 with 5 full-size layers. Nothing crashed or lost data,
but the probe found the costs below. Fix them in code. We will measure again ourselves, so don't
run the probe or any timing.

### D1 — the display cache must not scale with the document

`CompCache` (`compose.h:26`) keeps `lvl[0]`, a full-resolution premultiplied RGBA8 copy of the whole
document, plus every mip below it. At 30000² that is 4.6 GB before any layer exists, outside the tile
budget. The app's default tile budget is half of RAM (`main.c` `start_scratch`), so a 30K document
pages the machine.

- Keep only the mip levels whose total size fits a cache budget, at most 512 MB; small documents
  keep everything, as now.
- Serve the finer levels as **tiles composed on demand** for the part of the view that needs them,
  held in an LRU keyed by (level, tile) under the same budget.
- `app_canvas.c` samples `c->lvl[level]` directly in `canvas_band` / `canvas_band_rot` /
  `build_tables`; route those reads through the tiled levels.
- Count the cache in the memory budget. The scratch-disk tile budget becomes "half of RAM minus the
  cache budget".
- **Recompose progressively.** A visibility toggle, undo or redo at 30K recomposes the whole
  document at full resolution, 8–10 s, before the canvas updates. Compose the visible area at the
  display level first. Do full resolution afterwards in the background, tiles in view first, and
  never block a frame on it.
- Kill switch `CPHOTO_TILED_DISPLAY`.

### D2 — Fill and Gradient in parallel

`map_pixels` (`ops.c:187`) runs Fill, Gradient and the other per-pixel ops on one thread, one
callback per pixel, at about 3.7 megapixels per second. A full-canvas gradient took 252 s at 30K, and
takes about 4.5 s on a plain 4K image.

- Split each band into tiles and run them with `par_for`. Each item gets its own buffers; the
  selection mask is read per item.
- Check that every `PixelFn` (`fill_px`, `grad_px` and the others passed to `map_pixels`; 5 call
  sites) only reads its ctx, so it is safe in parallel. Dither noise must depend on (x, y) only.
- Change the callback to one call per row (`fn(ctx, x0, y, n, px, cov)`) so `grad_px` can step along
  the row instead of recomputing everything per pixel.
- Kill switch `CPHOTO_PAR_FILL`.

### D3 — history steps that don't copy every layer

`history_push_impl` (`engine.c:192`) calls `doc_clone`, which `layer_clone`s every layer
(`doc.c:299`). `restore` clones again and then diffs every layer (`session_invalidate_diff`). With
4,096 layers, adding a layer went from 6 to 128 ms, and undo, redo and hide cost about 350 ms each,
whatever changed.

- **Share unchanged layers between snapshots.** A snapshot holds pointers to immutable,
  reference-counted layer records. An edit replaces only the records of the layers it changes, so
  `doc_clone` for history copies a pointer array and bumps reference counts, O(n) on pointers rather
  than O(n) layer clones.
- **Diff by pointer.** `restore` invalidates only layers whose record differs from the current one
  (pointer compare), plus any layer whose order changed.
- **Find every place that mutates a layer in place.** Each one must take its own copy of the record
  first (copy-on-write at the layer level). Tiles inside a layer are already copy-on-write; this is
  the same idea one level up.
- Kill switch `CPHOTO_HIST_SHARE` (=0 keeps today's full clone).

### D4 — PSB/PSD save in parallel

PSB save took 109 s at 4K × 4,096 layers (`.pcc`: 12 s) and 6.1 minutes for 5 GB at 30K
(`.pcc`: 24 s). `psd_save.c` packs every row with `packbits` on one thread (around lines 331 and 382).

- Compress the channels in parallel: per layer, or per band of rows for one huge layer, with
  `par_for`. Each item packs into its own buffer; the file is still written in order, sequentially.
- Read the source tiles in tile order, so tiles on the scratch disk come back once and in sequence
  (`spill.c`), not row by row across tiles.
- Kill switch `CPHOTO_PAR_PSD_SAVE`.

### D5 — Move drag on a giant document

At 30K, a Move drag at the level the app uses at fit zoom (preview level 4) still takes 1.9 s per
frame, and 15 s on release. At 4K it takes 21 ms, so the problem is size, not the code path. The drag
composes at `bd_level` through stepped reads (`raster.c` `surface_read_rgba_step`). Those still touch
the full-resolution tiles of every layer, and at 30K most of those tiles live on the scratch disk.

- **Keep a low-resolution copy of each layer.** Build a reduced pyramid per layer, for example 1/16,
  when the layer changes, in the background. A drag at level L then reads the pyramid level ≤ L
  instead of the full-resolution tiles.
- **Never block the release on the full-resolution recompose.** Today
  `cache_backdrop_end` recomposes the whole dragged area at full resolution before the frame
  returns. Queue it in the background, tiles in view first, as in D1.
- Kill switch `CPHOTO_LAYER_PYRAMID`.

---

## Order

Do the work in this order:

1. A6 (other background work depends on it)
2. D2
3. D3
4. D1
5. D5 (builds on D1's background recompose)
6. D4
7. A4
8. A5
9. B1
10. B2
11. B3
12. A1
13. A2
14. A3
15. C4 (needs A2)
16. C1
17. C2
18. C3
19. B4

Giant documents come first: Rob wants 30000² files usable. If time runs short, stop after D4 and
report what is done and what is not.
