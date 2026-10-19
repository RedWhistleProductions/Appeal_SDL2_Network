param(
    [string]$ISCC,
    [switch]$SkipBuild
)

$ErrorActionPreference = 'Stop'
$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$Version = (Get-Content (Join-Path $RepoRoot 'VERSION') -Raw).Trim()
$Release = Join-Path $RepoRoot 'Release'
$Stage = Join-Path $Release "Appeal_SDL2_Network-$Version-windows-x64"
$Archive = Join-Path $Release "Appeal_SDL2_Network-$Version-windows-x64-portable.zip"
$DependencyRoot = Join-Path $RepoRoot '.deps\windows-x64'

if(-not $SkipBuild) {
    & make -B -C $RepoRoot
    if($LASTEXITCODE -ne 0) {
        throw "Appeal_SDL2_Network build failed with exit code $LASTEXITCODE"
    }
}

$Plugin = Join-Path $RepoRoot 'Appeal_SDL2_Network.dll'
$SDL = Join-Path $DependencyRoot 'bin\SDL2.dll'
$SDLNet = Join-Path $DependencyRoot 'bin\SDL2_net.dll'
foreach($Required in $Plugin,$SDL,$SDLNet) {
    if(-not (Test-Path -LiteralPath $Required)) {
        throw "Missing release file: $Required"
    }
}

# Validate cleanup targets before removing previous release outputs.
$ReleasePath = [IO.Path]::GetFullPath($Release).TrimEnd('\') + '\'
foreach($Target in @($Stage, $Archive)) {
    if(-not [IO.Path]::GetFullPath($Target).StartsWith($ReleasePath, [StringComparison]::OrdinalIgnoreCase)) {
        throw "Release output escapes the release directory: $Target"
    }
}
if(Test-Path -LiteralPath $Stage) {
    Remove-Item -LiteralPath $Stage -Recurse -Force
}
if(Test-Path -LiteralPath $Archive) {
    Remove-Item -LiteralPath $Archive -Force
}

$Destination = Join-Path $Stage 'Resources\Modules\Appeal_Module_Network\Appeal_SDL2_Network'
New-Item -ItemType Directory -Path $Destination -Force | Out-Null

Copy-Item -LiteralPath $Plugin -Destination $Destination
Copy-Item -LiteralPath $SDL,$SDLNet -Destination $Stage
Copy-Item -LiteralPath (Join-Path $RepoRoot 'plugin.json') -Destination $Destination
Copy-Item -LiteralPath (Join-Path $RepoRoot 'LICENSE') -Destination $Stage
Copy-Item -LiteralPath (Join-Path $RepoRoot 'VERSION') -Destination $Stage
Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'PORTABLE_INSTALL.txt') -Destination $Stage

Compress-Archive -Path (Join-Path $Stage '*') -DestinationPath $Archive -CompressionLevel Optimal
Write-Host "Created $Archive"

if([string]::IsNullOrWhiteSpace($ISCC)) {
    $Compiler = Get-Command ISCC.exe -ErrorAction SilentlyContinue
    if($null -ne $Compiler) {
        $ISCC = $Compiler.Source
    }
}

if(-not [string]::IsNullOrWhiteSpace($ISCC)) {
    & $ISCC (Join-Path $PSScriptRoot 'Appeal_SDL2_Network.iss')
    if($LASTEXITCODE -ne 0) {
        throw "Inno Setup failed with exit code $LASTEXITCODE"
    }
}
else {
    Write-Host 'Inno Setup was not found; the EXE installer was not rebuilt.'
}
