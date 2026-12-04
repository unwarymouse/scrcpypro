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
$root = (Resolve-Path "$PSScriptRoot\..\..").Path
$drive = $root.Substring(0, 1).ToLower()
$linux = "/mnt/$drive" + $root.Substring(2).Replace('\', '/') + '/tools/linux'

if ($Setup -ne 'none') {
    wsl.exe -d $Distro -- bash "$linux/setup_$Setup.sh"
    if ($LASTEXITCODE -ne 0) { throw "setup_$Setup.sh failed ($LASTEXITCODE)" }
}
$buildArgs = @()
if ($NoTest) { $buildArgs += '--no-test' }
if ($TestFilter) { $buildArgs += '--filter', $TestFilter }
wsl.exe -d $Distro -- bash "$linux/build.sh" @buildArgs
exit $LASTEXITCODE
