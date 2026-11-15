# cphoto — next changes plan (for Gemini Argon)

2026-11-15 · source: https://claude.ai/artifact/KvqDbsUKmKe6Tp8PNApVSZ (this file is a copy; the doc is the live version)

## Context

cphoto is a plain C17 Win32 port of PhotoCraft's engine and Pro workspace, in `Documents/XuanZhi9/cphoto` (remote `robertocantore126/cphoto`). This plan lists the next changes for Gemini Argon in five lanes: engine, tools, effects, UX and interaction. Every item names the PhotoCraft Rust source to port from (clone at `Documents/XuanZhi9/photocraft`, upstream main 2be1d6e19).

**Starting point.** Start from `main` after `feat/psd-layer-effects` is merged (verdict below). Today cphoto has 13 tools (move, rect/ellipse marquee, lasso, polygonal lasso, brush, pencil, eraser, bucket, gradient, eyedropper, hand, zoom), 17 adjustment layers, layer masks, clipping, 4 filters (Gaussian, Box, Unsharp Mask, Add Noise), a scratch disk, compact tiles, `.pcc` 06, and a PSD/PSB reader with layer effects.

**Verdict on `feat/psd-layer-effects` (checked 2026-11-15).**

| What | State | Result |
| --- | --- | --- |
| 9 committed commits, 8f5b839..20cf810 | `main` is an ancestor, so it is a fast-forward | Clean build, `check` 0 errors, every gate OK |
| PSB gate on weird-1.psb vs Photoshop's flattened copy | Ratchet 11.9 mean, 66% exact | Mean 10.279, 67.46% exact, 45 effects drawn, 0 left out |
| Uncommitted work in the main checkout (Layer Style dialog, effects stored on the layer as planes, `app_fx.c`, `engine_fx.c`) | Not committed, 17 files changed + 2 new | Builds, all gates and the PSB gate pass with the same numbers |

The committed branch can be merged as is. The uncommitted Layer Style work should be committed on the branch first, after these fixes:

- `.pcc` stores effects by setting bit 2 of the `visible` byte and dumping `sizeof(Fx)` raw, while the header still says 06. An older reader takes the blob for the next layer and corrupts the file. Bump to **.pcc 07** and write the effect fields one by one with a length per effect, so a later `FxEffect` change does not break saved files.
- `src/app.c` is 1434 lines against the 800-line rule (it passes only because it sits in the `check` baseline). Do not grow it further; new UI goes in its own file, as `app_fx.c` does.
- Each `Layer` now carries `Fx` (12 effects) and an `FxStack` of 40 planes inline. Every history snapshot copies that per layer. Move both behind a pointer that is NULL for layers without effects.
- `fx_ensure_kind` returns the last effect when the list is full, so a new kind silently overwrites another. Refuse instead.
- The PSB report still says effects are "drawn as N layers"; they are planes now.
- The dialog was not tried in the running app.

**Rules for the implementer.**

- Write code only. No tests, benchmarks or measurements: Rob and Claude verify afterwards.
- It must build: `cmd /c "<abs path>\build.bat"` (and `build.bat test` must still compile). Keep `docs/RULES.md`: 800 lines per file, 120 per function, tracer zones on new hot paths.
- Port PhotoCraft's formulas and constants, do not invent them. Read the Rust file named in each item first.
- Put each new behaviour that changes existing output behind an env var (`CPHOTO_<NAME>=0` turns it off) so it can be compared later.
- One branch per lane (`feat/<lane>-<topic>`), small commits, and a short report at the end in `docs/handoff/`: what changed, where, what is unfinished.
- New `.pcc` content means a new format number; keep reading every older one.

**Parallel GUI lane (DeepSeek).** DeepSeek builds the PhotoCraft GUI shell 1:1 on branch `feat/gui-shell` (plan: `docs/handoff/DEEPSEEK-GUI-PLAN-2026-11-15.md`): full menu tree, toolbox with flyouts, options bars, panels and dialog shells, with everything that has no function shown disabled. To avoid conflicts: do the engine and tool work first and leave `src/ui.*`, `src/app*.c` and `src/gui_*.c` alone. UX/IN items that draw interface wait until `feat/gui-shell` is merged. After that, light up a menu item by adding a `Command` with the catalog id in `COMMANDS[]`, and fill the empty `gui_dlg_*_ok` function of its dialog; do not redraw the GUI.

