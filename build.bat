@echo off
REM AutoHub C++ build script (MSVC). Usage: build.bat [debug|release]
setlocal

set CONFIG=%1
if "%CONFIG%"=="" set CONFIG=release

set ROOT=%~dp0
if "%ROOT:~-1%"=="\" set ROOT=%ROOT:~0,-1%

set VCVARS="C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat"
if not exist %VCVARS% set VCVARS="C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
if not exist %VCVARS% set VCVARS="C:\Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
if not exist %VCVARS% (
    echo [ERROR] vcvars64.bat not found: %VCVARS%
    exit /b 1
)

call %VCVARS% >nul
if errorlevel 1 (
    echo [ERROR] vcvars64 failed
    exit /b 1
)

REM vcvars may change cwd; go back to project root
cd /d "%ROOT%"

if not exist build mkdir build

set SRCS=%ROOT%\src\main.cpp %ROOT%\src\worker_main.cpp %ROOT%\src\app_window.cpp %ROOT%\src\pixel_paint.cpp %ROOT%\src\mumu_display.cpp %ROOT%\build\mumu_display_s.c
midl /nologo /env x64 /robust /Oicf /client none /out "%ROOT%\build" "%ROOT%\src\mumu_display.idl"
if errorlevel 1 exit /b 1

REM Native Win32 GUI, zero third-party deps
REM /GL + /LTCG: whole-program optimization. Verified 2026-11-12 (docs\review-20261112-lighten.md):
REM identical warning set, byte-equal normalize probe, semantic-equal import + 6 CLI verbs; exe -3.9%.
REM /GR-: disable RTTI. Verified 2026-11-13 (r19): whole tree has ZERO dynamic_cast/typeid/type_info
REM usage, no third-party TUs; exe 1463296 -> 1455104 B (-8192 B, -0.56%) with identical gates 2/3/4.
REM Winsock 2 must precede windows.h in each TU for the IPv6 owner-PID table.
set CLFLAGS=/nologo /FIwinsock2.h /EHsc /std:c++17 /W3 /utf-8 /Fo:%ROOT%\build\ /Fe:%ROOT%\build\AutoHub.exe
set LINKFLAGS=/SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup gdi32.lib user32.lib shell32.lib winhttp.lib advapi32.lib msimg32.lib

if /i "%CONFIG%"=="debug" (
    set CLFLAGS=%CLFLAGS% /Zi /Od
    set LINKFLAGS=%LINKFLAGS% /DEBUG
) else (
    set CLFLAGS=%CLFLAGS% /O2 /GL /GR- /DNDEBUG
    set LINKFLAGS=/LTCG %LINKFLAGS%
)

echo [BUILD] config=%CONFIG%
rc /nologo /fo "%ROOT%\build\autohub.res" "%ROOT%\src\autohub.rc"
if errorlevel 1 (
    echo [ERROR] rc failed
    exit /b 1
)
cl %CLFLAGS% %SRCS% "%ROOT%\build\autohub.res" /link %LINKFLAGS% /OUT:%ROOT%\build\AutoHub.exe
if errorlevel 1 (
    echo [ERROR] build failed
    exit /b 1
)
echo [OK] %ROOT%\build\AutoHub.exe
exit /b 0
