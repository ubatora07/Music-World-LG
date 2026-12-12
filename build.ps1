param(
    [string]$Toolchain = "",
    [switch]$QA,
    [int]$Jobs = 6
)
$ErrorActionPreference = 'Stop'
Set-Location -LiteralPath $PSScriptRoot
if ($Toolchain) {
    $bin = (Resolve-Path -LiteralPath (Join-Path $Toolchain 'bin')).Path
    $env:Path = "$bin;$env:Path"
}
if (Test-Path -LiteralPath 'C:\Program Files\Git\bin\sh.exe') {
    $env:Path += ';C:\Program Files\Git\bin'
}
foreach ($cmd in 'clang.exe','clang++.exe','windres.exe','cmake.exe','ninja.exe','sh.exe') {
    if (-not (Get-Command $cmd -ErrorAction SilentlyContinue)) { throw "Missing $cmd" }
}
$env:CC='clang'
$env:CXX='clang++'
$env:RC='windres'
$tests = if ($QA) { 'ON' } else { 'OFF' }
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release "-DMW_QA=$tests"
if ($LASTEXITCODE -ne 0) { throw 'CMake configure failed' }
cmake --build build --parallel $Jobs
if ($LASTEXITCODE -ne 0) { throw 'Build failed' }
Write-Output (Resolve-Path -LiteralPath 'build\Music World LG C++.exe').Path
