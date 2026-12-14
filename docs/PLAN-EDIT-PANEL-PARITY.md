# Edit panel parity for Photo Look — plan

**Goal, in one sentence.** When a *Photo Look* adjustment layer is selected in cphoto, the Properties panel
becomes a panel with the same rows, the same order, the same subgroup titles, the same colours, track
styles, values and interaction as LightCraft's **Edit** panel — and every row changes the picture the same
way.

**Reference of record**

| What | Where |
|---|---|
| The target's appearance | `C:\Users\39389\Downloads\Screenshot 2026-12-12 122546.png` (321×795, LightCraft Edit panel, Calibration open) |
| The target's structure | `storytold/lightcraft` @ `f888da8e…`: `crates/ui-egui/src/panels/edit.rs` (`show()`), `panels/edit/sliders.rs` (`section`, `sub_title`, `flyout_row`, `header_buttons`), `panels/edit/{light_controls,color_controls,mixer,grading,lens_blur,hdr_flow,curve}.rs`, `panels/aidefringe.rs` |
| The target's control table | `crates/develop/src/controls.rs` (`ControlSpec`: id, label, min, max, default, step, decimals, **track style**) |
| What is *not* in that repo | the slider/button/text-field widget primitives, which are the `craft` framework (`craft-libs`). Knob and track metrics below are therefore **measured from the screenshot**, not read from code |
| Relationship to the other plan | this is the UI half of `docs/PLAN-PHOTO-LOOK-LIGHTCRAFT-PARITY.md`; that one covers the maths, this one only the panel |

Scope: **the panel** — chrome, rows, states, widgets, wording. Not the dock, the rail, the shell, masks,
crop, presets, i18n, accessibility. §9 says what the panel does while a row's maths is still missing: it
must not lie.

---

## 1. Measured specification

Read from the PNG pixel by pixel (`.NET System.Drawing`, exact colours, exact row boundaries) and
cross-checked against `edit.rs` / `sliders.rs`. Where they disagree the screenshot wins: it is the artefact
the user pointed at.

### 1.1 Colours

| Token | Value | Used for | Source |
|---|---|---|---|
| panel background | `#2d2d2d` | the whole panel body | measured (235 758 px) |
| divider | `#1c1c1c` | 1 px line: under the header, under the Profile row, under **every** section | measured + `divider()` |
| button fill | `#242424` | Auto / B&W / HDR / Reset | measured (2 905 px) |
| button border | `#4c4c4c` | 1 px around those buttons | measured (y=60, y=83) |
| text | `#e2e2e2` | "Edit", section titles | measured |
| text label | `#bcbcbc` | profile name, subgroup titles | measured (`sub_title` uses `text_label`) |
| text dim | `#9a9a9a` | "Profile", slider captions | measured |
| value readout | `#9a9a9a`…`#bbbbbb` | right-aligned numbers (`+100`, `-11`, `0`) | measured |
| section hover | `chrome × 1.06` | the 52 px header under the pointer | `section_header()` |
| flyout box | `t.inset`, hover `t.hover × 0.8`, radius 4 | Curve / Mixer / Grading / Defringe rows | `flyout_row()` |
| flyout icon tile | `chrome × 1.15`, radius 3 | the 24 px square left of a flyout title | `flyout_row()` |

cphoto has its own tokens (`src/ui.c`, `tokens_for()`). This panel reproduces these *values*; the rest of
the application is not re-tuned to them (§11.1).

### 1.2 Geometry (at the screenshot's scale)

| Element | Measurement |
|---|---|
| width | 318 px content + 2 px `#1c1c1c` border on the right (`x=318..319`) → **the dock must allow ≥ 322 px** for the Photo Look panel |
| content inset | **left 24, right 22** — every row uses `inner_margin{left:24, right:22}` |
| title row | 26 px tall; "Edit" semibold **15 px** at `left+24`, baseline `bottom−10` (measured text y=36..46) |
| header buttons | 24 px tall, 1 px `#4c4c4c`, radius ~6, gap **8**; `Auto`, `B&W`, `HDR` on the left; `Reset` right-aligned on the same row when it fits, else its own row (measured y=60..83) |
| divider | 1 px, full width, `#1c1c1c` |
| Profile row | 56 px = 14 + 28 + 14; "Profile" 13 px dim; name 15 px; **Browse Profiles** icon button 28×28 at the right (measured icon bbox x=276..289, y=121..134) |
| section header | **52 px**; chevron 16×16 centred at `left+30` (`ChevronRight` closed / `ChevronDown` open) in `text_label`; title semibold **14 px** at `left+44`; show/hide eye 18×18 at `right−34`, drawn only while hovered or when the section is off |
| subgroup title | **30 px**; semibold **13 px**, `text_label`, at `left+24`, centre `+4` |
| flyout row | **40 px**: box inset 16 px per side (32 px tall, radius 4); icon tile 24×24 at `box.left+4`; title semibold 13 px at `tile.right+10`; chevron 16×16 at `right−14` |
| slider row | caption line (label left 13 px dim, value right 13 px dim), track ~13 px below; **row pitch 45 px**; track `x=22 … ≈276`; track ~4 px tall; knob ~10 px. Measured: caption y=565 → track centre y=586 → next caption y=640 |
| section body end | +8 px after the last row; +6 px after a flyout body; panel ends with +40 px |
| dividers in the screenshot | y = 98, 155, 208, 261, 314, 367, 420, 473 → 53 px pitch = 52 + 1 |

