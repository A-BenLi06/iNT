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
}
