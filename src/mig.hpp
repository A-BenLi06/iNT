// SPDX-License-Identifier: GPL-3.0-or-later
// Simple inline MIG replies adapted from iDroid kernel/mig.cpp, 2026-12-16.
#pragma once
#include "image.hpp"
#include "kernel/gen/mig_names.inc"
#include "kernel/ipc_types.h"
#include <array>

namespace iuwp {
class KernelMessages {
    static constexpr int32_t badId = -303, badArguments = -304, invalidArgument = 4;

    static std::vector<uint8_t> response(const idroid::ipc::MsgArgs& m, int32_t kr,
                                         std::span<const uint32_t> payload = {}) {
        // Delivered send-once reply, NDR for little-endian ARM64, return code.
        uint32_t size = 36 + uint32_t(payload.size_bytes());
        uint32_t header[] = {18u << 8, size, 0, m.local, 0, m.id + 100, 0, 1, uint32_t(kr)};
        std::vector<uint8_t> bytes(size);
        std::memcpy(bytes.data(), header, sizeof header);
        if (!payload.empty()) std::memcpy(bytes.data() + sizeof header, payload.data(), payload.size_bytes());
        return bytes;
    }

public:
    Image::Code allImages{};
    bool arm64e = false;

    std::vector<uint8_t> reply(const idroid::ipc::MsgArgs& m, Bytes request) const {
        using namespace idroid::ipc;
        using namespace idroid::gen;
        if (m.id == MIG_host_page_size && m.remote == kHostName) {
            uint32_t size[] = {uint32_t(kPage), 0};
            return response(m, 0, size);
        }
        if (m.id != MIG_task_info_from_user && m.id != MIG_host_info) return response(m, badId);
        if (request.size() != 40 || request[28] != 1) return response(m, badArguments);
        auto flavor = field<uint32_t>(request.data() + 32);
        auto capacity = field<uint32_t>(request.data() + 36);
        if (m.id == MIG_task_info_from_user && m.remote == kTaskName && flavor == 17) {
            // TASK_DYLD_INFO predates the 64-bit format field. The capacity
            // determines which of the two layouts the caller expects.
            if (capacity < 4) return response(m, invalidArgument);
            uint32_t count = std::min(capacity, 5u);
            uint32_t info[] = {count, uint32_t(allImages.base), uint32_t(allImages.base >> 32),
                               uint32_t(allImages.size), uint32_t(allImages.size >> 32), 1};
            return response(m, 0, std::span(info).first(1 + count));
        }
        if (m.id == MIG_host_info && m.remote == kHostName && flavor == 1) {
            // HOST_BASIC_INFO reflects the same virtual CPU and budget as commpage.
            auto count = std::min(capacity, 12u);
            uint32_t info[] = {count, 1, 1, uint32_t(maxMapped), idroid::macho::kCpuTypeArm64,
                               arm64e ? ioswine::CPU_SUBTYPE_ARM64E : ioswine::CPU_SUBTYPE_ARM64_ALL,
                               0, 1, 1, 1, 1, uint32_t(maxMapped), uint32_t(maxMapped >> 32)};
            return response(m, 0, std::span(info).first(1 + count));
        }
        return response(m, invalidArgument);
    }
};
} // namespace iuwp
