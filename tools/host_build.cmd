@echo off
rem Builds host (PC) tools/tests with MSVC. Usage: tools\host_build.cmd <out.exe> <sources...>
call "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul
set OUT=%1
shift
set SRCS=
:loop
if "%~1"=="" goto build
set SRCS=%SRCS% %1
shift
goto loop
:build
if not exist build\host mkdir build\host
cl /nologo /std:c++20 /O2 /EHsc /W3 /wd4244 /wd4267 /wd4305 /D_CRT_SECURE_NO_WARNINGS /Isrc /Fobuild\host\ /Fe%OUT% %SRCS% /link ws2_32.lib
