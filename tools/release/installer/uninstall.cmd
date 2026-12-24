@rem Copyright (c) 2026 D-Ogi
@rem SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
@echo off
rem amdgpu-wddm uninstaller. Example: uninstall.cmd -DryRun
rem Arguments pass through. Exit code 10 = this window handed over to an elevated one (UAC), which shows the result.
setlocal disabledelayedexpansion
set "AMDGPU_WDDM_LAUNCHER=%~f0"
set "AMDGPU_WDDM_LAUNCHER_FIXED="
set "AMDGPU_WDDM_PS1=%~dp0installer\uninstall.ps1"
setlocal enabledelayedexpansion
(
%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe -NoProfile -ExecutionPolicy Bypass -File "!AMDGPU_WDDM_PS1!" %*
set AMDGPU_WDDM_EXIT=!ERRORLEVEL!
if !AMDGPU_WDDM_EXIT!==10 (
  set AMDGPU_WDDM_EXIT=0
) else (
  echo.
  pause
)
rem The code of the removal (3010 or 1641 after a driver change, BD-093) reaches the caller.
for %%E in (!AMDGPU_WDDM_EXIT!) do (goto) 2>nul & cmd /c exit /b %%E
)
