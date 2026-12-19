#pragma once
#include "kernel/gen/trap_names.inc"
#include "kernel/ipc_types.h"
#include "mig.hpp"
#include "../services/frontboard.hpp"
#include "../services/trust.hpp"
#include "../services/trust_bootstrap.hpp"
#include "../services/trust_service.hpp"
#include "../services/secitem.hpp"
#include "../runtime/deadline.hpp"
#include "session_ipc.hpp"
#include <array>
#include <chrono>
#include <cstring>
#include <cstdio>
#include <deque>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace iuwp {
using Args = std::array<uint64_t, 8>;

class Ports {
    enum class Sender { normal, trustd, client, session };
    static constexpr uint32_t trustPid = 2, trustUid = 282;
    struct Envelope {
        std::vector<uint8_t> bytes, aux;
        uint32_t voucher = 0;
        bool local = false;
        bool bootstrap = false;
        std::vector<uint8_t> outOfLine{};
        Sender sender = Sender::normal;
        // Transport identity and leases live until copyout or queue disposal.
        uint32_t senderTask = 0;
        BootAudit bootAudit{};
        bool backupNotification = false;
        std::vector<std::shared_ptr<void>> sections{};
        size_t sectionBytes = 0;
        bool localDescriptor = false;
        bool holdsDestinationSend = false;
        uint32_t memoryReply = 0;
    };
    struct Vector { uint64_t data, receive; uint32_t sendSize, receiveSize; };
    static_assert(sizeof(Vector) == 24);
    static constexpr uint64_t vectorOption = 1ull << 32;
    static constexpr uint32_t maxQueueLimit = 1024;
    static constexpr size_t maxQueuedBytes = 4u << 20;
    static constexpr uint32_t sendTooSmall = 0x10000008, sendInvalidMemory = 0x1000000c,
                              sendTooLarge = 0x1000000e, sendInvalidType = 0x1000000f,
                              receiveVmError = 0x1000400c | 0x1000; // BODY_ERROR | VM_SPACE
    struct Port {
        uint32_t shared = 0; // task-private WSM alias
        uint32_t pendingMessages = 0;
        uint32_t sends = 0;
        uint32_t sequence = 0;
        uint32_t transit = 0; // queue that currently holds this receive right
        uint32_t connectionFor = 0; // stable task-local listener identity
        bool published = false, bootstrapShadow = false;
        bool movable = true;
        uint32_t makeCount = 0, inFlight = 0;
        uint32_t watchPid = 0;
        uint32_t noSenders = 0, backup = 0;
        uint32_t limit = 5;
        uint64_t context = 0;
        std::optional<uint64_t> launchGuard;
        bool guarded = false;
        bool strict = false, importance = false, tempOwner = false, specialReply = false;
        std::deque<Envelope> queue;
        uint32_t reservedReplies = 0;
        bool full(bool once = false) const {
            return queue.size() + reservedReplies >= maxQueueLimit || (!once && queue.size() >= limit);
        }
    };
    struct Header {
        uint32_t bits, size, remote, local, voucher, id;
    };
    using Clock = std::chrono::steady_clock;
    struct ReceiveWait {
        size_t thread;
        idroid::ipc::MsgArgs message;
        uint64_t auxBuffer;
        uint32_t auxCapacity;
        Clock::time_point deadline;
        bool sharedReply;
    };
    std::deque<ReceiveWait> receivers;
    static_assert(sizeof(Header) == 24);
    std::map<uint32_t, Port> ports;
    std::map<std::string, uint32_t, std::less<>> services;
    static constexpr std::string_view pasteboardName = "com.apple.pasteboard.pasted";
    static constexpr std::string_view privatePasteboard = "org.iuwp.private-pasted";
    static bool catalogPasteboard(std::string_view name) {
        constexpr std::string_view prefix = "org.iuwp.private-pasted.";
        return name.starts_with(prefix) && name.size() == prefix.size() + 32 &&
               name.substr(prefix.size()).find_first_not_of("0123456789abcdef") == std::string_view::npos;
    }
    bool isolatedPasteboard = false;
    uint32_t pasteboardListener(bool requireLive) {
        if (isolatedPasteboard) {
            if (!session.connect()) return 0;
            auto generation = session.call(SessionIpc::generation, 0, requireLive);
            // Legacy bridges return KERN_INVALID_ARGUMENT for unknown operations.
            return (generation & 0x80000000u) ? generation : 0;
        }
        if (!localPasteboard) return 0;
        auto entry = services.find(pasteboardName);
        return entry != services.end() && ports.at(entry->second).published ? entry->second : 0;
    }
    struct Connection {
        uint32_t callback;
        std::optional<FrontBoard> board;
        bool keychain = false;
    };
    std::map<uint32_t, Connection> connections;
    trust::Client systemTrust;
    secitem::Store keychain;
    trust::Channel* trustClient = nullptr; // lifetime owned by systemTrust
    struct PendingReply {
        uint64_t ticket;
        uint32_t target;
        Clock::time_point deadline;
    };
    std::deque<PendingReply> pendingTrust;
    trust::Channel* trustServer = nullptr;
    uint32_t listener = 0, peer = 0, answer = 0;
    std::string bundleIdentifier;
    // A receive right can belong to several run loop modes. The queues stay
    // on the member ports, and a set names the ones eligible for a receive.
    std::map<uint32_t, std::vector<uint32_t>> sets;
    std::map<uint32_t, std::optional<uint64_t>> timers;
    std::map<uint32_t, uint32_t> sendOnce;
    std::map<uint32_t, uint32_t> deadNames;
    struct NameRequest { uint32_t target = 0; bool sendPossible = false; };
    std::map<uint32_t, NameRequest> deathNotices;
    std::map<uint32_t, uint32_t> kernelSends;
    // kernelSends counts visible names only. Queued messages (including the
    // creation reply) hold separate references to the backing pages.
    SessionIpc session; // Outlives the outgoing mappings in memoryEntries.
    struct MemoryEntry {
        std::vector<uint8_t> bytes;
        uint32_t protection, inFlight;
        std::vector<std::shared_ptr<void>> shared{};
        std::shared_ptr<SharedEntry> section{};
        uint64_t sessionAddress = 0;
        size_t size() const { return shared.empty() ? bytes.size() : shared.size() * kPage; }
    };
    std::map<uint32_t, MemoryEntry> memoryEntries;
    size_t entryBytes = 0;
    uint32_t inheritedBootstrap = 0, inheritedMemory = 0;
    struct Semaphore { uint32_t count; bool lifo; };
    struct SemaphoreWait {
        size_t thread;
        uint32_t name;
        Clock::time_point deadline;
        bool signalled = false;
    };
    std::map<uint32_t, Semaphore> semaphores;
    std::deque<SemaphoreWait> semaphoreWaiters;
    uint32_t threadName = 0, restrictedName = 0;
    uint32_t next = KernelMessages::taskVoucher + 0x100;
    size_t queued = 0;
    uint64_t nextActivity = 1;
    enum : uint32_t {
        success = 0, invalidAddress = 1, invalidArgument = 4, shortage = 6,
        invalidName = 15, invalidRight = 17, invalidValue = 18, terminated = 37,
        unsupported = 46, timedOut = 49,
        moveReceive = 16, moveSend = 17, copySend = 19, makeSend = 20,
        complexMessage = 0x80000000u
    };

