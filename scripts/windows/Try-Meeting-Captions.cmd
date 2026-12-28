@echo off
setlocal
call "%~dp0Try-Transcript-Find.cmd" --meeting-captions
exit /b %errorlevel%
