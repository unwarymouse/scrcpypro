# Windows build: MSVC environment (vcvars64) + CMake preset + build + ctest.
#   pwsh ./build.ps1                       configure, build, run every test
#   pwsh ./build.ps1 -Config debug         debug preset (build/win-debug)
#   pwsh ./build.ps1 -NoTest               configure + build only
#   pwsh ./build.ps1 -TestFilter decoder   run only the tests matching the regex (ctest -R)
param(
    [ValidateSet("release", "debug")][string]$Config = "release",
    [switch]$NoTest,
    [string]$TestFilter = ""
)
$ErrorActionPreference = "Stop"

$vcvars = 'C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat'
$cmakeBin = 'C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin'
$cmake = Join-Path $cmakeBin 'cmake.exe'
$ctest = Join-Path $cmakeBin 'ctest.exe'
$preset = "win-msvc-$Config"
$build = "build/win-$Config"

# vcvars runs vswhere.exe from its own folder; put that folder on PATH so it is found even when
# NoDefaultCurrentDirectoryInExePath is set (otherwise cmd prints "'vswhere.exe' is not recognized").
$vsInstaller = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer'

$cmd = "set `"PATH=$vsInstaller;%PATH%`" && call `"$vcvars`" >nul &&`"$cmake`" --preset $preset && `"$cmake`" --build $build"
if (-not $NoTest) {
    if ($TestFilter) {
        $cmd += " && `"$ctest`" --test-dir $build --output-on-failure --timeout 180 --no-tests=error -R `"$TestFilter`""
    } else {
        $cmd += " && `"$cmake`" --build $build --target test_all"   # test_all runs ctest; tests carry their env
    }
}

Push-Location $PSScriptRoot
try {
    cmd /c $cmd
    if ($LASTEXITCODE -ne 0) { throw "build failed ($LASTEXITCODE)" }
} finally {
    Pop-Location
}
