@echo off
rem Starts the newest packaged scrcpy_pro from dist\ (highest version number).
rem Arguments are passed on, e.g.  run.bat --self-test
setlocal
set "APP="
rem The folder reaches PowerShell through the environment (an apostrophe in it would end a quoted
rem string) and only the bundle's ASCII name comes back (cmd reads the output in the OEM code page).
rem PowerShell by its full path: cmd would run a powershell.exe from the current folder first.
set "SP_DIST=%~dp0dist"
for /f "usebackq delims=" %%D in (`%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe -NoProfile -Command "Get-ChildItem -Directory -LiteralPath $env:SP_DIST -Filter 'scrcpy_pro-*-win64' | Where-Object { Test-Path -LiteralPath (Join-Path $_.FullName 'scrcpy_pro.exe') } | Sort-Object { [version]($_.Name -replace '^scrcpy_pro-' -replace '-win64$') } | Select-Object -Last 1 -ExpandProperty Name"`) do set "APP=%SP_DIST%\%%D"
if not defined APP (
    echo No bundle found in "%~dp0dist". Build one with:
    echo   pwsh ./build.ps1 -NoTest
    echo   pwsh ./tools/deploy_windows.ps1
    exit /b 1
)
rem The checks print to stdout and answer with the exit code; scrcpy_pro.exe is a GUI program, so
rem its output only shows when redirected, and "start" would drop both.
if /i "%~1"=="--self-test" goto check
if /i "%~1"=="--audio-test" goto check
start "" "%APP%\scrcpy_pro.exe" %*
exit /b 0

:check
set "OUT=%TEMP%\scrcpy_pro-check-%RANDOM%.txt"
"%APP%\scrcpy_pro.exe" %* > "%OUT%"
set "RC=%ERRORLEVEL%"
type "%OUT%"
del "%OUT%" 2>nul
exit /b %RC%
