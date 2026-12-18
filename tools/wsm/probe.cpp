// SPDX-License-Identifier: GPL-3.0-only
#include "unicorn_auth.hpp"
#include "pauth.hpp"
#include <chrono>
#include <thread>

extern "C" {
struct Stop {
    uint64_t pc, sp, x[31], address, ticks;
    uint32_t instruction, detail;
};
struct Guest;
struct SimdState {
    uint64_t v[32][2];
    uint32_t fpcr, fpsr, nzcv;
};
void probe_simd(Guest*, SimdState*, bool);
Guest* probe_create();
void probe_destroy(Guest*);
const uint8_t* probe_open(Guest*, const wchar_t*, size_t, size_t*);
bool probe_map(Guest*, uint64_t, uint64_t, uint32_t, const uint8_t*, size_t);
bool probe_shared(Guest*, uint64_t, uint64_t, uint32_t, void*);
void probe_unmap(Guest*, uint64_t, uint64_t);
bool probe_protect(Guest*, uint64_t, uint64_t, uint32_t);
bool probe_read(Guest*, uint64_t, void*, size_t);
bool probe_write(Guest*, uint64_t, const void*, size_t);
void probe_start(Guest*, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
int32_t probe_resume(Guest*, uint64_t, Stop*);
void probe_continue(Guest*, const Stop*);
uint64_t probe_pc(Guest*, uint64_t);
void probe_result(Guest*, uint64_t, bool);
void probe_tls(Guest*, uint64_t);
void probe_switch(Guest*, size_t, size_t);
void probe_worker(Guest*, uint64_t, uint64_t, const uint64_t*);
}

namespace iuwp {
namespace {
using Clock = std::chrono::steady_clock;

// The pinned Dynarmic decoder lacks some FP16 compares. Only the AArch64
// register-only FP/SIMD encoding group can use this isolated single-step
// path. It has no guest address space, system instructions or control flow.
class SimdFallback {
    std::unique_ptr<uc_engine, decltype(&uc_close)> cpu{nullptr, uc_close};
    static constexpr uint64_t code = 0x10000;
public:
    bool execute(Guest* guest, Stop& stop, const UnicornAuth& auth) {
        if ((stop.instruction & 0x0e000000) != 0x0e000000) return false;
        if (!cpu) {
            uc_engine* raw = nullptr;
            check(uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &raw));
            cpu.reset(raw);
            auth.configure(raw);
            check(uc_mem_map(raw, code, kPage, UC_PROT_READ | UC_PROT_EXEC));
        }
        SimdState state{};
        probe_simd(guest, &state, false);
        auto transfer = [&](auto op) {
            for (int i = 0; i < 31; ++i) {
                auto reg = i < 29 ? UC_ARM64_REG_X0 + i : i == 29 ? UC_ARM64_REG_X29 : UC_ARM64_REG_X30;
                check(op(cpu.get(), reg, &stop.x[i]));
            }
            for (int i = 0; i < 32; ++i) check(op(cpu.get(), UC_ARM64_REG_Q0 + i, state.v[i]));
            check(op(cpu.get(), UC_ARM64_REG_FPCR, &state.fpcr));
            check(op(cpu.get(), UC_ARM64_REG_FPSR, &state.fpsr));
            check(op(cpu.get(), UC_ARM64_REG_NZCV, &state.nzcv));
        };
        transfer(uc_reg_write);
        check(uc_mem_write(cpu.get(), code, &stop.instruction, 4));
        check(uc_ctl_remove_cache(cpu.get(), code, code + 4));
        if (uc_emu_start(cpu.get(), code, code + 4, 0, 0) != UC_ERR_OK) return false;
        transfer(uc_reg_read);
        probe_simd(guest, &state, true);
        stop.pc += 4;
        return true;
    }
};

struct Backend final : Memory {
    Guest* guest = probe_create();
    Bytes file, mapped;
    const Mounts& paths;
    Clock::time_point deadline = Clock::time_point::max();
    bool paging;
    size_t cachePages = 0;

    Backend(const Mounts& paths, Bytes file, bool paging) : file(file), paths(paths), paging(paging) {
        if (!guest) throw std::runtime_error("Dynarmic initialization failed");
    }
    Backend(const Backend&) = delete;
    ~Backend() override { probe_destroy(guest); }
    bool closing() const { return paths.cancelled && paths.cancelled(); }
    bool interrupted() const override { return closing() || Clock::now() >= deadline; }
    bool hasThreadPointer() const override { return true; }
    bool supportsPthreads() const override { return true; }
    bool canMapGuestCode() const override { return true; }
    bool supportsSharedFiles() const override { return true; }
    void mapShared(uint64_t base, uint64_t length, unsigned prot, void* view) override {
        if (!probe_shared(guest, base, length, prot, view)) throw std::runtime_error("cannot map shared view");
    }
    bool canPageIn() const override { return paging; }
    void threadPointer(uint64_t value) override { probe_tls(guest, value); }

    void open(const std::filesystem::path& path) {
        size_t size = 0;
        auto ptr = probe_open(guest, path.c_str(), path.native().size(), &size);
        if (ptr) mapped = Bytes(ptr, size);
    }
    void map(uint64_t base, uint64_t length, unsigned prot, Bytes data) override {
        // The loader may have sliced a fat binary, appended the interpreter
        // or fixed up pointers. Only remap bytes still identical to the file.
        auto offset = uintptr_t(data.data()) - uintptr_t(file.data());
        if (data.size() >= kPage && offset < mapped.size() && offset < file.size() &&
            data.size() <= mapped.size() - offset && data.size() <= file.size() - offset &&
            !std::memcmp(mapped.data() + offset, data.data(), data.size()))
            data = mapped.subspan(offset, data.size());
        if (!probe_map(guest, base, length, prot, data.data(), data.size()))
            throw std::runtime_error("mapping failed");
    }
    void unmap(uint64_t base, uint64_t length) override { probe_unmap(guest, base, length); }
    void protect(uint64_t base, uint64_t length, unsigned prot) override {
        if (!probe_protect(guest, base, length, prot)) throw std::runtime_error("protect failed");
    }
    void read(uint64_t addr, void* p, size_t n) override {
        if (!probe_read(guest, addr, p, n)) throw std::runtime_error("read failed");
    }
    void write(uint64_t addr, const void* p, size_t n) override {
        if (!probe_write(guest, addr, p, n)) throw std::runtime_error("write failed");
    }
};

struct Saved {
    uint64_t synchronization = 0;
    std::optional<Result> reply;
};
} // namespace

// Dynarmic owns guest execution. Isolated Unicorn helpers supply missing
// PAC and register-only FP/SIMD operations.
std::shared_ptr<PointerAuth> makeAuth(bool abi) { return std::make_shared<UnicornAuth>(abi); }

int run(const Image& image, Bytes file, std::span<const std::string> args, const Mounts& paths) {
    Backend engine(paths, file, bool(image.cache));
    auto cpu = engine.guest;
    if (!paths.executable.empty()) engine.open(paths.executable);
    else if (paths.home.empty() && !args.empty())
        engine.open(std::u8string_view(reinterpret_cast<const char8_t*>(args.front().data()), args.front().size()));
    Process process(engine);
    process.load(image, file, args, paths);
    auto auth = image.auth;
    SimdFallback simd;
    constexpr auto returnPC = kGuestLo - kPage;
    constexpr uint64_t quantum = 65536;
    bool system = image.viaDyld && image.cache;
    uint64_t remaining = paths.interactive ? UINT64_MAX : 100'000'000;
    if (paths.instructionLimit) remaining = paths.instructionLimit;
    if (!paths.interactive) engine.deadline = Clock::now() + std::chrono::seconds(system ? 15 : 5);
    if (paths.timeoutMs) engine.deadline = Clock::now() + std::chrono::milliseconds(paths.timeoutMs);

    size_t current = 0;
    std::deque<size_t> idle, ready;
    for (size_t i = 1; i < process.workerEnd(); ++i) idle.push_back(i);
    std::vector<Saved> contexts(process.threadLimit());
    auto select = [&](size_t next) {
        probe_switch(cpu, current, next);
        current = next;
        process.switchThread(current);
    };
    uint64_t slice = quantum;
    auto schedule = [&](bool syscall) {
        if (syscall && process.pthreadExited()) {
            // Process already released this pthread's slot.
        } else if (syscall && process.workerReturned()) {
            if (!current) throw std::runtime_error("main thread cannot park");
            idle.push_front(current);
        } else {
            // A syscall alone does not yield the thread's remaining quantum.
            if (slice && !process.waiting() && !process.newPthread() && !process.wakePending() &&
                (idle.empty() || !process.workPending())) return;
            contexts[current].synchronization = process.synchronization();
            if (!process.waiting()) ready.push_back(current);
        }
        slice = quantum;
        for (;;) {
            auto wake = process.pollWaits([&](size_t id, Result result) {
                contexts.at(id).reply = result;
                ready.push_back(id);
            });
            auto pthread = process.newPthread();
            if (pthread || (!idle.empty() && process.workPending())) {
                select(pthread ? pthread : idle.front());
                if (!pthread) idle.pop_front();
                auto worker = pthread ? process.startPthread() : process.startWorker();
                probe_worker(cpu, worker.pc, worker.sp, worker.args.data());
                if (image.trace && pthread)
                    std::fprintf(stderr, "pthread=%zu port=%llx\n", current, worker.args[1]);
                if (image.trace && !pthread)
                    std::fprintf(stderr, "worker=%zu flags=%llx events=%llu\n", current, worker.args[4], worker.args[5]);
                return;
            }
            if (!ready.empty()) {
                select(ready.front());
                ready.pop_front();
                auto& ctx = contexts[current];
                if (auto reply = std::exchange(ctx.reply, std::nullopt)) {
                    if (image.trace)
                        std::fprintf(stderr, "resumed thread=%zu -> %s%llx\n", current + 1,
                                     reply->error ? "errno " : "", reply->value);
                    probe_result(cpu, reply->value, reply->error);
                }
                if (ctx.synchronization != process.synchronization())
                    probe_pc(cpu, process.restartPC(probe_pc(cpu, 0)));
                return;
            }
            if (!idle.empty()) wake = std::min(wake, process.nextTimer());
            if (wake == Clock::time_point::max()) throw std::runtime_error("no runnable guest threads");
            if (wake >= engine.deadline) throw std::runtime_error("guest wait exceeds execution budget");
            if (engine.closing()) return;
            if (paths.cancelled) wake = std::min(wake, Clock::now() + std::chrono::milliseconds(25));
            std::this_thread::sleep_until(wake);
        }
    };
    Stop s{};
    for (size_t i = 0; i <= image.initializers.size(); ++i) {
        auto pc = i == image.initializers.size() ? image.entry : image.initializers[i];
        if (!paths.interactive && !system && !paths.instructionLimit) remaining = 10'000'000;
        if (image.viaDyld) probe_start(cpu, pc, process.sp, 0, 0, 0, 0, 0);
        else probe_start(cpu, pc, process.sp, returnPC, args.size(), process.argv, process.envp, process.apple);
        for (;;) {
            if (engine.closing()) return 0;
            if (!remaining || Clock::now() >= engine.deadline)
                throw std::runtime_error("guest exceeded execution budget");
            auto event = probe_resume(cpu, std::min(remaining, slice), &s);
            auto used = std::max<uint64_t>(s.ticks, 1);
            if (used > remaining) throw std::runtime_error("guest exceeded execution budget");
            remaining -= used;
            slice -= std::min(slice, used);
            if (event == 2) {
                if (s.pc == returnPC && s.detail == 4 && !current && !image.viaDyld) break;
                auto page = round_down(s.address);
                if (!process.pageIn(page, s.detail)) {
                    auto rights = process.pageProtection(page);
                    if (image.trace)
                        std::fprintf(stderr, "WSM fault address=%llx access=%u\nstop pc=%llx lr=%llx thread=%zu sp=%llx fp=%llx\n",
                                     s.address, s.detail, s.pc, s.x[30], current + 1, s.sp, s.x[29]);
                    // Keep the translated hosts' public error categories identical.
                    auto error = s.detail == 4 ? (rights ? UC_ERR_FETCH_PROT : UC_ERR_FETCH_UNMAPPED) :
                                 s.detail == 2 ? (rights ? UC_ERR_WRITE_PROT : UC_ERR_WRITE_UNMAPPED) :
                                                 (rights ? UC_ERR_READ_PROT : UC_ERR_READ_UNMAPPED);
                    throw std::runtime_error(std::string("WSM: ") + uc_strerror(error));
                }
                if (image.cache && image.cache->overlaps(page, kPage)) ++engine.cachePages;
            } else if (event == 3) {
                if (!auth) auth = makeAuth(image.arm64e);
                auto& signer = static_cast<UnicornAuth&>(*auth);
                if (!executeAuth(signer, s.instruction, s.x, s.sp, s.pc, process, engine) &&
                    !simd.execute(cpu, s, signer)) {
                    std::fprintf(stderr, "WSM exception %u pc=%llx lr=%llx instruction=%08x\n",
                                 s.detail, s.pc, s.x[30], s.instruction);
                    throw std::runtime_error("unexpected ARM64 instruction");
                }
                probe_continue(cpu, &s);
            } else if (event == 1) {
                Args values;
                std::copy_n(s.x, values.size(), values.begin());
                auto result = process.invoke(s.pc - 4, int32_t(s.x[16]), values);
                if (process.exited) break;
                probe_result(cpu, result.value, result.error);
                schedule(true);
            } else if (event == 5) throw std::runtime_error("expected Darwin svc #0x80");
            else if (event != 4) throw std::runtime_error("guest stopped unexpectedly");
            if (!slice) {
                schedule(false);
                slice = quantum;
            }
        }
        if (image.trace) std::fprintf(stderr, "WSM cache_faults=%zu ticks_left=%llu\n", engine.cachePages, remaining);
        if (process.exited) return process.status;
    }
    return int(s.x[0] & 255);
}
} // namespace iuwp
