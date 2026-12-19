#requires -Version 7.0
# SPDX-License-Identifier: GPL-3.0-only

function Invoke-ProbeTool($Program) {
    & $Program @args
    if ($LASTEXITCODE -ne 0) { throw "$Program failed with $LASTEXITCODE" }
}

function Update-Dependency([string]$Path, [string]$Old, [string]$New) {
    $content = Get-Content -Raw -LiteralPath $Path
    if (!$content.Contains($Old)) { throw "Unexpected version of $Path" }
    $content.Replace($Old, $New) | Set-Content -LiteralPath $Path -NoNewline -Encoding utf8
}

function Get-WsmSourceArchive([string]$Row, [string]$CacheDirectory) {
    $name, $repo, $commit, $digest = $Row.Split(' ')
    $archive = "$CacheDirectory/$name-$commit.tar.gz"
    $download = !(Test-Path -LiteralPath $archive)
    $path = if ($download) { "$archive.partial" } else { $archive }
    if ($download) {
        Invoke-ProbeTool curl.exe -fsSL --retry 2 "https://codeload.github.com/$repo/tar.gz/$commit" -o $path
    }
    if ((Get-FileHash -LiteralPath $path).Hash -ne $digest) { throw "Bad checksum for $path" }
    if ($download) { Move-Item -LiteralPath $path -Destination $archive }
    return $archive
}

# Reuse the verified archives only. Each runtime has a separate source tree
# because the iNT probe adds its own execution budget and register ABI.
function Initialize-WsmDynarmic {
    param(
        [Parameter(Mandatory)][string]$SourceDirectory,
        [Parameter(Mandatory)][string]$CacheDirectory,
        [switch]$Probe
    )
    $lock = Join-Path $PSScriptRoot 'sources.lock'
    $revision = (Get-FileHash $lock).Hash
    $vendor = "$SourceDirectory/vendor/dynarmic"
    $stamp = if ($Probe) { "$CacheDirectory/.prepared" } else { "$vendor/.prepared" }
    if (Test-Path -LiteralPath $stamp) {
        if ((Get-Content -LiteralPath $stamp) -ne $revision) {
            throw "Dependency lock changed. Move the prepared tree containing $stamp and rebuild."
        }
        return
    }
    $tree = if ($Probe) { $SourceDirectory } else { $vendor }
    if (Test-Path -LiteralPath $tree) { throw "Existing unverified source tree at $tree. Move it before retrying." }
    New-Item -ItemType Directory -Force -Path $CacheDirectory | Out-Null
    $rows = Get-Content -LiteralPath $lock | Where-Object { $Probe -or !$_.StartsWith('wsm ') }
    foreach ($row in $rows) { Get-WsmSourceArchive $row $CacheDirectory | Out-Null }
    foreach ($row in $rows) {
        $name, $repo, $commit, $digest = $row.Split(' ')
        $dest = switch ($name) {
            wsm { $SourceDirectory }
            dynarmic { $vendor }
            default { "$vendor/externals/$name" }
        }
        New-Item -ItemType Directory -Force $dest | Out-Null
        Invoke-ProbeTool tar.exe -xf "$CacheDirectory/$name-$commit.tar.gz" -C $dest --strip-components 1
    }
    # The WSM parent project already provides the required Boost header targets.
    Update-Dependency "$vendor/CMakeLists.txt" 'find_package(Boost 1.57 REQUIRED)' `
        "if(NOT TARGET Boost::headers)`n    find_package(Boost 1.57 REQUIRED)`nendif()"
    if ($Probe) {
        # This revision has no cold-block interpreter. Only accept the pure JIT mode.
        Update-Dependency "$SourceDirectory/crates/wsm-dynarmic-sys/cpp/wsm_dynarmic.cpp" `
            'uc.interpret_threshold = config->interpret_threshold;' 'if (config->interpret_threshold != 0) return nullptr;'
    }
    # This build enables only A64. One entry indexes a WSM 16 KiB guest page.
    Update-Dependency "$vendor/src/dynarmic/backend/x64/emit_x64_memory.h" `
        'constexpr size_t page_bits = 12;' 'constexpr size_t page_bits = 14;'
    $x64 = "$vendor/src/dynarmic/backend/x64"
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
    Set-Content -LiteralPath $stamp -Value $revision
}
