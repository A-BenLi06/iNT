#requires -Version 7.0
# SPDX-License-Identifier: GPL-3.0-only
[CmdletBinding()]
param([ValidateRange(1, 32)][int]$Jobs = 2)
$ErrorActionPreference = 'Stop'
$root = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$cache = Join-Path $root '.cache/wsm-probe'
$zig = Join-Path $root '.venv/Lib/site-packages/ziglang/zig.exe'
if (!(Test-Path $zig) -or !(Test-Path "$root/build/hello") -or !(Test-Path "$root/build/x64/unicorn.a")) {
    throw 'Build the normal x64 iUWP host and guest fixtures with ./build.ps1 -Test first.'
}

. "$root/../tools/wsm/dynarmic.ps1"
New-Item -ItemType Directory -Force -Path $cache | Out-Null
Push-Location $cache
try {
    Initialize-WsmDynarmic -SourceDirectory "$cache/wsm" -CacheDirectory $cache -Probe
    . "$PSScriptRoot/ticks.ps1"
    Enable-WsmTicks 'wsm/crates/wsm-dynarmic-sys/cpp/wsm_dynarmic.cpp'
    # Use adapted copies, preserving the original modules for repeat builds.
    Copy-Item wsm/src/vm.rs pages.rs
    Update-Dependency pages.rs 'let mut cur = vaddr;' 'let mut cur = crate::data_address(vaddr);'
    . "$PSScriptRoot/shared.ps1"
    Enable-WsmShared 'pages.rs'
    Copy-Item wsm/src/dynarmic.rs cpu.rs
    # Windows reserves this range and commits it in small steps. With
    # WSM's 64 MiB limit the JIT evicts all translations during UIKit startup.
    Update-Dependency cpu.rs 'code_cache_size: 64 * 1024 * 1024,' 'code_cache_size: 512 * 1024 * 1024,'
    Update-Dependency cpu.rs '*out_insn = word' '*out_insn = crate::decode_instruction(word)'
    . "$PSScriptRoot/vectors.ps1"
    Enable-WsmVectorTransfer 'wsm/crates/wsm-dynarmic-sys/cpp/wsm_dynarmic.cpp' 'cpu.rs'
    Add-Content cpu.rs -Encoding utf8 -Value @'
impl DynarmicCpu {
    pub fn clear_monitor(&mut self) {
        unsafe { ffi::wsm_dynarmic_clear_exclusive_state(self.jit); }
    }
}
'@
    foreach ($file in 'Cargo.lock','Cargo.toml','build.rs','bridge.rs') {
        Copy-Item (Join-Path $PSScriptRoot $file) -Destination $cache
    }

    $vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products '*' `
        -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 Microsoft.VisualStudio.Component.VC.CMake.Project -property installationPath
    if (!$vs) { throw 'Install the MSVC x64 toolset and CMake tools for Windows.' }
    & "$vs\Common7\Tools\Launch-VsDevShell.ps1" -Arch amd64 -HostArch amd64 -SkipAutomaticLocation | Out-Null
    $env:VSLANG = '1033'
    $env:CARGO_HOME = "$cache/cargo-home"
    if (Test-Path toolchain/bin/rustc.exe) { $env:PATH = "$cache/toolchain/bin;$env:PATH" }
    Invoke-ProbeTool cmake -S wsm/crates/wsm-dynarmic-sys -B probe-x64 -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=out
    Invoke-ProbeTool cmake --build probe-x64 --target install --parallel $Jobs
    Invoke-ProbeTool cargo test --lib --locked --release
    Invoke-ProbeTool cargo build --locked --release
    Copy-Item target/release/iuwp_wsm.dll -Destination $cache
    Invoke-ProbeTool $zig cc -target aarch64-ios -c -O2 -ffreestanding -mno-red-zone -fno-stack-protector `
        "$PSScriptRoot/cow.c" -o cow.o
    Invoke-ProbeTool $zig build-exe cow.o -target aarch64-ios "-L$root/.venv/Lib/site-packages/ziglang/lib/libc/darwin" `
        -fentry=_main -fno-compiler-rt '-femit-bin=cow'
    Invoke-ProbeTool $zig c++ -std=c++20 -municode -target x86_64-windows-gnu -O2 -Wall -Wextra "-I$root/third_party/idroid" `
        "-I$root/src" "-I$root/build/x64/include" "$root/src/main.cpp" "$root/src/windows/desktop.cpp" "$PSScriptRoot/probe.cpp" `
        target/release/iuwp_wsm.dll.lib "$root/build/x64/unicorn.a" -luser32 -lgdi32 -lole32 -luuid -lwinmm `
        -lbcrypt -lntdll -lws2_32 -liphlpapi -lcrypt32 -limm32 -o probe.exe
    Invoke-ProbeTool "$root/.venv/Scripts/python.exe" "$PSScriptRoot/compare.py"
} finally {
    Pop-Location
}
