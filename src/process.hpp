#pragma once
#include "image.hpp"
#include "cache.hpp"
#include "ports.hpp"
#include "sysctl.hpp"
#include "files.hpp"
#include "kernel/commpage.h"
#include <bcrypt.h>
#include <array>
#include <cstdio>
#include <map>
#include <string>

namespace iuwp {
inline bool randomBytes(void* buffer, ULONG count) {
    return BCryptGenRandom(nullptr, static_cast<PUCHAR>(buffer), count,
                           BCRYPT_USE_SYSTEM_PREFERRED_RNG) >= 0;
}

class Memory {
public:
    virtual void map(uint64_t base, uint64_t length, unsigned prot, Bytes data) = 0;
    virtual void unmap(uint64_t base, uint64_t length) = 0;
    virtual void protect(uint64_t base, uint64_t length, unsigned prot) = 0;
    virtual void read(uint64_t base, void* data, size_t length) = 0;
    virtual void write(uint64_t base, const void* data, size_t length) = 0;
    virtual bool onStack(uint64_t, uint64_t) const { return false; }
    virtual bool hasThreadPointer() const { return false; }
    virtual bool canMapGuestCode() const { return false; }
    virtual void threadPointer(uint64_t) { throw std::runtime_error("guest TLS unavailable"); }
    virtual ~Memory() = default;
};

class Process {
    friend class Ports;
    friend class Sysctls;
    Sysctls sysctls;
    Ports ports;
    Files files;
    std::string* output = nullptr;
    struct Page { unsigned prot, maximum; bool releasable; };
    Memory& memory;
    uint64_t tsd = 0;
    std::shared_ptr<SharedCache> cache;
    std::map<uint64_t, Page> pages;

    void reserve(uint64_t base, uint64_t size, unsigned prot, Bytes data, bool releasable,
                 unsigned maximum = 0) {
        if (size > maxMapped - pages.size() * kPage)
            throw std::runtime_error("process exceeds memory budget");
        auto next = pages.lower_bound(base);
        if (next != pages.end() && next->first < base + size)
            throw std::runtime_error("overlapping guest mapping");
        memory.map(base, size, prot, data);
        for (auto p = base; p < base + size; p += kPage)
            pages.emplace(p, Page{prot, maximum ? maximum : prot, releasable});
    }

    bool accessible(uint64_t addr, uint64_t length, unsigned prot, bool releasable = false) {
        if (!releasable && memory.onStack(addr, length)) return true;
        if (addr >= guest_hi() || length > guest_hi() - addr) return false;
        for (auto p = round_down(addr); p < addr + length; p += kPage) {
            if (cache && !releasable && !pages.contains(p) && !pageIn(p, prot)) return false;
            auto it = pages.find(p);
            if (it == pages.end() || (it->second.prot & prot) != prot ||
                (releasable && !it->second.releasable)) return false;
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

    Result openFile(uint64_t addr, uint32_t flags, bool metadata = false) {
        using namespace idroid::darwin;
        std::string path;
        for (size_t i = 0; i < idroid::path::kMax; ++i) {
            char ch;
            if (!copyIn(addr + i, &ch, 1)) return {EFAULT_, true};
            if (!ch) return files.open(path, flags, metadata);
            path += ch;
        }
        return {ENAMETOOLONG_, true};
    }

    Result statFile(uint64_t source, uint64_t buffer, bool byPath) {
        auto file = byPath ? openFile(source, 0, true) : Result{source};
        if (file.error) return file;
        idroid::darwin::stat64_ data{};
        auto result = files.stat(file.value, data);
        if (byPath) files.close(file.value);
        if (result.error) return result;
        if (!copyOut(buffer, &data, sizeof data)) return {idroid::darwin::EFAULT_, true};
        return {0};
    }

    Result transfer(uint64_t fd, uint64_t addr, uint64_t length, bool writing,
                    const uint64_t* offset = nullptr) {
        using namespace idroid::darwin;
        bool console = writing && (fd == 1 || fd == 2);
        if (!console && !files.allowed(fd, writing)) return {EBADF_, true};
        if (offset && (*offset > INT64_MAX || length > INT64_MAX - *offset)) return {EINVAL_, true};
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
            } else if (offset) result = files.readAt(fd, *offset + done, chunk, DWORD(count));
            else result = files.transfer(fd, writing, chunk, DWORD(count));
            if (result.error) return done ? Result{done} : result;
            if (!writing && result.value) memory.write(addr + done, chunk, result.value);
            done += result.value;
            if (result.value < count) break;
        }
        return {done};
    }

