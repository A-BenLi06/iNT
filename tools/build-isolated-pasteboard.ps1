#requires -Version 7.3
# SPDX-License-Identifier: GPL-3.0-only
param(
    [string]$OutputDirectory = "$PSScriptRoot/../build/isolated-pasteboard",
    [string]$Python = "$PSScriptRoot/../.venv/Scripts/python.exe",
    [string]$Zig = "$PSScriptRoot/../.venv/Lib/site-packages/ziglang/zig.exe",
    [string]$DarwinLinker = "$PSScriptRoot/../.cache/rust-lld.exe",
    [string]$RustBin,
    [string]$CargoHome
)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
$root = (Resolve-Path -LiteralPath "$PSScriptRoot/..").Path
$output = [IO.Path]::GetFullPath($OutputDirectory, $PWD.Path)
$Python = (Resolve-Path -LiteralPath $Python).Path
$Zig = (Resolve-Path -LiteralPath $Zig).Path
$DarwinLinker = (Resolve-Path -LiteralPath $DarwinLinker).Path
if ($RustBin) { $RustBin = (Resolve-Path -LiteralPath $RustBin).Path }
if ($CargoHome) { $CargoHome = [IO.Path]::GetFullPath($CargoHome, $PWD.Path) }
$linkerHash = '588a1d5b36a486eb939200074392a1e48078ced734963395410f91cf932e2e28'
if ((Get-FileHash -LiteralPath $DarwinLinker).Hash -ne $linkerHash) {
    throw 'Use the pinned Rust 1.87.0 rust-lld.exe from tests/ld64.py'
}

$build = (New-Item -Force -ItemType Directory -Path "$root/build").FullName
$stage = (New-Item -ItemType Directory -Path "$build/pasteboard-$([guid]::NewGuid().ToString('N'))").FullName
$source = "$stage/source"
$files = @('phase3-sessiond.exe', 'iuwp_phase3.dll', 'Runtime/iUWPPasted')
$rustSource = 'rust-src-1.90.0.tar.xz'
$rustSourceHash = 'cde088d57064d151b2236f4619aea4a8207e0709eb3035ddc6617d609ab7d453'
function Get-Digest([string]$path) { (Get-FileHash -LiteralPath $path).Hash.ToLowerInvariant() }

