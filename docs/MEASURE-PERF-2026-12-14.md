# cphoto — Measurement of the 2026-12-14 audit findings

Question: which findings in `docs/AUDIT-PERF-2026-12-14.md` really dominate on a 4K document and
on the 7,900-layer document? This is a measurement record only. No source file was changed.

Date: 2026-12-14. Machine: the user's Windows PC, 12 worker threads (`par_threads()` = 12).
Build: the newest `cphoto.exe` present, of 2026-12-14 22:24. The probes were rebuilt from the current
tree in this session (see Method), so their code matches the sources. Scratch disk: `E:\cphoto-scratch`, budget 3000 MB for both runs.

## Documents

| label | path | canvas | tiles | layers | file | notes from the census |
|---|---|---|---|---|---|---|
| 4K | `E:\cphoto-stress\giant-4096x4096-4096.pcc` | 4096x4096 | 16x16 = 256 | 4097, all raster, no groups | 1.07 GB | 26,531 stored tiles; median 115 layers touch a tile; content bbox mean 37.2 %, opaque 5.4 %, uniform 3.3 %, empty 2.5 % |
| 7900 | `E:\cphoto-stress\giant-mixed-1500x3000-7900.pcc` | 1500x3000 | 6x12 = 72 | 7,900 (raster 4,240, group 192, adjust 707, fill 385, text 706, shape 706, smart 964) | 158 MB | 11,533 stored tiles; median 1,203 layers touch a tile; max depth 2; 1,155 masks; 2,593 non-Normal blends; content bbox mean 8.1 %, opaque 0.3 %, uniform 0.3 %, empty 0 % |

The 7900 document is deliberately small in canvas and deep in layer structure. The 4K document is
wide and flat. They answer different questions, and both are needed.

## Method

1. `probes/bench_scenarios.c` (the existing scenario bench) with the current source list, built by a
   temporary script that calls `tools\sources.bat`. `tools/perf.bat` could not build it: its inline
   engine list is stale (it lacks `compose_fx.c`, `compose_simd.c`, `ops_boundary.c`, `inpaint*.c`,
   the gallery filters, `ops_color_grade.c`, and the platform files added later). The probe was built
   from `tools\sources.bat`, so the measured binary matches the tree. This is a tooling defect, not a
   product one; it is written down here and not fixed (doc-only).
2. `probe_census.exe` on both documents for content statistics.
3. The real app with an input replay and the tracer: `cphoto.exe --replay <rec> --trace-out <json>`,
   then `python -I tools/trace_summary.py`. The replay is the existing
   `bench\replays\7900-move-drag.rec`, and a matching 4K move replay. The trace contains every zone,
   every counter, and a per-frame decomposition.
4. Commands (run from the project root):

```
obj\probes\bench_scenarios.exe --file E:\cphoto-stress\giant-4096x4096-4096.pcc --budget-mb 3000 --json obj/bench-4k.json > obj\bench-4k.log
obj\probes\bench_scenarios.exe --file E:\cphoto-stress\giant-mixed-1500x3000-7900.pcc --budget-mb 3000 --json obj/bench-7900.json > obj\bench-7900.log
obj\probes\probe_census.exe E:\cphoto-stress\giant-4096x4096-4096.pcc 3000 > obj\census-4k.log
obj\probes\probe_census.exe E:\cphoto-stress\giant-mixed-1500x3000-7900.pcc 3000 > obj\census-7900.log
cphoto.exe --replay obj\4k-move.rec --trace-out obj\trace-4k.json
cphoto.exe --replay bench\replays\7900-move-drag.rec --trace-out obj\trace-7900.json
python -I tools\trace_summary.py obj\trace-4k.json --top 45
```

Limits: one run per document; timings on one machine. Kind ticks are cumulative worker ticks, so
they can exceed wall time and are only used as shares. `gpu.sync` is `compose_gpu_sync_view`
(`compose_gpu.c:726`), the whole build and upload function, not a GPU-wait timer.

## A. Scenario bench, 4K document (4096x4096, 4097 raster layers)