    // Adapted from iDroid vm.cpp map_anon. Search the guest address space,
    // including cache ranges whose pages have not been faulted in yet.
    uint64_t freeRange(uint64_t size, uint64_t hint, uint64_t alignment, bool heap) const {
        auto lo = heap ? kHeapRangeLo : kGuestLo;
        auto hi = heap ? kHeapRangeHi : kDefaultRangeEnd;
        if (hint < lo || hint >= hi) hint = heap ? lo : kAllocHint;
        auto align = [alignment](uint64_t v) { return (v + alignment - 1) & ~(alignment - 1); };
        auto search = [&](uint64_t start) -> uint64_t {
            auto base = align(start);
            while (base <= hi - size) {
                if (cache && cache->overlaps(base, size)) {
                    base = align(cache->end());
                    continue;
                }
                auto it = pages.lower_bound(base);
                if (it == pages.end() || it->first >= base + size) return base;
                base = align(it->first + kPage);
            }
            return 0;
        };
        if (auto found = search(hint)) return found;
        return hint == lo ? 0 : search(lo);
    }

    enum : uint32_t { krSuccess = 0, krAddress = 1, krProtection = 2, krSpace = 3,
                      krArgument = 4, krUnsupported = 46 };

    uint32_t machAllocate(const Args& a, bool map) {
        if (a[0] != idroid::ipc::kTaskName) return krArgument;
        uint64_t address;
        if (!accessible(a[1], sizeof address, 3) || !copyIn(a[1], &address, sizeof address))
            return krAddress;
        auto flags = uint32_t(a[map ? 4 : 3]);
        auto prot = map ? uint32_t(a[5]) : 3u;
        if (flags & ~0xff000001u) return krUnsupported;
        if (prot > 3) return krProtection;
        if (!a[2] || a[2] > UINT64_MAX - (kPage - 1)) return krArgument;
        auto size = round_up(a[2]);
        if (size > maxMapped - pages.size() * kPage) return krSpace;
        auto mask = map ? a[3] : 0;
        if (mask >= guest_hi()) return krSpace;
        auto alignment = std::max(kPage, std::bit_ceil(mask + 1));
        if (flags & 1) {
            address = freeRange(size, address, alignment, is_heap_tag(flags >> 24));
            if (!address) return krSpace;
        } else {
            if (address < kGuestLo || address % alignment) return krAddress;
            if (!range_in_guest(address, size) || (cache && cache->overlaps(address, size))) return krSpace;
            auto it = pages.lower_bound(address);
            if (it != pages.end() && it->first < address + size) return krSpace;
        }
        reserve(address, size, prot, {}, true, 3);
        memory.write(a[1], &address, sizeof address);
        return krSuccess;
    }

    uint32_t protectPages(uint64_t base, uint64_t size, unsigned prot, bool maximum) {
        // Validate all pages before changing any, including maximum permissions.
        for (auto p = base; p < base + size; p += kPage) {
            if (!pages.contains(p) && !pageIn(p, 0)) return krAddress;
            if (prot & ~pages.at(p).maximum) return krProtection;
        }
        if (!maximum) memory.protect(base, size, prot);
        for (auto p = base; p < base + size; p += kPage) {
            auto& page = pages.at(p);
            if (maximum) {
                page.maximum = prot;
                if (page.prot & ~prot) memory.protect(p, kPage, page.prot & prot);
                page.prot &= prot;
            } else page.prot = prot;
        }
        return krSuccess;
    }