## Engine

The engine already scales (scratch disk, compact tiles, tile-set invalidation); the gaps are real groups, tight invalidation, the missing PSD content and writing files back. Status and Italian notes live in `docs/ENGINE-LARGE-DOCS.md`; keep it updated.

| # | Change | cphoto today | Port from PhotoCraft |
| --- | --- | --- | --- |
| EN1 | **Real layer groups** (E3.6): a `LAYER_GROUP` kind with children, pass-through vs isolated blending, group opacity, group masks, collapse in the panel. PSD groups import as groups, not flattened. | Groups are flattened approximately on import (largest remaining error on weird-1: 22.3 levels where a group is involved) | `crates/compose/src/composite.rs`, `crates/engine/src/group_options.rs`, `crates/psd/src` section dividers (`lsct`) |
| EN2 | **Invalidate the changed tiles, not the bounding box.** Commands still invalidate `surface_tile_bounds`: a sparse layer dirties 48 tiles where 8 change (`test_work_budget` prints it). Have `edit_begin/edit_end` and each op return the tile set it wrote. | `src/engine_inval.c` diffs only for history moves | `crates/compose/src/fx_cache.rs`, `crates/compose/src/bounds.rs` |
| EN3 | **Cache effect planes per layer and rebuild them off the UI thread.** After the Layer Style work every stroke end calls `session_refresh_layer_fx`, which recomputes the distance field of the whole layer. Rebuild only the effect's dirty region and run it on `par` jobs. | `src/engine_fx.c`, `src/psd_fx_dist.c` | `crates/compose/src/fx_cache.rs`, `crates/compose/src/effects/distance.rs` |
| EN4 | **Smart objects and text as stored pixels with their transform kept**, so they move and scale from the source pixels instead of the flattened copy. Linked/embedded data kept in the `.pcc`. | Shown as stored pixels, 12.6% of weird-1 cells, error 20.5 | `crates/io/src/smart_map.rs`, `crates/io/src/psd_export/smart.rs`, `crates/compose/src/smart_mix.rs` |
| EN5 | **N-stop and non-Classic gradient maps** (16 layers on the reference PSB). | Only Classic, 2 stops | `crates/io/src/gradient_bake.rs` |
| EN6 | **ZIP / ZIP-with-prediction channels** in the PSD reader (inflate in C, no dependency). | Refused with a message | `crates/psd/src` (channel decode), `crates/codecs` |
| EN7 | **PSD/PSB writer** (E6): layers, masks, adjustments, effects (`lfx2`), groups, composite. Then `.pcc` written in streaming from the scratch disk. | Reader only | `crates/io/src/psd_export/`, `crates/psd/src` |
| EN8 | **16-bit and 32-bit documents** end to end (tiles, compose, adjustments, PSD read/write). | 8-bit paths, 16-bit rules only inside adjustments | `crates/raster/src`, `crates/color/src` |
| EN9 | **Free Transform / resample engine**: bilinear, bicubic, and PhotoCraft's Preserve Details path, used by Image Size, Canvas Size, rotate canvas and Free Transform (TO2). | Flip canvas only | `crates/ops/src/transform.rs`, `crates/algo/src/resample.rs` |
| EN10 | **D3D11 view compositor** (E5): CPU stays the reference, GPU only for display, per-document fallback to CPU. | CPU only | `crates/gpu/src/compose.wgsl` → HLSL |

Order inside the lane: EN1 → EN2 → EN3 → EN9 → EN5 → EN6 → EN4 → EN7 → EN8 → EN10.

## Tools

cphoto has 13 of PhotoCraft's ~65 tools; the next ones are the everyday Photoshop tools, in this order. Each tool is a `TOOL_*` entry, an icon, an options bar and its engine op; keep the op headless in `ops.c`/`paint.c` (or a new file) and the UI in an `app_*.c` file.