| scenario | p50 ms | p95 ms | tiles | visits | px blended | spill evict | spill wait | ws MB |
|---|---|---|---|---|---|---|---|---|
| open | 3588 | 3588 | 0 | 0 | 0 | 20,956 | 0 | 3847 |
| first_composite_coarse | 2513 | 2513 | 256 | 11,364 | 16.8 M | 12,215 | 6,440 | 3797 |
| first_composite_sharp | 144 | 144 | 256 | 250,627 | 129.1 M | 234 | 9 | 3416 |
| brush_top | 1.0 | 2.9 | 25 | 128 | 0.31 M | 18 | 0 | 3418 |
| move_drag | 5.7 | 12.2 | 450 | 8,279 | 13.0 M | 64 | 4 | 3419 |
| free_transform | 271 | 271 | 20 | 358 | 0.55 M | 638 | 0 | 3548 |
| filter_blur (Gaussian r6) | 78.5 | 78.5 | 35 | 882 | 1.38 M | 169 | 0 | 3507 |
| zoom_in_out | 31.9 | 54.2 | 268 | 12,609 | 8.7 M | 103 | 74 | 3331 |
| pan | 0.17 | 0.55 | 0 | 0 | 0 | 0 | 0 | 3332 |

Per-kind compose time across the run: raster 18.1 s (the only kind present).

## B. Scenario bench, 7,900-layer document (1500x3000)

| scenario | p50 ms | p95 ms | tiles | visits | px blended | spill evict | spill wait | ws MB |
|---|---|---|---|---|---|---|---|---|
| open | 1959 | 1959 | 0 | 0 | 0 | 7,182 | 241 | 3896 |
| first_composite_coarse | 829 | 829 | 72 | 529,072 | 523.9 M | 3,879 | 7,818 | 3977 |
| first_composite_sharp | 2286 | 2286 | 72 | 8,288,796 | 2,094.7 M | 7,061 | 423 | 3984 |
| brush_top | 4.3 | 137.1 | 17 | 18,361 | 17.7 M | 451 | 3 | 3514 |
| brush_group | 33.9 | 179.0 | 27 | 154,794 | 86.3 M | 1,081 | 804 | 3266 |
| move_drag | 38.9 | 147.9 | 300 | 916,030 | 58.9 M | 0 | 768 | 3206 |
| free_transform | 83.4 | 83.4 | 7 | 29,566 | 1.83 M | 0 | 0 | 3231 |
| filter_blur | 137.7 | 137.7 | 16 | 117,576 | 7.3 M | 0 | 1 | 3331 |
| zoom_in_out | 199 | 630 | 84 | 617,250 | 29.7 M | 1,041 | 4,192 | 3561 |
| opacity_drag | 29.9 | 33.5 | 114 | 237,936 | 15.2 M | 0 | 0 | 3224 |

Per-kind compose time across the run: **group 74,063 ms (83.6 %)**, fill 6,126 ms (6.9 %), raster
5,229 ms (5.9 %), smart 914 ms, fx 920 ms, shape 597 ms, text 560 ms, adj 145 ms. Total ≈ 88.6 s.

## C. App replay traces (real UI frame, real GPU path)

### C1. 4K, 27 frames, move drag

- `ui.frame`: p50 0.5 ms (idle frames), p90 17.6 ms, **max 2213 ms**.
- The 2213 ms frame is the first canvas frame after open. Inside it: `gpu.view_frame` 2172 ms,
  `gpu.sync` 2165 ms (32 calls, ~68 ms each), `gpu.milestone` 659 ms (288 calls),
  `gpu.cpu_jobs` 670 ms (32 calls), worker-side `compose.chunk` 1478 ms cumulative, `gpu.masks`
  40 ms. So 98 % of that frame is `compose_gpu_sync_view`.
- The later canvas frames are 15.1, 15.5, 17.6, 13.8, 15.6 and 12.6 ms. In the 17.6 ms frame,
  `gpu.sync` is 17.2 ms over 4 calls, `gpu.masks` 5.2 ms and `gpu.cpu_jobs` 10.6 ms; in the 15.6 ms
  frame, `gpu.sync` is 15.1 ms over 7 calls and `gpu.masks` 8.0 ms. In both, `ui.frame` minus
  `canvas.render` is 0.2 ms, so the frame is the canvas view build, not chrome.
