@echo off
rem Clears Windows' thumbnail cache so every thumbnail is made again - for
rem example after installing jxl-thumb, to replace the ones Windows made before.
rem Explorer closes for a moment (the cache files are open while it runs).
rem All thumbnails are rebuilt on the next browse, not only .jxl ones.
rem Windows' tools are called by full path: a bare name is looked for next to
rem this file first.
setlocal EnableExtensions DisableDelayedExpansion
echo This restarts Explorer and deletes thumbcache_*.db in
echo "%LOCALAPPDATA%\Microsoft\Windows\Explorer"
"%SystemRoot%\System32\choice.exe" /m "Continue"
if errorlevel 2 exit /b 1

"%SystemRoot%\System32\taskkill.exe" /f /im explorer.exe >nul
"%SystemRoot%\System32\timeout.exe" /t 2 /nobreak >nul
del /f /q "%LOCALAPPDATA%\Microsoft\Windows\Explorer\thumbcache_*.db" >nul 2>&1
set "LEFT="
if exist "%LOCALAPPDATA%\Microsoft\Windows\Explorer\thumbcache_*.db" set "LEFT=1"
start "" "%SystemRoot%\explorer.exe"
if defined LEFT (
    echo Some cache files were in use and stayed. Sign out and back in, then run
    echo this again, or use Disk Cleanup and tick "Thumbnails".
) else (
    echo Thumbnail cache cleared.
)
echo.
pause
exit /b 0
