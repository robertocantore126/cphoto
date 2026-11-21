@echo off
rem Builds probes\review\<name>.c against the engine (same source list as tools\perf.bat) into obj\review.
call "C:\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul 2>nul
cd /d "%~dp0..\.."
if not exist obj\review mkdir obj\review
findstr /b /c:"set ENGINE=" /c:"set PLAT=" tools\perf.bat > obj\review\srcvars.bat
call obj\review\srcvars.bat
cl /nologo /std:c17 /MP /O2 /Zi /W3 /we4013 /D_CRT_SECURE_NO_WARNINGS /DUNICODE /D_UNICODE /Isrc /Foobj\review\ probes\review\%1.c %ENGINE% %PLAT% /Fe:obj\review\%1.exe user32.lib gdi32.lib gdiplus.lib ole32.lib oleaut32.lib windowscodecs.lib d3d11.lib d3dcompiler.lib d2d1.lib dwrite.lib shell32.lib > obj\review\%1.build.log 2>&1 || (type obj\review\%1.build.log & exit /b 1)
echo built obj\review\%1.exe
