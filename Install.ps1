#Requires -RunAsAdministrator
param([string]$Firmware)
$ErrorActionPreference = 'Stop'
if (![Environment]::Is64BitProcess) { throw 'Run Install.ps1 in 64-bit PowerShell.' }
$package = Join-Path $PSScriptRoot 'package'
$catalog = Get-AuthenticodeSignature -LiteralPath (Join-Path $package 'ol1000.cat')
if ($catalog.Status -ne 'Valid') {
    throw "Windows does not trust the driver catalog ($($catalog.Status)). See README.md, Signing."
}
$destination = Join-Path $env:ProgramW6432 'OpenLJ1000\sihp1000.img'
& (Join-Path $PSScriptRoot 'scripts\Get-Firmware.ps1') -Firmware $Firmware -Destination $destination | Out-Host
& "$env:SystemRoot\System32\pnputil.exe" /add-driver (Join-Path $package 'ol1000.inf') /install
if ($LASTEXITCODE -eq 3010) { Write-Host 'Restart Windows to finish installing the driver.' }
elseif ($LASTEXITCODE) { throw "PnPUtil exited with code $LASTEXITCODE." }
else { Write-Host 'Open Printers & scanners to select or add HP LaserJet 1000 (OpenLJ1000).' }
