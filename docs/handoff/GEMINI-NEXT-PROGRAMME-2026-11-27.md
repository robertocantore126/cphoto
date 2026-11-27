# cphoto — next programme: finish performance + GPU, then Photoshop features (for Gemini)

2026-11-27 · written by Claude for Rob. Base: `main` at `273e743` (performance programme merged and
reviewed: 36 gates, both UI replays, PSB gate 4.500 / 73.14 %, 8-seed fuzzer sweep green).

Two parts, worked through in one go on one branch, Claude reviews at the end:

- **Part A — finish the performance work.** Remove the kill-switch debt, wire or delete what the last
  programme left unused, the resident-tile **GPU compositor** (the G4 spike said GO), K1's
  first-picture cost, PSB open/save speed.
- **Part B — Photoshop features.** 429 of the 665 menu entries do nothing and 24 of the 69 toolbox
  tools are dead. Fill the ones people use, in an order that keeps every milestone shippable.

Each item says what is wrong or missing (with evidence), what to build, the PhotoCraft source to
read first, its gate, and what is out of scope.

---

## 0. How to work

**Branch:** `programme/next` from `main` `273e743`. Do not touch `main`. Do not push.

**Build / gates:** `build.bat`; `tools\run_one_gate.bat <test>`; `tools\run_all_gates.bat` (log in
`obj\gates_all.log`, includes the PSB gate and the UI replays); `tools\perf.bat` (scenario bench,
counter ratchets); `CPHOTO_FULL_SWEEP=1 obj\tests\test_cache_fuzz.exe` (long fuzzer).
`test_bench` is flaky under load: rerun it alone before calling it a failure.

**Rules (same as the last programme, plus 12-15):**
1. One commit per item, item id first in the message, `Co-Authored-By: Gemini <noreply@google.com>`.
2. `tools\check.exe` 0 errors: 800 lines/file, 120/function, no raw allocation, document-sized
   buffers fallible or banded. Split files by moving whole functions.
3. Every cache has a staleness gate against `compose_ref_region` (`tests/compose_ref.h`). A cache gate
   that compares the cache with itself proves nothing.
4. Large-document paths need large-document gates (`tests/fixture_large.h`).
5. Every fast path keeps its reference path reachable from tests (a test hook), and its gate compares
   the two.
6. A cache is valid because its inputs are unchanged, not because someone invalidated it.
7. **Read PhotoCraft first.** The Rust clone is at `C:\Users\39389\Documents\XuanZhi9\photocraft\crates`.
   Every item names the files. Keep their formulas and constants; say in the report where cphoto
   differs and why.
8. **Photoshop is the reference for pixels.** Where an item says *oracle*, produce Photoshop's output
   over COM the way `tools/ps-adjust/make.ps1` does (Photoshop is installed and scriptable on this PC)
   and gate cphoto against it with a tolerance you measure first (run the same oracle twice / on a
   control input: a tolerance tighter than the noise floor measures noise).
9. **At the end of each milestone:** run all gates, the PSB gate, the long fuzzer and `tools\perf.bat`,
   and write that milestone's part of the report. A milestone whose gates are not green is not
   finished. Do not stop to wait for a review.
10. Report: `docs/handoff/REPORT-NEXT-PROGRAMME.md`, one section per item: what changed, files, gate,
    numbers where the item asks, what was left out.
11. `cphoto_env_on("X")` returns **true when X is unset** (opt-out). `cphoto_env_opt_in` is the
    opt-in reader. Do not mix them up (the async compose worker was dead for a week because of this).
12. **Kill switches:** only for changes to an existing behaviour on a hot path (Part A). A new
    feature (a new menu command, tool, filter, format) needs no switch: it did not exist before.
    Never add a switch that guards a bug fix.
13. **New commands go through the command table** (`engine_cmds.c` / `engine.c` `Command` rows with an
    `enabled` predicate), so the menu, the shortcut dialog, Help > Search and replays all see them.
    Dialog commands keep the PhotoCraft dialog layout (`crates/ui-egui/src/panels`, `.../dialogs`).
