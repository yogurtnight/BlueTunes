@echo off
title BlueTunes v0.6.0-beta installer
rem BlueTunes installer for Windows. Double-click it.
rem Made for older and newer Chromatic boards, with stock firmware, ChroMagic
rem or an earlier BlueTunes: it writes everything
rem BlueTunes needs (ESP32 firmware, partition table, FPGA file).
rem To name the port yourself: install-bluetunes.bat COM4
setlocal
cd /d "%~dp0"

echo.
echo  BlueTunes v0.6.0-beta installer
echo  ==============================
echo  1. Turn the Chromatic on and connect it to this computer by USB.
echo  2. Close ChroMagician, MR Updater and any serial monitor.
echo.
pause

rem Tools: the ones in this folder, else ChroMagician's.
set "TOOLS=%~dp0tools"
if not exist "%TOOLS%\esptool.exe" set "TOOLS=%LOCALAPPDATA%\Programs\ChroMagician\app\firmware\tools"
if not exist "%TOOLS%\esptool.exe" goto :no_tools
if not exist "%TOOLS%\openFPGALoader.exe" goto :no_tools

rem Check that the Chromatic is reachable before writing anything.
echo.
echo Looking for the Chromatic...
"%TOOLS%\openFPGALoader.exe" --cable gwu2x --detect > "%TEMP%\bluetunes-detect.txt" 2>&1
findstr /i /c:"GW5A-25" /c:"1281b" "%TEMP%\bluetunes-detect.txt" > nul
if errorlevel 1 goto :no_chromatic

set "PORT=%~1"
if not "%PORT%"=="" goto :have_port
rem The Chromatic's serial port is USB device 374E:0101 (the same check ChroMagician uses).
for /f "usebackq delims=" %%p in (`powershell -NoProfile -Command "$p = @(Get-CimInstance Win32_PnPEntity | Where-Object { $_.DeviceID -like '*VID_374E&PID_0101*' } | ForEach-Object { if ($_.Name -match '\((COM\d+)\)') { $Matches[1] } }); if ($p.Count -eq 1) { $p[0] }"`) do set "PORT=%%p"
if not "%PORT%"=="" goto :have_port
rem Otherwise the only serial port there is.
for /f "usebackq delims=" %%p in (`powershell -NoProfile -Command "$p = [System.IO.Ports.SerialPort]::GetPortNames(); if ($p.Count -eq 1) { $p[0] }"`) do set "PORT=%%p"
:have_port
rem Still not known: esptool tries each serial port until it finds the ESP32.
set "PORTARG="
if not "%PORT%"=="" set "PORTARG=--port %PORT%"
if "%PORT%"=="" set "PORT=its serial port"

echo Found it. Installing BlueTunes on %PORT%.
echo Keep the Chromatic on and connected until this finishes.
echo.
echo [1/2] ESP32 firmware...
"%TOOLS%\esptool.exe" --chip esp32 %PORTARG% --baud 460800 --before default_reset --after hard_reset write_flash --flash_mode dio --flash_freq 40m --flash_size 4MB 0x1000 files\bootloader.bin 0x8000 files\partition-table.bin 0x10000 files\bluetunes-mcu.bin
if errorlevel 1 goto :failed
echo.
echo [2/2] FPGA file (takes a minute or two)...
"%TOOLS%\openFPGALoader.exe" --cable gwu2x --write-flash --verify --reset files\bluetunes-fpga-18.53.fs
if errorlevel 1 goto :failed_fpga
echo.
echo  Installed! One last check, which also shows which board your Chromatic has:
echo  1. Leave the cable in, and turn the Chromatic off and on.
echo  2. Press MENU, so the settings or the home menu is on its screen.
echo.
echo Waiting for the Chromatic (up to 2 minutes, or close this window to skip)...
set "CHECKPORT="
if /i "%PORT:~0,3%"=="COM" set "CHECKPORT=-Port %PORT%"
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\check-chromatic.ps1" %CHECKPORT% -Fpga 18.53
if errorlevel 3 goto :no_answer
if errorlevel 2 goto :wrong_fpga
if errorlevel 1 goto :no_answer
echo.
echo  All done. Have fun! The music player is in the AUDIO tab, and the menu's language
echo  is in the first tab, HOME, under Language.
echo.
pause
exit /b 0

:no_answer
echo.
echo  BlueTunes was written without errors; only this last check got no answer.
echo  If the Chromatic starts and its menu has an AUDIO tab, all is well.
echo.
pause
exit /b 0

:wrong_fpga
echo.
echo  The Chromatic is still running another FPGA file. Turn it off, take the batteries
echo  out for a minute, and look again. If games don't start, run this installer again.
echo.
pause
exit /b 1

:no_tools
echo.
echo The installer's tools folder is missing. Unzip the whole download (right-click the zip,
echo Extract All) and run install-bluetunes.bat from the unzipped folder.
echo.
pause
exit /b 1

:no_chromatic
echo.
echo Couldn't reach the Chromatic. Nothing was changed.
echo  - Is it turned on and connected by USB (a data cable, not charge-only)?
echo  - Are ChroMagician and MR Updater closed?
echo  - First time on this computer? Install the Chromatic's USB drivers by following
echo    ModRetro's MR Updater setup: https://support.modretro.com/en_us/chromatic-firmware-updater-ryhoYnzCx
echo Then run the installer again. Details:
type "%TEMP%\bluetunes-detect.txt"
echo.
pause
exit /b 1

:failed
echo.
echo Writing the ESP32 firmware stopped with an error (see above). The FPGA wasn't touched.
echo Check the USB cable, close anything else using the Chromatic, and run the installer again.
echo.
pause
exit /b 1

:failed_fpga
echo.
echo Writing the FPGA file stopped with an error (see above). Run the installer again:
echo BlueTunes needs both parts. (Until then, games may start a few seconds late.)
echo.
pause
exit /b 1
