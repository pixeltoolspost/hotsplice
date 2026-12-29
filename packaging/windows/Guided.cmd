@echo off
rem SPDX-License-Identifier: GPL-3.0-only
setlocal
"%~dp0hotsplice.exe"
set "result=%errorlevel%"
pause
exit /b %result%
