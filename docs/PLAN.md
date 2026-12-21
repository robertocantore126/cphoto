# cphoto plan

The only plan in this repository. It comes from a code review of 0e744ba (2026-12-21).

## How to work on it

- Read `docs/RULES.md` first. `build.bat` must pass after every item.
- Work in the order written. One commit per item, with the item number in the message.
- Write code only. Do not write tests or benchmarks: they are done separately, after your work.
- Do not add new `CPHOTO_*` switches unless an item asks for one.
- **PSD is out of scope.** Do not work on `psd*.c`, except where an item says a shared function
  changes and the PSD code must still compile.
- Line numbers refer to 0e744ba. Find the function by name if they have moved.
- If the code does not match what an item says, stop on that item and report it. Do not guess.
- When an item is finished, delete it from this file in the same commit.
- End with a short report: what changed, where, and anything you left out.

Each item is marked **Confirmed** (reproduced by running the code), **Read** (clear from the code, not
run) or **Suspected** (check before fixing).

---

## Part A: data loss and crashes

### A1. Smart Object contents over 256 MB make the saved .pcc impossible to open — Confirmed

- **Problem:** the save reports success, then opening says "The document is damaged or truncated".
- **Cause:** contents may reach 1 GB (`SMART_RAW_MAX`, `engine_smart_contents.c:23`). `wr_v11_layer`
  (`io.c:210`) writes up to 2 GB. The reader (`io.c:265`) turns any length over 256 MB into 0 and does
  not skip the bytes, so everything after them is misread.
- **Fix:**
  1. Put one limit of 1 GB in a shared header and use it in all three places.
  2. The reader accepts lengths up to the limit. Above it, or below 0, it fails with a clear message.
  3. The writer checks every Smart Object before it writes anything, and refuses with the layer name.
  4. Allocate for the contents only after checking the length against the bytes left in the file.
- **Done when:** a file with 300 MB of contents reopens, including one saved before this fix.

### A2. Convert to Layers empties hidden layers — Confirmed

- **Problem:** convert two ungrouped layers, one hidden, to a Smart Object and then back to layers. The
  hidden one comes back empty.
- **Cause:** `layer_smart_convert_to_layers` (`engine_smart_contents.c:339`) deletes the temporary file
  right after `io_open`. Hidden layers are read from that file later.
- **Fix:** call `doc_detach_lazy(nd)` between the open and the delete, and stop with an error if a layer
  failed to load (see A3).

### A3. A layer that cannot be read becomes blank, and saving makes it permanent — Confirmed

- **Problem:** open a .pcc with a hidden layer, remove or replace the file, then save elsewhere. The save
  succeeds and the layer is empty in the new file.
- **Cause:** `pcc_lazy_decode` (`io_tiles.c:472`) ignores a failed open, read or checksum. The layer is
  then marked as loaded.
- **Fix:**
  1. Make `LayerLazy.decode` (`doc.h:293`) return `bool`. Add state 3 = failed. Update the PSD decoder's
     signature too; returning its existing result is enough.
  2. Decode into temporary surfaces and move them into the layer only on success, so a failure never
     leaves half a layer.
  3. `doc_detach_lazy` must keep the source of a failed layer.
  4. Before saving, try failed layers once more. If one still fails, refuse the save and name the layer.
     Check the document being saved; a failed layer in an old history state must not block it.
  5. Show a status message the first time a layer fails.
  6. Open the .pcc once and share that handle between its layers (reference counted), instead of
     reopening by path. Allow other programs to read, rename and delete it.
- **Watch out:** the handle must be closed before cphoto replaces that same file. `session_save_path` and
  `c_save_a_copy` already detach the document and history; A6 adds the snapshots.

### A4. Memory corruption after updating a Smart Object whose filter has a mask — Confirmed

- **Problem:** memory is used after it was freed. It follows Edit Contents, Replace Contents or a linked
  file update.
- **Cause:** `adopt_transform` (`engine_smart_contents.c:124`) copies `filters` with `memcpy`, including
  each filter's `mask` surface. Two Smart Objects then own the same tiles.
- **Fix:** write one helper that copies the filter list and calls `surface_clone` for each filter with
  `has_mask`. Use it here and in `layer_smart_mut` (`doc.c:160`). Look for other `memcpy` or struct copies
  of `filters` and use it there too.

### A5. "Don't Save", then Cancel, turns off the unsaved warning — Read

- **Problem:** with unsaved edits choose Open, "Don't Save", then cancel the file picker. The document
  stays but counts as saved, so closing the window later drops the edits without asking. New does the
  same.
