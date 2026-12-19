#requires -Version 7.0
# SPDX-License-Identifier: GPL-3.0-only

# Called by build.ps1 for both fresh and previously prepared checkouts.
function Enable-WsmTicks([Parameter(Mandatory)][string]$Path) {
    function Set-WsmTickFragment([string]$File, [string]$Old, [string]$New) {
        $content = Get-Content -LiteralPath $File -Raw
        $newline = if ($content.Contains("`r`n")) { "`r`n" } else { "`n" }
        $New = $New -replace '\r?\n', $newline
        if (!$content.Contains($New)) {
            Update-Dependency $File $Old $New
        }
    }

    # The x64 dispatcher uses a signed comparison for the remaining cycles.
    # Each budget applies to exactly one Run() on this host thread.
    Set-WsmTickFragment $Path 'namespace {' @'
namespace {
constexpr uint64_t unlimited_ticks = INT64_MAX;
thread_local uint64_t next_ticks = unlimited_ticks;
thread_local uint64_t available_ticks = unlimited_ticks;
thread_local uint64_t elapsed_ticks = 0;
}

extern "C" void iuwp_set_ticks(uint64_t budget) {
    next_ticks = budget > unlimited_ticks ? unlimited_ticks : budget;
}
extern "C" uint64_t iuwp_used_ticks() { return elapsed_ticks; }

namespace {
'@
    Set-WsmTickFragment $Path 'uint32_t wsm_dynarmic_run(WsmDynarmicJit* jit) {' @'
uint32_t wsm_dynarmic_run(WsmDynarmicJit* jit) {
    elapsed_ticks = 0;
    available_ticks = next_ticks;
    next_ticks = unlimited_ticks;
    if (!available_ticks) return 0;
'@
    Set-WsmTickFragment $Path 'void AddTicks(std::uint64_t /*ticks*/) override {}' @'
void AddTicks(std::uint64_t ticks) override {
        // The last translated block may cross the slice boundary.
        elapsed_ticks += ticks;
        available_ticks = ticks < available_ticks ? available_ticks - ticks : 0;
    }
'@
    Set-WsmTickFragment $Path "return 1'000'000;" 'return available_ticks;'
    Set-WsmTickFragment $Path 'uc.enable_cycle_counting = false;' 'uc.enable_cycle_counting = true;'

    # This Dynarmic revision checks linked direct branches and the normal
    # dispatcher, but BR/BLR and RET can loop entirely in the fast handlers.
    # Both have already committed the next PC before reaching this point.
    $emitter = Join-Path (Split-Path -Parent $Path) '../../../vendor/dynarmic/src/dynarmic/backend/x64/a64_emit_x64.cpp'
    Set-WsmTickFragment $emitter 'const auto calculate_location_descriptor = [this] {' @'
const auto calculate_location_descriptor = [this] {
        if (conf.enable_cycle_counting) {
            code.cmp(qword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, cycles_remaining)], 0);
            code.jle(code.GetForceReturnFromRunCodeAddress());
        }
'@

    # Preserve an invalid authenticated target before the dispatch table
    # compresses it into a 56-bit location descriptor.
    Set-WsmTickFragment $emitter "code.mov(addr, to_store);`n    }`n}`n`nvoid A64EmitX64::EmitA64CallSupervisor" @'
code.mov(addr, to_store);
    }
    code.cmp(dword[r15 + offsetof(A64JitState, pc) + 4], 0x8000);
    code.jae(code.GetForceReturnFromRunCodeAddress());
}

void A64EmitX64::EmitA64CallSupervisor
'@

    # Unlike ordinary loads, LSE slow paths have no location argument.
    # Record the original PC and leave before writing the result register
    # if the callback faults on the first access to a cold cache page.
    $arm = Join-Path (Split-Path -Parent $emitter) '../../frontend/A64/translate/impl/load_store_atomic.cpp'
    $memory = Join-Path (Split-Path -Parent $emitter) 'a64_emit_x64_memory.cpp'
    Set-WsmTickFragment $arm 'const IR::U64 address = AtomicAddress(*this, Rn);' @'
ir.SetPC(ir.Imm64(ir.current_location->PC()));
    const IR::U64 address = AtomicAddress(*this, Rn);
'@
    foreach ($call in 'AtomicRMWFallback', 'AtomicCASFallback') {
        $invoke = "code.CallFunction(&$call);"
        if ($call -eq 'AtomicCASFallback') { $invoke += "`n        code.add(rsp, 16);" }
        Set-WsmTickFragment $memory $invoke @"
$invoke
        code.test(dword[r15 + offsetof(A64JitState, halt_reason)], static_cast<u32>(HaltReason::MemoryAbort));
        code.jnz(code.GetForceReturnFromRunCodeAddress());
"@
    }
}