| # | Tool | What to build | Port from PhotoCraft |
| --- | --- | --- | --- |
| TO1 | **Crop** (C) | Crop box with handles, rotate outside the box, ratio presets, Delete Cropped Pixels, Enter commits / Esc cancels | `ui-egui/src/tools/crop_ui.rs`, `crop_overlay.rs`, `crop_presets.rs`, `crop_straighten.rs` |
| TO2 | **Free Transform** (Ctrl+T) on the layer or the selection | Scale, rotate, skew, distort, perspective; Shift keeps ratio (Photoshop 2019+ default), Alt from centre; interpolation from EN9 | `ui-egui/src/tools/transform_tool.rs`, `move_box.rs`, `crates/ops/src/transform.rs` |
| TO3 | **Magic Wand** (W) | Tolerance, contiguous, anti-alias, sample all layers, add/subtract/intersect | `crates/algo/src/selection`, `crates/ops/src/selection.rs` |
| TO4 | **Quick Selection** and **Object Selection** | Quick Selection first (graph cut on edges); Object Selection after, it needs the segmenter | `crates/algo/src/segment`, `crates/ops/src/segment.rs`, `ui-egui/src/tools/object_finder.rs` |
| TO5 | **Clone Stamp** (S) and **Healing / Spot Healing** (J) | Alt-click source, aligned, sample current/below/all; healing = Poisson blend of the cloned patch | `crates/engine/src/cmd/retouch_cmds/clone.rs`, `heal.rs`, `dab.rs`, `crates/ops/src/poisson.rs`, `crates/paint/src/retouch.rs` |
| TO6 | **Dodge / Burn / Sponge** (O) and **Blur / Sharpen / Smudge** | Range (shadows/midtones/highlights), exposure, protect tones; smudge with finger painting | `crates/paint/src/retouch.rs`, `ui-egui/src/tools/retouch_ui.rs` |
| TO7 | **Type** (T), horizontal first | Point text and paragraph text as a text layer, font, size, colour, alignment; rasterize on demand | `crates/text`, `ui-egui/src/tools/type_tool/` |
| TO8 | **Shapes** (U): rectangle, ellipse, line, polygon | As shape layers (fill + stroke), not pixels; corner radius | `crates/vector`, `ui-egui/src/tools/vector_ui/shapes.rs`, `shape_options.rs`, `corner_radius.rs` |
| TO9 | **Pen** (P) and path selection | Paths panel, make selection from path, stroke/fill path | `ui-egui/src/tools/vector_ui/pen.rs`, `path_components.rs`, `direct_select.rs` |
| TO10 | **Magnetic Lasso**, **Background / Magic Eraser**, **Color Replacement**, **Mixer Brush**, **History Brush** | Lower priority, in this order | `crates/ops/src/magnetic.rs`, `crates/paint/src/bg_erase.rs`, `replace.rs`, `mixer.rs`, `engine/src/cmd/history_source_cmds.rs` |

**Brush engine upgrades** (shared by brush, eraser, clone, heal and retouch tools):

- Pressure for size, opacity and flow with PhotoCraft's curves; tilt where the tablet reports it (`crates/paint/src/dynamics.rs`, `curve.rs`, `crates/tablet`).
- Smoothing with Pulled String and Catch-up (`crates/paint/src/brush.rs`, `ui-egui/src/tools/stroke_trail.rs`).
- Spacing, angle, roundness, scatter, and sampled tips from ABR (`crates/paint/src/presets.rs`, `procedural.rs`).
- Shift-click straight lines and Shift-drag 0/45/90° constraint (`ui-egui/src/tools/stroke_constraint.rs`).
- Symmetry painting, later (`crates/paint/src/symmetry.rs`).
- Scale one master tip instead of re-rasterizing per dab when pressure changes the size.

## Effects

Layer effects now import and (in the uncommitted work) can be edited; the next step is a complete Layer Style, then non-destructive filters and the remaining adjustments.

**Layer styles**

