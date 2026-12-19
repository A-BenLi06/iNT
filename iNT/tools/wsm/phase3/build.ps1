# SPDX-License-Identifier: GPL-3.0-only
#requires -Version 7.3
param([switch]$RuntimeOnly, [switch]$UpstreamTests, [string]$OutputDirectory,
      [string]$ExportSource, [string]$RustBin, [string]$CargoHome)
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
$source = $PSScriptRoot
if ($OutputDirectory) { $OutputDirectory = [IO.Path]::GetFullPath($OutputDirectory, $PWD.Path) }
if ($ExportSource) {
    $ExportSource = [IO.Path]::GetFullPath($ExportSource, $PWD.Path)
    $RuntimeOnly = $true
}
$root = (Resolve-Path "$source/../../..").Path
$dir = "$root/.cache/wsm-phase3"
$probe = "$root/.cache/wsm-probe"
$rev = '875f7815d13b744dede55eb4701d214bb811a7cf'
$hash = '2DA8EBDFBF737482AA7AC5A6167C9FEEA0B6CB00617E430ED62B7C934592FD54'
if (($UpstreamTests -or !$RuntimeOnly) -and !(Test-Path "$probe/target/release/iuwp_wsm.dll.lib")) { throw 'Build tools/wsm/build.ps1 first.' }
New-Item -Force -ItemType Directory "$dir/upstream","$dir/client" | Out-Null
$archive = "$dir/wsm-$rev.tar.gz"
if (!(Test-Path $archive)) {
    if (Test-Path "$probe/wsm-$rev.tar.gz") {
        Copy-Item "$probe/wsm-$rev.tar.gz" $archive
    } else {
        Invoke-WebRequest "https://codeload.github.com/teamCreating/wsm/tar.gz/$rev" -OutFile $archive
    }
}
if ((Get-FileHash $archive).Hash -ne $hash) { throw "Unexpected WSM archive: $archive" }
tar.exe -xf $archive -C "$dir/upstream" --strip-components 1

$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
& "$vs\Common7\Tools\Launch-VsDevShell.ps1" -Arch amd64 -HostArch amd64 -SkipAutomaticLocation | Out-Null
$env:CARGO_HOME = $CargoHome ? [IO.Path]::GetFullPath($CargoHome, $PWD.Path) : "$dir/cargo-home"
if (!$RustBin -and (Test-Path "$probe/toolchain/bin/rustc.exe")) { $RustBin = "$probe/toolchain/bin" }
if ($RustBin) { $env:PATH = "$(Resolve-Path -LiteralPath $RustBin);$env:PATH" }

if ($UpstreamTests) {
    Set-Location "$dir/upstream"
    # Use existing native libraries only for upstream tests which link the full runtime.
    $env:PHASE3_LIBS = "$probe/out/lib"
    $env:CARGO_TARGET_DIR = "$dir/target"
    (Get-Content "$source/../build.rs" -Raw).Replace('std::env::current_dir().unwrap().join("out/lib")',
        'std::path::PathBuf::from(std::env::var_os("PHASE3_LIBS").unwrap())') |
        Set-Content crates/wsm-dynarmic-sys/build.rs
    cargo test --locked --release --test phase3_ipc --test phase3_abi --test macho_loader_and_mig
}

Set-Location "$dir/client"
Copy-Item "$source/*.rs","$source/Cargo.toml","$source/Cargo.lock" .
foreach ($mod in 'ipc','ipc.rs','vm.rs','shared.rs','session.rs') {
    Copy-Item -Recurse -Force "../upstream/src/$mod" .
}
$patches = @('sender', 'restart', 'managed', 'vectors', 'generation', 'private', 'catalog', 'boot',
             'boot-audit', 'boot-audit-version', 'catalog-grant')
# Run at the workspace root. In a subdirectory Git silently skips patches
# with a diff --git header if --directory omits the repository prefix.
$workspace = Split-Path -Parent $root
$client = [IO.Path]::GetRelativePath($workspace, "$dir/client").Replace('\', '/')
foreach ($patch in $patches) {
    git -C $workspace apply --whitespace=error "--directory=$client" "$source/$patch.patch"
}
if ($ExportSource) {
    New-Item -ItemType Directory -Path $ExportSource, "$ExportSource/phase3", "$ExportSource/origins",
        "$ExportSource/upstream/src/bin" | Out-Null
    Copy-Item -Path '*.rs', 'Cargo.toml', 'Cargo.lock', 'ipc' -Recurse -Destination "$ExportSource/phase3"
    Copy-Item -LiteralPath "$dir/upstream/src/bin/wsm-sessiond.rs" -Destination "$ExportSource/upstream/src/bin"
    Copy-Item -LiteralPath $archive, "$dir/upstream/LICENSE" -Destination "$ExportSource/origins"
    foreach ($patch in $patches) {
        Copy-Item -LiteralPath "$source/$patch.patch" -Destination "$ExportSource/origins"
    }
    Copy-Item -LiteralPath "$source/README.md", "$source/build.ps1" -Destination "$ExportSource/origins"
    [ordered]@{ revision = $rev; sha256 = $hash.ToLowerInvariant(); patches = $patches } |
        ConvertTo-Json -Depth 3 | Set-Content -LiteralPath "$ExportSource/origins/wsm.json" -Encoding utf8
    return
}
$env:CARGO_TARGET_DIR = "$dir/bin"
cargo test --locked --lib --release -- maximum_protection restart_tests managed_endpoints managed_catalog invalid_token boot_bootstrap
cargo build --locked --release

$out = "$dir/bin/release"
if ($OutputDirectory) {
    New-Item -Force -ItemType Directory $OutputDirectory | Out-Null
    Copy-Item "$out/iuwp_phase3.dll","$out/phase3-sessiond.exe" $OutputDirectory
}
if ($RuntimeOnly) { return }
$zig = "$root/.venv/Lib/site-packages/ziglang/zig.exe"
Set-Location $out
Copy-Item "$probe/target/release/iuwp_wsm.dll" .
& $zig cc -target aarch64-ios -c -O2 -ffreestanding -mno-red-zone -fno-stack-protector "-I$root/tests/guest" "$source/echo.c" -o echo.o
& $zig build-exe echo.o -target aarch64-ios "-L$root/.venv/Lib/site-packages/ziglang/lib/libc/darwin" -fentry=_main -fno-compiler-rt '-femit-bin=echo-arm64'
$common = @('c++','-std=c++20','-municode','-target','x86_64-windows-gnu','-O2',"-I$root/third_party/idroid",
    "-I$root/src", "-I$root/build/x64/include", "$root/src/main.cpp", "$root/src/windows/desktop.cpp",
    "$root/build/x64/unicorn.a", '-luser32','-lgdi32','-lole32','-luuid','-lwinmm',
    '-lbcrypt','-lntdll','-lws2_32','-liphlpapi','-lcrypt32','-limm32')
& $zig @common "$root/src/execution/unicorn.cpp" -o uc.exe
& $zig @common "$source/../probe.cpp" "$probe/target/release/iuwp_wsm.dll.lib" -o probe.exe
& ./verify.exe
