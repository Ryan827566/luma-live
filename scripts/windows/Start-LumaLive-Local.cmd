@echo off
setlocal EnableExtensions DisableDelayedExpansion
pushd "%~dp0" >nul 2>&1
if errorlevel 1 exit /b 2
if /i not "%CD:~0,2%"=="D:" goto failed
set "TEMP=%CD%\profile\temp"
set "TMP=%TEMP%"
if not exist "%TEMP%\" mkdir "%TEMP%"
if not exist "%TEMP%\" goto failed
if "%LUMA_LOCAL_REUSE_ONLY%"=="1" goto run
set "LOCALAPPDATA=%CD%\profile\Local"
set "APPDATA=%CD%\profile\Roaming"
if not exist "%LOCALAPPDATA%\" mkdir "%LOCALAPPDATA%"
if not exist "%APPDATA%\" mkdir "%APPDATA%"
:run
if /i "%~1"=="--check" goto check
".\ai-service\runtime\python.exe" -B ".\scripts\windows\run_local_client.py"
goto done
:check
".\ai-service\runtime\python.exe" -B ".\scripts\windows\run_local_client.py" --check
:done
set "code=%ERRORLEVEL%"
if "%code%"=="0" (popd & exit /b 0)
:failed
echo LumaLive could not start. See README.md for local service checks.
popd
if not defined LUMALIVE_START_NONINTERACTIVE if not defined CI pause
exit /b 1
