@echo off
rem Builds probes\review\<name>.c as if it were a test (copied into tests\ for its local headers).
call "C:\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul 2>nul
cd /d "%~dp0..\.."
if not exist obj\review mkdir obj\review
call obj\review\srcvars.bat
copy /y probes\review\%1.c tests\zz_%1.c >nul
cl /nologo /std:c17 /MP /O2 /W3 /D_CRT_SECURE_NO_WARNINGS /DUNICODE /D_UNICODE /Isrc /Itests /Foobj\review\ tests\zz_%1.c %ENGINE% %PLAT% /Fe:obj\review\%1.exe user32.lib gdi32.lib gdiplus.lib ole32.lib oleaut32.lib windowscodecs.lib d3d11.lib d3dcompiler.lib d2d1.lib dwrite.lib shell32.lib > obj\review\%1.build.log 2>&1
set rc=%errorlevel%
del tests\zz_%1.c
if not %rc%==0 (type obj\review\%1.build.log & exit /b 1)
echo built obj\review\%1.exe
