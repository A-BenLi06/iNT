#pragma once
#include "kernel/gen/trap_names.inc"
#include "kernel/ipc_types.h"
#include "mig.hpp"
#include <array>
#include <cstring>
#include <cstdio>
#include <deque>
#include <map>
#include <vector>

namespace iuwp {
using Args = std::array<uint64_t, 8>;

class Ports {
    struct Envelope {
        std::vector<uint8_t> bytes, aux;
        uint32_t voucher = 0;
        bool local = false;
        bool bootstrap = false;
    };
    struct Vector { uint64_t data, receive; uint32_t sendSize, receiveSize; };
    static_assert(sizeof(Vector) == 24);
    static constexpr uint64_t vectorOption = 1ull << 32;
    struct Port {
        uint32_t sends = 0;
        uint32_t sequence = 0;
        uint32_t limit = 5;
        uint64_t context = 0;
        bool guarded = false;
        std::deque<Envelope> queue;
    };
    struct Header {
        uint32_t bits, size, remote, local, voucher, id;
    };
    static_assert(sizeof(Header) == 24);
    std::map<uint32_t, Port> ports;
    std::map<uint32_t, uint32_t> sendOnce;
    std::map<uint32_t, uint32_t> kernelSends;
    std::map<uint32_t, uint32_t> semaphores;
    uint32_t threadName = 0, restrictedName = 0;
    uint32_t next = KernelMessages::taskVoucher + 0x100;
    size_t queued = 0;
    uint64_t nextActivity = 1;
    enum : uint32_t {
        success = 0, invalidAddress = 1, invalidArgument = 4, shortage = 6,
        invalidName = 15, invalidRight = 17, unsupported = 46,
        moveSend = 17, copySend = 19, makeSend = 20
    };

