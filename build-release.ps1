#Requires -Version 5.1
[CmdletBinding()]
param(
    [string]$BuildDirectory = 'build'
)

$ErrorActionPreference = 'Stop'

if (-not [System.IO.Path]::IsPathRooted($BuildDirectory)) {
    $BuildDirectory = Join-Path $PSScriptRoot $BuildDirectory
}

$cachePath = Join-Path $BuildDirectory 'CMakeCache.txt'
$cachedGenerator = $null
$cachedPlatform = $null
if (Test-Path -LiteralPath $cachePath) {
    foreach ($line in Get-Content -LiteralPath $cachePath) {
        if ($line -match '^CMAKE_GENERATOR:INTERNAL=(.+)$') { $cachedGenerator = $Matches[1] }
        if ($line -match '^CMAKE_GENERATOR_PLATFORM:INTERNAL=(.+)$') { $cachedPlatform = $Matches[1] }
    }
}

$generator = $cachedGenerator
if (!$generator) { $generator = $env:CMAKE_GENERATOR }
if (!$generator) {
    $helpOutput = cmake --help
    if ($LASTEXITCODE -ne 0) {
        throw "Could not query CMake generators (exit code $LASTEXITCODE)."
    }
    foreach ($line in $helpOutput) {
        if ($line -match '^\*\s+(.+?)\s+=') {
            $generator = $Matches[1].Trim()
            break
        }
    }
    if (!$generator) { throw 'Could not determine the default CMake generator.' }
}

$configureArgs = @('-S', $PSScriptRoot, '-B', $BuildDirectory, '-G', $generator, '-DBUILD_TESTING=ON')
$visualStudio = $generator -like 'Visual Studio *'
$multiConfig = $visualStudio -or $generator -eq 'Ninja Multi-Config'
if ($visualStudio) { $configureArgs += @('-A', 'x64') }
if (!$multiConfig) { $configureArgs += '-DCMAKE_BUILD_TYPE=Release' }
if ($generator -like 'Ninja*' -and $cachedPlatform) {
    Write-Host "Reconfiguring the invalid Ninja cache (platform: $cachedPlatform)."
    $configureArgs += '--fresh'
}

$generatorPlatform = $env:CMAKE_GENERATOR_PLATFORM
try {
    if (!$visualStudio) { $env:CMAKE_GENERATOR_PLATFORM = $null }
    cmake @configureArgs
    if ($LASTEXITCODE -ne 0) {
        throw "CMake configuration failed (exit code $LASTEXITCODE)."
    }
} finally {
    if (!$visualStudio) { $env:CMAKE_GENERATOR_PLATFORM = $generatorPlatform }
}

cmake --build $BuildDirectory --config Release --parallel
if ($LASTEXITCODE -ne 0) {
    throw "Release build failed (exit code $LASTEXITCODE)."
}

ctest --test-dir $BuildDirectory -C Release --output-on-failure --no-tests=error
if ($LASTEXITCODE -ne 0) {
    throw "Release tests failed (exit code $LASTEXITCODE)."
}

$outputDirectory = if ($multiConfig) { Join-Path $BuildDirectory 'Release' } else { $BuildDirectory }
$exe = Get-Item -LiteralPath (Join-Path $outputDirectory 'CN-WoW Patcher.exe')
Write-Output $exe.FullName
