#include "process.hpp"
#include <unicorn/unicorn.h>
#include <exception>
#include <chrono>
#include <thread>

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
        // For an ARM64 main executable XNU leaves EnIA and EnDA clear.
        // PAC/AUT with either disabled key is the identity operation. Avoid
        // starting the second CPU for every such fixup in the shared cache.
        if (!arm64eABI && (key == 0 || key == 2)) return value;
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
    // The cache's physical pages live in a dense pool inside its reserved
    // address range. Guest accesses go through Unicorn's virtual TLB. The
    // physical slots are never exposed as guest mappings by identity.
    std::map<uint64_t, uint64_t> slots;
    SharedCache* cache = nullptr;
    uint64_t physicalEnd = 0;
    uint64_t remainingInstructions = 100'000'000;
    std::chrono::steady_clock::time_point deadline;
    uint32_t blocksUntilClockCheck = 0;
    std::function<bool()> cancelled;
    bool closing() const { return cancelled && cancelled(); }
    bool interrupted() const override { return closing() || std::chrono::steady_clock::now() >= deadline; }
    // A single emulated CPU shares the address space and the process budget.
    // Save and restore contexts only outside Unicorn's execution callbacks.
    struct Context {
        std::unique_ptr<uc_context, decltype(&uc_context_free)> cpu{nullptr, uc_context_free};
        uint64_t synchronization = 0;
        std::optional<Result> resumed;
        void save(uc_engine* uc) {
            if (!cpu) {
                uc_context* raw = nullptr;
                check(uc_context_alloc(uc, &raw));
                cpu.reset(raw);
            }
            check(uc_context_save(uc, cpu.get()));
        }
    };
    Context initial;
    // Unicorn saves the exclusive monitor along with the registers. An
    // intervening writer can restore the old value and fool STLXR after
    // a switch. Run CLREX on the saved CPU state in a separate address
    // space so no helper instructions are visible to the application.
    std::unique_ptr<uc_engine, decltype(&uc_close)> monitor{nullptr, uc_close};
    void clearExclusive(Context& saved) {
        constexpr uint64_t code = 0x10000;
        if (!monitor) {
            uc_engine* cpu = nullptr;
            check(uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &cpu));
            monitor.reset(cpu);
            int model;
            check(uc_ctl_get_cpu_model(uc, &model));
            if (cache) check(uc_ctl_set_page_size(cpu, uint32_t(kPage)));
            check(uc_ctl_set_cpu_model(cpu, model));
            if (uc_context_size(cpu) != uc_context_size(uc))
                throw std::runtime_error("incompatible ARM64 CPU contexts");
            constexpr uint32_t clrex = 0xd5033f5f;
            check(uc_mem_map(cpu, code, kPage, UC_PROT_READ | UC_PROT_EXEC));
            check(uc_mem_write(cpu, code, &clrex, sizeof clrex));
        }
        auto cpu = monitor.get();
        check(uc_context_restore(cpu, saved.cpu.get()));
        uint64_t pc;
        check(uc_reg_read(cpu, UC_ARM64_REG_PC, &pc));
        check(uc_emu_start(cpu, code, code + 4, 0, 0));
        check(uc_reg_write(cpu, UC_ARM64_REG_PC, &pc));
        saved.save(cpu);
    }
    std::vector<Context> contexts = std::vector<Context>(process.threadLimit());
    std::deque<size_t> ready, idle;
    size_t current = 0;
    uint64_t quantumLeft = 0;
    enum class Switch { none, start, park, rotate, wait, retire };
    Switch action = Switch::none;

    void setResult(Result result) {
        set(UC_ARM64_REG_X0, result.value);
        set(UC_ARM64_REG_NZCV, (reg(UC_ARM64_REG_NZCV) & ~carry) | (result.error ? carry : 0));
    }

    uint64_t schedule() {
        using Clock = std::chrono::steady_clock;
        auto reason = std::exchange(action, Switch::none);
        if (reason == Switch::park) {
            if (!current) throw std::runtime_error("cannot park main thread");
            idle.push_front(current);
        } else if (reason != Switch::retire) {
            contexts[current].save(uc);
            contexts[current].synchronization = process.synchronization();
            if (reason != Switch::wait) ready.push_back(current);
        }
        auto collect = [&] {
            return process.pollWaits([&](size_t thread, Result result) {
                contexts[thread].resumed = result;
                ready.push_back(thread);
            });
        };
        auto next = collect();
        for (;;) {
            if (process.newPthread()) break;
            if (!idle.empty()) {
                if ((reason != Switch::rotate || process.nextTimer() <= Clock::now()) && process.workPending())
                    break;
                // Sampling sockets and vnode watches advances their deadlines.
                next = std::min(next, process.nextTimer());
            }
            if (!ready.empty()) return resume(next);
            if (next == Clock::time_point::max()) throw std::runtime_error("no runnable guest threads");
            if (next >= deadline) throw std::runtime_error("guest wait exceeds execution budget");
            // Keep a distant guest timer from delaying a desktop close request.
            if (closing()) return 0;
            auto wake = cancelled ? std::min(next, Clock::now() + std::chrono::milliseconds(25)) : next;
            if (wake > Clock::now()) std::this_thread::sleep_until(wake);
            next = collect();
        }
        auto pthread = process.newPthread();
        current = pthread ? pthread : idle.front();
        if (!pthread) idle.pop_front();
        check(uc_context_restore(uc, initial.cpu.get()));
        process.switchThread(current);
        auto call = pthread ? process.startPthread() : process.startWorker();
        for (size_t i = 0; i < call.args.size(); ++i) set(UC_ARM64_REG_X0 + int(i), call.args[i]);
        set(UC_ARM64_REG_SP, call.sp);
        if (trace && pthread) std::fprintf(stderr, "pthread=%zu port=%llx\n", current,
            (unsigned long long)call.args[1]);
        if (trace && !pthread) std::fprintf(stderr, "worker=%zu flags=%llx events=%llu\n", current,
            (unsigned long long)call.args[4], (unsigned long long)call.args[5]);
        quantumLeft = 65536;
        return call.pc;
    }

    uint64_t resume(std::chrono::steady_clock::time_point next) {
        using Clock = std::chrono::steady_clock;
        if (current != ready.front()) clearExclusive(contexts[ready.front()]);
        current = ready.front();
        ready.pop_front();
        auto& saved = contexts[current];
        check(uc_context_restore(uc, saved.cpu.get()));
        process.switchThread(current);
        if (saved.resumed) {
            if (trace) std::fprintf(stderr, "resumed thread=%zu -> %s%llx\n", current + 1,
                saved.resumed->error ? "errno " : "", (unsigned long long)saved.resumed->value);
            setResult(*saved.resumed);
            saved.resumed.reset();
        }
        quantumLeft = ready.empty() && next == Clock::time_point::max() ? 0 : 65536;
        auto pc = reg(UC_ARM64_REG_PC);
        return saved.synchronization == process.synchronization() ? pc : process.restartPC(pc);
    }

    static void countBlock(uc_engine* uc, uint64_t, uint32_t bytes, void* data) noexcept {
        auto& engine = *static_cast<Engine*>(data);
        auto& left = engine.remainingInstructions;
        // Unicorn creates and joins a timeout thread on every timed start.
        // Reuse the mandatory block hook across all guest thread switches.
        if (!engine.blocksUntilClockCheck) {
            if (engine.closing() || std::chrono::steady_clock::now() >= engine.deadline) {
                uc_emu_stop(uc);
                return;
            }
            engine.blocksUntilClockCheck = 256;
        }
        --engine.blocksUntilClockCheck;
        // AArch64 instructions are four bytes. Charge a whole translated
        // block before entering it, even if a fault will interrupt it.
        auto instructions = std::max(1u, bytes / 4);
        if (instructions > left) {
            left = 0;
            uc_emu_stop(uc);
        } else if (engine.quantumLeft && engine.quantumLeft <= instructions) {
            engine.action = Switch::rotate;
            uc_emu_stop(uc);
        } else {
            left -= instructions;
            if (engine.quantumLeft) engine.quantumLeft -= instructions;
        }
    }

    void mapCache(uint64_t base, uint64_t length, Bytes data) {
        auto next = cache->base() + slots.size() * kPage;
        if (next + length > physicalEnd) {
            // Keep physical regions few even when hundreds of unrelated
            // framework pages are faulted in during the same launch.
            auto end = std::min(cache->end(), next + std::max<uint64_t>(length, 1 << 20));
            if (end < next + length) throw std::runtime_error("shared cache slot overflow");
            check(uc_mem_map(uc, physicalEnd, end - physicalEnd, UC_PROT_ALL));
            physicalEnd = end;
        }
        for (uint64_t off = 0; off < length; off += kPage)
            slots.emplace(base + off, next + off);
        if (!data.empty()) check(uc_mem_write(uc, next, data.data(), data.size()));
    }

    template<class F>
    void translate(uint64_t base, size_t length, F transfer) {
        if (!cache || !cache->overlaps(base, length)) return transfer(base, 0, length);
        for (size_t i = 0; i < length;) {
            auto page = round_down(base + i);
            auto offset = base + i - page;
            auto count = std::min<size_t>(kPage - offset, length - i);
            auto address = cache->overlaps(page, kPage) ? slots.at(page) : page;
            transfer(address + offset, i, count);
            i += count;
        }
    }
    static constexpr uint64_t returnPC = kGuestLo - kPage;
    static constexpr uint64_t carry = 1ull << 29;

    uint64_t reg(int id) {
        uint64_t value = 0;
        check(uc_reg_read(uc, id, &value));
        return value;
    }
    void set(int id, uint64_t value) { check(uc_reg_write(uc, id, &value)); }

    // Read only already-mapped guest stack frames. Unwinding diagnostics
    // must neither fault in pages nor replace the original execution error.
    void traceStop() {
        auto pc = reg(UC_ARM64_REG_PC), lr = reg(UC_ARM64_REG_LR);
        auto sp = reg(UC_ARM64_REG_SP), fp = reg(UC_ARM64_REG_FP);
        for (int i = 0; i < 29; ++i)
            std::fprintf(stderr, "x%d=%llx%c", i, (unsigned long long)reg(UC_ARM64_REG_X0 + i),
                         i % 6 == 5 || i == 28 ? '\n' : ' ');
        std::fprintf(stderr, "stop pc=%llx lr=%llx thread=%zu sp=%llx fp=%llx\n",
            (unsigned long long)pc, (unsigned long long)lr, current + 1,
            (unsigned long long)sp, (unsigned long long)fp);
        constexpr uint64_t addressMask = (1ull << 47) - 1;
        for (unsigned depth = 0; depth < 32 && fp >= sp && fp - sp < (16u << 20); ++depth) {
            uint64_t pair[2];
            if ((fp & 15) || !range_in_guest(fp, sizeof pair) || (cache && cache->overlaps(fp, sizeof pair)) ||
                uc_mem_read(uc, fp, pair, sizeof pair) != UC_ERR_OK || !pair[1]) break;
            std::fprintf(stderr, "frame[%u]=%llx\n", depth, (unsigned long long)(pair[1] & addressMask));
            if (pair[0] <= fp) break;
            fp = pair[0];
        }
    }

    void interrupt(uint32_t code) {
        uint32_t instruction;
        if (code != 2) {
            auto pc = reg(UC_ARM64_REG_PC);
            read(pc, &instruction, sizeof instruction);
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
        if (trace) {
            if (process.waiting()) std::fprintf(stderr, " -> waiting thread=%zu\n", current + 1);
            else std::fprintf(stderr, " -> %s%llx\n", result.error ? "errno " : "",
                              (unsigned long long)result.value);
        }
        setResult(result);
        if (process.waiting()) action = Switch::wait;
        else if (process.pthreadExited()) action = Switch::retire;
        else if (process.newPthread()) action = Switch::start;
        else if (process.workerReturned()) action = Switch::park;
        else if (!idle.empty() && process.workPending()) action = Switch::start;
        else if (process.wakePending()) action = Switch::rotate;
        else if (!quantumLeft && !idle.empty() && process.nextTimer() != std::chrono::steady_clock::time_point::max())
            quantumLeft = 65536;
        if (process.exited || action != Switch::none) check(uc_emu_stop(uc));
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
    static bool onFill(uc_engine* uc, uint64_t address, uc_mem_type type, uc_tlb_entry* entry, void* data) noexcept {
        auto self = static_cast<Engine*>(data);
        try {
            // UC_TLB_VIRTUAL replaces the ARM stage-1 walker. Reproduce
            // TBI0 for data in the lower address range, never for fetches.
            bool tagged = type != UC_MEM_FETCH && !(address & (1ull << 55)) && (address >> 56);
            if (tagged)
                address &= 0x00ffffffffffffffull;
            auto prot = type == UC_MEM_WRITE ? UC_PROT_WRITE : type == UC_MEM_FETCH ? UC_PROT_EXEC : UC_PROT_READ;
            auto page = round_down(address);
            auto permissions = self->process.pageProtection(page, type == UC_MEM_READ);
            bool shared = self->cache->overlaps(page, kPage);
            // Unicorn invalidates code via get_page_addr_code even on data
            // being unmapped. Identity fetches (including the end PC) use
            // the physical mapping's own execute protection.
            if (!shared && (type == UC_MEM_FETCH || !permissions)) {
                entry->paddr = address;
                entry->perms = prot;
                return true;
            }
            if (!permissions && self->process.pageIn(page, 0))
                permissions = self->process.pageProtection(page);
            if (!permissions)
                check(type == UC_MEM_WRITE ? UC_ERR_WRITE_UNMAPPED :
                      type == UC_MEM_FETCH ? UC_ERR_FETCH_UNMAPPED : UC_ERR_READ_UNMAPPED);
            if (!(*permissions & prot))
                check(type == UC_MEM_WRITE ? UC_ERR_WRITE_PROT :
                      type == UC_MEM_FETCH ? UC_ERR_FETCH_PROT : UC_ERR_READ_PROT);
            entry->paddr = shared ? self->slots.at(page) + address - page : address;
            // A refill replaces the previous entry. Keep all current rights
            // so a store on the stack does not evict its read translation.
            entry->perms = uc_prot(tagged ? *permissions & ~UC_PROT_EXEC : *permissions);
            return true;
        } catch (...) {
            if (self->trace)
                std::fprintf(stderr, "translation fault address=%llx access=%s\n",
                    (unsigned long long)address, type == UC_MEM_WRITE ? "write" :
                    type == UC_MEM_FETCH ? "fetch" : "read");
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
    bool supportsPthreads() const override { return true; }
    bool canMapGuestCode() const override { return true; }
    bool supportsSharedFiles() const override { return true; }
    void mapShared(uint64_t base, uint64_t length, unsigned prot, void* view) override {
        check(uc_mem_map_ptr(uc, base, length, prot, view));
    }
    bool canPageIn() const override { return cache != nullptr; }
    void threadPointer(uint64_t value) override { set(UC_ARM64_REG_TPIDRRO_EL0, value); }

    void map(uint64_t base, uint64_t length, unsigned prot, Bytes data) override {
        if (cache && cache->overlaps(base, length)) return mapCache(base, length, data);
        check(uc_mem_map(uc, base, length, prot));
        if (!data.empty()) write(base, data.data(), data.size());
    }
    void unmap(uint64_t base, uint64_t length) override {
        check(uc_mem_unmap(uc, base, length));
        if (cache) check(uc_ctl_flush_tlb(uc));
    }
    void protect(uint64_t base, uint64_t length, unsigned prot) override {
        if (cache && cache->overlaps(base, length)) {
            for (auto p = base; p < base + length; p += kPage) {
                if (!cache->overlaps(p, kPage)) check(uc_mem_protect(uc, p, kPage, prot));
            }
        } else check(uc_mem_protect(uc, base, length, prot));
        if (cache) check(uc_ctl_flush_tlb(uc));
    }
    void read(uint64_t base, void* data, size_t length) override {
        translate(base, length, [&](uint64_t address, size_t off, size_t count) {
            check(uc_mem_read(uc, address, static_cast<uint8_t*>(data) + off, count));
        });
    }
    void write(uint64_t base, const void* data, size_t length) override {
        translate(base, length, [&](uint64_t address, size_t off, size_t count) {
            check(uc_mem_write(uc, address, static_cast<const uint8_t*>(data) + off, count));
        });
    }

    int execute(const Image& image, Bytes file, std::span<const std::string> args, const Mounts& paths) {
        trace = image.trace;
        // Set the translation granule before Unicorn initializes its CPU.
        // Each mapping, cache slot and protection boundary is a Darwin page.
        if (image.cache) check(uc_ctl_set_page_size(uc, uint32_t(kPage)));
        if (image.auth) static_cast<UnicornAuth&>(*image.auth).configure(uc);
        cache = image.cache.get();
        uc_hook fill;
        if (cache) {
            physicalEnd = cache->base();
            check(uc_ctl_tlb_mode(uc, UC_TLB_VIRTUAL));
            check(uc_hook_add(uc, &fill, UC_HOOK_TLB_FILL, reinterpret_cast<void*>(onFill),
                              this, 1, 0));
        }
        cancelled = paths.cancelled;
        process.load(image, file, args, paths);
        uc_hook hook;
        check(uc_hook_add(uc, &hook, UC_HOOK_INTR, reinterpret_cast<void*>(onInterrupt), this, 1, 0));
        using namespace std::chrono;
        bool system = image.viaDyld && cache;
        uc_hook budget;
        check(uc_hook_add(uc, &budget, UC_HOOK_BLOCK, reinterpret_cast<void*>(countBlock), this, 1, 0));
        initial.save(uc);
        for (size_t index = 1; index < process.workerEnd(); ++index) idle.push_back(index);
        // Interactive sessions follow the lifetime of the window. Explicit
        // limits stay absolute even across waits, input and thread switches.
        deadline = paths.interactive ? steady_clock::time_point::max() : steady_clock::now() + seconds(system ? 15 : 5);
        if (paths.timeoutMs) deadline = steady_clock::now() + milliseconds(paths.timeoutMs);
        if (paths.interactive) remainingInstructions = UINT64_MAX;
        if (paths.instructionLimit) remainingInstructions = paths.instructionLimit;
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
            if (!paths.interactive && !system && !paths.instructionLimit) remainingInstructions = 10'000'000;
            while (true) {
                if (closing()) return 0;
                if (steady_clock::now() >= deadline) throw std::runtime_error("guest exceeded execution budget");
                auto result = uc_emu_start(uc, pc, returnPC, 0, 0);
                if (closing()) return 0;
                if (trace && (failure || result != UC_ERR_OK)) traceStop();
                if (failure) std::rethrow_exception(failure);
                check(result);
                if (steady_clock::now() >= deadline) throw std::runtime_error("guest exceeded execution budget");
                if (process.exited || action == Switch::none) break;
                pc = schedule();
            }
            if (trace && system) std::fprintf(stderr, "cache_pages=%zu instructions_left=%llu\n",
                slots.size(), (unsigned long long)remainingInstructions);
            if (process.exited) return process.status;
            if (current || reg(UC_ARM64_REG_PC) != returnPC)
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
