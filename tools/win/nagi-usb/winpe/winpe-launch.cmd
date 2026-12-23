@rem Copyright (c) 2026 D-Ogi
@rem SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
@echo off
setlocal
set "USB=%~1"
if "%USB%"=="" set "USB=%~d0"
echo Starting Nagi WinPE Deployer from %USB%\nagi-usb\nagi-winpe.exe ...
if not exist "%USB%\nagi-usb\nagi-winpe.exe" (
    echo ERROR: %USB%\nagi-usb\nagi-winpe.exe not found.
    pause
    exit /b 1
)
"%USB%\nagi-usb\nagi-winpe.exe" --usb "%USB%" %2 %3 %4 %5 %6 %7 %8 %9
set "RC=%ERRORLEVEL%"
if not "%RC%"=="0" (
    echo.
    echo Nagi WinPE Deployer exited with code %RC%.
    echo %* | find /i "--unattended" >nul 2>&1
    if errorlevel 1 pause
)
exit /b %RC%
