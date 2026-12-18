// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "kernel/ipc_types.h"
#include <array>
#include <cstdint>
#include <map>
#include <optional>

extern "C" {
void* phase3_open();
void phase3_close(void*);
uint32_t phase3_control(void*, uint32_t, uint32_t);
uint32_t phase3_message(void*, uint32_t, uint64_t, uint32_t, void*);
}

namespace iuwp {
class Phase3 {
    void* task = nullptr;
    // Reserve aliases with Ports::newName, never put WSM task names in local headers.
    std::map<uint32_t, uint32_t> names;
    uint32_t expose(uint32_t raw, auto reserve) {
        if (!raw) return 0;
        for (auto [alias, name] : names) if (name == raw) return alias;
        if (names.size() >= 4096) return 0;
        auto alias = reserve();
        if (alias) names.emplace(alias, raw);
        return alias;
    }
public:
    Phase3() = default;
    Phase3(const Phase3&) = delete;
    ~Phase3() { if (task) phase3_close(task); }

    uint32_t control(const auto& a, auto reserve) {
        if (a[0] < 1 || a[0] > 3 || a[1] > UINT32_MAX) return 4;
        if (a[0] == 2) {
            auto it = names.find(a[1]);
            return it == names.end() ? 4 : phase3_control(task, 2, it->second);
        }
        if (!task) task = phase3_open();
        if (!task) return 0;
        return expose(phase3_control(task, a[0], 0), reserve);
    }

    std::optional<uint32_t> message(auto& guest, const idroid::ipc::MsgArgs& m,
                                     uint32_t timeout, auto reserve) {
        using namespace idroid::ipc;
        const bool send = m.options & 1, receive = m.options & 2;
        const bool sharedSend = send && names.contains(m.remote);
        const bool sharedReceive = receive && names.contains(m.rcv_name);
        if (!sharedSend && !sharedReceive) return std::nullopt;
        // Reject mixed calls before sending. No vector, voucher or OOL support.
        if (send != sharedSend || receive != sharedReceive) return MACH_SEND_INVALID_RIGHT;
        if (m.options & (1ull << 32)) return 0x10000013;
        std::array<uint32_t, 9> data{};
        if (send) {
            if (m.send_size != 28 || m.voucher || (m.bits != 0x1513 && m.bits != 18))
                return MACH_SEND_INVALID_HEADER;
            if (m.bits == 0x1513 ? !names.contains(m.local) : m.local != 0)
                return MACH_SEND_INVALID_RIGHT;
            // Packed mach_msg2 takes the header from registers, not from the buffer.
            data = {m.bits, 28, names.at(m.remote), m.local ? names.at(m.local) : 0, 0, m.id};
            if (m.buf > UINT64_MAX - 24 || !guest.copyIn(m.buf + 24, &data[6], 4))
                return MACH_SEND_INVALID_DATA;
            auto result = phase3_message(task, 0, m.options & ~2ull, timeout, data.data());
            if (result) return result;
            if (m.bits == 18) names.erase(m.remote);
        }
        if (!receive) return 0;
        if (!names.contains(m.rcv_name)) return MACH_RCV_INVALID_NAME;
        if (m.rcv_size < sizeof data) return MACH_RCV_TOO_LARGE;
        if (!guest.accessible(m.buf, sizeof data, 2)) return 0x10004008;
        auto result = phase3_message(task, names.at(m.rcv_name), m.options & ~1ull, timeout, data.data());
        if (result) return result;
        if (data[3] != names.at(m.rcv_name)) return MACH_RCV_INVALID_NAME;
        data[3] = m.rcv_name;
        if (data[2] && !(data[2] = expose(data[2], reserve))) return 0x10004008;
        return guest.copyOut(m.buf, data.data(), sizeof data) ? 0 : 0x10004008;
    }
};
} // namespace iuwp
