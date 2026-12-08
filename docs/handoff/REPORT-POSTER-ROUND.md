# cphoto — poster round: report (branch `feat/poster-round`)

Started from `685a56d` (main). Work is on branch `feat/poster-round`, not pushed, not merged.
`build.bat` (which runs the rule check) is green at every commit, with no new warnings.

Checked by running things, not by reading code: `build.bat`, the `test_menu_coverage` gate, and
`tools\run_m2_probe.bat` (a real document, the real DirectWrite/GDI text layer; output below).
The interface was not opened by hand, so how the new dialogs look is not verified.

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
data, and need a `.pcc 20` block — that is the poster grid and the next item), `flipHorizontal`
(a display-only flip must reach every mapping) and `layerEdges` (no layer-edge overlay exists yet).

## M4.1 — Photo filters wired

Commit `f1e58b1`: `filter.cameraRaw`, `filter.lensCorrection`, `filter.stylize.wind`,
`filter.other.hsbHsl`. `filters.h` declares the four entries (`filter_camera_raw10` keeps
`CameraRawParams` private), `filters_ex.c` gives them a name, defaults, the full-buffer rule
(Lens Correction, Wind) or per-pixel rule, and the apply call; the dialog draws their controls.

## M2 — Type (all six commands work)

- **Point vs paragraph text** — `type.convertToParagraphText` / `type.convertToPointText`
  (`engine_text_cmds.c`). A paragraph box starts as wide as the text already is, as Photoshop does;
  the DirectWrite layout already wraps to `wrap_width` and saves it, so only the command was missing.
- **Text orientation** — `type.orientation.horizontal` / `.vertical` set `TextData.vertical`, which
  the layout already renders top-to-bottom.
- **Warp Text** — `type.warpText` opens a dialog (Style with all 15 presets, Bend, Horizontal and
  Vertical Distortion). The parameters live on the text layer (`TextData.warp_style/warp_bend/
  warp_h/warp_v`, `.pcc 20`), and `layer_text_rebuild` warps the rasterised glyphs through
  `ops_warp_eval_preset`, so the text stays editable and sharp and the warp runs again on every edit.
  **Assumption:** the preset is applied as the inverse map (output → input) and the glyphs are
  resampled, because warping the outlines would have meant a second geometry pipeline. It bends,
  but a very large Bend can clip at the bitmap margin, which grows with the bend.
- **Paste Lorem Ipsum** — `type.pasteLoremIpsum`: at the caret while a text layer is being typed
  (one undo step), else appended to the active text layer, else a new point text layer in the
  middle of the document.
- **Text to vectors** — `type.createWorkPath` and `type.convertToShape` read the font's own
  TrueType contours with GDI `GetGlyphOutlineW` + `GGO_NATIVE` (`plat_text_glyphs_win32.c`, called
  through a new `Services.text_glyph_path`, so the engine still has no Win32). Quadratic splines
  become cubic anchors. Create Work Path adds the path to the Paths panel; Convert to Shape turns
  the text layer into a custom shape layer with the same outlines, in place, one history step.
  **Assumption:** `PATH_MAX_ANCHORS` went 64 → 192 and `PATH_MAX_SUBPATHS` 8 → 48 (a short
  headline fits; a long paragraph stops adding contours when they are full, silently for now).
- **Find and Replace Text** — `edit.findAndReplaceText` opens a dialog; OK replaces every match in
  every text layer, counts them, and pushes one history step. Each hit is deleted and the
  replacement inserted, so the runs and paragraphs around it keep their style.
  **Assumption:** case-sensitive, literal text, no "Find Next" step, no regular expressions.

### Evidence (tools\run_m2_probe.bat, real document, real font)

    PASS  Convert to Paragraph Text sets a box width       wrap=1297 px, bounds 1297x39
    PASS  paragraph text reflows (wraps) into more lines    1 line = 39 px high, wrapped to 420 = 230 px
    PASS  Convert to Point Text clears the box (one line)   wrap=0 px, height 39 px
    PASS  Vertical orientation lays the text top-to-bottom  horizontal 1297x39 -> vertical 39x1297
    PASS  Warp Text bends the glyphs and keeps the text layer  style Arc bend 50%: 1297x39 -> 1297x49
    PASS  Paste Lorem Ipsum inserts the paragraph           8 -> 239 bytes: HeadlineLorem ipsum dolor...
    PASS  Find and Replace Text replaces across text layers  matches=1, has IPSUM=yes, has ipsum=no
         glyph path direct: ok=1 contours=4
    PASS  Create Work Path builds real glyph outlines        paths 0 -> 1, contours=4, anchors=41

All ten checks pass. Convert to Shape reported
`layer kind=5 (shape), contours=4, pixels 138x113 (text was 138x114)`: the text layer became a
shape layer with the same four outlines and the same pixels, one history step. Its first run
hung the probe; the cause was a use-after-free (`path_retain` counts on the same pointer, then the
code freed it). That is fixed, and the probe finishes with `M2 EVIDENCE OK (0 failures)`.

## Not done

M3 (Place/Linked, stack modes, Combine Shapes, lock/defringe/matte, export-as, Duplicate),
M4.2–M4.4 (Oil Paint, Diffuse, Extrude, Tiles, Trace Contour; Blur Gallery; Lighting Effects),
M5 (content-aware fill, Remove tool), and the M1 guide commands. Every one of those rows is still
dead.

## Switches and data

- No new environment switch: every new id is a purely new command.
- `.pcc` is now `PCCDOC20`: the text record gained the three warp fields, read only when
  `ver >= 20`. A 19 file still opens with no warp, which is what it had.
- Path limits went up (above). `tools/menu-dead-baseline.txt` follows the gate's own count.

## Open questions

- The screen modes hide the bars but do not ask the window to go full screen; that is `main.c`
  window-style work if it should drop the title bar too.
- F is now the screen-mode key; no tool uses F, and `app_extra_key` takes it first.