| # | Change | Port from PhotoCraft |
| --- | --- | --- |
| FX1 | Finish and commit the Layer Style dialog with the fixes listed in Context (.pcc 07, pointer-held `Fx`/`FxStack`, no silent overwrite). | `ui-egui/src/dialogs/layer_style.rs`, `crates/engine/src/layer_style.rs` |
| FX2 | **Blending Options** page: Fill vs Opacity per effect class, Knockout, Blend Interior Effects as Group, Blend Clipped Layers as Group, Transparency Shapes Layer, Layer Mask Hides Effects, and **Blend If** sliders (split with Alt). | `crates/compose/src/psblend.rs`, `crates/compose/src/advanced.rs` |
| FX3 | **Pattern Overlay**, stroke filled with gradient or pattern, bevel **Texture** and **Contour** sub-pages. Needs a pattern store (also used by Fill and the pattern stamp). | `crates/compose/src/pattern.rs`, `crates/paint/src/pattern_cache.rs`, `crates/compose/src/effects/bevel.rs` |
| FX4 | **Several instances of one effect** (Photoshop allows up to 10 strokes, shadows, inner shadows, colour/gradient overlays). `fx_ensure_kind` keeps one per kind today. | `crates/engine/src/layer_style.rs` |
| FX5 | **Global Light** shared across layers, **Use Global Light** per effect, a contour editor reusing the Curves graph (`app_props_curves.c`). | `crates/engine/src/layer_style.rs` |
| FX6 | Layer menu items: Copy / Paste / Clear Layer Style, Scale Effects, Create Layer(s) from style, Hide All Effects; drag the fx badge to another layer to move it, Alt-drag to copy. | `ui-egui/src/panels` (layers), `crates/engine/src/cmd` |
| FX7 | Close the remaining bevel/chisel gap (worst 34–38 levels on the fixtures). Port the bevel exactly rather than tuning: Photoshop's chisel works on the distance, smooth on a blurred height. | `crates/compose/src/effects/bevel.rs`, `distance.rs`, `blur.rs` |

**Filters** (today: Gaussian, Box, Unsharp Mask, Add Noise in `src/filters.c`)

- **Smart Filters**: a filter stack on a layer, each with its own parameters, blend mode, opacity and a shared filter mask; re-run on change. Port `crates/compose/src/filter_mask.rs` and `ui-egui/src/dialogs/smart_filter_dialog.rs`. Needs EN4-style kept source pixels.
- Then port, in this order: High Pass, Median, Dust & Scratches, Minimum/Maximum (`crates/ops/src/rank.rs`, `other.rs`), Motion Blur, Radial Blur, Surface Blur, Lens Blur (`blur.rs`, `blur2.rs`, `shape_blur.rs`), Smart Sharpen (`sharpen.rs`), Reduce Noise (`denoise.rs`), Pixelate group (`pixelate.rs`), Distort group: Displace, Twirl, Polar, Ripple, Spherize (`distort.rs`, `distort2.rs`), Render: Clouds, Difference Clouds, Lens Flare (`render.rs`, `lens_flare.rs`), Offset, Liquify (`liquify.rs`, needs its own dialog with a live mesh).
- All filters live-preview on the canvas and in a dialog thumbnail, run on `par` jobs per tile, and respect the selection (with feather) and the layer lock.

**Adjustments** (today 17 adjustment layers)

- Add as adjustment layers: Color Lookup (3DL/CUBE), Solid Color / Gradient / Pattern **fill layers** (needed for PSD fill layers too), and Equalize.
- Add as destructive Image > Adjustments only (Photoshop has no layer for them): Shadows/Highlights, HDR Toning, Match Color, Replace Color.
- Port from `crates/compose/src/adjust/`, `crates/ops/src/tone.rs`, `crates/ops/src/hdr.rs`.

## UX

The workspace copies PhotoCraft Pro's look; what is missing is the menus, dialogs and panels a Photoshop user reaches for every day. Panel tabs such as Channels, Paths and Swatches exist only as labels today.

