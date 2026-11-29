@echo off
REM Print the interesting part of the serial log.
REM Usage: scripts\zlog.cmd [COM port] [seconds]     (default COM5 8)

set PORT=%~1
if "%PORT%"=="" set PORT=COM5
set SECS=%~2
if "%SECS%"=="" set SECS=8

"%USERPROFILE%\.platformio\penv\Scripts\python.exe" -X utf8 "%~dp0seriallog.py" %PORT% %SECS%
