# Windows bundle: a self-contained folder + zip that runs from a minimal PATH.
#   pwsh ./build.ps1                          build first; this script deploys the existing build
#   pwsh ./tools/deploy_windows.ps1           -> dist/scrcpy_pro-<version>-win64/ and dist/scrcpy_pro-<version>-win64.zip
#   pwsh ./tools/deploy_windows.ps1 -Config debug -OutDir out
#
# Layout: scrcpy_pro.exe, adb/ and scrcpy-server/ (cmake --install, cmake/BundleTools.cmake), the Qt
# runtime (windeployqt) plus platforms/qoffscreen.dll for headless runs, the five FFmpeg DLLs, the VC++
# runtime (release only), LICENSE, THIRD_PARTY_NOTICES.txt and licenses/. Any missing input is fatal.
#Requires -Version 7
param(
    [ValidateSet("release", "debug")][string]$Config = "release",
    [string]$OutDir = "dist"
)
$ErrorActionPreference = "Stop"
Set-StrictMode -Version Latest

$root = Split-Path $PSScriptRoot -Parent

function Fail([string]$message) { throw "deploy_windows: $message" }

function Require([string]$path, [string]$what) {
    if (-not (Test-Path -LiteralPath $path)) { Fail "$what missing: $path" }
    return (Resolve-Path -LiteralPath $path).Path
}

function Invoke-Checked([string]$program, [string[]]$arguments) {
    & $program @arguments
    if ($LASTEXITCODE -ne 0) { Fail "$(Split-Path $program -Leaf) failed with exit code $LASTEXITCODE" }
}

function Match-One([string]$file, [string]$pattern, [string]$what) {
    $hit = Select-String -LiteralPath $file -Pattern $pattern | Select-Object -First 1
    if (-not $hit) { Fail "$what not found in $file" }
    return $hit.Matches[0].Groups[1].Value
}

# ── inputs ───────────────────────────────────────────────────────────────────
$version = Match-One (Join-Path $root 'CMakeLists.txt') 'project\(\s*scrcpy_pro\s+VERSION\s+([0-9.]+)' 'project(scrcpy_pro VERSION ...)'
$serverVersion = Match-One (Join-Path $root 'core/include/sp/Version.h') 'kServerVersion = "([0-9.]+)"' 'kServerVersion'

$build = Join-Path $root "build/win-$Config"
$cache = Require (Join-Path $build 'CMakeCache.txt') "configured build (run: pwsh ./build.ps1 -Config $Config)"
$builtExe = Require (Join-Path $build 'app/scrcpy_pro.exe') "built executable (run: pwsh ./build.ps1 -Config $Config)"
$cmake = Require (Match-One $cache '^CMAKE_COMMAND:INTERNAL=(.+)$' 'CMAKE_COMMAND') 'cmake'
$qtRoot = Require (Join-Path (Match-One $cache '^Qt6_DIR:PATH=(.+)$' 'Qt6_DIR') '../../..') 'Qt root'
$windeployqt = Require (Join-Path $qtRoot 'bin/windeployqt.exe') 'windeployqt'
$qoffscreen = Require (Join-Path $qtRoot 'plugins/platforms/qoffscreen.dll') 'Qt offscreen platform plugin'

# The FFmpeg the build linked against (cmake/FindFFmpeg.cmake): <source>/third_party/ffmpeg, or the
# shared $env:SCRCPY_PRO_THIRD_PARTY one in a git worktree, which has no third_party/ of its own.
$ffmpegRoot = Require (Match-One $cache '^FFMPEG_ROOT:PATH=(.+)$' 'FFMPEG_ROOT') 'FFmpeg root'
$ffmpegDlls = foreach ($name in 'avcodec-62', 'avformat-62', 'avutil-60', 'swscale-9', 'swresample-6') {
    Require (Join-Path $ffmpegRoot "bin/$name.dll") 'FFmpeg DLL'
}
$ffmpegLicense = Require (Join-Path $ffmpegRoot 'LICENSE.txt') 'FFmpeg licence'

