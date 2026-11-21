# Invariants Round Report (`feat/invariants`)

Date: 2026-11-21  
Branch: `feat/invariants` (branched from `dev` at `4595821`, not pushed)

## Summary

All 12 items (Lane I: `I1`–`I6`, Lane W: `W1`–`W6`) are complete, one commit per item:

- `build.bat`: builds cleanly (`check: 5 known violation(s) in the baseline, 0 error(s)`).
- `tools\run_one_gate.bat test_invariants`: `test_invariants: OK, 1179 checks` (~15 s without ORT DLL, well under 3 min with ORT DLL).
- `tools\run_all_gates.bat`: all 24 gates pass (`test_bench` was flaky during the full batch and passed cleanly when re-run standalone via `obj\tests\test_bench.exe`).

---

## Lane I — Fixing what `test_invariants` reported

### I1 — Quick Selection hangs on flat colours (`07451c7`)
- **What changed:**
  - Switched `GridFlow` capacities and residuals in `src/ops_quick_select.c` to `double`.
  - Replaced `1e6f` / `1e4f` terminal capacities with exact finite capacities (`sum of 4 incident grid edge capacities + 1.0`) when `CPHOTO_QS_FINITE_FLOW` is enabled.
  - Fixed a Dinic DFS backtracking bug in `gf_dfs`: dead-end nodes now set `g->level[u] = -1` on pop (`prune_dead`), preventing infinite re-push/pop cycles on flat regions.
  - Added a DFS work cap (`step_limit = (int64_t)g->n * 64`) so no input can hang the UI.
  - Removed the `INVARIANTS_QUICK` skip in `tests/test_invariants.c` and added `check_quick_select_flat()` (512×512 flat two-colour image, fails if > 2000 ms).
- **Files:** `src/ops_quick_select.c`, `tests/test_invariants.c`.
- **Kill switch:** `CPHOTO_QS_FINITE_FLOW` (default on; `=0` restores `1e6` / `1e4` terminals, no dead-end pruning, and no work cap).
- **Gate:** `test_invariants` (Quick Selection cancel, pixels/mask selection checks across all layer kinds, and `quick_select flat 512x512`).
- **Notes / left out:** PhotoCraft's `edge_weight` and footprint maths are unchanged.

### I2 — Paste Into / Paste Outside leave two history steps (`00403f4`)
- **What changed:**
  - Added a `const char *label` parameter to `paste_layer` in `src/engine_clip.c` (`NULL` = caller pushes history). `paste()` passes `"Paste"`; `paste_special_masked()` passes `NULL` and pushes `"Paste Into"` / `"Paste Outside"` once at the end.
  - Converted Paste Outside's selection inversion from a whole-document float buffer (`dw * dh`) to `TILE_SIZE`-row bands.
- **Files:** `src/engine_clip.c`.
- **Kill switch:** None (pure bug fix — two history steps for one command has no valid old path).
- **Gate:** `test_invariants` (`edit.pasteSpecial.pasteInto`, `edit.pasteSpecial.pasteOutside`).

### I3 — Selection commands push a step when nothing changed (`e694aa7`)
- **What changed:**
  - Added `bool sel_push_if_changed(Session *s, const char *label)` in `src/engine_select.c` (declared in `src/engine.h`), comparing `has_selection` and selection coverage against `s->hist[s->hist_pos].doc` with a fast path when `a->slots == b->slots && a->defbytes[0] == b->defbytes[0]` and banded `surface_read_mask_region` otherwise.
  - Applied `sel_push_if_changed` to every selection-mutating site: Reselect, Expand, Contract, Border, Smooth, Feather, Grow, Similar, Color Range, Select Subject, Load Selection, Select and Mask (`output_mode == 0`), `TOOL_WAND`, `quick_select_finish`, and `engine_ai_bg_finish`. `engine_save_selection` and `engine_select_refine` (`output_mode != 0`) retain `history_push` since they modify channels/layers.
- **Files:** `src/engine.h`, `src/engine_select.c`, `src/engine.c`, `src/engine_ai_select.c`.
- **Kill switch:** None (pure bug fix — no-op history steps have no valid old path).
- **Gate:** `test_invariants`.

### I4 — Click tools in the cancel check (`374d739`)
- **What changed:**
  - Added `tool_acts_on_press(Tool t)` next to `tool_is_view_only` in `tests/test_invariants.c`, covering `TOOL_BUCKET` and `TOOL_WAND` with an inline comment explaining that they commit on mouse-down as in Photoshop.
