#pragma once
#include "../loader/image.hpp"
#include "../runtime/entropy.hpp"
#include <unicorn/unicorn.h>

extern "C" int iuwp_loader_pauth(uc_engine*, unsigned, uint64_t, uint64_t, uint64_t*);

namespace iuwp {
namespace {
void check(uc_err result) {
    if (result != UC_ERR_OK) throw std::runtime_error(uc_strerror(result));
}

// A second CPU holds the loader PAC state. Never reenter the
// running guest CPU from a page fault. Both CPUs use the same per-process keys.
class UnicornAuth final : public PointerAuth {
    uc_engine* signer = nullptr;
    std::array<uint64_t, 10> keys;
    bool arm64eABI;

    uint64_t invoke(uint64_t value, unsigned key, uint64_t modifier, bool verify, bool generic = false) {
        if (key > 3) throw std::runtime_error("invalid PAC key");
        // For an ARM64 main executable XNU leaves EnIA and EnDA clear.
        if (!generic && !arm64eABI && (key == 0 || key == 2)) return value;
        auto slot = generic ? 8 : key + (verify ? 4 : 0);
        if (!iuwp_loader_pauth(signer, slot, value, modifier, &value))
            throw std::runtime_error("unexpected pointer authentication exception");
        return value;
    }

public:
    // Only for the isolated signer and WSM register-only single steps.
    // Select the Unicorn minimum before the first register access.
    void configureHelper(uc_engine* cpu) const {
        check(uc_ctl_set_tcg_buffer_size(cpu, 1u << 20));
        configure(cpu);
    }
    void configure(uc_engine* cpu) const {
        check(uc_ctl_set_cpu_model(cpu, UC_CPU_ARM64_MAX));
        auto system = [cpu](unsigned op1, unsigned n, unsigned m, unsigned op2, uint64_t value,
                            bool preserve = false) {
            uc_arm64_cp_reg reg{n, m, 3, op1, op2, 0};
            if (preserve) check(uc_reg_read(cpu, UC_ARM64_REG_CP_REG, &reg));
            reg.val |= value;
            check(uc_reg_write(cpu, UC_ARM64_REG_CP_REG, &reg));
        };
        // Non-secure AArch64 EL0 with pointer authentication enabled in
        // SCR_EL3, HCR_EL2 and SCTLR_EL1. Use XNU's 47-bit address
        // range and preserve the tag byte of authenticated data pointers.
        system(6, 1, 1, 0, (3ull << 16) | (1 << 10) | 1, true);
        system(4, 1, 1, 0, (3ull << 40) | (1ull << 31), true);
        // XNU selects user JOP signing from the main executable's subtype.
        // ARM64 passes ordinary C callbacks to arm64e system libraries.
        constexpr uint64_t bKeys = (1ull << 30) | (1 << 13);
        constexpr uint64_t aKeys = (1ull << 31) | (1 << 27);
        constexpr uint64_t dze = 1ull << 14; // Allow EL0 DC ZVA, used by libsystem_platform bzero.
        system(0, 1, 0, 0, dze | bKeys | (arm64eABI ? aKeys : 0), true);
        constexpr uint64_t tbi0 = 1ull << 37, tbid0 = 1ull << 51;
        system(0, 2, 0, 2, 17 | (17 << 16) | tbi0 | tbid0);
        system(0, 1, 0, 2, 3 << 20, true);
        for (unsigned i = 0; i < keys.size(); ++i)
            system(0, 2, 1 + i / 4, i % 4, keys[i]);
        uint64_t el0 = 0;
        check(uc_reg_write(cpu, UC_ARM64_REG_PSTATE, &el0));
    }
    explicit UnicornAuth(bool abi) : arm64eABI(abi) {
        if (!randomBytes(keys.data(), sizeof keys)) throw std::runtime_error("cannot initialize guest PAC keys");
        check(uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &signer));
        try {
            configureHelper(signer);
        } catch (...) {
            uc_close(signer);
            throw;
        }
    }
    ~UnicornAuth() override { uc_close(signer); }
    uint64_t generic(uint64_t value, uint64_t modifier) {
        return invoke(value, 0, modifier, false, true);
    }
    uint64_t sign(uint64_t value, unsigned key, uint64_t modifier) override {
        return invoke(value, key, modifier, false);
    }
    uint64_t authenticate(uint64_t value, unsigned key, uint64_t modifier) override {
        return invoke(value, key, modifier, true);
    }
};

} // namespace
} // namespace iuwp
