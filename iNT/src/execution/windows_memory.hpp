#pragma once
#include "../runtime/memory.hpp"
#include "../loader/image.hpp"
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <set>
#include <system_error>

namespace iuwp {
inline void winCheck(bool ok, const char* operation) {
    if (!ok) throw std::system_error(int(GetLastError()), std::system_category(), operation);
}

// The native backend is for trusted, freestanding ARM64 programs only. The
// address space belongs to this process. There is no guest/host isolation here.
class WindowsMemory : public Memory {
    uint64_t granularity;
    std::set<uint64_t> reservations;
    std::vector<Image::Code> instructions;

    template<class Operation>
    void forEachReservation(uint64_t base, uint64_t length, Operation op) {
        for (uint64_t p = base; p < base + length; ) {
            auto n = std::min(base + length - p, granularity - p % granularity);
            op(reinterpret_cast<void*>(p), n);
            p += n;
        }
    }

    static DWORD protection(unsigned prot) {
        switch (prot) {
        case 0: return PAGE_NOACCESS;
        case 1: return PAGE_READONLY;
        case 2: case 3: return PAGE_READWRITE;
        case 4: return PAGE_EXECUTE;
        case 5: return PAGE_EXECUTE_READ;
        default: throw std::runtime_error("unsupported native memory protection");
        }
    }

    bool codeAt(uint64_t pc) const {
        for (auto section : instructions)
            if (pc >= section.base && pc + 4 <= section.base + section.size) return true;
        return false;
    }

    void prepare(uint64_t base, uint64_t length) {
        // As in Megler's trap path, replace only recorded supervisor calls with
        // an undefined instruction. No Darwin SVC may enter the NT kernel.
        for (uint64_t pc = base; pc < base + length; pc += 4) {
            uint32_t inst;
            read(pc, &inst, sizeof inst);
            if ((inst & 0xffe0001fu) != 0xd4000001u) continue;
            if (inst != 0xd4001001 || !codeAt(pc))
                throw std::runtime_error("unsupported native SVC or ambiguous instruction data");
            traps.insert(pc);
            constexpr uint32_t udf = 0x80; // UDF #0x80
            write(pc, &udf, sizeof udf);
        }
    }

public:
    std::set<uint64_t> traps;
    uint64_t stackLow = 0, stackHigh = 0;

    explicit WindowsMemory(const Image& image) : instructions(image.instructions) {
        SYSTEM_INFO info;
        GetSystemInfo(&info);
        granularity = info.dwAllocationGranularity;
        if (kPage % info.dwPageSize || !codeAt(image.entry))
            throw std::runtime_error("unsupported page size or missing native code section");
    }
    WindowsMemory(const WindowsMemory&) = delete;
    WindowsMemory& operator=(const WindowsMemory&) = delete;
    ~WindowsMemory() override {
        for (auto base : reservations) VirtualFree(reinterpret_cast<void*>(base), 0, MEM_RELEASE);
    }

    bool onStack(uint64_t address, uint64_t size) const override {
        return stackHigh && address >= stackLow && address <= stackHigh && size <= stackHigh - address;
    }

    void map(uint64_t base, uint64_t length, unsigned prot, Bytes data) override {
        // NT reserves address space in larger units than it commits. Multiple
        // adjacent Mach-O segments can occupy one reservation.
        for (auto block = base - base % granularity; block < base + length; block += granularity) {
            if (reservations.contains(block)) continue;
            auto ptr = reinterpret_cast<void*>(block);
            winCheck(VirtualAlloc(ptr, granularity, MEM_RESERVE, PAGE_NOACCESS) == ptr, "reserve");
            reservations.insert(block);
        }
        auto ptr = reinterpret_cast<void*>(base);
        forEachReservation(base, length, [](void* address, uint64_t size) {
            winCheck(VirtualAlloc(address, size, MEM_COMMIT, PAGE_READWRITE) == address, "commit");
        });
        if (!data.empty()) write(base, data.data(), data.size());
        if (prot & 4) prepare(base, length);
        protect(base, length, prot);
        if (prot & 4) winCheck(FlushInstructionCache(GetCurrentProcess(), ptr, length), "flush code");
    }

    void unmap(uint64_t base, uint64_t length) override {
        forEachReservation(base, length, [](void* address, uint64_t size) {
            winCheck(VirtualFree(address, size, MEM_DECOMMIT), "decommit");
        });
    }
    void protect(uint64_t base, uint64_t length, unsigned prot) override {
        forEachReservation(base, length, [prot](void* address, uint64_t size) {
            DWORD old;
            winCheck(VirtualProtect(address, size, protection(prot), &old), "protect");
        });
    }
    void read(uint64_t base, void* data, size_t length) override {
        std::memcpy(data, reinterpret_cast<const void*>(base), length);
    }
    void write(uint64_t base, const void* data, size_t length) override {
        std::memcpy(reinterpret_cast<void*>(base), data, length);
    }
};
} // namespace iuwp
