# cphoto — next implementations (handoff for DeepSeek, 2026-11-14)

You are continuing the C17 port of PhotoCraft (Rust) to **cphoto** (Win32 + GDI, no dependencies).
Write the code; Rob and Claude test and measure it afterwards. **Do not write tests, benchmarks,
measurements or acceptance checks** — no new files in `tests/`, no edits to `tools/bench*`.

## Where and how

- Repository: `C:\Users\39389\Documents\XuanZhi9\cphoto`. Create the branch `feat/adjustments-next`
  from `feat/adjustment-layers` (commit `37b5d5e` or later) and work there.
- **Do not touch** `C:\Users\39389\Documents\XuanZhi9\cphoto-engine`: it is Claude's worktree for the
  engine work (large PSB documents, scratch disk, GPU) and is being changed at the same time.
- Read first: `CLAUDE.md`, `docs/RULES.md` (layers L0–L6, 800 lines per file, 120 per function, all
  allocations through `pc_alloc` with a category, no silent failures), `docs/LEZIONI.md`.
- PhotoCraft (the reference for every formula and every UI choice) is at
  `C:\Users\39389\Documents\XuanZhi9\photocraft`. **Port, do not invent**: every formula comes from
  a PhotoCraft file, and a comment names that file and function.
- Build with `build.bat` (about 2 s). It must build with no new warnings, and the rule check
  (`tools/check.c`, run by the build) must stay green: a file that grows past 800 lines is split
  by responsibility (`app_props.c` → `app_props_curves.c`, …), never by line count.
- One commit per numbered item below, message in the repository's style (what changed and why,
  which PhotoCraft files it ports). Commit as the configured git identity; never change it.
- At the end write `docs/handoff/DEEPSEEK-REPORT-<date>.md`: per commit, what changed, which
  PhotoCraft files were ported, what was skipped and why.

## File ownership (to avoid conflicts with the engine work)

| You may change | Do not change |
|---|---|
| `src/adjust.c`, `src/adjust.h` (new kinds and fields) | `src/raster.*`, `src/compose.*`, `src/doc.*` |
| `src/app_props*.c` (Properties / Adjustments panel) | `src/plat*.c`, `src/trace/*`, `src/bench.*` |
| `src/app.c`, `src/app.h`, `src/ui.c`, `src/ui.h`, `src/gfx*.c` (UI) | `src/io.c` **except** `wr_adjust` / `rd_adjust` / `adjust_extra` |
| new `src/filters*.c` / `src/ops_*.c` (filters, through the `Surface` API only) | the history, `Session`, `tool_*` and invalidation code in `src/engine.c` |
| `src/engine.c`: append commands to `COMMANDS[]` and add their `c_*` functions | `tests/`, `tools/bench*`, `build.bat` |

New adjustment parameters: add the fields to `Adjust` in `adjust.h`, then to `adjust_equal` (every
field the evaluation reads — `docs/LEZIONI.md` S2), then to the `.pcc` record: bump `PCC_MAGIC` to
`"PCCDOC05"`, append the new floats after the format-04 block in `adjust_extra` /
`adjust_from_extra`, read them only when `ver >= 5`, and accept `ver <= 5` in `open_native`.

How the existing pieces work (read them before adding to them):
- `src/adjust.c`: `adjust_apply` runs per pixel; kinds listed in `adjust_needs_lut` go through a
  per-worker memoised 4096-entry table (`lut_for`), the others through `adjust_pixel`.
- `src/app_props.c`: `rows_for` lists the slider rows of a kind; `adjustment_properties` draws the
  header, a selector (Levels channel / Color Balance tone), the rows (`ui_number` + `ui_slider`),
  checkboxes, the footer, and commits through `layer_adjust_set(s, i, &next, commit)` — `commit`
  true only when an edit ends (slider release, typed value, reset). The `KINDS[]` table drives the
  Adjustments grid and the Layers footer menu; `MENUS[]` in `app.c` the Layer menu.

## Items, in order

### 1. Curves adjustment layer
- Model: per channel (master + R, G, B) a list of points (input, output in 0..1, at most 16),
  identity = the two end points. Port `CurvePoint` and the spline from
  `crates/compose/src/adjust/tone.rs` (`curve_lut`, `curve_samples`) and add Curves to the LUT
  path in `adjust_lut_build` (channel curve, then master, like Levels).
- Properties: port the curve editor from `crates/ui-egui/src/dialogs/adjust_editors/curves.rs`:
  a square graph with the quarter grid and the diagonal, the curve, the points; click to add a
  point, drag to move, drag off the graph or Delete to remove, channel dropdown (RGB, Red, Green,
  Blue), Input/Output fields for the selected point. Put it in its own file
  (`src/app_props_curves.c`). No histogram behind the graph for now.
