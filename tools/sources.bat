@echo off
rem The one engine and platform source list (docs\RULES.md 6): build.bat test and
rem both gate runners call this file, so layer directories are declared here once.
rem Warnings that are bugs in C: no prototype, no return value, uninitialized, wrong pointer kind, a pointer cut to
rem 32 bits, printf arguments that do not match, the address of a local returned, a size or shift out of range.
set BUGS=/we4013 /we4700 /we4701 /we4703 /we4715 /we4716 /we4047 /we4024 /we4133 /we4311 /we4312 /we4473 /we4474 /we4477 /we4172 /we4789 /we4293
set INC=/Isrc /Isrc\base /Isrc\raster /Isrc\doc /Isrc\paint /Isrc\ops /Isrc\compose /Isrc\io /Isrc\engine /Isrc\plat /Isrc\ui
set ENGINE=src\base\*.c src\raster\*.c src\doc\*.c src\paint\*.c src\ops\*.c src\compose\*.c src\io\*.c src\engine\*.c src\ui\gui_live.c src\ui\menu_catalog*.c
set PLAT=src\plat\*.c src\trace\*.c
set ALL_SRC=src\base\*.c src\trace\*.c src\raster\*.c src\doc\*.c src\paint\*.c src\ops\*.c src\compose\*.c src\io\*.c src\engine\*.c src\plat\*.c src\ui\*.c