    uint32_t machChange(const Args& a, bool release) {
        if (a[0] != idroid::ipc::kTaskName) return krArgument;
        if (!a[2]) return krSuccess;
        if (!range_in_guest(a[1], a[2])) return krAddress;
        auto base = round_down(a[1]), end = round_up(a[1] + a[2]);
        if (!release) {
            if (a[4] > 7 || (a[4] & 6) == 6) return krProtection;
            return protectPages(base, end - base, unsigned(a[4]), a[3] != 0);
        }
        if (cache && cache->overlaps(base, end - base)) return krProtection;
        auto first = pages.lower_bound(base), last = pages.lower_bound(end);
        for (auto it = first; it != last; ++it)
            if (!it->second.releasable) return krProtection;
        // mach_vm_deallocate ignores holes. Unmap only occupied runs.
        while (first != last) {
            auto start = first->first, stop = start;
            do { stop += kPage; ++first; } while (first != last && first->first == stop);
            memory.unmap(start, stop - start);
        }
        pages.erase(pages.lower_bound(base), last);
        return krSuccess;
    }

    Result allocate(const Args& a) {
        using namespace idroid::darwin;
        if (!a[1] || a[1] > maxMapped || a[2] > 7 || !(a[3] & MAP_PRIVATE_) ||
            (a[3] & ~uint64_t(MAP_PRIVATE_ | MAP_FIXED_ | MAP_ANON_ | MAP_NORESERVE_)))
            return {EINVAL_, true};
        bool fixed = a[3] & MAP_FIXED_, file = !(a[3] & MAP_ANON_);
        if ((fixed && (a[0] % kPage || !range_in_guest(a[0], a[1]))) ||
            (file ? a[5] % kPage : a[5])) return {EINVAL_, true};
        if (file && !files.allowed(a[4], false)) return {EBADF_, true};
        bool executable = a[2] & 4;
        if (executable && ((a[2] & 2) || !file || !files.readOnlyMount(a[4]) || !memory.canMapGuestCode()))
            return {EACCES_, true};
        auto size = round_up(a[1]);
        auto base = fixed ? a[0] : freeRange(size, a[0], kPage, !file);
        if (!base) return {ENOMEM_, true};
        size_t replaced = 0;
        if (fixed) {
            if (cache && cache->overlaps(base, size)) return {EACCES_, true};
            for (auto it = pages.lower_bound(base); it != pages.end() && it->first < base + size; ++it) {
                if (!it->second.releasable) return {EACCES_, true};
                ++replaced;
            }
        }
        if (size + (pages.size() - replaced) * kPage > maxMapped) return {ENOMEM_, true};
        // Stage the replacement first. A failed read must leave dyld's
        // reservation and its contents intact. Only the final page is padded.
        std::vector<uint8_t> bytes;
        if (file) {
            bytes.resize(size);
            auto read = files.readAt(a[4], a[5], bytes.data(), DWORD(size));
            if (read.error) return read;
            if (read.value <= size - kPage) return {EINVAL_, true};
            bytes.resize(read.value);
        }
        if (replaced && machChange({idroid::ipc::kTaskName, base, size}, true) != krSuccess)
            return {EACCES_, true};
        reserve(base, size, unsigned(a[2]), bytes, true, executable ? 5 : 3);
        return {base};
    }

