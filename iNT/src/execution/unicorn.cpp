#include "../runtime/backend.hpp"
#include "../darwin/process.hpp"
#include "unicorn_auth.hpp"
#include <exception>
#include <chrono>
#include <cstdlib>
#include <thread>

extern "C" void iuwp_clrex(uc_engine*);
extern "C" uint32_t* iuwp_attach_budget(uc_engine*, uint32_t, uint64_t, uint64_t, bool);
extern "C" void iuwp_translation_stats(uc_engine*, uint64_t[3]);
extern "C" void iuwp_dispatch_stats(uc_engine*, uint64_t[15]);

namespace iuwp {
namespace {
class Engine final : public Memory {
    uc_engine* uc;
    Process process{*this};
    std::exception_ptr failure;
    bool trace = false;
    struct CpuTiming {
        uint64_t translation[3]{};
        uint64_t start = 0, emuStart = 0, emu = 0;
        uint64_t interruptStart = 0, interrupts = 0;
        uint64_t scheduler = 0, waits = 0;
        uint64_t dispatch[15]{};
        bool profileDispatch = false;
    } cpuTiming;

    static uint64_t ns() {
        using namespace std::chrono;
        return uint64_t(duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count());
    }

    // Use just the controlled UIKit marker names. Keep guest text, addresses
    // and other output out of the CPU timing records.
    void recordPhase(int32_t trap, const Args& args) {
        using namespace idroid::gen;
        if ((trap != B_write && trap != B_write_nocancel) || args[0] != 2 ||
            !args[2] || args[2] >= 96) return;
        char line[96];
        const auto address = args[1], length = args[2];
        // The bridge formats these markers on the guest stack. Don't
        // prefetch MMIO, shared cache or inaccessible buffers for timing.
        if (!range_in_guest(address, length) || (cache && cache->overlaps(address, length))) return;
        for (auto page = round_down(address); page < address + length; page += kPage)
            if (!(process.pageProtection(page).value_or(0) & UC_PROT_READ)) return;
        if (uc_mem_read(uc, address, line, length) != UC_ERR_OK) return;
        std::string_view marker(line, args[2]);
        constexpr std::string_view prefix = "iUWPFrame ";
        if (!marker.starts_with(prefix) || marker.back() != '\n') return;
        marker.remove_prefix(prefix.size());
        marker.remove_suffix(1);
        auto sep = marker.find(' ');
        if (sep == std::string_view::npos || sep == 0 ||
            marker.substr(0, sep).find_first_not_of("0123456789") != std::string_view::npos) return;
        auto phase = marker.substr(sep + 1);
        if (phase != "submitted" && phase != "input" && phase != "released" &&
            phase != "compose" && phase != "deferred") return;
        const auto now = ns();
        const auto& t = cpuTiming;
        const auto emu = t.emu + (t.emuStart ? now - t.emuStart : 0);
        const auto intr = t.interrupts + (t.interruptStart ? now - t.interruptStart : 0);
        std::string counts;
        if (t.profileDispatch) {
            for (const auto count : t.dispatch)
                counts += " " + std::to_string(count);
        }
        std::fprintf(stderr, "iNTCpuPhase %.*s %llu %llu %llu %llu %llu %llu %llu %llu%s\n",
                     int(phase.size()), phase.data(),
                     (unsigned long long)(now - t.start), (unsigned long long)emu,
                     (unsigned long long)t.translation[0], (unsigned long long)intr,
                     (unsigned long long)t.scheduler, (unsigned long long)t.waits,
                     (unsigned long long)t.translation[1], (unsigned long long)t.translation[2], counts.c_str());
    }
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
    std::vector<Context> contexts = std::vector<Context>(process.threadLimit());
    std::deque<size_t> ready, idle;
    size_t current = 0;
    uint64_t quantumLeft = 0;
    enum class Switch { none, start, park, rotate, wait, retire };
    Switch action = Switch::none;

