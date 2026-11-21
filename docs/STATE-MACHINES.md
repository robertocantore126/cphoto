# Implicit state machines in cphoto

Inventory written 2026-11-21. These are states the app is in that no enum names: they live
as booleans, `-1` sentinels, ids compared for equality, or file-static globals, and each one's
transitions are spread over several files. Each entry lists where the state is, its real states,
what ends it, and the invariant nobody checks.

The bug that started this audit is class A: the canvas hid the OS cursor and took clicks under
overlays it did not know existed.

---

## A. Pointer ownership: who is under the mouse

There are seven overlay systems, each with its own open flag and close rules:

| Overlay | State | Opens | Closes |
|---|---|---|---|
| Dialog | `App.dialog` (int, `DLG_*`), `dlg_readonly` | menu/command | OK/Cancel/Esc, per dialog |
| ui popup (dropdowns, context menu) | `Ui.popup.kind/owner` (ui.c) | `ui_open_popup` | pick, outside press, Esc |
| Context menu payload | `gui_ctx_menu.c g_ctx_mode/g_ctx_n` | right-click | rides on the ui popup; reset in `app_context_menu_poll` |
| Menu bar | `gui_menu.c g_open`, `g_sel[]`, `g_aim_*` | click / F10 | pick, outside press, Esc |
| Options-bar popovers | `gui_opts_paint.c g_brush_pop`, `gui_opts_fill.c g_grad_pop` | pill click | outside press, Esc, tool change |
| Toolbox flyout | `gui_tools.c g_flyout`, `g_hold_slot`, `App.ui_hold` | right-click, 400 ms hold, drag off | pick, outside press/release |
| Layer Style gradient popover | `app_fx.c g_fx_grad_open` | inside the Layer Style dialog | — (dialog already owns the pointer) |
| Find text | `app_search.c g_search.open` | Ctrl+F | Esc |

**Invariant:** the canvas takes the pointer only when none of them covers it.

**Status (fixed 2026-11-21):** `app_canvas_hover(a, x, y)` (app.c) is now the one question asked
by the brush outline (`app_canvas.c brush_cursor`), the OS cursor choice, the wheel, canvas
presses (`app_canvas_wants`). Before, each caller checked a different subset,
so the popovers and the flyout were invisible to all of them: the brush outline hid the system
cursor over them, and a click on a preset or a flyout row painted a dab on the canvas underneath.
The flyout is drawn by the chrome pass, which was skipped while the mouse was over the canvas,
so the canvas repainted over it. It now counts in `need_chrome` / `chrome_overlay_prev`.

**Status (R2 done, branch `dev`):** the overlays are one table, `OVERLAYS[]` in `src/app_state.c`.
Each row has a name, `open(a)`, `at(a, x, y)` (NULL = modal, owns the whole window) and whether
it is drawn over the chrome. `app_canvas_hover`, `need_chrome` and `chrome_overlay_prev` all read
that table, so **a new overlay is one row there.** The Find box joined it: before, its `<` `>` `x`
buttons could never be clicked because the canvas took the press and `app_search_press`
swallowed it. Esc is still handled by each overlay itself, because the order of those handlers
is part of the behaviour.

## B. Canvas gesture: what a press-drag on the canvas is doing

| Field | Where | Meaning |
|---|---|---|
| `App.gesture` (`CanvasGesture`: NONE, TOOL, PAN, ROTATE, ZOOM) | app.c only | the canvas owns the capture, and for what. Replaced `canvas_drag`, `hand_drag`, `zoom_drag`, `rot_drag` (R3) |
| `App.space`, `scrubby_zoom`, `zoom_moved` | app.c | Space held; Zoom tool drag vs click |
| `App.nav_drag` | Navigator panel | panning from the panel |
| `App.alt_eyedropper`, `alt_prev_tool` | app.c, main.c | temporary eyedropper while Alt is held |
| `App.pen_active`, `pen_eraser_active`, `pen_prev_tool`; `main.c g_pen_ui` | main.c | pen contact, eraser end swaps the tool, pen started on UI |
| `main.c g_own_release` + `Ui.active` | main.c | our own ReleaseCapture vs capture lost |
| `Session.dragging`, `drag_tool`, `drag_op` | engine.c | a tool stroke/drag in progress |
| `Session.poly_active` | engine.c | polygonal lasso waiting for close (a gesture spanning several presses) |
| `g_tf.dragging`, `drag_hit` | app_transform.c | dragging a transform handle |
| crop `drag` (`CropDragKind`) | app_crop.c | the only gesture with an enum |
| type `dragging_sel` | app_type.h | text selection drag |

**Invariant:** at most one gesture is live. Since R3 the App-level ones are one enum, so the
compiler enforces it; it is written only in `app_canvas_press`, `app_canvas_release` and
`app_canvas_gesture_end` (the old flag was written at 12 sites in 4 files). The engine-level and
mode-level drags below it (`Session.dragging`, `g_tf.dragging`, crop `drag`, type
`dragging_sel`) only happen inside a TOOL gesture. The 2026-11-20 "tools not selectable" bug was this machine (`Ui.active` cleared by
WM_CAPTURECHANGED during our own release).