14. **History:** every document change is one undo step, named as Photoshop names it.
15. **`.pcc` format:** any new stored field bumps the version (next is the current + 1) and keeps the
    old readers; `test_pcc_legacy` gets a file written by the previous build. PSD: new layer
    properties are read and written where Photoshop stores them (check with a file Photoshop wrote,
    never invent keys; the CR1 `GrdM/Clss/Prcp` keys were invented and wrong).

**Main.c and UI:** gates do not cover `main.c` and only two replays cover the UI. Every new tool or
dialog adds a replay under `tests/interactions/` (`.rec` + `.rec.expected`) that drives it once.

---

## 1. Where we are

### 1.1 Measured (Claude, 2026-11-22, `probes/review/probe_feel.c`, budget 7574 MB)

| document | first sharp picture | transform (sharp) | undo first frame | effects toggle |
|---|---|---|---|---|
| 4096² × 4096 layers | 595 ms (351 before K1) | 88-104 ms | 5-8 ms | — |
| 7900 mixed layers (`E:\cphoto-stress\giant-mixed-1500x3000-7900.pcc`) | — | — | — | 7-10 ms first frame, 170-200 ms sharp |
| weird-1.psb | unchanged by the programme | | | |

- G4 spike (`probes/review/probe_g4.c`): every stored tile of the 4K doc resident in VRAM (6.43 GB,
  14 structured buffers, 1.8-2.5 s upload) composes the full canvas in **44 ms vs 534-545 ms CPU**,
  hide-one-layer 1.7 ms vs 32-47 ms, 0 samples over 1/255. WDDM charges VRAM to process commit:
  13.7 GB private with a 6.9 GB working set unless the CPU copies spill.
- G1 alone (upload + compose + readback per frame) costs 13.6 ms at 1600×1000, slower than the CPU drag
  frame (6-10 ms): a GPU drag only pays with resident layers and no readback.
- PSB on the 4K doc: save 80.6 s (72.7 s before the programme), reopen + first composite 19.9 s.
  Photoshop opens the same class of file in 16-22 s using ~1.5 cores (`E:\ps-stress\psb-probe`).

### 1.2 Code facts this programme depends on

- **101 distinct `CPHOTO_*` switches** are read in `src/*.c`. Most guard features from early rounds
  (`CPHOTO_GROUPS`, `CPHOTO_CROP`, `CPHOTO_TYPE_TOOL`, ...) or performance items reviewed twice.
- Code only tests call: G2 `plat_gpu_mip_downsample`, H6 `compose_proxy_document` /
  `compose_proxy_faithful`, L5 `compose_reduced_factor` / `compose_reduced_provisional`. G1
  `plat_gpu_drag_compose` is measured and deliberately unwired.
- GPU view (`plat_gpu_win32.c`, on by default): the first frame of a new view uploads every visible
  tile on the UI thread (313-539 ms on 11-17, then falls back past 512 tiles); its mips are
  point-sampled (`surface_read_rgba_step`) where the CPU builds box mips. Re-measure both before
  changing them.
- Brush engine (`paint.h` `BrushSettings`): size, hardness, spacing, opacity, flow, pressure for
  size/opacity/flow, angle, roundness, four jitters, tilt/rotation angle, scatter, smoothing. No
  sampled tips, texture, dual brush, colour dynamics, transfer curves, wet edges, symmetry.
- Colour: `Document.icc_data/icc_size/icc_name` hold the profile; there is no CMS. Pixels are
  sRGB-or-as-stored; `Image > Mode` CMYK/Lab/Indexed/Bitmap/Duotone/Multichannel are dead.
- Files: open via WIC/GDI+ (PNG, JPEG, BMP, GIF, TIFF), save flat PNG/JPEG; `.pcc`; PSD/PSB read+write.

### 1.3 Dead menu entries (count by menu, from the catalogue vs the command table)

File 44 · Edit 37 · Image 38 · Layer 97 · Type 73 · Select 10 · Filter 23 · View 63 · Window 44 —
**429 of 665.** Counted by a script that mirrors `cmd_live` (catalogue id → `gui_alias` → command
table or `APP_COMMANDS`). A few are probably false (e.g. `Select and Mask...` shows dead though
`gui_dlg_select_mask.c` exists: an id mismatch is itself a bug). F0 replaces this count with a gate.

