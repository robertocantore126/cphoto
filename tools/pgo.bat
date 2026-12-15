@echo off
rem X6.2: Profile-Guided Optimisation (PGO) build for cphoto.exe.
rem Instruments with /GL + /GENPROFILE, trains on headless llm-selftest, then relinks with /USEPROFILE.
setlocal
call "C:\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul 2>nul
if errorlevel 1 (echo VC build tools not found & exit /b 1)
cd /d "%~dp0.."
call tools\sources.bat
if not exist obj\pgo mkdir obj\pgo
del /q obj\pgo\*.pgd obj\pgo\*.pgc obj\pgo\*.obj 2>nul

echo [PGO 1/3] Compiling with /GL /O2...
cl /nologo /std:c17 /MP /O2 /GL /W3 /we4013 /D_CRT_SECURE_NO_WARNINGS /DUNICODE /D_UNICODE /Isrc ^
	/Foobj\pgo\ src\*.c src\trace\*.c /c
if errorlevel 1 exit /b 1

echo [PGO 2/3] Linking instrumented cphoto_pgo.exe (/GENPROFILE)...
link /nologo /LTCG /SUBSYSTEM:WINDOWS /GENPROFILE:PGD=obj\pgo\cphoto.pgd /OUT:obj\pgo\cphoto_pgo.exe obj\pgo\*.obj ^
	user32.lib gdi32.lib comdlg32.lib shell32.lib gdiplus.lib ole32.lib oleaut32.lib windowscodecs.lib d3d11.lib d3dcompiler.lib d2d1.lib dwrite.lib shcore.lib dwmapi.lib
if errorlevel 1 exit /b 1

echo [PGO 2/3] Training on headless llm-selftest...
start "" /wait obj\pgo\cphoto_pgo.exe --llm-selftest obj\pgo\selftest.txt
if errorlevel 1 exit /b 1

echo [PGO 3/3] Linking PGO-optimised cphoto.exe (/USEPROFILE)...
link /nologo /LTCG /SUBSYSTEM:WINDOWS /USEPROFILE:PGD=obj\pgo\cphoto.pgd /OUT:cphoto.exe obj\pgo\*.obj ^
	user32.lib gdi32.lib comdlg32.lib shell32.lib gdiplus.lib ole32.lib oleaut32.lib windowscodecs.lib d3d11.lib d3dcompiler.lib d2d1.lib dwrite.lib shcore.lib dwmapi.lib
if errorlevel 1 exit /b 1
echo PGO build complete: cphoto.exe
