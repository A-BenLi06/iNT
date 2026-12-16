#pragma once
#include "kernel/gen/trap_names.inc"
#include "kernel/ipc_types.h"
#include "mig.hpp"
#include <array>
#include <cstring>
#include <deque>
#include <map>
#include <vector>

namespace iuwp {
using Args = std::array<uint64_t, 8>;

class Ports {
    struct Port {
        uint32_t sends = 0;
        std::deque<std::vector<uint8_t>> queue;
    };
    struct Header {
        uint32_t bits, size, remote, local, voucher, id;
    };
    static_assert(sizeof(Header) == 24);
    std::map<uint32_t, Port> ports;
    std::map<uint32_t, uint32_t> kernelSends;
    uint32_t threadName = 0, restrictedName = 0;
    uint32_t next = 0x503;
    size_t queued = 0;
    enum : uint32_t {
        success = 0, invalidAddress = 1, invalidArgument = 4, shortage = 6,
        invalidName = 15, invalidRight = 17, unsupported = 46,
        moveSend = 17, copySend = 19, makeSend = 20
    };

    uint32_t newName() {
        if (ports.size() + kernelSends.size() >= 4096 || next > UINT32_MAX - 256) return 0;
        auto name = next;
        next += 256;
        return name;
    }

    uint32_t create() {
        auto name = newName();
        if (!name) return 0;
        ports.try_emplace(name);
        return name;
    }

    uint32_t copySendRight(uint32_t name) {
        if (!name) return 0;
        auto& refs = kernelSends[name];
        if (refs < 65535) ++refs;
        return name;
    }

    template<class Guest>
    uint32_t send(Guest& guest, const idroid::ipc::MsgArgs& m) {
        using namespace idroid::ipc;
        if (m.send_size < sizeof(Header) || m.send_size % 4 || m.send_size > 65536)
            return MACH_SEND_INVALID_DATA;
        if (kernelSends.contains(m.remote)) {
            constexpr uint32_t makeSendOnce = 21;
            if (m.voucher || m.bits != (copySend | (makeSendOnce << 8))) return MACH_SEND_INVALID_HEADER;
            auto reply = ports.find(m.local);
            if (reply == ports.end()) return MACH_SEND_INVALID_RIGHT;
            if (reply->second.queue.size() >= 5) return MACH_SEND_TIMED_OUT;
            std::vector<uint8_t> request(m.send_size);
            if (!guest.copyIn(m.buf, request.data(), request.size())) return MACH_SEND_INVALID_DATA;
            auto bytes = kernel.reply(m, request);
            if (queued + bytes.size() > (4u << 20)) return MACH_SEND_TIMED_OUT;
            queued += bytes.size();
            reply->second.queue.push_back(std::move(bytes));
            return success;
        }
        if (m.local || m.voucher || m.bits > 255) return MACH_SEND_INVALID_HEADER;
        auto it = ports.find(m.remote);
        if (it == ports.end()) return MACH_SEND_INVALID_DEST;
        auto& port = it->second;
        if (m.bits != makeSend && ((m.bits != copySend && m.bits != moveSend) || !port.sends))
            return MACH_SEND_INVALID_RIGHT;
        if (port.queue.size() >= 5 || queued + m.send_size > (4u << 20))
            return MACH_SEND_TIMED_OUT;
        std::vector<uint8_t> bytes(m.send_size);
        if (!guest.copyIn(m.buf, bytes.data(), bytes.size())) return MACH_SEND_INVALID_DATA;
        // Delivery swaps destination and reply fields. These inline messages have no reply.
        Header delivered{moveSend << 8, m.send_size, 0, m.remote, 0, m.id};
        std::memcpy(bytes.data(), &delivered, sizeof delivered);
        port.queue.push_back(std::move(bytes));
        queued += m.send_size;
        if (m.bits == moveSend) --port.sends;
        return success;
    }

    template<class Guest>
    uint32_t receive(Guest& guest, const idroid::ipc::MsgArgs& m) {
        using namespace idroid::ipc;
        auto it = ports.find(m.rcv_name);
        if (it == ports.end()) return MACH_RCV_INVALID_NAME;
        auto& q = it->second.queue;
        if (q.empty()) return MACH_RCV_TIMED_OUT;
        auto& bytes = q.front();
        constexpr uint32_t trailer[] = {0, 8};
        auto size = uint32_t(bytes.size());
        bool small = size + sizeof trailer > m.rcv_size;
        if (small && (m.options & 4)) { // MACH_RCV_LARGE keeps the message queued
            if (m.rcv_size >= 8 && !guest.copyOut(m.buf + 4, &size, sizeof size))
                return MACH_RCV_INVALID_DATA;
            return MACH_RCV_TOO_LARGE;
        }
        if (!small) {
            if (!guest.accessible(m.buf, size + sizeof trailer, 2)) return MACH_RCV_INVALID_DATA;
            guest.copyOut(m.buf, bytes.data(), size);
            guest.copyOut(m.buf + size, trailer, sizeof trailer);
        }
        queued -= size;
        q.pop_front();
        return small ? MACH_RCV_TOO_LARGE : MACH_MSG_SUCCESS;
    }

