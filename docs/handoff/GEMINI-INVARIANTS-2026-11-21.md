# cphoto — invariants round (for Gemini): fix what the new gate found, then widen the gate

2026-11-21 · written by Claude. The base is `dev` at `3aa9059` (or later).

## Start here

**Branch:** create `feat/invariants` from `dev`. Do not touch `main`. Do not push.

**Build:** `cmd /c "C:\Users\39389\Documents\XuanZhi9\cphoto\build.bat"`. It runs `tools\check.exe`
first, then compiles `cphoto.exe`. If `cphoto.exe` is running, rename it to `cphoto.old.HHMMSS.exe`
first, or the link fails with LNK1104.

**One gate:** `tools\run_one_gate.bat test_invariants`. **All gates:** `tools\run_all_gates.bat`
(log in `obj\gates_all.log`). `test_bench` counts allocations and is flaky under load: if it fails
there, run `obj\tests\test_bench.exe` alone before believing it.

### What happened today (context you need)

The 16 findings of DeepSeek's review were all real and are fixed (`5a9c4dd`). The fixes include:
- a double free in `fx_pats_give`;
- `.pcc` 16, which stores a mask's default;
- mask painting that ignored the selection;
- Opacity and Fill pushing history steps with no change;
- whole-document float buffers that killed the process.

Then a trace of a 7900-layer document led to `0a7823f` and `8512d65`:
- Normal groups were drawn from stale cached tiles while dragged.
- The split cache was evicted by group tiles.
- Releases recomposed the same picture.
- First frames are now previewed coarser.
- `doc_find_layer_by_id` is now O(1).

All of these bugs share one shape. **A rule that holds across many places was kept in the one place
being written.** Examples:
- "every setter pushes history only on a real change";
- "every tool honours the selection on pixels *and* on masks";
- "every serializer carries every field";
- "every cache is invalidated by every mutation, in every mode".

The gate `tests/test_invariants.c` checks rules like these by **enumerating the engine's own tables**
(`COMMANDS`, `EXTRA_COMMANDS`, `Tool`). A command or tool added later is then covered without anyone
remembering it. Read that file first: this whole round is about it.

## Rules for this round

1. **This round's work *is* tests plus the fixes they demand.** Do run `test_invariants` and the gates
   named in an item. Do not run benchmarks or timing probes: Claude measures afterwards.
2. `build.bat` must compile, and `tools\check.exe` must report 0 errors:
   - 800 lines per file, 120 per function;
   - no raw `malloc`/`free` in `src/`; use `xmalloc`/`xfree`, and `xmalloc_try` for buffers sized by
     the document.

   If a file goes over 800 lines, move a whole function to a sibling file. Do not squeeze comments.
3. **Every behaviour change gets a `CPHOTO_*` kill switch**, read with `cphoto_env_on`: on by
   default, `=0` restores the old path. Pure bug fixes that cannot have an "old path" need none; say
   which in the report.
4. **One commit per item**, with the item id in the message. Commit as the repo's configured identity
   (never add an e-mail of your own). End each message with
   `Co-Authored-By: Gemini <noreply@google.com>`.
5. **An exception in a gate needs a reason in a comment** next to it. "It fails" is not a reason.
6. **At the end, a report** in `docs/handoff/REPORT-INVARIANTS.md`. Per item, say:
   - what changed, and which files;
   - which gate checks it;
   - what you left out or were unsure about.

### Mistakes from today not to repeat

Each one was a real bug, or a fix proposed for one that would have been wrong.

- **Compare with the right baseline.** For "push history only if the value changed", the baseline is
  **the current history state**, not the value before the call. A slider drag applies values with
  `commit=false`, so at release "before == after" and a naive check drops the step. See
  `hist_layer()` in `src/engine.c`.
- **A function that takes ownership takes it on failure too.** `doc_pattern_add` frees its buffer
  when it refuses it. Read the callee before freeing after a failed call.
- **A mode that suspends invalidation must say what it suspends.**
  - During an edit, `cache_invalidate` keeps `TREE_TILE_FULL` tiles. A group tile cached before a
    drag was drawn for the whole drag and after it.
  - `cache_edit_mark_groups` (`src/compose_tree.c`) is the fix. Anything you add that caches per
    group must respect `edit_touches_group`.
- **One shared LRU budget lets cheap entries evict essential ones.** That is why
  `t_split_fill` exists in `src/compose.c`.
- **Floats lose small subtractions from large values.** `1e6f - 1e-3f == 1e6f`. That is item I1.
- **Never let a function go undeclared.** With an implicit declaration a returned pointer is
  truncated to `int` and crashes later. Today `io_open` in a test nearly did this; include `io.h`.
