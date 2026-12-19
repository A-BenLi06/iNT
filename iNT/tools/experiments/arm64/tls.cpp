// X6: one trusted guest, one thread. Never load external code in this process.
#define IUWP_NATIVE_BACKEND 1
#include "darwin/process.hpp"
#include "execution/windows_memory.hpp"
#ifndef _ARM64_
#include <unicorn/unicorn.h>
#endif

namespace {
using namespace iuwp;
constexpr uint8_t fixture[] = {
#include "fixture.inc"
};

struct Probe final : WindowsMemory {
    const Image& image;
    Process process{*this};
    std::map<uint64_t, unsigned> reads;
    uint64_t tsd = 0;
    unsigned sets = 0, gets = 0, hits = 0;
    bool deliver;

    Probe(const Image& image, bool deliver) : WindowsMemory(image), image(image), deliver(deliver) {
        const std::string name[] = {"environment"};
        process.load(image, fixture, name);
    }

    bool hasThreadPointer() const override { return true; }
    void threadPointer(uint64_t value) override { tsd = value; }

    void map(uint64_t base, uint64_t size, unsigned prot, Bytes data) override {
        if (!(prot & 4)) return WindowsMemory::map(base, size, prot, data);
        // Rewrite MRS Xt,TPIDRRO_EL0 only in Mach-O code sections, before
        // WindowsMemory scans SVC, flushes the I-cache and seals pages RX.
        std::vector<uint8_t> copy(data.begin(), data.end());
        for (auto section : image.instructions) {
            if (section.base < base || section.base >= base + size) continue;
            for (auto pc = section.base; pc + 4 <= section.base + section.size; pc += 4) {
                if (pc + 4 > base + copy.size()) throw std::runtime_error("short instruction mapping");
                auto p = copy.data() + (pc - base);
                auto inst = field<uint32_t>(p);
                if ((inst & ~31u) != 0xd53bd060) continue;
                unsigned reg = inst & 31;
                if (reg == 18) throw std::runtime_error("Windows reserves X18");
                reads.emplace(pc, reg);
                constexpr uint32_t udf = 0x81;
                std::memcpy(p, &udf, sizeof udf);
            }
        }
        WindowsMemory::map(base, size, prot, copy);
    }

