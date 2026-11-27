# cphoto — next programme: big documents like Photoshop, then photo + design features (for Gemini)

2026-11-27 · written by Claude for Rob. Base: `main` at `273e743` (performance programme merged and
reviewed: 36 gates, both UI replays, PSB gate 4.500 / 73.14 %, 8-seed fuzzer sweep green).

**What Rob works on:** huge layered composites (posters, PSB-class files: 10K+ px, thousands of
layers, groups, adjustments, effects, smart objects, text), plus photo editing.
**What hurts today:** zoom / pan / scroll (stutter, tiles slow to sharpen) and **editing layers**
(hide/show, opacity, effects toggle, adjustment sliders, moving / transforming layers deep in the
stack). Opening and saving matter less.
**Rob's decisions for this round:**
- Every performance change must make cphoto handle big documents **in general**, as Photoshop does,
  never just one stress file (section 1).
- Tune on Rob's PC now (RTX 3060 12 GB, ~16 GB RAM, scratch on E:); other machines later.
- Feature priority: **photo editing** and **design + type for posters/composites** first; painting
  and retouch later.
- **8-bit editing is enough.** No 16/32-bit document modes.
- **PSD compatibility is not a goal** for new features: `.pcc` is the real format. Keep what PSD/PSB
  reading does today; new features need not be written to PSD.
- AI: make the existing **AI selection** (Object Selection, Select Subject) as complete and clean as
  Photoshop's. No other AI work.

Two parts, worked through in one go on one branch; Claude reviews at the end.

---

## 0. How to work

**Branch:** `programme/next` from `main`. Do not touch `main`. Do not push.

**Build / gates:** `build.bat`; `tools\run_one_gate.bat <test>`; `tools\run_all_gates.bat` (log in
`obj\gates_all.log`, includes the PSB gate and the UI replays); `tools\perf.bat` (scenario bench,
counter ratchets); `CPHOTO_FULL_SWEEP=1 obj\tests\test_cache_fuzz.exe` (long fuzzer).
`test_bench` is flaky under load: rerun it alone before calling it a failure.

**Rules:**
1. One commit per item, item id first in the message, `Co-Authored-By: Gemini <noreply@google.com>`.
2. `tools\check.exe` 0 errors: 800 lines/file, 120/function, no raw allocation, document-sized
   buffers fallible or banded. Split files by moving whole functions.
3. Every cache has a staleness gate against `compose_ref_region` (`tests/compose_ref.h`). A cache gate
   that compares the cache with itself proves nothing.
4. Every fast path keeps its reference path reachable from tests (a test hook); its gate compares them.
5. A cache is valid because its inputs are unchanged, not because someone invalidated it.
6. **Read PhotoCraft first.** The Rust clone is at `C:\Users\39389\Documents\XuanZhi9\photocraft\crates`.
   Every item names the files. Keep their formulas and constants; say in the report where cphoto
   differs and why.
7. **Photoshop is the reference for pixels.** Where an item says *oracle*, produce Photoshop's output
   over COM the way `tools/ps-adjust/make.ps1` does and gate cphoto against it with a tolerance you
   measure first (same oracle twice, or a control input: a tolerance tighter than the noise floor
   measures noise).
8. **At the end of each milestone:** all gates, the PSB gate, the long fuzzer, `tools\perf.bat` and
   the **big-document matrix** (section 1); write that milestone's part of the report. A milestone
   whose gates are not green is not finished. Do not stop to wait for a review.
9. Report: `docs/handoff/REPORT-NEXT-PROGRAMME.md`, one section per item: what changed, files, gate,
   matrix numbers where the item asks, what was left out.
10. `cphoto_env_on("X")` returns **true when X is unset** (opt-out); `cphoto_env_opt_in` is the opt-in
    reader. Do not mix them up (the async compose worker was dead for a week because of this).
11. **Kill switches** only for changes to existing behaviour on a hot path (Part A). New features need
    none. Never add a switch that guards a bug fix.
12. **New commands go through the command table** (`engine_cmds.c` / `engine.c` `Command` rows with an
    `enabled` predicate), so the menu, shortcuts, Help > Search and replays see them. Dialogs keep
    PhotoCraft's layout (`crates/ui-egui/src/panels`, `.../dialogs`).
