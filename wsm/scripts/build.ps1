#requires -Version 7.3
# SPDX-License-Identifier: GPL-3.0-only
[CmdletBinding()]
param(
    [switch]$Test,
    [ValidateRange(1, 32)][int]$Jobs = 4,
    [string]$RustBin,
    [string]$CargoHome
)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
$wsm = Split-Path -Parent $PSScriptRoot
$root = Split-Path -Parent $wsm
$probe = Join-Path $root '.cache/wsm-probe'
. "$root/tools/wsm/dynarmic.ps1"

$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products '*' `
    -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 Microsoft.VisualStudio.Component.VC.CMake.Project `
    -property installationPath
if (!$vs) { throw 'Install Visual Studio with the MSVC x64 and Windows CMake tools.' }
& "$vs\Common7\Tools\Launch-VsDevShell.ps1" -Arch amd64 -HostArch amd64 -SkipAutomaticLocation | Out-Null
$env:VSLANG = '1033'
if (!$RustBin -and (Test-Path -LiteralPath "$probe/toolchain/bin/rustc.exe")) {
    $RustBin = "$probe/toolchain/bin"
}
if ($RustBin) { $env:PATH = "$(Resolve-Path -LiteralPath $RustBin);$env:PATH" }
if (!$CargoHome -and !$env:CARGO_HOME -and (Test-Path -LiteralPath "$root/.cache/wsm-phase3/cargo-home")) {
    $CargoHome = "$root/.cache/wsm-phase3/cargo-home"
}
if ($CargoHome) { $env:CARGO_HOME = [IO.Path]::GetFullPath($CargoHome, $PWD.Path) }
if (!(Get-Command cargo.exe -ErrorAction SilentlyContinue) -or
    !((rustc.exe -vV) -contains 'host: x86_64-pc-windows-msvc')) {
    throw 'Install Rust and Cargo for x86_64-pc-windows-msvc or pass -RustBin.'
}

Initialize-WsmDynarmic -SourceDirectory $wsm -CacheDirectory $probe
Push-Location -LiteralPath $wsm
try {
    $env:CARGO_TARGET_DIR = "$wsm/target"
    cargo.exe build --locked --release --workspace --bins --jobs $Jobs
    if ($Test) {
        & "$wsm/target/release/wsm.exe"
        cargo.exe test --locked --release --workspace --all-targets --no-fail-fast --jobs $Jobs
    }
} finally {
    Pop-Location
}