## C. Edit sessions: modes that sit over the document until committed

| Mode | State | Ends on |
|---|---|---|
| Free Transform | `app_transform.c g_tf.active`, `doc_id`, `tool_at_open` | Enter / Esc / any `app_command` / doc switch |
| Transform chain (auto-commit) | `engine_transform.c TfChain.resumed`, `serial` | any history step (`serial` mismatch) |
| Background transform commit | `app_transform_busy()` | the worker finishing; input waits on it |
| Crop | `app_crop.c` `active`, `dismissed_doc_id`, `straighten_armed` | Enter / Esc / doc switch |
| Type editing | `app_type.h TypeEdit.editing`, `created_new`, `doc_id`, `typing_run`, `pending_hi` | `type_check_alive` (tool/doc/layer changed), click away, Esc |
| Mask editing | `Session.mask_edit` + `active_channel` (-2) | clicking the layer thumbnail, deleting the mask |
| Smart filter editing | `App.f_smart_editing`, `f_smart_prev_active/idx` | the filter dialog closing |
| Layer Style | `App.dialog` + `fx_saved*` snapshot + `fx_preview` | OK keeps, Cancel restores the snapshot |
| Filter preview | `f_preview`, `f_snap_active/buf/mask` | the dialog closing |
| Colour picker round trip | `dlg_color_ptr`, `dlg_color_return`, `dlg_color_dirty` | OK/Cancel returns to `dlg_color_return` |
| Fade | `Session.fade_eligible`, `fade_layer_id`; `engine.c g_fade_arm` | the next edit |
| Move set | `Session.move_group`, `move_idx/move_n` | tool up |
| Layer multi-select | `Document.multi_owner` == active layer id | any code that changes `d->active` (ownership by id equality) |

**Invariant:** each modal edit (transform, crop, type) ends when its document, layer or tool goes
away.

**Status (R4 done):** `app_edit_mode(a)` names the live one (`EditMode`). It is derived from each
mode's own state, never stored, so there is no copy to drift. `app_edit_sync(a)` runs once per
frame and lets every mode check itself. Type editing joined it: before, it checked only on its
next key or click, so after a tool switch or a closed document it stayed live, with its caret
timer running, until then. It now commits or drops on the next frame. The other modes in the
table are dialog-scoped or single-gesture and need no slot.

## D. Background lifecycles

| Lifecycle | State |
|---|---|
| Long job with progress | `App.job_active`, `job_cancel_req`, `job_progress`, `job_label` |
| Async compose | `compose_async.c` `active`; correctness relies on `cache_async_wait` at every entry point |
| Thumbnails | `App.thumbs_pending` (keeps the 120 ms timer alive) |
| Spill/scratch | `SpillStats.active/paused`, `spill.c g_backoff_ms`, `g_thread` |
| Frame pump | `App.ants_timer`: `app_tick` runs only while it is on, so any background work that needs ticks must keep it on (selection, drag, thumbs, ui_hold) |

**Invariant:** something keeps frames coming while any background result is pending.

**Status (R5 done):** `app_wants_ticks(a)` in app_state.c is that list. main.c's timer only asks it,
so work that waits on a tick adds one term there.

## E. Frame/redraw validity

`App.dirty_chrome`, `chrome_valid`, `chrome_overlay_prev`, `chrome_w/h/theme/tool/serial/doc_id/zoom`
and the ~25-term `need_chrome` expression in `app_frame` (app.c). Also `ants_valid`,
`gui_panel_layers.c g_vis_valid`, `view_fitted`, and `app_canvas.c g_hide_cursor`, which is latched
from the last frame and read by WM_SETCURSOR before the next one. A missing term here shows up
as UI that is not drawn, as the flyout was.

## F. Lazy-init flags (fine as they are)

`g_rec_loaded`, `g_pr_loaded`, `g_sc_loaded`, `g_inited` (gradient presets), `g_blend_ready`,
`g_ht_init`. They have two states and one transition, so they need no change.

## Removed

`App.menu_open` was declared and never read or written; the real state is `gui_menu.c g_open`.
Deleted 2026-11-21 so nobody sets it expecting an effect.

---

## Where the state is now (branch `dev`)

| Question | Answer in | Notes |
|---|---|---|
| Does the canvas own the pointer at (x, y)? | `app_canvas_hover` | R1 (on main) |
| Which overlay is open, or under (x, y)? | `app_overlay_open`, `app_overlay_at`, `OVERLAYS[]` | R2: add a row for a new overlay |
| What is the press on the canvas doing? | `App.gesture`, `app_gesture_name` | R3 |
| Which modal edit is live? | `app_edit_mode`, `app_edit_sync` | R4 |
| Does anything need ticks? | `app_wants_ticks` | R5 |
| All of the above, as one line | `app_state_describe`, shown in the F12 HUD | for screenshots, traces and agents |

Not done, on purpose: a shared Esc chain (handler order is part of the behaviour) and a debug
assertion that an engine drag only happens inside a TOOL gesture (cheap; add it if a bug shows up
there). Gates link only the engine, so none of this is covered by a gate. Each change has to be
checked in the running app.
