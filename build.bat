@echo off
rem Builds BD Recorder with the MSVC Build Tools (x64). Same setup as BD DPI.
rem   build\BDRecorder.exe          the app (tray, hotkeys, settings)
rem   build\bdrec-cli.exe           engine test tool
rem   build\mp4_verify.exe          recording checker
rem   dist\BD-Recorder-Setup.exe    per-user installer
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
if not exist dist mkdir dist
set CF=/nologo /O1 /MT /GS- /GR- /EHs-c- /W3 /std:c++17 /utf-8 /DUNICODE /D_UNICODE /D_CRT_SECURE_NO_WARNINGS /D_HAS_EXCEPTIONS=0
set LIBS=d3d11.lib dxgi.lib mfplat.lib mfuuid.lib mfreadwrite.lib evr.lib avrt.lib ole32.lib oleaut32.lib user32.lib shell32.lib dwmapi.lib windowsapp.lib wmcodecdspuuid.lib mmdevapi.lib

set ENGINE=src\common\log.cpp src\settings\settings.cpp src\hwdetect\hwdetect.cpp src\capture\dup_capture.cpp src\capture\window_list.cpp src\gpu_convert\gpu_convert.cpp src\encoder\h264_util.cpp src\encoder\hw_encoder.cpp src\audio\audio_source.cpp src\audio\aac_encoder.cpp src\mux\mp4_writer.cpp src\recorder\recorder.cpp

rem engine (no exceptions) and window capture (C++/WinRT needs exceptions; nothing throws out of it)
cl %CF% /c /Fobuild\obj\ %ENGINE% || exit /b 1
rem voice cleanup runs on every mic sample: optimised for speed (measured 0.13 % CPU on an i5-4570)
cl %CF:/O1=/O2% /fp:fast /c /Fobuild\obj\voice_fx.obj src\audio\voice_fx.cpp || exit /b 1
rem RNNoise v0.1.1 (Xiph, BSD-3, third_party\rnnoise): AI noise reduction for the mic
cl /nologo /O2 /fp:fast /MT /GS- /W1 /D_USE_MATH_DEFINES /Ithird_party\rnnoise\include /c /Fobuild\obj\ third_party\rnnoise\src\denoise.c third_party\rnnoise\src\rnn.c third_party\rnnoise\src\rnn_data.c third_party\rnnoise\src\pitch.c third_party\rnnoise\src\kiss_fft.c third_party\rnnoise\src\celt_lpc.c || exit /b 1
cl /nologo /O1 /MT /GS- /EHsc /W3 /std:c++20 /utf-8 /DUNICODE /D_UNICODE /c /Fobuild\obj\wgc_capture.obj src\capture\wgc_capture.cpp || exit /b 1
set OBJS=build\obj\log.obj build\obj\settings.obj build\obj\hwdetect.obj build\obj\dup_capture.obj build\obj\window_list.obj build\obj\gpu_convert.obj build\obj\h264_util.obj build\obj\hw_encoder.obj build\obj\audio_source.obj build\obj\aac_encoder.obj build\obj\voice_fx.obj build\obj\denoise.obj build\obj\rnn.obj build\obj\rnn_data.obj build\obj\pitch.obj build\obj\kiss_fft.obj build\obj\celt_lpc.obj build\obj\mp4_writer.obj build\obj\recorder.obj build\obj\wgc_capture.obj

cl %CF% /Fobuild\obj\ src\cli\bdrec_cli.cpp %OBJS% /Fe:build\bdrec-cli.exe /link /SUBSYSTEM:CONSOLE /OPT:REF /OPT:ICF %LIBS% || exit /b 1
cl /nologo /O1 /MT /W3 /utf-8 /DUNICODE /D_UNICODE /Fobuild\obj\ tools\verify\mp4_verify.cpp /Fe:build\mp4_verify.exe /link /SUBSYSTEM:CONSOLE >nul || exit /b 1
cl /nologo /O1 /MT /W3 /utf-8 /DUNICODE /D_UNICODE /Fobuild\obj\ tools\verify\avsync_flash.cpp /Fe:build\avsync_flash.exe /link /SUBSYSTEM:WINDOWS >nul || exit /b 1
cl /nologo /O1 /MT /W3 /utf-8 /DUNICODE /D_UNICODE /Fobuild\obj\ tools\verify\gpu_load.cpp /Fe:build\gpu_load.exe /link /SUBSYSTEM:CONSOLE >nul || exit /b 1
cl /nologo /O2 /MT /W3 /utf-8 /DUNICODE /D_UNICODE /Fobuild\obj\ tools\verify\spectrum.cpp /Fe:build\spectrum.exe /link /SUBSYSTEM:CONSOLE >nul || exit /b 1
cl /nologo /O2 /fp:fast /MT /W3 /utf-8 /DUNICODE /D_UNICODE /Fobuild\obj\ tools\verify\voice_offline.cpp build\obj\voice_fx.obj build\obj\denoise.obj build\obj\rnn.obj build\obj\rnn_data.obj build\obj\pitch.obj build\obj\kiss_fft.obj build\obj\celt_lpc.obj /Fe:build\voice_offline.exe /link /SUBSYSTEM:CONSOLE >nul || exit /b 1

if exist src\app\app.cpp (
  rc /nologo /fo build\obj\app.res src\app\app.rc || exit /b 1
  cl %CF% /Fobuild\obj\ src\app\app.cpp src\app\perf.cpp %OBJS% build\obj\app.res /Fe:build\BDRecorder.exe /link /SUBSYSTEM:WINDOWS /OPT:REF /OPT:ICF /MANIFEST:EMBED /MANIFESTUAC:"level='asInvoker' uiAccess='false'" %LIBS% gdiplus.lib winmm.lib comdlg32.lib pdh.lib winhttp.lib uuid.lib gdi32.lib advapi32.lib || exit /b 1
)
if exist src\setup\setup.cpp (
  rc /nologo /fo build\obj\setup.res src\setup\setup.rc || exit /b 1
  cl %CF% /Fobuild\obj\ src\setup\setup.cpp build\obj\setup.res /Fe:dist\BD-Recorder-Setup.exe /link /SUBSYSTEM:WINDOWS /OPT:REF /OPT:ICF /MANIFEST:EMBED /MANIFESTUAC:"level='asInvoker' uiAccess='false'" user32.lib gdi32.lib shell32.lib ole32.lib gdiplus.lib advapi32.lib || exit /b 1
)

echo.
echo Done.
exit /b 0
