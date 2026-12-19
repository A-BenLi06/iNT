// SPDX-License-Identifier: GPL-3.0-only
// Private Ports operations. WSM names belong to one session task. Only the
// corresponding local Port name is ever put in a guest header or descriptor.
uint32_t inheritedNotificationService = 0;
Clock::time_point inheritedNotificationPoll = Clock::time_point::min();
static constexpr size_t maxSessionPayload = 16u << 20;
static constexpr size_t maxSessionSections = 64;
// In the private WSM transport only, the OOL pad byte distinguishes
// snapshots and live readers. Regular guest OOL padding is cleared on send.
static constexpr uint8_t entrySnapshot = 0x80;
static constexpr uint8_t entryReader = 0x41;
size_t pendingSessionBytes = 0;
std::map<uint32_t, uint32_t> sessionOnce;
Clock::time_point sessionPoll = Clock::time_point::max();
bool sessionDisconnected = false;

bool systemTransport() const {
    // Hybrid notification grants use the same audit protocol, but do not
    // transfer receive queues or live System Mode memory entries.
    return session.bootSession() && !inheritedNotificationService;
}

bool sharedSendTarget(uint32_t name) const {
    auto port = ports.find(name);
    return sessionOnce.contains(name) ||
           (port != ports.end() && port->second.shared && port->second.transit == UINT32_MAX);
}

uint32_t lookupInheritedNotification(const idroid::ipc::MsgArgs& m) {
    const auto name = inheritedNotificationService;
    auto it = ports.find(name);
    if (it == ports.end() || session.lost() ||
        session.call(SessionIpc::type, it->second.shared) != idroid::ipc::TYPE_SEND) {
        destroy(name);
        return deliverService(m.local, ioswine::xpc::reply(113), true);
    }
    if (trace) std::fprintf(stderr, " ipc=hybrid-notify-lookup port=%x task=%u", name, session.call(SessionIpc::pid));
    return serviceRight(m, name, false);
}

void dropReply(const Envelope& e) {
    if (!e.local || e.bytes[0] != 18) return;
    auto name = field<uint32_t>(e.bytes.data() + 8);
    if (e.sender == Sender::session) session.call(SessionIpc::release, name);
    else notify(name, 71, 0);
}

uint32_t sharedService(const idroid::ipc::MsgArgs& m, bool checkIn, std::string_view service) {
    auto failed = [&](uint32_t code) {
        if (trace) std::fprintf(stderr, " ipc=%s name=%.*s port=0 kr=%x", checkIn ? "checkin" : "lookup",
                                int(service.size()), service.data(), code);
        return deliverService(m.local, ioswine::xpc::reply(code), true);
    };
    if (!session.connect()) return failed(3);
    // Atomic check-in can claim an existing receive right. Old bridges
    // return KERN_INVALID_ARGUMENT (4) for an unknown control operation.
    auto raw = session.servicePort(service, checkIn);
    if (!raw || raw == 4) return failed(checkIn ? 16 : 113);
    uint32_t name = 0;
    if (!checkIn) for (auto& [n, p] : ports) if (p.shared == raw) {
        name = n;
        session.call(SessionIpc::release, raw);
        break;
    }
    bool fresh = !name;
    if (fresh) {
        name = create();
        if (!name) {
            session.call(checkIn ? SessionIpc::destroy : SessionIpc::release, raw);
            return failed(3);
        }
        auto& p = ports.at(name);
        p.shared = raw;
        if (!checkIn) p.transit = UINT32_MAX; // send-only alias
        else session.call(SessionIpc::limit, raw, 16);
    }
    auto kr = serviceRight(m, name, checkIn);
    if (kr && fresh) destroy(name);
    if (trace) std::fprintf(stderr, " ipc=%s name=%.*s port=%x kr=%x task=%u ", checkIn ? "checkin" : "lookup",
                            int(service.size()), service.data(), name, kr, session.call(SessionIpc::pid));
    sessionPoll = Clock::now();
    return kr;
}