- Command `layer.adjustment.curves`, icon `pen-tool` (add the Lucide SVG to `assets/icons` if it
  is missing), between Levels and Exposure in `KINDS[]` and in the Layer menu.

### 2. Photo Filter
- Port `photo_filter_matrix` (`crates/compose/src/adjust/color.rs`) with its constants
  (`SRGB_TO_XYZ_D50`, `XYZ_D50_TO_SRGB`, `D50`), and the evaluation branch in
  `crates/compose/src/adjust.rs` (8/16-bit: through the sRGB curve, Preserve Luminosity restores
  the luminosity with W3C `set_lum`; 32-bit: linear, normalised Y).
- Parameters: colour, density 0..100 %, Preserve Luminosity (default on); presets from
  `PHOTO_FILTERS` in `crates/engine/src/adjust_params.rs` (default: Warming Filter (85)).
- Properties: a Filter dropdown with the presets, a "Color" option with a swatch that takes the
  current foreground colour when clicked, the Density slider, the checkbox.

### 3. Channel Mixer
- Port the evaluation from `crates/compose/src/adjust.rs` (8/16-bit clamps, 32-bit cut to 1/1024).
- Parameters: 3×4 matrix (R, G, B, constant per output), Monochrome; defaults identity, and turning
  Monochrome on starts from `[0.4, 0.4, 0.2, 0]` (`adjust_params.rs`).
- Properties: Output Channel dropdown (Red, Green, Blue; Gray when Monochrome), sliders Red,
  Green, Blue −200..200 %, Constant −200..200 %, a "Total" read-out, Monochrome checkbox.

### 4. Completing Black & White and Hue/Saturation
- Black & White: the Tint checkbox and colour (default light sepia `[0.882, 0.827, 0.702]`),
  applied like the Color blend mode — port `set_lum` + `clip_color` from
  `crates/color/src/blend.rs` into `adjust.c` (do not call into `color.c` internals).
- Hue/Saturation: Colorize and the six hue ranges (Reds … Magentas) — port `hue_range_tables`,
  `range_lightness`, `colorize_saturation`, `hue_saturation_in` from `adjust/color.rs` and the
  editor rows from `adjust_editors/hue_saturation.rs` (range dropdown; the range sliders edit the
  selected range). No eyedroppers and no range bar for now.

### 5. Selective Color
- Port `selective_color` and `selective_color_weights` (`adjust/color.rs`): nine ranges (Reds,
  Yellows, Greens, Cyans, Blues, Magentas, Whites, Neutrals, Blacks), each with Cyan, Magenta,
  Yellow, Black −100..100 %, Relative/Absolute (default Relative).
- Properties: Colors dropdown, four sliders, the Relative/Absolute choice.

### 6. Gradient Map
- Port the evaluation (W3C luminosity drives the gradient, Reverse, Dither with `bayer4`) from
  `crates/compose/src/adjust.rs` and `color.rs`. Stops: start from the current foreground →
  background colours (two stops); no gradient editor yet, only Reverse and Dither checkboxes and a
  "Use Foreground to Background" button that re-reads the two colours.

### 7. Filters: Gaussian Blur, Box Blur, Unsharp Mask, Add Noise
- New `src/filters.c` (+ `filters.h`), L2, working on the active layer's `Surface` through
  `surface_read_rgba_region` / `surface_write_rgba_region` over the selection bounds (or the layer's
  tiles), mixing by the selection's coverage like `adjust_layer` in `engine.c` does, then
  `session_invalidate` + `history_push`. Respect `can_edit_pixels`, and a targeted mask through
  `edit_begin` / `edit_end` (already in `engine.c`).
- Port the algorithms from `crates/algo/src/blur.rs` (Gaussian, box) and the matching PhotoCraft
  sources for Unsharp Mask (amount, radius, threshold) and Add Noise (amount, uniform/Gaussian,
  monochromatic). Ranges from `crates/engine/src/filters.rs` (`gaussianBlur` radius 0.1..1000).
- A small modal dialog per filter in the style of `draw_new_dialog` in `app.c` (fields, OK,
  Cancel; Enter/Escape), with the result applied on OK. A `Filter` menu in `MENUS[]`:
  Blur ▸ Gaussian Blur…, Box Blur…; Sharpen ▸ Unsharp Mask…; Noise ▸ Add Noise… (flat items are
  fine: the menu has no submenus yet).
- Large radii must not allocate per tile inside a parallel loop (`docs/RULES.md` 4.3): one scratch
  buffer per worker, as `compose.c` does.

### 8. Properties for pixel layers (only if time remains)
- When the active layer is a pixel layer, the Properties tab shows PhotoCraft's Pro layer section
  (`crates/ui-egui/src/panels/layer_props_ui.rs`): the layer's bounds as W, H, X, Y (read-only for
  now) and the mask section (Density, Feather read-only, Invert button) when it has a mask.
</content>