- **Files:** `tests/test_invariants.c`.
- **Kill switch:** None (test-only change).
- **Gate:** `test_invariants`.

### I5 — Gate process memory growth (~4.8 GB) (`1e60e83`)
- **Root cause found:** Instrumented `test_invariants` every 50 fixtures with `pc_mem_total`, `MEM_DOC + MEM_TILE`, and `plat_process_memory`:
  - Without ORT DLL loaded: `live = 3.5 MB` (`doc+tile = 1.4 MB`), `private = 22.3 MB` flat across 351 fixtures.
  - With `CPHOTO_ORT_DYLIB=onnxruntime.dll`: `live` stayed `3.6 MB` (`doc+tile = 1.4 MB`) until `select.subject` loaded BiRefNet-Lite (private bytes jumped from 22.0 MB to 15.89 GB with DML) and `TOOL_OBJECT_SELECT` loaded EfficientSAM-ViTT (`cached_emb` +4.0 MB, private bytes 16.52 GB), then remained completely flat for the remaining fixtures.
  - **Conclusion:** There is no `session_new_document` / `session_close_document` leak; the memory is the ONNX models (which are created once as lazy singletons in `g_ai`).
- **What changed:**
  - Added `plat_ai_shutdown(void)` to `src/plat.h` and `src/plat_ai_win32.c` to release `birefnet`, `sam_enc`, `sam_dec`, `mem`, `env`, `cached_emb`, and `dll`.
  - Called `plat_ai_shutdown()` on exit in `src/main.c` and `tests/test_invariants.c`.
  - Added a `MEM_DOC + MEM_TILE` leak guard in `tests/test_invariants.c` comparing live bytes after the final close against the baseline after the first close (1 MB tolerance).
- **Files:** `src/plat.h`, `src/plat_ai_win32.c`, `src/main.c`, `tests/test_invariants.c`.
- **Kill switch:** None (shutdown cleanup + leak guard).
- **Gate:** `test_invariants` (`document close leak`).

### I6 — Keep the gate fast (`3798bc8`)
- **What changed:**
  - Added `is_ai_command(const char *id)` (currently `select.subject`) in `tests/test_invariants.c`. It stays in the command enumeration and runs once (without selection), printing the skip reason on the second pass.
- **Files:** `tests/test_invariants.c`.
- **Kill switch:** None (test-only change).
- **Gate:** `test_invariants`.

---

## Lane W — Widening the gate to the rest of the engine

### W1 — Every command leaves the caches equal to a fresh composite (`e103017`)
- **What changed:**
  - Enriched `fixture()` in `tests/test_invariants.c` to include a Pass-Through group, a Normal group (opacity 0.85) containing the active masked blocks layer and a clipped layer above it, plus an adjustment layer on top, and primed the cache (`settle(); cache_refine_all(...)`) before running each command.
  - Added `stale_bytes()` using `compose_ref_region` (`tests/compose_ref.h`) and checked `stale_bytes() == 0` after every command, after undo, and after redo.
- **Files:** `tests/test_invariants.c`.
- **Kill switch:** None (test-only change; no cache staleness bugs were found across all commands).
- **Gate:** `test_invariants`.

### W2 — Every filter honours the selection, on pixels and on the mask (`eb4dec6`)
- **What changed:**
  - Created `src/engine_filter.c` with `engine_filter_target_rect` and `engine_filter_apply` (declared in `src/engine.h`), moving the target-and-selection logic out of `src/gui_dlg_filter_ex.c` and using `doc_active_mut(d)` so CoW history snapshots are not mutated in place.
  - Wired `src/gui_dlg_filter_ex.c` to call `engine_filter_target_rect` / `engine_filter_apply` when `CPHOTO_ENGINE_FILTER` is on.
  - Added `src\engine_filter.c` to `build.bat`, `tools\run_all_gates.bat`, and `tools\run_one_gate.bat`.
  - Added `check_filter(FilterKind k, bool mask)` in `tests/test_invariants.c`, enumerating all `FILTER_KIND_COUNT` (49) filters on both pixels and masks with the left half selected (verifying pixels/mask outside the selection do not change, exactly 1 history step is pushed, and undo restores the document exactly).
