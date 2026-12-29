# Builds the relay server into build\server\<Config>\opentruck_server.exe.
# Usage: tools\build_server.ps1 [-Config Release|Debug] [-Run] [-- server args]
#   -Run starts it afterwards with the remaining arguments, e.g. tools\build_server.ps1 -Run --bind 0.0.0.0
param([string]$Config = 'Release', [switch]$Run, [Parameter(ValueFromRemainingArguments = $true)][string[]]$ServerArgs)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$build = Join-Path $root 'build\server'

if (-not (Test-Path (Join-Path $build 'CMakeCache.txt'))) {
    cmake -S $root -B $build -G 'Visual Studio 17 2022' -A x64
    if ($LASTEXITCODE) { throw 'cmake configure failed' }
}
cmake --build $build --config $Config -- /nologo /v:minimal
if ($LASTEXITCODE) { throw 'build failed' }
$exe = Join-Path $build "$Config\opentruck_server.exe"
Write-Host "server -> $exe"
if ($Run) { & $exe @ServerArgs }
