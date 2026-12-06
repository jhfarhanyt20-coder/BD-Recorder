@echo off
rem Builds and runs the unit tests for the pure parts (exit code 0 = passed):
rem   settings / presets / tier detection / hotkeys / file names / letterbox math / SPS-PPS, and the replay ring buffer.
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
:ready
if not exist build\tobj mkdir build\tobj
cl /nologo /O1 /W3 /std:c++17 /utf-8 /DUNICODE /D_UNICODE /D_CRT_SECURE_NO_WARNINGS /Fobuild\tobj\ tests\settings_test.cpp src\settings\settings.cpp src\encoder\h264_util.cpp /Fe:build\settings_test.exe /link /SUBSYSTEM:CONSOLE user32.lib >nul || exit /b 1
build\settings_test.exe || exit /b 1
cl /nologo /O1 /W3 /std:c++17 /utf-8 /DUNICODE /D_UNICODE /Fobuild\tobj\ tests\replay_test.cpp /Fe:build\replay_test.exe /link /SUBSYSTEM:CONSOLE >nul || exit /b 1
build\replay_test.exe || exit /b 1
cl /nologo /O2 /fp:fast /W3 /std:c++17 /utf-8 /Fobuild\tobj\ tests\voice_test.cpp src\audio\voice_fx.cpp third_party\rnnoise\src\denoise.c third_party\rnnoise\src\rnn.c third_party\rnnoise\src\rnn_data.c third_party\rnnoise\src\pitch.c third_party\rnnoise\src\kiss_fft.c third_party\rnnoise\src\celt_lpc.c /D_USE_MATH_DEFINES /Ithird_party\rnnoise\include /Fe:build\voice_test.exe /link /SUBSYSTEM:CONSOLE >nul || exit /b 1
build\voice_test.exe
