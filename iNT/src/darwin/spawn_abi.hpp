// Darwin 64-bit spawn encodings from XNU spawn_internal.h and spawn.h.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

namespace iuwp::spawn_abi {
struct Block {
    uint64_t size = 0, pointer = 0;
    bool valid() const { return bool(size) == bool(pointer); }
};
struct Descriptor {
    Block attributes, actions;
    static constexpr size_t extensionCount = 7, credentialsIndex = 4;
    std::array<Block, extensionCount> extensions;
};
static_assert(sizeof(Descriptor) == 144);
struct Coalition {
    uint64_t id;
    uint32_t role, reserved;
    uint64_t padding;
};
static_assert(sizeof(Coalition) == 24);
// XNU bsd/sys/spawn_internal.h with NGROUPS=16 and MAXLOGNAME=255.
struct PosixCredentials {
    uint32_t flags, uid, gid, groupCount;
    std::array<uint32_t, 16> groups;
    uint32_t membershipUid;
    std::array<char, 256> login;
};
static_assert(sizeof(PosixCredentials) == 340);
// KAUTH_UID_NONE from XNU bsd/sys/kauth.h disables external group lookup.
constexpr uint32_t noMembershipUid = UINT32_MAX - 100u;
enum CredentialFlag : uint32_t {
    credentialUid = 0x10000, credentialGid = 0x20000,
    credentialGroups = 0x40000, credentialLogin = 0x80000,
};
constexpr uint16_t jetsamSet = 0x8000, useEffectivePriority = 1;

enum Flag : uint16_t {
    resetIds = 0x1, setGroup = 0x2, setSignalDefault = 0x4, setSignalMask = 0x8,
    setExec = 0x40, startSuspended = 0x80, nanoAllocator = 0x200, setSession = 0x400, closeUnlisted = 0x4000,
};
struct Attributes {
    uint16_t flags, padding;
    uint32_t signalDefault, signalMask;
    int32_t group;
};
static_assert(sizeof(Attributes) == 16);
// Public XNU xnu-12377.1.9 has seven pointer fields after 192 bytes.
// The original iOS 27.3 libsystem_kernel allocates 256 bytes, publishes that
// size in posix_spawn, and reads those pointers at offsets 0xc8 through 0xf8.
inline constexpr size_t xnuAttributeBytes = 248, ios27AttributeBytes = 256;
inline constexpr size_t portSpaceHardLimitOffset = 0x88;
inline bool supportedAttributeLayout(uint64_t bytes) {
    return bytes == xnuAttributeBytes || bytes == ios27AttributeBytes;
}

// XNU osfmk/kern/cs_blobs.h.
constexpr uint8_t systemServiceLaunch = 1;
// XNU bsd/sys/spawn.h and bsd/kern/kern_exit.c.
constexpr uint32_t panicOnCrash = 0x1, panicOnNonzeroExit = 0x2;
constexpr uint32_t appDefault = 0x100, daemonInteractive = 0x400, daemonAdaptive = 0x600;
// XNU bsd/sys/resource_private.h.
constexpr uint32_t darwinRole = 6, uiFocal = 1;

struct Policy {
    uint32_t processType = 0, crashBehavior = 0, taskSecurity = 0;
    uint8_t launchType = 0;
    bool replace = false;

    bool systemService() const { return launchType == systemServiceLaunch; }

    const char* unsupportedBehavior() const {
        if (crashBehavior & ~(panicOnCrash | panicOnNonzeroExit)) return "crash-policy";
        // Interactive early boot helpers execute synchronously with launchd.
        // Mach importance propagation across services is still unsupported.
        if (processType == appDefault || (systemService() &&
            (processType == daemonInteractive || processType == daemonAdaptive))) return nullptr;
        if (processType) return "process-type";
        return nullptr;
    }
};

inline Policy readPolicy(std::span<const uint8_t> data) {
    const auto load32 = [&](size_t offset) {
        uint32_t value;
        std::memcpy(&value, data.data() + offset, sizeof value);
        return value;
    };
    const auto security = data.size() == ios27AttributeBytes ? load32(0xac) :
        uint32_t(data[0xaa]) | (uint32_t(data[0xab]) << 8);
    // Field offsets confirmed by the matching original libSystem setters.
    return {load32(0x24), load32(0x94), security, data[0xa8]};
}

// Validate the unsupported fields separately. XNU's initializer sets the
// legacy coalition ID to one, and uses -1 for the jetsam defaults and
// CPU_SUBTYPE_ANY. Alignment padding is not initialized by libSystem.
inline bool defaultExtensions(std::span<uint8_t> data, const Policy& policy) {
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
    // LibSystem leaves these alignment bytes uninitialized. Require byte
    // 106 to be neutral in both layouts, since newer XNU uses it for TECS.
    for (size_t offset : {107u, 156u, 157u, 158u, 159u, 169u}) data[offset] = 0;
    if (data.size() == ios27AttributeBytes) {
        // Launch type at 0xa8 and use-sanitizers at 0xb0 are one byte;
        // their following 32-bit fields start at 0xac and 0xb4.
        for (size_t offset : {170u, 171u, 177u, 178u, 179u}) data[offset] = 0;
    }
    // These fields are checked separately before the child is created.
    if (policy.systemService()) data[0xa8] = 0;
    std::ranges::fill(data.subspan(0x24, 4), 0);
    std::ranges::fill(data.subspan(0x94, 4), 0);
    // Extension pointers and additional scalar fields must be inactive.
    return std::ranges::all_of(data.subspan(sizeof(Attributes)), [](uint8_t byte) { return byte == 0; });
}

struct ActionHeader { int32_t capacity, count; };
struct PortAction {
    uint32_t type, mask, name, behavior, flavor, which;
};
static_assert(sizeof(PortAction) == 24);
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
