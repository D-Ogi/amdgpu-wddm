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
"%USB%\nagi-usb\nagi-winpe.exe" --usb "%USB%"
exit /b %ERRORLEVEL%
