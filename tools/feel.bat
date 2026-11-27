@echo off
call "C:\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul 2>nul
cd /d "%~dp0.."
if not exist obj\review mkdir obj\review
findstr /b /c:"set ENGINE=" /c:"set PLAT=" build.bat > obj\review\srcvars.bat
call obj\review\srcvars.bat
cl /nologo /std:c17 /MP /O2 /W3 /we4013 /D_CRT_SECURE_NO_WARNINGS /DUNICODE /D_UNICODE /Isrc /Foobj\review\ probes\feel.c %ENGINE% %PLAT% /Fe:obj\review\feel.exe user32.lib gdi32.lib gdiplus.lib ole32.lib oleaut32.lib windowscodecs.lib d3d11.lib d3dcompiler.lib d2d1.lib dwrite.lib shell32.lib > obj\review\feel.build.log 2>&1 || (type obj\review\feel.build.log & exit /b 1)
if "%1"=="matrix" (
	for %%f in (E:\cphoto-stress\matrix\P*.pcc) do obj\review\feel.exe "%%f" 6144
) else (
	obj\review\feel.exe %*
)
