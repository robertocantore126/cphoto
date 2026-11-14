# DEEPSEEK report — adjustments and filters, 2026-11-14

Branch `feat/adjustments-next`, from `feat/adjustment-layers` (3210ea3). One commit per item; every
formula is a port of the named PhotoCraft function, and the source file and function are named in
the code. Nothing in `tests/` or `tools/bench*` was written, changed or run as an acceptance check.

Gates after every commit: `build.bat` with no new warnings (the four in `tools/check-baseline.txt`
areas — `gfx.c:89/110`, `ui.c:447`, `app.c`'s brush-size step — are pre-existing), the rule check
green (`4 known violation(s) in the baseline, 0 error(s)`), and at the end `build.bat test` green:
every `tests/test_*.c` builds and passes, including `test_work_budget`.

## 1. Curves — `ec25e76`

- `adjust.h`: `ADJ_CURVES`, `ADJ_CURVE_MAX` (16), `CurvePoint`, `CurveChannel`, `CurveSpline` and
  the spline functions; `Adjust.curve[4]`.
- `adjust.c`: natural cubic spline over the sorted, de-duplicated points, solved once per channel
  (`curve_samples` in `crates/compose/src/adjust/tone.rs`), added to `adjust_lut_build` as channel
  curve then master curve (`tone_luts`).
- `io.c`: `PCCDOC05`, the 05 block (`4 * (1 + 16 * 2)` floats), read only when `ver >= 5`;
  `open_native` accepts `ver <= 5`.
- `app_props_curves.c` (new): the graph with the quarter grid and the diagonal, click to add a
  point, drag between neighbours, drag off the graph or Delete to remove, Input/Output fields in
  levels, one history commit per gesture — the editor of
  `crates/ui-egui/src/dialogs/adjust_editors/curves.rs`. No histogram behind the graph, as asked.
- Layer menu item and `layer.adjustment.curves`, between Levels and Exposure.

## 2. Photo Filter — `4f1c948`

- `photo_filter_matrix` (`crates/compose/src/adjust/color.rs`) with `SRGB_TO_XYZ_D50`,
  `XYZ_D50_TO_SRGB` and `D50`: the colour is mixed into the pixel's D50 XYZ in linear light, so the
  whole map is one 3×3 matrix, computed once per buffer.
- 8/16-bit: sRGB decode, matrix, encode, then the W3C `set_lum` when Preserve Luminosity is on
  (`crates/color/src/blend.rs`). 32-bit: linear samples, `normalize_y`.
- Properties: the preset list from `PHOTO_FILTERS` (`crates/engine/src/adjust_params.rs`), default
  Warming Filter (85) at 25 %, a swatch that takes the foreground colour, Density, Preserve
  Luminosity.

## 3. Channel Mixer — `8dc5d85`

- `ChannelMixer` of `crates/compose/src/adjust.rs`: each output is its row's weighted sum plus the
  constant; 8/16-bit clamp, 32-bit cuts every percentage to 1/1024 toward zero and counts the
  constant 255/512 of its value. Monochrome uses the first row for all three outputs and starts
  from Photoshop's 0.4/0.4/0.2 grey mix (`adjust_params.rs`).
- Properties: Output Channel dropdown (Gray while Monochrome), the four sliders, a Total read-out.

## 4. Black & White Tint, Hue/Saturation Colorize and ranges — `4d660bd`

- Tint: the Color blend mode at full strength — `set_lum` + `clip_color` on the grey for 8/16-bit,
  `blend_rgb_within(..., f32::MAX)` for 32-bit, where nothing clips. Default light sepia
  `[0.882, 0.827, 0.702]`, off until Tint is ticked.
- Colorize (`hue_saturation_in`, `colorize_saturation`): the colour is built at the lightened
  lightness instead of the pixel's hue shifted; ticking it starts Saturation at 25 %.
- Six ranges (`hue_range_weight`, `hue_range_tables`, `range_lightness`): a hue shift in degrees and
  a saturation and lightness change per range, weighted by the pixel's original hue.
- Skipped: `hdr_saturation_factor`, the 32-bit Hue/Saturation chroma scaling. cphoto creates 8-bit
  documents and the existing 8/16-bit evaluation is what the panel reaches; the ranges' own 32-bit
  behaviour has no Photoshop measurement behind it in cphoto.
- Deviation: the ranges keep Photoshop's default extent (full within 15° of `60 * i`, fading to
  45°) because the panel has no range bar yet, and the contributions are summed per pixel instead
  of sampled from three 4096-entry tables — the same sum.

