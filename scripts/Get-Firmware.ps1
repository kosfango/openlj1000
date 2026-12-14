param([string]$Firmware, [Parameter(Mandatory)][string]$Destination)
$ErrorActionPreference = 'Stop'
$imageHash = '6ef9ee2c414dbb3b790f62122b16e952ea7d59b31f82d8699de80f007865677e'
$archiveHash = '5351f0d6af4ca43c8a252fd07713c17ab27f045d8657d1eddebffc2110fc8437'
$url = 'https://ftp.hp.com/pub/softlib/software4/COL1032/lj-1230-5/lj1000hostbased-en.exe'
$destinationPath = [IO.Path]::GetFullPath($Destination)
$root = Split-Path $PSScriptRoot -Parent
$downloads = Join-Path $env:USERPROFILE 'Downloads'

if (!$Firmware) {
    $Firmware = @(
        $destinationPath
        (Join-Path $root 'firmware\sihp1000.img')
        (Join-Path $root 'lj1000hostbased-en.exe')
        (Join-Path $env:ProgramW6432 'OpenLJ1000\sihp1000.img')
        (Join-Path $downloads 'lj1000hostbased-en.exe')
    ) | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
}
$temp = New-Item -ItemType Directory (Join-Path ([IO.Path]::GetTempPath()) ([guid]::NewGuid().ToString()))
try {
    if (!$Firmware) {
        $Firmware = Join-Path $temp.FullName 'lj1000hostbased-en.exe'
        Write-Host 'Downloading the original LaserJet 1000 package from HP...'
        try {
            Invoke-WebRequest $url -UseBasicParsing -TimeoutSec 90 -OutFile $Firmware
        } catch {
            throw 'HP download unavailable. Pass -Firmware with sihp1000.img or the original lj1000hostbased-en.exe.'
        }
    }
    $source = (Get-Item -LiteralPath $Firmware).FullName
    if ([IO.Path]::GetExtension($source) -ieq '.exe') {
        if ((Get-FileHash -LiteralPath $source).Hash -ne $archiveHash) { throw 'Unexpected HP archive SHA-256.' }
        & "$env:SystemRoot\System32\tar.exe" -xf $source -C $temp.FullName '/sihp1000.img'
        if ($LASTEXITCODE) { throw 'Could not extract sihp1000.img from the HP archive.' }
        $source = Join-Path $temp.FullName 'sihp1000.img'
    }
    if ((Get-FileHash -LiteralPath $source).Hash -ne $imageHash) { throw 'Unexpected LaserJet 1000 firmware SHA-256.' }
    $upToDate = (Test-Path -LiteralPath $destinationPath -PathType Leaf) -and
        (Get-FileHash -LiteralPath $destinationPath).Hash -eq $imageHash
    if (!$upToDate) {
        $parent = [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($destinationPath))
        $pending = Join-Path $parent.FullName ([guid]::NewGuid().ToString() + '.tmp')
        try {
            [IO.File]::Copy($source, $pending)
            if ((Get-FileHash -LiteralPath $pending).Hash -ne $imageHash) { throw 'Firmware copy failed verification.' }
            if ([IO.File]::Exists($destinationPath)) {
                [IO.File]::Replace($pending, $destinationPath, "$pending.bak")
                [IO.File]::Delete("$pending.bak")
            }
            else { [IO.File]::Move($pending, $destinationPath) }
        } finally {
            if ([IO.File]::Exists($pending)) { [IO.File]::Delete($pending) }
        }
    }
    $destinationPath
} finally {
    foreach ($name in 'lj1000hostbased-en.exe','sihp1000.img') {
        [IO.File]::Delete((Join-Path $temp.FullName $name))
    }
    [IO.Directory]::Delete($temp.FullName)
}
