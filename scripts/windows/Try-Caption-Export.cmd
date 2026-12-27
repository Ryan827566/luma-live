@echo off
setlocal
call "%~dp0Try-Transcript-Find.cmd" --captions
exit /b %errorlevel%
