# cphoto — poster round: report (branch `feat/poster-round`)

Started from `685a56d` (main). Work is on branch `feat/poster-round`, not pushed, not merged.
`build.bat` (which runs the rule check) is green at every commit, with no new warnings.

Checked by running things, not by reading code: `build.bat`, the `test_menu_coverage` gate,
`tools\run_m2_probe.bat` and `tools\run_m3_probe.bat` (real documents, the real DirectWrite/GDI
text layer; output below). The interface was not opened by hand, so how the dialogs look is not
verified.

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

## Not done

M4.2–M4.4 (Oil Paint, Diffuse, Extrude, Tiles, Trace Contour; Blur Gallery; Lighting Effects),
M5 (content-aware fill, Remove tool), the M1 guide commands, `file.export.layersToFiles`, and the
remaining File > Export rows. Every one of those rows is still dead.

## Switches and data

- No new environment switch: every new id is a purely new command.
- `.pcc` is now `PCCDOC20`: the text record gained the three warp fields, read only when
  `ver >= 20`. A 19 file still opens with no warp, which is what it had.
- Place/Linked and the stack modes reuse the Smart Object data as it was; no new file fields.
- `tools/menu-dead-baseline.txt` follows the gate's own count.

## Open questions

- The screen modes hide the bars but do not ask the window to go full screen; that is `main.c`
  window-style work if it should drop the title bar too.
- F is now the screen-mode key; no tool uses F, and `app_extra_key` takes it first.
