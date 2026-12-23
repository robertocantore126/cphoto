# cphoto: what a full review of the new core found

The question was: is the new core (deferred tiles, layer recipes, small copies, compose thread) wired correctly, and does it help **every**
file, or only the one it was tuned on? And: does the C code have the usual C problems (memory safety, races, damaged input)?

**Short answer**

- The new core is wired and it works, but **some doors still go around it**. Behind those doors the old way is used: everything at once,
  at full size. Ordinary files hit them as often as the huge one, only for a shorter time.
- The long wait after a large transform (trace `cphoto-trace-20261223-023856`) is real and was in the newest build. Its main cause is
  one nobody had named: **gradient and pattern fill layers** are drawn by one thread, at full size, also when zoomed out.
- Memory safety is good in normal use: 39 gates and two editing sessions ran under AddressSanitizer without an error. **Damaged files are
  the weak spot**: a `.pcc` with a wrong number in it can crash the program.

Status words: **open**, **fixed** (with what it measures now). Numbers: i5-12400F, 15.8 GB RAM, RTX 3060, engine without the window,
canvas 960 x 768, one run.

## 1. How it was tested

| Kind of file | Size | Layers |
|---|---|---|
| small | 1600 x 1200 | 12 |
| photo | 6000 x 4000 | 30 full ones |
| design | 4000 x 5000 | 240, with masks and effects |
| collage | 3000 x 3000 | 1,500 small ones |
| big | 16000 x 12000 | 8 full ones |
| giant | 1500 x 3000 | 7,900 of all kinds (the stress file) |

All made up. On each: first picture, brush, opacity slider, three transforms of all layers in a row, brush again, undo, move, invert, blur,
zoom. Every step has two times: when the command gives the window back, and when the canvas is finished.

For safety: MSVC `/analyze` on all sources without PSD (205 warnings, each read), AddressSanitizer on 40 gates and on two of the editing
sessions, and thousands of deliberately damaged `.pcc` files opened under AddressSanitizer.

## 2. Before this round of fixes

Transforms go the way the app commits them: a job in the background, then the canvas. "Result" is the time until the job is done, "canvas"
what it then takes until the picture is finished.

| | small | photo | design | collage | big | giant |
|---|---|---|---|---|---|---|
| First picture | | 0.75 s | 0.20 s | 0.44 s | 6.0 s | 4.0 s |
| Transform all: result / canvas | 11 / 5 ms | 0.4 / 0.3 s | 1.5 / 0.1 s | 0.5 / 0.1 s | 1.1 / 1.4 s | 1.0 / 2.4 s |
| again | 10 / 4 ms | **3.4 / 1.4 s** | 1.4 / 0.2 s | 0.4 / 1.1 s | **5.6 / 0.7 s** | 1.3 / 3.1 s |
| and again | 10 / 4 ms | **11.9 / 2.2 s** | 1.5 / 0.2 s | 0.7 / 2.0 s | **11.9 / 1.3 s** | 2.3 / 4.6 s |
| then all of them to 40% | 11 / 2 ms | **17.4 / 0.3 s** | 0.7 / 0.1 s | 0.6 / 1.1 s | over 40 s, stopped | 4.4 / 3.3 s |
| Brush after them, slowest answer | | 26 ms | | 7 ms | **248 ms** | |
| Blur one layer, returns | | 210 ms | 57 ms | | **1.5 s** | |
| Opacity slider, slowest step until drawn | | | | | | **981 ms** |

The giant file's canvas time changes a lot from run to run: the same step took between 3 and 21 s. The window itself stays free during the job
(at most 6 ms before it and 2 ms after it).

## 3. What the other review said about the trace

| Claim | Verdict |
|---|---|
| The canvas waits for tiles although small copies could be drawn | **True**, see F2 |
| Recipes are skipped for moved and small layers | True, but not the cause: small copies would do. The gate in F2 stops them |
| 2,048 tiles are asked for and only 512 are taken | **True**, see F4 |
| The window's thread waits 8 ms in every frame | **True**, see F12 |
| Checkpoints are only made at 100% | True. They would not help here: a transform of a thousand layers changes all of them |
| "prefix_hit=0" shows that a cache is broken | **Wrong.** Every one of the 9 passes was the first for its tiles after an edit that changed the layers below |
| (not mentioned) | 5.1 of the 6.4 s in `gpu.sync` are `gpu.milestone`: F1 and F3 |

## 4. Speed

**F1. Fill layers with a gradient or pattern are drawn one tile at a time, at full size.** *open*
`ensure_fill_tile_resident` (`compose_gpu.c`): 256 x 256 float pixels on the compose thread, also at 25% where one pixel in 16 is used.
Measured on the giant file after a transform: **15.1 of 21.1 s**. The result is also thrown away when anything else of the layer changes
(name, opacity), because its key is the layer's generation. Affects every file with gradient or pattern layers.
*Fix:* all of them on all cores before the pass, only the pixels the zoom needs, and a key made of what the fill looks like.

**F2. A layer that is not placed on a tile border has to be computed in full before anything is drawn.** *open*
`card_way` (`compose_ready.c`) allows small copies only for layers moved by multiples of 256 px. The part that draws
(`compose_gpu_mip.c`) can use them for all. Nearly every layer moved by hand is affected.

**F3. Asking whether a tile is empty computes it.** *open*
`append_layer_entry` calls `tile_meta_get` on tiles that are not computed yet: 2.7 s, one by one, on the compose thread.

