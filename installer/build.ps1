# Builds, tests and packages the app into dist\ShopifyMigratorSetup-<version>.exe.
# The version comes from project(... VERSION x.y.z) in CMakeLists.txt.
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
$build = "$root\cmake-build-release"
$package = "$build\package"
$qt = 'C:\Qt\6.12.1\mingw_64'

function Assert-Success($what) { if ($LASTEXITCODE -ne 0) { throw "$what failed (exit code $LASTEXITCODE)." } }

$clion = Get-ChildItem "$env:ProgramFiles\JetBrains" -Directory -Filter 'CLion*' | Sort-Object LastWriteTime | Select-Object -Last 1
if (-not $clion) { throw 'CLion was not found. Its compiler, CMake and Ninja are used for the build.' }
$iscc = "$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe", "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe" |
    Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $iscc) { throw 'Inno Setup 6 was not found. Get it from https://jrsoftware.org/isdl.php' }

$tools = "$($clion.FullName)\bin"
$cmake = "$tools\cmake\win\x64\bin\cmake.exe"
$mingw = "$tools\mingw\bin"
$oldPath = $env:PATH
$env:PATH = "$mingw;$oldPath"
try {
    & $cmake -S $root -B $build -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_PREFIX_PATH=$($qt.Replace('\', '/'))" `
        "-DCMAKE_MAKE_PROGRAM=$tools\ninja\win\x64\ninja.exe" "-DCMAKE_CXX_COMPILER=$mingw\c++.exe"
    Assert-Success 'Configuring'
    & $cmake --build $build
    Assert-Success 'Building'
    & "$tools\cmake\win\x64\bin\ctest.exe" --test-dir $build -j 4 --output-on-failure
    Assert-Success 'Testing'

    if (Test-Path $package) { Remove-Item $package -Recurse -Force }
    New-Item -ItemType Directory $package | Out-Null
    Copy-Item "$build\ShopifyMigrator.exe" $package
    & "$qt\bin\windeployqt.exe" --release --no-translations --no-compiler-runtime --no-opengl-sw --no-system-d3d-compiler "$package\ShopifyMigrator.exe"
    Assert-Success 'Collecting the Qt files'
    Copy-Item "$mingw\libstdc++-6.dll", "$mingw\libgcc_s_seh-1.dll", "$mingw\libwinpthread-1.dll" $package

    if ((Get-Content "$root\CMakeLists.txt" -Raw) -notmatch 'project\(\w+ VERSION ([\d.]+)') { throw 'No version found in CMakeLists.txt.' }
    $version = $Matches[1]
    & $iscc /Qp "/DAppVersion=$version" "/DPackageDir=$package" "$PSScriptRoot\ShopifyMigrator.iss"
    Assert-Success 'Packaging'
    Write-Host "Done: $root\dist\ShopifyMigratorSetup-$version.exe"
} finally {
    $env:PATH = $oldPath
}
