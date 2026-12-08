# cphoto — next improvements (handoff for DeepSeek, 2026-12-08)

You are continuing **cphoto**, Rob's plain-C17 Win32 photo editor (a port of PhotoCraft's engine and
Pro workspace). This round turns the menus Rob will actually use for **poster work** (photo editing,
layout, type) from greyed rows into working features, mostly by **wiring code that already exists**
and **porting PhotoCraft code**, not by inventing.

**Write the code; Rob and Claude test and measure it afterwards.** Do not write tests, benchmarks,
measurements or acceptance checks: no new files in `tests/`, no edits to `tools/bench*`. The only
gate you must keep green is the build itself (`build.bat`, which runs the rule check).

---

## 0. Where and how

- Repository: `C:\Users\39389\Documents\XuanZhi9\cphoto`, currently on `main` at `685a56d`
  (clean apart from untracked UX-audit files — leave those alone).
  Create branch **`feat/poster-round`** from `685a56d` and work only there. Do not push, do not merge.
- **Do not touch** the worktrees `E:/cphoto-vkei` and `E:/cphoto-sai` (other lanes).
- Read first: `CLAUDE.md`, `docs/RULES.md` (layers L0–L6, **800 lines per file, 120 per function**,
  all allocations through `pc_alloc` with a category, no silent failures), `docs/LEZIONI.md`,
  `docs/STATE-MACHINES.md` (any new canvas overlay must be added to `app_canvas_hover` and
  `need_chrome`, and to the `OVERLAYS[]` table in `src/app_state.c`).
