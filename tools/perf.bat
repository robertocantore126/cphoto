@echo off
rem Build and run the scenario bench (M0 P0.2) and check wall-clock budgets & baseline.
call "C:\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul 2>nul || exit /b 1
cd /d "%~dp0.."
if not exist obj\probes mkdir obj\probes
set ENGINE=src\job.c src\color.c src\cms.c src\lz4.c src\spill.c src\raster.c src\raster_pyr.c src\adjust.c src\adjust_lut.c src\filters.c src\filters_ex.c src\filters_distort.c src\filters_liquify.c src\filters_photo.c src\doc.c src\doc_text.c src\paint.c src\paint_retouch.c src\ops.c src\ops_resample.c src\ops_transform.c src\ops_pattern.c src\ops_select.c src\ops_quick_select.c src\ops_matting.c src\ops_tone.c src\ops_vector.c src\ops_stack.c src\ops_warp.c src\compose.c src\compose_cache.c src\compose_tree.c src\compose_async.c src\compose_fast.c src\compose_gpu.c src\compose_proxy.c src\io.c src\io_fx.c src\io_tiles.c src\io_text.c src\psd.c src\psd_load.c src\psd_save.c src\psd_save_adj.c src\psd_save_fx.c src\psd_descw.c src\psd_zip.c src\psd_patt.c src\psd_desc.c src\psd_adjust.c src\psd_fx_map.c src\psd_fx_dist.c src\psd_fx_parse.c src\psd_fx_paint.c src\engine.c src\engine_clip.c src\engine_inval.c src\engine_fx.c src\engine_group.c src\engine_smart.c src\engine_vector.c src\engine_image.c src\engine_transform.c src\engine_select.c src\engine_ai_select.c src\engine_edit.c src\engine_filter.c src\engine_retouch.c src\engine_cmds.c src\engine_cmds_f1.c src\bench.c
set PLAT=src\plat_win32.c src\plat_file_win32.c src\plat_image_win32.c src\plat_clipboard_win32.c src\plat_gpu_win32.c src\plat_gpu_ops_win32.c src\plat_gpu_res_win32.c src\plat_ai_win32.c src\plat_dwrite_win32.c src\trace\trace.c src\trace\alloc.c
cl /nologo /std:c17 /MP /O2 /W3 /we4013 /D_CRT_SECURE_NO_WARNINGS /DUNICODE /D_UNICODE /Isrc /Foobj\probes\ probes\bench_scenarios.c %ENGINE% %PLAT% /Fe:obj\probes\bench_scenarios.exe user32.lib gdi32.lib gdiplus.lib ole32.lib oleaut32.lib windowscodecs.lib d3d11.lib d3dcompiler.lib d2d1.lib dwrite.lib shell32.lib >nul || exit /b 1
if "%1"=="" (
	obj\probes\bench_scenarios.exe --mixed 512 1024 1200 --json obj\perf_run.json || exit /b 1
	python tools\perf_check.py obj\perf_run.json
) else (
	obj\probes\bench_scenarios.exe %*
)