    Result change(uint64_t base, uint64_t length, uint64_t prot, bool release) {
        using namespace idroid::darwin;
        if (base % kPage || !length || length > maxMapped || (!release && prot > 7))
            return {EINVAL_, true};
        auto size = round_up(length);
        if (!accessible(base, size, 0, true)) return {ENOMEM_, true};
        if (release) {
            memory.unmap(base, size);
            pages.erase(pages.lower_bound(base), pages.lower_bound(base + size));
        } else if (protectPages(base, size, unsigned(prot), false) != krSuccess)
            return {EACCES_, true};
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
        ports.kernel = {image.allImages, bool(image.auth)};
        for (auto address : {kCommpage, kCommpageRo}) {
            if (cache && cache->overlaps(address, kPage))
                throw std::runtime_error("shared cache overlaps commpage");
            auto data = idroid::commpage::page(address == kCommpage, maxMapped,
                                                bool(image.auth), memory.hasThreadPointer());
            if (address == kCommpage) sysctls.configure(data, bool(image.auth));
            reserve(address, kPage, 1, data, false);
        }
        for (auto s : image.segments) {
            if (cache && cache->overlaps(s.base, round_up(s.size)))
                throw std::runtime_error("image overlaps dyld shared region");
            auto maximum = (s.protection & 4) ? s.protection : (s.maximum & 3);
            reserve(s.base, round_up(s.size), s.protection, file.subspan(s.offset, s.bytes), false, maximum);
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
            auto add = [&](const char* key, std::initializer_list<uint64_t> values) {
                std::string item(key);
                char separator = '=';
                for (auto value : values) {
                    char hex[24];
                    std::snprintf(hex, sizeof hex, "%c0x%llx", separator, (unsigned long long)value);
                    item += hex;
                    separator = ',';
                }
                pointers.push_back(push(item.c_str(), item.size() + 1));
            };
            auto addFile = [&](const char* key, const std::filesystem::path& filePath) {
                if (filePath.empty()) return;
                auto info = Files::identity(filePath);
                add(key, {uint32_t(info.VolumeSerialNumber), field<uint64_t>(info.FileId.Identifier)});
            };
            uint64_t entropy[4];
            if (!randomBytes(entropy, sizeof entropy)) throw std::runtime_error("cannot initialize guest entropy");
            add("main_stack", {guest_hi(), image.stack, bottom, 0});
            add("ptr_munge", {entropy[0]});
            add("stack_guard", {entropy[1] & ~uint64_t(255)});
            add("malloc_entropy", {entropy[2], entropy[3]});
            add("th_port", {ports.threadSelf()});
            addFile("executable_file", paths.executable);
            addFile("dyld_file", paths.interpreter);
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
        if (number == -M__kernelrpc_mach_vm_allocate_trap) return {machAllocate(a, false)};
        if (number == -M__kernelrpc_mach_vm_map_trap) return {machAllocate(a, true)};
        if (number == -M__kernelrpc_mach_vm_deallocate_trap) return {machChange(a, true)};
        if (number == -M__kernelrpc_mach_vm_protect_trap) return {machChange(a, false)};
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
        case B_pread: case B_pread_nocancel: return transfer(a[0], a[1], a[2], false, &a[3]);
        case B_stat64: case B_lstat64: return statFile(a[0], a[1], true);
        case B_fstat64: return statFile(a[0], a[1], false);
        case B_write: case B_write_nocancel: return transfer(a[0], a[1], a[2], true);
        case B_close: case B_close_nocancel: return files.close(a[0]);
        case B_lseek: return files.seek(a[0], int64_t(a[1]), a[2]);
        case B_getpid: return {Ports::selfPid};
        case B_sysctl: case B_sysctlbyname: return sysctls.query(*this, a, number == B_sysctlbyname);
        case B_getentropy: {
            std::array<uint8_t, 256> bytes;
            if (a[1] > bytes.size()) return {EINVAL_, true};
            if (!a[1]) return {0};
            if (!randomBytes(bytes.data(), ULONG(a[1]))) return {EIO_, true};
            return copyOut(a[0], bytes.data(), a[1]) ? Result{0} : Result{EFAULT_, true};
        }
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
