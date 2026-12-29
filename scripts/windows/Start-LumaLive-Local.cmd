@echo off
setlocal EnableExtensions DisableDelayedExpansion
set "ERRORLEVEL="
set "CD="
set "code=2"
pushd "%~dp0" >nul 2>&1
if errorlevel 1 goto no_folder
if /i not "%CD:~0,2%"=="D:" goto wrong_drive
set "mode="
if /i "%~1"=="--check" set "mode=--check"
if not "%~1"=="" if not defined mode goto usage
if not "%~2"=="" goto usage

for %%F in (
    ai-service\runtime\python.exe
    ai-service\runtime\python314.dll
    ai-service\runtime\python314.zip
    ai-service\runtime\python314._pth
    scripts\windows\run_local_client.py
    scripts\windows\bootstrap_local_postgres.py
    scripts\windows\manage_account_service.py
    scripts\windows\local_bundle_database.py
) do if not exist ".\%%F" (
    echo [LL-002] Missing %%F. Restore the complete local bundle.
    goto done
)

set "TEMP=%CD%\profile\temp"
set "TMP=%TEMP%"
if not exist "%TEMP%\" mkdir "%TEMP%" >nul 2>&1
if not exist "%TEMP%\" goto profile_error
if "%LUMA_LOCAL_REUSE_ONLY%"=="1" goto run
set "LOCALAPPDATA=%CD%\profile\Local"
set "APPDATA=%CD%\profile\Roaming"
for %%D in ("%LOCALAPPDATA%" "%APPDATA%") do (
    if not exist "%%~D\" mkdir "%%~D" >nul 2>&1
    if not exist "%%~D\" goto profile_error
)

:run
".\ai-service\runtime\python.exe" -B ".\scripts\windows\run_local_client.py" %mode%
set "code=%ERRORLEVEL%"
if not "%code%"=="0" echo LumaLive returned error %code%. See README.md for troubleshooting.
goto done

:profile_error
echo [LL-102] Cannot prepare profile\temp, profile\Local or profile\Roaming. Check write access and free space.
goto done

:usage
echo [LL-900] Usage: Start-LumaLive.cmd [--check]
goto done

:wrong_drive
popd
:no_folder
echo [LL-001] Open the complete local bundle from an accessible folder on drive D.
goto finish

:done
popd
:finish
if not "%code%"=="0" if not defined LUMALIVE_START_NONINTERACTIVE if not defined CI pause
exit /b %code%
