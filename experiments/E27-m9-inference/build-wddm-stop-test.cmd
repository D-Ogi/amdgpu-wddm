@rem Copyright (c) 2026 D-Ogi
@rem SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
@echo off
if not defined BC250_ROOT set "BC250_ROOT=%~dp0..\..\.."
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" > NUL
set TEMP=%BC250_ROOT%\scratch\tmp
set TMP=%TEMP%
if not exist %BC250_ROOT%\scratch\m9\wddm-stop-test mkdir %BC250_ROOT%\scratch\m9\wddm-stop-test
cd /d %BC250_ROOT%\scratch\m9\wddm-stop-test
python %BC250_ROOT%\bc250-win\experiments\E27-m9-inference\generate-wddm-stop-test.py %BC250_ROOT%\scratch\m9\wddm-stop-before\wddm.c before.c
if errorlevel 1 exit /b 1
cl /nologo /W4 /WX /wd4505 /TC before.c /Fe:before.exe
if errorlevel 1 exit /b 1
before.exe
if not "%ERRORLEVEL%"=="1" exit /b 1
python %BC250_ROOT%\bc250-win\experiments\E27-m9-inference\generate-wddm-stop-test.py %BC250_ROOT%\bc250-win\driver\kmd\wddm.c after.c
if errorlevel 1 exit /b 1
cl /nologo /W4 /WX /TC after.c /Fe:after.exe
if errorlevel 1 exit /b 1
after.exe
