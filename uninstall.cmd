@echo off
rem Removes jxl-thumb for the current user. Windows goes back to the thumbnail
rem handler it had before (e.g. the Microsoft JPEG XL extension, or the one of
rem another program that install.cmd noted).
rem Ends with "Press any key" so a double-click leaves the result readable.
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
set "CLSID=HKCU\Software\Classes\CLSID\{%OURS%}"
set "NOTE=HKCU\Software\jxl-thumb"
set "DEST=%LOCALAPPDATA%\jxl-thumb"
set "RC=0"

rem No answer from reg.exe (a policy can forbid it) is not "nothing is there".
set "BLIND=1"
for /f "delims=" %%l in ('""%REG%" query "HKCU\Software" >nul 2>&1 && echo read"') do if "%%l"=="read" set "BLIND="
set "FOUND=%BLIND%"
if exist "%DEST%" set "FOUND=1"
"%REG%" query "%CLSID%" >nul 2>&1 && set "FOUND=1"
call :read_handler
if /i "%NOW%"=="%OURS%" set "FOUND=1"
set "PREV="
for /f "tokens=2 delims={}" %%g in ('""%REG%" query "%NOTE%" /v PreviousThumbnailHandler 2>nul"') do set "PREV=%%g"
if defined PREV set "FOUND=1"
if not defined FOUND (
    echo jxl-thumb is not installed for this user: nothing to remove.
    goto :end
)

set "UNREG="
if exist "%DEST%\jxl_thumb.dll" "%SYS%\regsvr32.exe" /u /s "%DEST%\jxl_thumb.dll" && set "UNREG=1"

rem Without the DLL (deleted by hand, damaged) regsvr32 removes nothing: what is
rem left goes here, the same keys the DLL removes.
call :read_handler
if /i "%NOW%"=="%OURS%" "%REG%" delete "%HANDLER%" /f >nul 2>&1
"%REG%" query "%CLSID%" >nul 2>&1 && "%REG%" delete "%CLSID%" /f >nul 2>&1
call :delete_if_empty "HKCU\Software\Classes\.jxl\ShellEx"
call :delete_if_empty "HKCU\Software\Classes\.jxl"

call :read_handler
set "LEFT="
if defined BLIND if not defined UNREG set "LEFT=1"
if /i "%NOW%"=="%OURS%" set "LEFT=1"
"%REG%" query "%CLSID%" >nul 2>&1 && set "LEFT=1"
if defined LEFT (
    echo jxl-thumb could NOT be unregistered: its registry keys are still there, or
    echo could not be read.
    if exist "%DEST%" echo Its folder was left in place: "%DEST%"
    set "RC=1"
    goto :end
)

rem Another program's handler goes back only when nothing took its place since,
rem and only while that program is there: a handler without its program would
rem leave .jxl files with no thumbnail at all. (A 32-bit one counts: it serves
rem 32-bit file managers.)
if not defined PREV goto :folder
if defined NOW goto :forget
"%REG%" query "HKCR\CLSID\{%PREV%}" >nul 2>&1 || "%REG%" query "HKCR\Wow6432Node\CLSID\{%PREV%}" >nul 2>&1
if errorlevel 1 (
    echo The thumbnail handler that was there before, "{%PREV%}",
    echo is no longer on this PC: it was not put back.
    goto :forget
)
"%REG%" add "%HANDLER%" /ve /t REG_SZ /d "{%PREV%}" /f >nul 2>&1
call :read_handler
if /i not "%NOW%"=="%PREV%" (
    echo The thumbnail handler that was there before, "{%PREV%}",
    echo could NOT be put back. Run uninstall.cmd again to retry.
    set "RC=1"
    goto :folder
)
echo The thumbnail handler that was there before is back: "{%PREV%}"
:forget
"%REG%" delete "%NOTE%" /v PreviousThumbnailHandler /f >nul 2>&1

:folder
call :delete_if_empty "%NOTE%"
rd /s /q "%DEST%" >nul 2>&1
if exist "%DEST%" (
    echo jxl-thumb is unregistered. Explorer still has the DLL open, so the folder
    echo "%DEST%"
    echo could not be deleted yet - delete it after a sign-out.
) else (
    echo jxl-thumb removed.
)
if defined BLIND (
    echo reg.exe gave no answer: if install.cmd noted another program's thumbnail
    echo handler, it was not put back. Run uninstall.cmd again once reg.exe works.
)
"%REG%" query "%NOTE%\ExplorerDetails" >nul 2>&1 && echo The photo details in Explorer stay on: disable_explorer_details.cmd undoes them.
:end
echo.
pause
exit /b %RC%

rem NOW = the CLSID (without braces) of this user's thumbnail handler for .jxl.
rem The key's own line of reg's answer holds the IID in braces: not a handler.
:read_handler
set "NOW="
for /f "tokens=2 delims={}" %%g in ('""%REG%" query "%HANDLER%" /ve 2>nul"') do if /i not "%%g"=="%IID%" set "NOW=%%g"
exit /b

rem Deletes a key only when it was read to the end ("read" comes after reg's own
rem lines) and holds nothing: other programs keep entries there too. No line at
rem all means that nothing was read, not that the key is empty.
:delete_if_empty
set "EMPTY="
for /f "delims=" %%l in ('""%REG%" query "%~1" 2>nul && echo read"') do if "%%l"=="read" (set "EMPTY=1") else exit /b
if not defined EMPTY exit /b
"%REG%" delete "%~1" /f >nul 2>&1
exit /b
