@echo off
setlocal
set ROOT=%~dp0..
set VCVARS="C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat"
if not exist %VCVARS% set VCVARS="C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
call %VCVARS% >nul
cd /d "%ROOT%"
cl /nologo /EHsc /std:c++17 /W3 /utf-8 /Fo:%ROOT%\build\ /Fe:%ROOT%\build\pixel_paint_test.exe %ROOT%\tests\pixel_paint_test.cpp %ROOT%\src\pixel_paint.cpp /link gdiplus.lib user32.lib gdi32.lib
exit /b %ERRORLEVEL%
