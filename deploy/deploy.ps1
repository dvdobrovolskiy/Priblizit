param([string]$Target = 'main-server', [switch]$Provision)
$ErrorActionPreference = 'Stop'
function Assert-Exit([string]$Task) {
    if ($LASTEXITCODE) { throw "$Task failed ($LASTEXITCODE)" }
}
function Invoke-PriblizitRemote([string]$Command) {
    ssh -o BatchMode=yes $Target $Command
    Assert-Exit 'Remote command'
}
Push-Location (Split-Path -Parent $PSScriptRoot)
try {
    docker build -q -t priblizit:phase1 .
    Assert-Exit 'Image build'
    docker save --output dist/image.tar priblizit:phase1
    Assert-Exit 'Image export'
    Invoke-PriblizitRemote 'set -e; umask 077; mkdir -p ~/priblizit; docker network inspect infra_net >/dev/null'
    scp -q dist/image.tar deploy/compose.yaml deploy/route.sh deploy/priblizit.dobrovolskiy.com.caddy "$($Target):priblizit/"
    Assert-Exit 'Upload'
    if ($Provision) {
        $folder = Join-Path $env:LOCALAPPDATA Priblizit
        $file = Join-Path $folder admin.txt
        if (!(Test-Path -LiteralPath $file)) {
            New-Item -ItemType Directory -Force -Path $folder | Out-Null
            $user = [System.Security.Principal.WindowsIdentity]::GetCurrent().Name
            icacls $folder /inheritance:r /grant:r "$($user):(OI)(CI)F" | Out-Null
            Assert-Exit 'Protect local credential folder'
            $bytes = New-Object byte[] 24
            [System.Security.Cryptography.RandomNumberGenerator]::Create().GetBytes($bytes)
            [IO.File]::WriteAllText($file, [Convert]::ToBase64String($bytes))
        }
        $secret = [IO.File]::ReadAllText($file).Trim()
        "PRIBLIZIT_ADMIN=$secret" | ssh -o BatchMode=yes $Target 'set -e; cd ~/priblizit; umask 077; if ! test -e .env; then tr -d "\r" > .env; else tr -d "\r" | cmp -s - .env; fi'
        Assert-Exit 'Install or verify credential'
    }
    Invoke-PriblizitRemote 'set -e; cd ~/priblizit; test -s .env; docker load -i image.tar; docker compose up -d; docker exec caddy wget -qO- http://priblizit:8080/health'
    & "$PSScriptRoot\downloads.ps1" -Target $Target
    if ($Provision) {
        Invoke-PriblizitRemote 'cd ~/priblizit && tr -d "\r" < route.sh | sh'
    }
} finally {
    Pop-Location
}