- **Cause:** `gui_dlg_save_prompt` (`gui_dlg_save.c:35`) clears `modified` before the action happens.
- **Fix:** do not clear `modified` there. Pass "the user agreed to discard" to the action. The flag is
  used up by that action, and is cleared if the action is cancelled or fails. `modified` changes only
  when the document is really replaced or closed. Check all five actions in that function.

### A6. Snapshots keep reading a .pcc after it was overwritten — Read

- **Cause:** `session_save_path` (`engine.c:227`) and `c_save_a_copy` (`engine.c:1888`) detach the
  document and `hist[]`, but not `snaps[]`. A layer that exists only in a snapshot then reads old
  positions from the new file.
- **Fix:** add `session_detach_lazy(s)` that covers all three, and use it in both places.
- **Also:** `doc_detach_lazy` clones a layer shared by several history states once per state, which
  breaks the sharing. In the new function, load each shared `Layer` once and release its source in place.

### A7. Two windows can overwrite each other's Smart Object contents — Suspected

- **Cause:** `temp_contents_path` (`engine_smart_contents.c:56`) uses only the layer name and id. Ids
  restart in every process, so two windows can use the same file.
- **Fix:** add the process id and a random part to the name. Delete the file when its watch ends. At
  start, delete files in that folder older than 7 days.

### A8. Windows shutdown or sign-out drops unsaved work — Read

- **Cause:** `wndproc` in `main.c` handles `WM_CLOSE` but not `WM_QUERYENDSESSION`.
- **Fix:** when the document is modified, return FALSE and call `ShutdownBlockReasonCreate` with
  "Unsaved changes". Remove the reason after a save or close. `wndproc` is already over the function
  limit, so put the code in a helper.

### A9. A linked or edited Smart Object can miss an update — Read

- **Cause:** `m3_refresh_linked` (`engine_m3.c:484`) and `app_smart_poll` (`app_smart.c:247`) store the
  file's new time before the update. If the update fails, that version is never tried again.
- **Fix:** store the time only after success. After a failure wait 1, 2, 4 and 8 seconds between tries,
  then stop and show a message until the file changes again. Do not go back to a retry on every poll.

---

## Part B: the best speed fix

### B1. Layers inside groups lose on-demand loading — Confirmed

Opening a .pcc with 24 hidden layers of 2000 × 2000:

| On-demand loading | At top level | Inside a group |
|---|---|---|
| On (default) | 68–78 ms | 796–856 ms |
| Off | 282 ms | 320 ms |

- **Cause:** `doc_set_parent` (`doc.h:583`) calls `doc_layer_mut`, which loads all the layer's pixels to
  change its parent. Opening a file does this for every layer in a group, one by one.
- **Fix:**
  1. Add `doc_layer_meta_mut(d, index)`: the same as `doc_layer_mut` (detach the list, clone when shared,
     new `gen`, `struct_rev`, `doc_hot_mark`) but without `layer_ensure_loaded`.
  2. When it clones a layer that is not loaded, both copies share the `LayerLazy` through
     `layer_lazy_retain`. Check that loading one copy does not mark the other as loaded while its own
     surfaces are empty: `state` lives in the shared object today, so it may have to move into the layer.
     Solve this before using the function anywhere.
  3. Use it in `doc_set_parent`.
  4. Then use it where only properties change: visibility, opacity, fill, blend mode, name, colour tag,
     locks, expanded and order. Leave every other caller on `doc_layer_mut`.

### B2. On-demand layers load one at a time — Confirmed

- Loading those 24 layers later takes 740–811 ms, against about 280 ms for a normal open.
- **Fix:** using the shared handle from A3, add a function that loads many layers in one batch with the
  existing parallel tile reader. Use it for save, for detach and for showing a group. After the first
  frame, load the remaining layers in the background at low priority.

---

## Part C: smaller bugs

- **C1. Save errors do not give the cause — Read.** `io_save` (`io.c:757`) says only "Could not write the
  document.". Return the real reason: disk full, scratch failure, contents too large, or access denied.
- **C2. History memory is undercounted — Read.** `history_delta_bytes` (`engine.c`) counts pixels and
  masks only. Add Smart Object source and contents, effects, alpha channels and the selection.
- **C3. Large placed images silently lose their original — Read.** `smart_load_image`
  (`engine_smart.c:542`) keeps the original only up to 128 MB. Use the A1 limit, and show a message when
  the original is not kept.
- **C4. Scratch retry stays slow — Read.** `g_backoff_ms` (`spill.c:44`) never goes back to
  `RETRY_FIRST_MS`. Reset it after the first successful write that follows a pause.
- **C5. The scratch file can only grow — Read.** Freed areas are not joined. Join neighbouring free areas
  when one is released.
