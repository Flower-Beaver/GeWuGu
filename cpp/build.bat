@echo off
setlocal
cd /d "%~dp0"

rem ---- locate MSVC (skip if cl.exe already in PATH, e.g. GitHub Actions / Dev Prompt) ----
where cl >nul 2>&1
if not errorlevel 1 goto :msvc_ready

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
set "VSDIR="
if exist "%VSWHERE%" (
  for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -prerelease -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
)
if "%VSDIR%"=="" if exist "D:\Microsoft Visual Studio\2026" set "VSDIR=D:\Microsoft Visual Studio\2026"
if "%VSDIR%"=="" (
  echo [build] Visual Studio C++ build tools not found
  exit /b 1
)
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 (
  echo [build] vcvars64.bat failed
  exit /b 1
)
:msvc_ready

if not exist build mkdir build

rem ---- verify web frontend exists (embedded into exe via app.rc) ----
if not exist "..\web\index.html" (
  echo [build] missing ..\web\index.html
  exit /b 1
)

rem ---- auto-fetch WebView2 NuGet SDK if not present locally ----
if not exist "packages\webview2-4022\build\native\x64\WebView2LoaderStatic.lib" (
  echo [build] Downloading Microsoft.Web.WebView2 SDK 1.0.4022.49...
  if not exist packages mkdir packages
  powershell -NoProfile -ExecutionPolicy Bypass -Command "$ErrorActionPreference='Stop'; $ProgressPreference='SilentlyContinue'; [Net.ServicePointManager]::SecurityProtocol=[Net.SecurityProtocolType]::Tls12; Invoke-WebRequest -UseBasicParsing -Uri 'https://www.nuget.org/api/v2/package/Microsoft.Web.WebView2/1.0.4022.49' -OutFile 'packages\wv2.zip'; Expand-Archive -Force 'packages\wv2.zip' 'packages\webview2-4022'; Remove-Item -Force 'packages\wv2.zip'"
  if errorlevel 1 (
    echo [build] Failed to download WebView2 SDK
    exit /b 1
  )
)

rc /nologo /fo build\app.res src\app.rc
if errorlevel 1 (
  echo [build] rc failed
  exit /b 1
)

cl /nologo /std:c++17 /EHsc /O2 /utf-8 /DUNICODE /D_UNICODE ^
  /Fo:build\ ^
  /I"packages\webview2-4022\build\native\include" ^
  /Fe:"build\gewugu.exe" ^
  src\main.cpp src\engine.cpp build\app.res ^
  "packages\webview2-4022\build\native\x64\WebView2LoaderStatic.lib" ^
  user32.lib gdi32.lib ole32.lib oleaut32.lib shell32.lib advapi32.lib psapi.lib pdh.lib shlwapi.lib ^
  /link /SUBSYSTEM:WINDOWS
if errorlevel 1 (
  echo [build] compile failed
  exit /b 1
)

powershell -NoProfile -Command "Copy-Item -Force 'build\gewugu.exe' ('..\' + [char]0x9E3D + [char]0x5C4B + [char]0x5495 + '.exe')"
if errorlevel 1 (
  echo [build] copy output exe failed
  exit /b 1
)
echo [build] OK
exit /b 0
