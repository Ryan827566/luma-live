@echo off
setlocal
call "%~dp0Try-Caption-Layout.cmd" --speaker-change
exit /b %errorlevel%
