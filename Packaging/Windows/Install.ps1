param(
    [string]$AppealDirectory,
    [switch]$Build
)

$ErrorActionPreference = 'Stop'
$PluginRoot = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
$Manifest = Get-Content (Join-Path $PluginRoot 'plugin.json') -Raw | ConvertFrom-Json
$Downloads = Join-Path $PluginRoot '.deps/downloads'
$SDK = Join-Path $PluginRoot '.deps/windows-x64'

# Locate the host when cloned under Resources/Modules/Appeal_Module_Network.
if (-not $AppealDirectory) {
    $Candidate = [IO.Path]::GetFullPath((Join-Path $PluginRoot '../../../..'))
    if (Test-Path (Join-Path $Candidate 'Appeal.exe')) { $AppealDirectory = $Candidate }
}
if ($AppealDirectory) {
    $AppealDirectory = (Resolve-Path $AppealDirectory).Path
    if (-not (Test-Path (Join-Path $AppealDirectory 'Appeal.exe'))) {
        throw 'AppealDirectory must contain Appeal.exe.'
    }
}
Get-Command tar.exe -ErrorAction Stop | Out-Null
if ($Build) {
    Get-Command make.exe, g++.exe -ErrorAction Stop | Out-Null
    $Machine = & g++.exe -dumpmachine
    if ($LASTEXITCODE -ne 0 -or $Machine -ne 'x86_64-w64-mingw32') {
        throw 'Building requires an x64 MinGW-w64 g++ compiler on PATH.'
    }
}

# Official SDL2 MinGW packages, with pinned versions and checksums.
$Packages = @(
    @{
        Name = 'SDL2-2.32.8'
        URL = 'https://www.libsdl.org/release/SDL2-devel-2.32.8-mingw.tar.gz'
        SHA256 = 'F590B3707689562483DED05BF15EAF0F5D33EB97F49D0FD3B894225FE17CC52B'
    },
    @{
        Name = 'SDL2_net-2.2.0'
        URL = 'https://www.libsdl.org/projects/SDL_net/release/SDL2_net-devel-2.2.0-mingw.tar.gz'
        SHA256 = '369829E06C509D5E001FABDCBE006FF3EFA934F3825DC0AE1B076F5CE9C183C4'
    }
)
New-Item -ItemType Directory -Force $Downloads, $SDK | Out-Null
$OldProtocol = [Net.ServicePointManager]::SecurityProtocol
$OldProgress = $ProgressPreference
try {
    [Net.ServicePointManager]::SecurityProtocol = $OldProtocol -bor [Net.SecurityProtocolType]::Tls12
    $ProgressPreference = 'SilentlyContinue'
    foreach ($Package in $Packages) {
        $Archive = Join-Path $Downloads ([IO.Path]::GetFileName($Package.URL))
        if (-not (Test-Path $Archive)) {
            Write-Host "Downloading $($Package.Name)..."
            $Partial = "$Archive.partial"
            Invoke-WebRequest -UseBasicParsing $Package.URL -OutFile $Partial
            if ((Get-FileHash $Partial -Algorithm SHA256).Hash -ne $Package.SHA256) {
                throw "Checksum mismatch for $Partial"
            }
            Move-Item -LiteralPath $Partial -Destination $Archive -Force
        }
        if ((Get-FileHash $Archive -Algorithm SHA256).Hash -ne $Package.SHA256) {
            throw "Checksum mismatch: remove $Archive and run the installer again."
        }
        & tar.exe -xzf $Archive -C $Downloads
        if ($LASTEXITCODE -ne 0) { throw "Could not extract $Archive" }
        $PackageSDK = Join-Path $Downloads "$($Package.Name)/x86_64-w64-mingw32"
        foreach ($Folder in @('include', 'lib', 'bin')) {
            $Target = Join-Path $SDK $Folder
            New-Item -ItemType Directory -Force $Target | Out-Null
            Copy-Item (Join-Path $PackageSDK "$Folder/*") $Target -Recurse -Force
        }
    }
} finally {
    [Net.ServicePointManager]::SecurityProtocol = $OldProtocol
    $ProgressPreference = $OldProgress
}

foreach ($Dependency in $Manifest.runtime_dependencies.windows) {
    $Source = Join-Path $SDK "bin/$Dependency"
    if (-not (Test-Path $Source)) { throw "Missing runtime dependency: $Source" }
    Copy-Item $Source $PluginRoot -Force
    # LoadLibrary searches beside the executable, not beside a nested plugin.
    if ($AppealDirectory) {
        $Target = Join-Path $AppealDirectory $Dependency
        if ((Test-Path $Target) -and
            (Get-FileHash $Target).Hash -ne (Get-FileHash $Source).Hash) {
            $Backup = "$Target.backup-$(Get-Date -Format 'yyyyMMddHHmmssfff')"
            Copy-Item $Target $Backup
            Write-Host "Saved existing runtime as $Backup"
        }
        Copy-Item $Source $Target -Force
    }
}
Write-Host "Installed SDL2 and SDL2_net headers, import libraries, and runtimes in $SDK"
if (-not $AppealDirectory) {
    Write-Warning 'Pass -AppealDirectory with the folder containing Appeal.exe to install its runtime DLLs.'
}
if ($Build) {
    Push-Location $PluginRoot
    try {
        & make.exe -B all
        if ($LASTEXITCODE -ne 0) { throw 'Plugin build failed.' }
    } finally { Pop-Location }
    Write-Host "Built $($Manifest.artifacts.windows) in $PluginRoot"
} else {
    Write-Host 'Run make in the plugin folder, or run this installer with -Build, to build the plugin.'
}
