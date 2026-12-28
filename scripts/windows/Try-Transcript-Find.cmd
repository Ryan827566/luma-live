@echo off
setlocal
cd /d "%~dp0..\.." || exit /b 1
if /i not "%CD:~0,2%"=="D:" exit /b 1
set "TEMP=%CD%\output\codex-temp"
set "TMP=%TEMP%"
set "APPDATA=%TEMP%\transcript-sample\roaming"
set "LOCALAPPDATA=%TEMP%\transcript-sample\local"
for %%D in ("%APPDATA%" "%LOCALAPPDATA%") do if not exist "%%~D\" mkdir "%%~D" || exit /b 1
set "sample=%CD%\output\rtc-config-20261029\Release\luma_transcript_panel_tests.exe"
if not exist "%sample%" (
    echo Build the Release target luma_transcript_panel_tests first.
    exit /b 1
)
if /i "%~1"=="--meeting-captions" (
    echo Offline meeting. Choose WebVTT or SRT to save plain text after confirmation.
    "%sample%" --meeting-captions
    if errorlevel 1 exit /b 1
    exit /b 0
)
if /i "%~1"=="--captions" (
    echo Offline captions. Choose WebVTT or SRT to save plain text after confirmation.
    "%sample%" --captions
    if errorlevel 1 exit /b 1
    exit /b 0
)
if /i "%~1"=="--verify" (
    "%sample%"
    if errorlevel 1 exit /b 1
    exit /b 0
)
if not "%~1"=="" exit /b 2
echo Offline sample. Search for Launch. Close the sample window when finished.
"%sample%" --sample
if errorlevel 1 exit /b 1
exit /b 0
