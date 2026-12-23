@echo off
rem Builds cphoto.exe with the Visual Studio Build Tools (C17, all cores).
rem   build.bat           rule check (tools\check.c) + optimised build
rem   build.bat debug     rule check + no optimisation, debug info
rem   build.bat check     rule check only
rem   build.bat asan [tests\name ...]   memory check: the gates (a standard set, or those named) with AddressSanitizer
rem   build.bat analyze   Microsoft's static analyser against tools\analyze-baseline.txt (about 40 s)
rem Every build also runs the LLM contract gate on the new exe before it becomes cphoto.exe.
rem The rule check fails the build on any violation of docs\RULES.md that is not in
rem tools\check-baseline.txt, and on baseline lines that are already fixed.
call "C:\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul 2>nul || exit /b 1
cd /d "%~dp0"
call "%~dp0tools\sources.bat"
if not exist obj mkdir obj
cl /nologo /std:c17 /O1 /W3 /we4013 /D_CRT_SECURE_NO_WARNINGS /Foobj\check.obj tools\check.c /Fe:obj\check.exe >nul || exit /b 1
obj\check.exe . || exit /b 1
if "%1"=="check" exit /b 0
if "%1"=="test" goto test
if "%1"=="asan" ( call tools\asan.bat %2 %3 %4 %5 %6 %7 %8 %9 & exit /b )
if "%1"=="analyze" ( python tools\analyze.py %2 & exit /b )
set OPT=/O2 /GL /DNDEBUG
set LOPT=/LTCG
if "%1"=="debug" (
	set OPT=/Od /Zi
	set LOPT=
)
set GIT_REV=unknown
for /f "delims=" %%g in ('git rev-parse --short HEAD 2^>nul') do set GIT_REV=%%g
cl /nologo /std:c17 /MP %OPT% /W3 %BUGS% /D_CRT_SECURE_NO_WARNINGS /DUNICODE /D_UNICODE /DCPHOTO_GIT_REV=\"%GIT_REV%\" %INC% /Foobj\ %ALL_SRC% /Fe:obj\cphoto-candidate.exe ^
	user32.lib gdi32.lib comdlg32.lib shell32.lib gdiplus.lib ole32.lib oleaut32.lib windowscodecs.lib d3d11.lib d3dcompiler.lib d2d1.lib dwrite.lib shcore.lib dwmapi.lib ^
	/link %LOPT% /SUBSYSTEM:WINDOWS || exit /b 1
rem The LLM contract gate (src\engine\llm_selftest.c): every filter, adjustment, operation and MCP tool
rem is validated and exercised on the candidate; cphoto.exe is replaced only when it passes.
if exist obj\llm_selftest.txt del obj\llm_selftest.txt
start "" /wait obj\cphoto-candidate.exe --llm-selftest obj\llm_selftest.txt
if errorlevel 1 (
	if exist obj\llm_selftest.txt type obj\llm_selftest.txt
	echo LLM contract gate FAILED: cphoto.exe was not replaced. Report: obj\llm_selftest.txt
	exit /b 1
)
if not exist obj\llm_selftest.txt (
	echo LLM contract gate wrote no report: cphoto.exe was not replaced.
	exit /b 1
)
type obj\llm_selftest.txt
rem a running cphoto.exe cannot be overwritten but can be renamed aside
if exist cphoto.exe del cphoto.exe 2>nul
if exist cphoto.exe move /y cphoto.exe obj\cphoto-replaced-%RANDOM%.exe >nul
move /y obj\cphoto-candidate.exe cphoto.exe >nul || exit /b 1
if exist obj\cphoto-candidate.pdb move /y obj\cphoto-candidate.pdb cphoto.pdb >nul
exit /b 0

:test
rem Gates (docs\RULES.md 6): each tests\test_*.c is built with the engine's platform layer and run.
rem Tests link the headless engine (L0-L5) and its platform layer, never the UI (L6).
if not exist obj\tests mkdir obj\tests
for %%f in (tests\test_*.c) do (
	cl /nologo /std:c17 /MP /O2 /W3 %BUGS% /D_CRT_SECURE_NO_WARNINGS /DUNICODE /D_UNICODE %INC% /Foobj\tests\ %%f %ENGINE% %PLAT% /Fe:obj\tests\%%~nf.exe user32.lib gdi32.lib gdiplus.lib ole32.lib oleaut32.lib windowscodecs.lib d3d11.lib d3dcompiler.lib d2d1.lib dwrite.lib shell32.lib >nul || exit /b 1
	obj\tests\%%~nf.exe || exit /b 1
)
exit /b 0
