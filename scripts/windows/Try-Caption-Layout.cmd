@echo off
setlocal
cd /d "%~dp0..\.." || exit /b 1
if /i not "%CD:~0,2%"=="D:" exit /b 1
set "TEMP=%CD%\output\codex-temp\caption-layout"
set "TMP=%TEMP%"
set "APPDATA=%TEMP%\roaming"
set "LOCALAPPDATA=%TEMP%\local"
for %%D in ("%APPDATA%" "%LOCALAPPDATA%") do if not exist "%%~D\" mkdir "%%~D" || exit /b 1
set "preview=%CD%\output\rtc-config-20261029\Release\luma_caption_preview.exe"
if not exist "%preview%" (
    echo Build the Release target luma_caption_preview first.
    exit /b 1
)
echo Offline caption layout. Space: 2/4/9 participants. B: bilingual. Esc: close.
"%preview%"
exit /b %errorlevel%
