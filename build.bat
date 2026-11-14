@echo off
rem Builds photocraft-c.exe with the Visual Studio Build Tools (C17, all cores).
rem   build.bat           rule check (tools\check.c) + optimised build
rem   build.bat debug     rule check + no optimisation, debug info
rem   build.bat check     rule check only
rem The rule check fails the build on any violation of docs\RULES.md that is not in
rem tools\check-baseline.txt, and on baseline lines that are already fixed.
call "C:\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul 2>nul || exit /b 1
cd /d "%~dp0"
if not exist obj mkdir obj
cl /nologo /std:c17 /O1 /W3 /D_CRT_SECURE_NO_WARNINGS /Foobj\check.obj tools\check.c /Fe:obj\check.exe >nul || exit /b 1
obj\check.exe . || exit /b 1
if "%1"=="check" exit /b 0
if "%1"=="test" goto test
set OPT=/O2 /DNDEBUG
if "%1"=="debug" set OPT=/Od /Zi
cl /nologo /std:c17 /MP %OPT% /W3 /D_CRT_SECURE_NO_WARNINGS /DUNICODE /D_UNICODE /Foobj\ src\*.c src\trace\*.c /Fe:photocraft-c.exe ^
	user32.lib gdi32.lib comdlg32.lib shell32.lib gdiplus.lib ole32.lib shcore.lib dwmapi.lib ^
	/link /SUBSYSTEM:WINDOWS || exit /b 1
exit /b 0

:test
rem Gates (docs\RULES.md 6): each tests\test_*.c is built with the engine's platform layer and run.
if not exist obj\tests mkdir obj\tests
for %%f in (tests\test_*.c) do (
	cl /nologo /std:c17 /O2 /W3 /D_CRT_SECURE_NO_WARNINGS /Isrc /Foobj\tests\ %%f src\plat_win32.c src\trace\trace.c src\trace\alloc.c /Fe:obj\tests\%%~nf.exe user32.lib >nul || exit /b 1
	obj\tests\%%~nf.exe || exit /b 1
)
exit /b 0
