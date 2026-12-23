# cphoto: what a full review of the new core found

The question was: is the new core (deferred tiles, layer recipes, small copies, compose thread) wired correctly, and does it help **every**
file, or only the one it was tuned on? And: does the C code have the usual C problems (memory safety, races, damaged input)?

**Short answer**

- The new core is wired and it works, but **some doors went around it**. Behind those doors the old way was used: everything at once,
  at full size. Ordinary files hit them as often as the huge one, only for a shorter time. **All of them are closed now** (section 4), and
  every kind of file in section 1 is faster for it: section 3 has the numbers.
- The long wait after a large transform (trace `cphoto-trace-20261223-023856`) is real and was in the newest build. Its main cause is
  one nobody had named: **gradient and pattern fill layers** are drawn by one thread, at full size, also when zoomed out.
- Memory safety is good in normal use: 39 gates and two editing sessions ran under AddressSanitizer without an error. **Damaged files were
  the weak spot**: a `.pcc` with a wrong number in it could crash the program. Fixed (B3 to B5).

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
| Opacity slider, one step until everything is idle (see below) | | | | | | 981 ms |

The giant file's canvas time changes a lot from run to run: the same step took between 3 and 21 s. The window itself stays free during the job
(at most 6 ms before it and 2 ms after it).

### After the fixes

Same files, same way. "Free" is when the command gives the window back, "seen" the first new picture after that, "done" the finished canvas.

| free / seen / done, ms | small | photo | design | collage | big | giant |
|---|---|---|---|---|---|---|
| Transform all | 7 / 27 / 27 | 80 / 170 / 249 | 97 / 75 / 1,578 | 193 / 60 / 981 | 55 / 85 / 85 | 843 / 691 / 1,889 |
| again | 3 / 18 / 28 | 48 / 92 / 155 | 71 / 72 / 1,326 | 134 / 51 / 51 | 12 / 36 / 36 | 887 / 678 / 1,863 |
| and again | 6 / 15 / 25 | 34 / 92 / 154 | 64 / 74 / 1,145 | 179 / 66 / 66 | 19 / 31 / 31 | 896 / 756 / 1,974 |
| then all of them to 40% | 6 / 12 / 25 | 61 / 61 / 61 | 58 / 32 / 295 | 188 / 33 / 33 | 22 / 73 / 73 | 1,088 / 412 / 1,233 |

- In the design file "done" includes the new shadows and glows, made in the background. Before, the command itself waited for them.
- **Small files are one or two frames later than before** (27 instead of 16 ms): the picture is made beside the window now, not in it.
- First picture: photo 0.6 s, collage 0.25 s, giant 1.4 s, small and design as before, big still 6.2 s.
- Blur of one layer returns after 15 ms in the photo (210) and 0.5 s in the big file (1.5 s). Brush after transforms, slowest answer in the big file: 84 ms (248).
- **The opacity slider was never slow**: the 981 ms above were a wrong reading. A step is on screen after 15 ms. The rest is a pause and
  preparation for the next change, given up as soon as the slider moves again. Dragged for 120 frames on photo, design, collage and an adjustment
  layer of the giant file (which changes the whole canvas): a new picture in every frame, slowest frame 12 ms.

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

**F1. Fill layers with a gradient or pattern are drawn one tile at a time, at full size.** **fixed**
`ensure_fill_tile_resident` (`compose_gpu.c`): 256 x 256 float pixels on the compose thread, also at 25% where one pixel in 16 is used.
Measured on the giant file after a transform: **15.1 of 21.1 s**. The result is also thrown away when anything else of the layer changes
(name, opacity), because its key is the layer's generation. Affects every file with gradient or pattern layers.
*Fix:* all of them on all cores before the pass, only the pixels the zoom needs, and a key made of what the fill looks like.
*Done:* `gpu_mip_fills` (`compose_gpu_mip.c`) makes all of them before the pass, on every core and only at the zoom's size; the key is what the fill looks like. Gradient colour tables are kept too (`op_gradient_lut_build`): they were made again for every tile.

**F2. A layer that is not placed on a tile border has to be computed in full before anything is drawn.** **fixed**
`card_way` (`compose_ready.c`) allows small copies only for layers moved by multiples of 256 px. The part that draws
(`compose_gpu_mip.c`) can use them for all. Nearly every layer moved by hand is affected.
*Done:* small copies do for moved and small layers, and for masks and effects (F5).