| # | Change | Port from PhotoCraft |
| --- | --- | --- |
| UX1 | **Image menu**: Image Size (with resample from EN9, link, units px/%/cm/in, resolution), Canvas Size (anchor grid, relative), Rotate Canvas 90/180/arbitrary, Trim, Reveal All, Mode (RGB / Grayscale, 8/16/32 bit after EN8). | `ui-egui/src/dialogs` (image size, canvas size), `crates/engine/src/cmd` |
| UX2 | **Select menu**: Feather, Modify (Border, Smooth, Expand, Contract), Grow, Similar, Color Range, Transform Selection, Save/Load Selection as channel, and **Select and Mask** later. | `ui-egui/src/dialogs/select_mask_ui.rs`, `crates/ops/src/selection.rs`, `crates/algo/src/matting` |
| UX3 | **Edit menu**: Fill dialog (foreground, background, colour, pattern, Content-Aware later), Stroke selection, Step Backward/Forward (Ctrl+Alt+Z / Shift+Ctrl+Z), Fade after a filter, Purge. | `crates/ops/src/content_aware.rs` for later |
| UX4 | **Panels made real**: Channels (view, edit, alpha channels), Paths (with TO9), Swatches, Navigator, Info (RGB/HSB under the cursor, size of selection), Histogram, History with snapshots. | `ui-egui/src/panels/navigator.rs`, `panels/history.rs`, `crates/ops/src/histogram.rs` |
| UX5 | **Layers panel**: groups (EN1), filter by kind, lock buttons on the panel header, thumbnails sized by preference, double-click name to rename, double-click empty area for Layer Style, Alt-click eye to solo, drag to reorder and to the trash. | `ui-egui/src/panels/layer_filter_ui/`, `crates/engine/src/cmd/group_view_cmds.rs` |
| UX6 | **Options bar per tool**, consistent with PhotoCraft: brush size/hardness/opacity/flow/smoothing with scrub labels, brush picker popup, tool presets. | `ui-egui/src/tools/brush_picker.rs`, `paint_picker.rs`, `tool_reset.rs` |
| UX7 | **Feedback**: a status bar with zoom, document size, scratch use and a progress bar for long jobs (PSB open, filters); Esc cancels long jobs; non-blocking toasts for what an import left out (the PSD report today). | `ui-egui/src/app` status bar, `crates/gpu/src/health.rs` |
| UX8 | **Files**: recent files list, drag-and-drop of files onto the window, open several documents in tabs, autosave/recovery to the scratch folder, export dialog with format options (PNG, JPEG quality, WebP). | `crates/io/src`, `crates/codecs` |
| UX9 | **Preferences** dialog: scratch folder and budget, history states, interface scale, cursor shape (precise / brush tip), units. Stored in `%APPDATA%\cphoto`. | `crates/engine/src/prefs`, `ui-egui/src/prefs/prefs_ui/` |
| UX10 | **Rulers, guides and grid** (Ctrl+R, drag guides from rulers, Ctrl+' grid, snapping). | `ui-egui/src/canvas` (guides), `crates/geom` |

**UX5b — Reveal the active layer in the Layers panel.** Whenever the active layer changes, by any route (Move with Auto-Select, Ctrl-click on the canvas, Alt+[ / Alt+], undo/redo, a new or duplicated layer, PSD open), the Layers list scrolls just enough to show its row. It does not scroll when the row is already visible. With groups (EN1), the closed groups that hold it open first. Only a change of the active layer reveals it: scrolling away or closing its group afterwards is left alone. The jump is immediate, with no animation, as in Photoshop. Today `app.c` changes `layer_scroll` only on the mouse wheel. Remember the last active layer id in `App`, compare it on each Layers panel frame, and clamp `layer_scroll` so the row fits. Port from `ui-egui/src/panels/layer_reveal.rs` (`track`, `scroll_to_row`).

## Interaction

The goal is that Photoshop muscle memory works unchanged. Rob uses an Italian keyboard and a pen: bracket keys and other layout-dependent keys must go through `WM_CHAR`, not virtual-key codes.

| # | Change | Port from PhotoCraft |
| --- | --- | --- |
| IN1 | **Spring-loaded tools**: hold a tool key to use it, release to go back (Space = Hand, Ctrl+Space = Zoom, Alt with a brush = Eyedropper, Ctrl with most tools = Move). Tap switches, hold springs. | `ui-egui/src/input/spring_tools` |
| IN2 | **Brush size and hardness on the canvas**: Alt+right-drag (horizontal size, vertical hardness) with a live tip preview; `[` `]` and Shift+`[` `]`. | `ui-egui/src/tools/brush_resize.rs`, `brush_cursor.rs` |
| IN3 | **Opacity and blend by keyboard**: number keys set the tool's opacity (or the layer's with Move), two quick digits for 45%; Shift+Alt+letter blend modes; Shift+`+`/`-` cycle modes. | `ui-egui/src/input/blend_keys.rs` |
| IN4 | **Move tool**: Auto-Select layer/group, Ctrl-click picks the top layer under the cursor, right-click lists the layers there, arrows nudge 1 px (Shift 10 px), Alt-drag duplicates, show distance while dragging. | `ui-egui/src/tools/move_mods.rs`, `move_hover.rs`, `move_distance.rs`, `move_lock.rs` |
| IN5 | **Selection modifiers**: Shift add, Alt subtract, Shift+Alt intersect, held Space repositions the marquee while drawing, Shift constrains to square/circle, Alt draws from the centre; polygonal lasso Backspace removes the last point, Alt toggles lasso and polygonal. | `ui-egui/src/tools/lasso_ui.rs`, `crates/ui-egui/src/canvas` |
| IN6 | **View**: Rotate View (R) with Esc to reset, scrubby zoom (drag with Zoom), Ctrl+0 fit, Ctrl+1 100%, Ctrl+Alt+0 100% too, zoom around the cursor with Alt+wheel, smooth pan with inertia off by default. | `ui-egui/src/tools/zoom_tool.rs`, `ui-egui/src/canvas/navigator.rs` |
| IN7 | **Pen input**: Windows Ink pointer events with pressure and tilt, a pressure curve in Preferences, barrel button as right-click, eraser end selects Eraser, no stroke lag (coalesced points, predicted point for the cursor only). | `crates/tablet`, `crates/paint/src/dynamics.rs` |
| IN8 | **Context menus**: right-click on canvas per tool (brush picker for paint tools, Free Transform/Deselect/Feather for selections, layer list for Move); right-click on a layer row (Blending Options, masks, convert, merge). | `ui-egui/src/canvas_menu*`, `ui-egui/src/brush_mode_menu.rs` |
| IN9 | **Editable shortcuts**: one table of command id → key, defaults = Photoshop's, overrides stored in preferences, conflicts shown. | `crates/engine/src/prefs/shortcuts.rs`, `ui-egui/src/input/shortcuts.rs`, `ui-egui/src/prefs/prefs_ui/shortcuts.rs` |
| IN10 | **Scrubby labels and numeric fields** everywhere: drag a label to change its value, Shift for 10×, arrow keys step, expressions (`50+10`, `*2`) in fields, Enter commits, Esc reverts. | `crates/ui-egui/src` (`craft_ui` widgets) |

