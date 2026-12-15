#pragma once
#include "image.hpp"
#include "cache.hpp"
#include "ports.hpp"
#include "files.hpp"
#include "kernel/commpage.h"
#include <array>
#include <cstdio>
#include <map>
#include <string>

namespace iuwp {
class Memory {
public:
    virtual void map(uint64_t base, uint64_t length, unsigned prot, Bytes data) = 0;
    virtual void unmap(uint64_t base, uint64_t length) = 0;
    virtual void protect(uint64_t base, uint64_t length, unsigned prot) = 0;
    virtual void read(uint64_t base, void* data, size_t length) = 0;
    virtual void write(uint64_t base, const void* data, size_t length) = 0;
    virtual bool onStack(uint64_t, uint64_t) const { return false; }
    virtual bool hasThreadPointer() const { return false; }
    virtual void threadPointer(uint64_t) { throw std::runtime_error("guest TLS unavailable"); }
    virtual ~Memory() = default;
};

class Process {
    friend class Ports;
    Ports ports;
    Files files;
    std::string* output = nullptr;
    struct Page { unsigned prot; bool anonymous; };
    Memory& memory;
    uint64_t tsd = 0;
    std::shared_ptr<SharedCache> cache;
    std::map<uint64_t, Page> pages;

    void reserve(uint64_t base, uint64_t size, unsigned prot, Bytes data, bool anonymous) {
        if (size > maxMapped - pages.size() * kPage)
            throw std::runtime_error("process exceeds memory budget");
        auto next = pages.lower_bound(base);
        if (next != pages.end() && next->first < base + size)
            throw std::runtime_error("overlapping guest mapping");
        memory.map(base, size, prot, data);
        for (auto p = base; p < base + size; p += kPage)
            pages.emplace(p, Page{prot, anonymous});
    }

    bool accessible(uint64_t addr, uint64_t length, unsigned prot, bool anonymous = false) {
        if (!anonymous && memory.onStack(addr, length)) return true;
        if (addr >= guest_hi() || length > guest_hi() - addr) return false;
        for (auto p = round_down(addr); p < addr + length; p += kPage) {
            if (cache && !anonymous && !pages.contains(p) && !pageIn(p, prot)) return false;
            auto it = pages.find(p);
            if (it == pages.end() || (it->second.prot & prot) != prot ||
                (anonymous && !it->second.anonymous)) return false;
        }
        return true;
    }

    bool copyIn(uint64_t addr, void* data, size_t length) {
        if (!accessible(addr, length, 1)) return false;
        memory.read(addr, data, length);
        return true;
    }

    bool copyOut(uint64_t addr, const void* data, size_t length) {
        if (!accessible(addr, length, 2)) return false;
        memory.write(addr, data, length);
        return true;
    }

    Result openFile(uint64_t addr, uint32_t flags) {
        using namespace idroid::darwin;
        std::string path;
        for (size_t i = 0; i < idroid::path::kMax; ++i) {
            char ch;
            if (!copyIn(addr + i, &ch, 1)) return {EFAULT_, true};
            if (!ch) return files.open(path, flags);
            path += ch;
        }
        return {ENAMETOOLONG_, true};
    }

    Result transfer(uint64_t fd, uint64_t addr, uint64_t length, bool writing) {
        using namespace idroid::darwin;
        bool console = writing && (fd == 1 || fd == 2);
        if (!console && !files.allowed(fd, writing)) return {EBADF_, true};
        if (!length) return {0};
        if (!accessible(addr, length, writing ? 1 : 2)) return {EFAULT_, true};
        uint8_t chunk[4096];
        uint64_t done = 0;
        while (done < length) {
            size_t count = std::min<uint64_t>(sizeof chunk, length - done);
            if (writing) memory.read(addr + done, chunk, count);
            Result result{};
            if (console && output) {
                if (output->size() + count > 1024 * 1024) return done ? Result{done} : Result{EIO_, true};
                output->append(reinterpret_cast<const char*>(chunk), count);
                result.value = count;
            } else if (console) {
                result.value = std::fwrite(chunk, 1, count, fd == 1 ? stdout : stderr);
                if (!result.value) result = {EIO_, true};
            } else result = files.transfer(fd, writing, chunk, DWORD(count));
            if (result.error) return done ? Result{done} : result;
            if (!writing && result.value) memory.write(addr + done, chunk, result.value);
            done += result.value;
            if (result.value < count) break;
        }
        return {done};
    }