13. **History:** every document change is one undo step, named as Photoshop names it.
14. **`.pcc`:** any new stored field bumps the version and keeps the old readers; `test_pcc_legacy`
    gets a file written by the previous build. PSD: read paths stay as they are; new features are not
    written to PSD (saving a document that uses one flattens that part, with a status-bar note).
15. **Every new layer property** (vector masks, new effect kinds, ...) lands with its CPU compositor
    path, its GPU compositor path once A3 exists, and a row in the A3 differential gate.
16. **Gates do not cover `main.c`** and only two replays cover the UI. Every new tool or dialog adds a
    replay under `tests/interactions/` (`.rec` + `.rec.expected`) that drives it once.

---

## 1. Big documents in general, not one stress file

The last two programmes were measured on three files (4K × 4096, 7900 mixed, weird-1) and at least one
change (K1, the C2/C4/C5 caches) helped one of them and hurt another until the review caught it. This
round, a performance change is judged on a **matrix** of documents built to vary everything that
changes the cost, and on the real files.

### 1.1 The matrix generator
`probes/gen_comp.c` (extend `probes/probe_giant.c`, it already builds documents through the real
commands — keep that: seeding storage directly skips what the write path normalises). Parameters:
canvas size and aspect, layer count, group depth and pass-through vs isolated, share of adjustment /
fill / text / shape / smart-object layers, share of layers with effects (and which kinds), layer
coverage (full canvas ↔ small pieces scattered), opacity < 1 share, blend-mode mix, masks, clipping
chains, hidden layers. Seeded and deterministic; documents written as `.pcc` to `E:\cphoto-stress\matrix\`.

The fixed set (`tools/matrix.txt`), all poster/composite shapes:

| id | canvas | layers | shape |
|---|---|---|---|
| P1 | 8000 × 11000 | 300 | poster: full-canvas photo layers at the bottom, text/shapes on top, 30 % with effects |
| P2 | 12000 × 8000 | 1500 | composite: many small cut-outs with masks, 6-deep groups, clipped adjustments |
| P3 | 6000 × 4000 | 7900 | the existing mixed shape (`giant-mixed-1500x3000-7900.pcc` scaled up) |
| P4 | 20000 × 20000 | 120 | huge canvas, few layers, mostly opaque |
| P5 | 30000 × 30000 | 5 | over RAM and over VRAM (the existing 30K doc) |
| P6 | 4096 × 4096 | 4096 | dense paint layers (the existing 4K doc) |
| P7 | 10000 × 7000 | 800 | effects-heavy: bevel/shadow/glow/stroke on most layers, blend modes everywhere |
| P8 | 9000 × 6000 | 2000 | pass-through groups nested, adjustment every few layers, smart objects with filters |

Plus the real files: `weird-1.psb`, `finallynewopera` (521 layers) and any of Rob's PSB/PSD in
`Downloads` the PSB gate already uses.

### 1.2 The scenarios (`tools/feel.bat <doc|matrix>`)
Promote `probes/review/probe_feel.c`. App-like loop: fit view, progressive compose, 8 ms slices,
16 ms frames, budget = what the app derives on this PC. Scenarios, matching Rob's pain:
- **Navigation:** zoom in/out by steps from fit to 200 %, pan across the canvas at 100 % and 25 %,
  scroll-wheel bursts. Report frame time p50/p95/max, **time until no blurry tile remains** after
  each step, and the blurry-tile count over time.
- **Layer editing at bottom / middle / top of the stack and inside a deep group:** hide/show,
  opacity drag, effects toggle, adjustment slider drag (clipped and unclipped), blend-mode change,
  Move drag, Free Transform drag + commit, undo/redo.
- First sharp picture after open; memory (private bytes, working set, VRAM) at the end.

### 1.3 How a change is accepted
- It must win where it was aimed **and lose nowhere**: no scenario on any matrix document or real file
  gets worse than its noise band. Measure the noise band first (each scenario run 5× on the
  baseline; the band is the spread).
- **No constant tuned to one document.** Thresholds and budgets derive from quantities the code
  measures (tile census, stored-tile bytes, layer counts, measured `tile_ms`, physical RAM, VRAM).
  Every threshold has a comment saying what it trades and how it was chosen.
- **Beyond RAM and VRAM like Photoshop:** a document larger than the budget stays interactive (P5):
  the scratch disk absorbs it, the view composes from what is resident first, nothing blocks the UI
  thread on a spill read. The GPU route is chosen per document and falls back to the CPU when the
  document does not fit.
- Report each item's matrix table (before / after per scenario per document), not a single headline.

---

## 2. Where we are

### 2.1 Measured (Claude, 2026-11-22, `probes/review/probe_feel.c`, budget 7574 MB)

| document | first sharp picture | transform (sharp) | undo first frame | effects toggle |
|---|---|---|---|---|
| 4096² × 4096 layers | 595 ms (351 before K1) | 88-104 ms | 5-8 ms | — |
| 7900 mixed layers | — | — | — | 7-10 ms first frame, 170-200 ms sharp |
| weird-1.psb | unchanged by the programme | | | |

- G4 spike (`probes/review/probe_g4.c`): every stored tile of the 4K doc resident in VRAM (6.43 GB,
  14 structured buffers, 1.8-2.5 s upload) composes the full canvas in **44 ms vs 534-545 ms CPU**,
  hide-one-layer 1.7 ms vs 32-47 ms, 0 samples over 1/255. WDDM charges VRAM to process commit:
  13.7 GB private with a 6.9 GB working set unless the CPU copies spill. Census: the 7900 doc stores
  11,533 tiles (2.9 GB RGBA8), the 4K doc 26,531 (6.6 GB), the 30K doc 11.7 GB.
- G1 alone (upload + compose + readback per frame) costs 13.6 ms at 1600×1000, slower than the CPU drag
  frame (6-10 ms): a GPU drag only pays with resident layers and no readback.

### 2.2 Code facts this programme depends on

- **101 distinct `CPHOTO_*` switches** are read in `src/*.c`. Most guard features from early rounds
  (`CPHOTO_GROUPS`, `CPHOTO_CROP`, `CPHOTO_TYPE_TOOL`, ...) or performance items reviewed twice.
- Code only tests call: G2 `plat_gpu_mip_downsample`, H6 `compose_proxy_document` /
  `compose_proxy_faithful`, L5 `compose_reduced_factor` / `compose_reduced_provisional`. G1
  `plat_gpu_drag_compose` is measured and deliberately unwired.
- GPU view (`plat_gpu_win32.c`, on by default): the first frame of a new view uploaded every visible
  tile on the UI thread (313-539 ms on 11-17, falling back past 512 tiles); its mips are point-sampled
  (`surface_read_rgba_step`) where the CPU builds box mips. Re-measure both first.
- Colour: `Document.icc_data/icc_size/icc_name` hold the profile; there is no CMS. `Image > Mode`
  CMYK/Lab/Indexed/Bitmap are dead.
- Files: open via WIC/GDI+ (PNG, JPEG, BMP, GIF, TIFF), save flat PNG/JPEG; `.pcc`; PSD/PSB.
- AI selection (`engine_ai_select.c`): EfficientSAM ViT-T for boxes/clicks, BiRefNet-lite for Select
  Subject, models in `models\` beside `cphoto.exe`. The model sees a roi stretched to 1024²; small
  boxes give blocky masks; the mask is the model's output thresholded, with no edge refinement at full
  resolution. Photoshop comparison kit: `E:\ps-objsel` (`objsel.jsx`, `run_tests.ps1`, test images).

### 2.3 Dead menu entries and tools
429 of 665 catalogue entries have no command (File 44 · Edit 37 · Image 38 · Layer 97 · Type 73 ·
Select 10 · Filter 23 · View 63 · Window 44), counted by a script mirroring `cmd_live`; a few are
false (`Select and Mask...` shows dead although `gui_dlg_select_mask.c` exists: an id mismatch).
24 of 69 toolbox tools are dead (index `-1` in `gui_tools.c`), among them Remove, Patch,
Content-Aware Move, Red Eye, Color Sampler, Ruler, Perspective Crop, Curvature Pen, Mixer Brush,
History Brush, Background / Magic Eraser.

---

## Part A — big documents

### A0 — The matrix and the scenarios (section 1)
`probes/gen_comp.c`, `tools/matrix.txt`, `tools/feel.bat`, noise bands, baseline table for every
matrix document and real file in the report. Everything below is judged with it.

### A1 — Kill-switch cleanup
101 switches double the paths every change must keep working. Delete the env read **and the old app
path** for every switch except:
- route / hardware choices: `CPHOTO_GPU_COMPOSE`, `CPHOTO_GPU_FILTERS`, `CPHOTO_GPU_MIPS`,
  `CPHOTO_GPU_DRAG`, `CPHOTO_NO_GPU_DISPLAY`, `CPHOTO_NO_GPU_PRESENT`, `CPHOTO_SYNC_COMPOSE`,
  `CPHOTO_EAGER_PSD_OPEN`, `CPHOTO_NO_LAZY_TILES`, `CPHOTO_PSD_SAVE`;
- per-document trade-offs: `CPHOTO_CACHE_FIT`, `CPHOTO_HIST_COST_GATE`, `CPHOTO_TREE_FIT_BUDGET`.
Reference paths that gates compare against stay reachable **through test hooks**. Work in groups
(kernel, responsiveness, caches, ops, memory/files, UI/feature flags), one commit per group, all
gates after each. Report: removed, kept and why, lines deleted.

### A2 — Wire or delete what only tests call
G2 (GPU mips in the GPU view), H6 (proxy for dialog previews), L5 (reduced provisional composite
while zoomed out): wire each into the app path its item named, run the matrix; keep it if it wins
where aimed and loses nowhere (1.3), otherwise **delete the code and its gate**.

### A3 — Resident-tile GPU compositor
The direct answer to "navigation and layer editing are slow": on the spike, full composite 44 ms vs
545 ms and hide 1.7 ms vs 32-47 ms.
*PhotoCraft:* `crates/gpu/src/plan/*` (planner, lowering), `prefix.rs` (identity-validated prefix
reuse), `batch.rs`, `bounds.rs`, `paging.rs`, `fx.rs` + `fx_passes.rs`, `docs/gpu-composite-reuse.md`.
Spike to start from: `probes/review/probe_g4.c` + `splice_g4.py`.

Each step gated before the next:
1. **Route and residency, decided per document.** GPU route when the stored tiles (census) fit in a
   share of the adapter's dedicated VRAM read at start (start at 70 %, justify the number with the
   matrix); otherwise CPU, as today. **Partial residency** for documents that do not fit: the layers
   below the view-visible working set stay as CPU-composed prefix tiles uploaded as one layer
   (PhotoCraft `paging.rs` / `prefix.rs`), so P5-class documents still get GPU frames for the layers
   being edited. Upload is time-sliced at PREFETCH priority; the CPU coarse preview shows meanwhile.
   **The CPU copy of a resident tile spills to the scratch disk** so commit does not double.
2. **Raster layers:** opacity × fill, every blend mode, visibility, layer masks, clipping.
   Differential gate vs `compose_ref_region` on random stacks (all blend modes × masks × clip chains)
   and on every matrix document, ≤ 1/255.
3. **Groups:** pass-through and isolated, group masks, group opacity, deep nesting (P8).
4. **Adjustment layers:** every kind `adjust.c` has, as compute passes using the same LUTs
   (`adjust_lut.c`). One gate row per kind.
5. **Layer effects:** Color/Gradient/Pattern Overlay, Stroke, Drop/Inner Shadow, Outer/Inner Glow,
   Satin, Bevel & Emboss, in PhotoCraft's `fx_passes.rs` order. A kind not yet on the GPU composes on
   the CPU into a resident tile for that layer only, never a whole-document fallback.
6. **Smart objects and text/shape layers:** their rendered pixels are resident tiles like rasters.
7. **Edits:** a command or stroke uploads only the tiles it dirtied (`engine_inval.c` names them);
   history restore re-binds CoW tiles already resident.
8. **Draw without readback:** the composite stays in a texture the GPU view samples; mips on the GPU
   (G2's shader); zoom and pan read the resident composite and mip chain, so navigation never waits
   on a recompose. Readback only for export, eyedropper, histogram, thumbnails.
9. **Drag and transform on resident layers:** G1's shader reading resident below / moved / above; Free
   Transform preview the same way.
Switch `CPHOTO_GPU_RESIDENT` (opt-in until steps 1-8 are green on the whole matrix, then on).
Report the full matrix table; P4/P5 must show the route they took and stay interactive.

### A4 — Navigation on the CPU route
For documents or parts on the CPU route: re-measure the view's first frame after zoom / pan. If tile
uploads or composes still run > 16 ms on the UI thread, time-slice them (8 ms, coarse first). Box
mips on the GPU view (G2's shader) with a differential gate. Pan prefetch: compose the ring of tiles
just outside the view at REFINE priority, in the direction of motion.

### A5 — K1 without the first-touch scan
K1 scans every tile of every layer on the first compose: 4K first sharp picture 595 ms vs 351 with
`CPHOTO_LAYER_SUBRECT=0`. Keep a per-tile content rect **maintained by the writers** (paint, ops,
filters, transforms update it as they write; `.pcc` stores it next to the tile CRC; PSD open computes
it while decoding the channel it already touches). Gate: stored rect = full scan after every command
in the fuzzer. Target: first sharp picture back to the pre-K1 time on every matrix document, with
K1's editing gains kept.

### A6 — PSB open speed
Rob's comps are PSB-class, so opening one matters (saving to PSD does not). Zones `psd.read`,
`psd.decode.layer` on weird-1, finallynewopera and the 4K doc saved as PSB. Decode layer channels in
parallel (RLE/ZIP per channel per layer is independent), large sequential reads into a ring of
buffers, lazy path kept for hidden layers. Target: at or under Photoshop's 16-22 s on the 4K PSB
(`E:\ps-stress\psb-probe` measures Photoshop). Gates `test_psd`, `test_psb`, `test_psd_lazy`
unchanged.

---

## Part B — features (photo editing, design + type for posters)

### F0 — Menu coverage as a ratchet (first)
`tests/test_menu_coverage.c` walks `MENU_CATALOG_*`, asks `cmd_live` per entry (link the catalogue,
`gui_live.c` and the command tables, no window), prints live/dead per menu and the dead ids, fails if
the dead count rises above `tools/menu-dead-baseline.txt` (shrink-only). Fix the id mismatches it
finds with `CMD_ALIASES` rows. Every Part B item lowers the baseline.

### F1 — Quick wins on the existing engine
Commands whose engine pieces exist; each is a command row + a PS-named history step:
- **Layer:** Layer Mask submenu (Reveal All, Hide All, Reveal/Hide Selection, From Transparency,
  Delete, Apply, Enable, Link); Arrange (Bring to Front/Forward, Send Backward/to Back, Reverse);
  Align (6) and Distribute (8) on the multi-selection and to the selection/canvas; Merge Visible;
  Flatten Image; Delete > Hidden Layers; Rename Layer; Layer Via Cut; Background from Layer; Hide
  Layers; Lock Layers dialog; Link Layers / Select Linked; Rasterize > Fill Content / Vector Mask.
- **Image:** destructive Image > Adjustments entries (apply the same `adjust.c` kind to the active
  layer through the existing dialog); Auto Tone / Auto Contrast / Auto Color
  (*PhotoCraft* `crates/algo/src/tone/auto_levels.rs`; oracle); Duplicate.
- **File:** Close All, Close Others, Revert, Save a Copy, Scripts > Delete All Empty Layers / Flatten
  All Layer Effects / Flatten All Masks, Export > Layers to Files.
- **Edit:** Transform > Again.
- **Select:** All Layers, Deselect Layers, Find Layers, Transform Selection, Edit in Quick Mask Mode.
- **View:** 200%, Fit Layer(s) on Screen, Screen Mode (3), Show > Layer Edges / Selection Edges /
  Pixel Grid / Canvas Guides / All, Snap To > Layers, Guides (Lock, Clear, New Guide..., New Guide
  Layout..., New Guides From Shape), Flip Horizontal (view only).
- **Tools:** Single Row / Column Marquee, Color Sampler (up to 10, values in Info), Ruler
  (length/angle in Info, Straighten Layer).
Gate: a replay covering several; Align/Distribute and Layer Mask commands in a unit test.

### F2 — AI selection as complete and clean as Photoshop's
Rob: the AI selection is "not clear and full like Photoshop". Measure first:
1. **Oracle set.** Extend `E:\ps-objsel` (`objsel.jsx`, `run_tests.ps1`): Photoshop's Select Subject
   and Object Selection (box and click) on 30+ images — Rob's composites' source photos, people with
   hair, products, animals, low-contrast subjects, small subjects in big canvases — exported as masks.
   Metrics: IoU **and boundary F-score** (edges matter: "not clear"), plus holes count (connected
   background regions inside the subject: "not full"). Noise floor: PS run twice.
2. **Fixes, each measured on the set:**
   - Run at the image's real scale: tile the roi for big images instead of one 1024² stretch;
     roi of at least 256 px around small boxes; keep aspect where the model allows it (EfficientSAM
     wanted stretched last time: re-test with the new metrics).
   - **Full-resolution edge refinement**: guided filter / closed-form matting on a band around the
     model's boundary (*PhotoCraft* `crates/algo/src/matting.rs`, `matting/*`,
     `segment/grabcut.rs`), so hair and soft edges get alpha instead of a stair-step.
   - **Fill holes** inside the subject and drop specks (size relative to the subject).
   - Combine models: BiRefNet's subject mask to seed / validate SAM's box mask.
   - Select and Mask: Smart Radius, Refine Edge brush, Decontaminate Colors, Output To (selection,
     layer mask, new layer with mask) using the same refinement.
3. Gate `test_ai_select`: per-image IoU and boundary F-score held as a ratchet (shrink-only on the
   gap to Photoshop).
Also: **Select > Sky** and **Focus Area...** (*PhotoCraft* `segment/sky.rs`, `focus.rs`) — useful for
composites — and Layer > Matting (Color Decontaminate, Defringe, Remove Black/White Matte).

### F3 — Colour management (8-bit)
*PhotoCraft:* `crates/cms/src/*` (profile parsing, matrix/shaper + LUT pipelines, intents, gamut,
built-in profiles, writing), `crates/color`.
1. **CMS core in C:** parse ICC v2/v4 (matrix/shaper, LUT A2B/B2A, curves), transforms for perceptual,
   relative colorimetric + BPC, saturation, absolute; cached per profile pair; applied through 3D
   LUTs for 8-bit data. Port PhotoCraft's; do not call the Windows ICM API (results must match
   across machines and be testable).
2. **Edit > Color Settings...** (working RGB/CMYK/Gray, policies, mismatch prompts), **Assign
   Profile / Convert to Profile** through the CMS.
3. **Display:** document → monitor profile (`GetICMProfile` for the window's monitor) as a 3D LUT in
   the present pass (GPU) or the CPU display path; off when the monitor is sRGB.
4. **View > Proof Setup / Proof Colors / Gamut Warning** as display-only transforms.
5. **Image > Mode:** Grayscale ↔ RGB ↔ CMYK ↔ Lab (8-bit), layers converted, adjustments meaningless in
   the target mode rasterised or dropped with a prompt as Photoshop does; Indexed Color (exact / web /
   uniform / perceptual / selective, dither) and Bitmap [`algo/src/quantize.rs`].
6. Embed the profile on save: PNG iCCP, JPEG APP2, TIFF.
Oracle: Photoshop Convert to Profile on a test chart for each intent: sRGB → Adobe RGB, → US Web
Coated SWOP, → Lab.

### F4 — Photo filters and RAW (8-bit output)
- **Camera Raw Filter** (white balance, exposure, contrast, highlights, shadows, whites, blacks,
  texture, clarity, dehaze, vibrance, saturation, HSL, tone curve) on layers and as a Smart Filter
  [`algo/src/camera_raw*`, `camera_raw/*`; GPU kernels in `crates/gpu/src/camera_raw*.rs` for the
  G3 filter device].
- **RAW open:** DNG and the common camera formats through PhotoCraft's decoders (`raw/src/dng.rs`,
  `cr2`, `cr3`, `nefc`, `sony`, `raf`, `orf`, `rw2`, `demosaic.rs`, `develop.rs`) into the Camera Raw
  dialog, developed internally in float and delivered as an 8-bit document. Port PhotoCraft's
  synthetic file generator (`raw/src/testgen/*`) for the gates.
- **Blur Gallery:** Field, Iris, Tilt-Shift, Path, Spin with on-canvas pins [`algo/src/gallery/*`,
  `blur2/*`]; heavy passes on the G3 GPU filter device.
- **Lens Correction** (distortion, chromatic aberration, vignette, manual) [`lens.rs`].
- **Stylize:** Oil Paint [`oil.rs`], Diffuse, Extrude, Tiles, Trace Contour, Wind
  [`stylize.rs`, `stylize2/*`]; **Render > Lighting Effects** [`relight.rs`, `render*.rs`];
  **Filter Gallery** with PhotoCraft's artistic set [`artistic*.rs`, `gallery.rs`];
  **Other > HSB/HSL**.
- Every filter works as a Smart Filter and in the preview dialog through `engine_filter_apply`.
Oracles where Photoshop is deterministic (Oil Paint, Wind, Extrude, Lens Correction manual, HSB/HSL).

### F5 — Files
*PhotoCraft:* `crates/codecs/src/codecs/*`, `crates/format`.
- **Export As...** (PNG / JPEG / WebP / GIF, scale, quality, canvas size, profile, metadata) and
  **Quick Export**; **Save a Copy**; **Export Preferences**.
- **Open:** WebP (decoder in C from PhotoCraft's `webp.rs` / `vp8/*`), HEIF/AVIF via WIC when the
  codec is installed, layered TIFF (Photoshop's tag 37724 holds a PSD layer block: reuse `psd_load`).
- **Save:** TIFF (flat, LZW/ZIP), WebP.
- **Place Embedded...** as a Smart Object; **Smart Objects > Edit Contents** opens the embedded
  document in a tab and updates the parent on save; **Stack Mode** (Mean, Median, Min, Max, Range,
  Sum, Variance, Std Dev, Entropy, Skewness, Kurtosis) [`algo/src/stack.rs`].
Gates: round trip per format; decoders against PhotoCraft's test vectors.

### F6 — Type for posters
*PhotoCraft:* `crates/text/src/*` (layout, shaping, vertical, warp, glyphs, styles). DirectWrite is the
renderer (`plat_dwrite_win32.c`).
- **Character / Paragraph panels** complete: tracking, kerning (metrics / optical), leading, baseline
  shift, faux bold/italic, all caps / small caps, super/subscript, underline/strike, horizontal /
  vertical scale; paragraph alignment (7 modes), indents, space before/after, hyphenation.
- **OpenType** submenu → DirectWrite typography features (liga, calt, dlig, swsh, onum, salt, titl,
  ornm, ordn, frac, lnum/pnum/tnum, ss01-ss20); **Glyphs** panel.
- **Anti-Alias** modes; **Point ↔ Paragraph** conversion; **Vertical** orientation and the Vertical
  Type Mask tool.
- **Warp Text** (Arc, Arch, Bulge, Flag, Wave, Fish, Rise, Fisheye, Inflate, Squeeze, Twist, Shell…,
  bend / distortion) [`text/src/warp.rs`], live and editable.
- **Convert to Shape / Create Work Path** from DirectWrite glyph outlines into `engine_vector.c` paths.
- **Character / Paragraph Styles** panels (named styles, stored in `.pcc`).
- **Text on a path** and **text inside a shape** (area type) [`text/src/area.rs`, `layout/area.rs`].
- Find and Replace Text; Check Spelling (Windows `ISpellChecker`).
- Text layers stay sharp under Free Transform (re-rendered, still editable — Rob's earlier choice).

### F7 — Composite and design tools
- **Styles panel**: save / apply layer-style presets, PhotoCraft's default set; Copy/Paste Style exists.
- **Vector masks** (path mask, feather / density in Properties; Layer > Vector Mask submenu).
- **Combine Shapes** (unite / subtract / intersect / exclude / merge): polygon boolean on flattened
  paths [`vector/src/flatten.rs`, `map.rs`], result kept as a path; **Curvature Pen** tool
  [`vector/src/edit.rs`]; **Shapes panel** and Define Custom Shape.
- **Edit > Transform > Warp** with PS's grid, split warp, preset warps (shared with Warp Text)
  [`algo/src/warp.rs`]; **Perspective Warp** [`perspective.rs`]; **Puppet Warp** [`puppet.rs`];
  **Content-Aware Scale** [`seam.rs`]; **Perspective Crop**. All on the background transform path
  (`TfBgWork`), live preview at view level (`app_tf_preview.c`), destructive on raster layers like
  Photoshop (Smart Objects are the non-destructive route; do **not** reintroduce `LayerTf`).
- **Smart Object transforms re-render from the source** at every transform (sharp, as Photoshop).
- **Layer Comps** panel + Export Layer Comps to Files.
- **Window > Arrange** (2-up, 3-up, 4-up, tile, float, New Window, Match Zoom/Location/Rotation) and
  **Workspaces** (save/load panel layouts).
Gates: warp with an identity grid = input bit-exact; booleans against hand-built polygons; replays
for Warp, Curvature Pen and the Styles panel.

### F8 — Painting and retouch (if time remains)
Lower priority this round; do it only after M0-M6 are green.
- Brush Settings panel with Photoshop's sections (shape / colour dynamics, scattering, texture, dual
  brush, transfer, wet edges, build-up, noise), sampled tips + Define Brush Preset + ABR import,
  symmetry, tablet tilt/rotation [`crates/paint/src/*`, `crates/tablet/src/windows.rs`].
- Tools: Remove + Content-Aware Fill (classic PatchMatch, `algo/src/remove.rs`, `inpaint/*`), Patch,
  Content-Aware Move, Red Eye, Mixer Brush, Color Replacement, Background / Magic Eraser, History
  Brush, Pattern Stamp [`paint/src/mixer.rs`, `replace.rs`, `bg_erase.rs`, `algo/src/redeye.rs`,
  `content_aware.rs`, `art_history.rs`].

### Out of scope (stay disabled)
16/32-bit document modes, HDR, EXR, RAW develop to 16-bit; writing new features to PSD; video layers
and Timeline, Render Video, 3D, Print, Variables / Data Sets, Slices and Save for Web (Legacy),
Droplets / Batch / Script Events Manager / Scripts > Browse, Image > Analysis and Count tool, Trap,
Pixel Aspect Ratio, Multichannel and Duotone, East Asian / Middle Eastern composers, Note / Frame /
Slice / Slice Select tools, WIA, Package, Generate Image Assets, Copy CSS, Paths to Illustrator,
Render > Flame / Picture Frame / Tree, Photomerge, Merge to HDR Pro, Auto-Align / Auto-Blend Layers,
Artboards, Adaptive Wide Angle, Vanishing Point, AI models other than the selection ones,
tuning for other machines.

---

## 3. Milestones

| milestone | items | done when |
|---|---|---|
| **M0 — See** | A0, F0 | matrix built, noise bands measured, baseline table for every document; menu coverage gate in |
| **M1 — Fewer paths** | A1, A2 | switches removed; unused code wired or deleted; matrix unchanged or better everywhere |
| **M2 — GPU compositor** | A3 | steps 1-9 gated on the matrix; navigation and layer-editing scenarios report the GPU route; P4/P5 interactive |
| **M3 — Navigation and first picture** | A4, A5, A6 | no scenario on the CPU route blocks the UI > 16 ms; first sharp picture at or under pre-K1; PSB open ≤ Photoshop |
| **M4 — Quick wins + AI selection** | F1, F2 | menu dead count down by ≥ 80; AI selection gap to Photoshop measured and closed per the ratchet |
| **M5 — Photo** | F3, F4, F5 | CMS gated against Photoshop; modes; Camera Raw filter + RAW open; Blur Gallery; Export As and formats |
| **M6 — Design + type** | F6, F7 | type panels, OpenType, warp text, styles, vector masks, shape booleans, warps |
| **M7 — If time** | F8 | |

Rationale: performance first because it is what hurts today on Rob's documents, and every feature
after it lands with its GPU path (rule 15) instead of being retrofitted. Each finished milestone is
mergeable on its own.

---

## 4. What Claude will check at the end

- All gates, the replays, PSB gate, long fuzzer, `tools\perf.bat`, `check.exe`.
- The full matrix + real files with `tools/feel.bat` vs the M0 table, on the GPU and CPU routes;
  memory (private, working set, VRAM). Any scenario worse than its noise band on any document is a
  finding.
- Thresholds: each one's comment and derivation; no number tuned to a single file.
- Oracle tolerances: each one's noise-floor run in the report; AI selection metrics on the PS set.
- The menu coverage baseline, and that newly live entries do something (spot-checked in the app).
- `.pcc` legacy readers: a file from `273e743` opens.
- The report's claims against the code.
