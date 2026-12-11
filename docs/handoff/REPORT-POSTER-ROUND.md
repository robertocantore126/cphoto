# cphoto — poster round: report (branch `feat/poster-round`)

Started from `685a56d` (main). Work is on branch `feat/poster-round`, not pushed, not merged.
`build.bat` (which runs the rule check) is green at every commit, with no new warnings.

Checked by running things, not by reading code: `build.bat`, the `test_menu_coverage` gate,
`tools\run_m2_probe.bat`, `tools\run_m3_probe.bat` and `tools\run_m45_probe.bat` (real
documents, the real DirectWrite/GDI text layer; output below). The interface was not opened by
hand, so how the dialogs look is not verified.

**Review fixes (2026-12-09, uncommitted on top of the branch).** A review found stand-ins where
PhotoCraft has the real thing, and some broken rows. Fixed and described in place below: the three
failing gates; Combine Shapes (now PhotoCraft's merge, an editable path); Duplicate (a new
window); Close All's save prompt; Esc order; Stack Mode (which layers stack, banded on the job
system); Place Linked with relink / embed / convert and the link saved in `.pcc 20`; Warp Text
(PhotoCraft's warp, not clipped); Convert to Shape from DirectWrite outlines; Oil Paint, Diffuse,
Extrude, Tiles, Trace Contour, Blur Gallery (with on-canvas pins), Lighting Effects,
Content-Aware Fill and the Remove tool ported from PhotoCraft. The committed UX-audit material
(`docs/UX-AUDIT-*.md`, `docs/ux-audit/`, `tools/ux_*.py`, `tools/__pycache__`) is untracked and
ignored; the files stay on disk. `tools\run_review_probe.bat` runs the review's own checks.

---

## M0 — Housekeeping

**0.1 Gate runner source list** — `cecbd7b`
- New `tools/sources.bat` holds `set ENGINE=` / `set PLAT=`, moved out of `build.bat`;
  `build.bat test`, `run_one_gate.bat` and `run_all_gates.bat` call it. The runners' own copy was
  missing `filters_vkei.c`, the `filters_gallery_*.c` files, `paint_erasers.c`,
  `ops_crop_warp.c` and `engine_persp_crop.c`, so no gate could build. It builds now.

**0.2 Smart Object menu rows** — `0b8e88a`
- `layer.smartObjects.editContents`, `.updateModifiedContent`, `.updateAllModifiedContent` were
  handled in `app_smart_command` but unknown to `cmd_live`: now in `APP_COMMANDS[]`.

**0.3 Panel aliases and the two bars** — `d46a844`
- `type.panels.character` / `.paragraph` map to `window.character` / `window.paragraph` through
  `CMD_ALIASES` (the other three Type > Panels rows have no panel and stay dead).
- `App.show_options` / `show_toolbox`; `window.panel.options` / `window.panel.tools` toggle them,
  with a tick in the menu. A hidden bar gets an empty rect, so the canvas takes the space.

## M1.3 / M1.4 — View commands and screen modes

Commit `2cca013`: `view.twoHundredPercent`, `view.fitLayersOnScreen` (selected layers' content
bounds), `view.show.pixelGrid` (now 800 % and switchable), `view.show.selectionEdges`,
`view.extras` (Ctrl+H), and the three `view.screenMode.*` with F cycling and Esc back.

Left dead in M1: the guide commands and smart guides (guides are one global array, not document
data, and need a `.pcc 20` block — that is the poster grid), `flipHorizontal` (a display-only flip
must reach every mapping) and `layerEdges` (no layer-edge overlay exists yet).

## M4.1 — Photo filters wired

Commit `f1e58b1`: `filter.cameraRaw`, `filter.lensCorrection`, `filter.stylize.wind`,
`filter.other.hsbHsl`. `filters.h` declares the four entries (`filter_camera_raw10` keeps
`CameraRawParams` private), `filters_ex.c` gives them a name, defaults, the full-buffer rule
(Lens Correction, Wind) or per-pixel rule, and the apply call; the dialog draws their controls.

## M2 — Type (all six commands work)

- **Point vs paragraph text** — `type.convertToParagraphText` / `type.convertToPointText`
  (`engine_text_cmds.c`). A paragraph box starts as wide as the text already is; the DirectWrite
  layout already wraps to `wrap_width` and saves it, so only the command was missing.
- **Text orientation** — `type.orientation.horizontal` / `.vertical` set `TextData.vertical`,
  which the layout already renders top-to-bottom.
- **Warp Text** — `type.warpText` opens a dialog (Style with all 15 presets, Bend, Horizontal and
  Vertical Distortion). The parameters live on the text layer (`TextData.warp_style/warp_bend/
  warp_h/warp_v`, `.pcc 20`), so the text stays editable. The warp is a port of PhotoCraft
  geom/warp.rs (`src/ops_warp_style.c`, `StyleWarp`): the style's 4x4 Bézier grid over the text's
  box, inverted per pixel by Newton steps (warm-started along the row) and resampled; the output
  grows to the warped bounds, so a bend is not clipped.
- **Paste Lorem Ipsum** — at the caret while a text layer is being typed, else appended to the
  active text layer, else a new point text layer in the middle of the document.
- **Text to vectors** — `type.createWorkPath` and `type.convertToShape` take DirectWrite's own
  outlines (`IDWriteFontFace::GetGlyphRunOutline` from a custom text renderer,
  `plat_text_glyphs_win32.c`) over the same paragraph layouts the rasteriser draws, so runs of
  other fonts and sizes, wrapping, underline / strikethrough, vertical text and the warp all come
  out as they render. The M2 probe compares the shape's coverage with the text's for each case.
  **Limit:** `PATH_MAX_SUBPATHS` 48 — a long paragraph stops adding contours when it is full.
- **Find and Replace Text** — replaces every match in every text layer, counts them, one undo
  step; each hit is deleted and the replacement inserted so runs and paragraphs keep their style.
  **Assumption:** case-sensitive, literal text, no Find Next step.

### Evidence: `tools\run_m2_probe.bat`

    PASS  Convert to Paragraph Text sets a box width                 wrap=1297 px, bounds 1297x39
    PASS  paragraph text reflows (wraps) into more lines             1 line = 39 px high, wrapped to 420 = 230 px
    PASS  Convert to Point Text clears the box (one line)            wrap=0 px, height 39 px
    PASS  Vertical orientation lays the text top-to-bottom           horizontal 1297x39 -> vertical 39x1297
    PASS  Warp Text bends the glyphs and keeps the text layer        style Arc bend 50%: 1297x39 -> 1377x306, style=1
    PASS  Paste Lorem Ipsum inserts the paragraph into the text layer 8 -> 239 bytes: HeadlineLorem ipsum dolor sit amet, cons...
    PASS  Find and Replace Text replaces across text layers          matches=1, has IPSUM=yes, has ipsum=no
    PASS  Create Work Path builds real glyph outlines                paths 0 -> 1, contours=4, anchors=40
    PASS  Convert to Shape turns the text layer into a shape of the outlines layer kind=5 (5=shape), contours=4, pixels 138x113 (text was 138x114)
    PASS  Convert to Shape matches runs + wrap + underline           ok=1 kind=5 subs=35 text 292x122 at 80,208 / shape 292x124 at 80,207, agree(1px) 1.0000
    PASS  Convert to Shape matches vertical text                     ok=1 kind=5 subs=34 text 39x507 at 97,202 / shape 40x507 at 96,202, agree(1px) 1.0000
    PASS  Convert to Shape matches warped (Arc) text                 ok=1 kind=5 subs=34 text 588x133 at 40,105 / shape 586x131 at 41,106, agree(1px) 1.0000
    PASS  noise floor: plain 80 pt line                              ok=1 kind=5 subs=22 text 576x78 at 87,210 / shape 576x79 at 87,209, agree(1px) 1.0000
    PASS  every command pushed history                               history steps=3
    M2 EVIDENCE OK (0 failures)

## M3 — Layers, files and export (24 menu rows live)

Engine: `src/engine_m3.c`. Shell: `src/app_m3_cmds.c` (the two dialogs, the file pickers, the
dispatch), registered in `APP_COMMANDS[]` so the menu row is live only when the command is.

- **Place Embedded / Place Linked** — `file.placeEmbedded` / `file.placeLinked` open a file,
  read it with `smart_load_contents` (any format `io_open` reads, `.pcc` and PSD included,
  keeping layers), build a Smart Object layer fitted inside the canvas and centred, one history
  step. A linked object keeps its file in `SmartData.link` (saved in `.pcc 20`); its pixels are
  read again when the file's time changes (`m3_refresh_linked`, polled by `app_smart_poll`).
  Relink to File, Convert to Embedded, Embed All Linked and Convert to Linked work on it.
  Place does not enter Free Transform automatically (Photoshop does).
- **Stack modes** (11 rows) — `m3_stack_mode`. On a Smart Object that holds a layered `.pcc`, the
  layers Photoshop stacks (pixel, type, shape and Smart Object layers, not groups or adjustments)
  are read and `ops_stack_mode_rgba` runs the statistic per pixel in row bands on the job system
  (about 16 MB of inputs per band) into the Smart Object's own source; `None` recomposes the
  plain stack. The menu order is alphabetical and the enum order is not, so a table maps them.
- **Combine Shapes** (5 rows) — `m3_combine_shapes`, a port of PhotoCraft shape.rs
  `merge_shape_layers`: the selected shape layers merge into the top-most (its fill, stroke,
  style and name stay); the bottom layer's components keep their operations and every component
  above takes Unite / Subtract / Intersect / Exclude (Merge Shape Components keeps each one's own).
  The result stays an exact, editable path; the rasteriser folds the components. Two differences
  from PhotoCraft: a component's holes stay holes (a letter keeps its counter), and Merge does not
  bake the result into one outline (it draws the same).
- **Lock Layers** — `layer.lockLayers` opens a four-checkbox dialog (Transparent Pixels, Image
  Pixels, Position, All), applies it to every selected layer in one history step; nothing ticked
  unlocks.
- **Matting** — `layer.matting.defringe` (width 1..32 px) takes each partly transparent pixel's
  colour from the opaque pixels near it; `removeBlackMatte` / `removeWhiteMatte` divide the matte
  out of the semi-transparent edge (colour = (c − (1 − a)·matte) / a).
- **Export As** — `layer.exportAs` saves the active layer, cropped to its content (effects
  included), through the WIC writer with the save dialog. `m3_export_layers_to_dir` writes each
  layer to its own file (used by the engine and available for File > Export Layers to Files,
  which stays dead this round because it needs a folder picker).
- **Duplicate** — `image.duplicate`: cphoto holds one document per window, so the copy is written
  to `%TEMP%\cphoto-dup\<id>\<name> copy.pcc` and opened in a second window as untitled
  (`--untitled`); this window's document is not touched. The merged variant composes the visible
  layers into one first.
- **Close All** is Close in a one-document window, with the same unsaved-changes prompt; **Esc**
  cancels what is in progress first and leaves a full-screen mode only when idle.

### Evidence: `tools\run_m3_probe.bat`

    PASS  Image > Duplicate writes a copy, this document stays     this doc 2 kept (2 layers), copy has 2 layers, name "m3_evidence copy.pcc"
    PASS  Duplicate with merged layers holds the picture           layers 1, merged pixel 0.20 0.40 0.90 a 1.00
    PASS  File > Place Embedded puts the file in as a Smart Object layer kind=6 (6=smart), source 160x100, placed 160px wide
    PASS  File > Place Linked keeps the file path                  linked=1
    PASS  a changed linked file is re-read                         refreshed=1, source now 90x60
    PASS  an unchanged linked file is not re-read                  
    PASS  Embed all linked drops the link                          
    PASS  Stack Mode Mean averages the layers inside the Smart Object before 1.00,0.00,0.00 -> mean 1.00,0.50,0.50
    PASS  Stack Mode None restores the plain composite             None -> 1.00,0.00,0.00
    PASS  Layer > Combine Shapes > Unite makes one shape of both   shape layers 2 -> 1, result 300x300 at (100,100), contours=2
    PASS  Subtract and Intersect give smaller, different geometry  subtract 100x150 (x 100..200), intersect 100x200
    PASS  Layer > Lock Layers sets the lock flags                  image-pixels lock=1 on active layer
    PASS  Lock Layers with nothing ticked unlocks                  
    PASS  Layer > Matting > Defringe takes the fringe colour from the edge edge alpha 0.77, red 0.00 -> 0.23
    PASS  Remove Black Matte divides the matte out                 rgb 0.50 -> 1.00 at alpha 0.50
    PASS  Layer > Export As writes a real PNG                      png exists=1, 8-byte signature, magic 8950
    PASS  each layer goes to its own file                          
    M3 EVIDENCE OK (0 failures)

Not shown individually: the other 9 stack modes run the same call with the same table (only Mean
and None are printed), Exclude and Merge share the Subtract / Unite code paths, and Remove White
Matte is the same function with `black = false`. The M3 probe runs the stack and combine paths
twice, which is how the missing newline and the freed `path_retain` bug were found.

## M4.2 / M4.3 — Stylize filters (all five work, ported)

Code: each filter is a port of PhotoCraft's own (`crates/algo/src`), rows through `par_for`:
`src/filters_oil.c` (oil.rs), `src/filters_stylize.c` (stylize2.rs: Diffuse, Extrude, Tiles,
Trace Contour); parameters, PhotoCraft's defaults and apply cases in `src/filters_ex.c`; dialog
rows in `src/gui_dlg_m45.c`. The first versions of this round were stand-ins written from the
menu names; the review found that and they were replaced (the old `filters_m45.c` is gone).

| Row | Ported from | Dialog |
| --- | --- | --- |
| `filter.stylize.oilPaint` | oil.rs: structure-tensor strokes, bristle texture, lit relief | Stylization, Cleanliness, Scale, Bristle Detail, Lighting + Angle, Shine |
| `filter.stylize.diffuse` | stylize2.rs diffuse: Normal / Darken Only / Lighten Only / Anisotropic | Mode |
| `filter.stylize.extrude` | stylize2.rs extrude: Blocks / Pyramids, random or level-based depth | Type, Size, Depth, Level-based, Solid Front Faces, Mask Incomplete Blocks |
| `filter.stylize.tiles` | stylize2.rs tiles | Number of Tiles, Maximum Offset %, Fill Empty Area With |
| `filter.stylize.traceContour` | stylize2.rs trace_contour | Level, Lower / Upper Edge |

## M4.4 — Blur Gallery and Lighting Effects (all six work, ported)

- **Blur Gallery** — `src/filters_blur_gallery.c`, a port of gallery.rs (Field, Iris, Tilt-Shift,
  Path, Spin over its 7-level variable blur). Pins are edited on the canvas while the dialog is
  open: `src/gui_blur_pins.c` is a registered overlay (`"blurPins"` in `OVERLAYS[]`, before the
  dialog) with centre, radius, rotation, feather and tilt handles; a click adds a Field / Spin pin
  or a Path point, a right-click on a centre removes it, and every finished drag re-runs the
  preview. Storage: `i45[0]` pin count, pins in `kernel[]`, Iris / Tilt in `m45` (filters.h).
- **Lighting Effects** — `src/filters_lighting.c`, a port of render.rs `lighting`: Blinn–Phong
  shading of the layer as a surface, bumped by a texture channel, under one Spot / Point /
  Infinite light; PhotoCraft's `Light::default` and its gloss / metallic / exposure / ambience /
  height defaults. The light's colour lives in `kernel[11..13]`, not `fg`: the engine overwrites
  `fg` with the foreground swatch (that turned the first version's light black). One light only:
  PhotoCraft takes a list.

## M5 — Content-Aware Fill and the Remove tool

- **`src/inpaint.c`, `inpaint_level.c`, `inpaint_solver.c`** port PhotoCraft's inpaint.rs and
  inpaint/*: multi-scale completion (Wexler et al.) with a PatchMatch match field, onion-peel start
  at the coarsest level, thin holes measured by their thickness, the similarity-weighted vote and
  the Image Melding colour adaptation. The moments PhotoCraft caches per patch are recomputed (the
  same sums), and its wavefront sweep is left out (it gives the same field as the band sweep).
- **`edit.contentAwareFill`** (`engine_m5.c`) fills from Photoshop's sampling window
  (`inpaint_sampling_window`, content_aware.rs) with the Default colour adaptation; a membrane only
  when nothing in the window can be copied. **Not ported:** the Auto sampling area (the whole
  window is the source) and the rotation / scale / mirror variants (no options dialog here).
- **Remove tool** and **Spot Healing › Content-Aware** (`engine_retouch.c`) complete the stroke the
  same way; Remove also takes what a closed stroke encloses (remove.rs `close_loops`) and reads a
  48 px margin. **Gap:** PhotoCraft's Remove uses its non-local variant (nonlocal.rs: texture
  features, best patch per pixel, gradient-domain seams), not ported; Remove shares the completion.

### Evidence: `tools\run_m45_probe.bat`

A 160x120 document (grey ramp, red square, checker, noisy patch), driven through
`engine_filter_apply` and `m5_content_aware_fill` as the menu does, plus a striped document:

    PASS  a fresh document gives a raster layer                      ok
    PASS  Oil Paint calms detail into flat strokes                   changed 87.1%, noise variance 0.0101 -> 0.0036, edge 0.0154 -> 0.0513
    PASS  Diffuse displaces pixels                                   mode Normal       changed 13.3%, mean 0.462 -> 0.463
    PASS  Diffuse displaces pixels                                   mode Darken Only  changed 6.4%, mean 0.462 -> 0.456
    PASS  Diffuse displaces pixels                                   mode Lighten Only changed 6.9%, mean 0.462 -> 0.469
    PASS  Diffuse displaces pixels                                   mode Anisotropic  changed 6.1%, mean 0.462 -> 0.462
    PASS  Extrude cuts the picture into pushed blocks                changed 90.9%, block 20x20 flat: yes
    PASS  Tiles moves each tile and fills the gaps                   changed 19.3%, opaque 19200/19200
    PASS  Trace Contour draws one line at the level                  black 1.9% of the picture, binary output: yes
    PASS  Blur Gallery row blurs away from its focus                 Field Blur: changed 46.8%, focus kept: no
    PASS  Blur Gallery row blurs away from its focus                 Iris Blur: changed 37.7%, focus kept: yes
    PASS  Blur Gallery row blurs away from its focus                 Tilt-Shift: changed 26.9%, focus kept: yes
    PASS  Blur Gallery row blurs away from its focus                 Path Blur: changed 38.6%, focus kept: no
    PASS  Blur Gallery row blurs away from its focus                 Spin Blur: changed 1.7%, focus kept: no
    PASS  Lighting Effects lights the layer                          changed 95.7%, luma at the light 0.502 -> 0.706, mean 0.462 -> 0.410
    PASS  Content-Aware Fill removes the selected square             selection 20x20, 400 px rebuilt, red 0.85 -> 0.45, green 0.06 -> 0.45
    PASS  Content-Aware Fill repeats on the same document            second pass rebuilt 400 px on the same selection
    PASS  Content-Aware Fill asks for a selection                    no selection -> 0 px, status: Content-Aware Fill: make a selection first
    PASS  Content-Aware Fill copies the surrounding texture          576 px in 69 ms, stripe edges 115.2 (surroundings 115.2), red excess 0.00
    PASS  all eleven filters are dialog filters                      11/11 open a dialog, 11/11 take the full buffer
    M4/M5 EVIDENCE OK (0 failures)

Where the thresholds moved, the probe says why in a comment: the old ones measured the stand-ins.
Oil Paint's lit bristle relief adds stroke edges (the noise variance is what must fall); Diffuse's
Darken / Lighten / Anisotropic move about half as many pixels as Normal on a ramp; Extrude is tested
with Solid Front Faces on (off by default, as in Photoshop); the default Field Blur is one pin, so
everything blurs; a spin's symmetric arc averages a linear ramp back to itself.

`tools\run_review_probe.bat` drives the Remove tool through `tool_down` / `tool_move` / `tool_up`:

    CAF 1000^2, 220px hole: 48400 px, 464 ms, centre rgb 0.50 0.50 0.50 (grey 0.50 expected) status "Content-Aware Fill: 48400 pixels filled from the surroundings"
    REMOVE line: 90 ms, red excess 0.000, stripe edges 36.0 (reference 36.0); loop: disc red excess 0.000; history "Created remove"
    REMOVE OK

**Not verified:** the interface was not opened by hand, so the dialog rows and the blur-pin handles
are laid out by code, not by eye; filter output was checked by numbers, not against PhotoCraft's
pixels (no PhotoCraft build was run).

## Not done

Still dead, and outside this turn's list: the M1 guide commands and smart guides, `flipHorizontal`,
`layerEdges`, `file.export.layersToFiles` and the rest of File > Export, `edit.contentAwareScale`,
`layer.rasterize.fillContent`, and the untouched Image > Variables / Analysis, Vector Mask and
Video Layer groups. `tools/menu-dead-baseline.txt` is now 299 (was 311): the twelve rows above.

## Switches and data

- No new environment switch: every new id is a purely new command.
- `.pcc` is now `PCCDOC20`: the text record gained the three warp fields, read only when
  `ver >= 20`. A 19 file still opens with no warp, which is what it had.
- Place/Linked and the stack modes reuse the Smart Object data as it was; no new file fields.
- `tools/menu-dead-baseline.txt` follows the gate's own count; it is 299 after this round.
- The M4/M5 filters keep their extra values in `FilterExParams.m45[8]` / `i45[4]` / `kernel[]`,
  so a smart-filter record saves them without a new file version. Their layout changed in the
  review fixes; no file outside this unmerged branch holds the old one.

## Open questions

- The screen modes hide the bars but do not ask the window to go full screen; that is `main.c`
  window-style work if it should drop the title bar too.
- F is now the screen-mode key; no tool uses F, and `app_extra_key` takes it first.
