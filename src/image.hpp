#pragma once
#include "kernel/macho.h"
#include "kernel/vm.h"
#include "../third_party/ioswine/slice.hpp"
#include "../third_party/x86sim/macho.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace iuwp {
using namespace idroid::vm;
using Bytes = std::span<const uint8_t>;
constexpr uint64_t maxMapped = 256ull << 20;

struct Segment {
    uint64_t base, size, offset, bytes;
    uint32_t protection, maximum;
};

class SharedCache;
struct PointerAuth {
    virtual ~PointerAuth() = default;
    virtual uint64_t sign(uint64_t value, unsigned key, uint64_t modifier) = 0;
    virtual uint64_t authenticate(uint64_t value, unsigned key, uint64_t modifier) = 0;
};
std::shared_ptr<PointerAuth> makeAuth(bool arm64eABI = true);

struct Image {
    std::shared_ptr<SharedCache> cache;
    std::shared_ptr<PointerAuth> auth;
    bool arm64e = false;
    bool hasCodeSignature = false;
    bool interpreterArm64e = false;
    struct Code { uint64_t base, size; };
    Code allImages{};
    struct InitSection { uint64_t offset, length; bool relative; uint64_t address; };
    std::vector<Code> instructions;
    std::vector<InitSection> initSections;
    std::vector<uint64_t> initializers;
    std::vector<std::string> rpaths;
    std::vector<Segment> segments;
    std::vector<Segment> byOrdinal;
    std::vector<std::string> dependencies;
    std::vector<size_t> reexports;
    Segment linkedit{};
    ioswine::dyld_info_command info{};
    a64::linkedit_data_command chains{};
    std::string interpreter;
    std::array<uint8_t, 16> uuid{};
    uint64_t header = 0;
    bool viaDyld = false;
    bool trace = false;
    uint64_t entry = 0;
    uint64_t stack = 1 << 20;
};

template<class T>
T field(const uint8_t* p) {
    T value;
    std::memcpy(&value, p, sizeof value);
    return value;
}

enum class LoadMode { direct, dynamic, linker, embedded, library, cached };

