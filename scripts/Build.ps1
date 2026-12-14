param(
    [Parameter(Mandatory)][string]$Firmware,
    [Parameter(Mandatory)][ValidatePattern('^[A-Fa-f0-9]{40}$')][string]$SignerThumbprint
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$firmwarePath = (Resolve-Path -LiteralPath $Firmware).Path.Replace('\','/')
$kits = Join-Path ${env:ProgramFiles(x86)} 'Windows Kits\10\bin'
function KitTool([string]$relative) {
    $tool = Get-ChildItem $kits -Directory | Where-Object Name -match '^10\.0\.\d+\.\d+$' |
        Sort-Object { [version]$_.Name } -Descending |
        ForEach-Object { Join-Path $_.FullName $relative } | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
    if (!$tool) {throw "Windows Kit tool missing: $relative"}
    return $tool
}
function Run([string]$program, [string[]]$arguments) {
    & $program @arguments
    if ($LASTEXITCODE) {throw "$program exited with code $LASTEXITCODE"}
}
$cmake = (Get-Command cmake.exe -ErrorAction SilentlyContinue).Source
if (!$cmake) {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    $vs = & $vswhere -latest -version '[17.0,18.0)' -products '*' -property installationPath
    $cmake = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
}
$build = Join-Path $root 'build'
$sign = KitTool 'x64\signtool.exe'
$inf2cat = KitTool 'x86\inf2cat.exe'
Run $cmake @('-S',$root,'-B',$build,'-G','Visual Studio 17 2022','-A','x64',"-DLJ1000_FIRMWARE=$firmwarePath")
Run $cmake @('--build',$build,'--config','Release','--parallel')
Run (Join-Path (Split-Path $cmake) "ctest.exe") @("--test-dir",$build,"-C","Release","--output-on-failure")
$stage = New-Item -ItemType Directory (Join-Path $build ([guid]::NewGuid().ToString()))
$package = New-Item -ItemType Directory (Join-Path $root 'package') -Force
foreach ($name in 'ol1000.inf','ol1000.ini','ol1000.gpd') {
    Copy-Item -LiteralPath (Join-Path $root "driver\$name") -Destination $stage.FullName
}
foreach ($module in 'ol1000render.dll','ol1000monitor.dll') {
    $dll = Join-Path $stage.FullName $module
    Copy-Item -LiteralPath (Join-Path $build "Release\$module") -Destination $dll
    Run $sign @('sign','/fd','SHA256','/sha1',$SignerThumbprint,$dll)
}
Run $inf2cat @("/driver:$($stage.FullName)",'/os:10_X64','/uselocaltime')
$catalog = Join-Path $stage.FullName 'ol1000.cat'
Run $sign @('sign','/fd','SHA256','/sha1',$SignerThumbprint,$catalog)
foreach ($file in Get-ChildItem -LiteralPath $stage.FullName -File) {
    if ($file.Extension -ne '.cat') {
        Run $sign @('verify','/pa','/c',$catalog,$file.FullName)
    }
    Copy-Item -LiteralPath $file.FullName -Destination $package.FullName -Force
}
Write-Output "Driver package: $($package.FullName)"

