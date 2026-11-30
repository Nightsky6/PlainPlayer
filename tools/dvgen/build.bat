@echo off
rem Build dvgen.exe (Dolby Vision profile 5 test-clip generator) into tools\dvgen\bin
rem FFmpeg dev package: set FFMPEG_ROOT to override (default = same path as PlainPlayer.vcxproj)
setlocal
cd /d "%~dp0"
if "%FFMPEG_ROOT%"=="" set "FFMPEG_ROOT=C:\ffmpeg\ffmpeg-master-latest-win64-gpl-shared"
if exist "%FFMPEG_ROOT%\include\libavcodec\avcodec.h" goto ffmpeg_ok
echo [dvgen] FFmpeg headers not found under "%FFMPEG_ROOT%". Set FFMPEG_ROOT.
exit /b 1
:ffmpeg_ok

rem --- find the MSVC compiler (already in PATH, or locate Visual Studio via vswhere) ---
where cl >nul 2>nul
if not errorlevel 1 goto cl_ok
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" goto no_vs
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR goto no_vs
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>nul
where cl >nul 2>nul
if not errorlevel 1 goto cl_ok
:no_vs
echo [dvgen] Visual Studio C++ compiler not found. Run from an "x64 Native Tools" prompt.
exit /b 1
:cl_ok

if not exist bin mkdir bin
cl /nologo /std:c++17 /EHsc /O2 /utf-8 /W3 dvgen.cpp /Fo"bin\\" /Fe"bin\dvgen.exe" /I "%FFMPEG_ROOT%\include" /link /LIBPATH:"%FFMPEG_ROOT%\lib" avcodec.lib avformat.lib avutil.lib
if errorlevel 1 exit /b 1
echo [dvgen] built bin\dvgen.exe
