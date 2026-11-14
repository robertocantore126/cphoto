# cphoto

A first port of [PhotoCraft](https://github.com/storytold/photocraft) to plain C17 (Win32 + GDI, no
dependencies beyond Windows). It keeps PhotoCraft's engine choices and its Pro workspace look, with the
essential tools first.

Build: `build.bat` (Visual Studio Build Tools in `C:\BuildTools`). A full optimised rebuild takes about
2 seconds. Run: `cphoto.exe [--trace] [--verify-canvas] [file]` (assets/ must sit next to the exe);
`cphoto.exe --bench <script>` runs without a window (see below).
`--verify-canvas` redraws the whole canvas after every partial redraw and counts differing pixels
(HUD and trace: "canvas mismatch"). `build.bat test` runs the gates in `tests/`.

Clipboard: Ctrl+C / Shift+Ctrl+C (merged) / Ctrl+X copy the selection (or the canvas) as PNG + DIB
with alpha; Ctrl+V pastes an image copied from a browser or another program (PNG, DIB, or a file
copied in Explorer) as a new layer in the middle of the view, or into a new document when none is
open; Shift+Ctrl+V pastes in place.

Measuring: F12 shows the tracer HUD (zones per frame, tile and cache counters, memory per category
and peak, allocations per frame). Ctrl+Alt+P starts and stops a capture written to
`traces/<date>.json`; open it in [ui.perfetto.dev](https://ui.perfetto.dev). The rules for the
repository and for measuring are in [docs/RULES.md](docs/RULES.md).

Bench: `cphoto.exe --bench tools/bench.txt --repeat 5 --json obj/bench.json --baseline
tools/bench-baseline.txt` replays a script of commands and gestures with no window and no
interaction, prints per step the tiles composed, the allocations and the p50/p95 time of the
composite catch-up it causes, writes the JSON summary, and exits 1 when a step costs more than its
line in `tools/bench-baseline.txt` (one line per step, in the script's order; the list may only
shrink). `src/bench.h` documents the script verbs, `tests/test_bench.c` enforces the baseline on
every `build.bat test`.

## What is ported, and from where

| C module | PhotoCraft source | What it keeps |
|---|---|---|
| `color.c` | `crates/color` | runtime `PixelFormat` (mode, U8/U16/F32, alpha), all 27 Photoshop blend modes with the same formulas (PS Soft Light, Hard Mix edge, W3C non-separable SetLum/ClipColor), the W3C straight-alpha `composite` / `composite_atop` |
| `raster.c` | `crates/raster` | sparse 256x256 tiles, reference-counted copy-on-write (`Arc` there), default pixel for missing tiles, translate, prune |
| `doc.c` | `crates/doc` | bottom-to-top layers with blend, opacity, fill, locks, clipping, Background layer; raster, adjustment and masked layers, the rest of `LayerKind` kept for the kinds still to come |
| `compose.c` masks | `crates/compose/src/masks` | a layer's mask as grayscale coverage in its own pixel space: multiplies the content's alpha, limits an adjustment layer, and follows the layer when it moves |
| `adjust.c` | `crates/compose/src/adjust` | adjustment layers evaluated in the compositor: Brightness/Contrast (Photoshop's modern curves, knee and contrast S-curve), Levels (master and per channel), Exposure (2.2-gamma linear light), Vibrance (linear-light HSV with the skin damping), Hue/Saturation, Color Balance (per-tone Levels with the Hermite knee, Preserve Luminosity), Black & White (six weights), Invert, Posterize and Threshold (8- and 16-bit rules), Desaturate; 8-bit whole-level rounding, a per-worker curve table counted hit/miss. `tests/test_adjust.c` checks them against Photoshop's measured values from PhotoCraft's tests |
| `compose.c` | `crates/compose` | CPU compositor with clipping groups and hashed Dissolve; display cache of dirty tiles + mip pyramid, composed in parallel |
| `paint.c` | `crates/paint` | the round tip (`TIP_SHAPE` table, `soft_exp`, 1.2 px edge, 4x4 subsampling under 3 px), flow builds up to the dab ceiling and the stroke composites once at Opacity, pencil `grid_center` snapping |
| `engine.c` | `crates/engine` | commands by stable id (`edit.undo`, `layer.mergeDown`, ...) shared by menus and shortcuts; history as document snapshots (cheap thanks to shared tiles) |
| `bench.c` | `perf`, `scripts` | the headless replay of a script of commands and gestures, with per-step counts and p50/p95 times and a baseline that may only shrink |
| `ui.c`, `app.c` | `crates/ui-egui` | Pro (Dark) and Pro (Medium Gray) theme tokens, Inter font, the Lucide icon set at stroke 1.75, PhotoCraft's layout |

Tools: Move (layer or selection), Rectangular/Elliptical Marquee, Lasso, Polygonal Lasso, Brush,
Pencil, Eraser, Gradient (5 types, dither), Paint Bucket (tolerance, contiguous, all layers),
Eyedropper, Hand, Zoom. Panels: Color/Swatches; Properties/Adjustments (the active adjustment
layer's sliders, live, one history step per edit; the grid of one-click adjustment layers);
History; Layers (blend, opacity, fill, locks, visibility, rename, drag to reorder; footer buttons
for a mask and the "new fill or adjustment layer" menu; layer masks: reveal the selection or all,
hide all, apply, disable, and click the mask thumbnail to send the brush, Fill, Clear, Invert, the
bucket and the gradient to the mask instead of the pixels).
Pen pressure through `WM_POINTER`, including the coalesced samples between messages.

Files: PNG/JPEG/BMP/GIF/TIFF in, PNG/JPEG export, and the native layered `.pcc`.

## Not ported yet

Text/shape/smart layers, vector masks and mask feathering, layer effects, filters, transforms, PSD, colour management
(ICC), the GPU compositor, brush dynamics beyond pressure, `.pcc` compression (tiles are stored raw).
Adjustments still missing: Curves (needs its curve editor), Photo Filter, Channel Mixer, Gradient
Map, Selective Color, Color Lookup; Black & White's Tint and Hue/Saturation's Colorize and hue
ranges; adjustments in Lab and CMYK documents.

PhotoCraft is MIT/Apache-2.0 (see LICENSE-MIT, LICENSE-APACHE). Icons: Lucide (ISC), see
assets/icons. Font: Inter (OFL), see assets/fonts.