template<class Guest>
uint32_t sendShared(Guest& guest, idroid::ipc::MsgArgs m, std::optional<uint32_t> count,
                    std::vector<uint8_t>& aux) {
    using namespace idroid::ipc;
    auto dest = m.bits & 255;
    auto local = (m.bits >> 8) & 255;
    auto once = sessionOnce.find(m.remote);
    uint32_t target;
    if (once != sessionOnce.end()) {
        if (dest != 18) return MACH_SEND_INVALID_RIGHT;
        target = once->second;
    } else {
        auto& p = ports.at(m.remote);
        if (!p.sends || (dest != copySend && dest != moveSend)) return MACH_SEND_INVALID_RIGHT;
        target = p.shared;
    }
    if ((local != 21 && local != 0) || bool(local) != bool(m.local)) return MACH_SEND_INVALID_HEADER;
    std::vector<uint8_t> bytes(m.send_size);
    if (!guest.copyIn(m.buf, bytes.data(), bytes.size())) return MACH_SEND_INVALID_DATA;

    // Allocate counterparts only for explicitly transferred receive rights
    // and callbacks. Keep changes private until WSM accepts the message.
    struct Pending {
        SessionIpc& ipc;
        std::map<uint32_t, uint32_t> ports{};
        ~Pending() { for (auto [_, raw] : ports) ipc.call(SessionIpc::destroy, raw); }
    } pending{session};
    auto exportPort = [&](uint32_t name) -> uint32_t {
        if (!canReceive(name) || name == m.remote) return 0;
        auto& port = ports.at(name);
        if (port.shared) return port.shared;
        if (timers.contains(name) || port.published || port.connectionFor ||
            connections.contains(name) || (trustServer && (name == peer || name == answer))) return 0;
        if (pending.ports.contains(name)) return pending.ports.at(name);
        auto raw = session.call(SessionIpc::allocate);
        if (!raw) return 0;
        pending.ports[name] = raw;
        if (port.sends && session.call(SessionIpc::insert, raw)) return 0;
        if (port.limit) session.call(SessionIpc::limit, raw, port.limit);
        return raw;
    };
    uint32_t reply = m.local ? exportPort(m.local) : 0;
    if (m.local && !reply) return MACH_SEND_INVALID_RIGHT;
    Header h{(m.bits & complexMessage) | (local << 8) | (dest == moveSend ? copySend : dest),
             m.send_size, target, reply, 0, m.id};
    std::memcpy(bytes.data(), &h, sizeof h);
    std::vector<uint32_t> moved;
    std::map<uint32_t, uint32_t> used;
    std::vector<std::shared_ptr<void>> snapshots;
    std::vector<std::pair<uint64_t, uint32_t>> deallocate;
    size_t total = 0;
    if (dest == moveSend) ++used[m.remote];
    if (m.bits & complexMessage) {
        if (bytes.size() < 28) return sendTooSmall;
        auto n = field<uint32_t>(bytes.data() + 24);
        if (count && n != *count) return MACH_SEND_INVALID_DATA;
        auto rest = std::span(bytes).subspan(28);
        for (uint32_t i = 0; i < n; ++i) {
            auto d = takeDescriptor(rest);
            if (!d) return sendTooSmall;
            if (d[11]) {
                if ((d[11] != 1 && d[11] != 3) || d[8] > 1 || d[9] > 1) return sendInvalidType;
                auto length = field<uint32_t>(d + 12);
                if (length > maxSessionPayload - total || snapshots.size() >= maxSessionSections)
                    return sendTooLarge;
                auto source = field<uint64_t>(d);
                uint64_t temporary = 0;
                if (length) {
                    if (!guest.accessible(source, length, 1, d[8] != 0)) return sendInvalidMemory;
                    auto view = session.mapping(temporary, length);
                    if (!view || !guest.copyIn(source, view.get(), length)) return sendInvalidMemory;
                    snapshots.push_back(std::move(view));
                    total += length;
                    if (d[8]) deallocate.emplace_back(source, length);
                }
                // Never publish a guest pointer. The private snapshot is
                // already safe to share, even for a physical copy request.
                std::memcpy(d, &temporary, 8);
                d[8] = 0;
                d[9] = 1;
                d[10] = 0;
                continue;
            }
            auto name = field<uint32_t>(d);
            if (!name || name == UINT32_MAX) continue;
            if (auto it = memoryEntries.find(name); it != memoryEntries.end()) {
                auto send = kernelSends.find(name);
                if (send == kernelSends.end() || send->second <= used[name] ||
                    (d[10] != moveSend && d[10] != copySend)) return MACH_SEND_INVALID_RIGHT;
                if (d[10] == moveSend) ++used[name];
                const auto& entry = it->second;
                // Transporting a live alias requires a shared section at
                // both endpoints. A copied payload would lose coherence.
                if (!entry.shared.empty() && !entry.sessionAddress) return sendInvalidMemory;
                auto length = uint32_t(entry.size());
                if (bytes.size() > 65536 - 4 || length > maxSessionPayload - total ||
                    snapshots.size() >= maxSessionSections) return sendTooLarge;
                uint64_t temporary = entry.sessionAddress;
                if (temporary) {
                    snapshots.push_back(entry.shared.front());
                } else {
                    auto view = session.mapping(temporary, length);
                    if (!view) return sendInvalidMemory;
                    std::memcpy(view.get(), entry.bytes.data(), length);
                    snapshots.push_back(std::move(view));
                }
                total += length;
                auto offset = size_t(d - bytes.data());
                bytes.insert(bytes.begin() + offset + 12, 4, 0);
                d = bytes.data() + offset;
                rest = std::span(bytes).subspan(offset + 16);
                std::memcpy(d, &temporary, 8);
                d[8] = 0;
                d[9] = 1;
                d[10] = entry.sessionAddress ? entryReader : uint8_t(entrySnapshot | entry.protection);
                d[11] = 1;
                std::memcpy(d + 12, &length, 4);
                continue;
            }
            if (!ports.contains(name)) return MACH_SEND_INVALID_RIGHT;
            auto& port = ports.at(name);
            uint32_t raw = port.shared;
            if (d[10] == moveReceive || d[10] == makeSend) {
                if (d[10] == moveReceive) {
                    // A launch watch retains a send reference until the service
                    // takes ownership. Other local transfers still pin the port.
                    if (!port.movable || !port.queue.empty() || port.inFlight != unsigned(port.watchPid != 0)) {
                        if (trace) std::fprintf(stderr, " receive-right=%x movable=%d queued=%zu refs=%u watch=%u",
                            name, port.movable, port.queue.size(), port.inFlight, port.watchPid);
                        return MACH_SEND_INVALID_RIGHT;
                    }
                    moved.push_back(name);
                }
                raw = exportPort(name);
            } else if (d[10] == copySend || d[10] == moveSend) {
                if (port.sends <= used[name]) return MACH_SEND_INVALID_RIGHT;
                if (d[10] == moveSend) ++used[name];
                d[10] = copySend;
                if (!raw) raw = exportPort(name);
            } else return MACH_SEND_INVALID_RIGHT;
            if (!raw) return MACH_SEND_INVALID_RIGHT;
            std::memcpy(d, &raw, 4);
        }
    }
    // The private WSM kernel snapshots the authenticated task at enqueue.
    // Do not put identity data in the guest-controlled auxiliary vector.
    auto kr = session.send(bytes, aux, uint32_t(m.timeout_ms));
    if (kr) return kr;
    for (auto [source, length] : deallocate)
        guest.machChange({kTaskName, source, length}, true);
    for (auto [name, raw] : pending.ports) ports.at(name).shared = raw;
    pending.ports.clear();
    for (auto name : moved) {
        leaveSets(name);
        auto& p = ports.at(name);
        if (p.watchPid) {
            p.watchPid = 0;
            --p.inFlight;
        }
        p.transit = UINT32_MAX;
        p.pendingMessages = 0;
        p.context = 0;
        p.guarded = p.strict = false;
        if (!p.sends) {
            // WSM already transferred the last right. It may now be in
            // another task, so do not destroy that underlying port.
            p.shared = 0;
            destroy(name);
        }
    }
    for (auto [name, n] : used) {
        if (memoryEntries.contains(name)) {
            auto& refs = kernelSends.at(name);
            refs -= n;
            if (!refs) {
                nameGone(name, false);
                kernelSends.erase(name);
                collectEntry(name);
            }
            continue;
        }
        auto& port = ports.at(name);
        port.sends -= n;
        if (!port.sends && !port.inFlight && port.transit == UINT32_MAX) destroy(name);
    }
    if (once != sessionOnce.end()) {
        sessionOnce.erase(once);
        nameGone(m.remote, false);
    }
    sessionPoll = Clock::now();
    return 0;
}

