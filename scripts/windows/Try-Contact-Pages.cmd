@echo off
setlocal
cd /d "%~dp0..\.." || exit /b 1
if /i not "%CD:~0,2%"=="D:" exit /b 1
set "TEMP=%CD%\output\codex-temp"
set "TMP=%TEMP%"
set "PYTHONDONTWRITEBYTECODE=1"
if not exist "%TEMP%\" mkdir "%TEMP%" || exit /b 1
echo LumaLive - offline contacts. Please wait for page 1. Do not enter real credentials.
"C:\Python314\python.exe" -B -E -s "%~dp0run_contact_pages.py" %*
if errorlevel 1 (
    echo Unable to finish. Check the evidence directory printed above.
    if "%~1"=="" pause
    exit /b 1
)
exit /b 0