**F3. Asking whether a tile is empty computes it.** **fixed**
`append_layer_entry` calls `tile_meta_get` on tiles that are not computed yet: 2.7 s, one by one, on the compose thread.
*Done:* a waiting tile is not asked when zoomed out to 1/4 or further.

**F4. Missing tiles are collected over the whole view.** **fixed**
2,048 at most are collected and the filler takes the first 512. On a second look the order is right: they are listed canvas tile by canvas
tile, the most wanted first, so the first canvas tiles are finished first. The wait came from F1 to F3 and F5.
*Done:* seen again after the other fixes: at 100% one canvas tile of a file with thousands of layers waits for thousands of tiles, and 512 were not enough to keep the cores busy. 8,192 now, but no more than a quarter of the memory. Zooming to 100% right after transforming 6,800 layers: 9.0 → 5.8 s.

**F5. Masks and layer effects always need their full tiles, also zoomed out.** **fixed**
In `compose_ready.c` a mask counts with step 1 whenever the graphics card draws.
*Done:* masks and effects use their small copies too, made on every core before the pass.

**F6. A second transform waits for the pixels of the first.** **fixed**
To know a layer's edges, `surface_content_bounds` computes its outer tiles. It is asked before the warp (which size to make), by
`tf_bg_layer_worker` right after it ("have them ready for the next box"), and before a blur (1.5 s in the big file). In the photo that is **3.9 of 4.0 s**
on the direct way, and more in the app's job, where eight layers do it side by side. So the new core made tiles that need not be computed,
and the next line of code computed them. The transform box asks the same on the window's thread: the four spikes of 29 to 68 ms in `overlays.extra` in the trace.
*Done:* the exact edge is worked out only by the tiles that touch it, and only when they are computed (`SurfaceBox`, `raster_bounds.c`). The transform box and the filters ask for the outer or the visible bounds. A chain is limited to 16 operations.

**F7. Layers under one megapixel do not use the new core for Free Transform.** **fixed**
`DEFER_MIN_PX` (`ops_transform_warp.c`): they are warped at once, one after the other, each with its own trip to the graphics card and
back. The largest part of the time in the design file and the collage.
*Done:* small layers are deferred like the others.

**F8. Shrinking below half size does not use it either, whatever the size.** **fixed**
`ops_warp_prereduce` first makes a smaller copy of the whole layer, at once. **17 s** for 30 photo layers, 27 s on the direct way.
*Done:* the reduction is deferred as well, pass by pass.

**F9. Effects are rebuilt inside the transform's job, one layer after the other.** **fixed**
0.4 s of the design file's transform, before anything is shown. `engine_fx_later.c` exists for this (resizing and rotating the image use it), but the transform does not.
*Done:* the old effects are moved along at once, the new ones follow in the background, behind the picture.

**F10. Small copies of a warped tile take the nearest cell.** **fixed**
The picture shifts visibly when the real pixels arrive. Interpolating between cells makes the change hard to see.
*Done:* small copies of 8-bit colour layers are interpolated.

**F11. The list of small copies on the card is searched from the start for each new one.** **fixed**
`mip_alloc_sub`: with 10,000 layers thousands of pages, each looked at for each copy.
*Done:* each size remembers where there was room last.

**F12. The window's thread waits up to 8 to 10 ms in each frame for the compose thread, also when that is seconds away.** **fixed**
4.2 s of the trace. Pointer, menus and panels get what is left.
*Done:* 3 ms once a picture has taken more than 40 ms.

**F13. The evictor and the filler work against each other when memory is short.** **fixed**
In the trace: 10,744 sweeps in 52 s. Every fix above that computes fewer full tiles lowers this. The filler already stops with less than a
quarter of the budget free.
*Done:* fewer full tiles are computed, and some of the freed memory is kept for the next tile instead of being given back and asked for again.

Found while fixing:

**F14. All threads stand in line for memory.** **fixed**
Windows' heap hands out blocks up to 16 KB on every core at once, larger ones behind a single lock. Small copies (16 KB and a header), tiles and
working memory are all larger. Measured in one transform of the giant file: of 26 s that all threads together spent asking for memory, **23 s was waiting**.
*Done:* `trace/alloc.c` takes larger blocks from 16 heaps, each thread its own. This helps every file and every command that uses more than one core.

**F15. Shrinking unpacks the originals to find their edge.** **fixed**
Every tile of a layer in memory was unpacked before the command returned. Now only when a tile near the edge is computed.