    uint32_t newName() {
        if (ports.size() + kernelSends.size() + sendOnce.size() >= 4096 || next > UINT32_MAX - 256) return 0;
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

    void discard(const Envelope& envelope) {
        auto& bytes = envelope.bytes;
        // Drop a never-delivered semaphore when its reply port is destroyed.
        if (bytes.size() == 40 && (field<uint32_t>(bytes.data()) & 0x80000000u)) {
            auto name = field<uint32_t>(bytes.data() + 28);
            if (!kernelSends.contains(name)) semaphores.erase(name);
        }
        queued -= bytes.size() + envelope.aux.size();
    }

    template<class Guest>
    uint32_t send(Guest& guest, idroid::ipc::MsgArgs m, std::vector<uint8_t> aux) {
        using namespace idroid::ipc;
        if (m.send_size < sizeof(Header) || m.send_size % 4 || m.send_size > 65536)
            return MACH_SEND_INVALID_DATA;
        if (m.voucher) {
            if (m.voucher != KernelMessages::taskVoucher || !kernelSends.contains(m.voucher) ||
                ((m.bits >> 16) & 0xff) != copySend) return 0x10000005; // MACH_SEND_INVALID_VOUCHER
            m.bits &= ~0xff0000u;
        }
        if (kernelSends.contains(m.remote)) {
            constexpr uint32_t makeSendOnce = 21;
            uint32_t expected = copySend | (makeSendOnce << 8);
            if (m.id == idroid::gen::MIG_semaphore_destroy || m.id == idroid::gen::MIG_mach_vm_map)
                expected |= 0x80000000u;
            if (m.bits != expected) return MACH_SEND_INVALID_HEADER;
            auto reply = ports.find(m.local);
            if (reply == ports.end()) return MACH_SEND_INVALID_RIGHT;
            if (reply->second.queue.size() >= reply->second.limit) return MACH_SEND_TIMED_OUT;
            std::vector<uint8_t> request(m.send_size);
            if (!guest.copyIn(m.buf, request.data(), request.size())) return MACH_SEND_INVALID_DATA;
            if (queued + 88 > (4u << 20)) return MACH_SEND_TIMED_OUT;
            auto bytes = kernel.reply(m, request, [&](uint32_t count) {
                auto name = semaphores.size() < 4096 ? newName() : 0;
                if (name) semaphores.emplace(name, count);
                return name;
            }, [&](uint32_t name) {
                if (!kernelSends.contains(name) || !semaphores.erase(name)) return invalidArgument;
                kernelSends.erase(name);
                return success;
            }, [&](auto& addr, auto... args) {
                return guest.mapAnonymous(addr, args...);
            });
            if (trace && m.remote == KernelMessages::bootstrap && request.size() >= 24) {
                auto name = ioswine::xpc::lookupName(Bytes(request).subspan(24));
                if (name) std::fprintf(stderr, " lookup=%.*s", int(name->size()), name->data());
            }
            if (trace && request.size() >= 40 && m.remote != KernelMessages::bootstrap)
                std::fprintf(stderr, " mig=%u ndr=%u arg0=%u arg1=%u kr=%d", m.id,
                    unsigned(request[28]), field<uint32_t>(request.data() + 32),
                    field<uint32_t>(request.data() + 36), field<int32_t>(bytes.data() + 32));
            if (queued + bytes.size() > (4u << 20)) return MACH_SEND_TIMED_OUT;
            queued += bytes.size();
            reply->second.queue.push_back({std::move(bytes), {}, 0, false, m.remote == KernelMessages::bootstrap});
            return success;
        }
        constexpr uint32_t moveOnce = 18, makeOnce = 21;
        auto destination = m.bits & 255;
        auto reply = (m.bits >> 8) & 255;
        if ((m.bits & 0xffff0000) || (reply && reply != makeOnce) || bool(m.local) != bool(reply))
            return MACH_SEND_INVALID_HEADER;
        if (reply && !canReceive(m.local)) return MACH_SEND_INVALID_RIGHT;
        auto once = sendOnce.find(m.remote);
        if (destination == moveOnce && once == sendOnce.end()) return MACH_SEND_INVALID_RIGHT;
        auto remote = destination == moveOnce ? once->second : m.remote;
        auto it = ports.find(remote);
        if (it == ports.end()) return MACH_SEND_INVALID_DEST;
        auto& port = it->second;
        if (destination != moveOnce && destination != makeSend &&
            ((destination != copySend && destination != moveSend) || !port.sends))
            return MACH_SEND_INVALID_RIGHT;
        if (port.queue.size() >= port.limit || queued + m.send_size + aux.size() > (4u << 20))
            return MACH_SEND_TIMED_OUT;
        std::vector<uint8_t> bytes(m.send_size);
        if (!guest.copyIn(m.buf, bytes.data(), bytes.size())) return MACH_SEND_INVALID_DATA;
        // Keep the reply target private until the receiver acquires its send-once name.
        auto bits = ((destination == moveOnce ? moveOnce : moveSend) << 8) | (reply ? moveOnce : 0);
        Header delivered{bits, m.send_size, m.local, remote, 0, m.id};
        std::memcpy(bytes.data(), &delivered, sizeof delivered);
        queued += m.send_size + aux.size();
        port.queue.push_back({std::move(bytes), std::move(aux), m.voucher, true});
        if (destination == moveSend) --port.sends;
        if (destination == moveOnce) sendOnce.erase(once);
        return success;
    }

    template<class Guest>
    uint32_t receive(Guest& guest, const idroid::ipc::MsgArgs& m,
                     uint64_t auxBuffer = 0, uint32_t auxCapacity = 0, bool linear = false) {
        using namespace idroid::ipc;
        auto it = ports.find(m.rcv_name);
        if (it == ports.end()) return MACH_RCV_INVALID_NAME;
        auto& q = it->second.queue;
        if (q.empty()) return MACH_RCV_TIMED_OUT;
        auto& envelope = q.front();
        auto& bytes = envelope.bytes;
        auto auxSize = uint32_t(envelope.aux.size());
        auto trailerBytes = trailerSize(uint32_t(m.options));
        auto size = uint32_t(bytes.size());
        bool small = size + trailerBytes + (linear ? auxSize : 0) > m.rcv_size ||
                     (!linear && (m.options & vectorOption) && auxSize > auxCapacity);
        if (linear && auxSize && !small) auxBuffer = m.buf + size + trailerBytes;
        if (small && (m.options & 4)) { // MACH_RCV_LARGE keeps the message queued
            if (!linear && m.rcv_size >= 8 && !guest.copyOut(m.buf + 4, &size, sizeof size))
                return MACH_RCV_INVALID_DATA;
            if (auxBuffer && !guest.copyOut(auxBuffer, &auxSize, 4)) return MACH_RCV_INVALID_DATA;
            return MACH_RCV_TOO_LARGE;
        }
        if (!small) {
            if (!guest.accessible(m.buf, size + trailerBytes, 2)) return MACH_RCV_INVALID_DATA;
            if (auxBuffer && !guest.accessible(auxBuffer, auxSize ? auxSize : 8, 2))
                return MACH_RCV_INVALID_DATA;
            bool local = envelope.local;
            if (local && bytes[0] == 18) {
                auto target = field<uint32_t>(bytes.data() + 8);
                auto name = canReceive(target) ? newName() : UINT32_MAX;
                if (!name) return MACH_RCV_INVALID_DATA;
                if (name != UINT32_MAX) sendOnce.emplace(name, target);
                std::memcpy(bytes.data() + 8, &name, 4);
            }
            uint32_t uid = local ? kernel.uid : 0, gid = local ? kernel.gid : 0;
            // Sender identity belongs to the destination service, never to
            // fields supplied in the guest's request. The bootstrap namespace
            // is owned by guest PID 1. Kernel MIG replies have PID 0.
            uint32_t pid = local ? selfPid : envelope.bootstrap ? 1u : 0u;
            auto context = it->second.context;
            uint32_t trailer[] = {0, trailerBytes, it->second.sequence, uid, pid ? gid : 1u,
                                  uid, uid, gid, uid, gid, pid, local ? selfPid : 0u, pid ? 1u : 0u,
                                  uint32_t(context), uint32_t(context >> 32), 0, 0};
            // Only kernel replies can carry a port descriptor. Install the
            // send right on delivery, not while the message is queued.
            if (!local && size >= 40 && (field<uint32_t>(bytes.data()) & 0x80000000u) &&
                field<uint32_t>(bytes.data() + 24) == 1 && field<uint32_t>(bytes.data() + 36) == (17u << 16))
                copySendRight(field<uint32_t>(bytes.data() + 28));
            if (envelope.voucher && (m.options & 0x800)) {
                auto bits = field<uint32_t>(bytes.data()) | (moveSend << 16);
                auto voucher = copySendRight(envelope.voucher);
                std::memcpy(bytes.data(), &bits, 4);
                std::memcpy(bytes.data() + 16, &voucher, 4);
            }
            guest.copyOut(m.buf, bytes.data(), size);
            guest.copyOut(m.buf + size, trailer, trailerBytes);
            if (auxBuffer) {
                uint64_t empty = 0;
                if (auxSize) guest.copyOut(auxBuffer, envelope.aux.data(), auxSize);
                else guest.copyOut(auxBuffer, &empty, sizeof empty);
            }
        }
        ++it->second.sequence;
        discard(envelope);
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
        std::vector<uint8_t> aux;
        uint64_t auxBuffer = 0;
        uint32_t auxCapacity = 0;
        if (packed) {
            m.bits = uint32_t(a[2]);
            m.send_size = a[2] >> 32;
            m.remote = uint32_t(a[3]);
            m.local = a[3] >> 32;
            m.voucher = uint32_t(a[4]);
            m.id = a[4] >> 32;
            m.rcv_name = a[5] >> 32;
            m.rcv_size = uint32_t(a[6]);
            if (m.options & vectorOption) {
                // MACH64_MSG_VECTOR counts send and receive vectors separately.
                auto sends = (m.options & 1) ? m.send_size : 0;
                auto receives = (m.options & 2) ? m.rcv_size : 0;
                if ((m.options & 1) && !sends) return 0x10000008;
                auto count = std::max(sends, receives);
                if (count > 2) return sends > 2 ? 0x10000013 : 0x10004013;
                Vector vec[2]{};
                if (!guest.copyIn(m.buf, vec, count * sizeof(Vector)))
                    return sends ? MACH_SEND_INVALID_DATA : MACH_RCV_INVALID_DATA;
                auto& [v, extra] = vec;
                if (sends == 2 && extra.sendSize) {
                    if (!extra.data) return MACH_SEND_INVALID_DATA;
                    if (extra.sendSize < 8) return 0x10000018;
                    if (extra.sendSize > 1024) return 0x10000019;
                    aux.resize(extra.sendSize);
                    std::memcpy(aux.data(), &extra.sendSize, 4);
                    if (extra.sendSize > 8 && (extra.data > UINT64_MAX - 8 ||
                        !guest.copyIn(extra.data + 8, aux.data() + 8, extra.sendSize - 8)))
                        return MACH_SEND_INVALID_DATA;
                }
                if (receives == 2) {
                    auxBuffer = extra.receive ? extra.receive : extra.data;
                    auxCapacity = extra.receiveSize;
                }
                if (trace) std::fprintf(stderr, " vector=%u+%zu/%u+%u", v.sendSize,
                                        aux.size(), v.receiveSize, auxCapacity);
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
            if (auto code = send(guest, m, std::move(aux))) return code;
        if (receiveBuffer) m.buf = receiveBuffer;
        if ((m.options & 2) && (m.options & vectorOption) &&
            (!uint32_t(a[6]) || (uint32_t(a[6]) == 2 && (!auxBuffer || auxCapacity < 8))))
            return 0x10004013;
        if (m.options & 2) return receive(guest, m, auxBuffer, auxCapacity);
        return success;
    }

public:
    static uint32_t trailerSize(uint32_t options) {
        constexpr uint32_t sizes[] = {8, 12, 20, 52, 60};
        auto elements = (options >> 24) & 15;
        return elements < std::size(sizes) ? sizes[elements] : 68;
    }
    bool canReceive(uint64_t name) const { return name <= UINT32_MAX && ports.contains(uint32_t(name)); }
    size_t messageSize(uint64_t name) const {
        if (!canReceive(name)) return 0;
        auto& messages = ports.at(uint32_t(name)).queue;
        return messages.empty() ? 0 : messages.front().bytes.size();
    }
    template<class Guest, class Event>
    void deliver(Guest& guest, Event& e, uint64_t& top, uint64_t& bottom, bool downward = true) {
        using namespace idroid::ipc;
        auto size = messageSize(e.ident);
        if (!(e.fflags & 2)) {
            e.data = e.ident;
            e.fflags = 0;
            return;
        }
        auto aux = size ? ports.at(uint32_t(e.ident)).queue.front().aux.size() : 0;
        auto total = size + trailerSize(e.fflags) + aux;
        MsgArgs m{};
        m.rcv_name = uint32_t(e.ident);
        m.options = e.fflags | 4; // MACH_RCV_LARGE preserves an oversized message
        m.buf = e.ext[0];
        m.rcv_size = uint32_t(e.ext[1]);
        bool automatic = !m.rcv_size;
        if (automatic && top - bottom >= total) {
            auto address = downward ? (top - total) & ~7ull : bottom;
            if (address >= bottom) {
                m.buf = address;
                m.rcv_size = uint32_t(total);
            }
        }
        auto result = receive(guest, m, 0, 0, true);
        if (!result && automatic) {
            if (downward) top = m.buf;
            else bottom += total;
        }
        e.data = (result == MACH_RCV_TOO_LARGE && (e.fflags & 8)) ? e.ident : 0;
        e.fflags = result;
        e.ext[0] = result ? 0 : m.buf;
        e.ext[1] = result == MACH_RCV_TOO_LARGE ? size : result ? 0 : total - aux;
        e.ext[2] = 0;
        e.ext[3] = aux;
    }
    const uint32_t selfPid;
    bool trace = false;
    explicit Ports(uint32_t pid) : selfPid(pid) {}
    KernelMessages kernel;
    void setDisplay(Display display) {
        kernel.display = display;
        if (display.available()) kernel.displayPort = newName();
    }
    bool isSelfThread(uint64_t name) const { return name && name == threadName; }
    uint32_t currentThread() const { return threadName; }
    void selectThread(uint32_t name) {
        threadName = kernelSends.contains(name) ? name : 0;
    }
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
        case M_mach_generate_activity_id: {
            if (a[0] != kTaskName || !kernelSends.contains(kTaskName)) return invalidArgument;
            auto count = std::max(1u, uint32_t(a[1]));
            if (count > UINT64_MAX - nextActivity) return shortage;
            if (!guest.copyOut(a[2], &nextActivity, sizeof nextActivity)) return invalidAddress;
            nextActivity += count;
            return success;
        }
        case M_host_create_mach_voucher_trap: {
            // iDroid mach.cpp bank recipes. Only this task's own identity
            // can be carried, without any persona-management entitlement.
            if (a[0] != kHostName || !kernelSends.contains(kHostName) || a[2] > 5120)
                return invalidArgument;
            if (!guest.accessible(a[3], 4, 2)) return invalidAddress;
            bool have = false;
            for (size_t off = 0; off < a[2];) {
                uint32_t recipe[4];
                if (a[2] - off < sizeof recipe) return invalidArgument;
                if (!guest.copyIn(a[1] + off, recipe, sizeof recipe)) return invalidAddress;
                auto [key, command, previous, size] = recipe;
                if (size > a[2] - off - sizeof recipe) return invalidArgument;
                if (size || (key != 3 && key != UINT32_MAX)) return unsupported;
                if (key == 3 && command == 610) have = true;
                else if (command == 2) have = false;
                else if (command == 1 || command == 10) {
                    have = previous == KernelMessages::taskVoucher && kernelSends.contains(previous);
                    if (!have && (previous || command == 10)) return 20;
                } else if (command != 5 || key != 3) return unsupported;
                off += sizeof recipe + size;
            }
            auto name = have ? copySendRight(KernelMessages::taskVoucher) : 0;
            guest.copyOut(a[3], &name, sizeof name);
            return success;
        }
        case M_semaphore_signal_trap: case M_semaphore_signal_all_trap:
        case M_semaphore_wait_trap: case M_semaphore_timedwait_trap: {
            auto name = uint32_t(a[0]);
            if (!kernelSends.contains(name) || !semaphores.contains(name)) return invalidArgument;
            auto& count = semaphores.at(name);
            if (number == M_semaphore_signal_all_trap) return success; // no blocked peer threads
            if (number == M_semaphore_signal_trap) {
                if (count == INT32_MAX) return shortage;
                ++count;
            } else {
                if (!count) return number == M_semaphore_timedwait_trap && !a[1] && !a[2]
                    ? 49u : unsupported; // KERN_OPERATION_TIMED_OUT for a poll
                --count;
            }
            return success;
        }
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
        case M__kernelrpc_mach_port_construct_trap: {
            if (a[0] != kTaskName) return invalidArgument;
            struct Options { uint32_t flags, limit; uint64_t reserved; } opts{};
            if (!guest.copyIn(a[1], &opts, sizeof opts) || !guest.accessible(a[3], 4, 2))
                return invalidAddress;
            constexpr unsigned contextGuard = 1, queueLimit = 2, insertSend = 0x10;
            if (trace) std::fprintf(stderr, " flags=%x limit=%u", opts.flags, opts.limit);
            if ((opts.flags & queueLimit) && opts.limit > 1024) return invalidArgument;
            auto name = create();
            if (!name) return shortage;
            auto& port = ports.at(name);
            port.context = a[2];
            port.guarded = opts.flags & contextGuard;
            if (opts.flags & queueLimit) port.limit = opts.limit;
            if (opts.flags & insertSend) port.sends = 1;
            guest.copyOut(a[3], &name, sizeof name);
            return success;
        }
        case M__kernelrpc_mach_port_destruct_trap:
            break;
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
        if (auto once = sendOnce.find(uint32_t(a[1])); once != sendOnce.end()) {
            if (number == M__kernelrpc_mach_port_type_trap) {
                uint32_t type = TYPE_SEND_ONCE;
                return guest.copyOut(a[2], &type, sizeof type) ? success : invalidAddress;
            }
            if (number != M__kernelrpc_mach_port_deallocate_trap) return invalidRight;
            sendOnce.erase(once);
            return success;
        }
        if (auto send = kernelSends.find(uint32_t(a[1])); send != kernelSends.end()) {
            if (number == M__kernelrpc_mach_port_type_trap) {
                uint32_t type = TYPE_SEND;
                return guest.copyOut(a[2], &type, sizeof type) ? success : invalidAddress;
            }
            int64_t delta = -1;
            if (number == M__kernelrpc_mach_port_mod_refs_trap && !a[2]) delta = int32_t(a[3]);
            else if (number != M__kernelrpc_mach_port_deallocate_trap) return invalidRight;
            int64_t refs = send->second + delta;
            if (refs < 0 || refs > 65535) return invalidArgument;
            send->second = uint32_t(refs);
            if (!refs) {
                semaphores.erase(send->first);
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
        if (number == M__kernelrpc_mach_port_destruct_trap) {
            if (p.guarded && a[3] != p.context) return invalidArgument;
            if (-int64_t(int32_t(a[2])) != p.sends) return invalidRight;
            for (const auto& bytes : p.queue) discard(bytes);
            ports.erase(it);
        } else if (number == M__kernelrpc_mach_port_insert_right_trap) {
            if (a[1] != a[2] || a[3] != makeSend) return invalidArgument;
            if (p.sends >= 65534) return shortage;
            ++p.sends;
        } else if (number == M__kernelrpc_mach_port_deallocate_trap) {
            if (!p.sends) return invalidRight;
            --p.sends;
        } else if (!a[2]) { // MACH_PORT_RIGHT_SEND
            if (!p.sends) return invalidRight;
            auto refs = int64_t(p.sends) + int32_t(a[3]);
            if (refs < 0 || refs > 65535) return invalidArgument;
            p.sends = uint32_t(refs);
        } else {
            if (a[2] != 1 || int32_t(a[3]) != -1 || p.sends || p.guarded) return unsupported;
            for (const auto& bytes : p.queue) discard(bytes);
            ports.erase(it);
        }
        return success;
    }
};
} // namespace iuwp