## Ordering

Work the milestones in order; inside one, the arrows (→) are hard dependencies and the rest can go in any order.

1. **M0 · Merge** — land what exists
    - Merge feat/psd-layer-effects (fast-forward)
    - FX1: commit Layer Style with .pcc 07 and the Context fixes
2. **M1 · Everyday editing** — Photoshop basics work
    - EN9 resample → TO2 Free Transform, TO1 Crop, UX1 Image/Canvas Size
    - TO3 Magic Wand, UX2 Select menu, UX3 Edit menu
    - Brush pressure, smoothing, spacing · IN1–IN5 keys and modifiers
3. **M2 · Layers and styles** — real groups, full styles
    - EN1 groups → UX5 Layers panel (+ UX5b reveal) · EN2 tight invalidation
    - EN3 effect cache → FX2–FX6 Blending Options, patterns, Global Light
    - IN8 context menus
4. **M3 · Retouch, filters** — repair and adjust
    - TO5 Clone / Healing, TO6 Dodge / Burn / Smudge
    - Filters in the listed order, remaining adjustments, fill layers
    - UX4 real panels, UX7 status and progress, IN6 view, IN7 pen
5. **M4 · Content and files** — text, vectors, PSD out
    - TO7 Type, TO8 Shapes, TO9 Pen + Paths
    - EN4 smart objects → Smart Filters · EN5 gradient maps · EN6 ZIP
    - EN7 PSD writer · UX8 files · UX9 Preferences · UX10 · IN9 · IN10
6. **Later** — when the above holds
    - EN8 16/32-bit · EN10 D3D11 view · FX7 bevel accuracy
    - TO4 Quick / Object Selection · TO10 secondary tools

Hard dependencies across lanes: EN9 before TO1, TO2 and UX1; EN1 before UX5; EN3 before FX2–FX6; the pattern store in FX3 before the pattern Fill in UX3; EN4 before Smart Filters; TO9 before the Paths panel in UX4.

**Files to touch, by lane.** Engine: `src/doc.*`, `compose.c`, `engine_inval.c`, `psd*.c`, `io.c`, `raster.c`, `spill.c`. Tools: `ops.c`, `paint.c`, `engine.c` (tool dispatch), new `tool_*.c` per tool, `app_canvas.c`. Effects: `psd_fx_*.c`, `engine_fx.c`, `app_fx.c`, `filters.c`, `adjust.c`. UX and interaction: `ui.c`, new `app_*.c` per dialog or panel (never grow `app.c`), `main.c`/`plat_win32.c` for input.

**Report back** in `docs/handoff/GEMINI-REPORT-<date>.md`: per item ID, done / partial / not started, the files changed, the env var for each new behaviour, and anything left out of the PhotoCraft port.
