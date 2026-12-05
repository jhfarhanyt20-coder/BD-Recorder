@echo off
rem Builds build\encoder_probe.exe (read-only PC probe: encoders, capture, GPU NV12, audio).
setlocal
cd /d "%~dp0\..\.."
where cl >nul 2>nul && goto :ready
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" goto :fallback
for /f "usebackq tokens=*" %%i in (`call "%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR goto :fallback
if exist "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>nul
:fallback
where cl >nul 2>nul || call "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul 2>nul
where cl >nul 2>nul || (echo Visual Studio C++ Build Tools not found. & exit /b 1)
:ready
if not exist build mkdir build
cl /nologo /O1 /MT /W3 /std:c++17 /utf-8 /DUNICODE /D_UNICODE /Fobuild\ tools\probe\encoder_probe.cpp /Fe:build\encoder_probe.exe /link /SUBSYSTEM:CONSOLE || exit /b 1
echo Done: build\encoder_probe.exe
