#requires -Version 7.0
# SPDX-License-Identifier: GPL-3.0-only

function Enable-WsmVectorTransfer([string]$Wrapper, [string]$Cpu) {
    $getVectors = 'void iuwp_get_vectors(const WsmDynarmicJit* jit, uint64_t (*out)[32][2]) {'
    if (!(Get-Content -LiteralPath $Wrapper -Raw).Contains($getVectors)) {
        Update-Dependency $Wrapper '}  // extern "C"' @"
$getVectors
    const auto vectors = jit->jit->GetVectors();
    static_assert(sizeof(vectors) == sizeof(*out));
    std::memcpy(out, vectors.data(), sizeof(*out));
}

void iuwp_set_vectors(WsmDynarmicJit* jit, const uint64_t (*values)[32][2]) {
    std::array<Dynarmic::A64::Vector, 32> vectors;
    static_assert(sizeof(vectors) == sizeof(*values));
    std::memcpy(vectors.data(), values, sizeof(*values));
    jit->jit->SetVectors(vectors);
}

}  // extern "C"
"@
    }

    # cpu.rs is a fresh copy of the pinned WSM module on each build.
    $cpuNewline = [regex]::Match((Get-Content -LiteralPath $Cpu -Raw), '\r?\n').Value
    $setOne = @'
for (i, v) in ctx.v.iter().enumerate() {
                ffi::wsm_dynarmic_set_vec(self.jit, i, v[0], v[1]);
            }
'@
    $getOne = @'
for i in 0..32 {
                let mut lo = 0u64;
                let mut hi = 0u64;
                ffi::wsm_dynarmic_get_vec(self.jit, i, &mut lo, &mut hi);
                ctx.v[i] = [lo, hi];
            }
'@
    Update-Dependency $Cpu ($setOne -replace '\r?\n', $cpuNewline) 'iuwp_set_vectors(self.jit, &ctx.v);'
    Update-Dependency $Cpu ($getOne -replace '\r?\n', $cpuNewline) 'iuwp_get_vectors(self.jit, &mut ctx.v);'
    Add-Content -LiteralPath $Cpu -Encoding utf8 -Value @'

unsafe extern "C" {
    fn iuwp_get_vectors(jit: *const ffi::WsmDynarmicJit, out: *mut [[u64; 2]; 32]);
    fn iuwp_set_vectors(jit: *mut ffi::WsmDynarmicJit, values: *const [[u64; 2]; 32]);
}
'@
}