    Result allocate(const Args& a) {
        using namespace idroid::darwin;
        if (!a[1] || a[1] > maxMapped || a[2] > 3 ||
            a[3] != (MAP_PRIVATE_ | MAP_ANON_) || a[5]) return {EINVAL_, true};
        auto size = round_up(a[1]);
        if (size + pages.size() * kPage > maxMapped) return {ENOMEM_, true};
        uint64_t base = kHeapRangeLo;
        for (auto it = pages.lower_bound(base); it != pages.end(); ++it) {
            if (base + size <= it->first) break;
            base = it->first + kPage;
        }
        if (base + size > kHeapRangeHi) return {ENOMEM_, true};
        if (cache && cache->overlaps(base, size)) return {ENOMEM_, true};
        reserve(base, size, unsigned(a[2]), {}, true);
        return {base};
    }

    Result change(uint64_t base, uint64_t length, uint64_t prot, bool release) {
        using namespace idroid::darwin;
        if (base % kPage || !length || length > maxMapped || (!release && prot > 3))
            return {EINVAL_, true};
        auto size = round_up(length);
        if (!accessible(base, size, 0, true)) return {ENOMEM_, true};
        if (release) {
            memory.unmap(base, size);
            pages.erase(pages.lower_bound(base), pages.lower_bound(base + size));
        } else {
            memory.protect(base, size, unsigned(prot));
            for (auto p = base; p < base + size; p += kPage) pages.at(p).prot = unsigned(prot);
        }
        return {0};
    }

public:
    explicit Process(Memory& mem) : memory(mem) {}
    bool pageIn(uint64_t addr, unsigned access) {
        auto base = round_down(addr);
        if (!cache || pages.contains(base) || pages.size() >= maxMapped / kPage) return false;
        std::array<uint8_t, kPage> page;
        unsigned prot;
        if (!cache->readPage(base, access, page, prot)) return false;
        reserve(base, kPage, prot, page, false);
        return true;
    }
    bool exited = false;
    int status = 0;
    uint64_t sp = 0, argv = 0, envp = 0, apple = 0;

