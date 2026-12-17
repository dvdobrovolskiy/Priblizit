param([string]$Toolchain = "C:\msys64\ucrt64\bin")
$ErrorActionPreference = 'Stop'
$oldPath = $env:PATH
Push-Location $PSScriptRoot
try {
    if (Test-Path -LiteralPath $Toolchain) { $env:PATH = "$Toolchain;$env:PATH" }
    cmake -S . -B build -G Ninja -DCMAKE_C_COMPILER=gcc -DCMAKE_BUILD_TYPE=Release
    if ($LASTEXITCODE) { throw 'CMake configuration failed' }
    cmake --build build --parallel
    if ($LASTEXITCODE) { throw 'Build failed' }
    cmake --install build --prefix dist
    if ($LASTEXITCODE) { throw 'Could not install executable' }
    .\build\export_landing.exe dist/index.html
    if ($LASTEXITCODE) { throw 'Could not export landing page' }
    Get-FileHash dist/Priblizit.exe
} finally {
    $env:PATH = $oldPath
    Pop-Location
}