- **PhotoCraft is the reference** for every formula and UI choice:
  `C:\Users\39389\Documents\XuanZhi9\photocraft\crates\` (`algo/src/*.rs`, `ui-egui/src/panels`,
  `ui-egui/src/menu_catalog.rs`). **Port, do not invent**: every ported formula gets a comment naming
  the PhotoCraft file and function.
- Build: `cmd /c "C:\Users\39389\Documents\XuanZhi9\cphoto\build.bat"` (about 2 s). It must build with
  no new warnings. **If the rule check fails the build refuses to link and the old exe stays** — read
  the check line every time. A file that grows past 800 lines is split by responsibility, never by
  line count.
- If `cphoto.exe` is running, rename it to a unique name (`cphoto.old.<time>.exe`) before building.
- One commit per numbered item, message in the repository's style (what changed, why, which
  PhotoCraft files were ported). Commit as the configured git identity (`rob126`); never change it.
- At the end write `docs/handoff/REPORT-POSTER-ROUND.md`: per commit, what changed, files ported,
  what was skipped and why, every new env switch, and anything you were unsure about.

### Rules that come from past rounds (each one was a real bug)

1. **A menu entry is live only when it really works.** Make an id live by adding a real `Command` to
   the registry (`COMMANDS[]` in `src/engine.c` / `src/engine_cmds*.c`) or a real branch in
   `app_command`, plus `APP_COMMANDS[]` in `src/gui_live.c`. Never a `c_noop`, never an id added to
   `APP_COMMANDS[]` without a handler, never an unknown `filter.*` id falling into another filter's
   dialog. A spelling difference between the catalogue and an existing id goes in `CMD_ALIASES`.
2. After each milestone, lower the number in `tools/menu-dead-baseline.txt` (now **368**) to the new
   dead count printed by `test_menu_coverage` (Claude will run it; just keep the number honest).
3. **New behaviour that changes existing paths sits behind an opt-in switch** read with
   `cphoto_env_opt_in("CPHOTO_...")`. **Never `cphoto_env_on`: it returns true when the variable is
   unset**, so an "optional" feature ends up on by default. Purely new commands need no switch.
4. Every document change goes through the engine (one `history_push` per user action, correct
   invalidation through `engine_inval.c`). A command that pushes two undo steps is a bug.
5. Anything saved in the document bumps `.pcc`: today `PCC_MAGIC "PCCDOC19"` in `src/io.c`. Use
   **`PCCDOC20`** for all of this round's new fields, read them only when `ver >= 20`, and keep every
   older version opening exactly as before.
6. Long work (filters on big documents, content-aware fill) runs on the job system (`job.c`,
   `par_for` over tile-aligned bands) — never single-threaded on the UI thread. Bands start on tile
   boundaries, not at the selection's `y0`.
7. Hash tables: no tombstones that are never purged (two past infinite loops). Use backward-shift
   deletion like the text cache.
8. Selections and masks: use the layer's real pixel bounds (content bounds), not tile bounds.
9. 8-bit RGB only. PSD writing of this round's new features is **not** a goal (.pcc is the real
   format); PSD must simply not break.

---

## M0 — Housekeeping (small, do first)

**0.1 Gate runner source list.** `tools/run_one_gate.bat` and `tools/run_all_gates.bat` have their
own hard-coded source list, which no longer matches `build.bat` (missing `filters_vkei.c`,
`filters_gallery_*.c`, `paint_erasers.c`, `ops_crop_warp.c`, `engine_persp_crop.c`, …), so
`run_one_gate.bat test_menu_coverage` fails to build today. Make both runners take `ENGINE` and `PLAT`
from one place: move the two `set ENGINE=` / `set PLAT=` lines of `build.bat` into
`tools/sources.bat` and `call` it from `build.bat` and both runners.

**0.2 Edit Contents menu entry.** `layer.smartObjects.editContents` is handled in
`src/app_smart.c:243` (and by double-clicking a Smart Object thumbnail) but the menu shows it dead
because `cmd_live` does not know the id. Add it to `APP_COMMANDS[]`. While there, do the same for
`layer.smartObjects.updateModifiedContent` / `updateAllModifiedContent` **only if** you wire them to
the existing poll in `app_smart_poll` (force an immediate re-read of the temp `.pcc`).

**0.3 Panel aliases.** `type.panels.character` → `window.character`, `type.panels.paragraph` →
`window.paragraph`, `window.panel.options` / `window.panel.tools` → toggle the options bar / toolbox
(add the two toggles to `App` if they don't exist). Use `CMD_ALIASES` in `src/gui_live.c` where an id
already exists.

---

## M1 — Poster layout: guides, snapping, view

Rob builds large posters; precise layout is the biggest gap after the filters. Guides already exist
(`src/app_guides.c`). PhotoCraft reference: `ui-egui/src/canvas/guides*.rs`, `smart_guides*.rs`,
`snap*.rs` (search the crate for "guide" and "snap").

**1.1 Guide commands.** `view.newGuide` (dialog: orientation + position in px or %),
`view.newGuideLayout` (dialog: columns count/width/gutter, rows count/height/gutter, margins
top/left/bottom/right, "clear existing"; this is the poster grid — port PhotoCraft's dialog fields),
`view.newGuidesFromShape` (guides at the active layer's content bounds and centre),
`view.lockGuides`, `view.clearCanvasGuides`, `view.clearSelectedGuides`, `view.editSelectedGuides`
(selected = the guide last clicked with Move). Guides are document data: store them in `.pcc 20`
if they are not saved today (check `io.c` first).

**1.2 Smart Guides and Snap to Layers.** `view.show.smartGuides` and `view.snapTo.layers`: while
Move drags (one layer, a multi-selection or a group), snap the moving set's left/centre/right and
top/middle/bottom edges to the same edges of the other visible layers' **content bounds** and to the
canvas, within 6 screen px; draw magenta lines for the active matches (a new overlay — register it,
see section 0). Compute candidate edges once at drag start (`move_down`), not per frame. Snapping
must not disturb the backdrop cache path in `compose.c` (`cache_backdrop_begin_range`): it only
changes the offset fed to it.

**1.3 View commands.** `view.fitLayersOnScreen` (zoom to the selected layers' bounds),
`view.twoHundredPercent`, `view.flipHorizontal` (display-only mirror of the canvas view: a flag in
the view transform used by `app_canvas.c` for drawing *and* for mapping the pointer back to document
coordinates; the document is never flipped), `view.show.pixelGrid` (1 px grid at zoom ≥ 800 %),
`view.show.layerEdges`, `view.show.selectionEdges` (hide the ants without dropping the selection),
`view.extras` (Ctrl+H: hide guides, ants, layer edges, smart guides at once).

**1.4 Screen modes.** `view.screenMode.standard`, `fullScreenWithMenuBar` (hide toolbox, options bar,
dock, status bar), `fullScreen` (also the menu bar; Esc / F returns). F cycles, as in Photoshop.

---

## M2 — Type for posters

Type lives in `src/doc_text.c` (runs/paras), `src/plat_dwrite_win32.c` (DirectWrite),
`src/app_type*.c`, `src/engine_vector.c` (`layer_text_*`), `.pcc` text in `src/io_text.c`.

**2.1 Point vs paragraph text.** `type.convertToParagraphText` / `type.convertToPointText`. If the
text layer has no box concept yet, add one (box width/height; 0 = point text) to the text layer data,
wrap with DirectWrite's layout width, save it in `.pcc 20`. Dragging with the Type tool creates a
paragraph box; clicking creates point text.

**2.2 Text to vectors.** `type.convertToShape` and `type.createWorkPath`: get glyph outlines with
`IDWriteFontFace::GetGlyphRunOutline` (in `plat_dwrite_win32.c`, behind a small C API in
`plat_dwrite_win32.h`), convert the geometry sink's beziers into the shape layer data that
`engine_vector.c` / `ops_vector.c` already use. Convert to Shape replaces the text layer (one undo
step); Create Work Path adds a path to the Paths panel if paths exist, otherwise skip it and say so in
the report.

**2.3 Warp Text.** `type.warpText`: the 15 Photoshop warp styles (Arc, Arc Lower, Arc Upper, Arch,
Bulge, Shell Lower/Upper, Flag, Wave, Fish, Rise, Fisheye, Inflate, Squeeze, Twist), bend,
horizontal/vertical distortion. **`src/ops_warp.c` already has `ops_warp_eval_preset`** — use it.
Store the warp on the text layer (`.pcc 20`) and apply it when the text is rasterised in
`layer_text_rebuild`, so the text stays editable and sharp. Warping outlines (from 2.2) is better
than warping pixels if it is not much more work; say which you did.

**2.4 Small ones.** `type.pasteLoremIpsum` (insert at the caret, or create point text in the view
centre), `type.orientation.horizontal/vertical` (only if the renderer already honours vertical —
otherwise skip and report), `type.updateAllTextLayers` (re-run `layer_text_rebuild` on all),
`edit.findAndReplaceText` (extend the existing Ctrl+F search in `app_search.c` with a replace field;
one history step for Replace All).

---

## M3 — Layers, files and export (the poster workflow)

**3.1 Place.** `file.placeEmbedded`: open a file (any format `io_open` reads, including `.pcc`/PSD),
create a Smart Object from it at the view centre, fitted inside the canvas if larger, then enter Free
Transform on it (Enter commits, Esc removes the placed layer). Reuse `engine_smart_contents.c` for
layered sources. `file.placeLinked`: same but the Smart Object keeps the path and re-reads it when
the file's mtime changes (reuse the `app_smart_poll` mechanism); `layer.smartObjects.relinkToFile`,
`convertToEmbedded`, `embedAllLinked`, `convertToLinked` follow from that. If linked is too large for
this round, do only embedded and say so.

**3.2 Stack modes.** `layer.smartObjects.stackMode.*` (11 kinds). **`ops_stack_mode_rgba` in
`src/ops_stack.c` already exists and is unreachable.** On a Smart Object whose contents are layered
(the `pcc` kind made by Convert to Smart Object on several layers), compose each child layer, run the
stack mode per pixel over them, and use the result as the Smart Object's rendered source. Store the
mode on the Smart Object (`.pcc 20`); `None` restores the normal composite. Run it with `par_for`.

**3.3 Combine Shapes.** `layer.combineShapes.unite / subtractFrontShape / intersectShapeAreas /
excludeOverlappingShapes / mergeShapeComponents` on two or more selected shape layers. `src/ops_warp.c`
has `ops_poly_point_in` / `ops_poly_bool_eval` (point tests only); for real geometry port PhotoCraft's
path boolean code (search `crates/vector` and `crates/geom` for "boolean"/"union") rather than
writing a new clipper. Result: one shape layer, one undo step.

**3.4 Layer commands.** `layer.renameLayer` (starts the existing in-panel rename on the active row),
`layer.lockLayers` (dialog with the four lock checkboxes applied to all selected layers, one undo
step), `layer.rasterize.fillContent`, `layer.rasterize.vectorMask` (only if vector masks exist;
otherwise leave dead), `layer.matting.defringe` (width px), `removeBlackMatte`, `removeWhiteMatte`
(port PhotoCraft `algo/src/matting*.rs`; cphoto already has `src/ops_matting.c` — extend it).

**3.5 Export.** `layer.quickExportAsPng` (active layer trimmed to its content bounds, effects
included, save dialog), `layer.exportAs` / `file.export.layersToFiles` (each selected / each
top-level layer to PNG or JPEG in a folder, file names from layer names, quality option), all through
the existing WIC writers (`plat_image_win32.c`) and on a worker job with the loading bar
(`io_set_progress`).

**3.6 File commands.** `file.closeAll`, `file.closeOthers`, `file.revert` (reopen from disk, one
history step so Undo brings back the edited state — or no undo if that is how the app handles
reopening; say which), `file.saveACopy` (Save As without changing the document's path or dirty
flag), `image.duplicate` (new document tab with a copy; option "merged layers only").

**3.7 Selection.** `select.transformSelection` (Free Transform handles on the selection mask itself,
reusing `app_transform.c`'s box and `ops_transform.c` to warp the mask), `select.editInQuickMaskMode`
(Q: show the selection as a red 50 % overlay channel you paint on with the normal brush/eraser; Q
again converts back), `select.findLayers` (focus the Layers panel filter field), `select.isolateLayers`
(show only the selected layers in the panel).

---

## M4 — Photo filters (port from PhotoCraft)

All filters go through the existing filter path (`engine_filter.c`, dialogs in `gui_dlg_filter*.c`,
live preview like Gaussian Blur), are tile-banded on `par_for`, honour the selection and Smart Filter
use, and register a real `filter.*` command each.

**4.1 Already written, just wire:** `filter.stylize.wind` → `filter_stylize_wind_rgba`;
`filter.other.hsbHsl` → `filter_hsb_hsl_rgba`; `filter.lensCorrection` →
`filter_lens_correction_rgba` (distortion + vignette dialog); `filter.cameraRaw` →
`filter_camera_raw_rgba` (dialog with the `CameraRawParams` fields as sliders; this is the most
important photo-editing filter for Rob — give it a proper panel layout ported from PhotoCraft
`ui-egui` Camera Raw, not a bare slider list). All four live in `src/filters_photo.c`.

**4.2 Stylize.** Port from `algo/src/stylize.rs` / `stylize2.rs` / `oil.rs`: Oil Paint (stylization,
cleanliness, scale, bristle detail, lighting angle, shine), Diffuse, Extrude, Tiles, Trace Contour.

**4.3 Blur Gallery.** Port from `algo/src/gallery.rs` (+ `gallery/`): Tilt-Shift, Iris Blur, Field
Blur, Spin Blur, Path Blur. These need on-canvas handles (pins, ellipse, focus band) — implement them
as a canvas overlay mode (register it, section 0) with an options bar showing the blur amount and
OK/Cancel, like Photoshop's Blur Gallery workspace. Start with Tilt-Shift and Iris (most used in
posters); Field/Spin/Path only if time remains — say so in the report.

**4.4 Lighting Effects.** `filter.render.lightingEffects` from `algo/src/relight.rs` / `render*.rs`:
spot/point/infinite light, colour, intensity, texture channel; on-canvas light handle.

---

## M5 — Content-aware (last; only if M0–M4 are done)

Painting/retouch is Rob's lowest priority, but these two help photo cleanup for posters.

**5.1 Content-Aware Fill.** `edit.contentAwareFill`: port `algo/src/content_aware.rs`
(+ `content_aware/`, `inpaint*.rs`, `pyramid.rs`) to fill the selection from the rest of the active
layer; dialog with the sampling area (auto / custom brush is not needed — auto only), output to the
current layer or a new layer. On a worker job with progress.

**5.2 Remove Tool.** The dead toolbox slot "Remove Tool" (`src/gui_tools.c`, `'J'`): a brush that
paints a red stroke mask; on release, run the same fill as 5.1 over the stroke's area (port
`algo/src/remove.rs`). One history step per stroke.

---

## Out of scope this round (leave dead, don't stub)

Video layers and timeline, artboards and slices, OpenType submenus, font preview size, language
options, anti-alias submenu, CMYK/Lab/Indexed/Bitmap/Duotone modes (8-bit RGB only), proof setup,
pixel aspect ratio, Preferences pages that don't exist yet, Automate/Scripts/Variables/Data sets,
Image > Analysis and Count/Ruler/Note tools, Adaptive Wide Angle, Vanishing Point, Puppet Warp,
Select Sky/Focus Area, painting tools (Mixer Brush, Color Replacement, History/Art History brush,
Pattern Stamp), Print. Also **do not** reintroduce non-destructive raster transforms (`LayerTf`):
raster Free Transform is destructive on purpose; Smart Objects are the non-destructive path.

## Order and size

M0 → M1 → M2 → M3 → M4 → M5, one commit per numbered item. If an item turns out much bigger than
described, do the part that is clearly correct, leave the rest dead, and explain in the report —
a dead menu row is better than a live one that half works.
