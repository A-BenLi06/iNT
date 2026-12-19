#requires -Version 7.3
[CmdletBinding()]
param(
    [ValidateSet('Quick', 'Kernel', 'Framework', 'Applications', 'Services', 'Performance', 'SystemBoot', 'Platform', 'Full', 'Shared', 'WSM')]
    [string]$Suite = 'Quick',
    [string[]]$Case,
    [string]$Sysroot,
    [string]$NotifyProbe = "$PSScriptRoot/iNT/build/notify/Bundle/notify",
    [string]$AidokuIpa,
    [string]$UtmIpa,
    [string]$CalculatorIpa,
    [string]$TrustSysroot,
    [string]$TrustChain,
    [string]$BootSysroot,
    [string]$PortableZip,
    [ValidateRange(1, 20)][int]$Repeat = 3,
    [ValidateRange(2, 64)][int]$BootProcessLimit
)
$ErrorActionPreference = 'Stop'
if ($Suite -in 'WSM', 'Shared') {
    if ($PSBoundParameters.Keys | Where-Object { $_ -ne 'Suite' }) {
        throw "The $Suite suite does not use iNT-specific parameters."
    }
    if ($Suite -eq 'WSM') {
        & pwsh -NoProfile -File "$PSScriptRoot/wsm/scripts/build.ps1" -Test
    } else {
        & "$PSScriptRoot/iNT/.venv/Scripts/python.exe" -B "$PSScriptRoot/integration/darwin.py" `
            "$PSScriptRoot/iNT/build/iuwp.exe" "$PSScriptRoot/wsm/target/release/wsm.exe" `
            --launcher "$PSScriptRoot/wsapple.ps1"
    }
    exit $LASTEXITCODE
}
& "$PSScriptRoot/iNT/test.ps1" @PSBoundParameters
if ($LASTEXITCODE) { exit $LASTEXITCODE }