// A subscription controls notification delivery, not whether a port dies.
// Resolve unmonitored rights on use instead of polling every name on a timer.
void refreshSharedName(uint32_t name) {
    if (auto once = sessionOnce.find(name); once != sessionOnce.end()) {
        if (session.call(SessionIpc::type, once->second) == idroid::ipc::TYPE_DEAD_NAME) {
            session.call(SessionIpc::release, once->second);
            sessionOnce.erase(once);
            deadNames[name] = 1;
            nameGone(name, true);
        }
        return;
    }
    auto p = ports.find(name);
    if (p != ports.end() && p->second.shared && p->second.transit == UINT32_MAX &&
        session.call(SessionIpc::type, p->second.shared) == idroid::ipc::TYPE_DEAD_NAME)
        destroy(name);
}

void pollShared(uint32_t requested = 0) {
    const auto now = Clock::now();
    if (!requested && now < sessionPoll) return;
    if (!requested) sessionPoll = Clock::time_point::max();
    auto next = now + std::chrono::milliseconds(3);
    std::vector<uint8_t> bytes, aux;
    std::vector<uint32_t> dead;
    for (auto it = sessionOnce.begin(); it != sessionOnce.end();) {
        auto name = (it++)->first;
        if (deathNotices.contains(name)) {
            sessionPoll = next;
            refreshSharedName(name);
        }
    }
    for (auto& [name, port] : ports) {
        if (requested && name != requested) continue;
        if (!port.shared) continue;
        if (name == inheritedNotificationService) {
            // A send-only grant may have no pending reply or dead-name request.
            // Check its pipe at the idle cadence so revocation is still observed.
            if (now >= inheritedNotificationPoll) {
                inheritedNotificationPoll = now + std::chrono::milliseconds(50);
                if (session.call(SessionIpc::type, port.shared) == idroid::ipc::TYPE_DEAD_NAME)
                    dead.push_back(name);
            }
            sessionPoll = std::min(sessionPoll, inheritedNotificationPoll);
        } else {
            sessionPoll = std::min(sessionPoll, next);
        }
        if (port.transit == UINT32_MAX) {
            if ((!port.sends && !port.inFlight) ||
                ((port.backup || deathNotices.contains(name)) &&
                 session.call(SessionIpc::type, port.shared) == idroid::ipc::TYPE_DEAD_NAME))
                dead.push_back(name);
            continue;
        }
        if (port.transit || !port.queue.empty() || queued + 65536 + 1024 > maxQueuedBytes ||
            pendingSessionBytes > maxSessionPayload) continue;
        // Readiness must not consume a boot service's first message.
        // The dispatcher transfers its queue together with the receive right.
        if (!requested && systemTransport() && session.queuedReceives()) {
            port.pendingMessages = session.call(SessionIpc::queuedMessages, port.shared);
            if (!port.pendingMessages && !port.sends && !port.inFlight && port.noSenders &&
                !session.call(SessionIpc::senders, port.shared))
                notify(std::exchange(port.noSenders, 0u), 70, port.makeCount);
            continue;
        }
        port.pendingMessages = 0;
        bytes.resize(65536);
        auto kr = session.poll(port.shared, bytes, aux);
        if (kr == idroid::ipc::MACH_RCV_TIMED_OUT) {
            if (!port.sends && !port.inFlight && port.noSenders &&
                !session.call(SessionIpc::senders, port.shared)) {
                if (trace) std::fprintf(stderr, " ipc=no-senders port=%x ", name);
                notify(std::exchange(port.noSenders, 0u), 70, port.makeCount);
            }
            continue;
        }
        if (kr) {
            if (trace) std::fprintf(stderr, " ipc=recv port=%x id=0 size=0 kr=%x", name, kr);
            continue;
        }
        auto size = field<uint32_t>(bytes.data() + 4);
        bytes.resize(size);
        auto id = field<uint32_t>(bytes.data() + 20);
        auto sender = session.call(SessionIpc::sender);
        BootAudit audit;
        if (session.bootSession() && sender) {
            audit = session.lastBootAudit();
            if (!audit.pid || !audit.version) throw std::runtime_error("missing audit identity on private boot message");
        }
        if (trace)
            std::fprintf(stderr, " ipc=recv port=%x id=%x size=%u kr=0 sender=%u ", name, id, size, sender);
        if (trace && audit.pid)
            std::fprintf(stderr, " audit-pid=%u audit-uid=%u audit-gid=%u audit-version=%u ",
                         audit.pid, audit.uid, audit.gid, audit.version);
        std::memcpy(bytes.data() + 12, &name, 4);
        if (trace && !aux.empty()) std::fprintf(stderr, " ipc=aux size=%zu ", aux.size());
        Envelope e{std::move(bytes), std::move(aux), 0, true};
        e.sender = Sender::session;
        e.senderTask = sender;
        e.bootAudit = audit;
        if (e.bytes[0] && e.bytes[0] != 18)
            throw std::runtime_error("unsupported session reply disposition");
        auto n = descriptors(e);
        if (n) {
            size_t total = 0, sections = 0;
            auto rest = std::span(e.bytes).subspan(28);
            for (uint32_t i = 0; i < n; ++i) {
                auto d = takeDescriptor(rest);
                if (d && (d[11] == 1 || d[11] == 3)) {
                    auto addr = field<uint64_t>(d);
                    auto length = field<uint32_t>(d + 12);
                    if (d[10] && (d[11] != 1 || (d[10] != (entrySnapshot | 1) &&
                        d[10] != (entrySnapshot | 3) && d[10] != entryReader) || !length || length % kPage))
                        throw std::runtime_error("invalid shared memory entry");
                    if (length) {
                        if (!addr || length > maxSessionPayload - total || ++sections > maxSessionSections)
                            throw std::runtime_error("invalid shared Mach payload");
                        auto view = session.mapping(addr, length);
                        if (!view) throw std::runtime_error("failed to import shared Mach payload");
                        total += length;
                        if (d[10]) {
                            if (memoryEntries.size() >= 256 || length > (64u << 20) - entryBytes)
                                throw std::runtime_error("shared memory entry quota exceeded");
                            auto alias = newName();
                            if (!alias) throw std::runtime_error("shared memory entry name quota exceeded");
                            MemoryEntry imported{{}, d[10] & 3u, 1};
                            if (d[10] == entryReader) {
                                for (size_t p = 0; p < length; p += kPage)
                                    imported.shared.emplace_back(view, static_cast<uint8_t*>(view.get()) + p);
                            } else {
                                imported.bytes.resize(length);
                                std::memcpy(imported.bytes.data(), view.get(), length);
                            }
                            memoryEntries.emplace(alias, std::move(imported));
                            entryBytes += length;
                            // Restore the original port descriptor before Mach copyout.
                            auto offset = size_t(d - e.bytes.data());
                            std::memset(d, 0, 12);
                            std::memcpy(d, &alias, 4);
                            d[10] = moveSend;
                            e.bytes.erase(e.bytes.begin() + offset + 12, e.bytes.begin() + offset + 16);
                            rest = std::span(e.bytes).subspan(offset + 12);
                            size -= 4;
                            std::memcpy(e.bytes.data() + 4, &size, 4);
                            if (trace) std::fprintf(stderr, " ipc=entry size=%u ", length);
                            continue;
                        }
                        e.sections.push_back(std::move(view));
                        e.sectionBytes += length;
                    }
                    std::memset(d, 0, 8);
                    continue;
                }
                if (!d || d[11] || (d[10] != moveReceive && d[10] != moveSend))
                    throw std::runtime_error("unsupported shared Mach descriptor");
                auto raw = field<uint32_t>(d);
                if (!raw || raw == UINT32_MAX) continue;
                uint32_t alias = 0;
                for (auto& [a,p] : ports) if (p.shared == raw) { alias = a; break; }
                bool fresh = !alias;
                if (fresh) alias = create();
                if (!alias) throw std::runtime_error("shared Mach port quota exceeded");
                auto& p = ports.at(alias);
                p.shared = raw;
                if (d[10] == moveReceive) {
                    p.transit = name;
                    if (port.published && (id == 0x77303074 || id == 0x77494e74)) p.connectionFor = name;
                } else {
                    if (fresh) p.transit = UINT32_MAX;
                    else if (p.sends || p.inFlight) session.call(SessionIpc::release, raw);
                    ++p.inFlight;
                }
                std::memcpy(d, &alias, 4);
            }
        }
        if (trace && e.sectionBytes) std::fprintf(stderr, " ipc=ool size=%zu ", e.sectionBytes);
        pendingSessionBytes += e.sectionBytes;
        queued += size + e.aux.size();
        port.queue.push_back(std::move(e));
    }
    if (session.lost()) {
        // The task namespace disappeared. Keep locally owned receive
        // rights and queued data, but retire remote aliases exactly once.
        if (trace) std::fprintf(stderr, " ipc=session-lost ");
        sessionDisconnected = true;
        sessionPoll = Clock::time_point::max();
        for (auto [name, _] : sessionOnce) {
            deadNames[name] = 1;
            nameGone(name, true);
        }
        sessionOnce.clear();
        dead.clear();
        for (auto& [name, port] : ports) {
            if (!port.shared) continue;
            if (port.transit == UINT32_MAX) dead.push_back(name);
            else {
                port.shared = 0;
                port.pendingMessages = 0;
                checkSenders(port);
            }
        }
    }
    for (auto name : dead) destroy(name);
}