- **Selection and canvas units:** a radius in document pixels applied to a proxy must be scaled
  (Select and Mask preview, fixed today).

---

## Lane I — fix what `test_invariants` reports today

Today it prints 9 FAIL lines (319 checks). After this lane it must print `OK`.

### I1 — Quick Selection hangs on flat colours (severity: high)

`TOOL_QUICK_SELECT` on an image of flat colour blocks never returns: the gate had to skip it (look
for `INVARIANTS_QUICK` in the test). Illustrations are flat colour, so this hits real users.

- **Where:** `src/ops_quick_select.c`, `gf_solve` (around line 152) and the terminal set-up in
  `op_quick_select` (`t_fg = 1e6f` for seed cells, `t_bg = 1e4f` on the border).
- **Why:** the Dinic loop `while (t_fg[i] > 1e-6f)` subtracts small path flows from `1e6f`. At that
  magnitude a float's step is about 0.06, so `t_fg -= tr` does nothing and termination depends only
  on edges saturating. On flat colour, thousands of equal-capacity edges make that practically
  endless.
- **Fix:**
  - Make terminal capacities finite and meaningful: a seed's source capacity only needs to exceed
    the sum of its four edge capacities (for example that sum + 1), and the same for the border sink.
  - Keep the residuals in `double`.
  - Add a work cap (total DFS steps proportional to `n`) that stops early and keeps the cut found so
    far, so no input can hang the UI.

  Keep PhotoCraft's edge weights (`edge_weight`) and footprint maths as they are. The result on
  photos must not change visibly.
- **Kill switch:** `CPHOTO_QS_FINITE_FLOW`.
- **Gate:** remove the `INVARIANTS_QUICK` skip in `tests/test_invariants.c`. Quick Selection must then
  pass the cancel and selection checks like the other tools. Also add to `test_invariants` a timed
  call of `op_quick_select` on a 512×512 flat two-colour image; fail if it takes more than 2 s.

### I2 — Paste Into / Paste Outside leave two history steps

- **Where:** `src/engine_clip.c`, `paste_special_masked` (around line 155). It calls `paste_layer`,
  which already pushes "Paste" (line ~116), then pushes "Paste Into" / "Paste Outside".
- **Fix:** one step named "Paste Into" / "Paste Outside". Either give `paste_layer` a `label`
  parameter (NULL = do not push), or call `history_amend(s)` (it exists, `src/engine.c`) and fix
  the label. Prefer the parameter: it makes the transaction explicit.
- **Also:** Paste Outside inverts the selection through a whole-document float buffer (`dw * dh`
  floats). Do it in bands of `TILE_SIZE` rows as `sel_invert` now does (`src/ops.c`).
- **Gate:** `test_invariants` (already catches it).

### I3 — selection commands push a step when nothing changed

`select.grow`, `select.similar` and `select.colorRange` were caught. The pattern is the same in every
function of `src/engine_select.c` that ends in `history_push` (Reselect, Expand, Contract, Border,
Smooth, Feather, Grow, Similar, Color Range, Select Subject, Load Selection, Select and Mask). The
Magic Wand and Quick Selection tools in `src/engine.c` do it too.

- **Fix:**
  - Add one helper, for example `bool sel_push_if_changed(Session *s, const char *label)`. It compares
    `has_selection` and the selection's coverage with `s->hist[s->hist_pos].doc`. Use banded
    `surface_read_mask_region`, and a fast path when the two surfaces share their slot table.
  - Push only when they differ.
  - Use it at every one of those sites, not only the three that failed. Saving a selection to a
    channel (`Save Selection`) does change the document, so it keeps its push.
- **Gate:** `test_invariants`.

### I4 — click tools in the cancel check

Paint Bucket and Magic Wand act on mouse-down, as in Photoshop, so a "cancel" after the press cannot
undo them. This is not a bug.

- **Fix (in the test only):** in `check_cancel`, skip tools that act on the press. Do not hard-code a
  list in a way that silently grows. Add a small predicate next to `tool_is_view_only`, with the
  reason in a comment, and make it cover only `TOOL_BUCKET` and `TOOL_WAND`. If you find another tool
  that acts on the press, add it there with its reason.

### I5 — the gate process reaches ~4.8 GB

While `test_invariants` ran, its working set grew to ~4.8 GB. There are two candidates:
- the ONNX model behind `select.subject` (6.2 s to run, loaded once);
- a leak per `session_new_document` / `session_close_document` cycle (the fixture makes one per
  command, about 300).

