@echo off
rem Generate ref.mkv / p5.mkv / p5_nol1.mkv into tools\dvgen\out (or the folder given as %1)
setlocal
cd /d "%~dp0"
if "%FFMPEG_ROOT%"=="" set "FFMPEG_ROOT=C:\ffmpeg\ffmpeg-master-latest-win64-gpl-shared"
if not exist bin\dvgen.exe call "%~dp0build.bat" || exit /b 1
set "OUT=%~1"
if "%OUT%"=="" set "OUT=%~dp0out"
if not exist "%OUT%" mkdir "%OUT%"
set "PATH=%FFMPEG_ROOT%\bin;%PATH%"
"%~dp0bin\dvgen.exe" "%OUT%"
