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
cl /nologo /std:c++17 /EHsc /W3 /utf-8 /DUNICODE /D_UNICODE /DNOMINMAX /Fobuild\tests\ /Fdbuild\tests\ ^
 tests\test_textdecode.cpp src\textdecode.cpp /Febuild\tests\test_textdecode.exe
if errorlevel 1 exit /b 1
build\tests\test_textdecode.exe
