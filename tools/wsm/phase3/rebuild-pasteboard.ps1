#requires -Version 7.3
# SPDX-License-Identifier: GPL-3.0-only
param(
    [Parameter(Mandatory)] [string]$OutputDirectory,
    [Parameter(Mandatory)] [string]$Python,
    [Parameter(Mandatory)] [string]$Zig,
    [Parameter(Mandatory)] [string]$DarwinLinker
)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
$output = [IO.Path]::GetFullPath($OutputDirectory, $PWD.Path)
$Python = (Resolve-Path -LiteralPath $Python).Path
$Zig = (Resolve-Path -LiteralPath $Zig).Path
$DarwinLinker = (Resolve-Path -LiteralPath $DarwinLinker).Path
$rust = & rustc -vV
if ($rust -notcontains 'host: x86_64-pc-windows-msvc' -or
    $rust -notcontains 'commit-hash: 1159e78c4747b02ef996e55082b704c09b970588') {
    throw 'The release requires Rust 1.90.0 x86_64-pc-windows-msvc'
}
if ((& $Zig version) -ne '0.14.1') { throw 'The worker requires Zig 0.14.1' }
if (!(Get-Command link.exe -ErrorAction SilentlyContinue)) { throw 'Use the MSVC x64 Developer PowerShell' }

New-Item -ItemType Directory -Force $output, "$output/Runtime" | Out-Null
$savedFlags = $env:RUSTFLAGS
Push-Location -LiteralPath "$PSScriptRoot/phase3"
try {
    $env:RUSTFLAGS = '-C target-feature=+crt-static'
    $target = "$output/target"
    cargo build --offline --locked --release --lib --bin phase3-sessiond --target x86_64-pc-windows-msvc --target-dir $target
    $release = "$target/x86_64-pc-windows-msvc/release"
    Copy-Item -LiteralPath "$release/iuwp_phase3.dll", "$release/phase3-sessiond.exe" -Destination $output
    & $Python -B "$PSScriptRoot/tests/bridge.py" --pasted-worker --output-directory "$output/Runtime" `
        --zig $Zig --rust-lld $DarwinLinker
} finally {
    Pop-Location
    $env:RUSTFLAGS = $savedFlags
}
