@echo off
rem Builds cphoto.exe with the Visual Studio Build Tools (C17, all cores).
rem   build.bat           rule check (tools\check.c) + optimised build
rem   build.bat debug     rule check + no optimisation, debug info
rem   build.bat check     rule check only
rem The rule check fails the build on any violation of docs\RULES.md that is not in
rem tools\check-baseline.txt, and on baseline lines that are already fixed.
call "C:\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul 2>nul || exit /b 1
cd /d "%~dp0"
if not exist obj mkdir obj
cl /nologo /std:c17 /O1 /W3 /we4013 /D_CRT_SECURE_NO_WARNINGS /Foobj\check.obj tools\check.c /Fe:obj\check.exe >nul || exit /b 1
obj\check.exe . || exit /b 1
if "%1"=="check" exit /b 0
if "%1"=="test" goto test
set OPT=/O2 /DNDEBUG
if "%1"=="debug" set OPT=/Od /Zi
cl /nologo /std:c17 /MP %OPT% /W3 /we4013 /D_CRT_SECURE_NO_WARNINGS /DUNICODE /D_UNICODE /Foobj\ src\*.c src\trace\*.c /Fe:cphoto.exe ^
	user32.lib gdi32.lib comdlg32.lib shell32.lib gdiplus.lib ole32.lib oleaut32.lib windowscodecs.lib d3d11.lib d3dcompiler.lib d2d1.lib dwrite.lib shcore.lib dwmapi.lib ^
	/link /SUBSYSTEM:WINDOWS || exit /b 1
exit /b 0

:test
rem Gates (docs\RULES.md 6): each tests\test_*.c is built with the engine's platform layer and run.
rem Tests link the headless engine (L0-L5) and its platform layer, never the UI (L6).
if not exist obj\tests mkdir obj\tests
set ENGINE=src\job.c src\color.c src\cms.c src\lz4.c src\spill.c src\raster.c src\raster_pyr.c src\adjust.c src\adjust_lut.c src\filters.c src\filters_ex.c src\filters_distort.c src\filters_liquify.c src\filters_photo.c src\filters_vkei.c src\filters_gallery_meta.c src\filters_gallery_util.c src\filters_gallery_cutout.c src\filters_gallery_cutout_edges.c src\filters_gallery_artistic.c src\filters_gallery_brush.c src\filters_gallery_sketch.c src\filters_gallery_texture.c src\doc.c src\doc_text.c src\paint.c src\paint_erasers.c src\paint_retouch.c src\ops.c src\ops_resample.c src\ops_transform.c src\ops_crop_warp.c src\ops_pattern.c src\ops_select.c src\ops_quick_select.c src\ops_matting.c src\ops_tone.c src\ops_vector.c src\ops_stack.c src\ops_warp.c src\compose.c src\compose_fx.c src\compose_cache.c src\compose_tree.c src\compose_async.c src\compose_fast.c src\compose_gpu.c src\compose_proxy.c src\io.c src\io_preview.c src\io_fx.c src\io_tiles.c src\io_text.c src\psd.c src\psd_load.c src\psd_save.c src\psd_save_adj.c src\psd_save_fx.c src\psd_descw.c src\psd_zip.c src\psd_patt.c src\psd_desc.c src\psd_adjust.c src\psd_fx_map.c src\psd_fx_dist.c src\psd_fx_parse.c src\psd_fx_paint.c src\engine.c src\engine_clip.c src\engine_inval.c src\engine_fx.c src\engine_group.c src\engine_smart.c src\engine_smart_contents.c src\engine_vector.c src\engine_image.c src\engine_persp_crop.c src\engine_transform.c src\engine_select.c src\engine_ai_select.c src\engine_edit.c src\engine_filter.c src\engine_retouch.c src\engine_cmds.c src\engine_cmds_f1.c src\bench.c src\gui_live.c src\menu_catalog.c src\menu_catalog_2.c src\menu_catalog_3.c src\menu_catalog_access.c
set PLAT=src\plat_win32.c src\plat_file_win32.c src\plat_image_win32.c src\plat_clipboard_win32.c src\plat_gpu_win32.c src\plat_gpu_ops_win32.c src\plat_gpu_res_win32.c src\plat_gpu_cache_win32.c src\plat_ai_win32.c src\plat_dwrite_win32.c src\trace\trace.c src\trace\alloc.c
for %%f in (tests\test_*.c) do (
	cl /nologo /std:c17 /MP /O2 /W3 /we4013 /D_CRT_SECURE_NO_WARNINGS /DUNICODE /D_UNICODE /Isrc /Foobj\tests\ %%f %ENGINE% %PLAT% /Fe:obj\tests\%%~nf.exe user32.lib gdi32.lib gdiplus.lib ole32.lib oleaut32.lib windowscodecs.lib d3d11.lib d3dcompiler.lib d2d1.lib dwrite.lib shell32.lib >nul || exit /b 1
	obj\tests\%%~nf.exe || exit /b 1
)
exit /b 0
