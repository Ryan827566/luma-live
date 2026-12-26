@echo off
setlocal
cd /d "%~dp0..\.." || exit /b 1
if /i not "%CD:~0,2%"=="D:" exit /b 1
set "TEMP=%CD%\output\codex-temp"
set "TMP=%TEMP%"
set "PYTHONDONTWRITEBYTECODE=1"
if not exist "%TEMP%\" mkdir "%TEMP%" || exit /b 1
echo LumaLive - local test only. Do not enter real credentials.
echo Preparing two trial windows. Leave them alone until both are ready.
"C:\Python314\python.exe" -B "%~dp0run_contact_pair.py" %*
if errorlevel 1 (
    echo Trial failed. Check the evidence folder printed above.
    if "%~1"=="" pause
    exit /b 1
)
exit /b 0
