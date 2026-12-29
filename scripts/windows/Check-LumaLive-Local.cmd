@echo off
setlocal EnableExtensions DisableDelayedExpansion
set "ERRORLEVEL="
set "CD="
set "code=2"
set "wait_for_key="
if not defined LUMALIVE_START_NONINTERACTIVE if not defined CI set "wait_for_key=1"
set "LUMALIVE_START_NONINTERACTIVE=1"
pushd "%~dp0" >nul 2>&1
if errorlevel 1 goto no_folder
if not exist ".\Start-LumaLive.cmd" (
    echo [LL-002] Missing Start-LumaLive.cmd. Restore the complete local bundle.
    goto done
)
echo Checking the existing login connection only. No services or client will be started.
call ".\Start-LumaLive.cmd" --check
set "code=%ERRORLEVEL%"
goto done

:no_folder
echo [LL-001] Cannot open the local bundle folder on drive D.
goto finish

:done
popd
:finish
if "%code%"=="0" (echo Check passed.) else echo Check failed. See README.md.
if defined wait_for_key pause
exit /b %code%
