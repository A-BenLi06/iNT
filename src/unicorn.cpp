#include "process.hpp"
#include <unicorn/unicorn.h>
#include <exception>
#include <chrono>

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

    uint64_t invoke(uint64_t value, unsigned key, uint64_t modifier, bool verify) {
        if (key > 3) throw std::runtime_error("invalid PAC key");
        check(uc_reg_write(signer, UC_ARM64_REG_X0, &value));
        check(uc_reg_write(signer, UC_ARM64_REG_X1, &modifier));
        auto pc = code + key * 4 + (verify ? 16 : 0);
        check(uc_emu_start(signer, pc, pc + 4, 0, 0));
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
        system(0, 1, 0, 0, bKeys | (arm64eABI ? aKeys : 0), true);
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
            // PAC{IA,IB,DA,DB} X0,X1, then their AUT counterparts.
            constexpr uint32_t instructions[] = {0xdac10020, 0xdac10420, 0xdac10820, 0xdac10c20,
                                                 0xdac11020, 0xdac11420, 0xdac11820, 0xdac11c20};
            check(uc_mem_map(signer, code, kPage, UC_PROT_READ | UC_PROT_EXEC));
            check(uc_mem_write(signer, code, instructions, sizeof instructions));
        } catch (...) {
            uc_close(signer);
            throw;
        }
    }
    ~UnicornAuth() override { uc_close(signer); }
    uint64_t sign(uint64_t value, unsigned key, uint64_t modifier) override {
        return invoke(value, key, modifier, false);
    }
    uint64_t authenticate(uint64_t value, unsigned key, uint64_t modifier) override {
        return invoke(value, key, modifier, true);
    }
};

class Engine final : public Memory {
    uc_engine* uc;
    Process process{*this};
    std::exception_ptr failure;
    bool trace = false;
    static constexpr uint64_t returnPC = kGuestLo - kPage;
    static constexpr uint64_t carry = 1ull << 29;

    uint64_t reg(int id) {
        uint64_t value = 0;
        check(uc_reg_read(uc, id, &value));
        return value;
    }
    void set(int id, uint64_t value) { check(uc_reg_write(uc, id, &value)); }