### 1.3 Track styles is data, and the screenshot confirms the mapping

| Row | Style | Spec endpoints | Measured along the track |
|---|---|---|---|
| `calibration.shadowsTint` | `Tint` (green → magenta) | token pair | `#246123` → `#783078` ✓ |
| `calibration.redHue` | `Gradient` | `#e0306a` → `#e08a30` | `#e0306a` … `#e08136` at x=272 ✓ |
| `calibration.redSat` | `Gradient` | `#7a7a7a` → `#e03a3a` | `#7a7a7a` … `#d54141` at x=272 ✓ |
| `calibration.greenHue` | `Gradient` | `#b0c030` → `#30c08a` | `#b0c030` … `#3dc081` at x=272 ✓ |

Seven styles to implement: `Plain` (fill from the minimum), `Centered` (zero at the middle, with a centre
mark), `Temp` (blue→yellow), `Tint` (green→magenta), `Gradient{from,to}`, `Rainbow` (0…360), and
`Hue|Sat|Lum{band}` (the mixer's band-tinted tracks, using the neighbouring band colours).

## 2. The row map — the division to reproduce

Every label is the reference's, in the reference's order; the conditions are the reference's too
(`edit.rs`). `·` separates rows of the same block.

```
Edit                                                     [Auto] [B&W] [HDR]        [Reset]
──────────────────────────────────────────────────────────────────────────────────────────
Profile   <name ▾>                                                          [⌗ Browse]
   profile.amount — only when the profile is not the default "Color"
──────────────────────────────────────────────────────────────────────────────────────────
▸ Light
    (HDR drawer, only while HDR is on: "Visualize HDR" checkbox + "HDR Headroom")
    Exposure · Contrast · Highlights · Shadows · Whites · Blacks
    (flyout) SDR Rendition ▸  hdr.sdrBrightness · sdrContrast · sdrHighlights ·
                              sdrShadows · sdrWhites · sdrClarity      [only while HDR is on]
    (flyout) Curve ▸          the tone-curve editor
▸ Color
    White Balance  <As Shot ▾>                                          [🖉 picker  W]
    Temp · Tint                        (Kelvin track / relative scale)
    Vibrance · Saturation
    (flyout) Color Mixer ▸  — two tabs: "Mixer" and "Point Color"
    (flyout) Color Grading ▸
▸ Effects
    Texture · Clarity · Dehaze
    "Vignette"                          subgroup title
    ( ) Highlight   ( ) Color   ( ) Paint        ← a 3-way radio row, not a dropdown
    Amount · Midpoint · Feather · Roundness · Highlights   (all but Amount greyed until Amount ≠ 0)
    "Grain"                             subgroup title
    Amount · Size · Roughness                              (Size, Roughness greyed until Amount ≠ 0)
▸ Detail
    Sharpening · Radius · Detail · Masking                 (all but Sharpening greyed until = 0)
    "AI Denoise"                        subgroup title
    <toggle> <model ▾> Amount <status line>
    "Noise Reduction"                   subgroup title
    Luminance · Detail · Contrast · Color · Color Detail · Color Smoothness
    "Remove Hot Pixels"  checkbox       raw only
▸ Optics
    [ ] Remove Chromatic Aberration      [ ] Enable Lens Corrections
    <lens readout, 11 px dim>  <lens profile ▾>   raw + lens database only
    Profile Distortion · Profile Vignetting       (only while Lens Corrections is on)
    "Manual"                            subgroup title
    Distortion · Vignetting · Midpoint              (Midpoint greyed until Vignetting ≠ 0)
    (flyout) Defringe ▸
        AI Defringe: Amount
        "Manual"  Purple Amount · Purple Hue Low · Purple Hue High ·
                  Green Amount · Green Hue Low · Green Hue High
                  (each hue row greyed until its Amount > 0)
        "Lateral Chromatic Aberration"  Red/Cyan Fringe · Blue/Yellow Fringe
▸ Lens Blur
    [ ] Apply        "In Focus" <Subject | a mask ▾>        "Shape" <▾>
    Amount · Boost · Transition                     (greyed until Apply)
    "Brush Refinement"  focus brush · blur brush · [ ] Auto Mask · Find Subject
▸ Channel Mixer
    [🖉 picker]  "Swap Red and Blue"
    "Red Output"    Red · Green · Blue
    "Green Output"  Red · Green · Blue
    "Blue Output"   Red · Green · Blue
▸ Calibration            ← open in the screenshot
    "Shadows"        Shadows Tint
    "Red Primary"    Red Hue · Red Saturation
    "Green Primary"  Green Hue · Green Saturation
    "Blue Primary"   Blue Hue · Blue Saturation
```

Two things about the division that are easy to get wrong and are visible in the screenshot:

1. **Sections are bars, not cards.** A section is a 52 px header with a divider under it; its body is
   *inline* on the same background — no border, no fill change. An open Calibration is exactly the
   collapsed list plus rows.
2. **Subgroups live only inside sections** (Vignette, Grain, AI Denoise, Noise Reduction, Manual, the three
   Channel Mixer outputs, Shadows / Red / Green / Blue Primary). They are 30 px titles: not clickable, no
   chevron, no divider, no state.

## 2.1 Row-by-row content (the complete list)

One line per row: **label shown** — `control id`, range · default (decimals) — track style — condition.
Ranges, defaults and track styles are `crates/develop/src/controls.rs` verbatim; the order and the
conditions are `panels/edit.rs` + `panels/edit/*.rs`.

**Profile row** — `Profile` label + `<profile name ▾>` (the seven ids `lc.neutral · lc.color · lc.vivid ·
lc.moody · lc.portrait · lc.landscape · lc.mono`) + `Browse Profiles` icon button (28×28); then
`Amount` — `profile.amount`, 0…200 · 100 — Plain — *only when the profile is not `lc.color`*; then
`Camera Local Tone Mapping` checkbox — *only for a source that carries its own local tone map* (cphoto:
never, but the row exists disabled).

| Light | id | range · default | track | condition |
|---|---|---|---|---|
| Visualize HDR (checkbox) | app preference, not a photo value | — | — | only in the HDR drawer, with HDR on |
| HDR Headroom | `hdr.maxEv` | 0…5 · 3 (1) | Plain | only with HDR on |
| Exposure | `light.exposure` | −5…5 EV · 0 (2) | Centered | — |
| Contrast | `light.contrast` | −100…100 · 0 | Centered | — |
| Highlights | `light.highlights` | −100…100 · 0 | Centered | — |
| Shadows | `light.shadows` | −100…100 · 0 | Centered | — |
| Whites | `light.whites` | −100…100 · 0 | Centered | — |
| Blacks | `light.blacks` | −100…100 · 0 | Centered | — |

| Color | id | range · default | track | condition |
|---|---|---|---|---|
| White Balance `<mode ▾>` + picker | `wb.mode` = As Shot · Auto · Daylight · Cloudy · Shade · Tungsten · Fluorescent · Flash · Custom (shown, not actionable) | — | — | picker icon 28×28, shortcut W |
| Temp | `wb.temp` (raw) / `wb.tempRel` (rendered) | 2000…50000 K · 6500, step 50 / −100…100 · 0 | Temp (non-linear: 2000–7000 linear per 1 %, then log to 50000) / Centered | the row shows the scale of the source |
| Tint | `wb.tint` | −150…150 · 0 | Tint (green→magenta) | — |
| Vibrance | `color.vibrance` | −100…100 · 0 | Gradient `#7a7a7a`→`#d8406a` | — |
| Saturation | `color.saturation` | −100…100 · 0 | Gradient `#7a7a7a`→`#e04a3a` | — |

| Effects | id | range · default | track | condition |
|---|---|---|---|---|
| Texture | `effects.texture` | −100…100 · 0 | Centered | — |
| Clarity | `effects.clarity` | −100…100 · 0 | Centered | — |
| Dehaze | `effects.dehaze` | −100…100 · 0 | Centered | — |
| *(radio)* Highlight / Color / Paint | `vignette.style` | 3 cells, gap 4 | — | — |
| Amount | `vignette.amount` | −100…100 · 0 | Gradient `#101010`→`#f0f0f0` | — |
| Midpoint | `vignette.midpoint` | 0…100 · 50 | Plain | greyed until Amount ≠ 0 |
| Feather | `vignette.feather` | 0…100 · 50 | Plain | greyed until Amount ≠ 0 |
| Roundness | `vignette.roundness` | −100…100 · 0 | Centered | greyed until Amount ≠ 0 |
| Highlights | `vignette.highlights` | 0…100 · 0 | Plain | greyed until Amount ≠ 0 |
| Amount | `grain.amount` | 0…100 · 0 | Plain | — |
| Size | `grain.size` | 0…100 · 25 | Plain | greyed until Amount ≠ 0 |
| Roughness | `grain.roughness` | 0…100 · 50 | Plain | greyed until Amount ≠ 0 |

| Detail | id | range · default | track | condition |
|---|---|---|---|---|
| Sharpening | `detail.sharpenAmount` | 0…150 · 0 | Plain | — |
| Radius | `detail.sharpenRadius` | 0.5…3 · 1 (1) | Plain | greyed until Sharpening > 0 |
| Detail | `detail.sharpenDetail` | 0…100 · 25 | Plain | greyed until Sharpening > 0 |
| Masking | `detail.sharpenMasking` | 0…100 · 0 | Plain | greyed until Sharpening > 0 |
| AI Denoise toggle + `<model ▾>` | `enhance.denoise` | 0…100 · 0 | Plain | raw only; model and status rows beside it |
| Luminance | `detail.nrLuminance` | 0…100 · 0 | Plain | — |
| Detail | `detail.nrDetail` | 0…100 · 50 | Plain | — |
| Contrast | `detail.nrContrast` | 0…100 · 0 | Plain | — |
| Color | `detail.nrColor` | 0…100 · 0 | Plain | — |
| Color Detail | `detail.nrColorDetail` | 0…100 · 50 | Plain | — |
| Color Smoothness | `detail.nrColorSmoothness` | 0…100 · 50 | Plain | — |
| Remove Hot Pixels (checkbox) | `detail.nrOutliers` | — | — | raw only |

| Optics | id | range · default | track | condition |
|---|---|---|---|---|
| Remove Chromatic Aberration (checkbox) | `optics.remove_ca` | — | — | — |
| Enable Lens Corrections (checkbox) | `optics.lens_profile` | — | — | — |
| *(lens readout, 11 px dim)* + `<lens ▾>` | `optics` profile from the lens database | — | — | raw + database only |
| Profile Distortion | `optics.profileDistortion` | 0…200 · 100 | Plain | only while Lens Corrections is on |
| Profile Vignetting | `optics.profileVignetting` | 0…200 · 100 | Plain | only while Lens Corrections is on |
| Distortion | `optics.distortion` | −100…100 · 0 | Centered | — |
| Vignetting | `optics.vignetting` | −100…100 · 0 | Centered | — |
| Midpoint | `optics.vignettingMidpoint` | 0…100 · 50 | Plain | greyed until Vignetting ≠ 0 |
| AI Defringe / Amount | `optics.aiDefringe` | 0…100 · 0 | Plain | inside the Defringe flyout, §2.2 |
| Purple Amount | `optics.defringePurple` | 0…20 · 0 | Gradient `#7a7a7a`→`#a040d0` | — |
| Purple Hue Low | `optics.defringePurpleHueLo` | 0…90 · 30 | Gradient `#6040e0`→`#d040b0` | greyed until Purple Amount > 0 |
| Purple Hue High | `optics.defringePurpleHueHi` | 10…100 · 70 | Gradient `#6040e0`→`#d040b0` | greyed until Purple Amount > 0 |
| Green Amount | `optics.defringeGreen` | 0…20 · 0 | Gradient `#7a7a7a`→`#40c040` | — |
| Green Hue Low | `optics.defringeGreenHueLo` | 0…90 · 40 | Gradient `#c0d030`→`#30c0b0` | greyed until Green Amount > 0 |
| Green Hue High | `optics.defringeGreenHueHi` | 10…100 · 60 | Gradient `#c0d030`→`#30c0b0` | greyed until Green Amount > 0 |
| Red/Cyan Fringe | `optics.caRed` | −100…100 · 0 | Gradient `#30c0c0`→`#e04040` | — |
| Blue/Yellow Fringe | `optics.caBlue` | −100…100 · 0 | Gradient `#d0c030`→`#4060e0` | — |

| Lens Blur | id | range · default | track | condition |
|---|---|---|---|---|
| Apply (checkbox) | `lensBlur.enabled` | — | — | tooltip "Blur what is out of focus, as a wide aperture would" |
| In Focus `<▾>` | `lensBlur.focus` | Subject, or one of the photo's masks | — | — |
| Shape `<▾>` | `lensBlur.shape` | the focus shapes | — | — |
| Amount | `lensBlur.amount` | 0…100 · 0 | Plain | greyed until Apply |
| Boost | `lensBlur.boost` | 0…100 · 0 | Plain | greyed until Apply |
| Transition | `lensBlur.transition` | 0…100 · 50 | Plain | greyed until Apply |
| Brush Refinement: focus brush · blur brush · Auto Mask · Find Subject | `lensBlur` brush strokes | — | — | with a progress / error line under it |

| Channel Mixer | id | range · default | track | condition |
|---|---|---|---|---|
| picker icon + `Swap Red and Blue` | `mixerNeutralPick` / `develop.mixerSwapRB` | — | — | — |
| Red / Green / Blue under `Red Output` | `channelMixer.red.{red,green,blue}` | −200…200 · 100/0/0 | Centered | rows labelled with the short channel name only |
| … under `Green Output` | `channelMixer.green.*` | −200…200 · 0/100/0 | Centered | “ |
| … under `Blue Output` | `channelMixer.blue.*` | −200…200 · 0/0/100 | Centered | “ |

| Calibration | id | range · default | track |
|---|---|---|---|
| Shadows Tint | `calibration.shadowsTint` | −100…100 · 0 | Tint |
| Red Hue · Red Saturation | `calibration.redHue` · `redSat` | −100…100 · 0 | Gradient `#e0306a`→`#e08a30` · `#7a7a7a`→`#e03a3a` |
| Green Hue · Green Saturation | `calibration.greenHue` · `greenSat` | −100…100 · 0 | Gradient `#b0c030`→`#30c08a` · `#7a7a7a`→`#40b050` |
| Blue Hue · Blue Saturation | `calibration.blueHue` · `blueSat` | −100…100 · 0 | Gradient `#30a0d0`→`#8040d0` · `#7a7a7a`→`#3a60e0` |

## 2.2 Flyout bodies

**Curve** (in Light). Channel row: five 24×24 targets — a parametric icon, then master / red / green /
blue drawn as 7 px rings (filled centre when selected) with a 2 px underline under the selected one;
double-click resets that channel, right-click opens the reset menu; a targeted-adjust button sits at the
right. Then a square graph (`side = panel width − 48`, inset 24 left / 6 top), filled with the canvas
colour, a 1/4 grid and the identity diagonal, with the **input histogram of the selected channel** behind
the curve (luminance summary for parametric and point). Dragging the line bends the region under the
pointer (⌥ = a tenth of the motion). Under the graph: `Point Curve` + a preset dropdown (built-in presets /
`Custom`). When parametric is selected, after that: the four region rows (Highlights, Lights, Darks,
Shadows — `PARAM_AMOUNTS` reversed) and `Refine Saturation` (`curve.refineSaturation`, 0…100 · 100).
The three `curve.split*` controls exist in the model but **were not found in the panel code** — confirm by
capture before adding them.

**Color Mixer** (title reads `B&W Mixer` in black and white). A segmented tab row `Mixer | Point Color`.
Under `Mixer`: a 11.5 px `Adjust` label, then a segmented `HSL | Color`. `HSL` shows group tabs
`Hue | Saturation | Luminance | All` (a B&W photo shows only `Luminance`); each group is led by a
targeted-adjust button and then the eight band rows — Red, Orange, Yellow, Green, Aqua, Blue, Purple,
Magenta — of that group (`mixer.<band>.<hue|sat|lum>`, −100…100 · 0, hue = Rainbow, sat = grey→band, lum =
dark→light band). `Color` shows an 8-swatch grid (band colours, the selected one outlined) and that band's
three rows, plus an `Auto` text button in B&W. `Point Color` is its own tab with its own swatch row and its
`hueShift/satShift/lumShift/variance/range/hueRange/satRange/lumRange` rows; a B&W photo has no Point Color
tab.

**Color Grading**. Icon tabs `3-Way | Shadows | Midtones | Highlights` (28×28). `3-Way`: three wheels —
Midtones on top, Shadows and Highlights below — each with an eye (show/hide that wheel) and a hover readout;
then three Luminance rows (`grading.<wheel>.lum`). A single-wheel mode: one large wheel with dashed 25 /
50 / 75 % saturation rings and Hue / Saturation / Luminance rows. Then `Blending` (`grading.blending`,
0…100 · 50) and `Balance` (`grading.balance`, −100…100 · 0). **No Global wheel is drawn** even though the
model has one.

**Defringe** (in Optics). `AI Defringe` checkbox, an `AI Defringe` subgroup with its Amount row, an
`Open Settings…` button and a status line (`Try again` on failure); a `Manual` subgroup with Purple
Amount / Hue Low / Hue High, Green Amount / Hue Low / Hue High; a `Lateral Chromatic Aberration` subgroup
with Red/Cyan Fringe and Blue/Yellow Fringe.

**SDR Rendition** (in Light, only with HDR on). The six `hdr.sdr*` rows, −100…100 · 0, Centered.

## 3. Row anatomy and interaction

| Behaviour | Spec |
|---|---|
| caption | left, 13 px `text_dim`; **scrubbable** — drag horizontally to change the value |
| value readout | right, 13 px dim; **click to type**; Up/Down nudge, Shift = 5 steps |
| typed entry | both `,` and `.` accepted as decimal separator; Escape cancels; Enter or blur commits; **one undo step** |
| track | click jumps, drag follows, wheel over the row steps, **double-click resets to default** |
| disabled row | caption and value dimmer, no pointer, no focus ring, no tooltip pretending it works |
| hover | the value readout shows the full precision |
| section header | click toggles; **⌥-click solos** the section; right-click → menu with `Solo Mode`; the eye switches the section off keeping its values |
| keyboard | the reference uses ⌘⌥1…5 to expand/collapse; cphoto picks its own equivalent and documents it |
| state | open/off/solo/flyout-open/scroll are per document and survive reselecting the layer |
| flyout | click toggles; the body opens inline under the row; no modal, no dialog |
| scroll | one scroll area for the whole panel; the `Edit` header scrolls with it, as in the reference |

## 4. Value formatting (character for character)

From `ControlSpec::format` — this is what produced `+100`, `-11`, `0` in the screenshot:

- fixed `decimals` per control: 0 for the integer controls (`+100`, `-11`, `0`), 2 for Exposure, 1 for
  Radius / Rotate / Offsets / HDR headroom.
- **plus sign only for positive values of a control whose minimum is below zero** (`+100`), plain otherwise.
- a value that rounds to zero prints with **no sign** (`0`, never `-0`).
- suffix from the spec where present: `°` (hue), `%` (amount / saturation / blending), ` EV` (exposure).
- Kelvin: no decimals, no sign.

## 5. What cphoto shows today

`src/app_props_look.c` (132 lines) is a row-cursor inside the shared Properties panel:

| Today | Target |
|---|---|
| no title, no header buttons, no dividers | `Edit` + Auto/B&W/HDR/Reset + dividers |
| a `Look` dropdown with 12 invented presets + a `B&W` checkbox | Profile row (name + Browse) and the treatment as the header's **B&W** toggle |
| a `Section` dropdown of 6 pseudo-sections | eight 52 px accordion bars in the reference's order |
| flat sliders, no subgroups, no flyouts | subgroup titles; Curve / Mixer / Grading / Defringe / SDR as flyout rows |
| one thin track style | seven track styles, per-row from the spec table |
| 26 rows (`R_PHOTO_LOOK`, `src/adjust_params.c`) | 135 controls, reachable through the map of §2 |
| drawn by `app_props_photo_look(a, body, content, &y, pad, fh, …)` — a y cursor shared with every other adjustment | a panel that owns its chrome, its scroll and its state |

## 6. Work items

| # | Item | Where | Notes |
|---|---|---|---|
| **W1** | **Panel as data.** One table of rows per section: `{kind: SECTION_HEADER \| SUBTITLE \| SLIDER \| FLYOUT \| ROW_BUTTONS \| CHECKBOX \| DROPDOWN, label, control-id, condition}`; the panel walks it, no per-row code | new `src/app_props_look_map.c` + `src/app_props_look.h` | the map **is** §2, and it is what the gates in §8 walk |
| **W2** | **Chrome:** title, header buttons (24 px, `#242424`, 1 px `#4c4c4c`, gap 8, Reset right-aligned or wrapped), dividers, inset 24/22 | `src/app_props_look.c`, `src/gui_look_chrome.c` | a "quiet pill" variant of `ui_text_button` |
| **W3** | **Section header widget:** 52 px, chevron/eye/title per §1.2, hover fill, click, ⌥-click, right-click menu | new `src/gui_section.c` | one implementation for all sections |
| **W4** | **Subgroup title:** 30 px, semibold 13, `text_label`, `left+24` | `src/gui_section.c` | |
| **W5** | **Slider row widget:** caption + value + track, 45 px pitch, seven track styles, scrub, typed entry, arrows, double-click reset, disabled state, spec-driven formatting | `src/gui_slider.c` (leave `ui_slider`'s existing callers alone) | the biggest single piece |
| **W6** | **Flyout row + bodies:** Curve, Color Mixer / B&W Mixer (band tabs), Color Grading (four wheels), Defringe, SDR Rendition | `src/app_props_look_flyouts.c`, reusing `src/app_props_curves.c` for the curve body | open state per document |
| **W7** | **Profile row:** label + name dropdown + Browse icon; the profile list; `profile.amount` only when not the default profile | `src/app_props_look.c` | names come from the profile table (D32 of the other plan) |
| **W8** | **Panel state:** `{open, off, soloed, flyouts, scroll}` per document, restored on selection | `src/app_state.c`, `src/doc.h` | replaces today's `g_look_sec` / `g_mixer_band` / `g_grade_whl` statics |
| **W9** | **Header actions:** Auto, B&W (active state), HDR (active state + tooltip), Reset (with its shortcut in the tooltip) | `src/engine_cmds.c`, `src/app_props_look.c` | §9.2 |
| **W10** | **Formatting + interaction** exactly per §3/§4, one undo step per commit | `src/gui_slider.c` | unit-tested |
| **W11** | **Swap the panel in** when a Photo Look layer is selected, with its own scrollbar and a minimum dock width of 322 px | `src/app_props.c:499` | the only line that changes in `app_props.c` |
| **W12** | **Live map:** each row bound to its `Develop` field; rows without maths disabled | `src/app_props_look_map.c` + `src/develop*.c` | §9 |

## 7. Phases

| P | Deliverable | Gate |
|---|---|---|
| **P0** | Map (W1) + a debug command that walks it and prints the panel as text | the dump equals §2, diffed against a committed file |
| **P1** | Chrome, section headers, subgroups, dividers, scroll, panel swapped in (W2–W4, W8, W11) with empty sections | collapsed-panel screenshot matches the reference's collapsed panel (layout diff) |
| **P2** | Slider row widget, all seven track styles, formatting, interaction (W5, W10) | formatting + track-colour unit tests, replay test (scrub / type / arrows / reset) |
| **P3** | Flyout rows and bodies (W6) | each flyout opens, closes, persists; body laid out per the reference |
| **P4** | Profile row and header actions (W7, W9) | profile switch changes the panel; Reset clears; B&W/HDR show active |
| **P5** | Fidelity pass: every label, order and enabled-rule, pixel diff at 100 %, then the checklist of §10 signed row by row | the checklist |

## 8. Gates

1. **Structure gate** — `tests/test_look_panel.c` walks the map and compares it to
   `tests/data/look_panel_tree.txt`: same sections in order, same subgroups, same rows, same conditions.
   A row added, removed or reordered fails the build.
2. **Track and formatting gate** — for every mapped control: track style equals the reference's, and
   `format()` matches on a table of values (`-100`, `-11`, `-0.04`, `0`, `0.5`, `+100`, plus the
   decimals/suffix cases).
3. **Layout gate** — `tools/ux_capture.py --replay` screenshots the panel with Calibration open;
   `tools/ux_compose.py` puts it beside the reference crop. Compare the seven landmarks exactly (background,
   divider, button fill, button border, text, value, track ends) and the row boundaries within ±1 px.
   This is the "exactly the same" gate — a future theme change cannot silently move this panel.
4. **Interaction gate** — replay: section open, ⌥-click solo, right-click menu, eye off, caption scrub,
   typed value, double-click reset; one history step each.
5. **Honesty gate** — every *enabled* row's field must be read by the evaluation (the same rule as
   `adjust_fingerprint`: what the UI offers is what the render reads).

## 9. Rows and effects while the maths lands

The panel can ship before the maths, but it may not pretend. **A row is either live or visibly disabled.**

### 9.1 What is live on day one

The current approximation (`src/adjust_look.c`) already backs a subset. Those rows can be live immediately,
and they keep their reference id/range/format even though the numbers are still approximate — the *effect*
gate for them comes from the other plan's oracle:

| Rows | Backed today by | Becomes exact at |
|---|---|---|
| Exposure, Contrast, Highlights, Shadows, Whites, Blacks | `look_exposure/contrast/highlights/shadows/whites/blacks` | M2–M3 |
| Temp, Tint | `look_temp`, `look_tint` (relative scale) | M2 |
| Vibrance, Saturation | `look_vibrance/saturation` | M4 |
| Texture, Clarity, Dehaze | `look_texture/clarity/dehaze` (contrast proxies) | M5 |
| Vignette Amount/Midpoint/Feather/Roundness/Highlights | `look_vig_*` | M5 |
| Grain Amount/Size/Roughness | `look_grain_*` | M5 |
| Calibration Shadows Tint + R/G/B Hue/Sat | `look_cal_*` | M4 |
| Color Mixer / B&W Mixer | `look_mixer[8][3]` | M4 |
| Color Grading | `look_grade[4][3]` + blending/balance | M4 |

Disabled until their stage exists: **Curve** (flyout), **SDR Rendition**, **Sharpening/Detail/Masking,
AI Denoise, Noise Reduction, Remove Hot Pixels**, **Optics** (everything), **Lens Blur**, **Channel Mixer**,
and the **Profile** row beyond the name (no profile table yet).

### 9.2 The header buttons

| Button | Today | Rule |
|---|---|---|
| `B&W` | works (`look_bw`), shown active when the treatment is B&W | live from P4 |
| `Reset` | reset all Photo Look values to defaults, one undo step | live from P4 |
| `Auto` | needs `pipeline/src/auto.rs` (D29 of the other plan) | **disabled** with a tooltip until then, never a no-op button |
| `HDR` | needs an HDR path (§15.8 of the other plan) | **disabled** with a tooltip until then |

A disabled header button still draws exactly like the reference's (same size, border, gap) so the row looks
identical; only its enabled state differs.

## 10. Acceptance checklist

The panel is "the same" when every line below is true and checked against a 100 % capture:

1. Title row: `Edit`, semibold, left 24, 26 px row, background `#2d2d2d`.
2. Header buttons: `Auto` `B&W` `HDR` left in that order, gap 8, 24 px tall, fill `#242424`, 1 px `#4c4c4c`.
3. `Reset` right-aligned on the same row, with its shortcut in the tooltip.
4. Divider under the header and under the Profile row and under every section, 1 px `#1c1c1c`, full width.
5. Profile row: "Profile" dim 13 px, profile name 15 px in a dropdown, Browse icon 28×28 at the right.
6. `Profile Amount` appears only for a non-default profile, as a normal slider row.
7. The eight section bars appear as bars, in this order: Light, Color, Effects, Detail, Optics, Lens Blur,
   Channel Mixer, Calibration.
8. Each bar: 52 px, chevron at left+30, title semibold 14 at left+44, hover fill `chrome×1.06`, eye at
   right−34 only on hover or when off.
9. Collapsed and expanded bars look identical apart from the body; opening pushes rows, never a card.
10. Light: Exposure, Contrast, Highlights, Shadows, Whites, Blacks; then the Curve flyout row.
11. Color: White Balance row (label + preset dropdown + picker button), Temp, Tint, Vibrance, Saturation,
    then the Mixer flyout row, then the Grading flyout row.
12. The Mixer flyout's title reads `Color Mixer` in colour and `B&W Mixer` in black and white.
13. Effects: Texture, Clarity, Dehaze; `Vignette` subgroup; the three-way radio `Highlight | Color |
    Paint` (equal cells, gap 4 — not a dropdown); Amount, Midpoint, Feather, Roundness, Highlights;
    `Grain` subgroup; Amount, Size, Roughness.
14. Vignette rows after Amount are greyed until Amount ≠ 0; Grain Size/Roughness until Amount ≠ 0.
15. Detail: Sharpening, Radius, Detail, Masking (Radius/Detail/Masking greyed until Sharpening > 0);
    `AI Denoise` subgroup with its toggle/model/Amount/status; `Noise Reduction` subgroup with its six rows;
    `Remove Hot Pixels` last, raw only.
16. Optics: the two checkboxes — exactly `Remove Chromatic Aberration` and `Enable Lens Corrections` — the
    lens readout, Profile Distortion/Vignetting only while Lens Corrections is on, `Manual` subgroup,
    Distortion, Vignetting, Midpoint, and the Defringe flyout.
17. Defringe body: AI Defringe Amount, `Manual` subgroup with the six purple/green rows (hue rows greyed
    until their Amount > 0), `Lateral Chromatic Aberration` subgroup with the two fringe rows.
18. Lens Blur: `Apply` checkbox, `In Focus` dropdown (Subject or a mask), `Shape` row, Amount/Boost/
    Transition greyed until Apply, `Brush Refinement` with the two brushes and `Auto Mask`, and the
    Find Subject action with its status line.
19. Channel Mixer: picker + `Swap Red and Blue` row; `Red Output` / `Green Output` / `Blue Output`
    subgroups, each with Red, Green, Blue rows labelled with the short channel name only.
19a. Curve flyout: five channel targets (parametric icon, master, red, green, blue rings, selected one
    underlined, double-click resets), the targeted-adjust button, a square graph with the input histogram
    behind the curve, then `Point Curve` + preset dropdown, then the four region rows and Refine Saturation.
19b. Color Mixer flyout: `Mixer | Point Color` tabs; under Mixer the `Adjust` label and `HSL | Color`
    segments; HSL's `Hue | Saturation | Luminance | All` group tabs with a targeted-adjust button per group
    and eight band rows; Luminance only in B&W; Color's swatch grid; Point Color its own tab.
19c. Color Grading flyout: `3-Way | Shadows | Midtones | Highlights` tabs, three wheels with eyes (Midtones
    top) and the three Luminance rows in 3-Way, one large ringed wheel in a single-wheel mode, then Blending
    and Balance; no Global wheel.
20. Calibration: `Shadows` subgroup + Shadows Tint; `Red Primary` / `Green Primary` / `Blue Primary`
    subgroups, each Hue then Saturation.
21. Every slider row: caption left dim 13, value right dim 13, track 13 px below, 45 px pitch, track
    `x=22…276`, ~4 px tall, ~10 px knob.
22. Every track's style and endpoints match §1.3 and the control table (Tint for Shadows Tint, the four
    measured gradients, Rainbow for hue, band tints in the mixer, Centered for bipolar plain controls).
