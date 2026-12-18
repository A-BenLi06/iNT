#pragma once
#include "process.hpp"
#include <unicorn/unicorn.h>

namespace iuwp {
namespace {
void check(uc_err result) {
    if (result != UC_ERR_OK) throw std::runtime_error(uc_strerror(result));
}

// A second CPU executes PAC instructions for the loader. Never reenter the
// running guest CPU from a page fault. Both CPUs use the same per-process keys.
class UnicornAuth final : public PointerAuth {
    uc_engine* signer = nullptr;
    std::array<uint64_t, 10> keys;
    bool arm64eABI;
    static constexpr uint64_t code = 0x10000;
    bool completed = false;

    static void stop(uc_engine* cpu, uint32_t exception, void* data) noexcept {
        // UC_HOOK_INTR reports AArch64 SVC as exception 2.
        static_cast<UnicornAuth*>(data)->completed = exception == 2;
        uc_emu_stop(cpu);
    }

    uint64_t invoke(uint64_t value, unsigned key, uint64_t modifier, bool verify, bool generic = false) {
        if (key > 3) throw std::runtime_error("invalid PAC key");
        // For an ARM64 main executable XNU leaves EnIA and EnDA clear.
        // PAC/AUT with either disabled key is the identity operation. Avoid
        // starting the second CPU for every such fixup in the shared cache.
        if (!generic && !arm64eABI && (key == 0 || key == 2)) return value;
        check(uc_reg_write(signer, UC_ARM64_REG_X0, &value));
        check(uc_reg_write(signer, UC_ARM64_REG_X1, &modifier));
        auto slot = generic ? 8 : key + (verify ? 4 : 0);
        completed = false;
        check(uc_emu_start(signer, code + slot * 8, 0, 0, 0));
        if (!completed) throw std::runtime_error("unexpected pointer authentication exception");
        check(uc_reg_read(signer, UC_ARM64_REG_X0, &value));
        return value;
    }

public:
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
            configure(signer);
            // PAC{IA,IB,DA,DB} X0,X1, their AUT counterparts, then PACGA X0,X0,X1.
            constexpr uint32_t instructions[] = {0xdac10020, 0xdac10420, 0xdac10820, 0xdac10c20,
                                                 0xdac11020, 0xdac11420, 0xdac11820, 0xdac11c20,
                                                 0x9ac13000};
            // Unicorn invalidates the block at until-1 and empty stop
            // blocks on that page on every exit. An explicit SVC with
            // until=0 lets the signer reuse its nine translated blocks.
            uint32_t slots[std::size(instructions)][2];
            for (size_t i = 0; i < std::size(instructions); ++i) {
                slots[i][0] = instructions[i];
                slots[i][1] = 0xd4000001; // SVC #0 on this isolated CPU only
            }
            check(uc_mem_map(signer, code, kPage, UC_PROT_READ | UC_PROT_EXEC));
            check(uc_mem_write(signer, code, slots, sizeof slots));
            uc_hook hook;
            check(uc_hook_add(signer, &hook, UC_HOOK_INTR, reinterpret_cast<void*>(stop), this, 1, 0));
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
