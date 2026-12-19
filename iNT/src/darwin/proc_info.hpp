#pragma once
#include <array>
#include <cstdint>

namespace iuwp {
// Native-width fields in Darwin's ARM64 proc_info ABI.
struct ProcCredentials {
    uint32_t uid, gid, realUid, realGid, savedUid, savedGid;
};

struct ProcShortInfo {
    uint32_t pid, parentPid, group, status;
    std::array<char, 16> command;
    uint32_t flags;
    ProcCredentials credentials;
    uint32_t reserved = 0;
};
static_assert(sizeof(ProcShortInfo) == 64);

struct ProcBsdInfo {
    uint32_t flags, status, waitStatus, pid, parentPid;
    ProcCredentials credentials;
    uint32_t reserved;
    std::array<char, 16> command;
    std::array<char, 32> name;
    uint32_t fileCapacity, group, jobCount, ttyDevice, ttyGroup;
    int32_t nice;
    uint64_t startSeconds, startMicros;
};
static_assert(sizeof(ProcBsdInfo) == 136);

struct ProcUniqueInfo {
    std::array<uint8_t, 16> uuid{};
    uint64_t unique = 0, parent = 0;
    int32_t version = 1, parentVersion = 0;
    uint64_t reserved[2]{};
};
static_assert(sizeof(ProcUniqueInfo) == 56);

struct ProcBsdWithUniqueInfo {
    ProcBsdInfo bsd;
    ProcUniqueInfo unique;
};
static_assert(sizeof(ProcBsdWithUniqueInfo) == 192);

namespace proc_dirty {
inline constexpr uint32_t tracked = 1, dirty = 4;
}

// XNU bsd/sys/kern_memorystatus.h, the original priority-list entry.
struct MemoryStatusPriority {
    static constexpr int32_t defaultPriority = 180, internalPriority = 999;
    uint32_t pid;
    int32_t priority;
    uint64_t userData = 0;
    int32_t limitMiB = -1; // This boot session has no physical-footprint limit.
    uint32_t state = 0;

    void observe(uint32_t activity, bool suspended) {
        constexpr uint32_t suspendedFlag = 0x01, trackedFlag = 0x08, dirtyFlag = 0x20, activeFlag = 0x80;
        const bool tracked = activity & proc_dirty::tracked, dirty = activity & proc_dirty::dirty;
        state = (suspended ? suspendedFlag : 0) | (tracked ? trackedFlag : 0) | (dirty ? dirtyFlag : 0);
        if (tracked ? dirty : priority > 0) state |= activeFlag;
    }
};
static_assert(sizeof(MemoryStatusPriority) == 24);
}
