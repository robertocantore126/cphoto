# cphoto

A fast, measurable image editor for Windows written in plain C17 (Win32 + GDI, nothing else to install).

## Features

- **Layers:** blend modes, opacity, fill, locks, visibility, clipping masks, layer masks, adjustment layers, undo/redo history.
- **Tools:** Move, Rectangular/Elliptical Marquee, Lasso, Polygonal Lasso, Brush, Pencil, Eraser, Gradient, Paint Bucket, Eyedropper, Hand, Zoom — with pen pressure.
- **Panels:** Color/Swatches, Properties/Adjustments, History, Layers.
- **Files:** open PNG, JPEG, BMP, GIF, TIFF; export PNG, JPEG; native layered `.pcc`.
- **Also:** text, shapes, Smart Objects, transforms and filters.

## PSD files are not a priority

`.pcc` is cphoto's own format: save your work in it. PSD and PSB files can be opened (8-bit RGB) and saved, but some content may be lost or changed. No PSD work is planned right now.

## Build and run

Requires Visual Studio Build Tools (installed in `C:\BuildTools`).

```
build.bat           build cphoto.exe (about 2 seconds)
build.bat check     rule check only
build.bat test      rule check + tests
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
- [docs/FINDINGS.md](docs/FINDINGS.md): what the review of the core found, and the state of each finding.
- [docs/LLM.md](docs/LLM.md): controlling cphoto from an LLM over MCP.

## Clipboard

`Ctrl+C` / `Shift+Ctrl+C` (merged) / `Ctrl+X` copy the selection (or the canvas) as PNG + DIB with alpha. `Ctrl+V` pastes an image copied from a browser or another program as a new layer in the middle of the view (or a new document); `Shift+Ctrl+V` pastes in place.

## License

MIT/Apache-2.0 (see `LICENSE-MIT`, `LICENSE-APACHE`). Icons: Lucide (ISC), see `assets/icons`. Font: Inter (OFL), see `assets/fonts`.
