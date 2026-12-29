@echo off
setlocal
cd /d "%~dp0..\.." || exit /b 1
if /i not "%CD:~0,2%"=="D:" exit /b 1
set "TEMP=%CD%\output\codex-temp"
set "TMP=%TEMP%"
set "APPDATA=%TEMP%\caption-layout\roaming"
set "LOCALAPPDATA=%TEMP%\caption-layout\local"
for %%D in ("%APPDATA%" "%LOCALAPPDATA%") do if not exist "%%~D\" mkdir "%%~D" || exit /b 1
set "preview=%CD%\output\rtc-config-20261029\Release\luma_caption_preview.exe"
if not exist "%preview%" (
    echo Build the Release target luma_caption_preview first.
    exit /b 1
)
if /i "%~1"=="--speaker-change" (
    echo Offline meeting. Synthetic PCM and simulated recognition and translation. No microphone or network.
    echo Space: replacement, reconnect, finish speaking, restart. B: bilingual. Esc: close.
    "%preview%" --speaker-change
    if errorlevel 1 exit /b 1
    exit /b 0
)
if not "%~1"=="" exit /b 2
echo Offline caption layout. Space: 2/4/9 participants. B: bilingual. Esc: close.
"%preview%"
exit /b %errorlevel%
