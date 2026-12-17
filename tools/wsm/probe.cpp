// SPDX-License-Identifier: GPL-3.0-only
// Experimental direct-mode host. Share the production Mach-O parser, Darwin
// syscalls and guest stack layout. Only run trusted, freestanding test images.
#include "process.hpp"
#include <filesystem>
#include <cstdio>
#include <fcntl.h>
#include <io.h>
#include <deque>
#include <thread>

extern "C" {
struct Guest;
Guest* probe_create();
void probe_destroy(Guest*);
const uint8_t* probe_open(Guest*, const wchar_t*, size_t, size_t*);
bool probe_map(Guest*, uint64_t, uint64_t, uint32_t, const uint8_t*, size_t);
void probe_unmap(Guest*, uint64_t, uint64_t);
bool probe_protect(Guest*, uint64_t, uint64_t, uint32_t);
bool probe_read(Guest*, uint64_t, void*, size_t);
bool probe_write(Guest*, uint64_t, const void*, size_t);
void probe_start(Guest*, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
int32_t probe_resume(Guest*, uint64_t, uint64_t*);
void probe_result(Guest*, uint64_t, bool);
void probe_tls(Guest*, uint64_t);
void probe_switch(Guest*, size_t, size_t);
void probe_worker(Guest*, uint64_t, uint64_t, const uint64_t*);
}

namespace {
using namespace iuwp;
struct Backend final : Memory {
    Guest* guest = probe_create();
    Backend() {
        if (!guest) throw std::runtime_error("Dynarmic initialization failed");
    }
    Backend(const Backend&) = delete;
    ~Backend() override { probe_destroy(guest); }
    bool hasThreadPointer() const override { return true; }
    void threadPointer(uint64_t value) override { probe_tls(guest, value); }
    void map(uint64_t base, uint64_t length, unsigned prot, Bytes data) override {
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

int run(std::wstring_view name, std::span<const std::string> args) {
    Backend engine;
    size_t size = 0;
    auto ptr = probe_open(engine.guest, name.data(), name.size(), &size);
    if (!ptr || size > maxMapped) throw std::runtime_error("cannot map image within guest budget");
    Bytes bytes(ptr, size);
    auto image = parse(bytes);
    if (!image.initializers.empty() || image.arm64e)
        throw std::runtime_error("probe accepts plain ARM64 without initializers");
    Process process(engine);
    process.load(image, bytes, args);
    // Reserve one executable return stub just below the test image's stack.
    auto stop = guest_hi() - image.stack - kPage;
    for (const auto& s : image.segments)
        if (s.base + s.size > stop) throw std::runtime_error("no space for return stub");
    constexpr uint8_t svc[] = {1, 0, 0, 0xd4}; // svc #0
    engine.map(stop, kPage, 5, svc);
    probe_start(engine.guest, image.entry, process.sp, stop, args.size(), process.argv, process.envp, process.apple);
    // SVC-boundary scheduling. Process owns wait sets, port rights and TSD.
    using Clock = std::chrono::steady_clock;
    size_t current = 0;
    std::deque<size_t> idle, ready;
    for (size_t i = 1; i < process.threadLimit(); ++i) idle.push_back(i);
    std::vector<std::optional<Result>> replies(process.threadLimit());
    auto select = [&](size_t next) {
        probe_switch(engine.guest, current, next);
        current = next;
        process.switchThread(current);
    };
    while (!process.exited) {
        uint64_t x[31]{};
        auto event = probe_resume(engine.guest, stop, x);
        if (event == 0) return int(x[0] & 255);
        if (event != 1) throw std::runtime_error("guest stopped unexpectedly");
        Args values;
        std::copy_n(x, values.size(), values.begin());
        auto result = process.syscall(int32_t(x[16]), values);
        probe_result(engine.guest, result.value, result.error);
        if (process.exited) break;
        if (process.workerReturned()) {
            if (!current) throw std::runtime_error("main thread cannot park");
            idle.push_front(current);
        } else if (!process.waiting()) {
            if (!process.wakePending() && (idle.empty() || !process.workPending())) continue;
            ready.push_back(current);
        }
        for (;;) {
            auto wake = process.pollWaits([&](size_t id, Result result) {
                replies.at(id) = result;
                ready.push_front(id);
            });
            if (!idle.empty() && process.workPending()) {
                select(idle.front());
                idle.pop_front();
                auto worker = process.startWorker();
                probe_worker(engine.guest, worker.pc, worker.sp, worker.args.data());
                break;
            }
            if (!ready.empty()) {
                select(ready.front());
                ready.pop_front();
                if (auto reply = std::exchange(replies[current], std::nullopt))
                    probe_result(engine.guest, reply->value, reply->error);
                break;
            }
            if (!idle.empty()) wake = std::min(wake, process.nextTimer());
            if (wake == Clock::time_point::max()) throw std::runtime_error("no runnable guest threads");
            std::this_thread::sleep_until(wake);
        }
    }
    return process.status;
}
}

int wmain(int argc, wchar_t** argv) {
    try {
        _setmode(_fileno(stdout), _O_BINARY);
        _setmode(_fileno(stderr), _O_BINARY);
        if (argc < 2) throw std::runtime_error("expected a direct-mode Mach-O");
        std::vector<std::string> args;
        for (int i = 1; i < argc; ++i) {
            auto text = std::filesystem::path(argv[i]).u8string();
            args.emplace_back(reinterpret_cast<const char*>(text.data()), text.size());
        }
        return run(argv[1], args);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "iUWP probe: %s\n", e.what());
        return 125;
    }
}
