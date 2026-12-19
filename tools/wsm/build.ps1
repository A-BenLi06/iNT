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

function Invoke-ProbeTool($Program) {
    & $Program @args
    if ($LASTEXITCODE -ne 0) { throw "$Program failed with $LASTEXITCODE" }
}

function Update-Dependency([string]$Path, [string]$Old, [string]$New) {
    $content = Get-Content -Raw -LiteralPath $Path
    if (!$content.Contains($Old)) { throw "Unexpected version of $Path" }
    $content.Replace($Old, $New) | Set-Content -LiteralPath $Path -NoNewline -Encoding utf8
}

New-Item -ItemType Directory -Force -Path $cache | Out-Null
Push-Location $cache
try {
    $lock = Join-Path $PSScriptRoot 'sources.lock'
    $revision = (Get-FileHash $lock).Hash
    if (!(Test-Path .prepared)) {
        if (Test-Path wsm) { throw "Incomplete checkout in $cache. Rename it before retrying." }
        foreach ($row in Get-Content $lock) {
            $name, $repo, $commit, $digest = $row.Split(' ')
            $archive = "$name-$commit.tar.gz"
            if (!(Test-Path $archive)) {
                Invoke-ProbeTool curl.exe -fsSL --retry 2 "https://codeload.github.com/$repo/tar.gz/$commit" -o $archive
            }
            if ((Get-FileHash $archive).Hash -ne $digest) { throw "Bad checksum for $archive" }
        }
        foreach ($row in Get-Content $lock) {
            $name, $repo, $commit, $digest = $row.Split(' ')
            $dest = switch ($name) {
                wsm { 'wsm' }
                dynarmic { 'wsm/vendor/dynarmic' }
                default { "wsm/vendor/dynarmic/externals/$name" }
            }
            New-Item -ItemType Directory -Force $dest | Out-Null
            Invoke-ProbeTool tar.exe -xf "$name-$commit.tar.gz" -C $dest --strip-components 1
        }
        # The WSM parent project already provides the required Boost header targets.
        Update-Dependency wsm/vendor/dynarmic/CMakeLists.txt 'find_package(Boost 1.57 REQUIRED)' `
            "if(NOT TARGET Boost::headers)`n    find_package(Boost 1.57 REQUIRED)`nendif()"
        # This revision has no cold-block interpreter. Only accept the pure JIT mode.
        Update-Dependency wsm/crates/wsm-dynarmic-sys/cpp/wsm_dynarmic.cpp `
            'uc.interpret_threshold = config->interpret_threshold;' 'if (config->interpret_threshold != 0) return nullptr;'
        # This build enables only A64. One entry indexes a WSM 16 KiB guest page.
        Update-Dependency wsm/vendor/dynarmic/src/dynarmic/backend/x64/emit_x64_memory.h `
            'constexpr size_t page_bits = 12;' 'constexpr size_t page_bits = 14;'
        $x64 = 'wsm/vendor/dynarmic/src/dynarmic/backend/x64'
        Update-Dependency "$x64/a64_emit_x64.h" '#include <map>' "#include <map>`n#include <set>`n#include <atomic>"
        Update-Dependency "$x64/a64_emit_x64.cpp" '__atomic_store_n(reinterpret_cast<u64*>(site_addr), head, __ATOMIC_RELEASE);' `
            'std::atomic_ref<u64>(*reinterpret_cast<u64*>(site_addr)).store(head, std::memory_order_release);'
        Update-Dependency "$x64/a64_emit_x64.cpp" '__atomic_store_n(reinterpret_cast<u64*>(reinterpret_cast<u64>(patch_location) + 2), reinterpret_cast<u64>(target_code_ptr), __ATOMIC_RELEASE);' `
            'std::atomic_ref<u64>(*reinterpret_cast<u64*>(reinterpret_cast<u64>(patch_location) + 2)).store(reinterpret_cast<u64>(target_code_ptr), std::memory_order_release);'
        # Win64 reserves four register home slots. Pass the fifth CAS argument on
        # the stack after that space and preserve 16-byte call alignment.
        Update-Dependency "$x64/a64_emit_x64_memory.cpp" 'code.mov(code.ABI_PARAM5, log2);' `
            "code.sub(rsp, 16);`n        code.mov(qword[rsp + ABI_SHADOW_SPACE], static_cast<u32>(log2));"
        Update-Dependency "$x64/a64_emit_x64_memory.cpp" 'code.CallFunction(&AtomicCASFallback);' `
            "code.CallFunction(&AtomicCASFallback);`n        code.add(rsp, 16);"
        Update-Dependency "$x64/a64_interface.cpp" '#include <ctime>' '#include <chrono>'
        foreach ($var in 't0', 't1') {
            Update-Dependency "$x64/a64_interface.cpp" "timespec $var;`n            clock_gettime(CLOCK_MONOTONIC, &$var);" `
                "const auto $var = std::chrono::steady_clock::now();"
        }
        Update-Dependency "$x64/a64_interface.cpp" '(t1.tv_sec - t0.tv_sec) * 1000000000ull + t1.tv_nsec - t0.tv_nsec' `
            'std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count()'
        Set-Content .prepared $revision
    }
    if ((Get-Content .prepared) -ne $revision) { throw "Dependency lock changed. Rename $cache and rebuild." }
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
        "-I$root/src" "-I$root/build/x64/include" "$root/src/main.cpp" "$root/src/desktop.cpp" "$PSScriptRoot/probe.cpp" `
        target/release/iuwp_wsm.dll.lib "$root/build/x64/unicorn.a" -luser32 -lgdi32 -lole32 -luuid -lwinmm `
        -lbcrypt -lntdll -lws2_32 -liphlpapi -lcrypt32 -limm32 -o probe.exe
    Invoke-ProbeTool "$root/.venv/Scripts/python.exe" "$PSScriptRoot/compare.py"
} finally {
    Pop-Location
}
