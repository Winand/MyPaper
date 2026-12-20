[CmdletBinding()]
param([string]$Version, [switch]$Publish)
$ErrorActionPreference = 'Stop'
Push-Location (Split-Path -Parent $PSScriptRoot)
try {
    $actual = (Get-Content -Raw version.txt).Trim()
    if ($Version -and $Version -cne $actual) { throw 'Update version.txt and commit before releasing.' }
    if ($Publish -and !$Version) { throw 'Confirm the release with -Version and -Publish.' }
    if (!$env:IDF_PATH) {
        $profilePath = 'C:\Espressif\tools\Microsoft.v6.1.PowerShell_profile.ps1'
        if (!(Test-Path $profilePath)) { throw 'Activate ESP-IDF 6.1 first.' }
        & $profilePath
    }
    $env:PYTHONUTF8 = '1'
    $options = @()
    if ($Publish) { $options += '--publish' }
    & python tools/release_s31.py --check @options
    if ($LASTEXITCODE) { throw 'Preflight failed' }
    & ./scripts/build-board.ps1 -Board MyPaperS31 -Action build
    & ./scripts/build-emulator.ps1 -Action build
    if ((Get-Content -Raw version.txt).Trim() -cne $actual) { throw 'Version changed during build' }
    & python tools/release_s31.py @options
    if ($LASTEXITCODE) { throw 'Release failed' }
} finally { Pop-Location }
