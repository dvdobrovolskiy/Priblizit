# Run on a clean Windows profile. Avoid replacing a real installation.
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$target = Join-Path $root "dist\test-install-$([guid]::NewGuid().ToString('N'))"
$entry = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\{39B4EA8E-F711-4C36-9678-80B6D81752C3}_is1'
if (Test-Path -LiteralPath $entry) { throw 'Priblizit is already installed in this profile.' }
$setup = Join-Path $root 'dist\PriblizitSetup.exe'
$flags = '/VERYSILENT /SUPPRESSMSGBOXES /NORESTART /SP-'
$uninstall = Join-Path $target 'unins000.exe'
try {
    $proc = Start-Process -FilePath $setup -ArgumentList "$flags /NOICONS /TASKS= /DIR=""$target""" -WindowStyle Hidden -Wait -PassThru
    if ($proc.ExitCode) { throw "Setup failed ($($proc.ExitCode))" }
    $installed = Join-Path $target 'Priblizit.exe'
    if ((Get-FileHash $installed).Hash -ne (Get-FileHash "$root\dist\Priblizit.exe").Hash) {
        throw 'Installed executable differs from the build.'
    }
    $version = (Get-Content "$root\version.txt" -Raw).Trim()
    if ((Get-ItemProperty -LiteralPath $entry).DisplayVersion -ne $version) { throw 'Wrong version' }
    $proc = Start-Process -FilePath $installed -ArgumentList '--probe' -WindowStyle Hidden -Wait -PassThru -Environment @{PRIBLIZIT_KEY=''}
    if ($proc.ExitCode -ne 3) { throw 'Installed app failed to start and reject the missing test key' }
} finally {
    if (Test-Path -LiteralPath $uninstall) {
        $proc = Start-Process -FilePath $uninstall -ArgumentList $flags -WindowStyle Hidden -Wait -PassThru
        if ($proc.ExitCode) { throw 'Uninstall failed' }
    }
}
if ((Test-Path -LiteralPath $entry) -or (Test-Path -LiteralPath $installed)) { throw 'Incomplete removal' }
Write-Host "Priblizit $version installed, launched and uninstalled successfully."
