@echo off
rem SPDX-License-Identifier: GPL-3.0-only
setlocal
if not exist "%~dp0agent\hotsplice_agent.py" (
    echo Agent setup is unavailable in this build.
    exit /b 1
)
py -3 -c "import sys; sys.exit(sys.version_info < (3, 11))"
if errorlevel 1 (
    echo Install Python 3.11 or newer with the Python Launcher, then rerun hotsplice-agent setup from your media folder.
    exit /b 1
)
py -3 "%~dp0agent\hotsplice_agent.py" --hotsplice "%~dp0hotsplice.exe" %*
exit /b %errorlevel%
