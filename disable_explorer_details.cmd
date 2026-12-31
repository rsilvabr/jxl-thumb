@echo off
rem Undoes enable_explorer_details.cmd (only what it changed).
setlocal EnableExtensions DisableDelayedExpansion
rem A 32-bit program (some file managers) starts the 32-bit cmd.exe. There
rem System32 is SysWOW64, and its tools see other registry keys than Explorer
rem does. Sysnative is the real System32; only 32-bit programs see that name.
set "SYS=%SystemRoot%\System32"
if exist "%SystemRoot%\Sysnative\reg.exe" set "SYS=%SystemRoot%\Sysnative"
"%SYS%\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -ExecutionPolicy Bypass -File "%~dp0explorer_details.ps1" disable
set "RC=%ERRORLEVEL%"
pause
exit /b %RC%
