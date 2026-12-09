# cphoto — poster round: report (branch `feat/poster-round`)

Started from `685a56d` (main). Work is on branch `feat/poster-round`, not pushed, not merged.
`build.bat` (which runs the rule check) is green at every commit, with no new warnings.

Checked by running things, not by reading code: `build.bat`, the `test_menu_coverage` gate,
`tools\run_m2_probe.bat`, `tools\run_m3_probe.bat` and `tools\run_m45_probe.bat` (real
documents, the real DirectWrite/GDI text layer; output below). The interface was not opened by
hand, so how the dialogs look is not verified.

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
  warp_h/warp_v`, `.pcc 20`), and `layer_text_rebuild` warps the rasterised glyphs through
  `ops_warp_eval_preset`, so the text stays editable. **Assumption:** the preset is applied as
  the inverse map and the glyphs are resampled, not the outlines.
- **Paste Lorem Ipsum** — at the caret while a text layer is being typed, else appended to the
  active text layer, else a new point text layer in the middle of the document.
- **Text to vectors** — `type.createWorkPath` and `type.convertToShape` read the font's own
  TrueType contours with GDI `GetGlyphOutlineW` + `GGO_NATIVE` (`plat_text_glyphs_win32.c`,
  through `Services.text_glyph_path`). Quadratic splines become cubic anchors.
  **Assumption:** `PATH_MAX_ANCHORS` 192 and `PATH_MAX_SUBPATHS` 48 hold a headline; a very long
  paragraph stops adding contours when they are full.
- **Find and Replace Text** — replaces every match in every text layer, counts them, one undo
  step; each hit is deleted and the replacement inserted so runs and paragraphs keep their style.
  **Assumption:** case-sensitive, literal text, no Find Next step.

### Evidence: `tools\run_m2_probe.bat`

    PASS  Convert to Paragraph Text sets a box width       wrap=1297 px
    PASS  paragraph text reflows (wraps) into more lines   1 line = 39 px high, wrapped to 420 = 230 px
    PASS  Convert to Point Text clears the box (one line)  wrap=0 px, height 39 px
    PASS  Vertical orientation lays the text top-to-bottom horizontal 1297x39 -> vertical 39x1297
    PASS  Warp Text bends the glyphs and keeps the text    style Arc bend 50%: 1297x39 -> 1297x49
    PASS  Paste Lorem Ipsum inserts the paragraph          8 -> 239 bytes: "HeadlineLorem ipsum dolor..."
    PASS  Find and Replace Text replaces across layers     matches=1, has IPSUM=yes, has ipsum=no
    PASS  Create Work Path builds real glyph outlines      paths 0 -> 1, contours=4, anchors=41
    PASS  Convert to Shape turns the layer into a shape    kind=5 (shape), contours=4
    PASS  every command pushed history
    M2 EVIDENCE OK (0 failures)

## M3 — Layers, files and export (24 menu rows live)

Engine: `src/engine_m3.c`. Shell: `src/app_m3_cmds.c` (the two dialogs, the file pickers, the
dispatch), registered in `APP_COMMANDS[]` so the menu row is live only when the command is.

- **Place Embedded / Place Linked** — `file.placeEmbedded` / `file.placeLinked` open a file,
  read it with `smart_load_contents` (any format `io_open` reads, `.pcc` and PSD included,
  keeping layers), build a Smart Object layer fitted inside the canvas and centred, and push one
  history step. A linked object keeps its path; `m3_refresh_linked` re-reads it when the file's
  mtime changed since the last read, and Embed All Linked drops the links.
  **Assumption:** the link list is kept in memory for the session, so a link is not saved in the
  `.pcc` and a placed object opens embedded next time. Place does not enter Free Transform
  automatically (Photoshop does); the placed layer is selected and can be transformed.
- **Stack modes** (11 rows) — `m3_stack_mode`. On a Smart Object that holds a layered `.pcc`, each
  child layer's pixels are read, `ops_stack_mode_rgba` runs the chosen statistic per pixel, and the
  result becomes the Smart Object's rendered source; `None` recomposes the plain stack from the
  stored contents. The menu order is alphabetical and the enum order is not, so a translation
  table maps them.
  **Assumption:** children must be pixel layers; a fill or adjustment child is skipped.
- **Combine Shapes** (5 rows) — `m3_combine_shapes` on 2+ selected shape layers. Unite and Merge
  Shape Components are exact paths (the subpaths go into one custom path, even-odd fill). Subtract,
  Intersect and Exclude compute the exact boolean from the layers' alpha and keep the result as a
  pixel layer (status says "pixels, not a path"). **Assumption:** this is the honest limit of the
  round — the three destructive booleans are pixel-exact but not an editable path. One undo step,
  the front shape's fill is kept either way.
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
- **Duplicate** — `image.duplicate` clones the document under a new id (the clone copies the id,
  so it is replaced) and gives it its own name; the merged variant flattens to one layer.
  **Assumption:** the menu command duplicates with layers (Photoshop asks); the merged option is
  the engine parameter, not a dialog yet.

### Evidence: `tools\run_m3_probe.bat`

    PASS  Image > Duplicate makes a second document       doc 2 -> 10, layers 2 -> 2, name "...copy"
    PASS  Duplicate with merged layers gives one layer
    PASS  File > Place Embedded puts the file in as a Smart Object  kind=6, source 160x100, placed 160px wide
    PASS  File > Place Linked keeps the file path         linked=1 path-set=1
    PASS  a changed linked file is re-read                refreshed=1, source now 90x60
    PASS  Embed all linked drops the link
    PASS  Stack Mode Mean averages the layers inside      before 1.00,0.00,0.00 -> mean 1.00,0.50,0.50
    PASS  Stack Mode None restores the plain composite    None -> 1.00,0.00,0.00
    PASS  Combine Shapes > Unite makes one shape of both  shape layers 2 -> 1, result 300x300, contours=2
    PASS  Subtract and Intersect give smaller geometry    subtract 100x150, intersect 100x200
    PASS  Layer > Lock Layers sets the lock flags         image-pixels lock=1
    PASS  Lock Layers with nothing ticked unlocks
    PASS  Defringe takes the fringe colour from the edge  edge alpha 0.77, red 0.00 -> 0.23
    PASS  Remove Black Matte divides the matte out        rgb 0.50 -> 1.00 at alpha 0.50
    PASS  Layer > Export As writes a real PNG             8-byte PNG signature
    PASS  each layer goes to its own file
    M3 EVIDENCE OK (0 failures)

Not shown individually: the other 9 stack modes run the same call with the same table (only Mean
and None are printed), Exclude and Merge share the Subtract / Unite code paths, and Remove White
Matte is the same function with `black = false`. The M3 probe runs the stack and combine paths
twice, which is how the missing newline and the freed `path_retain` bug were found.

## M4.2 / M4.3 — Stylize filters (all five work)

Code: the pixel work is in `src/filters_m45.c`; the parameters, defaults and apply cases in
`src/filters_ex.c`; the dialog controls in `src/gui_dlg_m45.c` (`draw_filter_controls` calls it
first); the ids in `src/gui_dlg_filter_ex.c`; the live ids in `src/gui_live.c`.

| Row | What it does | Dialog |
| --- | --- | --- |
| `filter.stylize.oilPaint` | One brush dab per cell: the cell takes the cluster mean of its centre, then a soft light band from the angle | Stylization, Cleanliness, Scale, Bristle Detail, Lighting Angle, Shine |
| `filter.stylize.diffuse` | One displaced sample per pixel: Normal / Darken Only / Lighten Only / Anisotropic | Mode, Radius, Direction |
| `filter.stylize.extrude` | Blocks of Size px, each pushed by its own brightness; Solid Front Faces, Mask Incomplete Blocks, Pyramid/Blocks | Size, Type, Depth, the two checkboxes |
| `filter.stylize.tiles` | Tiles of Size px moved by up to Maximum Offset, gaps filled by Background / Foreground / Wrap / Inverse Image | Number of Tiles, Maximum Offset, Fill With, Fill Blank Areas |
| `filter.stylize.traceContour` | One-pixel line where the luma crosses Level, with Lower/Upper Edge keeping a dead zone; white ground, black line | Level, Lower Edge, Upper Edge |

**Approximations, stated in the dialog title, in the note row and in the status line:** Oil Paint
is colour clusters and a light band, not a brush model; Diffuse is one sample per pixel, not a full
dither pass; Extrude is flat blocks with a pushed face, no 3D sides; Tiles is one displaced source
per tile with hard edges; Trace Contour is one pixel wide with no anti-aliasing.

## M4.4 — Blur Gallery and Lighting Effects (all six work)

| Row | What it does | Dialog |
| --- | --- | --- |
| `filter.blurGallery.fieldBlur` | Radius grows with the distance from the focus point | Blur, Focus X/Y, Focus Size, Feather |
| `filter.blurGallery.irisBlur` | Ellipse focus with an angle and a feathered rim | Blur, Center X/Y, Focus Width/Height, Angle, Feather |
| `filter.blurGallery.tiltShift` | Band focus across the angle, blurred outside | the same rows (Focus Width is the band's half-height) |
| `filter.blurGallery.pathBlur` | Blur runs along the angle over the length of the stroke | Blur, Focus X/Y, Focus Size, Feather |
| `filter.blurGallery.spinBlur` | Samples sweep around the focus | Blur, Focus X/Y, Focus Size, Feather |
| `filter.render.lightingEffects` | Spot / Point / Infinite light with a colour, intensity, radius and ambient level, added over the pixels | Light Type, Colour R/G/B, Intensity, Light X/Y, Radius, Ambient |

**Approximation, stated in the dialog:** the blurs are a disc or sweep average, so a highlight does
not become a bokeh polygon; the focus is a flat plateau with a feathered edge, not a depth map.
Lighting Effects shades with a colour light and an ambient level, with no surface texture channel.

## M5 — Content-Aware Fill and the Remove tool

- **`edit.contentAwareFill`** — `src/engine_m5.c`, `m5_content_aware_fill`. The selected pixels of
  the active raster layer are rebuilt by solving Laplace's equation inside the selection (240
  Gauss-Seidel sweeps), so the object goes away into its surroundings. With no selection it changes
  nothing, returns 0 and says "make a selection first". **Approximation, in the status line:** it
  samples this layer only and it does not invent texture, so a large hole comes out smooth.
  History gets "Content-Aware Fill".
- **Remove tool** — the toolbox row was `-1` (nothing). It now has `TOOL_REMOVE` with its own name
  and icon (`J`), the brush and the options bar ("Sample All Layers"), and a stroke runs the same
  content-aware patch as Spot Healing (`engine_retouch.c`). **Limit:** it is that patch, not a
  generative model, so a big stroke comes out smooth. It has no menu row, so it does not move the
  gate count.

### Evidence: `tools\run_m45_probe.bat`

A 160x120 document with a grey ramp, a red square, a checker and a noisy patch, driven through
`engine_filter_apply` and `m5_content_aware_fill` — the same calls the menu makes:

    PASS  a fresh document gives a raster layer                      ok
    PASS  Oil Paint calms detail into flat strokes                   changed 63.2%, noise variance 0.0101 -> 0.0067, edge 0.0154 -> 0.0073
    PASS  Diffuse displaces pixels                                   mode Normal       changed 64.0%, mean 0.462 -> 0.462
    PASS  Diffuse displaces pixels                                   mode Darken Only  changed 32.4%, mean 0.462 -> 0.450
    PASS  Diffuse displaces pixels                                   mode Lighten Only changed 32.6%, mean 0.462 -> 0.474
    PASS  Diffuse displaces pixels                                   mode Anisotropic  changed 63.1%, mean 0.462 -> 0.462
    PASS  Extrude cuts the picture into pushed blocks                changed 91.3%, block 20x20 flat: yes
    PASS  Tiles moves each tile and fills the gaps                   changed 87.2%, opaque 19200/19200
    PASS  Trace Contour draws one line at the level                  black 46.1% of the picture, binary output: yes
    PASS  Blur Gallery row blurs away from its focus                 Field Blur: changed 45.4%, focus kept: yes
    PASS  Blur Gallery row blurs away from its focus                 Iris Blur: changed 46.6%, focus kept: yes
    PASS  Blur Gallery row blurs away from its focus                 Tilt-Shift: changed 37.0%, focus kept: yes
    PASS  Blur Gallery row blurs away from its focus                 Path Blur: changed 24.9%, focus kept: yes
    PASS  Blur Gallery row blurs away from its focus                 Spin Blur: changed 52.2%, focus kept: yes
    PASS  Lighting Effects lights the layer                          changed 99.0%, luma at the light 0.396 -> 0.435
    PASS  Content-Aware Fill removes the selected square             selection 20x20, 400 px rebuilt, red 0.85 -> 0.46, green 0.06 -> 0.45
    PASS  Content-Aware Fill repeats on the same document            second pass rebuilt 400 px
    PASS  Content-Aware Fill asks for a selection                    no selection -> 0 px, status: make a selection first
    PASS  all eleven filters are dialog filters                      11/11 open a dialog, 11/11 take the full buffer
    M4/M5 EVIDENCE OK (0 failures)

The probe is what found the three real defects of this round: the gallery's focus was not a
plateau (it blurred from the focus out), the spot light was a cone that went dark at its own
centre, and Oil Paint's shine put high-frequency detail back into the brush. All three are fixed.

**Not verified:** nobody opened the interface by hand, so the new dialog rows, their order and the
note line are laid out by code, not by eye. No probe drags the Remove tool through the UI (it has
no window); it compiles and takes the same `finish_healing` call as Spot Healing, but the drag
itself was not exercised.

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
- The M4/M5 filters keep their extra values in `FilterExParams.m45[8]` / `i45[4]`, so a
  smart-filter record saves them without a new file version.

## Open questions

- The screen modes hide the bars but do not ask the window to go full screen; that is `main.c`
  window-style work if it should drop the title bar too.
- F is now the screen-mode key; no tool uses F, and `app_extra_key` takes it first.