    void load(const Image& image, Bytes file, std::span<const std::string> args, const Mounts& paths = {}) {
        files.mount(paths);
        output = paths.output;
        cache = image.cache;
        for (auto address : {kCommpage, kCommpageRo}) {
            if (cache && cache->overlaps(address, kPage))
                throw std::runtime_error("shared cache overlaps commpage");
            auto data = idroid::commpage::page(address == kCommpage, maxMapped,
                                                bool(image.auth), memory.hasThreadPointer());
            reserve(address, kPage, 1, data, false);
        }
        for (auto s : image.segments) {
            if (cache && cache->overlaps(s.base, round_up(s.size)))
                throw std::runtime_error("image overlaps dyld shared region");
            reserve(s.base, round_up(s.size), s.protection, file.subspan(s.offset, s.bytes), false);
        }
        const uint64_t bottom = guest_hi() - image.stack;
        if (cache && cache->overlaps(bottom, image.stack)) throw std::runtime_error("stack overlaps cache");
        reserve(bottom, image.stack, 3, {}, false);
        sp = guest_hi();
        auto push = [&](const void* data, uint64_t n) {
            if (n > sp - bottom) throw std::runtime_error("arguments exceed guest stack");
            memory.write(sp -= n, data, n);
            return sp;
        };
        std::vector<uint64_t> pointers{image.header, args.size()};
        for (auto& arg : args) pointers.push_back(push(arg.c_str(), arg.size() + 1));
        pointers.push_back(0);
        if (!paths.home.empty()) {
            auto home = "HOME=" + std::string(Mounts::data.substr(0, Mounts::data.size() - 1));
            pointers.push_back(push(home.c_str(), home.size() + 1));
        }
        pointers.push_back(0);
        auto appleIndex = pointers.size();
        if (image.viaDyld && !args.empty()) {
            auto path = "executable_path=" + args.front();
            pointers.push_back(push(path.c_str(), path.size() + 1));
            char stack[128];
            std::snprintf(stack, sizeof stack, "main_stack=0x%llx,0x%llx,0x%llx,0x0",
                          (unsigned long long)guest_hi(), (unsigned long long)image.stack,
                          (unsigned long long)bottom);
            pointers.push_back(push(stack, std::strlen(stack) + 1));
        }
        pointers.push_back(0);
        if (pointers.size() % 2) pointers.push_back(0);
        sp &= ~uint64_t(15);
        push(pointers.data(), pointers.size() * sizeof(uint64_t));
        argv = sp + 16;
        envp = argv + (args.size() + 1) * sizeof(uint64_t);
        apple = sp + appleIndex * sizeof(uint64_t);
    }

    Result syscall(int32_t number, Args a) {
        using namespace idroid::darwin;
        using namespace idroid::gen;
        using namespace idroid::commpage;
        if (number == -3 || number == -4) return {absolute_time()};
        if (number == -M_mach_timebase_info_trap) {
            uint32_t ratio[] = {kTimebaseNumer, kTimebaseDenom};
            return {copyOut(a[0], ratio, sizeof ratio) ? 0u : 1u};
        }
        if (number == INT32_MIN) {
            if (!memory.hasThreadPointer()) return {ENOSYS_, true};
            switch (uint32_t(a[3])) {
            case 2:
                memory.threadPointer(a[0]);
                tsd = a[0];
                return {tsd};
            case 3: return {tsd};
            default: return {ENOSYS_, true};
            }
        }
        if (number < 0) return {ports.trap(*this, -int64_t(number), a)};
        if (!number) {
            number = int32_t(a.front());
            std::shift_left(a.begin(), a.end(), 1);
            a.back() = 0;
        }
        switch (number) {
        case B_exit:
            exited = true;
            status = int(a[0] & 255);
            return {0};
        case B_open: case B_open_nocancel: return openFile(a[0], uint32_t(a[1]));
        case B_read: case B_read_nocancel: return transfer(a[0], a[1], a[2], false);
        case B_write: case B_write_nocancel: return transfer(a[0], a[1], a[2], true);
        case B_close: case B_close_nocancel: return files.close(a[0]);
        case B_lseek: return files.seek(a[0], int64_t(a[1]), a[2]);
        case B_getpid: return {1}; // initial process in this guest namespace
        case B_thread_selfid: return {1}; // sole guest thread
        case B_gettimeofday: {
            auto us = wallMicros();
            auto ticks = absolute_time();
            uint64_t tv[] = {us / 1000000, us % 1000000};
            if ((a[0] && !copyOut(a[0], tv, sizeof tv)) ||
                (a[2] && !copyOut(a[2], &ticks, sizeof ticks))) return {EFAULT_, true};
            return {0};
        }
        case B_shared_region_check_np: {
            if (a[0] == UINT64_MAX) return {0};
            if (!cache) return {ENOMEM_, true};
            uint64_t base = cache->base();
            return copyOut(a[0], &base, sizeof base) ? Result{0} : Result{EFAULT_, true};
        }
        case B_munmap: return change(a[0], a[1], 0, true);
        case B_mprotect: return change(a[0], a[1], a[2], false);
        case B_mmap: return allocate(a);
        default: return {ENOSYS_, true};
        }
    }
};
} // namespace iuwp
