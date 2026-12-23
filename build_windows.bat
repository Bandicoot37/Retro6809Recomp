@echo off
setlocal
cd /d "%~dp0"
where cl >nul 2>nul
if not errorlevel 1 goto msvc
where g++ >nul 2>nul
if not errorlevel 1 goto mingw
echo [ERREUR] Aucun compilateur C++ detecte.
echo Ouvrir "x64 Native Tools Command Prompt for VS" ou installer MinGW-w64.
exit /b 1
:msvc
cl /nologo /std:c++17 /EHsc /O2 /MT /W4 /Fe:Retro6809Recomp.exe recomp.cpp user32.lib gdi32.lib
if errorlevel 1 exit /b 1
goto test
:mingw
g++ -std=c++17 -O2 -Wall -Wextra -Wpedantic -static recomp.cpp -o Retro6809Recomp.exe -lgdi32 -luser32
if errorlevel 1 exit /b 1
:test
Retro6809Recomp.exe --selftest > selftest-windows.txt
set TEST_RESULT=%ERRORLEVEL%
type selftest-windows.txt
exit /b %TEST_RESULT%