Push-Location -LiteralPath $root
try {
    & "$PSScriptRoot/wsm/phase3/build.ps1" -ExportSource $source -RustBin $RustBin -CargoHome $CargoHome
    Set-Location -LiteralPath "$source/phase3"
    New-Item -ItemType Directory -Path '.cargo' | Out-Null
    cargo vendor --locked --versioned-dirs vendor | Set-Content -LiteralPath '.cargo/config.toml' -Encoding utf8
    $meta = cargo metadata --format-version 1 --offline --locked --filter-platform x86_64-pc-windows-msvc |
        ConvertFrom-Json -AsHashtable
    $dependencies = @(foreach ($crate in $meta.packages | Where-Object source) {
        if ($crate.id -notin $meta.resolve.nodes.id) { continue }
        if ($crate.license -notin @('MIT', 'MIT OR Apache-2.0', 'Unlicense OR MIT', '(MIT OR Apache-2.0) AND Unicode-3.0') -or
            !(Get-ChildItem -LiteralPath (Split-Path -Parent $crate.manifest_path) -File -Filter 'LICENSE*')) {
            throw "Review the Windows dependency $($crate.name) $($crate.version) ($($crate.license))"
        }
        [ordered]@{ name = $crate.name; version = $crate.version; license = $crate.license }
    })
    $dependencies | ConvertTo-Json -Depth 3 | Set-Content -LiteralPath "$source/origins/windows-crates.json" -Encoding utf8

    $cachedRustSource = "$root/.cache/wsm-phase3/$rustSource"
    if (!(Test-Path -LiteralPath $cachedRustSource -PathType Leaf)) {
        $download = "$stage/$rustSource"
        Invoke-WebRequest "https://static.rust-lang.org/dist/$rustSource" -OutFile $download
        if ((Get-Digest $download) -ne $rustSourceHash) { throw 'Unexpected Rust standard library source archive' }
        [IO.File]::Move($download, $cachedRustSource, $true)
    }
    if ((Get-Digest $cachedRustSource) -ne $rustSourceHash) { throw 'Unexpected Rust standard library source archive' }
    Copy-Item -LiteralPath $cachedRustSource -Destination "$source/origins"

    New-Item -ItemType Directory -Path "$source/tests", "$source/src/guest", "$source/third_party/ioswine" | Out-Null
    Copy-Item -LiteralPath "$root/tests/bridge.py", "$root/tests/ld64.py" -Destination "$source/tests"
    Copy-Item -LiteralPath "$root/src/guest/pasteboard.m" -Destination "$source/src/guest"
    Copy-Item -LiteralPath "$root/third_party/ioswine/pasted" -Recurse -Destination "$source/third_party/ioswine"
    Copy-Item -LiteralPath "$root/third_party/ioswine/LICENSE" -Destination "$source/third_party/ioswine"
    Copy-Item -LiteralPath "$PSScriptRoot/wsm/phase3/rebuild-pasteboard.ps1" -Destination "$source/rebuild.ps1"
    Copy-Item -LiteralPath "$PSScriptRoot/wsm/phase3/PASTEBOARD-NOTICES.txt" -Destination "$source/NOTICE.txt"

    & "$source/rebuild.ps1" -OutputDirectory "$stage/artifacts" -Python $Python -Zig $Zig -DarwinLinker $DarwinLinker
    foreach ($name in 'phase3-sessiond.exe', 'iuwp_phase3.dll') {
        $imports = dumpbin /dependents "$stage/artifacts/$name"
        if ($imports -match '\b(?:VCRUNTIME|MSVCP)[\w.]*\.dll') {
            throw "$name unexpectedly depends on a separate Visual C++ redistributable"
        }
    }

    $sourceArchive = "$stage/pasteboard-source.zip"
    [IO.Compression.ZipFile]::CreateFromDirectory($source, $sourceArchive)
    $hashes = [ordered]@{}
    foreach ($name in $files) { $hashes[$name] = Get-Digest "$stage/artifacts/$name" }
    $manifest = [ordered]@{
        schema = 1
        platform = 'win-x64'
        wsm = Get-Content -LiteralPath "$source/origins/wsm.json" -Raw | ConvertFrom-Json -AsHashtable
        ioswineRevision = '6abc931e37d9c687ef03eb7d73f2ecf081ef236a'
        versions = [ordered]@{ rust = (& rustc --version); zig = (& $Zig version); darwinLinker = (& $DarwinLinker -flavor darwin --version) }
        windowsCrates = $dependencies
        binaries = $hashes
        sourceSha256 = Get-Digest $sourceArchive
        noticeSha256 = Get-Digest "$source/NOTICE.txt"
    }
    $manifest | ConvertTo-Json -Depth 7 | Set-Content -LiteralPath "$stage/pasteboard-distribution.json" -Encoding utf8
    New-Item -ItemType Directory -Force $output, "$output/Runtime" | Out-Null
    foreach ($name in $files) { [IO.File]::Move("$stage/artifacts/$name", "$output/$name", $true) }
    [IO.File]::Move($sourceArchive, "$output/pasteboard-source.zip", $true)
    [IO.File]::Move("$source/NOTICE.txt", "$output/pasteboard-NOTICE.txt", $true)
    [IO.File]::Move("$stage/pasteboard-distribution.json", "$output/pasteboard-distribution.json", $true)
    Get-Item -LiteralPath "$output/pasteboard-distribution.json"
} finally {
    Pop-Location
    $resolved = (Resolve-Path -LiteralPath $stage).Path
    if ([IO.Path]::GetDirectoryName($resolved) -eq $build -and
        [IO.Path]::GetFileName($resolved) -match '^pasteboard-[a-f0-9]{32}$') {
        Remove-Item -LiteralPath $resolved -Recurse -Force
    }
}
