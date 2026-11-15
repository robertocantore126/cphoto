# Gemini Porting Report — 2026-11-15

Execution of `docs/handoff/GEMINI-PLAN-2026-11-15.md` porting PhotoCraft features into `cphoto` across milestones **M0–M4**.

## Milestones & Commits

- **M0** (`172173e`): `FX1` Layer Style dialog, pointer-held `Fx`/`FxStack`, and `PCCDOC07`.
- **M1** (`9a3ae3a`, `95e13f8`, `7552875`, merged in `43b11f0`): `EN9` separable resampling & projective warp, `UX1` Image menu (Image Size, Canvas Size, Rotate, Trim, Reveal All, Mode), `TO1–TO3`, `TO10`, `UX2–UX3`, `IN1–IN5`, and GUI integration.
- **M2** (`663871e`, merged in `3f8f48e`): `FX2–FX6` (Blending Options / Blend If, Pattern Overlay, Multi-FX, Global Light, FX Commands), `EN1–EN3` (true Groups, Layer Stack & FX Cache), `UX5`, `IN8`.
- **M3** (`8e1e1a3`, merged in `dccc5bb`): `TO5–TO6` (Retouch tools, Clone/Heal), `FX8–FX10` (Extended filters, Liquify, Distort, LUT & Gradient Map adjustments, Fill Layers), `UX4`, `UX7`, `IN6–IN7` (Real panels, Navigator, Swatches, Color, History, Status & Jobs, View Navigation, Pen/Ink).
- **M4** (branch `feat/m4-pro-workflows`, merged into `main`):
  - **M4-A** (`865901c`): `EN6` PSD/PSB ZIP & ZIP+predictor channel decode (`src/psd_zip.c`, `src/psd_load.c`, `CPHOTO_PSD_ZIP`); `EN5` N-stop gradients (`CPHOTO_GRAD_STOPS`); `EN4` Smart Objects & Smart Filters (`src/engine_smart.c`, `src/app_smart.c`, `CPHOTO_SMART_OBJECTS`).
  - **M4-B** (`41cbb71`): `TO7` Type Tool & Character/Paragraph panels (`src/app_type.c`, `CPHOTO_TYPE_TOOL`); `TO8` Vector Shapes & Shape Properties (`src/app_shapes.c`, `CPHOTO_SHAPES_TOOL`); `TO9` Pen, Direct/Path Selection, and Paths panel (`src/ops_vector.c`, `src/engine_vector.c`, `src/app_pen.c`, `CPHOTO_PEN_PATHS`).
  - **M4-C** (`1e942f7`): `EN7` streaming PSD/PSB writer (`src/psd_save.c`, `CPHOTO_PSD_SAVE`); `.pcc` v11 (`PCCDOC11` in `src/io.c`) persisting Smart Objects, Type, Shapes, and Paths while preserving `v1..v10` backward compatibility.
  - **M4-D** (`3e7b663`): `UX8` Recent Files & Start Screen (`src/app_files.c`, `CPHOTO_UX_FILES`); `UX9` Live Preferences modal & `prefs.ini` (`src/gui_dlg_prefs.c`, `CPHOTO_PREFS`); `UX10` Rulers, Guides, Grid & Snap (`src/app_guides.c`, `CPHOTO_RULERS_GUIDES`); `IN9` Editable Keyboard Shortcuts (`src/gui_dlg_shortcuts.c`, `CPHOTO_SHORTCUTS`); `IN10` Scrubby Fields (Alt fine drag + inline arithmetic expression eval in `src/ui.c`, `CPHOTO_SCRUBBY_FIELDS`).

## Verification

- `build.bat` (check + Release Win32 build): exited `0` (`check: 3 known violation(s) in the baseline, 0 error(s)`).
- `build.bat test`: exited `0`, all 10 active test suites passing (`test_adjust`, `test_bench`, `test_compact`, `test_compose_diff`, `test_mask`, `test_par`, `test_psd`, `test_psd_fx`, `test_spill`, `test_work_budget`).
- Every new behavior is gated behind `cphoto_env_on("CPHOTO_<NAME>")` (`=0` restores prior behavior).