**F4. Missing tiles are collected over the whole view.** *no change needed*
2,048 at most are collected and the filler takes the first 512. On a second look the order is right: they are listed canvas tile by canvas
tile, the most wanted first, so the first canvas tiles are finished first. The wait came from F1 to F3 and F5.

**F5. Masks and layer effects always need their full tiles, also zoomed out.** *open*
In `compose_ready.c` a mask counts with step 1 whenever the graphics card draws.

**F6. A second transform waits for the pixels of the first.** *open*
To know a layer's edges, `surface_content_bounds` computes its outer tiles. It is asked before the warp (which size to make), by
`tf_bg_layer_worker` right after it ("have them ready for the next box"), and before a blur (1.5 s in the big file). In the photo that is **3.9 of 4.0 s**
on the direct way, and more in the app's job, where eight layers do it side by side. So the new core made tiles that need not be computed,
and the next line of code computed them. The transform box asks the same on the window's thread: the four spikes of 29 to 68 ms in `overlays.extra` in the trace.

**F7. Layers under one megapixel do not use the new core for Free Transform.** *open*
`DEFER_MIN_PX` (`ops_transform_warp.c`): they are warped at once, one after the other, each with its own trip to the graphics card and
back. The largest part of the time in the design file and the collage.

**F8. Shrinking below half size does not use it either, whatever the size.** *open*
`ops_warp_prereduce` first makes a smaller copy of the whole layer, at once. **17 s** for 30 photo layers, 27 s on the direct way.

**F9. Effects are rebuilt inside the transform's job, one layer after the other.** *open*
0.4 s of the design file's transform, before anything is shown. `engine_fx_later.c` exists for this (resizing and rotating the image use it), but the transform does not.

**F10. Small copies of a warped tile take the nearest cell.** *open*
The picture shifts visibly when the real pixels arrive. Interpolating between cells makes the change hard to see.

**F11. The list of small copies on the card is searched from the start for each new one.** *open*
`mip_alloc_sub`: with 10,000 layers thousands of pages, each looked at for each copy.

**F12. The window's thread waits up to 8 to 10 ms in each frame for the compose thread, also when that is seconds away.** *open*
4.2 s of the trace. Pointer, menus and panels get what is left.

**F13. The evictor and the filler work against each other when memory is short.** *partly by design*
In the trace: 10,744 sweeps in 52 s. Every fix above that computes fewer full tiles lowers this. The filler already stops with less than a
quarter of the budget free.

## 5. Bugs

**B1. A rough small copy can stay for good.** *open*
`spill_mini.c`: if one thread computes a tile while another makes its rough copy, the copy can be installed after the check that replaces
rough ones. The zoomed-out view then shows it until the next edit. Rare.

**B2. The canvas can be called finished while rough copies are still in it.** *open*
`app_rough_view_poll` redraws once the filler is idle, and the filler also goes idle when memory is short.

**B3. A damaged file can crash the program.** *open*
Found by changing single numbers in a `.pcc`: a "not a number" in a gradient's angle, scale or stops reads outside a table
(`op_gradient_lut_sample`), and a wild size of text, shape or effect asks for all memory and ends the program ("Out of memory"), or keeps it
busy for 12 s while opening. 1 crash, 3 times out of memory and 3 times slow in 6,000 files with damaged fields. Tile data is safe: each tile has a checksum.

**B4. One damaged tile makes the whole file unreadable.** *open*
The checksum finds the damage, and then the document is refused. For somebody's work it is better to open the rest and say so.

**B5. Fields from the file are used without a check.** *open*
A layer's kind (`flags[7]`), opacity and resolution are taken as they are. An unknown kind is drawn by nothing and cannot be removed cleanly.

**B6. No answer when Windows has no more bitmaps.** *open*
`fb_resize` (`gfx.c`) and `raster_target` (`gfx_text.c`) use the result of `CreateDIBSection` without looking at it.

## 6. C problems: what was looked for

| Looked for | Result |
|---|---|
| Reads and writes outside a block, use after free, double free | None in 39 gates and 2 editing sessions. `test_recipe_engine` is too slow under the sanitizer and was stopped by the clock, without an error until then |
| Results of `malloc` not checked | All go through `trace/alloc.c`, which checks and also finds a block freed twice |
| Sizes that overflow 32 bits | All sizes of pictures are computed with `size_t`; none found |
| `strcpy`, `sprintf` and the like | None; `wcsncpy` only into zeroed buffers |
| Large stack arrays | At most 72 KB, on threads with 1 MB |
| Uninitialised values (`/analyze`) | The 6 warnings are wrong: the value is only read where it was set |
| Null pointers (`/analyze`) | 31 warnings, all guarded by a condition the analyser does not see |
| Clipboard pictures from other programs | Sizes and offsets are checked against the block |
| Many commands on layers that were never drawn (one standing on the other) | 200 in a row: no crash. Today F6 cuts the chain by computing; once that is fixed the chain needs a limit of its own |

Three gates fail under the sanitizer only because everything is about ten times slower there (they count pictures or bytes within a time):
`test_spill`, `test_gpu_compose`, `test_review_fixes`.

## 7. Order of work

1. F1, F3, F2, F4, F5: the wait after large edits, all files with gradients, masks or moved layers.
2. F6, F7, F8, F9: transforms of ordinary files.
3. B1, B2, F10: what is seen in between.
4. B3 to B6: damaged input.
5. F11, F12.
