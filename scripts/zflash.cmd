@echo off
REM Flash the Zephyr image to 0x0 with esptool.
REM Equivalent to "west flash", but does not need the esptool submodule
REM inside hal_espressif.
REM
REM Usage: scripts\zflash.cmd [COM port]     (default COM5)

set ESPTOOL=%LOCALAPPDATA%\Programs\Python\Python313\Scripts\esptool.exe
set IMAGE=D:\zephyr-ws\build_panel\zephyr\zephyr.bin
set PORT=%~1
if "%PORT%"=="" set PORT=COM5

if not exist "%IMAGE%" (
    echo [zflash] missing %IMAGE%
    echo [zflash] build first: scripts\zbuild.cmd
    exit /b 1
)

"%ESPTOOL%" --chip esp32s3 -p %PORT% -b 460800 write-flash --flash-mode dio --flash-freq 80m --flash-size 8MB 0x0 "%IMAGE%"
