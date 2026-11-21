@echo off
rem Review run: build (incl. tools\check), every gate + UI replays, then the full fuzz sweep. Logs in obj\.
cd /d "%~dp0..\.."
call "%~dp0..\..\build.bat" > obj\review_build.log 2>&1
echo build exit %errorlevel% >> obj\review_build.log
call tools\run_all_gates.bat
set CPHOTO_FULL_SWEEP=1
obj\tests\test_cache_fuzz.exe > obj\review_sweep.log 2>&1
echo sweep exit %errorlevel% >> obj\review_sweep.log
