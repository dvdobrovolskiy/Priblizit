# Publish the desktop release without restarting the in-memory room server.
param([string]$Target = 'main-server')
$ErrorActionPreference = 'Stop'
Push-Location (Split-Path -Parent $PSScriptRoot)
try {
    $files = 'PriblizitSetup.exe', 'Priblizit.exe', 'index.html'
    $checksums = foreach ($file in $files) {
        $hash = (Get-FileHash -LiteralPath "dist\$file").Hash.ToLowerInvariant()
        "$hash  $file"
    }
    [IO.File]::WriteAllText("$PWD\dist\SHA256SUMS", ($checksums -join [char]10) + [char]10)
    ssh -o BatchMode=yes $Target 'umask 077; mkdir -p ~/priblizit/public'
    if ($LASTEXITCODE) { throw 'Could not create staging folder' }
    scp -q dist/PriblizitSetup.exe dist/Priblizit.exe dist/index.html dist/SHA256SUMS "$($Target):priblizit/public/"
    if ($LASTEXITCODE) { throw 'Release upload failed' }
    ssh -o BatchMode=yes $Target 'set -eu; cd ~/priblizit/public; sha256sum -c SHA256SUMS; docker exec caddy mkdir -p /data/priblizit-public; for asset in PriblizitSetup.exe Priblizit.exe index.html; do dest=/data/priblizit-public/$asset; docker cp "$asset" "caddy:$dest.new"; docker exec caddy mv "$dest.new" "$dest"; done'
    if ($LASTEXITCODE) { throw 'Static release activation failed' }
} finally {
    Pop-Location
}
