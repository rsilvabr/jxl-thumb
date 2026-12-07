@echo off
rem Installs jxl-thumb for the current user: copies jxl_thumb.dll to
rem %LOCALAPPDATA%\jxl-thumb and registers it under HKCU. No admin rights.
rem Ends with "Press any key" so a double-click leaves the result readable.
setlocal

set "SRC=%~dp0jxl_thumb.dll"
if not exist "%SRC%" set "SRC=%~dp0build\jxl_thumb.dll"
if not exist "%SRC%" goto :no_dll
set "DEST=%LOCALAPPDATA%\jxl-thumb"
if not exist "%DEST%" mkdir "%DEST%"
if not exist "%DEST%" (
    echo Could not create the folder %DEST%.
    goto :fail
)

rem Explorer may still hold the old DLL: a loaded DLL cannot be overwritten
rem but can be renamed. Leftovers from earlier updates are removed when free.
del /q "%DEST%\*.old" >nul 2>&1
if exist "%DEST%\jxl_thumb.dll" move /y "%DEST%\jxl_thumb.dll" "%DEST%\jxl_thumb.dll.%RANDOM%.old" >nul
copy /y "%SRC%" "%DEST%\jxl_thumb.dll" >nul
if errorlevel 1 (
    echo Could not copy jxl_thumb.dll to %DEST%.
    goto :fail
)
regsvr32 /s "%DEST%\jxl_thumb.dll"
if errorlevel 1 (
    echo regsvr32 could not register %DEST%\jxl_thumb.dll ^(error %ERRORLEVEL%^).
    goto :fail
)

echo jxl-thumb installed in %DEST%
echo New thumbnails use it now. Thumbnails Windows already cached stay as they
echo are until the cache is cleared - see clear_thumbnail_cache.cmd.
if exist "%~dp0explorer_details.ps1" powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0explorer_details.ps1" hint
set "RC=0"
goto :end

:no_dll
echo jxl_thumb.dll not found next to install.cmd or in build\.
set "RC=1"
goto :end
:fail
echo INSTALL FAILED
set "RC=1"
:end
echo.
pause
exit /b %RC%