Dead toolbox tools (index `-1` in `gui_tools.c`): Artboard, Single Row/Column Marquee, Perspective
Crop, Slice, Slice Select, Frame, Color Sampler, Ruler, Note, Count, Remove, Patch, Content-Aware
Move, Red Eye, Color Replacement, Mixer Brush, Pattern Stamp, History Brush, Art History Brush,
Background Eraser, Magic Eraser, Curvature Pen, Vertical Type Mask.

---

## Part A — finish performance and the GPU

### A0 — Measure in the app's frame loop, permanently
Promote `probes/review/probe_feel.c` to `tools/feel.bat <doc>`: fit view, progressive compose, 8 ms
slices, 16 ms frames, the scenarios first sharp picture / transform / undo / hide / effects toggle /
brush / move drag, on the 4K, 7900 and weird-1 documents. Prints a table the report pastes.
Run it at the start (baseline) and after every Part A item. Wall-clock: reported, never a gate.

### A1 — Kill-switch cleanup (the P0.6 the last programme deferred)
101 switches double the paths every change must keep working. Delete the env read **and the old app
path** for every switch except these, which stay:
- hardware or route choices: `CPHOTO_GPU_COMPOSE`, `CPHOTO_GPU_FILTERS`, `CPHOTO_GPU_MIPS`,
  `CPHOTO_GPU_DRAG`, `CPHOTO_NO_GPU_DISPLAY`, `CPHOTO_NO_GPU_PRESENT`, `CPHOTO_SYNC_COMPOSE`,
  `CPHOTO_EAGER_PSD_OPEN`, `CPHOTO_NO_LAZY_TILES`, `CPHOTO_PSD_SAVE`;
- per-document trade-offs reviewed on 11-22: `CPHOTO_CACHE_FIT`, `CPHOTO_HIST_COST_GATE`,
  `CPHOTO_TREE_FIT_BUDGET`.

Rule 5 still holds: a reference path that a gate compares against stays reachable **through a test
hook**, not an env var. Work in groups (kernel, responsiveness, caches, ops, memory/files, UI/feature
flags), one commit per group, all gates after each group. Report: the list removed, the list kept
and why, lines deleted.

### A2 — Wire or delete what only tests call
For each of G2 (GPU mips in the GPU view), H6 (proxy for filter / adjustment dialog previews), L5
(reduced provisional composite while zoomed out): wire it into the app path its item named, measure
with `tools/feel.bat`, keep it if it wins on at least one of the three documents and loses on none,
otherwise **delete the code and its gate**. G1 stays unwired until A3 gives it resident layers.

### A3 — Resident-tile GPU compositor (G4 for real)
*PhotoCraft:* `crates/gpu/src/plan/*` (planner, lowering), `prefix.rs` (identity-validated prefix
reuse), `batch.rs`, `bounds.rs`, `paging.rs`, `fx.rs` + `fx_passes.rs`, `docs/gpu-composite-reuse.md`.
Spike to start from: `probes/review/probe_g4.c` + `splice_g4.py` (pastes the compositor's own blend
functions into the shader).

Build, in this order, each step gated before the next:
1. **Route and residency.** A document takes the GPU route when its stored tiles (census, not
   canvas × layers) fit in 70 % of the adapter's dedicated VRAM; otherwise CPU, as today. Upload at
   open is time-sliced from the job scheduler at PREFETCH priority; the CPU coarse preview shows
   meanwhile; the view switches to GPU frames when residency completes. **The CPU copy of a resident
   tile spills to the scratch disk** (the spill tier exists) so commit does not double (Fotox once
   froze this PC at 18.5 GB committed).
2. **Raster layers:** opacity × fill, every blend mode, visibility, layer masks, clipping, knockout
   off. Differential gate vs `compose_ref_region` on the large fixture and on random stacks (all
   blend modes × masks × clip chains), ≤ 1/255.
3. **Groups:** pass-through and isolated, group masks, group opacity.
4. **Adjustment layers:** every kind `adjust.c` has, as compute passes using the same LUTs
   (`adjust_lut.c`) uploaded as buffers. One gate row per kind.
5. **Layer effects:** port the effect planes that are pure per-pixel or separable (Color/Gradient/
   Pattern Overlay, Stroke, Drop/Inner Shadow, Outer/Inner Glow, Satin, Bevel & Emboss) using
   PhotoCraft's `fx_passes.rs` ordering. Until a kind is on the GPU, a layer using it composes on the
   CPU into a resident tile (the "effective layer" path), never a whole-document fallback.
