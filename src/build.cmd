@echo off
setlocal
set VCVARS="C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars32.bat"
if not exist %VCVARS% (
  echo [ERROR] vcvars32.bat not found
  exit /b 1
)
call %VCVARS% >nul 2>&1
cd /d "%~dp0"
if not exist out mkdir out

echo === resources ===
rc /nologo /fo out\app.res app.rc
if errorlevel 1 goto :fail

echo === JPShim.dll ===
cl /nologo /O2 /MT /W3 /utf-8 /LD shim.c /link /OUT:"out\JPShim.dll" /MACHINE:X86 /RELEASE kernel32.lib user32.lib gdi32.lib
if errorlevel 1 goto :fail

echo === StartJP.exe ===
cl /nologo /O2 /MT /W3 /utf-8 launcher.c out\app.res /link /OUT:"out\StartJP.exe" /SUBSYSTEM:WINDOWS /MACHINE:X86 /RELEASE kernel32.lib user32.lib shell32.lib ole32.lib uuid.lib
if errorlevel 1 goto :fail

echo === JPTest.exe (self check tool) ===
cl /nologo /O2 /MT /W3 /utf-8 /D_CRT_SECURE_NO_WARNINGS test.c /link /OUT:"out\JPTest.exe" /SUBSYSTEM:CONSOLE /MACHINE:X86 kernel32.lib shell32.lib ole32.lib
if errorlevel 1 goto :fail

echo === DONE ===
dir /b out
exit /b 0

:fail
echo.
echo [BUILD FAILED]
exit /b 1