    bool dispatch(ARM64_NT_CONTEXT& ctx) {
        if (auto it = reads.find(ctx.Pc); it != reads.end()) {
            ++hits;
            if (it->second != 31) ctx.X[it->second] = deliver ? tsd : 0;
        } else if (traps.contains(ctx.Pc)) {
            Args args;
            std::copy_n(ctx.X, args.size(), args.begin());
            stackLow = ctx.Sp;
            auto result = process.syscall(int32_t(ctx.X16), args);
            if (int32_t(ctx.X16) == INT32_MIN && !result.error) {
                sets += args[3] == 2;
                gets += args[3] == 3;
            }
            ctx.X0 = result.value;
            if (result.second) ctx.X1 = *result.second;
            constexpr DWORD carry = 1u << 29;
            ctx.Cpsr = (ctx.Cpsr & ~carry) | (result.error ? carry : 0);
        } else return false;
        ctx.Pc += 4;
        return true;
    }
};

#ifdef _ARM64_
constexpr auto mode = "native_arm64";
thread_local Probe* active = nullptr;
LONG CALLBACK onException(EXCEPTION_POINTERS* info) noexcept {
    if (active && info->ExceptionRecord->ExceptionCode == EXCEPTION_ILLEGAL_INSTRUCTION) {
        try {
            if (active->dispatch(*info->ContextRecord)) return EXCEPTION_CONTINUE_EXECUTION;
        } catch (...) {
            return EXCEPTION_CONTINUE_SEARCH;
        }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

int execute(Probe& p) {
    using Main = int (*)(int, uint64_t);
    p.stackHigh = reinterpret_cast<uint64_t>(__builtin_frame_address(0));
    auto handler = AddVectoredExceptionHandler(1, onException);
    winCheck(handler != nullptr, "install handler");
    active = &p;
    int result = reinterpret_cast<Main>(p.image.entry)(1, p.process.argv);
    active = nullptr;
    winCheck(RemoveVectoredExceptionHandler(handler) != 0, "remove handler");
    return result;
}
#else
// x64 exercises the same mapped pages and dispatch logic. Unicorn models
// the CPU, including the UDF fault, but does not emulate Windows VEH.
constexpr auto mode = "unicorn_x64";
void check(uc_err status) {
    if (status != UC_ERR_OK) throw std::runtime_error(uc_strerror(status));
}

int execute(Probe& p) {
    uc_engine* uc;
    check(uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &uc));
    std::unique_ptr<uc_engine, decltype(&uc_close)> owner(uc, uc_close);
    auto share = [&](uint64_t base, uint64_t bytes, unsigned prot) {
        check(uc_mem_map_ptr(uc, base, bytes, prot, reinterpret_cast<void*>(base)));
    };
    for (auto s : p.image.segments) share(s.base, round_up(s.size), s.protection);
    for (auto base : {kCommpage, kCommpageRo}) share(base, kPage, 1);
    share(guest_hi() - p.image.stack, p.image.stack, 3);
    constexpr uint64_t stop = 0x100000;
    check(uc_mem_map(uc, stop, kPage, UC_PROT_EXEC));
    ARM64_NT_CONTEXT ctx{};
    ctx.Pc = p.image.entry;
    ctx.Sp = p.process.sp;
    ctx.X0 = 1;
    ctx.X1 = p.process.argv;
    ctx.Lr = stop;
    auto transfer = [&](auto op) {
        for (int i = 0; i <= 28; ++i) check(op(uc, UC_ARM64_REG_X0 + i, &ctx.X[i]));
        check(op(uc, UC_ARM64_REG_FP, &ctx.Fp));
        check(op(uc, UC_ARM64_REG_LR, &ctx.Lr));
        check(op(uc, UC_ARM64_REG_SP, &ctx.Sp));
        check(op(uc, UC_ARM64_REG_NZCV, &ctx.Cpsr));
    };
    for (int i = 0; i < 128; ++i) {
        transfer(uc_reg_write);
        auto status = uc_emu_start(uc, ctx.Pc, stop, 0, 10000);
        check(uc_reg_read(uc, UC_ARM64_REG_PC, &ctx.Pc));
        transfer(uc_reg_read);
        if (status == UC_ERR_OK && ctx.Pc == stop) return int(ctx.X0);
        if ((status != UC_ERR_EXCEPTION && status != UC_ERR_INSN_INVALID) || !p.dispatch(ctx))
            throw std::runtime_error("unexpected guest stop at " + std::to_string(ctx.Pc));
    }
    throw std::runtime_error("trap limit");
}
#endif
} // namespace

int main() try {
    auto image = iuwp::parse(fixture);
    if (image.arm64e || image.auth || image.viaDyld || image.cache || !image.initializers.empty())
        throw std::runtime_error("expected freestanding ARM64");
    int negative;
    {
        Probe p(image, false);
        negative = execute(p);
        if (negative != 10 || p.hits != 1 || p.sets != 1 || p.gets)
            throw std::runtime_error("negative control did not detect a missing thread pointer");
    }
    Probe p(image, true);
    int result = execute(p);
    if (result != 0 || p.hits != 2 || p.sets != 2 || p.gets != 2)
        throw std::runtime_error("thread pointer round trip failed: " + std::to_string(result));
    std::printf(R"({"mode":"%s","zero_read_exit":%d,"exit":%d,"sets":%u,"mrs":%u,"gets":%u})",
                mode, negative, result, p.sets, p.hits, p.gets);
    return 0;
} catch (const std::exception& error) {
    std::fprintf(stderr, "%s\n", error.what());
    return 1;
}
