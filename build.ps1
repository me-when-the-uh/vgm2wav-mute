# Build vgm2wav-mute using the libvgm git submodule.
# Copies the produced executable next to this script.
$ErrorActionPreference = "Stop"

$root   = Split-Path -Parent $MyInvocation.MyCommand.Definition
$build  = Join-Path $root "build"
$exeOut = Join-Path $root "vgm2wav-mute.exe"

if (-not (Test-Path $build)) {
    New-Item -ItemType Directory -Path $build | Out-Null
}

# Pick a generator. Override with $env:CMAKE_GENERATOR if needed.
$generator = $env:CMAKE_GENERATOR
if (-not $generator) {
    $generator = "Visual Studio 17 2022"
}

Write-Host "Configuring (generator: $generator)..."
cmake -S $root -B $build -G $generator -DCMAKE_BUILD_TYPE=Release
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host "Building..."
cmake --build $build --config Release
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

# Locate the built executable and copy it next to this script.
$exe = Get-ChildItem -Path $build -Recurse -Filter "vgm2wav-mute.exe" |
       Select-Object -First 1
if (-not $exe) {
    Write-Error "vgm2wav-mute.exe was not produced by the build."
    exit 1
}
Copy-Item $exe.FullName -Destination $exeOut -Force
Write-Host "Built: $($exe.FullName)"
Write-Host "Copied to: $exeOut"
