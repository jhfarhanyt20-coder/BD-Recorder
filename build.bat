@echo off
rem Builds BD Recorder with the MSVC Build Tools (x64). Same setup as BD DPI.
rem   build\bdrec-cli.exe   engine test tool (M1)
setlocal
cd /d "%~dp0"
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
if not exist build\obj mkdir build\obj
set CF=/nologo /O1 /MT /GS- /GR- /EHs-c- /W3 /std:c++17 /utf-8 /DUNICODE /D_UNICODE /D_CRT_SECURE_NO_WARNINGS /D_HAS_EXCEPTIONS=0
set LIBS=d3d11.lib dxgi.lib mfplat.lib mfuuid.lib mfreadwrite.lib evr.lib avrt.lib ole32.lib oleaut32.lib user32.lib shell32.lib

set ENGINE=src\common\log.cpp src\settings\settings.cpp src\hwdetect\hwdetect.cpp src\capture\dup_capture.cpp src\gpu_convert\gpu_convert.cpp src\encoder\h264_util.cpp src\encoder\hw_encoder.cpp src\mux\mp4_writer.cpp src\recorder\recorder.cpp

cl %CF% /Fobuild\obj\ %ENGINE% src\cli\bdrec_cli.cpp /Fe:build\bdrec-cli.exe /link /SUBSYSTEM:CONSOLE /OPT:REF /OPT:ICF %LIBS% || exit /b 1

echo.
echo Done:  build\bdrec-cli.exe
exit /b 0
