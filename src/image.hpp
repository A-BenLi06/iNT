#pragma once
#include "kernel/macho.h"
#include "kernel/vm.h"
#include <algorithm>
#include <cstring>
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
    uint32_t protection;
};

struct Image {
    struct Code { uint64_t base, size; };
    std::vector<Code> instructions;
    std::vector<Segment> segments;
    std::string interpreter;
    uint64_t header = 0;
    bool viaDyld = false;
    uint64_t entry = 0;
    uint64_t stack = 1 << 20;
};

template<class T>
T field(const uint8_t* p) {
    T value;
    std::memcpy(&value, p, sizeof value);
    return value;
}

enum class LoadMode { direct, dynamic, linker };

inline Image parse(Bytes file, LoadMode mode = LoadMode::direct, uint64_t slide = 0) {
    using namespace idroid::macho;
    constexpr uint32_t execute = 2, dyLinker = 7, segment64 = 0x19, mainCommand = 0x80000028;
    constexpr uint32_t unixThread = 5, loadDylinker = 0xe;
    const bool linker = mode == LoadMode::linker;
    constexpr uint32_t encryption64 = 0x2c, dyldInfo = 0x22, chainedFixups = 0x80000034;
    if (file.size() < kHeaderSize) throw std::runtime_error("truncated Mach-O");
    auto h = parse_header(file.data());
    if (h.magic != kMagic64 || h.cputype != kCpuTypeArm64 || h.filetype != (linker ? dyLinker : execute) ||
        (h.cpusubtype & 0xffffff) > (mode == LoadMode::direct ? 1u : 2u))
        throw std::runtime_error(linker ? "expected ARM64 MH_DYLINKER" : "expected a thin ARM64 MH_EXECUTE");
    if (!commands_in_file(h.sizeofcmds, file.size()))
        throw std::runtime_error("truncated command table");

    Image result;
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
        if (type == segment64) {
            if (size < 72 || field<uint32_t>(p + 64) != (size - 72) / 80 || (size - 72) % 80)
                throw std::runtime_error("invalid segment command");
            Segment s{field<uint64_t>(p + 24), field<uint64_t>(p + 32),
                      field<uint64_t>(p + 40), field<uint64_t>(p + 48), field<uint32_t>(p + 60)};
            if (!linker && !s.base && !s.bytes && !s.protection && s.size <= kGuestLo) continue;
            if (s.base > UINT64_MAX - slide) throw std::runtime_error("segment slide overflow");
            s.base += slide;
            if (s.base < kGuestLo || s.base % kPage || s.base >= guest_hi() ||
                !s.size || s.size > guest_hi() - s.base || s.bytes > s.size ||
                s.offset > file.size() || s.bytes > file.size() - s.offset ||
                s.protection > 7 || (s.protection & 6) == 6 ||
                (s.protection & ~field<uint32_t>(p + 56)))
                throw std::runtime_error("invalid segment range or protection");
            mapped += round_up(s.size);
            if (mapped > maxMapped) throw std::runtime_error("image exceeds memory budget");
            for (uint32_t off = 72; off < size; off += 80) {
                const auto* section = p + off;
                constexpr unsigned instructionFlags = 0x80000000u | 0x400;
                if (!(field<uint32_t>(section + 64) & instructionFlags)) continue;
                auto base = field<uint64_t>(section + 32) + slide;
                auto length = field<uint64_t>(section + 40);
                if (!(s.protection & 4) || base % 4 || base < s.base ||
                    base - s.base > s.bytes || length > s.bytes - (base - s.base))
                    throw std::runtime_error("invalid instruction section");
                result.instructions.push_back({base, length});
            }
            result.segments.push_back(s);
        } else if (type == loadDylinker) {
            if (linker || !result.interpreter.empty() || size < 16)
                throw std::runtime_error("invalid LC_LOAD_DYLINKER");
            auto start = field<uint32_t>(p + 8);
            if (start < 12 || start >= size || !p[start] || !std::memchr(p + start, 0, size - start))
                throw std::runtime_error("invalid interpreter name");
            result.interpreter = reinterpret_cast<const char*>(p + start);
        } else if (type == unixThread && linker) {
            if (foundMain || size < 288 || field<uint32_t>(p + 8) != 6 ||
                field<uint32_t>(p + 12) != 68) throw std::runtime_error("invalid ARM_THREAD_STATE64");
            foundMain = true;
            auto pc = field<uint64_t>(p + 16 + 32 * 8);
            if (pc > UINT64_MAX - slide) throw std::runtime_error("entry slide overflow");
            entryOffset = pc + slide;
        } else if (type == mainCommand && !linker) {
            if (size != 24 || foundMain) throw std::runtime_error("invalid LC_MAIN");
            foundMain = true;
            entryOffset = field<uint64_t>(p + 8);
            if (auto stack = field<uint64_t>(p + 16)) {
                if (stack > 64ull << 20) throw std::runtime_error("stack exceeds memory budget");
                result.stack = round_up(stack);
            }
        } else if (type == encryption64 && (size < 24 || field<uint32_t>(p + 16))) {
            throw std::runtime_error("invalid or encrypted image");
        } else if ((type & 0x7fffffff) == dyldInfo) {
            if (size < 48) throw std::runtime_error("truncated dyld info");
            if (mode == LoadMode::direct)
                for (int offset : {12, 20, 28, 36})
                    if (field<uint32_t>(p + offset)) throw std::runtime_error("dyld required");
        } else if (type == chainedFixups) {
            if (size < 16) throw std::runtime_error("truncated chained fixups");
            if (mode == LoadMode::direct && field<uint32_t>(p + 12))
                throw std::runtime_error("dyld chained fixups required");
        }
    }
    if (pos != h.sizeofcmds || !foundMain || entryOffset % 4 ||
        entryOffset < uint64_t(kHeaderSize) + h.sizeofcmds)
        throw std::runtime_error("invalid command count or entry");
    std::sort(result.segments.begin(), result.segments.end(),
              [](auto a, auto b) { return a.base < b.base; });
    uint64_t end = 0;
    for (auto s : result.segments) {
        if (s.base < end) throw std::runtime_error("overlapping segments");
        end = s.base + round_up(s.size);
        if (!s.offset && s.bytes >= kHeaderSize + uint64_t(h.sizeofcmds) && (s.protection & 1)) {
            if (result.header) throw std::runtime_error("ambiguous Mach-O header");
            result.header = s.base;
        }
        auto origin = linker ? s.base : s.offset;
        if ((s.protection & 4) && entryOffset >= origin && s.bytes >= 4 &&
            entryOffset - origin <= s.bytes - 4) {
            if (result.entry) throw std::runtime_error("ambiguous entry");
            result.entry = s.base + (entryOffset - origin);
        }
    }
    if (!result.entry) throw std::runtime_error("entry outside executable segment");
    if (!result.header || (linker && result.entry < result.header + kHeaderSize + h.sizeofcmds))
        throw std::runtime_error("missing Mach-O header or invalid linker entry");
    return result;
}

inline void loadInterpreter(Image& exe, std::vector<uint8_t>& file, Bytes interpreter) {
    if (exe.interpreter.empty()) throw std::runtime_error("no LC_LOAD_DYLINKER");
    auto last = exe.segments.back();
    auto slide = last.base + round_up(last.size) + kPage;
    auto dyld = parse(interpreter, LoadMode::linker, slide);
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
