# PhotoCraft C

A first port of [PhotoCraft](https://github.com/storytold/photocraft) to plain C17 (Win32 + GDI, no
dependencies beyond Windows). It keeps PhotoCraft's engine choices and its Pro workspace look, with the
essential tools first.

Build: `build.bat` (Visual Studio Build Tools in `C:\BuildTools`). A full optimised rebuild takes about
2 seconds. Run: `photocraft-c.exe [--trace] [file]` (assets/ must sit next to the exe).

Measuring: F12 shows the tracer HUD (zones per frame, tile and cache counters, memory per category
and peak, allocations per frame). Ctrl+Alt+P starts and stops a capture written to
`traces/<date>.json`; open it in [ui.perfetto.dev](https://ui.perfetto.dev). The rules for the
repository and for measuring are in [docs/RULES.md](docs/RULES.md).

## What is ported, and from where

| C module | PhotoCraft source | What it keeps |
|---|---|---|
| `color.c` | `crates/color` | runtime `PixelFormat` (mode, U8/U16/F32, alpha), all 27 Photoshop blend modes with the same formulas (PS Soft Light, Hard Mix edge, W3C non-separable SetLum/ClipColor), the W3C straight-alpha `composite` / `composite_atop` |
| `raster.c` | `crates/raster` | sparse 256x256 tiles, reference-counted copy-on-write (`Arc` there), default pixel for missing tiles, translate, prune |
| `doc.c` | `crates/doc` | bottom-to-top layers with blend, opacity, fill, locks, clipping, Background layer; `LayerKind` enum kept for the non-raster kinds |
| `compose.c` | `crates/compose` | CPU compositor with clipping groups and hashed Dissolve; display cache of dirty tiles + mip pyramid, composed in parallel |
| `paint.c` | `crates/paint` | the round tip (`TIP_SHAPE` table, `soft_exp`, 1.2 px edge, 4x4 subsampling under 3 px), flow builds up to the dab ceiling and the stroke composites once at Opacity, pencil `grid_center` snapping |
| `engine.c` | `crates/engine` | commands by stable id (`edit.undo`, `layer.mergeDown`, ...) shared by menus and shortcuts; history as document snapshots (cheap thanks to shared tiles) |
| `ui.c`, `app.c` | `crates/ui-egui` | Pro (Dark) and Pro (Medium Gray) theme tokens, Inter font, the Lucide icon set at stroke 1.75, PhotoCraft's layout |

Tools: Move (layer or selection), Rectangular/Elliptical Marquee, Lasso, Polygonal Lasso, Brush,
Pencil, Eraser, Gradient (5 types, dither), Paint Bucket (tolerance, contiguous, all layers),
Eyedropper, Hand, Zoom. Panels: Color/Swatches, History, Layers (blend, opacity, fill, locks,
visibility, rename, drag to reorder). Pen pressure through `WM_POINTER`, including the coalesced
samples between messages.

Files: PNG/JPEG/BMP/GIF/TIFF in, PNG/JPEG export, and the native layered `.pcc`.

## Not ported yet

Adjustment/text/shape/smart layers, masks, layer effects, filters, transforms, PSD, colour management
(ICC), the GPU compositor, brush dynamics beyond pressure, `.pcc` compression (tiles are stored raw).

PhotoCraft is MIT/Apache-2.0 (see LICENSE-MIT, LICENSE-APACHE). Icons: Lucide (ISC), see
assets/icons. Font: Inter (OFL), see assets/fonts.
