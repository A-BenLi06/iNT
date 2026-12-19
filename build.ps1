#requires -Version 7.3
[CmdletBinding()]
param(
    [ValidateSet('iNT', 'WSM', 'All')][string]$Target = 'iNT',
    [switch]$Test,
    [switch]$Arm64,
    [string]$Sysroot,
    [switch]$Library,
    [switch]$Bridge,
    [ValidateRange(1, 32)][int]$Jobs = 4,
    [string]$RustBin,
    [string]$CargoHome
)
$ErrorActionPreference = 'Stop'
if ($Target -eq 'WSM' -and ($Sysroot -or $Library -or $Arm64 -or $Bridge)) {
    throw 'The selected iNT build options require -Target iNT or All.'
}
if ($Sysroot) { $Sysroot = [IO.Path]::GetFullPath($Sysroot, $PWD.ProviderPath) }

# Run MSVC setup in child shells so its PATH, compiler and Cargo variables
# do not affect Zig or the caller. Each runtime owns its own output directory.
function Invoke-WorkspaceBuild([string]$Script, [string[]]$Options) {
    & pwsh -NoProfile -File "$PSScriptRoot/$Script" @Options
    if ($LASTEXITCODE) { throw "$Script failed with exit code $LASTEXITCODE" }
}
$rust = @()
if ($RustBin) { $rust += @('-RustBin', $RustBin) }
if ($CargoHome) { $rust += @('-CargoHome', $CargoHome) }
if ($Target -in 'All', 'WSM') {
    $options = $rust + @('-Jobs', "$Jobs")
    if ($Test -and $Target -eq 'WSM') { $options += '-Test' }
    Invoke-WorkspaceBuild 'wsm/scripts/build.ps1' $options
}
if ($Target -in 'All', 'iNT') {
    if ($Bridge -or $Target -eq 'All') {
        Invoke-WorkspaceBuild 'iNT/tools/wsm/phase3/build.ps1' ($rust + @(
            '-RuntimeOnly', '-OutputDirectory', "$PSScriptRoot/iNT/build"))
    }
    & "$PSScriptRoot/iNT/build.ps1" -Test:$Test -Arm64:$Arm64 -Library:$Library -Sysroot $Sysroot
}
if ($Target -eq 'All' -and $Test) {
    # Verify the shared ABI before the larger Cargo instruction suite.
    Invoke-WorkspaceBuild 'test.ps1' @('-Suite', 'Shared')
    Invoke-WorkspaceBuild 'wsm/scripts/build.ps1' ($options + '-Test')
}