# Release bundles carry the VC++ runtime app-locally so they do not need the redistributable installed.
$crtDlls = @()
if ($Config -eq 'release') {
    $vswhere = Require (Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe') 'vswhere'
    $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (-not $vs) { Fail 'no Visual Studio with the C++ x64 tools found by vswhere' }
    $redist = Get-ChildItem -LiteralPath (Require (Join-Path $vs 'VC/Redist/MSVC') 'VC++ redist folder') -Directory |
        Where-Object { $_.Name -match '^\d+\.\d+\.\d+$' } | Sort-Object { [version]$_.Name } -Descending |
        ForEach-Object { Get-ChildItem -LiteralPath (Join-Path $_.FullName 'x64') -Directory -Filter 'Microsoft.VC*.CRT' -ErrorAction SilentlyContinue } |
        Select-Object -First 1
    if (-not $redist) { Fail "no x64 Microsoft.VC*.CRT folder below $vs/VC/Redist/MSVC" }
    $crtDlls = @(Get-ChildItem -LiteralPath $redist.FullName -Filter '*.dll' | ForEach-Object FullName)
    if ($crtDlls.Count -eq 0) { Fail "no DLLs in $($redist.FullName)" }
}

# ── stage ────────────────────────────────────────────────────────────────────
$dist = [IO.Path]::GetFullPath($(if ([IO.Path]::IsPathRooted($OutDir)) { $OutDir } else { Join-Path $root $OutDir }))
$name = "scrcpy_pro-$version-win64"
$stage = Join-Path $dist $name
$zip = Join-Path $dist "$name.zip"
# Launching a previous bundle leaves its adb server running from <stage>/adb, which locks the folder.
$running = @(Get-Process -ErrorAction SilentlyContinue | Where-Object {
    $_.Path -and $_.Path.StartsWith("$stage\", [StringComparison]::OrdinalIgnoreCase) })
if ($running.Count -gt 0) {
    Fail ("previous bundle still running ({0}); stop it first, e.g. `"$stage\adb\adb.exe`" kill-server" -f
          (($running | ForEach-Object { "$($_.Name) $($_.Id)" }) -join ', '))
}
foreach ($old in $stage, $zip) {
    if (Test-Path -LiteralPath $old) { Remove-Item -LiteralPath $old -Recurse -Force }
}
New-Item -ItemType Directory -Force $dist | Out-Null

Write-Host "== cmake --install -> $stage"
Invoke-Checked $cmake @('--install', $build, '--prefix', $stage)
# cmake/BundleTools.cmake skips what third_party/ lacks; a bundle without it would not work.
foreach ($rel in 'scrcpy_pro.exe', 'adb/adb.exe', 'adb/AdbWinApi.dll', 'adb/AdbWinUsbApi.dll', 'adb/NOTICE.txt',
                 "scrcpy-server/scrcpy-server-v$serverVersion", 'LICENSE', 'THIRD_PARTY_NOTICES.txt',
                 'licenses/LGPL-3.0.txt', 'licenses/GPL-3.0.txt', 'licenses/Apache-2.0.txt') {
    Require (Join-Path $stage $rel) 'installed file (is third_party/ complete? reconfigure after adding it)' | Out-Null
}
$exe = Join-Path $stage 'scrcpy_pro.exe'
if ((Get-FileHash -LiteralPath $exe).Hash -ne (Get-FileHash -LiteralPath $builtExe).Hash) {
    Fail "installed exe differs from $builtExe (stale install?)"
}

Write-Host '== windeployqt'
Invoke-Checked $windeployqt @("--$Config", '--no-translations', '--no-system-d3d-compiler', '--no-compiler-runtime', $exe)
Copy-Item -LiteralPath $qoffscreen -Destination (Join-Path $stage 'platforms')   # windeployqt only deploys qwindows
# Qt Multimedia is used for sound output only (QAudioSink), which is inside Qt6Multimedia.dll. Its
# media plugins (players, cameras) and the FFmpeg build they bring are about 19 MB nobody loads.
$media = Join-Path $stage 'multimedia'
if (Test-Path -LiteralPath $media) { Remove-Item -LiteralPath $media -Recurse -Force }
Get-ChildItem -LiteralPath $stage -File | Where-Object { $_.Name -match '^(avcodec|avformat|avutil|swresample|swscale)-\d+\.dll$' } |
    Remove-Item -Force
# Qt6Core uses the ICU of Windows, and windeployqt copies this PC's icuuc.dll along. That file only
# forwards to icu.dll, which Windows 10 1809 (still supported by Qt) lacks: the copy would hide the
# real icuuc.dll there and the app would not start. It is a part of Windows, not ours to ship.
foreach ($icu in 'icuuc.dll', 'icuin.dll', 'icu.dll') {
    $copied = Join-Path $stage $icu
    if ((Test-Path -LiteralPath $copied) -and -not (Test-Path -LiteralPath (Join-Path $qtRoot "bin/$icu"))) {
        Remove-Item -LiteralPath $copied -Force
    }
}

Write-Host '== FFmpeg, VC++ runtime, licences'
Copy-Item -LiteralPath $ffmpegDlls -Destination $stage
if ($crtDlls.Count -gt 0) { Copy-Item -LiteralPath $crtDlls -Destination $stage }
$licenses = (New-Item -ItemType Directory -Force (Join-Path $stage 'licenses')).FullName   # cmake --install made it
Copy-Item -LiteralPath $ffmpegLicense -Destination (Join-Path $licenses 'FFmpeg-LICENSE.txt')

# ── check: the bundle starts with nothing but Windows on PATH ────────────────
Write-Host '== self-test from a minimal PATH'
$savedPath = $env:PATH
$out = [IO.Path]::GetTempFileName()   # not in $dist: Start-Process takes [ ] in a redirect path as wildcards
try {
    $env:PATH = "$env:SystemRoot\System32;$env:SystemRoot"
    $p = Start-Process -FilePath $exe -ArgumentList '--self-test' -RedirectStandardOutput $out -NoNewWindow -PassThru
    $null = $p.Handle   # keeps ExitCode readable after the process is gone
    if (-not $p.WaitForExit(30000)) { $p.Kill(); Fail 'self-test did not exit within 30 s' }
    if ($p.ExitCode -ne 0) { Fail "self-test exit code $($p.ExitCode)" }
} finally {
    $env:PATH = $savedPath
}
$reported = "$(Get-Content -LiteralPath $out -Raw -ErrorAction SilentlyContinue)".Trim()   # empty output: no exception
Remove-Item -LiteralPath $out -ErrorAction SilentlyContinue
if ($reported -ne $version) { Fail "self-test printed '$reported', expected '$version'" }

# The same for sound: the bundle must open this PC's audio output (a PC without one passes too).
Write-Host '== audio-test from a minimal PATH'
try {
    $env:PATH = "$env:SystemRoot\System32;$env:SystemRoot"
    $p = Start-Process -FilePath $exe -ArgumentList '--audio-test' -RedirectStandardOutput $out -NoNewWindow -PassThru
    $null = $p.Handle
    if (-not $p.WaitForExit(30000)) { $p.Kill(); Fail 'audio-test did not exit within 30 s' }
    $audio = "$(Get-Content -LiteralPath $out -Raw -ErrorAction SilentlyContinue)".Trim()   # a crash may print nothing
    if ($p.ExitCode -ne 0) { Fail "audio-test exit code $($p.ExitCode): $audio" }
} finally {
    $env:PATH = $savedPath
}
Remove-Item -LiteralPath $out -ErrorAction SilentlyContinue
Write-Host "   $audio"

Write-Host "== zip -> $zip"
# Not Compress-Archive: even with -LiteralPath it fails below a folder whose name holds [ ].
[IO.Compression.ZipFile]::CreateFromDirectory($stage, $zip, [IO.Compression.CompressionLevel]::Optimal, $true)
$files = @(Get-ChildItem -LiteralPath $stage -Recurse -File)
$mb = [math]::Round(($files | Measure-Object Length -Sum).Sum / 1MB, 1)
Write-Host ("deployed {0}: {1} files, {2} MB; zip {3} MB" -f $name, $files.Count, $mb, [math]::Round((Get-Item -LiteralPath $zip).Length / 1MB, 1))