Find out which:
1. Print `pc_mem_total` live bytes and the process private bytes every 50 fixtures.
2. If it is a leak, fix it in the engine and add a check to the gate: live `MEM_DOC + MEM_TILE` after
   the last close must be back near the value after the first.
3. If it is the model, make sure it is created once and released by the engine's shutdown path. Say
   so in the report.

### I6 — keep the gate fast

The gate must finish in under 3 minutes on this PC. `select.subject` (AI) costs 6 s per run and runs
twice:
- Keep AI commands in the enumeration, but run each of them once (only without a selection), and
  print why next to the skip.
- Do not drop any other command.

---

## Lane W — widen the gate to the rest of the engine

Same principle: enumerate from the code's own tables or lists, never from a list in the test that
someone must remember to extend.

### W1 — every command leaves the caches equal to a fresh composite

After each command in `check_command`, the cached composite must equal a composite built from
scratch, byte for byte. Build it the way `tests/test_compose_diff.c` `stale_bytes()` does:
1. `settle()`;
2. `cache_refine_all`;
3. compare `g_s.cache.lvl[0]` with `compose_ref_region` from `tests/compose_ref.h`.

Do the same after its undo and redo. This generalises `test_compose_diff`, which covers only drags
and a fixed list of steps, to every command. Use a fixture with a Normal group, a pass-through group
and a clipped layer, because group caches are where staleness hid today.

### W2 — every filter honours the selection, on pixels and on the mask

- Find how filters are reached from the engine. Menu filters are applied in
  `src/gui_dlg_filter_ex.c` (`apply_ex_on_target`), which the gates do not link. The engine-side
  smart filter path is `src/engine_smart.c` (`filter_ex_apply`).
- Move the target-and-selection logic of `apply_ex_on_target` into an engine function, for example
  `engine_filter_apply(Session *, const FilterExParams *, char *err)` in a new `src/engine_filter.c`.
  Have the dialog call it, and test it.
- **Enumerate every `FilterKind`** (`filter_ex_defaults` gives each one parameters). For each filter,
  with the left half selected, check:
  - nothing outside the selection changes, on the layer's pixels and, with `mask_edit`, on its mask;
  - applying pushes exactly one step;
  - undo restores the document exactly.
- **Kill switch:** `CPHOTO_ENGINE_FILTER` (off = the dialog keeps its own copy of the logic).

### W3 — PSD round trip, per layer

`check_pcc_roundtrip` shows each layer alone before and after a `.pcc` save. Do the same for `.psd`
and `.psb` (`psd_save` / `io_open`), with the same rich document.

PSD stores text, shape, fill and smart layers as pixels in cphoto. For those, compare the solo
composite only, not the kind. Everything else must read back:
- blend, opacity, fill;
- visibility, locks, clipping;
- the mask and its default;
- group nesting.

### W4 — undeclared functions are build errors

Add `/we4013` (C4013, "undefined; assuming extern returning int") to every `cl` line:
- `build.bat` (app and tests);
- `tools\run_all_gates.bat`;
- `tools\run_one_gate.bat`.

Fix whatever it then reports.

### W5 — document-sized allocations must be fallible

Add a rule `doc-alloc` to `tools/check.c`. It flags an `xmalloc` / `xcalloc` / `pc_alloc` call whose
size expression mentions both a width and a height of the document:
- `d->w` and `d->h`, `doc->w` and `doc->h`, or `rect_w(db)` and `rect_h(db)` with `db = doc_bounds`;
- a simple textual heuristic is fine.

Such buffers must use `xmalloc_try` and handle NULL, or work in bands. Run
`check.exe --write-baseline` once to record today's remaining sites, list them in the report, and
fix as many as are simple (band them).

### W6 — every tool, on every layer kind

`check_selection` and `check_cancel` run each tool on a raster layer. Run them again with the
active layer being each `LayerKind` the engine can make:
- raster;
- text, if a rasterizer is available; otherwise skip and say so;
- shape;
- fill;
- adjustment;
- smart object;
- group.

The rule is the same everywhere: a cancel leaves nothing behind, including the paint layer
`can_edit_pixels` creates above a non-raster layer (that bug was fixed today, item #8).

---

## Done means

- `tools\run_one_gate.bat test_invariants` prints `test_invariants: OK`, in under 3 minutes.
- `tools\run_all_gates.bat` shows no `GATE_FAIL` (re-run `test_bench` alone if it is the only one).
- `build.bat` compiles with `check: ... 0 error(s)`.
- `docs/handoff/REPORT-INVARIANTS.md` is written.
