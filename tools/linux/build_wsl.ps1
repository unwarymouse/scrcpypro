#Requires -Version 7
<#
.SYNOPSIS
  Builds and tests the Linux version inside WSL from this Windows checkout.
.EXAMPLE
  pwsh ./tools/linux/build_wsl.ps1 -Distro Ubuntu-24.04
  pwsh ./tools/linux/build_wsl.ps1 -Setup rootless     # first run without sudo
#>
param(
    [string]$Distro = 'Ubuntu-24.04',
    [ValidateSet('none', 'apt', 'rootless')][string]$Setup = 'none',
    [switch]$NoTest,
    [string]$TestFilter
)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path -LiteralPath "$PSScriptRoot\..\..").Path
$drive = $root.Substring(0, 1).ToLower()
$linux = "/mnt/$drive" + $root.Substring(2).Replace('\', '/') + '/tools/linux'

# --exec: the arguments reach bash as they are. With `--` they went through the distro's shell
# first, so a filter such as 'session|video' became a pipe (and `$`, quotes, spaces were re-parsed).
if ($Setup -ne 'none') {
    wsl.exe -d $Distro --exec bash "$linux/setup_$Setup.sh"
    if ($LASTEXITCODE -ne 0) { throw "setup_$Setup.sh failed ($LASTEXITCODE)" }
}
# In a git worktree the SDK downloads are named by this variable; /p hands it over as a /mnt/... path.
if ($env:SCRCPY_PRO_THIRD_PARTY) {
    $env:WSLENV = (@($env:WSLENV, 'SCRCPY_PRO_THIRD_PARTY/p') | Where-Object { $_ }) -join ':'
}
$buildArgs = @()
if ($NoTest) { $buildArgs += '--no-test' }
if ($TestFilter) { $buildArgs += '--filter', $TestFilter }
wsl.exe -d $Distro --exec bash "$linux/build.sh" @buildArgs
exit $LASTEXITCODE
