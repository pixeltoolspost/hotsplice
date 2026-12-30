@echo off
rem SPDX-License-Identifier: GPL-3.0-only
setlocal DisableDelayedExpansion
if not exist "%~dp0agent\hotsplice_agent.py" (
    echo Agent setup is unavailable in this build.
    exit /b 1
)
rem Use known Python Launcher install paths. A bare command can search the media folder.
set "launcher="
call :candidate "%SystemRoot%\py.exe"
if not defined launcher call :candidate "%LOCALAPPDATA%\Programs\Python\Launcher\py.exe"
if not defined launcher call :candidate "%LOCALAPPDATA%\Microsoft\WindowsApps\py.exe"
if not defined launcher (
    echo Install Python 3.11 or newer with the Python Launcher outside the media folder.
    echo You can also run the companion script with an absolute path to Python.
    exit /b 1
)
"%launcher%" -3 -I "%~dp0agent\hotsplice_agent.py" --hotsplice "%~dp0hotsplice.exe" %*
exit /b %errorlevel%

:candidate
if /i not "%~1"=="%~f1" exit /b 0
if not exist "%~f1" exit /b 0
for %%I in ("%~dp1.") do set "parent=%%~fI"
:ancestor
if /i "%parent%"=="%CD%" exit /b 0
for %%I in ("%parent%\..") do set "up=%%~fI"
if /i "%parent%"=="%up%" (
    set "launcher=%~f1"
    exit /b 0
)
set "parent=%up%"
goto ancestor
