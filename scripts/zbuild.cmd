@echo off
REM Build the Zephyr app without remembering -s/-d/-b.
REM Usage:
REM   scripts\zbuild.cmd            incremental
REM   scripts\zbuild.cmd pristine   full rebuild (after prj.conf / overlay changes)

set SRC=D:\PlatformIO\Projects\esp32s3_zephyr_panel
set BUILD=D:\zephyr-ws\build_panel
set BOARD=esp32s3_devkitm/esp32s3/procpu
set WEST=%LOCALAPPDATA%\Programs\Python\Python313\Scripts\west.exe

set PATHEXT=%PATHEXT%;.PY
set ZEPHYR_SDK_INSTALL_DIR=C:\zephyr-sdk-0.16.8
REM Empty value here breaks FindZephyr-sdk.cmake if() under CMake 4.x
set ZEPHYR_TOOLCHAIN_VARIANT=zephyr

cd /d D:\zephyr-ws

if /i "%1"=="pristine" (
    "%WEST%" build -b %BOARD% "%SRC%" -d "%BUILD%" -p always
) else (
    if exist "%BUILD%\CMakeCache.txt" (
        "%WEST%" build "%SRC%" -d "%BUILD%"
    ) else (
        "%WEST%" build -b %BOARD% "%SRC%" -d "%BUILD%"
    )
)