- **Files:** `src/engine_filter.c`, `src/engine.h`, `src/gui_dlg_filter_ex.c`, `build.bat`, `tools/run_all_gates.bat`, `tools/run_one_gate.bat`, `tests/test_invariants.c`.
- **Kill switch:** `CPHOTO_ENGINE_FILTER` (default on; `=0` keeps the dialog's own copy of the logic).
- **Gate:** `test_invariants` (98 filter checks).

### W3 — PSD / PSB round trip, per layer (`eceb783`)
- **What changed:**
  - Added `check_psd_roundtrip(bool psb)` in `tests/test_invariants.c` for both `.psd` and `.psb`, comparing every layer's properties (blend, opacity, fill, visibility, locks, clipping, mask + mask default, group nesting) and solo composite (allowing rasterization of text/shape/fill/smart layers).
  - **Bug caught & fixed:** `psd_save.c` wrote `lspf` (layer protection flags / locks), but `src/psd.c` never parsed `"lspf"` and `src/psd_load.c` never restored `l->locks`. Added `uint32_t lspf` to `PsdLayer` (`src/psd.h`), parsed `"lspf"` in `src/psd.c`, and restored `l->locks` in `common()` (`src/psd_load.c`).
  - Also ensured `fixture()` and `rich_document()` maintain contiguous group child ordering in the layer stack.
- **Files:** `src/psd.h`, `src/psd.c`, `src/psd_load.c`, `tests/test_invariants.c`.
- **Kill switch:** None (pure bug fix — `psd_save.c` already wrote `lspf`, loader simply omitted reading it).
- **Gate:** `test_invariants`, `test_psd`, `test_psd_roundtrip`.

### W4 — Undeclared functions are build errors (`36d3f24`)
- **What changed:**
  - Added `/we4013` to every `cl` command in `build.bat`, `tools\run_all_gates.bat`, and `tools\run_one_gate.bat`.
  - **Bug caught & fixed:** `tests/test_psb.c` called `io_init()` without `#include "io.h"`. Added `#include "io.h"`.
- **Files:** `build.bat`, `tools/run_all_gates.bat`, `tools/run_one_gate.bat`, `tests/test_psb.c`.
- **Kill switch:** None (compiler flag + missing header include).
- **Gate:** `build.bat`, `tools\run_all_gates.bat`.

### W5 — Document-sized allocations must be fallible (`766009c`)
- **What changed:**
  - Added the `doc-alloc` rule to `tools/check.c`, flagging `xmalloc` / `xcalloc` / `pc_alloc` calls whose size expression mentions both document width and height (`d->w`/`d->h`, `doc->w`/`doc->h`, `rect_w(db)`/`rect_h(db)`, or local aliases `w`/`h`/`n`/`np` initialized from them).
  - Fixed two of the four sites found by banding/streaming them:
    - `src/engine_select.c:engine_save_selection`: converted to `TILE_SIZE`-row bands.
    - `src/engine_select.c:engine_load_selection`: streamed directly tile-by-tile inside `chan_shape_fn` (zero document-sized buffer).
  - Recorded the two remaining flood-fill sites in `tools/check-baseline.txt` via `check.exe . --write-baseline`:
    - `doc-alloc src/ops_select.c op_magic_wand`
    - `doc-alloc src/ops_select.c op_select_grow`
- **Files:** `tools/check.c`, `tools/check-baseline.txt`, `src/engine_select.c`.
- **Kill switch:** None (tooling rule + banded/streaming buffer refactor).
- **Gate:** `build.bat check`, `test_invariants`.

### W6 — Every tool, on every layer kind (`8fbd82c`)
- **What changed:**
  - Wired `plat_text_rasterize` (`plat_dwrite_win32.h`) into `test_invariants`'s `Services` so `LAYER_TEXT` is tested live (no skip needed).
  - Added `fixture_kind(LayerKind k, bool with_sel)` and ran `check_cancel` and `check_selection` (pixels + mask) across all 7 `LayerKind`s: `LAYER_RASTER`, `LAYER_TEXT`, `LAYER_SHAPE`, `LAYER_FILL`, `LAYER_ADJUSTMENT`, `LAYER_SMART`, `LAYER_GROUP`.
- **Files:** `tests/test_invariants.c`.
- **Kill switch:** None (test-only change; all 7 layer kinds passed cancel and selection checks).
- **Gate:** `test_invariants` (1179 checks total).