23. Values print exactly as the reference: `+100`, `-11`, `0` — a sign only for positive values of a
    control whose minimum is below zero, never `-0`, 0/1/2 decimals per control, and `°`/`%` suffixes where
    the spec has them.
24. Scrubbing a caption, typing in a value, nudging with the arrows, double-clicking a track and clicking a
    track all work, each as one undo step.
25. Section open/off/solo/flyout state and the scroll offset survive switching layers and undoing.
26. The panel scrolls as one area, header included; there is no second scrollbar.
27. Nothing in the panel uses a cphoto-only control (no `Section` dropdown, no `Look` dropdown, no dialogs
    behind rows).
28. Every enabled row visibly changes the picture; every row without maths is disabled and says so in its
    tooltip; no row is a silent no-op.

## 11. Open decisions

1. **Theme.** The measured `#2d2d2d` / `#1c1c1c` / `#242424` / `#4c4c4c` / `#e2e2e2` / `#bcbcbc` /
   `#9a9a9a` are *this panel's* tokens. cphoto's existing chrome is close but not equal; matching the panel
   exactly will make it slightly different from the surrounding dock. Recommended: adopt them for this
   panel only and record the difference; the alternative (re-token the whole app) is a much larger change.
2. **The twelve `Look` presets disappear** from the panel, because the reference has no `Look` dropdown:
   looks become the **Profile** row's entries. Either map the 12 existing looks onto profile entries or drop
   them; they cannot stay where they are without breaking §2.
