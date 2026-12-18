# SPDX-License-Identifier: GPL-3.0-only
#requires -Version 7.3
param([switch]$UpstreamTests)
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
$source = $PSScriptRoot
$root = (Resolve-Path "$source/../../..").Path
$dir = "$root/.cache/wsm-phase3"
$probe = "$root/.cache/wsm-probe"
$rev = '875f7815d13b744dede55eb4701d214bb811a7cf'
$hash = '2DA8EBDFBF737482AA7AC5A6167C9FEEA0B6CB00617E430ED62B7C934592FD54'
if (!(Test-Path "$probe/target/release/iuwp_wsm.dll.lib")) { throw 'Build tools/wsm/build.ps1 first.' }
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
$env:CARGO_HOME = "$dir/cargo-home"
if (Test-Path "$probe/toolchain/bin/rustc.exe") { $env:PATH = "$probe/toolchain/bin;$env:PATH" }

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
$env:CARGO_TARGET_DIR = "$dir/bin"
cargo test --locked --lib --release maximum_protection
cargo build --locked --release

# Work from a committed snapshot. Refuse to patch an ambiguous injection point.
$zig = "$root/.venv/Lib/site-packages/ziglang/zig.exe"
$out = "$dir/bin/release"
git -C $root archive --format=tar -o "$dir/src.tar" HEAD src
tar.exe -xf "$dir/src.tar" -C $dir
Copy-Item "$source/phase3.hpp" "$dir/src/"
$file = "$dir/src/process.hpp"
$code = Get-Content $file -Raw
if ($code.Split('friend class Ports;', [System.StringSplitOptions]::None).Count -ne 2) { throw 'Unexpected Process layout' }
Set-Content $file ($code.Replace('friend class Ports;', 'friend class Ports; friend class Phase3;')) -Encoding utf8
$file = "$dir/src/ports.hpp"
$code = (Get-Content $file -Raw).Replace("`r`n", "`n")
$anchor = "if (m.options & 1)`n            if (auto code = send(guest, m,"
$dispatch = @"
if (auto result = phase3.message(guest, m, uint32_t(a[packed ? 7 : 5]), [this] { return newName(); }))
            return *result;
        $anchor
"@
foreach ($pair in @(
    @('#include "kernel/ipc_types.h"', "#include `"phase3.hpp`""),
    @('class Ports {', "class Ports {`n    Phase3 phase3;"),
    @('case M_mach_msg_trap:', "case 20001: return phase3.control(a, [this] { return newName(); });`n        case M_mach_msg_trap:"),
    @($anchor, $dispatch)
)) {
    if ($code.Split([string]$pair[0], [System.StringSplitOptions]::None).Count -ne 2) { throw "Unexpected Ports layout: $($pair[0])" }
    $code = $code.Replace($pair[0], $pair[1])
}
Set-Content $file $code -Encoding utf8
Set-Location $out
Copy-Item "$probe/target/release/iuwp_wsm.dll" .
& $zig cc -target aarch64-ios -c -O2 -ffreestanding -mno-red-zone -fno-stack-protector "-I$root/tests/guest" "$source/echo.c" -o echo.o
& $zig build-exe echo.o -target aarch64-ios "-L$root/.venv/Lib/site-packages/ziglang/lib/libc/darwin" -fentry=_main -fno-compiler-rt '-femit-bin=echo-arm64'
$common = @('c++','-std=c++20','-municode','-target','x86_64-windows-gnu','-O2',"-I$root/third_party/idroid",
    "-I$dir/src", "-I$root/src", "-I$root/build/x64/include", "$dir/src/main.cpp", "$dir/src/desktop.cpp",
    'iuwp_phase3.dll.lib', "$root/build/x64/unicorn.a", '-luser32','-lgdi32','-lole32','-luuid','-lwinmm',
    '-lbcrypt','-lntdll','-lws2_32','-liphlpapi','-lcrypt32')
& $zig @common "$dir/src/unicorn.cpp" -o uc.exe
& $zig @common "$source/../probe.cpp" "$probe/target/release/iuwp_wsm.dll.lib" -o probe.exe
& ./verify.exe
