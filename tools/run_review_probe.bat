@echo off
rem Builds and runs probes\review_poster.c (the M2 Type commands) with the gate source list.
call "C:\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul 2>nul || exit /b 1
cd /d "%~dp0.."
call "%~dp0sources.bat"
if not exist obj\probes mkdir obj\probes
cl /nologo /std:c17 /MP /O2 /W3 /we4013 /D_CRT_SECURE_NO_WARNINGS /DUNICODE /D_UNICODE %INC% /Foobj\probes\ ^
	probes\review_poster.c %ENGINE% %PLAT% /Fe:obj\probes\review_poster.exe ^
	user32.lib gdi32.lib gdiplus.lib ole32.lib oleaut32.lib windowscodecs.lib d3d11.lib d3dcompiler.lib d2d1.lib dwrite.lib shell32.lib || exit /b 1
obj\probes\review_poster.exe
exit /b %ERRORLEVEL%