3. **`Auto` and `HDR`** ship disabled (policy in §9.2). If they must be live, they pull in D29 and an HDR
   path first.
4. **Dock width.** The panel needs ≥ 322 px to be pixel-identical. cphoto's dock group for Properties must
   open at that width when a Photo Look layer is selected, and the slider track must not shrink — the
   reference cuts long profile names to keep the panel width fixed (`dropdown_within`), and cphoto must do
   the same.
5. **Histogram above the panel** is part of the reference's Edit column but not of this plan (it is a
   separate dock tab today). It is not required for the panel itself; say so in the report rather than
   silently omitting it.
6. **Raw-only rows** (Hot Pixels, lens readout, profile sliders) — cphoto has no RAW path, so they will
   always be hidden or disabled. They must still exist in the map, disabled, so the panel can be identical
   the day a decoder lands.

## 12. Order of work

`P0 → P1` is what makes the panel *look* right (bars, spacing, colours, no rows). `P2` makes the rows feel
right (tracks, typing, reset). `P3 → P4` fills the bodies and the header. `P5` is the audit. The maths comes
from `docs/PLAN-PHOTO-LOOK-LIGHTCRAFT-PARITY.md` in parallel; the only coupling is §9's live map, so the
panel is never blocked on a port and the port is never blocked on the panel.