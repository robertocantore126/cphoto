# cphoto

A fast, measurable image editor for Windows written in plain C17 (Win32 + GDI, nothing else to install).

## Features

- **Layers:** groups, blend modes, opacity, fill, locks, clipping masks, layer masks, adjustment and fill layers, layer styles, Smart Objects with Smart Filters, undo/redo history and snapshots. Small, medium or large previews in the Layers panel (its "..." menu, or Preferences > Interface).
- **Tools:** Move and Free Transform; marquees, lassos, Magic Wand, Quick and Object Selection; Brush, Pencil, Eraser, Clone Stamp, healing, Blur, Sharpen, Smudge, Dodge, Burn, Sponge; Gradient, Paint Bucket; Pen and shapes; Type; Crop and Perspective Crop; with pen pressure.
- **Vector layers:** up to 256 shapes in one layer, each with its own fill, gradient and outline (also a gradient along the line). Rectangle, ellipse, polygon, star, flower, ring, spiral, wave, line, pen and freehand; a selection becomes a shape in one click. Pick, move, scale, turn and combine them on the canvas with the arrows (A), repeat them around a point, edit points and gradients in place.
- **Paint Mode** (button at the right of the menu bar): a pixel pen, a pencil, shading, watercolor, a wash and an eraser in one bar, with the last colors at hand. Right-click a closed shape: the pixel pen fills it, the other brushes select it so that color stays inside; Shift adds another shape.
- **Filters and adjustments:** 68 filters, all usual adjustments, Photo Look. A command gives the window back at once and its pixels follow, what is on screen first.
- **Large documents:** made for up to 30,000 x 30,000 pixels and 10,000 layers.
- **Files:** native layered `.pcc`; open PNG, JPEG, BMP, GIF, TIFF; export PNG, JPEG.
- **From an LLM:** every command over MCP ([docs/LLM.md](docs/LLM.md)).

## PSD files are not a priority

`.pcc` is cphoto's own format: save your work in it. PSD and PSB files can be opened (8-bit RGB) and saved, but some content may be lost or changed. No PSD work is planned right now.

## Build and run

Requires Visual Studio Build Tools (installed in `C:\BuildTools`).

```
build.bat           build cphoto.exe (about 40 seconds with its checks)
build.bat check     rule check only
build.bat test      rule check + tests
build.bat asan      memory errors: tests under AddressSanitizer
build.bat analyze   static analysis against tools/analyze-baseline.txt
cphoto.exe [--trace] [--verify-canvas] [file]
cphoto.exe --bench tools/bench.txt [--repeat 5] [--json obj/bench.json] [--baseline tools/bench-baseline.txt]
```

`assets/` must sit next to `cphoto.exe`. `--verify-canvas` redraws the canvas after every partial redraw and reports any mismatch. `--bench` replays a script of commands and gestures headless and exits non-zero when a step costs more than its line in `tools/bench-baseline.txt`.

## Measuring

- **F12:** tracer HUD — time, tiles, cache hits and memory per frame.
- **Ctrl+Alt+P:** saves a capture to `traces/<date>.json`, open it at https://ui.perfetto.dev.

## Documentation

- [docs/RULES.md](docs/RULES.md): rules for the code, for measuring and for this repository.
- [docs/PLAN.md](docs/PLAN.md): the open work, in order.
- [docs/LLM.md](docs/LLM.md): controlling cphoto from an LLM over MCP.

## Clipboard

`Ctrl+C` / `Shift+Ctrl+C` (merged) / `Ctrl+X` copy the selection (or the canvas) as PNG + DIB with alpha. `Ctrl+V` pastes an image copied from a browser or another program as a new layer in the middle of the view (or a new document); `Shift+Ctrl+V` pastes in place.

## License

MIT/Apache-2.0 (see `LICENSE-MIT`, `LICENSE-APACHE`). Icons: Lucide (ISC), see `assets/icons`. Font: Inter (OFL), see `assets/fonts`. Brush papers in `assets/brushes`: from Krita's default resources (CC-0). Papers with other terms go in `assets/brushes/local`, which git ignores.
