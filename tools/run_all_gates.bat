@echo off
rem Runs every gate (run_one_gate.bat test_name runs one) without stopping at the first failure; log in obj\gates_all.log.
rem Opt-in PSB gate inputs on Rob's PC.
call "C:\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul 2>nul
set CPHOTO_PSB=C:\Users\39389\Downloads\weird-1.psb
set CPHOTO_PSB_REF=E:\ps-psb\weird-1-flat.psd
set CPHOTO_PSB_SCRATCH=E:\
cd /d "%~dp0.."
call "%~dp0sources.bat"
if not exist obj\tests mkdir obj\tests
echo start > obj\gates_all.log
for %%f in (tests\test_*.c) do (
	cl /nologo /std:c17 /MP /O2 /W3 /we4013 /D_CRT_SECURE_NO_WARNINGS /DUNICODE /D_UNICODE %INC% /Foobj\tests\ %%f %ENGINE% %PLAT% /Fe:obj\tests\%%~nf.exe user32.lib gdi32.lib gdiplus.lib ole32.lib oleaut32.lib windowscodecs.lib d3d11.lib d3dcompiler.lib d2d1.lib dwrite.lib shell32.lib >nul || echo BUILD_FAIL %%~nf >> obj\gates_all.log
	obj\tests\%%~nf.exe >> obj\gates_all.log 2>&1 || echo GATE_FAIL %%~nf >> obj\gates_all.log
)
if exist cphoto.exe (
	for %%r in (tests\interactions\*.rec) do (
		.\cphoto.exe --replay-check "%%r" >> obj\gates_all.log 2>&1 || echo GATE_FAIL %%~nr >> obj\gates_all.log
	)
)
echo ALL_DONE >> obj\gates_all.log
