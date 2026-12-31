@echo off
setlocal
set VSLANG=1033
rem TwinDeck unit tests (pure logic only). Usage: test.bat
where cl >nul 2>nul
if errorlevel 1 (
    call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul
)
cd /d "%~dp0"
if not exist build\tests mkdir build\tests
set CFLAGS=/nologo /std:c++17 /EHsc /W3 /utf-8 /DUNICODE /D_UNICODE /DNOMINMAX /Fobuild\tests\ /Fdbuild\tests\

cl %CFLAGS% tests\test_textdecode.cpp src\textdecode.cpp /Febuild\tests\test_textdecode.exe
if errorlevel 1 exit /b 1
cl %CFLAGS% tests\test_netlocations.cpp src\netlocations.cpp /Febuild\tests\test_netlocations.exe ^
 /link ole32.lib shell32.lib uuid.lib
if errorlevel 1 exit /b 1

cl %CFLAGS% tests\test_netprobe.cpp src\netprobe.cpp src\strutil.cpp /Febuild\tests\test_netprobe.exe ^
 /link user32.lib
if errorlevel 1 exit /b 1

cl %CFLAGS% /O2 tests\test_nameindex.cpp src\nameindex.cpp src\fs.cpp src\netprobe.cpp src\netlocations.cpp src\strutil.cpp ^
 /Febuild\tests\test_nameindex.exe /link user32.lib shell32.lib ole32.lib uuid.lib shlwapi.lib mpr.lib
if errorlevel 1 exit /b 1

cl %CFLAGS% /D_CRT_SECURE_NO_WARNINGS tests\test_shellmenu.cpp src\shellmenu.cpp src\shell.cpp src\render.cpp src\jobs.cpp src\i18n.cpp ^
 src\fs.cpp src\netprobe.cpp src\netlocations.cpp src\strutil.cpp /Febuild\tests\test_shellmenu.exe ^
 /link user32.lib gdi32.lib shell32.lib ole32.lib oleaut32.lib advapi32.lib shlwapi.lib comctl32.lib d3d11.lib dxgi.lib ^
 d2d1.lib dwrite.lib windowscodecs.lib dwmapi.lib uuid.lib propsys.lib mpr.lib
if errorlevel 1 exit /b 1

set FAILED=0
build\tests\test_textdecode.exe || set FAILED=1
build\tests\test_netlocations.exe || set FAILED=1
build\tests\test_netprobe.exe || set FAILED=1
build\tests\test_nameindex.exe || set FAILED=1
build\tests\test_shellmenu.exe || set FAILED=1
exit /b %FAILED%