- Frame 3 (34.6 ms) is the chrome redraw: `ui.panels` 25.8 ms, of which `ui.options` 25.2 ms, and
  `canvas.overlays` 8.5 ms. The text raster peak for the run is 25.3 ms.
- Counters over the run: allocations 39,108 calls / 7.08 GB; tiles created 25,885; layer-tile visits
  24,861; pixels blended 9.68 M; **bounds scan 2**.
- `io.open` 3984 ms of the run; `io.pcc.read_tiles` 3642 ms; `io.pcc.decode_batch` 40.1 s
  cumulative over the worker threads.

### C2. 7,900-layer document, 25 frames, move drag

- `ui.frame`: p50 0.5 ms, p90 20.0 ms, **max 2929 ms**.
- The 2929 ms frame: `gpu.view_frame` 2903 ms, `gpu.sync` 2898 ms (**9 calls, 322 ms each**),
  `gpu.milestone` 2112 ms (81 calls, mean 26 ms, p95 95 ms), `gpu.cpu_jobs` 741 ms,
  `compose.chunk` 2598 ms cumulative over workers, `gpu.masks` 27 ms. So again ~99 % of the frame is
  the sync-view build.
- The steady frames are different from the 4K case: `canvas.render` is 0.3 ms, and the frame is
  chrome: `ui.panels` 8.4-19.3 ms, `ui.options` 18.2 ms, and `gfx.text` 31.1 ms in total (peak
  16.4 ms). One frame shows `canvas.overlays` 71.6 ms.
- Counters: allocations 60,722 calls / 5.30 GB; tiles created 23,641; layer-tile visits 461,520;
  pixels blended 114.0 M; masked pixels 1.15 M (1.0 % of blended); **bounds scan 1,116**;
  kind ticks: **group 48.46 s**, fill 11.09 s, raster 4.97 s, smart 1.08 s, text 0.71 s, shape 0.70 s,
  fx 0.32 s, adj 0.05 s.
- `io.open` 877 ms; `io.pcc.fx_rebuild` 235 ms.

## D. Verdict per ranked finding

"Dominates" means it owns a measured share of a frame or scenario on at least one of the two
documents. "Unproven" means the probe has no zone that isolates it; it is not a claim that the code
is fine.

| # | ranked finding | measurement | verdict |
|---|---|---|---|
| 1 | `tile_pin` RW lock per tile read | 461,520 visits (7900 app), 8,288,796 visits (7900 headless refine), 24,861 (4K app). No zone isolates the lock | **Unproven.** Visits scale with layers, so it stays a scaling risk, but it is not shown to dominate. |
| 2 | GPU view O(nlayers) per frame | `gpu.route` 2.4 ms in 1 call and `gpu.tree` 3.35 ms in 5 calls (4K, 27 frames); route 3.4 ms in 1 call and tree 2.3 ms in 1 call (7900, 25 frames) | **Overstated as per-frame.** It runs on a document change, not every frame. Keep the scaling argument for 10,000 layers, not the frame claim. |
| 3 | `evict_old_slots` 65,536-slot rebuild | `gpu.evict` 1.8 ms total (4K, 2 calls), 2.6 ms total (7900, 2 calls) | **Negligible.** Demote. |
| 4 | scalar mask read | masked pixels 1.15 M of 114.0 M blended (1.0 %); `gpu.masks` 40 ms (4K) / 27 ms (7900) | **Minor** on these documents. Keep for mask-heavy files. |
| 5 | `surface_content_bounds` first-touch scan | `bounds scan` 2 (4K), 1,116 (7900); total frame 2213 / 2929 ms | **Not dominant.** 1,116 scans fit inside a 2.9 s frame. |
| 6 | `compose_raster_subrect` out-and-back copy | No counter. Census: content bbox 8.1 % (7900) vs 37.2 % (4K), so the path is used for most 7900 tiles | **Unmeasured**; plausible tail inside the group/fill share, not the head. |
| 7 | canvas index tables allocated per frame | allocations 1,448/frame (4K), 2,429/frame (7900); table is ~96 KB at 4K | **Minor.** Frame time is dominated by the GPU view, not by these allocations. |
| 8 | per-tile allocations inside `par_for` | `free_transform` 271 ms (4K, 650 allocs, 638 evicts), 83 ms (7900); transform 20 tiles on 4K | **Partly confirmed:** transform commit is slow, but the 271 ms includes crop/resize and evictions. Needs a counter to split. |
| 9 | serial boundary extraction | no selection in either replay | **Not exercised.** |
| 10 | PSD merged decode single-threaded | both documents are `.pcc`; native open 3984 / 877 ms | **Not exercised.** |
| 11 | `surface_prune` scans all tiles | uniform tiles 3.3 % (4K), 0.3 % (7900); no zone | **Unmeasured, low yield** on these documents. |
| 12 | GDI region per clip, scalar `fill_rect` | `present` 0.9 ms/frame; `gfx.fill_rrect` 11.3 ms / 347 calls; `gfx.stroke_rrect` 5.2 ms; `gfx.text` 74.7 ms / 398 calls (4K) and 31.1 ms / 325 calls (7900). No zone for `fill_rect` or `fb_set_clip` | **Not dominant** in the frames measured. Chrome peak is text raster (25.3 ms on 4K, 16.4 ms on 7900), not clip or fill. |