6. **Edits:** a command or stroke uploads only the tiles it dirtied (the tile-set invalidation in
   `engine_inval.c` already names them); history restore re-binds CoW tiles already resident.
7. **Draw without readback:** the composite stays in a texture the GPU view samples directly; mips
   on the GPU (G2's shader). Readback only for export, eyedropper, histogram, thumbnails.
8. **Drag on resident layers:** G1's shader reading resident below/moved/above, no upload per frame.

Kill switch `CPHOTO_GPU_RESIDENT` (on by default once steps 1-7 are green; until then opt-in).
Numbers to report with `tools/feel.bat`: first sharp picture, hide, effects toggle, transform, move
drag, brush, memory (private + working set) on the 4K and 7900 docs; and that the 30000² doc
(over VRAM) still takes the CPU route.

### A4 — GPU view first frame and mips
Re-measure the first frame of a new view on the CPU route (documents over VRAM keep it). If tile
uploads still take > 16 ms on the UI thread, time-slice them like the CPU refine (8 ms per frame,
coarse texture first). Make the GPU view's mips box-filtered like the CPU's (G2's shader), with a
differential gate.

### A5 — K1 without the first-touch scan
K1 (blend only where the layer has pixels) scans every tile of every layer on the first compose:
4K first sharp picture 595 ms vs 351 with `CPHOTO_LAYER_SUBRECT=0`. Keep a per-tile content rect
**maintained by the writers** (paint, ops, filters, transforms update it as they write; `.pcc`
stores it next to the tile CRC, PSD open computes it while decoding the channel it already
touches), so composing never scans. Gate: the stored rect equals a full scan after every command in
the fuzzer. Target: first sharp picture ≤ 351 ms on the 4K doc with K1's later gains kept.

### A6 — PSB / PSD open and save speed
Out of scope last time; in scope now. Measure first with zones (`psd.decode.layer`,
`psd.encode.layer`, `psd.read`, `psd.write`) on the 4K doc and weird-1:
- **Open:** decode layer channels in parallel (RLE/ZIP per channel per layer is independent), read
  the file with large sequential reads into a ring of buffers, keep the lazy-layer path for hidden
  layers. Target: bounded by disk read + one core per channel set; at or under Photoshop's 16-22 s on
  the 4K doc.
- **Save:** the `.pcc` stream writer pattern (M3: bounded double buffer, parallel compress, in-order
  write), RLE rows encoded in parallel per channel, the merged composite taken from the display
  cache's full-resolution tiles when they are current instead of recomposing.
  Target: within 2× of `.pcc` save on the same doc.
Gates: `test_psd_roundtrip`, `test_psb` unchanged; byte-identical output between serial and parallel
writers.

---

## Part B — Photoshop features

### F0 — Menu coverage as a ratchet (do this first)
A gate `tests/test_menu_coverage.c` that walks `MENU_CATALOG_*` and asks `cmd_live` per entry (no
window: link the catalogue, `gui_live.c` and the command tables), prints live/dead per menu and the
dead ids, and fails if the dead count rises above `tools/menu-dead-baseline.txt` (shrink-only, like
the check baseline). Fix the id mismatches it finds (an entry whose command exists under another
id gets a `CMD_ALIASES` row). Every Part B item lowers the baseline.

### F1 — Quick wins on the existing engine (one milestone)
Commands whose engine pieces already exist; each is a command row + PS-named history step:
- **Layer:** Layer Mask submenu (Reveal All, Hide All, Reveal/Hide Selection, From Transparency,
  Delete, Apply, Enable, Link); Arrange (Bring to Front/Forward, Send Backward/to Back, Reverse);
  Align (6) and Distribute (8) on the multi-selection; Merge Visible; Flatten Image; Delete > Hidden
  Layers; Rename Layer; Layer Via Cut; Background from Layer; Hide Layers; Lock Layers dialog;
  Link Layers / Select Linked; Rasterize > Fill Content / Vector Mask.
- **Image:** the destructive Image > Adjustments entries (apply the same `adjust.c` kind to the
  active layer's pixels through the existing dialog; one history step); Auto Tone / Auto Contrast /
  Auto Color (*PhotoCraft* `crates/algo/src/tone/auto_levels.rs`; oracle); Duplicate.
- **File:** Close All, Close Others, Revert, Save a Copy, Scripts > Delete All Empty Layers /
  Flatten All Layer Effects / Flatten All Masks, Export > Layers to Files.
- **Edit:** Transform > Again.
- **Select:** All Layers, Deselect Layers, Find Layers (focuses the Layers panel filter), Transform
  Selection (the Free Transform box on the selection mask), Edit in Quick Mask Mode (the selection as
  a red overlay channel painted with the normal tools).
- **View:** 200%, Fit Layer(s) on Screen, Screen Mode (3), Show > Layer Edges / Selection Edges /
  Pixel Grid / Canvas Guides / All, Snap To > Layers, Guides (Lock, Clear, New Guide..., New Guide
  Layout..., New Guides From Shape), Flip Horizontal (view only).
- **Tools:** Single Row / Single Column Marquee, Color Sampler (up to 10 samplers, values in Info),
  Ruler (length/angle in Info, Straighten Layer button).
Gate: one replay covering several of them; Align/Distribute and Layer Mask commands in a unit test
against hand-computed results.

### F2 — Brush engine (Photoshop Brush Settings)
*PhotoCraft:* `crates/paint/src/brush.rs`, `dynamics.rs`, `render.rs` (+ `render/reference.rs`),
`curve.rs`, `presets.rs`, `pattern_cache.rs`, `procedural.rs`, `mip_cache.rs`, `symmetry.rs`,
`smoothing_*`; `crates/tablet/src/windows.rs`, `wintab.rs`.
- **Window > Brush Settings panel** with PS's sections: Brush Tip Shape, Shape Dynamics (size /
  angle / roundness jitter with Control: Off, Fade, Pen Pressure, Pen Tilt, Stylus Wheel, Rotation;
  minimums; flip X/Y jitter), Scattering (both axes, count, count jitter), Texture (pattern, scale,
  brightness, contrast, mode, depth + jitter, texture each tip), Dual Brush, Color Dynamics (FG/BG,
  hue, saturation, brightness jitter, purity, apply per tip), Transfer (opacity/flow jitter +
  control), Brush Pose, Noise, Wet Edges, Build-up, Smoothing, Protect Texture.
- **Sampled tips:** Edit > Define Brush Preset from a selection (greyscale tip), tips stored in
  presets, ABR import of sampled + computed tips (*PhotoCraft* `presets.rs`).
- **Tool Presets** panel and Window > Brush presets list with save/load.
- **Symmetry painting** (vertical, horizontal, dual, radial with segment count) — `symmetry.rs`.
- **Tablet:** Windows Ink already gives pressure; add tilt and barrel rotation from pointer events
  and a WinTab fallback (`wintab.rs`).
Oracle: Photoshop can stroke a path with a brush preset over COM: stroke the same path with the
same settings (jitters off, or seeded where PS allows it) and compare dab placement and coverage.
Gate: deterministic dab streams (seeded RNG per stroke) + the oracle for no-jitter presets.
Performance: dab cost stays within the current `test_bench` paint ratchet for the default brush;
texture and dual brush may cost more but must stay ≤ 2× per dab at 100 px.

### F3 — Painting and retouch tools
Each its own item, *PhotoCraft* in brackets:
- **Mixer Brush** (wet, load, mix, flow; load/clean per stroke) [`paint/src/mixer.rs` + tests].
- **Color Replacement** (sampling continuous/once/background, limits, tolerance, modes)
  [`paint/src/replace.rs`].
- **Background Eraser** (sampling, limits, tolerance, protect foreground) [`paint/src/bg_erase.rs`]
  and **Magic Eraser** (wand + erase).
- **History Brush** and **Art History Brush** (source = a history state picked in the History panel)
  [`algo/src/art_history.rs`].
- **Pattern Stamp** (aligned, impressionist) using the pattern store that exists.
- **Patch** (source/destination, normal/content-aware) and **Content-Aware Move** (move/extend)
  [`algo/src/content_aware.rs`, `inpaint/*`, `poisson.rs`].
- **Remove** tool and **Edit > Content-Aware Fill...** [`algo/src/remove.rs`, `inpaint/*`]. CPU
  PatchMatch first; if an inpainting ONNX model is available in the models folder the AI selection
  uses, offer it as an option (same loader as `engine_ai_select.c`).
- **Red Eye** [`algo/src/redeye.rs`].
Oracle for Patch / Content-Aware Fill: none exact (PS is non-deterministic); gate on structure
(fill confined to the mask, no seams over a threshold on a synthetic texture) and keep a visual
comparison set in the report.

### F4 — Transforms and warps
- **Edit > Transform > Warp** with PS's grid (default 3×3 cells of cubic patches, custom grid,
  split warp horizontal/vertical/crosswise, remove split) and the preset warps (Arc, Flag, ...)
  shared with **Warp Text** [`algo/src/warp.rs`, `text/src/warp.rs`].
- **Puppet Warp** (mesh, pins, rigidity) [`algo/src/puppet.rs`].
- **Perspective Warp** (layout planes, warp) [`algo/src/perspective.rs`].
- **Content-Aware Scale** (seam carving, protect selection) [`algo/src/seam.rs`].
- **Perspective Crop** tool [`perspective.rs`].
All of them run on the background transform path (`TfBgWork`) the Free Transform uses, keep the
live preview at the view level (`app_tf_preview.c`), and are destructive on raster layers like
Photoshop (Smart Objects are the non-destructive route; do **not** reintroduce `LayerTf`).
Gate: warp with an identity grid = the input bit-exact; a known grid vs a reference sampler in the
test; Puppet/Perspective on synthetic grids with expected node positions.

### F5 — Selection
- **Select > Sky** and **Focus Area...** [`algo/src/segment/sky.rs`, `focus.rs`].
- Select and Mask: fix the id (F0), then add the missing PS controls PhotoCraft has (Smart Radius,
  Decontaminate Colors, Output To: new layer with mask / new document) [`algo/src/matting.rs`,
  `matting/*`; Layer > Matting > Color Decontaminate / Defringe / Remove Black/White Matte].
- Tiny boxes in Object Selection give blocky masks (a 40×150 px box is stretched to 1024²): run the
  model on a roi of at least 256 px around small boxes and threshold at full resolution.

### F6 — Colour management and modes
*PhotoCraft:* `crates/cms/src/*` (profile parsing, matrix/shaper + LUT pipelines, intents, gamut,
built-in profiles, writing), `crates/color`.
1. **CMS core in C:** parse ICC v2/v4 (matrix/shaper, LUT-based A2B/B2A, curves), build transforms
   (perceptual, relative colorimetric + BPC, saturation, absolute), cached per profile pair. Port
   PhotoCraft's, do not call the Windows ICM API (results must match across machines and be testable).
2. **Edit > Color Settings...** (working RGB/CMYK/Gray, policies: preserve / convert / off, mismatch
   prompts), **Edit > Assign Profile / Convert to Profile** (Convert exists: route it through the CMS).
3. **Display:** the canvas converts document → monitor profile (read via
   `GetICMProfile`/WCS for the window's monitor) as a 3D LUT in the present pass (GPU) or the CPU
   display path; off when the monitor profile is sRGB.
4. **Proof Setup / Proof Colors / Gamut Warning** (View menu) as a display-only transform.
5. **Image > Mode:** Grayscale ↔ RGB ↔ CMYK ↔ Lab through the CMS with the document's layers
   (adjustments that have no meaning in the target mode are rasterised or dropped with a prompt,
   as PS does); Indexed Color (palette: exact/web/uniform/perceptual/selective, dither) and Bitmap
   (50 % threshold, pattern, diffusion) [`algo/src/quantize.rs`]; Duotone later.
6. **Save:** embed the profile in PNG (iCCP), JPEG (APP2), TIFF and PSD (already for PSD).
Oracle: Photoshop Convert to Profile over COM on a test chart for each intent sRGB→Adobe RGB, sRGB →
a CMYK profile (US Web Coated SWOP), → Lab. Gate tolerance from the noise-floor run.

### F7 — Files
*PhotoCraft:* `crates/codecs/src/codecs/*`, `crates/raw/src/*`, `crates/format`.
- **Export As...** (PNG/JPEG/WebP/GIF, scale, quality, metadata, canvas size, profile) and
  **Quick Export**; **Save a Copy**; **Export Preferences**.
- **Open:** WebP (VP8/VP8L decode in C from PhotoCraft's `webp.rs`/`vp8/*`, or WIC if the codec is
  present — prefer the in-repo decoder so tests run anywhere), HEIF/AVIF via WIC when installed,
  TIFF with layers (Photoshop's layered TIFF stores a PSD layer block in tag 37724: reuse `psd_load`),
  16-bit PNG/TIFF kept at 16 bits, EXR (half/float, single part) [`exr.rs`].
- **Save:** TIFF (flat + layered, LZW/ZIP), WebP, 16-bit PNG.
- **OpenRaster (.ora)** read/write (zip + PNG layers + stack.xml; `psd_zip.c` has deflate).
- **Place Embedded...** as a Smart Object; **Smart Objects > Edit Contents** opens the embedded
  document in a tab and updates the parent on save; **Stack Mode** (Mean, Median, Min, Max, Range,
  Sum, Variance, Std Dev, Entropy, Skewness, Kurtosis) [`algo/src/stack.rs`].
- **RAW:** open DNG and the common camera formats through PhotoCraft's decoders (`raw/src/dng.rs`,
  `cr2/cr3/nefc/arw(sony)/raf/orf/rw2`, `demosaic.rs`, `develop.rs`) with a develop dialog (white
  balance, exposure, contrast, highlights, shadows, whites, blacks, vibrance, saturation) — PhotoCraft
  `algo/src/camera_raw*`. Then **Filter > Camera Raw Filter** on layers with the same dialog.
  Test files: PhotoCraft's `raw/src/testgen/*` generates synthetic files; port the generator.
Gates: round trip per format (save → open = input within the format's precision); decoders against
PhotoCraft's test vectors where they exist.

### F8 — Type
*PhotoCraft:* `crates/text/src/*` (layout, shaping, vertical, warp, glyphs, psd styles, spell).
DirectWrite is already the renderer (`plat_dwrite_win32.c`).
- **Character / Paragraph panels** complete: tracking, kerning (metrics/optical), leading,
  baseline shift, faux bold/italic, all caps/small caps, super/subscript, underline/strike,
  horizontal/vertical scale; paragraph alignment (7 PS modes), indents, space before/after,
  hyphenation on/off.
- **OpenType** submenu → DirectWrite typography features (liga, calt, dlig, swsh, onum, salt, titl,
  ornm, ordn, frac, lnum/pnum/tnum, ss01-ss20).
- **Anti-Alias** modes (None/Sharp/Crisp/Strong/Smooth) as render options.
- **Point ↔ Paragraph** text conversion; **Vertical** orientation and the **Vertical Type Mask**
  tool; **Warp Text** (shares F4's warp).
- **Convert to Shape / Create Work Path** from DirectWrite glyph outlines into `engine_vector.c` paths.
- **Glyphs** panel; **Character / Paragraph Styles** panels (named styles applied to runs/paragraphs,
  stored in `.pcc` and in PSD as PS does).
- **Find and Replace Text**, **Check Spelling** (Windows spell checker API `ISpellChecker`).
- PSD: read/write the new attributes in the text engine data [`text/src/psd/*`, `engine_data.rs`].

### F9 — Filters
Port from `crates/algo/src` with oracles where Photoshop is deterministic:
- **Blur Gallery:** Field, Iris, Tilt-Shift, Path, Spin with on-canvas pins [`gallery/*`,
  `blur2/*`]. Use the GPU filter device (G3) for the heavy passes.
- **Stylize:** Oil Paint [`oil.rs`], Diffuse, Extrude, Tiles, Trace Contour, Wind
  [`stylize.rs`, `stylize2/*`].
- **Render:** Lighting Effects [`relight.rs` / `render*.rs`]; Picture Frame/Tree/Flame out of scope.
- **Lens Correction** (geometric distortion, chromatic aberration, vignette; manual) [`lens.rs`];
  **Adaptive Wide Angle** and **Vanishing Point** [`wideangle.rs`, `vanishing.rs`] last, if time.
- **Filter Gallery** with PhotoCraft's artistic set [`artistic*.rs`, `gallery.rs`].
- **Other > HSB/HSL**; **Video > De-Interlace / NTSC Colors** (cheap).
Every filter works as a Smart Filter (the smart-filter stack exists) and in the filter preview
dialog through `engine_filter_apply`.

### F10 — Layers and documents
- **Vector masks** (path-based mask, feather/density in Properties; Layer > Vector Mask submenu;
  PSD `vmsk`/`vsms`).
- **Combine Shapes** (unite / subtract / intersect / exclude / merge components): polygon boolean
  on flattened paths [`vector/src/flatten.rs`, `map.rs`]; result kept as a path.
- **Curvature Pen** tool (click points, curves through them; double-click toggles corner)
  [`vector/src/edit.rs`].
- **Artboards** (New Artboard, from group/layers, Artboard tool, Export Artboards to Files): an
  artboard is a group with a canvas rect and background; PSD `artb`.
- **Layer Comps** panel (visibility/position/appearance snapshots) + Export Layer Comps to Files.
- **Window > Arrange:** several documents side by side (2-up, 3-up, 4-up, tile, float), New Window
  on the same document, Match Zoom/Location/Rotation.
- **Workspaces:** save/load panel layouts (Essentials, Photography, Painting + user ones).
- **Window panels still missing:** Clone Source, Styles (layer style presets), Shapes, Tool Presets,
  Brush Settings (F2), Character/Paragraph Styles (F8), Glyphs (F8), Modifier Keys.

### Out of scope (do not implement)
Video layers and Timeline, Render Video, 3D, Print / Print One Copy, Variables / Data Sets / Apply
Data Set, Slices and Save for Web (Legacy), Droplets / Batch / Script Events Manager / Scripts >
Browse, Image > Analysis and Count tool, Trap, Pixel Aspect Ratio, Multichannel and Duotone modes,
Middle Eastern / East Asian composers, Note / Frame / Slice / Slice Select tools, WIA, Package, Generate Image Assets, Copy CSS,
Paths to Illustrator, Render > Flame / Picture Frame / Tree, Photomerge, Merge to HDR Pro,
Auto-Align / Auto-Blend Layers. They stay disabled in the menu.

---

## 2. Milestones

| milestone | items | done when |
|---|---|---|
| **M0 — See** | A0, F0 | feel table for 3 docs in the report; menu coverage gate in, baseline written |
| **M1 — Fewer paths** | A1, A2 | switches removed, unused code wired or deleted, all gates + fuzzer green, feel table unchanged or better |
| **M2 — Quick wins** | F1 | menu dead count down by ≥ 80; replay for the new tools |
| **M3 — Painting** | F2, F3 | Brush Settings panel complete; 9 tools from F3 live; brush oracle in |
| **M4 — Transform & select** | F4, F5 | 5 warps/transforms live with the background path; Sky / Focus Area / Select and Mask output |
| **M5 — Colour & files** | F6, F7 | CMS gated against Photoshop; modes; Export As; new formats round-trip; RAW opens DNG + 3 camera formats |
| **M6 — Type, filters, layers** | F8, F9, F10 | panels, OpenType, styles; filters with oracles; vector masks, artboards, arrange |
| **M7 — GPU compositor** | A3, A4 | steps 1-8 gated; feel table on GPU route; 30000² doc still on CPU |
| **M8 — Last mile** | A5, A6 | 4K first sharp picture ≤ 351 ms; PSB open ≤ PS, save ≤ 2× .pcc |

Order rationale: M0-M1 make every later change cheaper to verify; features (M2-M6) are independent of
the GPU route because the CPU compositor stays the reference; A3 lands last so every adjustment kind
and effect it must mirror already exists, and its differential gate covers them all at once. If time
runs out, each finished milestone is mergeable on its own.

---

## 3. What Claude will check at the end

- All gates, both replays plus the new ones, PSB gate, long fuzzer, `tools\perf.bat`, `check.exe`.
- `tools/feel.bat` on the three documents vs the M0 table; memory (private and working set).
- Oracle tolerances: each one's noise-floor run in the report.
- The menu coverage baseline and that every newly live entry does something (spot-checked in the
  app, not only by `cmd_live`).
- `.pcc` legacy readers: a file from `273e743` opens.
- The report's claims against the code (last time 12 kill-switch names in the report did not exist).
