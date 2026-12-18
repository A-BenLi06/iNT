// Darwin 64-bit spawn encodings from XNU spawn_internal.h and spawn.h.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace iuwp::spawn_abi {
struct Block {
    uint64_t size = 0, pointer = 0;
    bool valid() const { return bool(size) == bool(pointer); }
};
struct Descriptor {
    Block attributes, actions;
    std::array<Block, 7> extensions;
};
static_assert(sizeof(Descriptor) == 144);

enum Flag : uint16_t {
    resetIds = 0x1, setGroup = 0x2, setSignalDefault = 0x4, setSignalMask = 0x8,
    startSuspended = 0x80, setSession = 0x400, closeUnlisted = 0x4000,
};
struct Attributes {
    uint16_t flags, padding;
    uint32_t signalDefault, signalMask;
    int32_t group;
};
static_assert(sizeof(Attributes) == 16);
inline constexpr size_t attributeBytes = 248;
inline constexpr size_t scalarAttributeBytes = 192;

// Validate the unsupported fields separately. XNU's initializer sets the
// legacy coalition ID to one, and uses -1 for the jetsam defaults and
// CPU_SUBTYPE_ANY. Alignment padding is not initialized by libSystem.
inline bool defaultExtensions(std::array<uint8_t, scalarAttributeBytes> data) {
    const auto harmless = [&](size_t offset, size_t length, uint8_t sentinel) {
        auto field = std::span(data).subspan(offset, length);
        if (!std::ranges::all_of(field, [](uint8_t byte) { return byte == 0; }) &&
            (field.front() != sentinel || !std::ranges::all_of(field.subspan(1), [&](uint8_t byte) {
                return byte == (sentinel == 1 ? 0 : sentinel);
            }))) return false;
        std::ranges::fill(field, 0);
        return true;
    };
    // Old coalition selector, jetsam priority/limits and four CPU subtype defaults.
    if (!harmless(56, 8, 1)) return false;
    for (size_t offset : {68u, 72u, 76u, 112u, 116u, 120u, 124u})
        if (!harmless(offset, 4, 0xff)) return false;
    // Ignore uninitialized ABI padding only.
    for (size_t offset : {106u, 107u, 156u, 157u, 158u, 159u, 169u}) data[offset] = 0;
    return std::ranges::all_of(std::span(data).subspan(sizeof(Attributes)),
                               [](uint8_t byte) { return byte == 0; });
}

struct ActionHeader { int32_t capacity, count; };
enum Action : int32_t { openFile, closeFile, duplicateFile, inheritFile };
struct FileAction {
    int32_t kind, fd;
    union {
        int32_t destination;
        struct {
            uint32_t flags;
            uint16_t mode;
            char path[1024];
        } open;
    } argument;
};
static_assert(sizeof(FileAction) == 1040);
}
