@echo off
rem Installs jxl-thumb for the current user: copies jxl_thumb.dll to
rem %LOCALAPPDATA%\jxl-thumb and registers it under HKCU. No admin rights.
rem Ends with "Press any key" so a double-click leaves the result readable.
rem Paths are printed in quotes: a user folder may hold ( ) or an ampersand.
rem Windows' tools are called by full path: a bare name is looked for next to
rem this file first.
setlocal EnableExtensions DisableDelayedExpansion
rem A 32-bit program (some file managers) starts the 32-bit cmd.exe. There
rem System32 is SysWOW64, and its tools see other registry keys than Explorer
rem does. Sysnative is the real System32; only 32-bit programs see that name.
set "SYS=%SystemRoot%\System32"
if exist "%SystemRoot%\Sysnative\reg.exe" set "SYS=%SystemRoot%\Sysnative"
rem for /f runs its command through ComSpec: with a wrong one no answer of reg.exe
rem arrives. (System32 on purpose: a 64-bit cmd.exe would not find Sysnative.)
set "ComSpec=%SystemRoot%\System32\cmd.exe"
set "REG=%SYS%\reg.exe"
set "IID=e357fccd-a995-4576-b01f-234630154e96"
set "OURS=EF830030-FBD6-4B62-BFD4-0DBD590D6135"
set "HANDLER=HKCU\Software\Classes\.jxl\ShellEx\{%IID%}"
set "NOTE=HKCU\Software\jxl-thumb"

set "SRC=%~dp0jxl_thumb.dll"
if not exist "%SRC%" set "SRC=%~dp0build\jxl_thumb.dll"
if not exist "%SRC%" goto :no_dll
set "DEST=%LOCALAPPDATA%\jxl-thumb"
set "KEPT="
if not exist "%DEST%" mkdir "%DEST%"
if not exist "%DEST%" (
    echo Could not create the folder "%DEST%".
    goto :fail
)

rem Explorer may still hold the old DLL: a loaded DLL cannot be overwritten
rem but can be renamed. Leftovers from earlier updates are removed when free.
rem When a later step fails the old DLL gets its name back (:fail): the registry
rem still points at it.
del /q "%DEST%\*.old" >nul 2>&1
set "OLD=%DEST%\jxl_thumb.dll.%RANDOM%.old"
if exist "%DEST%\jxl_thumb.dll" move /y "%DEST%\jxl_thumb.dll" "%OLD%" >nul && set "KEPT=1"
copy /y "%SRC%" "%DEST%\jxl_thumb.dll" >nul
if errorlevel 1 (
    echo Could not copy jxl_thumb.dll to "%DEST%".
    goto :fail
)

rem The thumbnail handler another program registered for this user is noted, so
rem uninstall.cmd can put it back. Over jxl-thumb itself the first note stays,
rem and also when no handler is there: the noted one may still wait to go back.
rem The key's own line of reg's answer holds the IID in braces: not a handler.
rem No answer from reg.exe (a policy can forbid it) is not "nothing is there".
set "BLIND=1"
for /f "delims=" %%l in ('""%REG%" query "HKCU\Software" >nul 2>&1 && echo read"') do if "%%l"=="read" set "BLIND="
set "PREV="
for /f "tokens=2 delims={}" %%g in ('""%REG%" query "%HANDLER%" /ve 2>nul"') do if /i not "%%g"=="%IID%" set "PREV=%%g"
if /i "%PREV%"=="%OURS%" goto :register
if not defined PREV goto :register
"%REG%" add "%NOTE%" /v PreviousThumbnailHandler /t REG_SZ /d "{%PREV%}" /f >nul
if errorlevel 1 (
    echo Another program's thumbnail handler could not be noted, so it was left alone.
    goto :fail
)

:register
"%SYS%\regsvr32.exe" /s "%DEST%\jxl_thumb.dll"
if errorlevel 1 (
    echo regsvr32 could not register "%DEST%\jxl_thumb.dll" ^(error %ERRORLEVEL%^).
    goto :fail
)

echo jxl-thumb installed in "%DEST%"
if defined PREV if /i not "%PREV%"=="%OURS%" (
    echo It takes the place of another program's thumbnail handler, "{%PREV%}".
    echo uninstall.cmd puts that one back.
)
if defined BLIND (
    echo reg.exe gave no answer: if another program's thumbnail handler was there,
    echo jxl-thumb took its place and could not note it for uninstall.cmd.
)
echo New thumbnails use it now. Thumbnails Windows already cached stay as they
echo are until the cache is cleared - see clear_thumbnail_cache.cmd.
if exist "%~dp0explorer_details.ps1" "%SYS%\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -ExecutionPolicy Bypass -File "%~dp0explorer_details.ps1" hint
set "RC=0"
goto :end

:no_dll
echo jxl_thumb.dll not found next to install.cmd or in build\.
set "RC=1"
goto :end
:fail
if defined KEPT move /y "%OLD%" "%DEST%\jxl_thumb.dll" >nul && echo The jxl_thumb.dll that was there before is back in its folder.
echo INSTALL FAILED
set "RC=1"
:end
echo.
pause
exit /b %RC%
