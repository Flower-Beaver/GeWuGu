@echo off
setlocal
cd /d "%~dp0"

where cl >nul 2>&1
if not errorlevel 1 goto :msvc_ready

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
set "VSDIR="
if exist "%VSWHERE%" (
  for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -prerelease -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
)
if "%VSDIR%"=="" if exist "D:\Microsoft Visual Studio\2026" set "VSDIR=D:\Microsoft Visual Studio\2026"
if "%VSDIR%"=="" (
  echo [test] Visual Studio C++ build tools not found
  exit /b 1
)
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 (
  echo [test] vcvars64.bat failed
  exit /b 1
)
:msvc_ready

if not exist build mkdir build

cl /nologo /std:c++17 /EHsc /O2 /utf-8 /DUNICODE /D_UNICODE ^
  /Fo:build\ ^
  /Fe:build\test_engine.exe ^
  tests\test_engine.cpp src\engine.cpp ^
  user32.lib gdi32.lib ole32.lib oleaut32.lib shell32.lib advapi32.lib psapi.lib pdh.lib shlwapi.lib ^
  /link /SUBSYSTEM:CONSOLE
if errorlevel 1 (
  echo [test] compile failed
  exit /b 1
)
build\test_engine.exe
exit /b %errorlevel%
