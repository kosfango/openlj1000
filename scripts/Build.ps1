param(
    [string]$Firmware,
    [ValidatePattern('^[A-Fa-f0-9]{40}$')][string]$SignerThumbprint
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
if (!$SignerThumbprint) {
    $localCerts = @(Get-ChildItem Cert:\CurrentUser\My | Where-Object {
        $_.Subject -eq 'CN=HPLJ1000ZJS Test Signing' -and $_.HasPrivateKey -and
        $_.NotBefore -le (Get-Date) -and $_.NotAfter -gt (Get-Date)
    })
    if ($localCerts.Count -ne 1) { throw 'Pass -SignerThumbprint with your trusted code-signing certificate thumbprint.' }
    $SignerThumbprint = $localCerts[0].Thumbprint
}
$firmwarePath = (& "$PSScriptRoot\Get-Firmware.ps1" -Firmware $Firmware -Destination (Join-Path $root 'build\firmware\sihp1000.img')).Replace('\','/')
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
Run $cmake @('-S',$root,'-B',$build,'-G','Visual Studio 17 2022','-A','x64','-DBUILD_TESTING=ON',"-DLJ1000_FIRMWARE=$firmwarePath")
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
}
$payload = @(Get-ChildItem -LiteralPath $stage.FullName -File)
foreach ($file in $payload) {
    Copy-Item -LiteralPath $file.FullName -Destination $package.FullName -Force
}

$release = [IO.Directory]::CreateDirectory((Join-Path $root 'release'))
$version = (Select-String -LiteralPath (Join-Path $root 'driver\ol1000.inf') -Pattern 'DriverVer=.+,(\d+\.\d+\.\d+)\.\d+$').Matches[0].Groups[1].Value
Add-Type -AssemblyName System.IO.Compression.FileSystem
$archivePath = Join-Path $release.FullName "OpenLJ1000-$version-x64.zip"
$tempArchive = Join-Path $stage.FullName 'release.zip'
$cert = Get-Item "Cert:\CurrentUser\My\$SignerThumbprint"
$zip = [IO.Compression.ZipFile]::Open($tempArchive, 'Create')
try {
    foreach ($relative in 'Install.ps1','scripts/Get-Firmware.ps1','README.md','README.en.md','LICENSE') {
        $source = Join-Path $root $relative
        if ($relative.EndsWith('.ps1')) {
            $copy = Join-Path $stage.FullName (Split-Path $relative -Leaf)
            Copy-Item -LiteralPath $source -Destination $copy
            $signature = Set-AuthenticodeSignature -LiteralPath $copy -Certificate $cert -HashAlgorithm SHA256
            if ($signature.Status -ne 'Valid') { throw "Script signature failed for $relative ($($signature.Status))." }
            $source = $copy
        }
        [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip,$source,$relative)
    }
    foreach ($file in $payload) {
        [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip,$file.FullName,('package/' + $file.Name))
    }
    $publicCert = Join-Path $stage.FullName 'OpenLJ1000.cer'
    [IO.File]::WriteAllBytes($publicCert, $cert.RawData)
    [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip,$publicCert,'OpenLJ1000.cer')
} finally {
    $zip.Dispose()
}
Copy-Item -LiteralPath $tempArchive -Destination $archivePath -Force
foreach ($file in Get-ChildItem -LiteralPath $stage.FullName -File) { Remove-Item -LiteralPath $file.FullName }
[IO.Directory]::Delete($stage.FullName)
Write-Output "Driver package: $archivePath"

