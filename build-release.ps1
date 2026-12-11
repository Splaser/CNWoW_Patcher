#Requires -Version 5.1
[CmdletBinding()]
param(
    [string]$BuildDirectory = 'build'
)

$ErrorActionPreference = 'Stop'

if (-not [System.IO.Path]::IsPathRooted($BuildDirectory)) {
    $BuildDirectory = Join-Path $PSScriptRoot $BuildDirectory
}

cmake -S $PSScriptRoot -B $BuildDirectory -A x64 -DBUILD_TESTING=ON
if ($LASTEXITCODE -ne 0) {
    throw "CMake configuration failed (exit code $LASTEXITCODE)."
}

cmake --build $BuildDirectory --config Release --parallel
if ($LASTEXITCODE -ne 0) {
    throw "Release build failed (exit code $LASTEXITCODE)."
}

ctest --test-dir $BuildDirectory -C Release --output-on-failure --no-tests=error
if ($LASTEXITCODE -ne 0) {
    throw "Release tests failed (exit code $LASTEXITCODE)."
}

$exe = Get-Item -LiteralPath (Join-Path $BuildDirectory 'Release\CN-WoW Patcher.exe')
Write-Output $exe.FullName
