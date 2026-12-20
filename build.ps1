# Windows build: MSVC environment (vcvars64) + CMake preset + build + ctest.
#   pwsh ./build.ps1                       configure, build, run every test
#   pwsh ./build.ps1 -Config debug         debug preset (build/win-debug)
#   pwsh ./build.ps1 -NoTest               configure + build only
#   pwsh ./build.ps1 -TestFilter decoder   run only the tests matching the regex (ctest -R)
# The SDK downloads (ffmpeg/, platform-tools-*/, scrcpy-server/) come from ./third_party, or, in a git
# worktree, from $env:SCRCPY_PRO_THIRD_PARTY (passed to CMake as SP_THIRD_PARTY_DIR). Never junction.
# Visual Studio is found with vswhere (any edition, or the Build Tools, with the C++ x64 tools); CMake
# is the one bundled with it, else the one on PATH. Qt is -QtDir, else $env:SCRCPY_PRO_QT_DIR, else
# $env:QTDIR, else the preset's C:/Qt/6.10.3/msvc2022_64 if present, else the newest C:/Qt/6.*/msvc*_64.
#Requires -Version 7
param(
    [ValidateSet("release", "debug")][string]$Config = "release",
    [switch]$NoTest,
    [string]$TestFilter = "",
    [string]$QtDir = ""
)
$ErrorActionPreference = "Stop"

# vcvars runs vswhere.exe from its own folder; put that folder on PATH so it is found even when
# NoDefaultCurrentDirectoryInExePath is set (otherwise cmd prints "'vswhere.exe' is not recognized").
$vsInstaller = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer'
$vswhere = Join-Path $vsInstaller 'vswhere.exe'
$vs = $null
if (Test-Path -LiteralPath $vswhere) {
    $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath |
        Select-Object -First 1
}
if (-not $vs) { $vs = 'C:\Program Files\Microsoft Visual Studio\18\Community' }   # fallback: the first build machine's
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
if (-not (Test-Path -LiteralPath $vcvars)) {
    throw "vcvars64.bat not found (looked in $vs): install Visual Studio or its Build Tools with the C++ x64 tools"
}
$cmakeBin = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin'
if (-not (Test-Path -LiteralPath (Join-Path $cmakeBin 'cmake.exe'))) {
    $onPath = Get-Command cmake.exe -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $onPath) { throw "CMake not found: neither bundled with $vs nor on PATH" }
    $cmakeBin = Split-Path $onPath.Source -Parent
}
$cmake = Join-Path $cmakeBin 'cmake.exe'
$ctest = Join-Path $cmakeBin 'ctest.exe'
$preset = "win-msvc-$Config"
$build = "build/win-$Config"

# Qt: CMakePresets.json names C:/Qt/6.10.3/msvc2022_64; a Qt found here is passed as -D and wins.
if (-not $QtDir) { $QtDir = "$env:SCRCPY_PRO_QT_DIR" }
if (-not $QtDir -and $env:QTDIR -and (Test-Path -LiteralPath (Join-Path $env:QTDIR 'lib/cmake/Qt6'))) {
    $QtDir = $env:QTDIR   # only a Qt 6: QTDIR often still names an old Qt 5
}
if (-not $QtDir -and -not (Test-Path -LiteralPath 'C:/Qt/6.10.3/msvc2022_64/lib/cmake/Qt6')) {
    $QtDir = Get-ChildItem -Path 'C:/Qt/6.*/msvc*_64' -Directory -ErrorAction SilentlyContinue |
        Where-Object { Test-Path -LiteralPath (Join-Path $_.FullName 'lib/cmake/Qt6') } |
        Sort-Object { [version]$_.Parent.Name } |
        Select-Object -Last 1 -ExpandProperty FullName
}
$qtArg = ""
if ($QtDir) {
    $QtDir = $QtDir.Replace('\', '/').TrimEnd('/')
    $qtArg = " `"-DCMAKE_PREFIX_PATH=$QtDir`""
    Write-Host "Qt: $QtDir"
}

# Same resolution as cmake/FindFFmpeg.cmake; an explicit env var wins because it is passed as -D.
$thirdPartyArg = ""
if ($env:SCRCPY_PRO_THIRD_PARTY) {
    $thirdParty = $env:SCRCPY_PRO_THIRD_PARTY.Replace('\', '/').TrimEnd('/')
    $thirdPartyArg = " `"-DSP_THIRD_PARTY_DIR=$thirdParty`""
    Write-Host "third_party: $thirdParty (from `$env:SCRCPY_PRO_THIRD_PARTY)"
} elseif (Test-Path -LiteralPath (Join-Path $PSScriptRoot 'third_party/ffmpeg')) {
    Write-Host "third_party: $((Join-Path $PSScriptRoot 'third_party').Replace('\', '/')) (source tree)"
} else {
    Write-Host "third_party: not found (no ./third_party/ffmpeg and `$env:SCRCPY_PRO_THIRD_PARTY unset)"
}

# CMake keeps the packages it found in its cache whatever prefix it is given next, so a build tree
# made with another Qt or third_party went on using the old one: forget them when the choice changed.
$forget = ""
$cacheFile = Join-Path $PSScriptRoot "$build/CMakeCache.txt"
if (Test-Path -LiteralPath $cacheFile) {
    $cached = @{}
    foreach ($line in Get-Content -LiteralPath $cacheFile) {
        if ($line -match '^(Qt6_DIR|SP_THIRD_PARTY_DIR):[A-Z]+=(.+)$') { $cached[$Matches[1]] = $Matches[2] }
    }
    $wantedQt = if ($QtDir) { $QtDir } else { 'C:/Qt/6.10.3/msvc2022_64' }   # the preset's
    if ($cached['Qt6_DIR'] -and -not "$($cached['Qt6_DIR'])/".StartsWith("$wantedQt/", [StringComparison]::OrdinalIgnoreCase)) {
        $forget += ' -U "Qt6*_DIR"'
    }
    if ($thirdPartyArg -and $cached['SP_THIRD_PARTY_DIR'] -and $cached['SP_THIRD_PARTY_DIR'] -ne $thirdParty) {
        $forget += ' -U "FFMPEG_*"'
    }
}

$cmd = "set `"PATH=$vsInstaller;%PATH%`" && call `"$vcvars`" >nul &&`"$cmake`" --preset $preset$forget$thirdPartyArg$qtArg && `"$cmake`" --build $build"
if (-not $NoTest) {
    if ($TestFilter) {
        $cmd += " && `"$ctest`" --test-dir $build --output-on-failure --timeout 180 --no-tests=error -R `"$TestFilter`""
    } else {
        $cmd += " && `"$cmake`" --build $build --target test_all"   # test_all runs ctest; tests carry their env
    }
}

Push-Location -LiteralPath $PSScriptRoot
try {
    cmd /c $cmd
    if ($LASTEXITCODE -ne 0) { throw "build failed ($LASTEXITCODE)" }
} finally {
    Pop-Location
}