- **C6. The canvas can stay blank after a graphics driver reset — Read.** `check_present_hr`
  (`plat_present_win32.c:266`) rebuilds the device, but a failure in `ensure_size` (`:235`) does not. When
  the device was removed, send both through the same recovery.
- **C7. Values read from truncated files — Read.** Check the paths around `io.c:267` and `io.c:404`, so
  that nothing uses a value whose read failed.
- **C8. Paths that may lack an end marker — Read.** `_snwprintf` does not end the text when it is cut.
  Replace it with a small helper that always does and reports the cut. Known places: `app_files.c:19`,
  `app_smart.c:189`, `app_fx_pages.c:320`, `app_m3_cmds.c:110`, `gui_dlg_prefs.c:39`,
  `gui_dlg_shortcuts.c:43`, `gui_grad_presets.c:150`.

---

## Part D: one set of defaults

### D1. The gates do not run what users run — Read

- **Problem:** the window turns on nine switches (`app_default_switches`, `main.c:660`). The bench, MCP,
  replay and gates run without them, which is how A2, A3 and B1 went unnoticed.
- **Fix:** make those nine features on by default inside the engine. Setting the variable to 0 turns a
  feature off. Remove the list from `main.c`.
- **Expect:** `test_engine_plan` is known to differ with `CPHOTO_GRAPH` on. Report the gates that change;
  do not edit them to make them pass.

### D2. Read switches once — Confirmed cost, effect not measured

- Each `cphoto_env_*` call takes about 21 ns and a lock shared by all threads (`env_lookup`,
  `trace/alloc.c:127`). Some run on every tile operation.
- **Fix:** read all switches once at start into a plain struct of `bool`, and use its fields. Gates that
  change a variable while running need one function that reads them again.

---

## Part E: other speed work

- **E1. Compression wastes time on data that does not compress — Confirmed, 410–560 MB/s.** In
  `lz4_compress` (`lz4.c:37`), grow the step after repeated misses, as the reference LZ4 does. The format
  does not change.
- **E2. The checksum is slow — Confirmed, 535 MB/s.** Rewrite `crc32_ieee` (`lz4.c:102`) with
  slicing-by-8. The result must stay identical.
- **E3. The UI thread can be made to clean up memory — Read.** `maybe_evict` (`spill.c:232`) runs a full
  sweep on whichever thread crosses the limit. On the UI thread, wake the evictor and stop after 2 ms.
- **E4. Small edits copy large data — Read.** `layer_smart_mut` (`doc.c:160`) copies all contents, up to
  1 GB, to change one filter value. The colour profile is copied at every history step. Share both with a
  reference count.
- **E5. Removing cached composites scans the whole cache — Read.** `tree_cache_pick_victim`
  (`compose_tree.c:138`) walks the full list for every tile it removes, under the lock. Choose from the
  oldest 64 entries, and keep the protection for chunk tiles.
- **E6. Loading an image as a Smart Object uses 16 bytes per pixel extra — Read.** In `smart_load_image`
  (`engine_smart.c`), convert in bands of 256 rows.
- **E7. Background work can hold up the UI — Suspected.** `job.c:206` enters Windows background mode for
  every work item, which also lowers disk and memory priority. Use a lower thread priority instead.

---

## Part F: autosave and recovery

- There is none today. A crash loses everything since the last save. `plat_crash_handler_install` only
  writes a log.
- **Build:**
  1. When the document is modified and no gesture is active, every 5 minutes save a history snapshot as
     .pcc from a worker, into `%LOCALAPPDATA%\cphoto\recovery`.
  2. Next to it write a small file with the original path, the document name, the time and the process id.
  3. Write to a temporary name, then rename, so a crash never leaves half a file.
  4. At start, if a recovery file belongs to a process that no longer runs, offer Recover or Discard.
  5. Delete it after a clean save or close. Keep at most 5.
  6. Add the interval to Preferences, with Off.
- It must never block the UI. Skip a round if the previous one is still running.

---

## Later: not for this round

These need a decision or a fresh measurement first.

- **First frame on very large documents.** It took 2.2–2.9 s on 2026-12-14. Much of that code has changed
  since, so measure again before planning work.
- **Splitting `engine.c`.** It has 2,574 lines and the limit is 800. Do it when no other work touches it.
- **Removing old switches.** About 50 `CPHOTO_*` switches keep older code paths alive. Rob decides which
  new paths are accepted; then the old ones go.
- **Colour profiles, camera rotation and 16-bit PNG/TIFF** when opening and exporting images.
- **Photo Look parity with LightCraft.** The panel exists. Matching the maths is a project of its own.
- **PSD.** Not a priority; see `RULES.md` section 1. Known problems: a damaged file can freeze the app, and
  saving over the open PSD fails.

Older plans, audits and reports are in git history: `git show 0e744ba:docs/<name>`.