    void setResult(Result result) {
        set(UC_ARM64_REG_X0, result.value);
        if (result.second) set(UC_ARM64_REG_X1, *result.second);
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
        bool service = process.awaitingService();
        auto next = collect();
        for (;;) {
            if (process.newPthread()) break;
            if (!idle.empty()) {
                if ((service || reason != Switch::rotate || process.nextTimer() <= Clock::now()) && process.workPending())
                    break;
                // Sampling sockets and vnode watches advances their deadlines.
                next = std::min(next, process.nextTimer());
            }
            if (!ready.empty()) return resume(next);
            if (closing()) return 0;
            const auto waitStart = cpuTiming.start ? ns() : 0;
            process.waitForEvent(next, deadline, bool(cancelled));
            if (waitStart) cpuTiming.waits += ns() - waitStart;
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
        bool switched = current != ready.front();
        current = ready.front();
        ready.pop_front();
        auto& saved = contexts[current];
        check(uc_context_restore(uc, saved.cpu.get()));
        // A writer can restore the old value while the owner is asleep.
        // Drop its saved exclusive reservation before it can issue STLXR.
        if (switched) iuwp_clrex(uc);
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

    // One 15-bit allowance per half, with the high bit as an overflow
    // flag. TCG adds one block and its instruction count before execution.
    // The counter lives on the engine, never in guest memory or a saved CPU.
    static constexpr uint32_t exhausted = 0x7fff7fff;
    uint32_t* counter = nullptr;
    uint32_t seed = exhausted;

    void finishBatch(uint32_t pending = 0) noexcept {
        // Without an inline charge (e.g. a generic multi-hook callback)
        // the caller accounts for the current block in the usual way.
        if (*counter == seed) return;
        // On overflow the last block has not run. Let countBlock decide
        // whether to execute it, rotate threads or stop at the current PC.
        auto used = *counter - seed - pending;
        auto instructions = used & 0xffff;
        remainingInstructions -= instructions;
        if (quantumLeft) quantumLeft -= instructions;
        blocksUntilClockCheck -= used >> 16;
        *counter = seed = exhausted;
    }

    void startBatch() noexcept {
        // Unicorn 2.1.4 limits each TB to 512 instructions. Adding even
        // the largest block to 0x7fff cannot carry into the block count.
        auto available = std::min<uint64_t>(remainingInstructions, 0x7fff);
        // The last instruction in a quantum triggers rotation *before*
        // entering its block, whereas the process budget allows equality.
        if (quantumLeft) available = std::min(available, quantumLeft - 1);
        *counter = seed = exhausted - (blocksUntilClockCheck << 16) - uint32_t(available);
    }

    std::map<uint64_t, std::string_view> imageStarts;
    std::chrono::steady_clock::time_point nextSample{};

    // Attribute block-entry samples to the nearest preceding dyld image.
    // No guest reads or address translation inside the budget callback.
    void samplePC(uint64_t pc) noexcept {
        std::string_view name = "outside-cache";
        if (cache && pc >= cache->base() && pc < cache->end()) {
            auto next = imageStarts.upper_bound(pc);
            name = next == imageStarts.begin() ? "cache" : std::prev(next)->second;
        }
        std::fprintf(stderr, "iUWPGuestPC %llx %.*s\n", (unsigned long long)pc,
                     int(name.size()), name.data());
    }

    template<bool profile>
    static void countBlock(uc_engine* uc, uint64_t pc, uint32_t bytes, void* data) noexcept {
        auto& engine = *static_cast<Engine*>(data);
        auto instructions = std::max(1u, bytes / 4);
        engine.finishBatch((1u << 16) | instructions);
        auto& left = engine.remainingInstructions;
        // Unicorn creates and joins a timeout thread on every timed start.
        // Reuse the mandatory block hook across all guest thread switches.
        if (!engine.blocksUntilClockCheck) {
            auto now = std::chrono::steady_clock::now();
            if (engine.closing() || now >= engine.deadline || engine.process.criticalChildExit()) {
                uc_emu_stop(uc);
                return;
            }
            if constexpr (profile) {
                if (now >= engine.nextSample) {
                    engine.nextSample = now + std::chrono::milliseconds(2);
                    engine.samplePC(pc);
                }
            }
            engine.blocksUntilClockCheck = 256;
        }
        --engine.blocksUntilClockCheck;
        // AArch64 instructions are four bytes. Charge a whole translated
        // block before entering it, even if a fault will interrupt it.
        if (instructions > left) {
            left = 0;
            uc_emu_stop(uc);
        } else if (engine.quantumLeft && engine.quantumLeft <= instructions) {
            engine.action = Switch::rotate;
            uc_emu_stop(uc);
        } else {
            left -= instructions;
            if (engine.quantumLeft) engine.quantumLeft -= instructions;
            engine.startBatch();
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
        // A syscall can arm a quantum without returning from uc_emu_start.
        finishBatch();
        uint32_t instruction;
        if (code != 2) {
            auto pc = reg(UC_ARM64_REG_PC);
            read(pc, &instruction, sizeof instruction);
            // The guest's physical and virtual counters share the commpage
            // clock. There is no separate hypervisor counter offset.
            constexpr uint32_t cntfrq = 0xd53be000, cntpct = 0xd53be020, cntvct = 0xd53be040;
            auto mrs = instruction & ~31u;
            if (code == 1 && (mrs == cntfrq || mrs == cntpct || mrs == cntvct)) {
                unsigned rt = instruction & 31;
                if (rt != 31) {
                    int dest = rt == 30 ? UC_ARM64_REG_LR : rt == 29 ? UC_ARM64_REG_FP : UC_ARM64_REG_X0 + rt;
                    set(dest, mrs == cntfrq ? idroid::commpage::kFrequency : idroid::commpage::absolute_time());
                }
                set(UC_ARM64_REG_PC, pc + 4);
                return;
            }
            char message[160];
            std::snprintf(message, sizeof message,
                "unexpected ARM64 exception %u at 0x%llx (instruction 0x%08x, LR 0x%llx)",
                code, (unsigned long long)pc, instruction, (unsigned long long)reg(UC_ARM64_REG_LR));
            std::string context;
            if (cache) {
                try {
                    if (auto location = cache->codeLocation(pc)) {
                        char offset[24];
                        std::snprintf(offset, sizeof offset, "+0x%llx", (unsigned long long)location->offset);
                        context = " in ";
                        context.append(location->name).append(offset);
                    }
                } catch (const std::runtime_error&) {
                    // Invalid or incomplete cache metadata must preserve the original fault.
                }
            }
            // Unicorn reports AArch64 BRK as exception 7 at the instruction.
            if (code == 7 && (instruction & 0xffe0001fU) == 0xd4200000U)
                throw system_process::SignaledExit(system_process::GuestSignal::trap, true, message + context);
            throw std::runtime_error(message + context);
        }
        auto pc = reg(UC_ARM64_REG_PC) - 4;
        read(pc, &instruction, sizeof instruction);
        if (instruction != 0xd4001001) throw std::runtime_error("expected Darwin svc #0x80");
        Args args;
        for (int i = 0; i < int(args.size()); ++i) args[i] = reg(UC_ARM64_REG_X0 + i);
        auto number = int32_t(reg(UC_ARM64_REG_X16));
        if (cpuTiming.start) recordPhase(number, args);
        auto result = process.invoke(pc, number, args);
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
    template<bool timing>
    static void onInterrupt(uc_engine* uc, uint32_t code, void* data) noexcept {
        auto self = static_cast<Engine*>(data);
        if constexpr (timing) self->cpuTiming.interruptStart = ns();
        try {
            self->interrupt(code);
        } catch (...) {
            self->failure = std::current_exception();
            uc_emu_stop(uc);
        }
        if constexpr (timing) {
            self->cpuTiming.interrupts += ns() - self->cpuTiming.interruptStart;
            self->cpuTiming.interruptStart = 0;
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
            auto permissions = self->process.pageProtection(page, type == UC_MEM_READ, type == UC_MEM_WRITE);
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
    bool supportsChildWait() const override { return true; }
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
                if (!cache->overlaps(p, kPage)) {
                    check(uc_mem_protect(uc, p, kPage, prot));
                } else if (!(prot & UC_PROT_EXEC) && (process.pageProtection(p).value_or(0) & UC_PROT_EXEC)) {
                    // Invalidate while the old mapping is still executable.
                    // Consecutive guest pages may occupy unrelated RAM slots.
                    check(uc_ctl_remove_cache(uc, p, p + kPage));
                }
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
        const auto timeSetting = std::getenv("IUWP_PROFILE_TRANSLATION");
        const auto dispatchSetting = std::getenv("IUWP_PROFILE_DISPATCH");
        cpuTiming.profileDispatch = dispatchSetting && std::string_view(dispatchSetting) == "1";
        const bool timed = cpuTiming.profileDispatch || (timeSetting && std::string_view(timeSetting) == "1");
        if (timed) cpuTiming.start = ns();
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
        auto interrupt = timed ? onInterrupt<true> : onInterrupt<false>;
        check(uc_hook_add(uc, &hook, UC_HOOK_INTR, reinterpret_cast<void*>(interrupt), this, 1, 0));
        using namespace std::chrono;
        bool system = image.viaDyld && cache;
        // This worker owns the engine and starts it without a Unicorn timeout.
        // External stop requests are polled in its block hook.
        counter = iuwp_attach_budget(uc, seed, cache ? cache->base() : 0, cache ? cache->end() : 0, true);
        if (timed) iuwp_translation_stats(uc, cpuTiming.translation);
        if (cpuTiming.profileDispatch) iuwp_dispatch_stats(uc, cpuTiming.dispatch);
        uc_hook budget;
        auto setting = std::getenv("IUWP_PROFILE_GUEST");
        bool profile = setting && std::string_view(setting) == "1";
        if (profile && cache) imageStarts = cache->imageStarts();
        auto callback = profile ? countBlock<true> : countBlock<false>;
        check(uc_hook_add(uc, &budget, UC_HOOK_BLOCK, reinterpret_cast<void*>(callback), this, 1, 0));
        initial.save(uc);
        for (size_t index = 1; index < process.workerEnd(); ++index) idle.push_back(index);
        // Interactive sessions follow the lifetime of the window. Explicit
        // limits stay absolute even across waits, input and thread switches.
        deadline = paths.interactive ? steady_clock::time_point::max() : steady_clock::now() + seconds(system ? 15 : 5);
        if (paths.timeoutMs) deadline = steady_clock::now() + milliseconds(paths.timeoutMs);
        if (paths.interactive) remainingInstructions = UINT64_MAX;
        if (paths.instructionLimit) remainingInstructions = paths.instructionLimit;
        if (paths.execBudget && paths.execBudget->deadline != steady_clock::time_point{}) {
            deadline = paths.execBudget->deadline;
            remainingInstructions = paths.execBudget->remaining;
            if (!remainingInstructions) throw std::runtime_error("guest exceeded execution budget");
        }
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
                if (timed) cpuTiming.emuStart = ns();
                auto result = uc_emu_start(uc, pc, returnPC, 0, 0);
                if (timed) {
                    cpuTiming.emu += ns() - cpuTiming.emuStart;
                    cpuTiming.emuStart = 0;
                }
                finishBatch();
                if (closing()) return 0;
                if (trace && (failure || result != UC_ERR_OK)) traceStop();
                if (failure) std::rethrow_exception(failure);
                if (auto fatal = process.criticalChildExit()) throw fatal->failure();
                check(result);
                if (steady_clock::now() >= deadline) throw std::runtime_error("guest exceeded execution budget");
                if (process.exited || action == Switch::none) break;
                const auto begin = timed ? ns() : 0;
                pc = schedule();
                if (timed) cpuTiming.scheduler += ns() - begin;
            }
            if (trace && system) std::fprintf(stderr, "cache_pages=%zu instructions_left=%llu\n",
                slots.size(), (unsigned long long)remainingInstructions);
            if (process.exited) {
                if (paths.execBudget) *paths.execBudget = {deadline, remainingInstructions};
                return process.status;
            }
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
