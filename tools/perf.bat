@echo off
rem Build and run the scenario bench (M0 P0.2) and check wall-clock budgets & baseline.
call "C:\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul 2>nul || exit /b 1
cd /d "%~dp0.."
call "%~dp0sources.bat"
if not exist obj\probes mkdir obj\probes
cl /nologo /std:c17 /MP /O2 /W3 /we4013 /D_CRT_SECURE_NO_WARNINGS /DUNICODE /D_UNICODE /Isrc /Foobj\probes\ probes\bench_scenarios.c %ENGINE% %PLAT% /Fe:obj\probes\bench_scenarios.exe user32.lib gdi32.lib gdiplus.lib ole32.lib oleaut32.lib windowscodecs.lib d3d11.lib d3dcompiler.lib d2d1.lib dwrite.lib shell32.lib >nul || exit /b 1
if "%1"=="" (
	obj\probes\bench_scenarios.exe --mixed 512 1024 1200 --json obj\perf_run.json || exit /b 1
	python tools\perf_check.py obj\perf_run.json
) else (
	obj\probes\bench_scenarios.exe %*
)
