# cphoto — poster round: report (branch `feat/poster-round`)

Started from `685a56d` (main). Work is on branch `feat/poster-round`, not pushed, not merged.
Build (`build.bat`, which runs the rule check) is green at every commit below, with no new
warnings. `test_menu_coverage` was run after M0 and after M1.3/1.4: dead rows went
368 → 361 → 353.

Only the build and the menu-coverage gate were run. No other gate, no benchmark, and the
interface was not opened: the behaviour of the new menu entries, the hidden bars and the
screen modes is **not** verified on screen.

---

## M0 — Housekeeping

**0.1 Gate runner source list** — `cecbd7b`
- New `tools/sources.bat` holds the `set ENGINE=` / `set PLAT=` lists, moved out of
  `build.bat`. `build.bat test`, `tools/run_one_gate.bat` and `tools/run_all_gates.bat`
  call it, so the runners no longer carry their own copy.
- The runners' copies were missing `filters_vkei.c`, the `filters_gallery_*.c` files,
  `paint_erasers.c`, `ops_crop_warp.c` and `engine_persp_crop.c`; `run_one_gate.bat` could
  not build any gate. It builds now (proved by running `test_menu_coverage`).
- No PhotoCraft port: build tooling only.

**0.2 Smart Object menu rows** — `0b8e88a`
- `layer.smartObjects.editContents`, `.updateModifiedContent` and
  `.updateAllModifiedContent` were handled in `app_smart_command` but unknown to `cmd_live`,
  so the rows were greyed. All three are in `APP_COMMANDS[]` (`src/gui_live.c`) now.
- The two "update" rows go through the existing `app_smart_poll(a, true)` force branch, which
  re-reads an edited contents file at once. No new switch.

**0.3 Panel aliases and the two bars** — `d46a844`
- `type.panels.character` → `window.character`, `type.panels.paragraph` → `window.paragraph`
  through `CMD_ALIASES`. The other three Type > Panels rows (Glyphs, Character Styles,
  Paragraph Styles) have no panel in cphoto and stay dead.
- `window.panel.options` and `window.panel.tools` were dead rows. `App` had no flag for the
  two bars: added `show_options` and `show_toolbox` (both on), `gui_dock_command` toggles
  them, the rows carry a tick in `gui_menu.c`, and `app_frame` gives a hidden bar an empty
  rect so the canvas takes the space and the bar neither draws nor takes a press.
- `tools/menu-dead-baseline.txt`: 368 → 361.

## M1.3 / M1.4 — View commands and screen modes (part of M1)

Commit: **View: 200 %, Fit Layers, pixel grid, Extras and screen modes**
- `view.twoHundredPercent`: zoom 200 % about the canvas centre.
- `view.fitLayersOnScreen`: the selected layers' content bounds (`surface_content_bounds`
  plus the layer offset) fill the canvas. Group layers are skipped: their bounds need
  `compose_group_bounds` and the union would be wrong for an empty group.
- `view.show.pixelGrid` (new flag, on): the grid that `app_canvas.c` already drew now needs
  the flag and 800 % zoom, as Photoshop. It used to appear at 500 % with no way to turn it off.
- `view.show.selectionEdges` (new flag, on): hides the marching ants, keeps the selection.
- `view.extras` (Ctrl+H): hides the ants and the pixel grid in one step, and the guide and
  grid drawing reads it too.
- `view.screenMode.standard / fullScreenWithMenuBar / fullScreen`: `App.screen_mode`; F cycles
  the three as in Photoshop and Esc returns to Standard. Full Screen With Menu Bar hides the
  toolbox, options bar, dock and status bar; Full Screen also hides the menu bar.
- No PhotoCraft port: this is cphoto's own view code.

### Left dead in M1, and why

- **1.1 Guide commands** (`view.newGuide`, `newGuideLayout`, `newGuidesFromShape`,
  `lockGuides`, `clearCanvasGuides`, `clearSelectedGuides`, `editSelectedGuides`).
  Guides in `src/app_guides.c` are one global array of 32 items, not document data, and
  `.pcc` has no field for them. Guide dialogs, a selected guide, a lock flag and a
  `PCCDOC20` block are one piece of work and were too large for this pass. Doing only the
  dialog would leave guides that vanish on reload — a live row that does not work, which
  the brief forbids. This is the next item to do, and it is the poster grid.
- **1.2 Smart Guides and Snap to Layers**: needs the Move drag to collect candidate edges at
  `move_down` and a new canvas overlay; not started.
- **1.3 `view.flipHorizontal`**: a display-only flip has to reach every mapping
  (`app_to_scr_x/y`, `app_scr_to_doc`, ants, overlays, brush cursor, proxy and GPU present
  paths). Half of it would put the pointer in the wrong place, so it stays dead.
- **1.3 `view.show.layerEdges`**: cphoto draws no layer edges today; a new overlay is needed.
- M2, M3, M4, M5: not started.

## Switches and data

- No new environment switch: every new id is a purely new command, so none is needed.
- No `.pcc` change: the format is still `PCCDOC19`. Nothing of this round is saved in a document.

## Open questions / unsure

- `view.screenMode.fullScreen` cannot reach the operating system's own full-screen state
  (the window keeps its frame); it only hides the bars, as the brief describes. If it should
  also drop the title bar, that is `main.c` window-style work.
- F is now the screen-mode key. No tool in `gui_tools.c` uses F, but if one is added later it
  will win only after `app_extra_key`, which takes F first.
- `app_guides_checked` now takes `App *` (it reports the new view flags). Any caller outside
  the tree is out of date.
