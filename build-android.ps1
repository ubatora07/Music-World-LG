param([int]$Jobs = 6)
$ErrorActionPreference = 'Stop'
Set-Location -LiteralPath $PSScriptRoot
if (!$env:ANDROID_HOME) { $env:ANDROID_HOME = "$env:LOCALAPPDATA\Android\Sdk" }
$sdk = $env:ANDROID_HOME
$ndk = "$sdk\ndk\27.1.12297006"
$llvm = "$ndk\toolchains\llvm\prebuilt\windows-x86_64\bin"
$env:Path = "$llvm;C:\Program Files\Git\bin;$env:Path"
$env:STRINGS = 'llvm-strings'
$env:PKG_CONFIG = 'false'
foreach ($cmd in 'cmake.exe','ninja.exe','sh.exe','python.exe') {
    if (!(Get-Command $cmd -ErrorAction SilentlyContinue)) { throw "Missing $cmd" }
}
$toolchain = "$ndk\build\cmake\android.toolchain.cmake"
if (!(Test-Path -LiteralPath $toolchain)) { throw "Missing Android NDK at $ndk" }
cmake -S . -B build-android -G Ninja "-DCMAKE_TOOLCHAIN_FILE=$toolchain" `
    -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-28 -DANDROID_STL=c++_static `
    -DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON -DCMAKE_BUILD_TYPE=Release
if ($LASTEXITCODE) { throw 'Android configuration failed' }
cmake --build build-android --target world --parallel $Jobs
if ($LASTEXITCODE) { throw 'Android compilation failed' }
python tools/package-android.py
if ($LASTEXITCODE) { throw 'Android packaging failed' }