    uint32_t nameLimit = 4096, nameWarning = 0;
    uint32_t newName() {
        auto count = ports.size() + sets.size() + kernelSends.size() + sendOnce.size() +
                     sessionOnce.size() + deadNames.size();
        if (count >= nameLimit || next > UINT32_MAX - 256) return 0;
        if (nameWarning && count + 1 >= nameWarning) {
            if (trace) std::fprintf(stderr, " mach-port-soft-limit=%u", nameWarning);
            nameWarning = 0;
        }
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

    bool leaveSets(uint32_t member) {
        size_t removed = 0;
        for (auto& [_, list] : sets) removed += std::erase(list, member);
        return removed != 0;
    }
    uint32_t membership(int number, uint32_t member, uint32_t set) {
        using namespace idroid::gen;
        constexpr uint32_t alreadyInSet = 11, notInSet = 12;
        bool insert = number == M__kernelrpc_mach_port_insert_member_trap;
        bool move = number == M__kernelrpc_mach_port_move_member_trap;
        if (!canReceive(member)) return insert && (sets.contains(member) || ports.contains(member))
            ? invalidRight : invalidName;
        if (move && !set) return leaveSets(member) ? success : notInSet;
        auto found = sets.find(set);
        if (found == sets.end()) return insert && ports.contains(set) ? invalidRight : invalidName;
        auto& list = found->second;
        if (move) leaveSets(member);
        else if (!insert) return std::erase(list, member) ? success : notInSet;
        else if (std::find(list.begin(), list.end(), member) != list.end()) return alreadyInSet;
        list.push_back(member);
        return success;
    }
    uint32_t readyPort(uint32_t name) const {
        auto it = sets.find(name);
        if (it == sets.end()) return canReceive(name) ? name : 0;
        for (auto member : it->second)
            if (!ports.at(member).queue.empty() || ports.at(member).pendingMessages) return member;
        return 0;
    }

    uint32_t copySendRight(uint32_t name) {
        if (!name) return 0;
        auto& refs = kernelSends[name];
        if (refs < 65535) ++refs;
        return name;
    }

    template<class Guest>
    uint32_t makeEntry(Guest& guest, uint64_t& length, uint64_t source, uint32_t permission, uint32_t& name) {
        if (trace) std::fprintf(stderr, " memory-entry=%llx+%llx permission=%x",
                                (unsigned long long)source, (unsigned long long)length, permission);
        // ioswine vm.c: snapshot the bytes before the sender can unmap the
        // source. Never disclose unrelated data at the end of the last page.
        constexpr uint32_t vmCopy = 0x200000, vmShare = 0x400000, isMask = 0x40;
        auto mode = permission & ~(isMask | 3u);
        if (mode != vmCopy && mode != vmShare) return unsupported;
        if (!(permission & 1) || !length) return invalidArgument;
        if (memoryEntries.size() >= 256 || length > (64u << 20) - entryBytes) return shortage;
        MemoryEntry entry{{}, permission & 3u, 1};
        if (mode == vmShare) {
            if (source % kPage || length % kPage) return invalidArgument;
            if (auto error = guest.capturePages(source, length, entry.shared, entry.protection, permission & isMask,
                                                &entry.section, systemTransport() ? &entry.sessionAddress : nullptr))
                return error;
        } else {
            entry.bytes.resize(round_up(length));
            if (!guest.copyIn(source, entry.bytes.data(), length)) return invalidAddress;
        }
        name = newName();
        if (!name) return shortage;
        if (mode == vmShare) guest.promotePages(source, length, entry.shared);
        length = entry.size();
        entryBytes += length;
        memoryEntries.emplace(name, std::move(entry));
        return success;
    }
    template<class Guest>
    uint32_t mapMemory(Guest& guest, uint64_t& address, uint64_t length, uint64_t mask,
                       uint32_t flags, uint32_t current, uint32_t maximum, uint32_t object,
                       uint64_t offset, uint32_t copy, uint32_t inherit) {
        if (!object) return guest.mapAnonymous(address, length, mask, flags, current, maximum);
        auto it = memoryEntries.find(object);
        if (it == memoryEntries.end() || !kernelSends.contains(object)) return invalidArgument;
        const auto& entry = it->second;
        if (copy > 1 || (!copy && entry.shared.empty()) || (flags & ~0xff004001u)) return unsupported;
        if (inherit > 2 || !length || offset % kPage || offset > entry.size() ||
            length > entry.size() - offset) return invalidArgument;
        constexpr uint32_t isMask = 0x40;
        if ((current | maximum) & ~(isMask | 7u)) return invalidArgument;
        if (current & isMask) current &= entry.protection;
        if (maximum & isMask) maximum &= entry.protection;
        if ((current & ~maximum) || (maximum & ~entry.protection)) return invalidRight;
        if (!entry.shared.empty()) {
            auto size = round_up(length);
            auto backing = std::span(entry.shared).subspan(offset / kPage, size / kPage);
            if (!copy) return guest.mapPages(address, size, mask, flags, current, maximum, backing);
            std::vector<uint8_t> snapshot(size);
            for (size_t i = 0; i < backing.size(); ++i)
                std::memcpy(snapshot.data() + i * kPage, backing[i].get(), kPage);
            return guest.mapAnonymous(address, length, mask, flags, current, maximum, snapshot);
        }
        return guest.mapAnonymous(address, length, mask, flags, current, maximum,
                                  Bytes(entry.bytes).subspan(offset, round_up(length)));
    }
    void collectEntry(uint32_t name) {
        auto it = memoryEntries.find(name);
        if (it != memoryEntries.end() && !it->second.inFlight && !kernelSends.contains(name)) {
            entryBytes -= it->second.size();
            memoryEntries.erase(it);
        }
    }
    bool releaseEntry(uint32_t name, bool deliver) {
        auto it = memoryEntries.find(name);
        if (it == memoryEntries.end()) return false;
        if (deliver) copySendRight(name);
        --it->second.inFlight;
        collectEntry(name);
        return true;
    }

    void discard(const Envelope& envelope) {
        auto& bytes = envelope.bytes;
        if (envelope.memoryReply) releaseEntry(envelope.memoryReply, false);
        // Drop a never-delivered semaphore when its reply port is destroyed.
        if (!envelope.local && bytes.size() == 40 && (field<uint32_t>(bytes.data()) & complexMessage)
            && field<uint32_t>(bytes.data() + 36) == (moveSend << 16)) {
            auto name = field<uint32_t>(bytes.data() + 28);
            if (!kernelSends.contains(name)) semaphores.erase(name);
        }
        queued -= bytes.size() + envelope.aux.size() + envelope.outOfLine.size();
        pendingSessionBytes -= envelope.sectionBytes;
    }

    // Mach notifications are sent by the kernel using one send-once right.
    // A port-destroyed notification carries the receive right instead of NDR.
    bool notify(uint32_t target, uint32_t id, uint32_t value) {
        if (!target || !ports.contains(target) || ports.at(target).full(true)) return false;
        bool backup = id == 69;
        uint32_t size = backup ? 40 : id == 71 ? 24 : 36;
        if (queued + size > (4u << 20)) return false;
        uint32_t words[] = {(18u << 8) | (backup ? complexMessage : 0), size, 0, target, 0, id,
                            backup ? 1u : 0u, backup ? value : 1u, backup ? 0u : value, moveReceive << 16};
        std::vector<uint8_t> bytes(size);
        std::memcpy(bytes.data(), words, size);
        ports.at(target).queue.push_back({std::move(bytes), {}});
        ports.at(target).queue.back().backupNotification = backup;
        queued += size;
        return true;
    }

    void checkSenders(Port& port) {
        if (port.shared) {
            if (port.bootstrapShadow && !port.sends && !port.inFlight) {
                session.call(SessionIpc::release, port.shared);
                port.bootstrapShadow = false;
                if (port.transit == UINT32_MAX) port.shared = 0;
            }
            return; // Checked against WSM after the queue drains.
        }
        if (!port.sends && !port.inFlight && port.noSenders)
            notify(std::exchange(port.noSenders, 0u), 70, port.makeCount);
    }

    uint32_t replaceSpecial(uint32_t& slot, uint32_t name, bool validateOnly) {
        // COPY_SEND keeps the caller's urefs. The slot itself holds a send
        // right even after the caller drops its last visible reference.
        if (name) {
            auto it = ports.find(name);
            if (it == ports.end() || !it->second.sends) return invalidRight;
            if (!validateOnly) ++it->second.inFlight;
        }
        if (validateOnly) return success;
        auto previous = std::exchange(slot, name);
        if (releaseEntry(previous, false)) return success;
        auto old = ports.find(previous);
        if (old != ports.end()) {
            --old->second.inFlight;
            checkSenders(old->second);
        }
        return success;
    }

    void nameGone(uint32_t name, bool dead) {
        if (auto it = deathNotices.find(name); it != deathNotices.end()) {
            if (notify(it->second.target, dead ? 72u : 65u, name) && dead) ++deadNames[name];
            deathNotices.erase(it);
        }
    }
    void writable(uint32_t name) {
        auto it = deathNotices.find(name);
        if (it != deathNotices.end() && it->second.sendPossible) {
            notify(it->second.target, 66, name);
            deathNotices.erase(it);
        }
    }

    // A pending reply and an armed notification also own send-once rights,
    // even before the receiving task acquires a name for the right.
    uint32_t sendOnceCount(uint32_t name) const {
        uint32_t count = ports.at(name).reservedReplies;
        for (auto& [_, target] : sendOnce) count += target == name;
        for (auto& [_, request] : deathNotices) count += request.target == name;
        for (auto& [_, port] : ports) {
            count += (port.noSenders == name) + (port.backup == name);
            for (auto& e : port.queue) {
                if (e.local && e.sender != Sender::session && e.bytes[0] == 18 &&
                    field<uint32_t>(e.bytes.data() + 8) == name)
                    ++count;
            }
        }
        return count;
    }

    uint32_t receiveRight(uint32_t name) const {
        auto it = ports.find(name);
        if (it == ports.end()) return sets.contains(name) || kernelSends.contains(name) ||
            sendOnce.contains(name) || deadNames.contains(name) ? invalidRight : invalidName;
        if (it->second.transit) return it->second.sends ? invalidRight : invalidName;
        return success;
    }
    uint32_t portContext(uint32_t name, uint64_t& value, bool set) {
        // XNU osfmk/ipc/mach_port.c. Strict guards are not disclosed by
        // mach_port_get_context and cannot be overwritten with set_context.
        if (!name || name == UINT32_MAX) return invalidRight;
        if (auto kr = receiveRight(name)) return kr;
        auto& port = ports.at(name);
        if (set) {
            if (port.strict) return invalidArgument;
            port.context = value;
        } else value = port.strict ? 0 : port.context;
        return success;
    }
    uint32_t attributes(uint32_t name, uint64_t guard) {
        if (auto kr = receiveRight(name)) return kr;
        const auto& port = ports.at(name);
        return port.guarded && port.strict && port.context == guard ? success : invalidArgument;
    }
    uint32_t attributes(uint32_t name, uint32_t flavor, KernelMessages::PortInfo& info,
                        uint32_t& count, bool set) {
        // XNU mach_port_get_attributes and mach_port_set_attributes share
        // the live receive queue. They do not truncate short status buffers.
        constexpr uint32_t limits = 1, status = 2, requests = 3, tempOwner = 4, extended = 7;
        constexpr uint32_t failure = 5, invalidValue = 18;
        uint32_t needed;
        if (flavor == limits || flavor == requests) needed = 1;
        else if (set && flavor == tempOwner) needed = 0;
        else if (!set && flavor == status) needed = 10;
        else if (!set && flavor == extended) needed = uint32_t(info.size());
        else return invalidArgument;
        if (count < needed) return failure;
        if (set && flavor == limits && info[0] > maxQueueLimit) return invalidValue;
        if (!name || name == UINT32_MAX) {
            if (set || (flavor != limits && flavor != requests)) return invalidRight;
            count = flavor == limits ? 0 : 1;
            return success;
        }
        if (auto kr = receiveRight(name)) return kr;
        auto& port = ports.at(name);
        count = needed;
        if (set) {
            if (flavor == limits) {
                bool full = port.queue.size() >= port.limit;
                port.limit = info[0];
                if (full && port.queue.size() < port.limit) writable(name);
            } else if (flavor == tempOwner) {
                // XNU mach_port_set_attributes marks the receive right for
                // importance donation. Neither guard nor context is changed.
                if (timers.contains(name) || port.specialReply) return invalidArgument;
                port.importance = port.tempOwner = true;
            }
            // As on XNU, the size of the dead-name request table is automatic.
        } else if (flavor == limits) info[0] = port.limit;
        else if (flavor == requests) info[0] = deathNotices.contains(name);
        else {
            bool inSet = std::any_of(sets.begin(), sets.end(), [name](const auto& entry) {
                auto& members = entry.second;
                return std::find(members.begin(), members.end(), name) != members.end();
            });
            uint32_t flags = port.importance ? 8u | uint32_t(port.tempOwner) : 0;
            if (port.guarded) flags |= 2u | (port.strict ? 4u : 0u) | (port.movable ? 0u : 0x40u);
            info = {inSet, port.sequence, port.makeCount, port.limit, uint32_t(port.queue.size()) + port.pendingMessages,
                    sendOnceCount(name), port.sends || port.inFlight, port.backup != 0,
                    port.noSenders != 0, flags};
        }
        return success;
    }

    template<class Guest>
    uint32_t requestNotification(Guest& guest, const Args& a) {
        if (a[0] != idroid::ipc::kTaskName || !a[1] || a[1] >= UINT32_MAX) return invalidArgument;
        if (!guest.accessible(a[6], 4, 2)) return invalidAddress;
        auto name = uint32_t(a[1]), kind = uint32_t(a[2]), target = uint32_t(a[4]);
        refreshSharedName(name);
        auto it = ports.find(name);
        if (it == ports.end() && !kernelSends.contains(name) && !deadNames.contains(name) &&
            !sessionOnce.contains(name)) return invalidName;
        if (it != ports.end() && it->second.transit && !it->second.sends) return invalidName;
        auto once = sendOnce.find(target);
        bool consumeOnce = target && a[5] == 18;
        if (target) {
            if (a[5] == 18 && once != sendOnce.end()) target = once->second;
            else if (a[5] != 21 || !canReceive(target)) return invalidRight;
        }
        uint32_t* slot = nullptr;
        if (kind == 70 || kind == 69) {
            if (kind == 69 && uint32_t(a[3])) return 18; // KERN_INVALID_VALUE
            if (!canReceive(name)) return invalidRight;
            slot = kind == 70 ? &it->second.noSenders : &it->second.backup;
        } else if (kind == 72 || kind == 66) {
            // WSM runtime/mach.rs passes sync != 0 for an immediate dead
            // name request. Failed registration must preserve the once right.
            if (kind == 72 && deadNames.contains(name) && (!a[3] || !target)) return invalidRight;
            if (sessionOnce.contains(name)) sessionPoll = Clock::now();
            slot = &deathNotices[name].target;
        } else return invalidArgument;
        uint32_t previous = 0;
        if (*slot && ports.contains(*slot)) {
            previous = newName();
            if (!previous) return shortage;
            sendOnce[previous] = *slot;
        }
        *slot = target;
        if (consumeOnce) sendOnce.erase(once);
        if (kind == 70 && a[3] <= it->second.makeCount) checkSenders(it->second);
        if (kind == 66 || kind == 72) {
            if (!target) deathNotices.erase(name);
            else if (deadNames.contains(name)) nameGone(name, true);
            else {
                deathNotices.at(name).sendPossible = kind == 66 && uint32_t(a[3]);
                if (it == ports.end() || it->second.queue.size() < it->second.limit) writable(name);
            }
        }
        guest.copyOut(a[6], &previous, 4);
        return success;
    }

    // Darwin LP64, pack(4). All descriptor types have the tag at byte 11.
    // Adapted from iDroid kernel/ipc.cpp (desc_size, copyin_msg,
    // finish_copyout_msg). Never dereference a guest address on the host.
    static uint8_t* takeDescriptor(std::span<uint8_t>& rest) {
        if (rest.size() < 12) return nullptr;
        size_t n = rest[11] == 0 ? 12 : 16;
        if (rest.size() < n) return nullptr;
        auto* desc = rest.data();
        rest = rest.subspan(n);
        return desc;
    }

    template<class Guest>
    uint32_t snapshot(Guest& guest, const std::vector<uint8_t*>& ranges, size_t inlineBytes,
                      std::vector<uint8_t>& payload) {
        size_t total = 0;
        for (auto* d : ranges) {
            auto size = field<uint32_t>(d + 12);
            if (size > maxQueuedBytes - inlineBytes - total) return sendTooLarge;
            total += size;
        }
        if (queued + inlineBytes + total > maxQueuedBytes) return idroid::ipc::MACH_SEND_TIMED_OUT;
        payload.resize(total);
        size_t cursor = 0;
        for (auto* d : ranges) {
            auto size = field<uint32_t>(d + 12);
            if (!size) continue;
            auto source = field<uint64_t>(d);
            if (d[8] && !guest.accessible(source, size, 1, true)) return sendInvalidMemory;
            if (!guest.copyIn(source, payload.data() + cursor, size)) return sendInvalidMemory;
            cursor += size;
        }
        // Collect every snapshot before releasing pages. Two byte ranges
        // can share the same page, and a later descriptor can still fail.
        for (auto* d : ranges) {
            auto size = field<uint32_t>(d + 12);
            if (d[8] && size)
                guest.machChange({idroid::ipc::kTaskName, field<uint64_t>(d), size}, true);
        }
        return success;
    }

    template<class Guest>
    static uint32_t mapPayload(Guest& guest, uint8_t* d, Bytes data) {
        // XNU ipc_kmsg_deflate_memory_descriptor derives the receiver's
        // deallocate bit from the copy option, not the sender's ownership.
        auto source = field<uint64_t>(d);
        bool moved = d[8] != 0;
        d[8] = d[9] == 1;
        d[10] = 0;
        // ARM64 uses a small kernel buffer up to KHEAP_MAX_SIZE. Larger
        // virtual copies retain the page offset for mach_vm_deallocate.
        auto offset = data.size() > 32768 && (moved || d[9]) ? source % kPage : 0;
        uint64_t address = 0;
        uint32_t result = success;
        if (!data.empty()) {
            // Prefer a fresh address when ownership changed hands.
            if (moved) address = round_up(source + data.size());
            if (guest.mapAnonymous(address, offset + data.size(), 0, 1, 3, 3)) {
                result = receiveVmError;
                address = 0;
                std::memset(d + 12, 0, 4);
            } else {
                address += offset;
                guest.copyOut(address, data.data(), data.size());
            }
        }
        std::memcpy(d, &address, sizeof address);
        return result;
    }

    // The receive right follows the containing message until copyout. Validate
    // every descriptor and aggregate move counts before modifying any name.
    template<class Capture>
    uint32_t transfer(std::vector<uint8_t>& bytes, uint32_t remote, bool movingDestination,
                      std::optional<uint32_t> packedCount, Capture capture) {
        using namespace idroid::ipc;
        if (bytes.size() < 28) return sendTooSmall;
        auto count = field<uint32_t>(bytes.data() + 24);
        if (packedCount && count != *packedCount) return MACH_SEND_INVALID_DATA;
        auto rest = std::span(bytes).subspan(28);
        std::vector<uint8_t*> ranges;
        struct Change { unsigned sends = 0, held = 0, made = 0; bool receive = false; };
        std::map<uint32_t, Change> changes;
        if (movingDestination) changes[remote].sends = 1;
        for (size_t i = 0; i < count; ++i) {
            auto desc = takeDescriptor(rest);
            if (!desc) return sendTooSmall;
            if (desc[11] != 0) {
                if ((desc[11] != 1 && desc[11] != 3) || desc[9] > 1) return sendInvalidType;
                ranges.push_back(desc);
                continue;
            }
            auto name = field<uint32_t>(desc);
            if (!name || name == UINT32_MAX) {
                if (desc[10] == makeSend || desc[10] == copySend) desc[10] = moveSend;
                if (desc[10] != moveSend && desc[10] != moveReceive) return MACH_SEND_INVALID_RIGHT;
                continue;
            }
            auto& delta = changes[name];
            if (memoryEntries.contains(name)) {
                auto send = kernelSends.find(name);
                if (send == kernelSends.end() || send->second <= delta.sends ||
                    (desc[10] != copySend && desc[10] != moveSend)) return MACH_SEND_INVALID_RIGHT;
                if (desc[10] == moveSend) ++delta.sends;
                ++delta.held;
                desc[10] = moveSend;
                continue;
            }
            auto found = ports.find(name);
            if (found == ports.end()) return MACH_SEND_INVALID_RIGHT;
            auto& port = found->second;
            switch (desc[10]) {
            case moveReceive:
                if (port.transit || delta.receive || !port.movable) return MACH_SEND_INVALID_RIGHT;
                // No cycles in chains of rights held inside other messages.
                for (auto target = remote; target && target != UINT32_MAX && !kernel.serviceEndpoint(target); target = ports.at(target).transit)
                    if (target == name) return MACH_SEND_INVALID_RIGHT;
                delta.receive = true;
                break;
            case makeSend:
                if (port.transit || delta.receive) return MACH_SEND_INVALID_RIGHT;
                ++delta.made;
                ++delta.held;
                desc[10] = moveSend;
                break;
            case copySend: case moveSend:
                if (port.sends <= delta.sends) return MACH_SEND_INVALID_RIGHT;
                ++delta.held;
                if (desc[10] == moveSend) ++delta.sends;
                desc[10] = moveSend;
                break;
            default: return MACH_SEND_INVALID_RIGHT;
            }
        }
        if (!ranges.empty())
            if (auto error = capture(ranges)) return error;
        for (auto& [name, delta] : changes) {
            if (auto entry = memoryEntries.find(name); entry != memoryEntries.end()) {
                entry->second.inFlight += delta.held;
                auto& refs = kernelSends.at(name);
                refs -= delta.sends;
                if (!refs) {
                    nameGone(name, false);
                    kernelSends.erase(name);
                }
                continue;
            }
            auto& port = ports.at(name);
            port.sends -= delta.sends;
            port.inFlight += delta.held;
            port.makeCount += delta.made;
            if (delta.receive) {
                leaveSets(name);
                port.transit = remote;
                port.guarded = port.strict = false;
                port.context = 0;
                port.sequence = port.makeCount = 0;
            }
            if (port.transit && !port.sends) nameGone(name, false);
        }
        return success;
    }

    static uint32_t descriptors(const Envelope& e) {
        return (e.local || e.localDescriptor || field<uint32_t>(e.bytes.data() + 20) == 69) &&
               (field<uint32_t>(e.bytes.data()) & complexMessage)
            ? field<uint32_t>(e.bytes.data() + 24) : 0;
    }
    void destroy(uint32_t name) {
        // Drain iteratively, including undelivered receive rights. Guest input
        // controls the depth of this ownership tree.
        std::vector<uint32_t> pending{name};
        while (!pending.empty()) {
            auto it = ports.find(pending.back());
            pending.pop_back();
            if (it == ports.end()) continue;
            if (trustServer && (it->first == peer || it->first == answer)) trustServer->close();
            leaveSets(it->first);
            auto& port = it->second;
            auto backup = std::exchange(port.backup, 0u);
            if (backup != it->first && canReceive(backup) && notify(backup, 69, it->first)) {
                // The backup notification carries the receive right back to
                // this task. Retire the old WSM name before local copyout.
                if (port.shared) {
                    session.call(SessionIpc::destroy, std::exchange(port.shared, 0u));
                    if (trace) std::fprintf(stderr, " ipc=port-destroyed port=%x ", it->first);
                }
                port.transit = backup;
                port.guarded = port.strict = false;
                port.context = 0;
                port.sequence = port.makeCount = 0;
                if (!port.sends) nameGone(it->first, false);
                continue;
            }
            // Detach before discarding messages. Releasing a send-once right
            // can itself enqueue a notification addressed to this port.
            auto detached = ports.extract(it);
            auto dying = detached.key();
            if (kernel.bootstrapPort == dying) kernel.bootstrapPort = 0;
            std::replace(kernel.hostPorts.begin(), kernel.hostPorts.end(), dying, 0u);
            std::replace(kernel.registered.begin(), kernel.registered.end(), dying, 0u);
            if (!services.empty()) std::erase_if(services, [&](const auto& e) { return e.second == dying; });
            timers.erase(dying);
            auto& old = detached.mapped();
            if (old.shared) session.call(SessionIpc::destroy, old.shared);
            if (old.sends) deadNames[dying] = old.sends;
            nameGone(dying, old.sends != 0);
            notify(old.noSenders, 71, 0);
            for (auto& e : old.queue) {
                dropReply(e);
                auto rest = std::span(e.bytes).subspan(sizeof(Header));
                auto count = descriptors(e);
                if (count) rest = rest.subspan(4);
                for (size_t i = 0; i < count; ++i) {
                    auto desc = takeDescriptor(rest);
                    if (desc[11]) continue;
                    auto right = field<uint32_t>(desc);
                    if (desc[10] == moveReceive) pending.push_back(right);
                    else if (auto found = ports.find(right); found != ports.end()) {
                        --found->second.inFlight;
                        checkSenders(found->second);
                    } else releaseEntry(right, false);
                }
                discard(e);
            }
        }
    }
    template<class Guest>
    uint32_t copyout(Guest& guest, Envelope& envelope, bool drop) {
        uint32_t result = success;
        auto count = descriptors(envelope);
        if (!count) return success;
        auto rest = std::span(envelope.bytes).subspan(28);
        Bytes data = envelope.outOfLine;
        size_t section = 0;
        for (size_t i = 0; i < count; ++i) {
            auto desc = takeDescriptor(rest);
            if (desc[11]) {
                auto size = field<uint32_t>(desc + 12);
                if (envelope.sender == Sender::session) {
                    if (!drop && size) {
                        uint64_t address = 0;
                        if constexpr (requires { guest.mapSessionView(address, size, envelope.sections.at(section)); }) {
                            if (guest.mapSessionView(address, size, envelope.sections.at(section))) {
                                result |= receiveVmError;
                                std::memset(desc + 12, 0, 4);
                            }
                        } else {
                            result |= receiveVmError;
                            std::memset(desc + 12, 0, 4);
                        }
                        std::memcpy(desc, &address, 8);
                        ++section;
                    }
                    continue;
                }
                if (!drop) result |= mapPayload(guest, desc, data.first(size));
                data = data.subspan(size);
                continue;
            }
            auto name = field<uint32_t>(desc);
            if (!name || name == UINT32_MAX) continue;
            if (releaseEntry(name, !drop)) continue;
            auto it = ports.find(name);
            if (it == ports.end()) {
                // ioswine drops stale bootstrap references as MACH_PORT_NULL.
                // Ordinary messages still deliver a dead name.
                uint32_t dead = envelope.bootstrap ? 0u : UINT32_MAX;
                std::memcpy(desc, &dead, 4);
            } else if (desc[10] == moveReceive) {
                if (drop) destroy(name);
                else {
                    it->second.transit = 0;
                    // Only a port-destroyed notification to its creator
                    // reestablishes the service port's original strict guard.
                    if (envelope.backupNotification && it->second.launchGuard && selfPid == 1) {
                        it->second.context = *it->second.launchGuard;
                        it->second.guarded = it->second.strict = true;
                    }
                    if (envelope.bootstrap) it->second.published = true;
                }
            } else {
                --it->second.inFlight;
                if (!drop && it->second.sends < 65535) ++it->second.sends;
                checkSenders(it->second);
            }
        }
        return result;
    }

    // A service connection owns its incoming receive right and one
    // in-flight send right to the client's dispatch source.
    void releaseConnections() {
        for (auto it = connections.begin(); it != connections.end();) {
            auto name = it->first;
            const auto& port = ports.at(name);
            if (port.sends || port.inFlight) { ++it; continue; }
            if (auto cb = ports.find(it->second.callback); cb != ports.end()) {
                --cb->second.inFlight;
                checkSenders(cb->second);
            }
            it = connections.erase(it);
            destroy(name);
        }
    }

    uint32_t openConnection(const idroid::ipc::MsgArgs& m, std::vector<uint8_t>& request,
                            std::optional<uint32_t> count) {
        using namespace idroid::ipc;
        // iOS 27.3 libxpc wINt. Two descriptors precede the connection
        // properties. Their type and order are part of the wire protocol.
        // Classic libxpc w00t (ioswine ipc.c) carries just the two rights.
        bool plain = (m.remote == kernel.trustPort || m.remote == kernel.keychainPort) && m.id == 0x77303074;
        if ((!plain && m.id != 0x77494e74) || m.bits != (complexMessage | copySend) || m.local)
            return MACH_SEND_INVALID_HEADER;
        if (request.size() < 52 || field<uint32_t>(request.data() + 24) != 2 ||
            request[39] || request[51] || request[38] != moveReceive ||
            (request[50] != makeSend && !(plain && request[50] == moveSend)) ||
            (plain ? request.size() != 52 : !ioswine::xpc::decode(Bytes(request).subspan(52), 0x42133742)))
            return MACH_SEND_INVALID_DATA;
        auto name = field<uint32_t>(request.data() + 28);
        auto callback = field<uint32_t>(request.data() + 40);
        if (name == callback || !canReceive(name) || !canReceive(callback) ||
            !ports.at(name).sends || !ports.at(name).queue.empty()) return MACH_SEND_INVALID_RIGHT;
        if (auto error = transfer(request, m.remote, false, count,
                                  [](auto&) { return MACH_SEND_INVALID_DATA; })) return error;
        bool hid = m.remote == kernel.hidPort;
        bool trustd = m.remote == kernel.trustPort;
        bool keychain = m.remote == kernel.keychainPort;
        Connection service{callback, {}, keychain};
        if (!trustd && !keychain) service.board.emplace(FrontBoard{callback, hid});
        connections.emplace(name, std::move(service));
        if (trace) std::fprintf(stderr, " %s=%x callback=%x", trustd ? "trustd" : keychain ? "securityd" : hid ? "hid" : "frontboard",
                                name, callback);
        return success;
    }

    // Keep the send-once right in this task. Reserve room for a complete
    // reply before committing the request, even if more sends arrive first.
    static constexpr size_t trustReservation = sizeof(Header) + trust::Channel::maxBytes;
    uint32_t submitTrust(uint32_t target, Bytes payload) {
        using namespace idroid::ipc;
        auto& port = ports.at(target);
        if (port.full(true) || queued + trustReservation > (4u << 20) ||
            pendingTrust.size() >= trust::Channel::limit) return MACH_SEND_TIMED_OUT;
        if (!trustClient) trustClient = &systemTrust();
        auto deadline = Clock::now() + std::chrono::seconds(30);
        auto ticket = trustClient->submit(payload, selfPid, deadline);
        if (!ticket) return deliverService(target, trust::reply(trust::Verdict::unsupported, {}), true);
        pendingTrust.push_back({ticket, target, deadline});
        ++port.reservedReplies;
        queued += trustReservation;
        if (trace) std::fprintf(stderr, " trustd submitted ticket=%llu port=%x\n",
                                (unsigned long long)ticket, target);
        return success;
    }

    // Run only on the application CPU. Poll before the ordinary Mach
    // receive and kqueue checks, so both see the same queue and trailer.
    void collectTrust() {
        while (!pendingTrust.empty()) {
            auto [ticket, target, deadline] = pendingTrust.front();
            auto response = trustClient->take(ticket);
            if (!response) return;
            pendingTrust.pop_front();
            queued -= trustReservation;
            // Port names are never recycled in a task. Destroying the
            // receive right discards this reply, never the following one.
            auto it = ports.find(target);
            if (it == ports.end()) continue;
            --it->second.reservedReplies;
            bool failed = response->empty();
            if (failed) *response = trust::reply(trust::Verdict::unsupported, {});
            if (deliverService(target, *response, true, failed ? Sender::normal : Sender::trustd, true))
                throw std::runtime_error("reserved trustd reply could not be queued");
            if (trace) std::fprintf(stderr, " trustd delivered ticket=%llu port=%x failed=%d\n",
                                    (unsigned long long)ticket, target, failed);
        }
    }

    uint32_t dispatchService(const idroid::ipc::MsgArgs& m, Bytes request, Connection& service) {
        using namespace idroid::ipc;
        constexpr uint32_t oneway = 0x10000000, sync = 0x40000000;
        // Asynchronous XPC also carries a send-once right when the sender
        // supplied a completion handler. Only synchronous calls require it.
        if ((m.id != oneway && m.id != sync) || m.bits != (m.local ? 0x1513u : copySend) ||
            (!m.local && m.id == sync)) return MACH_SEND_INVALID_HEADER;
        if (!ports.at(m.remote).sends || (m.local && !canReceive(m.local))) return MACH_SEND_INVALID_RIGHT;
        if (!service.board) {
            if (!m.local) return MACH_SEND_INVALID_HEADER;
            if (service.keychain)
                return dispatchKeychain(m, request);
            auto payload = request.subspan(sizeof(Header));
            std::vector<uint8_t> body;
            if (systemTrust) {
                auto q = std::make_unique<trust::Request>();
                auto decoded = ioswine::trust::trust_decode_request(payload.data(), uint32_t(payload.size()), q.get());
                ioswine::trust::detail::xw_value root;
                const bool evaluation = decoded == ioswine::trust::TRUST_APPLE_SSL_DECODED ||
                                        decoded == ioswine::trust::TRUST_APPLE_BASIC_X509_DECODED;
                if (trace) {
                    // A shared trustd endpoint also receives non-evaluation operations.
                    auto operation = evaluation ? std::optional<uint64_t>{8} :
                                                  trust::bootstrap::requestOperation(payload);
                    if (operation && *operation == 8)
                        std::fprintf(stderr, " trustd op8 decode=%d certs=%u\n", int(decoded), q->presented.count);
                    else if (operation)
                        std::fprintf(stderr, " trustd op%llu unsupported\n", (unsigned long long)*operation);
                    else
                        std::fprintf(stderr, " trustd unclassifiable request decode=%d\n", int(decoded));
                }
                if (evaluation &&
                    trust::bootstrap::dictionary(payload, root) && trust::bootstrap::inlineValue(root))
                    return submitTrust(m.local, payload);
                body = trust::reply(trust::Verdict::unsupported, {});
            } else body = trust::evaluate(payload, trace);
            return deliverService(m.local, body, true);
        }
        auto& connection = *service.board;
        auto message = ioswine::xpc::decode(request.subspan(sizeof(Header)));
        if (!message) return MACH_SEND_INVALID_DATA;
        if (trace) {
            std::fprintf(stderr, " channel=%llu", static_cast<unsigned long long>(message->cid.value_or(0)));
            for (auto text : {message->command, message->service, message->selector})
                if (!text.empty()) std::fprintf(stderr, " %.*s", int(text.size()), text.data());
        }
        auto nextState = connection;
        auto result = nextState.dispatch(*message, m.local, bundleIdentifier, kernel.display);
        if (!result) return MACH_SEND_INVALID_DATA;
        if (result->target) {
            if (auto error = deliverService(result->target, result->body, m.local != 0)) return error;
        }
        connection = nextState;
        return success;
    }

    uint32_t dispatchKeychain(const idroid::ipc::MsgArgs& m, Bytes request) {
        using namespace idroid::ipc;
        if ((m.id != 0x10000000 && m.id != 0x40000000) || m.bits != 0x1513u || !m.local)
            return MACH_SEND_INVALID_HEADER;
        if (!canReceive(m.local)) return MACH_SEND_INVALID_RIGHT;
        // The operation must leave the store unchanged if the reply cannot be queued.
        if (ports.at(m.local).full(true) || queued + sizeof(Header) + secitem::replyLimit > (4u << 20))
            return MACH_SEND_TIMED_OUT;
        const auto body = keychain.dispatch(request.subspan(sizeof(Header)), trace);
        return deliverService(m.local, body, true);
    }

    uint32_t deliverService(uint32_t target, Bytes body, bool reply, Sender sender = Sender::normal,
                            bool reserved = false) {
        using namespace idroid::ipc;
        if (!reserved && !canReceive(target)) return MACH_SEND_INVALID_DEST;
        auto& port = ports.at(target);
        auto size = uint32_t(sizeof(Header) + body.size());
        // XNU allows send-once replies even on ports with a zero queue limit.
        if (port.full(reply) || queued + size > (4u << 20)) return MACH_SEND_TIMED_OUT;
        Header header{(reply ? 18u : moveSend) << 8, size, 0, target, 0, reply ? 0x20000000u : 0x10000000u};
        std::vector<uint8_t> data(size);
        std::memcpy(data.data(), &header, sizeof header);
        std::memcpy(data.data() + sizeof header, body.data(), body.size());
        port.queue.push_back({std::move(data), {}, 0, false, sender == Sender::normal, {}, sender});
        queued += size;
        if (trace) std::fprintf(stderr, " deliver=%x bytes=%u", target, size);
        return success;
    }

    // Private launchd namespace, adapted from ioswine 6abc931e launchd.c
    // and ipc.c. Service rights use ordinary descriptors. In particular a
    // lookup must not turn the listener into a kernel MIG destination.
    uint32_t serviceRight(const idroid::ipc::MsgArgs& m, uint32_t name, bool checkIn) {
        // libxpc correlates rec_execcnt with the requesting task's audit token.
        const auto execCount = kernel.auditVersion ? kernel.auditVersion : 1u;
        auto body = checkIn ? launchd::checkInReply() : ioswine::xpc::reply(0, true, selfPid, execCount);
        uint32_t words[]{complexMessage | (18u << 8), 0, 0, m.local, 0, 0x20000000, 1, name, 0,
                         (checkIn ? moveReceive : moveSend) << 16};
        words[1] = uint32_t(sizeof words + body.size());
        if (queued + words[1] > (4u << 20)) return idroid::ipc::MACH_SEND_TIMED_OUT;
        Envelope message{std::vector<uint8_t>(words[1]), {}, 0, true, true};
        std::memcpy(message.bytes.data(), words, sizeof words);
        std::memcpy(message.bytes.data() + sizeof words, body.data(), body.size());
        auto& listenerPort = ports.at(name);
        if (checkIn) {
            listenerPort.transit = m.local;
            listenerPort.limit = 16;
        } else {
            ++listenerPort.inFlight;
            ++listenerPort.makeCount;
        }
        ports.at(m.local).queue.push_back(std::move(message));
        queued += words[1];
        return success;
    }

    #include "ports_session.inc"

    std::optional<uint32_t> namedService(const idroid::ipc::MsgArgs& m, Bytes body) {
        if (m.id == launchd::bootstrapCheckIn) {
            auto key = launchd::checkInName(body, launchd::CheckIn::bootstrap);
            // A system process launched under a private alias can use the
            // original bootstrap ABI. WSM still owns the listener grant.
            if (!key || !session.routes(*key) || *key == IUWP_DISPLAY_SERVICE) return {};
            return sharedService(m, true, *key);
        }
        bool checkIn = m.id == 0x40000325;
        if (!checkIn && ((services.empty() && !session.hasServices() && !inheritedNotificationService) ||
                         (m.id != 0x40000324 && m.id != 0x400000cf))) return {};
        auto key = checkIn ? launchd::checkInName(body) : ioswine::xpc::lookupName(body);
        if (!key) {
            if (!checkIn) return {};
            auto error = ioswine::xpc::lookupName(body) ? 124 : 22;
            return deliverService(m.local, ioswine::xpc::reply(error), true);
        }
        // An explicitly provisioned private session can answer the system
        // lookup. Only its non-system alias may be registered by the worker.
        if (!checkIn && isolatedPasteboard && *key == pasteboardName)
            return sharedService(m, false, session.service);
        constexpr std::string_view notificationCenter = "com.apple.system.notification_center";
        constexpr std::string_view notifyListener = "org.iuwp.notifyd";
        if (!checkIn && *key == notificationCenter && inheritedNotificationService)
            return lookupInheritedNotification(m);
        if (!checkIn && *key == notificationCenter && session.routes(notifyListener)) {
            if (trace) std::fprintf(stderr, " bootstrap-lookup=%.*s", int(key->size()), key->data());
            return sharedService(m, false, notifyListener);
        }
        // The same worker can run under a version-specific catalog name.
        // Check-in still goes through its WSM listener role.
        if (*key == privatePasteboard && catalogPasteboard(session.service))
            return sharedService(m, checkIn, session.service);
        if (session.routes(*key) && *key != IUWP_DISPLAY_SERVICE)
            return sharedService(m, checkIn, *key);
        auto entry = services.find(*key);
        if (!checkIn) {
            if (entry == services.end() || !ports.at(entry->second).published) return {};
            if (trace) std::fprintf(stderr, " lookup=%.*s listener=%x", int(key->size()), key->data(), entry->second);
            return serviceRight(m, entry->second, false);
        }
        // Accept application names in this task only. The guest cannot
        // publish a replacement for a system daemon or the host display.
        bool pasted = localPasteboard && *key == pasteboardName;
        if ((!pasted && key->starts_with("com.apple.")) || *key == "com.apple" || *key == IUWP_DISPLAY_SERVICE)
            return deliverService(m.local, ioswine::xpc::reply(124), true);
        if (entry != services.end()) return deliverService(m.local, ioswine::xpc::reply(16), true);
        auto port = services.size() < 64 ? create() : 0;
        if (!port) return deliverService(m.local, ioswine::xpc::reply(3), true);
        if (auto error = serviceRight(m, port, true)) {
            destroy(port);
            return error;
        }
        services.emplace(*key, port);
        if (trace) std::fprintf(stderr, " checkin=%.*s listener=%x", int(key->size()), key->data(), port);
        return success;
    }

    // Adapted from ioswine 6abc931e trust_bridge_ipc.h (MIT, see
    // third_party/ioswine/LICENSE). Recreate the exchange in the private
    // port namespace. Neither guest receives a name from the other task.
    uint32_t checkInService(const idroid::ipc::MsgArgs& m, Bytes body) {
        using namespace idroid::ipc;
        if (m.id == 0x40000388) return deliverService(m.local, launchd::domainInfo(), true);
        if (!trust::checkIn(body)) return deliverService(m.local, ioswine::xpc::reply(124), true);
        if (listener) return deliverService(m.local, ioswine::xpc::reply(16), true);
        if (queued + trustServer->request.size() + 256 > (4u << 20)) {
            trustServer->close();
            return MACH_SEND_TIMED_OUT;
        }
        listener = create();
        peer = create();
        auto callback = create();
        answer = create();
        if (!listener || !peer || !callback || !answer) {
            trustServer->close();
            return MACH_SEND_TIMED_OUT;
        }
        if (auto error = serviceRight(m, listener, true)) {
            trustServer->close();
            return error;
        }
        ports.at(peer).transit = listener;
        ports.at(peer).limit = 6;
        // The other task holds a send right until the entire channel closes.
        // Do not generate MACH_NOTIFY_NO_SENDERS after the first request.
        ports.at(peer).inFlight = 1;
        ports.at(callback).inFlight = 1;
        uint32_t connect[]{complexMessage | (moveSend << 8), 52, 0, listener, 0, 0x77303074,
                           2, peer, 0, moveReceive << 16, callback, 0, moveSend << 16};
        static_assert(sizeof connect == 52);
        Envelope handshake{std::vector<uint8_t>(sizeof connect), {}, 0, true};
        handshake.sender = Sender::client;
        handshake.senderTask = trustServer->client;
        std::memcpy(handshake.bytes.data(), connect, sizeof connect);
        ports.at(listener).queue.push_back(std::move(handshake));
        queued += sizeof connect;
        if (trace) std::fprintf(stderr, " trustd listener=%x peer=%x reply=%x", listener, peer, answer);
        return sendTrustRequest();
    }

    uint32_t sendTrustRequest() {
        const auto& body = trustServer->request;
        auto size = uint32_t(sizeof(Header) + body.size());
        if (!ports.contains(peer) || !ports.contains(answer) || queued + size > (4u << 20)) {
            trustServer->close();
            return idroid::ipc::MACH_SEND_TIMED_OUT;
        }
        Header header{(moveSend << 8) | 18u, size, answer, peer, 0, 0x40000000};
        Envelope message{std::vector<uint8_t>(size), {}, 0, true};
        message.sender = Sender::client;
        message.senderTask = trustServer->client;
        std::memcpy(message.bytes.data(), &header, sizeof header);
        std::memcpy(message.bytes.data() + sizeof header, body.data(), body.size());
        ports.at(peer).queue.push_back(std::move(message));
        queued += size;
        return success;
    }

    void pollVisibility(bool background) {
        if (!kernel.visibility || !kernel.visibility->pending(background)) return;
        for (auto& [_, service] : connections) {
            if (!service.board) continue;
            auto& board = *service.board;
            if (board.scene != FrontBoard::Scene::connected) continue;
            // A background poll asks for the next foreground edge and vice versa.
            auto body = ioswine::scene::visibility(board.workspace, bundleIdentifier, background);
            if (!body.empty() && deliverService(board.callback, body, false) == success) {
                kernel.visibility->delivered();
                if (trace) std::fprintf(stderr, " scene=%s", background ? "foreground" : "background");
            }
            return; // Retry on the next display poll if the port was full.
        }
    }

    template<class Guest>
    uint32_t send(Guest& guest, idroid::ipc::MsgArgs m, std::vector<uint8_t> aux,
                  std::optional<uint32_t> count) {
        using namespace idroid::ipc;
        if (m.send_size < sizeof(Header) || m.send_size % 4 || m.send_size > 65536)
            return MACH_SEND_INVALID_DATA;
        if (m.voucher) {
            if (m.voucher != KernelMessages::taskVoucher || !kernelSends.contains(m.voucher) ||
                ((m.bits >> 16) & 0xff) != copySend) return 0x10000005; // MACH_SEND_INVALID_VOUCHER
            m.bits &= ~0xff0000u;
        }
        bool localDisplay = false;
        if (kernel.display.available() && m.remote == kernel.bootstrapPort &&
            (m.id == 0x400000cf || m.id == 0x40000324) &&
            ports.contains(m.remote) && ports.at(m.remote).shared && ports.at(m.remote).sends) {
            std::vector<uint8_t> body(m.send_size - sizeof(Header));
            if (!guest.copyIn(m.buf + sizeof(Header), body.data(), body.size())) return MACH_SEND_INVALID_DATA;
            auto name = ioswine::xpc::lookupName(body);
            if (trace && name) std::fprintf(stderr, " boot-lookup=%.*s pid=%u ", int(name->size()), name->data(), selfPid);
            if (name && kernel.displayService(*name)) {
                localDisplay = true;
                m.remote = kernel.bootstrap;
            }
        }
        if (sharedSendTarget(m.remote)) {
            auto kr = sendShared(guest, m, count, aux);
            if (trace) std::fprintf(stderr, " ipc=send port=%x id=%x size=%u kr=%x", m.remote, m.id, m.send_size, kr);
            return kr;
        }
        if (kernel.serviceEndpoint(m.remote) && kernelSends.contains(m.remote)) {
            std::vector<uint8_t> request(m.send_size);
            if (!guest.copyIn(m.buf, request.data(), request.size())) return MACH_SEND_INVALID_DATA;
            if (m.remote == kernel.keychainPort && m.local) return dispatchKeychain(m, request);
            return openConnection(m, request, count);
        }
        if (auto it = connections.find(m.remote); it != connections.end()) {
            std::vector<uint8_t> request(m.send_size);
            if (!guest.copyIn(m.buf, request.data(), request.size())) return MACH_SEND_INVALID_DATA;
            return dispatchService(m, request, it->second);
        }
        if (memoryEntries.contains(m.remote)) return MACH_SEND_INVALID_DEST;
        if (localDisplay || kernelSends.contains(m.remote)) {
            constexpr uint32_t makeSendOnce = 21;
            uint32_t expected = copySend | (makeSendOnce << 8);
            if (m.id == idroid::gen::MIG_mach_ports_register ||
                m.id == idroid::gen::MIG_io_service_open_extended ||
                m.id == idroid::gen::MIG_task_set_special_port_from_user ||
                m.id == idroid::gen::MIG_host_set_special_port_from_user ||
                m.id == idroid::gen::MIG_semaphore_destroy || m.id == idroid::gen::MIG_mach_vm_map ||
                KernelMessages::makesMemoryEntry(m.id) ||
                m.id == idroid::gen::MIG_mach_vm_remap || m.id == idroid::gen::MIG_mach_vm_remap_new)
                expected |= 0x80000000u;
            if (m.bits != expected) return MACH_SEND_INVALID_HEADER;
            auto reply = ports.find(m.local);
            if (reply == ports.end() || reply->second.transit) return MACH_SEND_INVALID_RIGHT;
            if (reply->second.full(true)) return MACH_SEND_TIMED_OUT;
            std::vector<uint8_t> request(m.send_size);
            if (!guest.copyIn(m.buf, request.data(), request.size())) return MACH_SEND_INVALID_DATA;
            if (!localDisplay && m.remote == kernel.bootstrap) {
                auto body = Bytes(request).subspan(sizeof(Header));
                if (trustServer) {
                    if (m.id == 0x40000325 || m.id == 0x40000388) return checkInService(m, body);
                } else if (auto code = namedService(m, body)) return *code;
            }
            const auto maxReply = m.remote == kernel.presentPort ? 36 + sizeof(IuwpInput) : 108;
            if (queued + maxReply > (4u << 20)) return MACH_SEND_TIMED_OUT;
            std::vector<uint8_t> outOfLine;
            uint32_t memoryReply = 0;
            auto read = [&](auto... args) { return guest.copyIn(args...); };
            auto write = [&](auto... args) { return guest.copyOut(args...); };
            auto bytes = m.remote == kernel.presentPort ? kernel.submit(m, request, read, write,
                [this](bool live) { return pasteboardListener(live); }) :
                kernel.reply(m, request, outOfLine, [&](uint32_t count, uint32_t policy) {
                auto name = semaphores.size() < 4096 ? newName() : 0;
                if (name) semaphores.emplace(name, Semaphore{count, (policy & 2u) != 0});
                return name;
            }, [&](uint32_t name) {
                if (!kernelSends.contains(name) || !semaphores.erase(name)) return invalidArgument;
                kernelSends.erase(name);
                return success;
            }, [&](uint64_t& length, uint64_t source, uint32_t permission, uint32_t& name) {
                auto kr = makeEntry(guest, length, source, permission, name);
                memoryReply = name;
                return kr;
            }, [&](auto& addr, auto... args) {
                return mapMemory(guest, addr, args...);
            }, [&](auto&... args) {
                return guest.remap(args...);
            }, [&](auto&&... args) {
                return attributes(args...);
            }, [&](auto&&... args) {
                return portContext(args...);
            }, [&](uint32_t connection, uint32_t service) {
                if (!canReceive(connection) || !canReceive(service)) return false;
                bool match = trustServer ? connection == peer && service == listener :
                             ports.at(connection).connectionFor == service && ports.at(service).published;
                if (trace) std::fprintf(stderr, " connection=%x service=%x match=%d", connection, service, match);
                return match;
            }, [&](uint32_t& slot, uint32_t name, bool validateOnly = false) {
                return replaceSpecial(slot, name, validateOnly);
            });
            if (trace && m.remote == KernelMessages::bootstrap && request.size() >= 24) {
                auto name = ioswine::xpc::lookupName(Bytes(request).subspan(24));
                if (name) std::fprintf(stderr, " lookup=%.*s", int(name->size()), name->data());
            }
            using namespace idroid::gen;
            if (trace && request.size() == 52 && (m.id == MIG_task_set_special_port_from_user ||
                                                   m.id == MIG_host_set_special_port_from_user)) {
                std::fprintf(stderr, " mig=%u special-set pid=%u selector=%u name=%x kr=%d", m.id, selfPid,
                             field<uint32_t>(request.data() + 48), field<uint32_t>(request.data() + 28),
                             field<int32_t>(bytes.data() + 32));
            } else if (trace && ((m.id == MIG_task_get_special_port_from_user && request.size() == 36) ||
                                 (m.id == MIG_host_get_special_port_from_user && request.size() == 40))) {
                const bool returnedPort = bytes.size() == 40 && (field<uint32_t>(bytes.data()) & complexMessage);
                std::fprintf(stderr, " mig=%u special-get pid=%u selector=%u name=%x kr=%d", m.id, selfPid,
                             field<uint32_t>(request.data() + request.size() - sizeof(uint32_t)),
                             returnedPort ? field<uint32_t>(bytes.data() + 28) : 0,
                             returnedPort ? 0 : field<int32_t>(bytes.data() + 32));
            } else if (trace && request.size() >= 40 && m.remote != KernelMessages::bootstrap) {
                std::fprintf(stderr, " mig=%u ndr=%u arg0=%u arg1=%u kr=%d", m.id,
                    unsigned(request[28]), field<uint32_t>(request.data() + 32),
                    field<uint32_t>(request.data() + 36), field<int32_t>(bytes.data() + 32));
            }
            if (trace && m.remote == kernel.renderPort)
                std::fprintf(stderr, " render_mig=%u ool=%zu", m.id, outOfLine.size());
            auto cost = bytes.size() + outOfLine.size();
            if (queued + cost > (4u << 20)) return MACH_SEND_TIMED_OUT;
            queued += cost;
            reply->second.queue.push_back({std::move(bytes), {}, 0, false,
                                           m.remote == KernelMessages::bootstrap, std::move(outOfLine)});
            reply->second.queue.back().memoryReply = memoryReply;
            // A special-port reply carries a guest right with a kernel
            // sender. Retain it until copyout or destruction of the queue.
            auto& envelope = reply->second.queue.back();
            if (m.remote == idroid::ipc::kTaskName && m.id == idroid::gen::MIG_mach_ports_lookup &&
                envelope.bytes.size() == 64) {
                for (auto name : kernel.registered) {
                    if (!name) continue;
                    if (auto it = memoryEntries.find(name); it != memoryEntries.end()) ++it->second.inFlight;
                    else ++ports.at(name).inFlight;
                }
                envelope.localDescriptor = true;
            } else if ((m.id == idroid::gen::MIG_task_get_special_port_from_user ||
                 m.id == idroid::gen::MIG_host_get_special_port_from_user) &&
                envelope.bytes.size() == 40 && (field<uint32_t>(envelope.bytes.data()) & complexMessage)) {
                auto it = ports.find(field<uint32_t>(envelope.bytes.data() + 28));
                if (it != ports.end()) {
                    ++it->second.inFlight;
                    envelope.localDescriptor = true;
                }
            }
            if (m.remote == kernel.presentPort && request.size() == sizeof(Header) &&
                (m.id == IUWP_POLL_INPUT || m.id == IUWP_POLL_BACKGROUND))
                pollVisibility(m.id == IUWP_POLL_BACKGROUND);
            return success;
        }
        constexpr uint32_t moveOnce = 18, makeOnce = 21;
        auto destination = m.bits & 255;
        auto reply = (m.bits >> 8) & 255;
        if ((m.bits & 0x7fff0000) || (reply && reply != makeOnce) || bool(m.local) != bool(reply))
            return MACH_SEND_INVALID_HEADER;
        if (reply && !canReceive(m.local)) return MACH_SEND_INVALID_RIGHT;
        auto once = sendOnce.find(m.remote);
        if (destination == moveOnce && once == sendOnce.end()) return MACH_SEND_INVALID_RIGHT;
        auto remote = destination == moveOnce ? once->second : m.remote;
        if (trustServer && answer && destination == moveOnce && remote == answer) {
            if (m.bits != moveOnce || m.id != 0x20000000u || m.send_size < 44) {
                trustServer->close();
                return MACH_SEND_INVALID_HEADER;
            }
            std::vector<uint8_t> payload(m.send_size - sizeof(Header));
            int64_t result = 0;
            if (!guest.copyIn(m.buf + sizeof(Header), payload.data(), payload.size()) ||
                !trust::validateReply(payload, &result)) {
                trustServer->close();
                return MACH_SEND_INVALID_DATA;
            }
            if (trace) std::fprintf(stderr, " trustd reply id=%x bits=%x size=%u verdict=%lld\n",
                                    m.id, m.bits, m.send_size, (long long)result);
            sendOnce.erase(once);
            return trustServer->receive(std::move(payload)) ? sendTrustRequest() : success;
        }
        auto it = ports.find(remote);
        if (it == ports.end()) return MACH_SEND_INVALID_DEST;
        auto& port = it->second;
        if (destination == makeSend && port.transit) return MACH_SEND_INVALID_RIGHT;
        if (destination != moveOnce && destination != makeSend &&
            ((destination != copySend && destination != moveSend) || !port.sends))
            return MACH_SEND_INVALID_RIGHT;
        if (port.full(destination == moveOnce) ||
            queued + m.send_size + aux.size() > maxQueuedBytes)
            return MACH_SEND_TIMED_OUT;
        std::vector<uint8_t> bytes(m.send_size);
        if (!guest.copyIn(m.buf, bytes.data(), bytes.size())) return MACH_SEND_INVALID_DATA;
        std::vector<uint8_t> payload;
        if (m.bits & complexMessage) {
            auto capture = [&](const auto& ranges) {
                return snapshot(guest, ranges, bytes.size() + aux.size(), payload);
            };
            if (auto error = transfer(bytes, remote, destination == moveSend, count, capture)) return error;
        } else if (destination == moveSend) --port.sends;
        // Keep the reply target private until the receiver acquires its send-once name.
        auto bits = ((destination == moveOnce ? moveOnce : moveSend) << 8) | (reply ? moveOnce : 0);
        Header delivered{bits | (m.bits & complexMessage), m.send_size, m.local, remote, 0, m.id};
        std::memcpy(bytes.data(), &delivered, sizeof delivered);
        queued += m.send_size + aux.size() + payload.size();
        port.queue.push_back({std::move(bytes), std::move(aux), m.voucher, true, false, std::move(payload)});
        if (kernel.auditVersion)
            port.queue.back().bootAudit = {selfPid, kernel.uid, kernel.gid, kernel.auditVersion};
        if (destination == moveOnce) sendOnce.erase(once);
        else {
            // XNU retains the destination send right in the queued message.
            // NO_SENDERS waits for the last copyout or discarded message.
            port.queue.back().holdsDestinationSend = true;
            ++port.inFlight;
        }
        return success;
    }

    template<class Guest>
    uint32_t receive(Guest& guest, const idroid::ipc::MsgArgs& m,
                     uint64_t auxBuffer = 0, uint32_t auxCapacity = 0, bool linear = false) {
        using namespace idroid::ipc;
        auto member = readyPort(m.rcv_name);
        if (!member) return sets.contains(m.rcv_name) ? MACH_RCV_TIMED_OUT : MACH_RCV_INVALID_NAME;
        if (ports.at(member).pendingMessages) pollShared(member);
        auto it = ports.find(member);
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
            if (!linear && (m.options & 8) && m.rcv_size >= 16 && !guest.copyOut(m.buf + 12, &member, 4))
                return MACH_RCV_INVALID_DATA;
            if (auxBuffer && !guest.copyOut(auxBuffer, &auxSize, 4)) return MACH_RCV_INVALID_DATA;
            return MACH_RCV_TOO_LARGE;
        }
        uint32_t bodyError = success;
        if (!small) {
            if (!guest.accessible(m.buf, size + trailerBytes, 2)) return MACH_RCV_INVALID_DATA;
            if (auxBuffer && !guest.accessible(auxBuffer, auxSize ? auxSize : 8, 2))
                return MACH_RCV_INVALID_DATA;
            bool local = envelope.local;
            if (local && bytes[0] == 18) {
                auto target = field<uint32_t>(bytes.data() + 8);
                bool remote = envelope.sender == Sender::session;
                auto name = remote || ports.contains(target) ? newName() : UINT32_MAX;
                if (!name) return MACH_RCV_INVALID_DATA;
                if (remote) {
                    if (session.lost()) name = UINT32_MAX;
                    else sessionOnce.emplace(name, target);
                } else if (name != UINT32_MAX) sendOnce.emplace(name, target);
                std::memcpy(bytes.data() + 8, &name, 4);
            }
            uint32_t uid = local ? kernel.uid : 0, gid = local ? kernel.gid : 0;
            // Sender identity belongs to the destination service, never to
            // fields supplied in the guest's request. The bootstrap namespace
            // is owned by guest PID 1. Kernel MIG replies have PID 0.
            uint32_t pid = local ? selfPid : envelope.bootstrap ? 1u : 0u;
            if (envelope.bootstrap) { uid = gid = 0; pid = 1; }
            if (envelope.sender == Sender::trustd) { uid = gid = trustUid; pid = trustPid; }
            if (envelope.sender == Sender::client) {
                uid = gid = 501;
                pid = envelope.senderTask;
                if (trace) std::fprintf(stderr, " trustd audit-caller=%u ", pid);
            }
            auto asid = local && !envelope.bootstrap && envelope.sender == Sender::normal ? selfPid : 0u;
            if (envelope.sender == Sender::session) {
                // Sessiond assigns the identity, never the Mach header.
                pid = asid = envelope.senderTask;
                uid = gid = pid ? 501u : 0u;
            }
            auto context = it->second.context;
            auto auditUid = uid;
            uint32_t version = kernel.auditVersion ? 0 : (pid ? 1u : 0u);
            if (envelope.bootAudit.pid) {
                pid = envelope.bootAudit.pid;
                uid = envelope.bootAudit.uid;
                gid = envelope.bootAudit.gid;
                // No guest audit login/session is established during system boot.
                auditUid = UINT32_MAX;
                asid = 0;
                version = envelope.bootAudit.version;
            }
            uint32_t trailer[] = {0, trailerBytes, it->second.sequence, uid, pid ? gid : 1u,
                                  auditUid, uid, gid, uid, gid, pid, asid, version,
                                  uint32_t(context), uint32_t(context >> 32), 0, 0};
            // Install transferred rights only when the message leaves the queue.
            bodyError = copyout(guest, envelope, false);
            // The kernel display service returns a single OOL plist.
            if (!local && !envelope.outOfLine.empty())
                bodyError = mapPayload(guest, bytes.data() + 28, envelope.outOfLine);
            if (!local && !envelope.localDescriptor && size >= 40 && (field<uint32_t>(bytes.data()) & 0x80000000u) &&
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
        if (small) {
            dropReply(envelope);
            copyout(guest, envelope, true);
        }
        ++it->second.sequence;
        bool held = envelope.holdsDestinationSend;
        discard(envelope);
        q.pop_front();
        if (held) {
            --it->second.inFlight;
            checkSenders(it->second);
        }
        if (q.size() < it->second.limit) writable(member);
        if (member != m.rcv_name) {
            auto& list = sets.at(m.rcv_name);
            auto pos = std::find(list.begin(), list.end(), member);
            std::rotate(pos, pos + 1, list.end());
        }
        if (bodyError) return bodyError;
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
        m.timeout_ms = (m.options & 0x10) ? uint32_t(a[packed ? 7 : 5]) : 0;
        constexpr uint32_t makeSendOnce = 21;
        const bool sharedReply = (m.options & 3) == 3 && m.local && m.local == m.rcv_name &&
                                 ((m.bits >> 8) & 255) == makeSendOnce && sharedSendTarget(m.remote);
        if (m.options & 1)
            if (auto code = send(guest, m, std::move(aux), packed ? std::optional(uint32_t(a[5])) : std::nullopt))
                return code;
        if (receiveBuffer) m.buf = receiveBuffer;
        if ((m.options & 2) && (m.options & vectorOption) &&
            (!uint32_t(a[6]) || (uint32_t(a[6]) == 2 && (!auxBuffer || auxCapacity < 8))))
            return 0x10004013;
        if (m.options & 2) {
            auto result = receive(guest, m, auxBuffer, auxCapacity);
            if (result != MACH_RCV_TIMED_OUT || !guest.memory.hasThreadPointer()) return result;
            auto deadline = Clock::time_point::max();
            if (m.options & 0x100) { // MACH_RCV_TIMEOUT
                auto ms = uint32_t(a[packed ? 7 : 5]);
                if (!ms) return result;
                deadline = Clock::now() + std::chrono::milliseconds(ms);
            }
            // The send phase has completed, including any moved rights. Only
            // retry receive when a reply arrives, the transport dies or the timeout fires.
            receivers.push_back({guest.current, m, auxBuffer, auxCapacity, deadline, sharedReply});
            blocking = true;
        }
        return success;
    }

public:
    void setNameLimits(uint32_t soft, uint32_t hard) {
        // Keep the host resource ceiling even for a larger guest allowance.
        if (hard) nameLimit = std::min(nameLimit, hard);
        nameWarning = soft;
    }
    std::shared_ptr<void> readerMapping(uint64_t& address, uint32_t length) {
        return length <= maxSessionPayload ? session.mapping(address, length) : nullptr;
    }
    bool blocking = false;
    bool awaitingService() const { return !pendingTrust.empty(); }
    void waitForService(Clock::time_point when) { trustClient->waitUntil(when); }
    Clock::time_point nextTimer() const {
        auto next = awaitingService() ? std::min(sessionPoll, pendingTrust.front().deadline) : sessionPoll;
        for (auto& [_, deadline] : timers)
            if (deadline) next = std::min(next, machDeadline(*deadline));
        return next;
    }
    void fireTimers() {
        if (sessionPoll != Clock::time_point::max()) pollShared();
        if (awaitingService()) collectTrust();
        if (timers.empty()) return;
        auto now = idroid::commpage::absolute_time();
        for (auto& [name, deadline] : timers) {
            if (!deadline || *deadline > now) continue;
            deadline.reset();
            // mk_timer_expire_msg_t is a Mach header followed by three
            // reserved uint64_t fields. Delivery uses the normal port queue.
            auto& port = ports.at(name);
            constexpr uint32_t size = sizeof(Header) + 3 * sizeof(uint64_t);
            if (port.full() || queued + size > (4u << 20)) continue;
            Header h{moveSend << 8, size, 0, name, 0, 0};
            std::vector<uint8_t> bytes(size);
            std::memcpy(bytes.data(), &h, sizeof h);
            port.queue.push_back({std::move(bytes), {}});
            queued += size;
        }
    }
    bool receiverReady() const {
        for (auto& w : semaphoreWaiters)
            if (w.signalled || !semaphores.contains(w.name) || w.deadline <= Clock::now()) return true;
        for (auto& w : receivers) {
            auto name = w.message.rcv_name;
            if (!receivable(name) || messageReady(name) || (w.sharedReply && sessionDisconnected) ||
                w.deadline <= Clock::now()) return true;
        }
        return false;
    }
    template<class Guest, class Notify>
    Clock::time_point pollReceivers(Guest& guest, Notify notify) {
        using namespace idroid::ipc;
        auto next = Clock::time_point::max();
        for (auto it = semaphoreWaiters.begin(); it != semaphoreWaiters.end();) {
            uint32_t result;
            if (it->signalled) result = success;
            else if (!semaphores.contains(it->name)) result = terminated;
            else if (it->deadline <= Clock::now()) result = timedOut;
            else {
                next = std::min(next, it->deadline);
                ++it;
                continue;
            }
            notify(it->thread, result);
            it = semaphoreWaiters.erase(it);
        }
        for (auto it = receivers.begin(); it != receivers.end();) {
            auto name = it->message.rcv_name;
            uint32_t result;
            if (!receivable(name)) result = MACH_RCV_PORT_DIED;
            else if (messageReady(name)) result = receive(guest, it->message, it->auxBuffer, it->auxCapacity);
            else if (it->sharedReply && sessionDisconnected) {
                // Losing the transport also loses the outbound send-once right.
                // Deliver its notification on the still-valid local receive right.
                constexpr uint32_t notifySendOnce = 71;
                if (trace) std::fprintf(stderr, " ipc=reply-abandoned port=%x ", name);
                result = this->notify(name, notifySendOnce, 0)
                    ? receive(guest, it->message, it->auxBuffer, it->auxCapacity) : MACH_RCV_PORT_DIED;
            } else if (it->deadline <= Clock::now()) result = MACH_RCV_TIMED_OUT;
            else {
                next = std::min(next, it->deadline);
                ++it;
                continue;
            }
            notify(it->thread, result);
            it = receivers.erase(it);
        }
        return next;
    }
    static uint32_t trailerSize(uint32_t options) {
        constexpr uint32_t sizes[] = {8, 12, 20, 52, 60};
        auto elements = (options >> 24) & 15;
        return elements < std::size(sizes) ? sizes[elements] : 68;
    }
    bool canReceive(uint64_t name) const {
        auto it = ports.find(uint32_t(name));
        return name <= UINT32_MAX && it != ports.end() && !it->second.transit;
    }
    bool receivable(uint64_t name) const {
        return name <= UINT32_MAX && (sets.contains(uint32_t(name)) || canReceive(name));
    }
    size_t messageSize(uint64_t name) const {
        auto member = name <= UINT32_MAX ? readyPort(uint32_t(name)) : 0;
        if (!member) return 0;
        auto& messages = ports.at(member).queue;
        return messages.empty() ? 0 : messages.front().bytes.size();
    }
    bool messageReady(uint64_t name) const {
        auto member = name <= UINT32_MAX ? readyPort(uint32_t(name)) : 0;
        return member && (!ports.at(member).queue.empty() || ports.at(member).pendingMessages);
    }
    template<class Guest, class Event>
    void deliver(Guest& guest, Event& e, uint64_t& top, uint64_t& bottom, bool downward = true) {
        using namespace idroid::ipc;
        auto member = readyPort(uint32_t(e.ident));
        if (!(e.fflags & 2)) {
            e.data = member;
            e.fflags = 0;
            return;
        }
        if (member && ports.at(member).pendingMessages) pollShared(member);
        auto size = member && !ports.at(member).queue.empty() ? ports.at(member).queue.front().bytes.size() : 0;
        auto aux = size ? ports.at(member).queue.front().aux.size() : 0;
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
        // A body error still delivers the header and the other descriptors.
        bool delivered = !result || result == receiveVmError;
        if (delivered && automatic) {
            if (downward) top = m.buf;
            else bottom += total;
        }
        e.data = (result == MACH_RCV_TOO_LARGE && (e.fflags & 8)) ? member : 0;
        e.fflags = result;
        e.ext[0] = delivered ? m.buf : 0;
        e.ext[1] = result == MACH_RCV_TOO_LARGE ? size : delivered ? total - aux : 0;
        e.ext[2] = 0;
        e.ext[3] = aux;
    }
    uint32_t selfPid;
    bool trace = false;
    bool localPasteboard = false;
    void enableIOKit() {
        kernel.ioMain = newName();
        kernel.amfiService = newName();
        kernel.amfiClient = newName();
    }
    std::shared_ptr<SharedEntry> registeredEntry(uint32_t name) const {
        auto it = memoryEntries.find(name);
        if (it == memoryEntries.end() || !kernelSends.contains(name)) return {};
        return it->second.section;
    }
    void adoptRegisteredEntry(const std::shared_ptr<SharedEntry>& entry) {
        auto name = newName();
        if (!name || entry->length % kPage || entry->length > (64u << 20) - entryBytes)
            throw std::runtime_error("invalid registered memory entry");
        MemoryEntry value{{}, entry->protection, 1};
        value.section = entry;
        for (size_t i = 0; i < entry->length; i += kPage)
            value.shared.emplace_back(entry->view, static_cast<uint8_t*>(entry->view.get()) + i);
        memoryEntries.emplace(name, std::move(value));
        entryBytes += entry->length;
        inheritedMemory = name;
        kernel.registered[0] = name;
        if (trace) std::fprintf(stderr, "registered-memory=%x length=%x\n", name, entry->length);
    }
    bool canWatch(uint32_t name) const {
        auto it = ports.find(name);
        return it != ports.end() && canReceive(name) && it->second.sends && it->second.importance &&
               !it->second.watchPid && !it->second.specialReply && !timers.contains(name);
    }
    void watch(uint32_t name, uint32_t pid) {
        auto& port = ports.at(name);
        port.watchPid = pid;
        ++port.inFlight;
    }
    void unwatch(uint32_t pid) {
        for (auto& [name, port] : ports) {
            if (port.watchPid != pid) continue;
            port.watchPid = 0;
            --port.inFlight;
            checkSenders(port);
        }
    }
    uint32_t inheritedSend(uint32_t name) const {
        auto it = ports.find(name);
        if (it == ports.end() || it->second.transit != UINT32_MAX ||
            (!it->second.sends && !it->second.inFlight)) return 0;
        return it->second.shared;
    }
    bool hasBootstrapSend(uint32_t name) const {
        auto it = ports.find(name);
        return it != ports.end() && it->second.sends && !it->second.specialReply &&
               !timers.contains(name) && !it->second.published && !it->second.connectionFor;
    }
    BootstrapEndpoint copyChildBootstrap(bool registered, uint32_t special, bool explicitSpecial,
                                         BootAudit childAudit) {
        auto it = ports.find(registered ? kernel.registered[0] : special);
        // Registered slot zero and TASK_BOOTSTRAP_PORT are independent rights.
        auto second = registered ? special : 0;
        if (it == ports.end() || !canReceive(it->first) ||
            ((!registered && explicitSpecial) ? !hasBootstrapSend(special) : !it->second.inFlight)) return {};
        if (second) {
            auto target = ports.find(second);
            if (target == ports.end() || target == it || !canReceive(second) ||
                (explicitSpecial ? !hasBootstrapSend(second) : !target->second.inFlight)) return {};
        }
        auto& port = it->second;
        // Only the send right crosses the worker boundary. The receive
        // right, including its guard and context, stays in the parent.
        if (port.published || port.connectionFor || timers.contains(it->first) ||
            !session.bootRoot({selfPid, kernel.uid, kernel.gid, kernel.auditVersion})) return {};
        // Prepare both host aliases before handing either to the worker.
        // Roll back new aliases and added send references on every failure.
        struct Shadow {
            SessionIpc& session;
            Port& port;
            uint32_t raw = 0;
            bool inserted = false;

            bool prepare() {
                raw = port.shared ? port.shared : session.call(SessionIpc::allocate);
                if (!raw || (!port.shared && session.call(SessionIpc::limit, raw, port.limit))) return false;
                if (!(session.call(SessionIpc::type, raw) & idroid::ipc::TYPE_SEND)) {
                    if (session.call(SessionIpc::insert, raw)) return false;
                    inserted = true;
                }
                return true;
            }
            void commit() {
                port.shared = std::exchange(raw, 0u);
                port.bootstrapShadow = true;
            }
            ~Shadow() {
                if (!raw) return;
                if (!port.shared) session.call(SessionIpc::destroy, raw);
                else if (inserted) session.call(SessionIpc::release, raw);
            }
        };
        Shadow primary{session, port};
        Shadow secondary{session, second ? ports.at(second) : port};
        if (!primary.prepare() || (second && !secondary.prepare())) return {};
        auto child = session.copyBootstrap(primary.raw, childAudit, secondary.raw);
        if (!child.name) return {};
        primary.commit();
        if (second) secondary.commit();
        sessionPoll = Clock::now();
        if (trace) std::fprintf(stderr, " ipc=boot-copy port=%x task=%u", it->first, session.call(SessionIpc::pid));
        return child;
    }

    void adoptChildBootstrap(BootstrapEndpoint& endpoint, bool registered) {
        auto raw = endpoint.name;
        if (!raw || !session.bootChild(endpoint) ||
            (endpoint.second && (!registered || raw == endpoint.second ||
             session.call(SessionIpc::type, endpoint.second) != idroid::ipc::TYPE_SEND)))
            throw std::runtime_error("cannot attach inherited bootstrap right");
        auto name = create();
        if (!name) throw std::runtime_error("cannot allocate inherited bootstrap right");
        auto& port = ports.at(name);
        port.shared = raw;
        port.transit = UINT32_MAX;
        port.inFlight = 1; // The task slot retains one send reference.
        port.bootstrapShadow = true;
        inheritedBootstrap = name;
        (registered ? kernel.registered[0] : kernel.bootstrapPort) = name;
        if (endpoint.second) {
            auto second = create();
            if (!second) throw std::runtime_error("cannot allocate secondary launch bootstrap port");
            auto& port2 = ports.at(second);
            port2.shared = endpoint.second;
            port2.transit = UINT32_MAX;
            port2.inFlight = 1;
            port2.bootstrapShadow = true;
            kernel.bootstrapPort = second;
        }
        sessionPoll = Clock::now();
        if (trace) std::fprintf(stderr, "ipc=boot-adopt port=%x task=%u\n", name, session.call(SessionIpc::pid));
    }

    // The supervisor supplies a distinct, one-use endpoint copied from an
    // actual send right. The guest's ordinary bootstrap slot stays local.
    bool adoptNotificationService(NotificationEndpoint& grant) {
        auto& endpoint = grant.endpoint;
        const auto identity = grant.identity;
        if (!NotificationEndpoint::validIdentity(identity) || identity.pid != selfPid ||
            identity.uid != kernel.uid || identity.gid != kernel.gid) return false;
        if (inheritedNotificationService || !endpoint.name || !endpoint.input ||
            !endpoint.output || endpoint.attached || endpoint.input.get() == endpoint.output.get() ||
            GetFileType(endpoint.input.get()) != FILE_TYPE_PIPE ||
            GetFileType(endpoint.output.get()) != FILE_TYPE_PIPE) return false;
        const auto name = create();
        if (!name) return false;
        if (!session.bootChild(endpoint)) {
            destroy(name);
            return false;
        }
        auto& port = ports.at(name);
        port.shared = std::exchange(endpoint.name, 0u);
        endpoint.attached.reset(); // The running application owns the task now.
        port.transit = UINT32_MAX;
        // Keep the supervised reference independently of visible guest urefs.
        port.inFlight = 1;
        inheritedNotificationService = name;
        kernel.auditVersion = identity.version;
        sessionPoll = Clock::now();
        return true;
    }

    struct ExecPorts { bool bootstrap, registeredBootstrap, registeredMemory; };
    std::optional<ExecPorts> execPorts() {
        const auto bootstrap = kernel.bootstrapPort;
        const auto registered = kernel.registered[0];
        if ((bootstrap && bootstrap != inheritedBootstrap) || kernel.registered[1] || kernel.registered[2] ||
            (registered && (registered == bootstrap ||
                            (registered != inheritedBootstrap && registered != inheritedMemory)))) return {};

        const bool registeredBootstrap = registered && registered == inheritedBootstrap;
        const bool keepBootstrap = bootstrap || registeredBootstrap;
        if (keepBootstrap) {
            // Carry the same live send right already held by this worker's
            // WSM task. Ports created by the discarded image stay local.
            auto port = ports.find(inheritedBootstrap);
            if (port == ports.end() || !port->second.bootstrapShadow || !port->second.shared ||
                !port->second.inFlight || session.call(SessionIpc::type, port->second.shared) != idroid::ipc::TYPE_SEND)
                return {};
        }
        return ExecPorts{keepBootstrap, registeredBootstrap, registered && registered == inheritedMemory};
    }

    void configurePasteboard(bool local, bool isolated) {
        if (isolated && (local || (session.service != privatePasteboard && !catalogPasteboard(session.service))))
            throw std::runtime_error("isolated pasteboard requires a private pasteboard session");
        localPasteboard = local;
        isolatedPasteboard = isolated;
    }
    size_t ipcEntries(uint32_t threshold = 0) const {
        // Index zero is reserved. Track guest names, including dead names and
        // sets, once each. WSM aliases and message-held rights add no guest name.
        const auto upperBound = 1 + ports.size() + sets.size() + kernelSends.size() + sendOnce.size() +
            sessionOnce.size() + deadNames.size();
        if (upperBound <= threshold) return upperBound;
        auto hidden = std::ranges::count_if(ports, [](const auto& named) {
            const auto& port = named.second;
            return port.transit && !port.sends;
        });
        return upperBound - size_t(hidden);
    }
    explicit Ports(uint32_t pid) : selfPid(pid) {}
    KernelMessages kernel;
    void enableKeychain() { kernel.keychainPort = newName(); }
    void enableTrust(const trust::Client& client, trust::Channel* server) {
        trustServer = server;
        if (server) {
            kernel.uid = kernel.gid = trustUid;
            selfPid = kernel.pid = trustPid;
        } else {
            systemTrust = client;
            kernel.trustPort = newName();
        }
    }
    void setDisplay(Display display, std::string_view bundle = {}, Present present = {},
                    PollPointer poll = {}, PollInput input = {}, PickDocument pick = {},
                    SceneVisibility* visibility = nullptr, std::function<bool(bool wheelOnly)> waiting = {}) {
        kernel.display = display;
        if (display.available()) {
            kernel.displayPort = newName();
            kernel.renderPort = newName();
            if (present) {
                kernel.present = std::move(present);
                kernel.pollPointer = std::move(poll);
                kernel.pollInput = std::move(input);
                kernel.inputWaiting = std::move(waiting);
                kernel.pickDocument = std::move(pick);
                kernel.visibility = visibility;
                kernel.presentPort = newName();
            }
            if (!bundle.empty()) {
                bundleIdentifier = bundle;
                kernel.frontBoardPort = newName();
                kernel.hidPort = newName();
            }
        }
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
    uint32_t createThreadPort() { return copySendRight(newName()); }
    void retireThreadPort() {
        // Drop libpthread's own reference. Other send rights turn into
        // dead names, so an old port can never identify the next thread.
        auto name = std::exchange(threadName, 0u);
        auto right = kernelSends.extract(name);
        if (!right) return;
        if (right.mapped() > 1) deadNames[name] = right.mapped() - 1;
        nameGone(name, true);
    }
    static constexpr uint32_t MACH_RCV_INVALID_DATA = 0x10004008;
    template<class Guest>
    uint32_t trap(Guest& guest, int64_t number, const Args& a) {
        using namespace idroid::gen;
        using namespace idroid::ipc;
        switch (number) {
        case M_task_self_trap: return copySendRight(kTaskName);
        case M_mk_timer_create_trap: {
            auto name = create();
            if (name) {
                ports.at(name).movable = false;
                timers.try_emplace(name);
            }
            return name;
        }
        case M_mk_timer_destroy_trap: case M_mk_timer_arm_trap:
        case M_mk_timer_arm_leeway_trap: case M_mk_timer_cancel_trap: {
            auto name = uint32_t(a[0]);
            if (!canReceive(name)) return invalidName;
            auto it = timers.find(name);
            if (it == timers.end()) return invalidArgument;
            if (number == M_mk_timer_destroy_trap) destroy(name);
            else if (number == M_mk_timer_cancel_trap) {
                auto ticks = it->second.value_or(0);
                it->second.reset();
                if (a[1] && !guest.copyOut(a[1], &ticks, sizeof ticks)) return 5;
            } else {
                it->second = a[number == M_mk_timer_arm_trap ? 1 : 2];
                fireTimers();
            }
            return success;
        }
        case M__kernelrpc_mach_port_request_notification_trap: return requestNotification(guest, a);
        case M__kernelrpc_mach_port_guard_trap:
        case M__kernelrpc_mach_port_unguard_trap: {
            if (a[0] != kTaskName || !kernelSends.contains(kTaskName)) return MACH_SEND_INVALID_DEST;
            auto name = uint32_t(a[1]);
            if (auto kr = receiveRight(name)) return kr;
            auto& port = ports.at(name);
            if (number == M__kernelrpc_mach_port_guard_trap) {
                if (port.context) return invalidArgument;
                port.context = a[2];
                port.guarded = true;
                port.strict = a[3] != 0;
            } else {
                if (!port.guarded || port.context != a[2]) return invalidArgument;
                port.context = 0;
                port.guarded = port.strict = false;
            }
            return success;
        }
        case M__kernelrpc_mach_port_get_attributes_trap: {
            if (uint32_t(a[0]) != kTaskName || !kernelSends.contains(kTaskName)) return MACH_SEND_INVALID_DEST;
            uint32_t count;
            if (!guest.copyIn(a[4], &count, sizeof count)) return invalidAddress;
            KernelMessages::PortInfo info{};
            auto kr = attributes(uint32_t(a[1]), uint32_t(a[2]), info, count, false);
            if (kr) return kr;
            if (!guest.copyOut(a[4], &count, sizeof count)) return invalidAddress;
            if (count && !guest.copyOut(a[3], info.data(), count * sizeof(uint32_t))) return invalidAddress;
            return success;
        }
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
            auto& sem = semaphores.at(name);
            // Only a single signal without a waiter creates a future permit.
            // Reserve each grant immediately so another wait cannot steal it.
            if (number == M_semaphore_signal_trap || number == M_semaphore_signal_all_trap) {
                bool all = number == M_semaphore_signal_all_trap;
                auto now = Clock::now();
                SemaphoreWait* chosen = nullptr;
                for (auto& waiter : semaphoreWaiters) {
                    if (waiter.name != name || waiter.signalled || waiter.deadline <= now) continue;
                    if (all) waiter.signalled = true;
                    else {
                        chosen = &waiter;
                        if (!sem.lifo) break;
                    }
                }
                if (chosen) chosen->signalled = true;
                else if (!all) {
                    if (sem.count == INT32_MAX) return shortage;
                    ++sem.count;
                }
                return success;
            }
            bool timed = number == M_semaphore_timedwait_trap;
            auto sec = uint32_t(a[1]), nsec = uint32_t(a[2]);
            if (timed && nsec >= 1000000000) return invalidValue;
            if (sem.count) { --sem.count; return success; }
            if (timed && !sec && !nsec) return timedOut;
            if (!guest.memory.hasThreadPointer()) return unsupported;
            auto deadline = Clock::time_point::max();
            if (timed) deadline = Clock::now() + std::chrono::seconds(sec) + std::chrono::nanoseconds(nsec);
            semaphoreWaiters.push_back({guest.current, name, deadline});
            blocking = true;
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
        case M_thread_get_special_reply_port: {
            auto name = create();
            if (name) ports.at(name).specialReply = true;
            return name;
        }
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
            if ((opts.flags & queueLimit) && opts.limit > maxQueueLimit) return invalidArgument;
            auto name = create();
            if (!name) return shortage;
            auto& port = ports.at(name);
            port.context = a[2];
            port.guarded = opts.flags & contextGuard;
            port.strict = opts.flags & 0x20; // MPO_STRICT
            if (selfPid == 1 && (opts.flags & 0x400) && port.guarded && port.strict)
                port.launchGuard = port.context;
            port.tempOwner = opts.flags & 0x04; // MPO_TEMPOWNER also enables donation.
            port.importance = port.tempOwner || (opts.flags & (0x08 | 0x40));
            port.movable = !(opts.flags & 0x80); // MPO_IMMOVABLE_RECEIVE
            if (opts.flags & 0x800) { // MPO_CONNECTION_PORT
                auto service = ports.find(uint32_t(opts.reserved));
                if (service != ports.end() && service->second.published && service->second.sends)
                    port.connectionFor = service->first;
            }
            if (opts.flags & queueLimit) port.limit = opts.limit;
            if (opts.flags & insertSend) port.sends = 1;
            port.makeCount = port.sends;
            guest.copyOut(a[3], &name, sizeof name);
            return success;
        }
        case M__kernelrpc_mach_port_destruct_trap:
            break;
        case M__kernelrpc_mach_port_allocate_trap: {
            if (a[0] != kTaskName || (a[1] != 1 && a[1] != 3)) return invalidArgument;
            if (!guest.accessible(a[2], sizeof(uint32_t), 2)) return invalidAddress;
            auto name = a[1] == 3 ? newName() : create();
            if (!name) return shortage;
            if (a[1] == 3) sets.try_emplace(name);
            guest.copyOut(a[2], &name, sizeof name);
            return success;
        }
        case M__kernelrpc_mach_port_insert_member_trap:
        case M__kernelrpc_mach_port_extract_member_trap:
        case M__kernelrpc_mach_port_move_member_trap:
            if (a[0] != kTaskName) return invalidArgument;
            return membership(number, uint32_t(a[1]), uint32_t(a[2]));
        case M__kernelrpc_mach_port_insert_right_trap:
        case M__kernelrpc_mach_port_deallocate_trap:
        case M__kernelrpc_mach_port_mod_refs_trap:
        case M__kernelrpc_mach_port_type_trap: break;
        default: return unsupported;
        }
        if (a[0] != kTaskName) return invalidArgument;
        refreshSharedName(uint32_t(a[1]));
        if (auto set = sets.find(uint32_t(a[1])); set != sets.end()) {
            if (number == M__kernelrpc_mach_port_type_trap) {
                uint32_t type = TYPE_PORT_SET;
                return guest.copyOut(a[2], &type, sizeof type) ? success : invalidAddress;
            }
            if (number != M__kernelrpc_mach_port_mod_refs_trap || a[2] != 3) return invalidRight;
            if (!int32_t(a[3])) return success;
            if (int32_t(a[3]) != -1) return invalidArgument;
            sets.erase(set);
            return success;
        }
        if (auto dead = deadNames.find(uint32_t(a[1])); dead != deadNames.end()) {
            if (number == M__kernelrpc_mach_port_type_trap) {
                uint32_t type = TYPE_DEAD_NAME;
                return guest.copyOut(a[2], &type, sizeof type) ? success : invalidAddress;
            }
            int64_t delta = -1;
            if (number == M__kernelrpc_mach_port_mod_refs_trap && a[2] == 4) delta = int32_t(a[3]);
            else if (number != M__kernelrpc_mach_port_deallocate_trap) return invalidRight;
            auto count = dead->second + delta;
            if (count < 0 || count > 65535) return invalidArgument;
            if (count) dead->second = uint32_t(count);
            else deadNames.erase(dead);
            return success;
        }
        if (auto once = sessionOnce.find(uint32_t(a[1])); once != sessionOnce.end()) {
            if (number == M__kernelrpc_mach_port_type_trap) {
                uint32_t type = TYPE_SEND_ONCE;
                return guest.copyOut(a[2], &type, sizeof type) ? success : invalidAddress;
            }
            if (number != M__kernelrpc_mach_port_deallocate_trap) return invalidRight;
            session.call(SessionIpc::release, once->second);
            sessionOnce.erase(once);
            nameGone(uint32_t(a[1]), false);
            return success;
        }
        if (auto once = sendOnce.find(uint32_t(a[1])); once != sendOnce.end()) {
            if (number == M__kernelrpc_mach_port_type_trap) {
                uint32_t type = TYPE_SEND_ONCE;
                return guest.copyOut(a[2], &type, sizeof type) ? success : invalidAddress;
            }
            if (number != M__kernelrpc_mach_port_deallocate_trap) return invalidRight;
            notify(once->second, 71, 0);
            sendOnce.erase(once);
            return success;
        }
        if (auto send = kernelSends.find(uint32_t(a[1])); send != kernelSends.end()) {
            if (number == M__kernelrpc_mach_port_type_trap) {
                uint32_t type = TYPE_SEND;
                return guest.copyOut(a[2], &type, sizeof type) ? success : invalidAddress;
            }
            int64_t delta = -1;
            if (number == M__kernelrpc_mach_port_insert_right_trap && a[1] == a[2] && a[3] == copySend) delta = 1;
            else if (number == M__kernelrpc_mach_port_mod_refs_trap && !a[2]) delta = int32_t(a[3]);
            else if (number != M__kernelrpc_mach_port_deallocate_trap) return invalidRight;
            int64_t refs = send->second + delta;
            if (refs < 0 || refs > 65535) return invalidArgument;
            send->second = uint32_t(refs);
            if (!refs) {
                nameGone(send->first, false);
                semaphores.erase(send->first);
                if (send->first == threadName) threadName = 0;
                if (send->first == restrictedName) restrictedName = 0;
                kernelSends.erase(send);
                collectEntry(uint32_t(a[1]));
            }
            return success;
        }
        auto it = ports.find(uint32_t(a[1]));
        if (it == ports.end()) return invalidName;
        auto& p = it->second;
        if (number == M__kernelrpc_mach_port_type_trap) {
            uint32_t type = (p.transit ? 0u : TYPE_RECEIVE) | (p.sends ? TYPE_SEND : 0u);
            if (!type) return invalidName;
            return guest.copyOut(a[2], &type, sizeof type) ? success : invalidAddress;
        }
        if (number == M__kernelrpc_mach_port_destruct_trap) {
            if (p.transit) return invalidRight;
            if (p.guarded && a[3] != p.context) return invalidArgument;
            auto refs = int64_t(p.sends) + int32_t(a[2]);
            if (refs < 0 || refs > p.sends) return invalidRight;
            p.sends = uint32_t(refs);
            destroy(it->first);
        } else if (number == M__kernelrpc_mach_port_insert_right_trap) {
            if (a[1] != a[2] || (a[3] != makeSend && a[3] != copySend)) return invalidArgument;
            const bool make = a[3] == makeSend;
            if (make ? bool(p.transit) : !p.sends) return invalidRight;
            if (p.sends >= (make ? 65534u : 65535u)) return shortage;
            ++p.sends;
            if (make) ++p.makeCount;
        } else if (number == M__kernelrpc_mach_port_deallocate_trap) {
            if (!p.sends) return invalidRight;
            --p.sends;
            checkSenders(p);
        } else if (!a[2]) { // MACH_PORT_RIGHT_SEND
            if (!p.sends) return invalidRight;
            auto refs = int64_t(p.sends) + int32_t(a[3]);
            if (refs < 0 || refs > 65535) return invalidArgument;
            p.sends = uint32_t(refs);
            checkSenders(p);
        } else {
            if (a[2] != 1 || int32_t(a[3]) != -1 || p.guarded) return unsupported;
            if (p.transit) return invalidRight;
            destroy(it->first);
        }
        if (ports.contains(uint32_t(a[1])) && p.shared && !p.sends && !p.inFlight && p.transit == UINT32_MAX)
            destroy(uint32_t(a[1]));
        releaseConnections();
        return success;
    }
};
} // namespace iuwp