    void interrupt(uint32_t code) {
        uint32_t instruction;
        if (code != 2) {
            auto pc = reg(UC_ARM64_REG_PC);
            read(pc, &instruction, sizeof instruction);
            if (trace) {
                for (int i = 0; i < 29; ++i)
                    std::fprintf(stderr, "x%d=%llx%c", i, (unsigned long long)reg(UC_ARM64_REG_X0 + i),
                                 i % 6 == 5 || i == 28 ? '\n' : ' ');
            }
            char message[160];
            std::snprintf(message, sizeof message,
                "unexpected ARM64 exception %u at 0x%llx (instruction 0x%08x, LR 0x%llx)",
                code, (unsigned long long)pc, instruction, (unsigned long long)reg(UC_ARM64_REG_LR));
            throw std::runtime_error(message);
        }
        read(reg(UC_ARM64_REG_PC) - 4, &instruction, sizeof instruction);
        if (instruction != 0xd4001001) throw std::runtime_error("expected Darwin svc #0x80");
        Args args;
        for (int i = 0; i < int(args.size()); ++i) args[i] = reg(UC_ARM64_REG_X0 + i);
        auto number = int32_t(reg(UC_ARM64_REG_X16));
        if (trace) {
            using namespace idroid::gen;
            auto table = number < 0 ? std::span<const TrapName>(kMach) : std::span<const TrapName>(kBsd);
            auto index = number < 0 ? uint64_t(-int64_t(number)) : uint64_t(number);
            auto entry = index < table.size() ? table[index] : TrapName{};
            std::fprintf(stderr, "pc=%llx %s[%d]", (unsigned long long)reg(UC_ARM64_REG_PC) - 4,
                         entry.name ? entry.name : "trap", number);
            for (size_t i = 0; i < std::min<size_t>(args.size(), entry.nargs); ++i)
                std::fprintf(stderr, " %llx", (unsigned long long)args[i]);
        }
        auto result = process.syscall(number, args);
        if (trace) std::fprintf(stderr, " -> %s%llx\n", result.error ? "errno " : "",
                               (unsigned long long)result.value);
        set(UC_ARM64_REG_X0, result.value);
        set(UC_ARM64_REG_NZCV, (reg(UC_ARM64_REG_NZCV) & ~carry) | (result.error ? carry : 0));
        if (process.exited) check(uc_emu_stop(uc));
    }
    static void onInterrupt(uc_engine* uc, uint32_t code, void* data) noexcept {
        auto self = static_cast<Engine*>(data);
        try {
            self->interrupt(code);
        } catch (...) {
            self->failure = std::current_exception();
            uc_emu_stop(uc);
        }
    }
    static bool onFault(uc_engine* uc, uc_mem_type type, uint64_t address, int, int64_t, void* data) noexcept {
        auto self = static_cast<Engine*>(data);
        try {
            unsigned prot = type == UC_MEM_WRITE_UNMAPPED ? UC_PROT_WRITE :
                            type == UC_MEM_FETCH_UNMAPPED ? UC_PROT_EXEC : UC_PROT_READ;
            if (self->process.pageIn(address, prot)) return true;
            if (self->trace) std::fprintf(stderr, "unmapped access=%u address=%llx\n", prot,
                                         (unsigned long long)address);
            return false;
        } catch (...) {
            self->failure = std::current_exception();
            uc_emu_stop(uc);
            return false;
        }
    }

public:
    Engine() { check(uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &uc)); }
    ~Engine() override { uc_close(uc); }
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    bool hasThreadPointer() const override { return true; }
    bool canMapGuestCode() const override { return true; }
    void threadPointer(uint64_t value) override { set(UC_ARM64_REG_TPIDRRO_EL0, value); }

    void map(uint64_t base, uint64_t length, unsigned prot, Bytes data) override {
        check(uc_mem_map(uc, base, length, prot));
        if (!data.empty()) write(base, data.data(), data.size());
    }
    void unmap(uint64_t base, uint64_t length) override { check(uc_mem_unmap(uc, base, length)); }
    void protect(uint64_t base, uint64_t length, unsigned prot) override {
        check(uc_mem_protect(uc, base, length, prot));
    }
    void read(uint64_t base, void* data, size_t length) override {
        check(uc_mem_read(uc, base, data, length));
    }
    void write(uint64_t base, const void* data, size_t length) override {
        check(uc_mem_write(uc, base, data, length));
    }

    int execute(const Image& image, Bytes file, std::span<const std::string> args, const Mounts& paths) {
        trace = image.trace;
        if (image.auth) static_cast<UnicornAuth&>(*image.auth).configure(uc);
        process.load(image, file, args, paths);
        uc_hook hook;
        check(uc_hook_add(uc, &hook, UC_HOOK_INTR, reinterpret_cast<void*>(onInterrupt), this, 1, 0));
        uc_hook fault;
        if (image.cache)
            check(uc_hook_add(uc, &fault, UC_HOOK_MEM_UNMAPPED, reinterpret_cast<void*>(onFault), this, 1, 0));
        using namespace std::chrono;
        auto deadline = steady_clock::now() + seconds(5);
        for (size_t i = 0; i <= image.initializers.size(); ++i) {
            set(UC_ARM64_REG_SP, process.sp);
            if (!image.viaDyld) {
                set(UC_ARM64_REG_LR, returnPC);
                set(UC_ARM64_REG_X0, args.size());
                set(UC_ARM64_REG_X1, process.argv);
                set(UC_ARM64_REG_X2, process.envp);
                set(UC_ARM64_REG_X3, process.apple);
            }
            auto pc = i == image.initializers.size() ? image.entry : image.initializers[i];
            auto remaining = duration_cast<microseconds>(deadline - steady_clock::now()).count();
            if (remaining <= 0) throw std::runtime_error("guest exceeded execution budget");
            auto result = uc_emu_start(uc, pc, returnPC, remaining, 10000000);
            if (failure) {
                if (trace) std::fputc('\n', stderr);
                std::rethrow_exception(failure);
            }
            if (trace && result != UC_ERR_OK) std::fprintf(stderr, "stop pc=%llx lr=%llx\n",
                (unsigned long long)reg(UC_ARM64_REG_PC), (unsigned long long)reg(UC_ARM64_REG_LR));
            check(result);
            if (process.exited) return process.status;
            if (reg(UC_ARM64_REG_PC) != returnPC)
                throw std::runtime_error("guest exceeded execution budget or stopped unexpectedly");
        }
        return int(reg(UC_ARM64_REG_X0) & 255);
    }
};
} // namespace

std::shared_ptr<PointerAuth> makeAuth(bool abi) { return std::make_shared<UnicornAuth>(abi); }

int run(const Image& image, Bytes file, std::span<const std::string> args, const Mounts& paths) {
    return Engine{}.execute(image, file, args, paths);
}
} // namespace iuwp