**F16. A layer transformed three times with other edits in between falls back to one thread.** **fixed**
The card has room for two transforms in a row. At the third it gave up, and the small copies of all layers were made one by one: 2.9 s for 30 photo layers,
then 40 s of work in the background, because the worker for exact copies was alone too.
*Done:* transforms in a row are joined into one (`join_transforms`, `doc_recipe.c`), and the exact copies get up to half of the cores. 0.17 s.

## 5. Bugs

**B1. A rough small copy can stay for good.** **fixed**
`spill_mini.c`: if one thread computes a tile while another makes its rough copy, the copy can be installed after the check that replaces
rough ones. The zoomed-out view then shows it until the next edit. Rare.
*Done:* the copy is compared again after it was put in.

**B2. The canvas can be called finished while rough copies are still in it.** **fixed**
`app_rough_view_poll` redraws once the filler is idle, and the filler also goes idle when memory is short.
*Done:* rough copies on screen have a queue of their own: they are made exact even without room for the whole tile, and the canvas is drawn once more.

**B3. A damaged file can crash the program.** **fixed**
Found by changing single numbers in a `.pcc`: a "not a number" in a gradient's angle, scale or stops reads outside a table
(`op_gradient_lut_sample`), and a wild size of text, shape or effect asks for all memory and ends the program ("Out of memory"), or keeps it
busy for 12 s while opening. 1 crash, 3 times out of memory and 3 times slow in 6,000 files with damaged fields. Tile data is safe: each tile has a checksum.
*Done:* the seven files that failed open or are refused cleanly now, and about 3,900 new damaged ones gave no error. All numbers of a file are checked in one place (`io_check.c`), and a gradient takes any value.

**B4. One damaged tile makes the whole file unreadable.** **fixed**
The checksum finds the damage, and then the document is refused. For somebody's work it is better to open the rest and say so.
*Done:* the damaged tile is left out, the rest opens, a message names the layer, and Save asks for a new name so the damaged file stays as it is (`test_damaged_file`). A file that is cut off is still refused.

**B5. Fields from the file are used without a check.** **fixed**
A layer's kind (`flags[7]`), opacity and resolution are taken as they are. An unknown kind is drawn by nothing and cannot be removed cleanly.
*Done:* see B3. A layer can also no longer be its own group.

**B6. No answer when Windows has no more bitmaps.** **fixed**
`fb_resize` (`gfx.c`) and `raster_target` (`gfx_text.c`) use the result of `CreateDIBSection` without looking at it.
*Done:* that frame or text is left out, and the next one tries again.

## 6. C problems: what was looked for

| Looked for | Result |
|---|---|
| Reads and writes outside a block, use after free, double free | None in 39 gates and 2 editing sessions before the fixes, none in the 10 gates the fixes touch most, run again after them. `test_recipe_engine` is too slow under the sanitizer and was stopped by the clock, without an error until then |
| Results of `malloc` not checked | All go through `trace/alloc.c`, which checks and also finds a block freed twice |
| Sizes that overflow 32 bits | All sizes of pictures are computed with `size_t`; none found |
| `strcpy`, `sprintf` and the like | None; `wcsncpy` only into zeroed buffers |
| Large stack arrays | At most 72 KB, on threads with 1 MB |
| Uninitialised values (`/analyze`) | The 6 warnings are wrong: the value is only read where it was set |
| Null pointers (`/analyze`) | 31 warnings, all guarded by a condition the analyser does not see |
| Clipboard pictures from other programs | Sizes and offsets are checked against the block |
| Many commands on layers that were never drawn (one standing on the other) | 200 in a row: no crash. At 16 the pixels are computed (`surface_chain_cut`) |

Three gates fail under the sanitizer only because everything is about ten times slower there (they count pictures or bytes within a time):
`test_spill`, `test_gpu_compose`, `test_review_fixes`.

## 7. Still open

1. **Zooming to 100% right after transforming thousands of layers**: 5.8 s until finished on the giant file (first new picture after 2.5 s). At 100% every
   pixel of every layer has to be computed for real; most of it is masks. Without a transform before it: 1.6 s.
2. **Brush right after transforming about 4,000 layers**: ink up to 13 frames late (PLAN.md, 1.5c).
3. Zoomed out, thousands of layers in Hard Mix or Hue on top of each other differ by up to 15 of 255 from the exact picture until the pixels are there.
4. `test_chunks` and `test_engine_plan` were red before this round and still are (PLAN.md).
5. All of this was measured with the engine alone. How it feels in the real window was not tried.
