#include "process.hpp"
#include <unicorn/unicorn.h>
#include <exception>
#include <chrono>

namespace iuwp {
namespace {
void check(uc_err result) {
    if (result != UC_ERR_OK) throw std::runtime_error(uc_strerror(result));
}

class Engine final : public Memory {
    uc_engine* uc;
    Process process{*this};
    std::exception_ptr failure;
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
        if (code != 2) throw std::runtime_error("unexpected ARM64 exception");
        read(reg(UC_ARM64_REG_PC) - 4, &instruction, sizeof instruction);
        if (instruction != 0xd4001001) throw std::runtime_error("expected Darwin svc #0x80");
        Args args;
        for (int i = 0; i < int(args.size()); ++i) args[i] = reg(UC_ARM64_REG_X0 + i);
        auto result = process.syscall(int32_t(reg(UC_ARM64_REG_X16)), args);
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
            return self->process.pageIn(address, prot);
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
            if (failure) std::rethrow_exception(failure);
            check(result);
            if (process.exited) return process.status;
            if (reg(UC_ARM64_REG_PC) != returnPC)
                throw std::runtime_error("guest exceeded execution budget or stopped unexpectedly");
        }
        return int(reg(UC_ARM64_REG_X0) & 255);
    }
};
} // namespace

int run(const Image& image, Bytes file, std::span<const std::string> args, const Mounts& paths) {
    return Engine{}.execute(image, file, args, paths);
}
} // namespace iuwp