### What really dominates, measured

1. **`compose_gpu_sync_view` on the first canvas frame**: 2165 ms of a 2213 ms frame (4K) and
   2898 ms of a 2929 ms frame (7900). Inside it, `gpu.milestone` is 659 ms / 2112 ms and
   `gpu.cpu_jobs` 670 / 741 ms. This is the sync, upload, milestone build, not the CPU compositor
   loop alone.
2. **Grouped-layer compose on the many-layer document**: group 74.1 s of 88.6 s kind time (83.6 %),
   with fill another 6.9 %. The audit's ranked items are all small next to this.
3. **Spill thrash on first composite and zoom**: 12,215 evicts + 6,440 waits in the 4K coarse pass
   (2513 ms); 7,818 waits in the 7900 coarse pass (829 ms); 4,192 waits and 13,318 allocations in
   the 7900 zoom (630 ms p95). This is finding 5.2 and it is real.
4. **Open/parse**: 3588 ms (4K, 1.07 GB, 49,337 allocs, 20,956 evicts) and 1959 ms (7900, 59,940
   allocs, 7,182 evicts). Finding 8.2 is visible here.
5. **Transform commit**: 271 ms for a 0.55 Mpx transform on 4K. Finding 3.1/3.3, cause not split.
6. **Chrome redraw**: `ui.panels` 19-26 ms, `ui.options` 18-25 ms, `gfx.text` peaks 25.3 ms (4K) and
   16.4 ms (7900). This is the measurable part of subsystem 9; `fill_rect`/`fb_set_clip` are below
   the noise here.

The measured order for the fix plan is therefore: GPU sync-view internals (milestones, upload
conversion), group/fill compose, spill stalls, open/parse, transform commit, then the chrome text
path. The audit's items 1, 3, 4, 5, 7, 11 and 12 do not dominate on these two documents and should
not be worked before the five above.

## E. What the existing probes cannot show

These findings have no zone or counter, so the run cannot rank them, and the audit must say so:

- the `tile_pin` lock pair itself (only the surrounding `compose.chunk` is timed);
- `compose_raster_subrect` copy cost;
- `surface_prune` cost and `surface_share_uniform_in` interning;
- `op_extract_mask_boundary` (needs a document with a large selection);
- PSD open/save (needs a `.psd`);
- `fill_rect` and `fb_set_clip` (no zone; `gfx.fill_rrect` is a different function);
- `evict_old_slots` internals (only the `gpu.evict` wrapper).

Adding zones for those is a small, separate change. It is not part of this doc-only measurement.

## F. Repeat

The artifacts are in `obj/` (gitignored): `bench-4k.json`, `bench-7900.json` (per-scenario p50/p95,
counters, allocations), `bench-4k.log`, `bench-7900.log` (the printed table and the per-kind line),
`census-4k.log`, `census-7900.log`, `trace-4k.json`, `trace-7900.json`, the 4K replay `4k-move.rec`,
and the saved probes `probes/bench_scenarios.exe` and `probes/probe_census.exe`. Re-run the same
commands after a fix; compare `p95` and the counters, not the peak frame.