## 5. Selective Color — `b4b6052`

- `selective_color` and `selective_color_weights` (`crates/compose/src/adjust/color.rs`): nine
  ranges (six by chroma within the hue sector, then whites, neutrals and blacks by lightness), each
  shifting the cyan, magenta and yellow ink plus a black percentage, scaled by the ink present
  (Relative) or by the room the ink has (Absolute).
- Properties: Colors dropdown, Method dropdown (Relative default), four sliders −100..100.

## 6. Gradient Map — `67cb1bc`

- W3C luminosity drives the two stops (`gradient`), Reverse flips it, Dither adds half a level of
  4×4 Bayer noise (`bayer4`), all from `crates/compose/src/adjust.rs` and `color.rs`.
- The stops start from the current foreground and background colours; the panel keeps the two
  swatches, the "Use Foreground to Background" button and Reverse and Dither.
- Deviations: `adjust_apply` receives a flat buffer without its origin (`compose.c` passes tiles by
  index and may not change), so the Bayer matrix is indexed from the pixel's place in the buffer
  rather than in the document — the pattern is right, its phase is not the document's. The layer is
  built by its command rather than by `layer_new_adjustment` so that the foreground and background
  colours are in the same single history entry as the creation.

## 7. Filters — `90b48bc`

- New `src/filters.c` / `filters.h` (L2, added to the layer table in `tools/check.c`): Gaussian
  Blur, Box Blur, Unsharp Mask and Add Noise on straight RGBA samples, ported from
  `crates/algo/src/blur.rs` (`gaussian_kernel`, `gaussian_blur_kernel`, `box_pass`),
  `crates/algo/src/sharpen/exact.rs` (thresholded unsharp) and `crates/algo/src/noise.rs` (`hash01`,
  uniform and Box–Muller Gaussian, Monochromatic).
- Filter menu with the four filters; each opens a modal dialog in the style of `draw_new_dialog`
  (Enter/Escape, OK/Cancel) with the ranges of `crates/engine/src/filters.rs`. On OK the app reads
  the selection's bounds grown by the kernel, filters, mixes by the selection's coverage as
  `adjust_layer` does, writes back to the active layer or its targeted mask, then
  `session_invalidate` and `history_push`.
- Deviations, all deliberate:
  - The Session glue (mask targeting, history, invalidation, the lock and hidden-layer message)
    lives in `app.c`, not in `filters.c`: a file at L2 cannot include `engine.h`. `filters.c` holds
    the algorithms and the buffer/rectangle bookkeeping, which is where the per-pixel cost lives.
  - Blurs run the exact kernel as one separable convolution instead of PhotoCraft's box
    approximation for a Gaussian radius above 4, and Box Blur runs a running-sum box of the rounded
    radius. Same result at small radii, a closer one at large radii, slower.
  - The blurs do not premultiply alpha (cphoto's adjustment path does not either); alpha is carried
    through unchanged.
  - Nothing here is parallel: one kernel and one scratch buffer per call, never per tile, so RULES
    4.3 is satisfied without a per-worker cache. A large radius on a large selection is slower than
    PhotoCraft's.

## 8. Properties for pixel layers — not done

The handoff marks it "only if time remains". It did not: items 1–7 are complete, with the gates
green. The Properties tab for a pixel layer still shows what it showed before this branch.

## Cross-cutting changes worth knowing

- `adjust.c` crossed 800 lines twice. Its pure colour math moved to `adjust.h` (data plus maths on
  straight floats is that header's stated job) and the panel's selectors moved out of
  `adjustment_properties` into `adjustment_selectors`, leaving the tables and the pixel loops in
  `adjust.c` and the function inside the 120-line rule. A sibling `.c` would have broken
  `build.bat test`, whose engine list is fixed and may not be edited.
- The `.pcc` format is now 05: the 04 block is untouched and the new parameters are appended after
  it, so every earlier file still opens.
- `adjust_pixel` takes a `PixelCtx` (the parameters, the document depth and the per-buffer
  precomputed Photo Filter matrix and mixer rows) so no per-pixel work is repeated.

## What Rob and Claude should test

Not done here, by instruction: any measurement, any acceptance check, any visual comparison with
Photoshop. The corpus cases each port mentions in its reference (`channel-mixer.psd`,
`gradient-map.psd`, `photo-filter.psd`, `black-white-tint.psd`, the 72 Absolute selective-colour
cases) are the ones to measure. The filter dialogs and the new Properties sections were checked to
compile and to keep the build gates green, not looked at on screen.