inline Image parse(Bytes file, LoadMode mode = LoadMode::direct, uint64_t slide = 0,
                   uint64_t cacheHeader = 0) {
    using namespace idroid::macho;
    constexpr uint32_t loadDylinker = 0xe;
    const bool linker = mode == LoadMode::linker;
    const bool cached = mode == LoadMode::cached;
    const bool library = mode == LoadMode::library || cached;
    const auto filetype = linker ? a64::MH_DYLINKER : library ? a64::MH_DYLIB : a64::MH_EXECUTE;
    constexpr uint32_t encryption64 = 0x2c, dyldInfo = 0x22, chainedFixups = 0x80000034;
    if (file.size() < kHeaderSize) throw std::runtime_error("truncated Mach-O");
    auto h = parse_header(file.data());
    if (h.magic != kMagic64 || h.cputype != kCpuTypeArm64 || h.filetype != filetype ||
        (h.cpusubtype & ioswine::CPU_SUBTYPE_MASK) > ioswine::CPU_SUBTYPE_ARM64E)
        throw std::runtime_error(linker ? "expected ARM64 MH_DYLINKER" : library ?
                                 "expected ARM64 MH_DYLIB" : "expected a thin ARM64 MH_EXECUTE");
    if (!commands_in_file(h.sizeofcmds, file.size()))
        throw std::runtime_error("truncated command table");

    Image result;
    result.arm64e = (h.cpusubtype & ioswine::CPU_SUBTYPE_MASK) == ioswine::CPU_SUBTYPE_ARM64E;
    const auto* commands = file.data() + kHeaderSize;
    uint32_t pos = 0;
    uint64_t entryOffset = 0, mapped = 0;
    bool foundMain = false;
    for (uint32_t i = 0; i < h.ncmds; ++i) {
        uint32_t type = 0;
        auto size = command_at(commands, h.sizeofcmds, pos, &type);
        if (!size || size % 8) throw std::runtime_error("invalid load command");
        auto p = commands + pos;
        pos += size;
        if (type == a64::LC_SEGMENT_64) {
            if (size < sizeof(a64::segment_command_64)) throw std::runtime_error("short segment");
            auto seg = field<a64::segment_command_64>(p);
            if (size != sizeof seg + uint64_t(seg.nsects) * sizeof(a64::section_64))
                throw std::runtime_error("invalid segment command");
            Segment s{seg.vmaddr, seg.vmsize, seg.fileoff, seg.filesize,
                      uint32_t(seg.initprot), uint32_t(seg.maxprot)};
            result.byOrdinal.emplace_back();
            if (!linker && !library && !s.base && !s.bytes && !s.protection && s.size <= kGuestLo) continue;
            if (s.base > UINT64_MAX - slide) throw std::runtime_error("segment slide overflow");
            s.base += slide;
            if (s.base < kGuestLo || (!cached && s.base % kPage) || s.base >= guest_hi() ||
                !s.size || s.size > guest_hi() - s.base || s.bytes > s.size ||
                (!cached && (s.offset > file.size() || s.bytes > file.size() - s.offset)) ||
                s.protection > 7 || (s.protection & 6) == 6 ||
                (s.protection & ~seg.maxprot))
                throw std::runtime_error("invalid segment range or protection");
            mapped += round_up(s.size);
            if (!cached && mapped > maxMapped) throw std::runtime_error("image exceeds memory budget");
            if (cached && !std::memcmp(seg.segname, "__LINKEDIT", 11)) result.linkedit = s;
            for (uint32_t off = sizeof seg; off < size; off += sizeof(a64::section_64)) {
                const auto section = field<a64::section_64>(p + off);
                if (linker && !std::memcmp(section.sectname, "__all_image_info", 16) &&
                    !std::memcmp(section.segname, seg.segname, 16) &&
                    (!std::memcmp(seg.segname, "__DATA", 7) || !std::memcmp(seg.segname, "__DATA_DIRTY", 13))) {
                    if (!section.size || section.addr < seg.vmaddr || section.size > s.size ||
                        section.addr - seg.vmaddr > s.size - section.size || result.allImages.size)
                        throw std::runtime_error("invalid dyld image info section");
                    result.allImages = {s.base + (section.addr - seg.vmaddr), section.size};
                }
                auto kind = section.flags & 255;
                if (kind == 0x16 || kind == 9) {
                    const uint64_t start = cached ? section.addr : section.offset;
                    const auto origin = cached ? s.base : s.offset;
                    if (start < origin || start - origin > s.bytes ||
                        section.size > s.bytes - (start - origin) ||
                        section.size % (kind == 9 ? 8 : 4))
                        throw std::runtime_error("invalid initializer section");
                    result.initSections.push_back({start, section.size, kind == 0x16,
                                                   s.base + (start - origin)});
                }
                if (!(section.flags & (a64::S_ATTR_PURE_INSTRUCTIONS | a64::S_ATTR_SOME_INSTRUCTIONS))) continue;
                auto base = section.addr + slide;
                auto length = section.size;
                if (!(s.protection & 4) || base % 4 || base < s.base ||
                    base - s.base > s.bytes || length > s.bytes - (base - s.base))
                    throw std::runtime_error("invalid instruction section");
                result.instructions.push_back({base, length});
            }
            result.byOrdinal.back() = s;
            result.segments.push_back(s);
        } else if (type == 0xc || type == 0x80000018 || type == 0x8000001f ||
                   type == 0x20 || type == 0x80000023) {
            if (size < sizeof(a64::dylib_command)) throw std::runtime_error("short dylib command");
            auto start = field<a64::dylib_command>(p).dylib.name_offset;
            if (start < sizeof(a64::dylib_command) || start >= size || !p[start] ||
                !std::memchr(p + start, 0, size - start))
                throw std::runtime_error("invalid dependency name");
            result.dependencies.emplace_back(reinterpret_cast<const char*>(p + start));
            if (type == 0x8000001f) result.reexports.push_back(result.dependencies.size());
        } else if (type == loadDylinker || type == 0x8000001c) {
            if ((type == loadDylinker && (linker || !result.interpreter.empty())) || size < 16)
                throw std::runtime_error("invalid interpreter or LC_RPATH");
            auto start = field<uint32_t>(p + 8);
            if (start < 12 || start >= size || !p[start] || !std::memchr(p + start, 0, size - start))
                throw std::runtime_error("invalid interpreter name");
            auto name = reinterpret_cast<const char*>(p + start);
            if (type == loadDylinker) result.interpreter = name;
            else result.rpaths.emplace_back(name);
        } else if (type == 0x1b) { // LC_UUID
            if (size != 24) throw std::runtime_error("invalid LC_UUID");
            std::memcpy(result.uuid.data(), p + 8, result.uuid.size());
        } else if (type == a64::LC_UNIXTHREAD && linker) {
            if (foundMain || size < 288 || field<uint32_t>(p + 8) != 6 ||
                field<uint32_t>(p + 12) != 68) throw std::runtime_error("invalid ARM_THREAD_STATE64");
            foundMain = true;
            auto pc = field<uint64_t>(p + 16 + 32 * 8);
            if (pc > UINT64_MAX - slide) throw std::runtime_error("entry slide overflow");
            entryOffset = pc + slide;
        } else if (type == a64::LC_MAIN && !linker && !library) {
            if (size != 24 || foundMain) throw std::runtime_error("invalid LC_MAIN");
            foundMain = true;
            entryOffset = field<uint64_t>(p + 8);
            if (auto stack = field<uint64_t>(p + 16)) {
                if (stack > 64ull << 20) throw std::runtime_error("stack exceeds memory budget");
                result.stack = round_up(stack);
            }
        } else if (type == 0x1d) { // LC_CODE_SIGNATURE
            result.hasCodeSignature = true;
        } else if (type == encryption64 || type == 0x21) {
            if (size < (type == encryption64 ? 24u : 20u) || field<uint32_t>(p + 16))
                throw std::runtime_error("invalid or encrypted image");
        } else if ((type & 0x7fffffff) == dyldInfo) {
            if (size < sizeof result.info) throw std::runtime_error("truncated dyld info");
            result.info = field<ioswine::dyld_info_command>(p);
            if (mode == LoadMode::direct)
                for (int offset : {12, 20, 28, 36})
                    if (field<uint32_t>(p + offset)) throw std::runtime_error("dyld required");
        } else if (type == chainedFixups) {
            if (size < 16) throw std::runtime_error("truncated chained fixups");
            result.chains = field<a64::linkedit_data_command>(p);
            if (mode == LoadMode::direct && result.chains.datasize)
                throw std::runtime_error("dyld chained fixups required");
        } else if (type == a64::LC_DYLD_EXPORTS_TRIE) {
            if (size < sizeof(a64::linkedit_data_command)) throw std::runtime_error("truncated exports");
            auto data = field<a64::linkedit_data_command>(p);
            result.info.export_off = data.dataoff;
            result.info.export_size = data.datasize;
        }
    }
    if (pos != h.sizeofcmds || (!library && (!foundMain || entryOffset % 4 ||
        entryOffset < uint64_t(kHeaderSize) + h.sizeofcmds)))
        throw std::runtime_error("invalid command count or entry");
    std::sort(result.segments.begin(), result.segments.end(),
              [](auto a, auto b) { return a.base < b.base; });
    uint64_t end = 0;
    for (auto s : result.segments) {
        if (s.base < end) throw std::runtime_error("overlapping segments");
        end = s.base + (cached ? s.size : round_up(s.size));
        if ((cached ? s.base == cacheHeader : !s.offset) &&
            s.bytes >= kHeaderSize + uint64_t(h.sizeofcmds) && (s.protection & 1)) {
            if (result.header) throw std::runtime_error("ambiguous Mach-O header");
            result.header = s.base;
        }
        auto origin = linker ? s.base : s.offset;
        if (!library && (s.protection & 4) && entryOffset >= origin && s.bytes >= 4 &&
            entryOffset - origin <= s.bytes - 4) {
            if (result.entry) throw std::runtime_error("ambiguous entry");
            result.entry = s.base + (entryOffset - origin);
        }
    }
    if (!library && !result.entry) throw std::runtime_error("entry outside executable segment");
    if (!result.header || (linker && result.entry < result.header + kHeaderSize + h.sizeofcmds))
        throw std::runtime_error("missing Mach-O header or invalid linker entry");
    return result;
}

inline void loadInterpreter(Image& exe, std::vector<uint8_t>& file, Bytes interpreter) {
    if (exe.interpreter.empty()) throw std::runtime_error("no LC_LOAD_DYLINKER");
    auto last = exe.segments.back();
    auto slide = last.base + round_up(last.size) + kPage;
    auto dyld = parse(interpreter, LoadMode::linker, slide);
    exe.interpreterArm64e = dyld.arm64e;
    exe.allImages = dyld.allImages;
    uint64_t total = exe.stack;
    for (auto& s : exe.segments) total += round_up(s.size);
    for (auto s : dyld.segments) {
        total += round_up(s.size);
        if (total > maxMapped || s.base + round_up(s.size) > guest_hi() - exe.stack)
            throw std::runtime_error("interpreter exceeds address space");
        s.offset += file.size();
        exe.segments.push_back(s);
    }
    file.insert(file.end(), interpreter.begin(), interpreter.end());
    exe.entry = dyld.entry;
    exe.viaDyld = true;
}
} // namespace iuwp