    template<class Guest>
    uint32_t message(Guest& guest, const Args& a, bool packed) {
        using namespace idroid::ipc;
        MsgArgs m{};
        m.buf = a[0];
        m.options = a[1];
        uint64_t receiveBuffer = 0;
        if (packed) {
            m.bits = uint32_t(a[2]);
            m.send_size = a[2] >> 32;
            m.remote = uint32_t(a[3]);
            m.local = a[3] >> 32;
            m.voucher = uint32_t(a[4]);
            m.id = a[4] >> 32;
            m.rcv_name = a[5] >> 32;
            m.rcv_size = uint32_t(a[6]);
            if (m.options & 0x100000000ull) {
                // mach_msg_vector_t. One inline message, optionally using a
                // different receive buffer. Auxiliary vectors are unsupported.
                if (((m.options & 1) && m.send_size != 1) ||
                    ((m.options & 2) && m.rcv_size != 1)) return unsupported;
                struct Vector { uint64_t data, receive; uint32_t sendSize, receiveSize; } v;
                if (!guest.copyIn(m.buf, &v, sizeof v)) return MACH_SEND_INVALID_DATA;
                m.buf = v.data;
                receiveBuffer = v.receive;
                m.send_size = v.sendSize;
                m.rcv_size = v.receiveSize;
            }
        } else {
            if (m.options & 1) {
                Header h;
                if (!guest.copyIn(m.buf, &h, sizeof h)) return MACH_SEND_INVALID_DATA;
                m.bits = h.bits;
                m.remote = h.remote;
                m.local = h.local;
                m.voucher = h.voucher;
                m.id = h.id;
            }
            m.send_size = uint32_t(a[2]);
            m.rcv_size = uint32_t(a[3]);
            m.rcv_name = uint32_t(a[4]);
        }
        if (m.options & 1)
            if (auto code = send(guest, m)) return code;
        if (receiveBuffer) m.buf = receiveBuffer;
        if (m.options & 2) return receive(guest, m);
        return success;
    }

public:
    static constexpr uint32_t selfPid = 1;
    KernelMessages kernel;
    uint32_t threadSelf() {
        if (!threadName) threadName = newName();
        return copySendRight(threadName);
    }
    static constexpr uint32_t MACH_RCV_INVALID_DATA = 0x10004008;
    template<class Guest>
    uint32_t trap(Guest& guest, int64_t number, const Args& a) {
        using namespace idroid::gen;
        using namespace idroid::ipc;
        switch (number) {
        case M_task_self_trap: return copySendRight(kTaskName);
        case M_host_self_trap: return copySendRight(kHostName);
        case M_thread_self_trap: return threadSelf();
        case M_task_name_for_pid: {
            if (!guest.accessible(a[2], sizeof(uint32_t), 2)) return invalidAddress;
            if (a[0] != kTaskName || !kernelSends.contains(kTaskName) || uint32_t(a[1]) != selfPid) {
                uint32_t empty = 0;
                guest.copyOut(a[2], &empty, sizeof empty);
                return 5; // KERN_FAILURE
            }
            if (!restrictedName) restrictedName = newName();
            auto name = copySendRight(restrictedName);
            if (!name) return shortage;
            guest.copyOut(a[2], &name, sizeof name);
            return success;
        }
        case M_pid_for_task:
            if ((a[0] != kTaskName && a[0] != restrictedName) || !kernelSends.contains(uint32_t(a[0])))
                return invalidArgument;
            return guest.copyOut(a[1], &selfPid, sizeof selfPid) ? success : invalidAddress;
        case M_task_dyld_process_info_notify_get_trap: {
            // This task has no external process observers.
            uint32_t count = 0;
            return guest.copyOut(a[1], &count, sizeof count) ? success : invalidAddress;
        }
        case M_thread_get_special_reply_port:
        case M_mach_reply_port: return create();
        case M_mach_msg_trap: case M_mach_msg2_trap:
            return message(guest, a, number == M_mach_msg2_trap);
        case M__kernelrpc_mach_port_allocate_trap: {
            if (a[0] != kTaskName || a[1] != 1) return invalidArgument;
            if (!guest.accessible(a[2], sizeof(uint32_t), 2)) return invalidAddress;
            auto name = create();
            if (!name) return shortage;
            guest.copyOut(a[2], &name, sizeof name);
            return success;
        }
        case M__kernelrpc_mach_port_insert_right_trap:
        case M__kernelrpc_mach_port_deallocate_trap:
        case M__kernelrpc_mach_port_mod_refs_trap:
        case M__kernelrpc_mach_port_type_trap: break;
        default: return unsupported;
        }
        if (a[0] != kTaskName) return invalidArgument;
        if (auto send = kernelSends.find(uint32_t(a[1])); send != kernelSends.end()) {
            if (number == M__kernelrpc_mach_port_type_trap) {
                uint32_t type = TYPE_SEND;
                return guest.copyOut(a[2], &type, sizeof type) ? success : invalidAddress;
            }
            if (number != M__kernelrpc_mach_port_deallocate_trap) return invalidRight;
            if (!--send->second) {
                if (send->first == threadName) threadName = 0;
                if (send->first == restrictedName) restrictedName = 0;
                kernelSends.erase(send);
            }
            return success;
        }
        auto it = ports.find(uint32_t(a[1]));
        if (it == ports.end()) return invalidName;
        auto& p = it->second;
        if (number == M__kernelrpc_mach_port_type_trap) {
            uint32_t type = TYPE_RECEIVE | (p.sends ? TYPE_SEND : 0u);
            return guest.copyOut(a[2], &type, sizeof type) ? success : invalidAddress;
        }
        if (number == M__kernelrpc_mach_port_insert_right_trap) {
            if (a[1] != a[2] || a[3] != makeSend) return invalidArgument;
            if (p.sends >= 65534) return shortage;
            ++p.sends;
        } else if (number == M__kernelrpc_mach_port_deallocate_trap) {
            if (!p.sends) return invalidRight;
            --p.sends;
        } else {
            if (a[2] != 1 || int32_t(a[3]) != -1 || p.sends) return unsupported;
            for (const auto& bytes : p.queue) queued -= bytes.size();
            ports.erase(it);
        }
        return success;
    }
};
} // namespace iuwp
