@echo off
rem Starts the newest packaged scrcpy_pro from dist\ (highest version number).
rem Arguments are passed on, e.g.  run.bat --self-test
setlocal
set "APP="
for /f "usebackq delims=" %%D in (`powershell -NoProfile -Command "Get-ChildItem -Directory -LiteralPath '%~dp0dist' -Filter 'scrcpy_pro-*-win64' | Where-Object { Test-Path (Join-Path $_.FullName 'scrcpy_pro.exe') } | Sort-Object { [version]($_.Name -replace '^scrcpy_pro-' -replace '-win64$') } | Select-Object -Last 1 -ExpandProperty FullName"`) do set "APP=%%D"
if not defined APP (
    echo No bundle found in "%~dp0dist". Build one with:
    echo   pwsh ./build.ps1 -NoTest
    echo   pwsh ./tools/deploy_windows.ps1
    exit /b 1
)
start "" "%APP%\scrcpy_pro.exe" %*
