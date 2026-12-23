@echo off
rem Memory check (docs\RULES.md 4.3): the engine and some gates with AddressSanitizer. It stops at the first read or
rem write outside a block, use after free and double free, and names the line. Called by build.bat asan.
rem   asan.bat            the standard set: every command, damaged files, tiles, transforms, effects, recipes
rem   asan.bat test_x ... these gates
set OUT=obj\asan
if not exist %OUT% mkdir %OUT%
set FLAGS=/nologo /std:c17 /MP /O1 /Zi /fsanitize=address /W3 %BUGS% /D_CRT_SECURE_NO_WARNINGS /DUNICODE /D_UNICODE /Isrc /Fd%OUT%\
set LIBS=user32.lib gdi32.lib gdiplus.lib ole32.lib oleaut32.lib windowscodecs.lib d3d11.lib d3dcompiler.lib d2d1.lib dwrite.lib shell32.lib
set ASAN_OPTIONS=allocator_may_return_null=1
cl %FLAGS% /c /Fo%OUT%\ %ENGINE% %PLAT% >%OUT%\build.txt || ( type %OUT%\build.txt & exit /b 1 )
if exist %OUT%\engine.lib del %OUT%\engine.lib
lib /nologo /out:%OUT%\engine.lib %OUT%\*.obj >nul || exit /b 1
set GATES=%*
if "%GATES%"=="" set GATES=test_llm_api test_damaged_file test_compact test_edit_core test_transform_chain test_fx_later test_smart_tiles test_history_cow test_mask test_brush_late test_cells test_ai_select test_layer_previews test_spill test_filter_chunk
if not exist %OUT%\t mkdir %OUT%\t
set FAILED=0
for %%g in (%GATES%) do call :one %%~ng
if "%FAILED%"=="0" echo asan: no memory error found
exit /b %FAILED%

:one
cl %FLAGS% /Fo%OUT%\t\ tests\%1.c %OUT%\engine.lib /Fe:%OUT%\t\%1.exe %LIBS% >%OUT%\t\%1.build.txt || ( type %OUT%\t\%1.build.txt & set FAILED=1 & exit /b )
%OUT%\t\%1.exe <nul >%OUT%\t\%1.txt 2>&1
set RC=%ERRORLEVEL%
findstr /c:"ERROR: AddressSanitizer" /c:"memory fault" %OUT%\t\%1.txt && ( echo asan: %1 MEMORY ERROR, see %OUT%\t\%1.txt & set FAILED=1 & exit /b )
if not "%RC%"=="0" ( echo asan: %1 failed with %RC%, see %OUT%\t\%1.txt & set FAILED=1 ) else echo asan: %1 ok
exit /b
