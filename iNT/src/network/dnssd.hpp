// SPDX-License-Identifier: MIT
// Copyright (c) 2026 ioswine contributors. See third_party/ioswine/LICENSE.
// Adapted from ioswine libsystem_kernel/src/dnssd.c (uds_query/uds_record).
#pragma once
#include "../vfs/files.hpp"
#include "dnssd_loopback.hpp"
#include <deque>
#include <span>
#include <string_view>

namespace iuwp {
// Shared mDNSResponder connections use network-order frames. Each subquery
// carries a separate status fd with its last byte. Only client mode may
// submit a name to Windows. All UDS traffic stays inside the guest.
class DnsSd {
    using Bytes = std::span<const uint8_t>;
    using Clock = std::chrono::steady_clock;
    static constexpr size_t header = 28;
    static constexpr int32_t unsupported = -65544, noRecord = -65554, badParam = -65540;
    using Context = std::array<uint8_t, 8>;
    struct Pending {
        std::string name;
        unsigned op, protocols;
        DnsLookup lookup;
        Pending(std::string_view host, unsigned code, unsigned families)
            : name(host), op(code), protocols(families), lookup(host, families) {}
    };
    std::map<Context, Pending> jobs;
    struct Subscription {
        std::string service;
        std::unique_ptr<LoopbackQuery> browse;
        LoopbackQuery::Records records;
    };
    std::map<Context, Subscription> subscriptions;
    struct TxtSubscription {
        std::string guestOwner;
        std::string providerOwner;
        std::unique_ptr<LoopbackQuery> query;
        std::optional<LoopbackQuery::Txt> last;
        bool reportedMissing = false;
    };
    std::map<Context, TxtSubscription> metadata;
    struct Resolution {
        std::string instance, owner, fullName;
        std::unique_ptr<LoopbackQuery> ptr;
        Clock::time_point deadline;
        std::unique_ptr<LoopbackQuery> srv{}, txt{};
        Clock::time_point admittedUntil{};
        std::optional<LoopbackQuery::Service> target{};
        std::optional<LoopbackQuery::Txt> details{};
        bool txtReady = false;
    };
    std::map<Context, Resolution> resolutions;
    const bool client, trace;
    const uint16_t browsePort;
    std::vector<uint8_t> frame;
    bool started = false;

    static uint32_t get(Bytes p, size_t i) {
        return uint32_t(p[i]) << 24 | uint32_t(p[i+1]) << 16 | uint32_t(p[i+2]) << 8 | p[i+3];
    }
    static void put(std::deque<char>& out, uint32_t n, unsigned bytes = 4) {
        while (bytes) out.push_back(char(n >> (8 * --bytes)));
    }
    static Context context(Bytes message) {
        Context id;
        std::copy_n(message.begin() + 16, id.size(), id.begin());
        return id;
    }
    static void record(std::deque<char>& out, const Context& id, unsigned op,
                       std::string_view name, unsigned type, Bytes data, uint32_t ttl,
                       int32_t error, unsigned index, uint32_t flags) {
        put(out, 1);
        put(out, uint32_t(12 + name.size() + 2 + 10 + data.size()));
        put(out, 0);
        put(out, op == 15 ? 72 : 68);
        out.insert(out.end(), id.begin(), id.end());
        put(out, 0);
        put(out, flags);
        put(out, index);
        put(out, error);
        out.insert(out.end(), name.begin(), name.end());
        out.push_back('.');
        out.push_back(0);
        put(out, type, 2);
        put(out, 1, 2); // IN
        put(out, uint32_t(data.size()), 2);
        out.insert(out.end(), data.begin(), data.end());
        put(out, ttl);
    }

    static void addressRecord(std::deque<char>& out, const Context& id, unsigned op,
                              std::string_view name, const DnsLookup::Address& address,
                              int32_t error, unsigned index, bool more) {
        size_t count = error ? 0 : address.type == 1 ? 4 : 16;
        // Winsock does not return wire TTLs. Limit the guest cache to a minute.
        record(out, id, op, name, address.type, Bytes(address.bytes).first(count), error ? 0 : 60,
               error, error ? 0 : index, 2u | unsigned(more)); // Add, MoreComing
    }

    // Apple mDNSResponder d4658af3, dnssd_ipc.h and dnssd_clientstub.c.
    static constexpr uint32_t browseRequest = 6, browseReply = 66, cancelRequest = 63;
    static constexpr uint32_t resolveRequest = 7, resolveReply = 67;
    static constexpr std::string_view localDomain = "local.";
    static constexpr uint32_t localBrowseFlags = 0x4000 | 0x100000 | 0x40000000;
    static void browseRecord(std::deque<char>& out, const Context& id, std::string_view service,
                             std::string_view name, uint32_t flags, int32_t error = 0) {
        put(out, 1);
        put(out, uint32_t(12 + name.size() + service.size() + localDomain.size() + 3));
        put(out, 0);
        put(out, browseReply);
        out.insert(out.end(), id.begin(), id.end());
        put(out, 0);
        put(out, flags);
        put(out, 1); // lo0 in the guest
        put(out, error);
        for (auto field : {name, service, localDomain}) {
            out.insert(out.end(), field.begin(), field.end());
            out.push_back(0);
        }
    }

    static int32_t localServiceType(std::string_view& service, std::string_view domain) {
        if (service.ends_with('.')) service.remove_suffix(1);
        auto separator = service.find('.');
        if (!service.starts_with('_') || separator < 2 || separator > 16) return badParam;
        auto protocol = service.substr(separator + 1);
        if ((!domain.empty() && domain != localDomain && domain != "local") ||
            (protocol != "_tcp" && protocol != "_udp")) return unsupported;
        auto label = service.substr(1, separator - 1);
        if (label.front() == '-' || label.back() == '-' ||
            std::any_of(label.begin(), label.end(), [](unsigned char c) {
                const auto lower = c | 32;
                return !((lower >= 'a' && lower <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_');
            })) return badParam;
        return 0;
    }

    int32_t browse(Bytes request) {
        auto body = request.subspan(header);
        if (body.size() < 11 || body.front() || get(request, 8)) return badParam;
        auto values = std::string_view(reinterpret_cast<const char*>(body.data() + 9), body.size() - 9);
        auto end = values.find('\0');
        if (end == values.npos || end + 1 == values.size() || values.back()) return badParam;
        auto domain = values.substr(end + 1, values.size() - end - 2);
        auto service = values.substr(0, end);
        if (auto error = localServiceType(service, domain)) return error;
        // Forward only ordinary shared-link requests and the flags used by
        // Network.framework. No guest flag can expand the authorized link.
        auto index = get(body, 5);
        if ((get(body, 1) & ~localBrowseFlags) || (index != 0 && index != 1) ||
            !browsePort) return unsupported;
        auto id = context(request);
        if (occupied(id)) return -65547; // AlreadyRegistered
        if (LoopbackQuery::full()) return -65539; // NoMemory
        std::string type(service);
        type.push_back('.');
        auto link = std::make_unique<LoopbackQuery>(type + std::string(localDomain), browsePort, DNS_TYPE_PTR);
        if (!link->good()) return -65562; // Transient
        subscriptions.emplace(id, Subscription{std::move(type), std::move(link), {}});
        if (trace) std::fprintf(stderr, " dns=browse loopback");
        return 0;
    }

    void pollBrowses(std::deque<char>& out) {
        // A complete replacement may remove and add up to 16 records each.
        // Leave room to queue the entire change group and any error reply.
        for (auto it = subscriptions.begin(); it != subscriptions.end() && out.size() <= 65536 - 8192;) {
            auto& [id, sub] = *it;
            auto& link = *sub.browse;
            if (auto next = link.ptr(sub.records)) {
                std::vector<std::pair<std::string_view, bool>> changes;
                for (const auto& [name, ttl] : sub.records)
                    if (!next->contains(name)) changes.emplace_back(name, false);
                for (const auto& [name, ttl] : *next)
                    if (!sub.records.contains(name)) changes.emplace_back(name, true);
                for (size_t i = 0; i < changes.size(); ++i)
                    browseRecord(out, id, sub.service, changes[i].first,
                                 unsigned(i + 1 < changes.size()) | (changes[i].second ? 2u : 0u));
                sub.records = std::move(*next);
            }
            if (link.unreachable()) {
                browseRecord(out, id, sub.service, {}, 0, -65568); // Timeout
                it = subscriptions.erase(it);
            } else ++it;
        }
    }

    bool occupied(const Context& id) const {
        return jobs.contains(id) || subscriptions.contains(id) || metadata.contains(id) || resolutions.contains(id);
    }

    static void resolveRecord(std::deque<char>& out, const Context& id, const Resolution& job, int32_t error) {
        std::string_view target = error ? std::string_view{} : job.target->host;
        const auto appendDot = !target.empty() && !target.ends_with('.');
        auto txt = !error && job.details ? Bytes(job.details->bytes) : Bytes{};
        put(out, 1);
        put(out, uint32_t(18 + job.fullName.size() + target.size() + appendDot + txt.size()));
        put(out, 0);
        put(out, resolveReply);
        out.insert(out.end(), id.begin(), id.end());
        put(out, 0);
        put(out, 0); // DNSServiceResolve callback flags
        put(out, 1); // lo0
        put(out, error);
        out.insert(out.end(), job.fullName.begin(), job.fullName.end());
        out.push_back(0);
        out.insert(out.end(), target.begin(), target.end());
        if (appendDot) out.push_back('.');
        out.push_back(0);
        put(out, error ? 0 : job.target->port, 2);
        put(out, uint32_t(txt.size()), 2);
        out.insert(out.end(), txt.begin(), txt.end());
    }

    int32_t resolve(Bytes request) {
        auto body = request.subspan(header);
        if (body.size() < 12 || body.front() || get(request, 8)) return badParam;
        auto flags = get(body, 1), index = get(body, 5);
        if (trace) std::fprintf(stderr, " dns=resolve iface=%u flags=%x", index, flags);
        if ((flags & ~localBrowseFlags) || index > 1 || !browsePort) return unsupported;
        auto values = std::string_view(reinterpret_cast<const char*>(body.data() + 9), body.size() - 9);
        std::string_view names[3];
        for (auto& name : names) {
            auto end = values.find('\0');
            if (end == values.npos) return badParam;
            name = values.substr(0, end);
            values.remove_prefix(end + 1);
        }
        auto instance = names[0], service = names[1], domain = names[2];
        // The Windows question writer cannot escape a separator in a label.
        if (!values.empty() || instance.empty() || instance.size() > 63 ||
            instance.find_first_of(".\\") != instance.npos ||
            std::ranges::any_of(instance, [](unsigned char c) { return c < 32 || c == 127; }))
            return badParam;
        if (auto error = localServiceType(service, domain)) return error;
        auto id = context(request);
        if (occupied(id)) return -65547;
        if (LoopbackQuery::full()) return -65539;
        const auto scope = std::string(service) + "." + std::string(localDomain);
        auto link = std::make_unique<LoopbackQuery>(scope, browsePort, DNS_TYPE_PTR);
        if (!link->good()) return -65562;
        std::string escaped;
        for (char c : instance) {
            if (c == ' ') escaped += "\\032";
            else escaped.push_back(c);
        }
        resolutions.emplace(id, Resolution{std::string(instance), std::string(instance) + "." + scope,
                                          escaped + "." + scope, std::move(link),
                                          Clock::now() + std::chrono::seconds(5)});
        return 0;
    }

    // Resolve only services the authorized provider advertises. A
    // DNSServiceResolve client may open a different UDS from its browser.
    std::optional<int32_t> advanceResolve(Resolution& job) {
        auto now = Clock::now();
        if (now >= job.deadline) return -65568; // Timeout
        if (job.ptr) {
            auto records = job.ptr->ptr({});
            if (!records) return {};
            auto instance = LoopbackQuery::dnsKey(job.instance);
            auto seen = std::ranges::find_if(*records, [&](const auto& entry) {
                return LoopbackQuery::dnsKey(entry.first) == instance;
            });
            if (seen == records->end()) return noRecord;
            job.admittedUntil = seen->second;
            job.ptr.reset();
            if (LoopbackQuery::full(2)) return -65539;
            job.srv = std::make_unique<LoopbackQuery>(job.owner, browsePort, DNS_TYPE_SRV);
            job.txt = std::make_unique<LoopbackQuery>(job.owner, browsePort, DNS_TYPE_TEXT);
            if (!job.srv->good() || !job.txt->good()) return -65562;
        }
        if (now >= job.admittedUntil) return noRecord;
        if (auto answer = job.srv->srv()) {
            if (!*answer) return noRecord;
            auto host = LoopbackQuery::dnsKey((*answer)->host);
            // A provider cannot use SRV to expand the loopback connection policy.
            if (!validName(host) || !localhost(host)) return unsupported;
            job.target = std::move(*answer);
        }
        if (auto answer = job.txt->txt()) {
            job.txtReady = true;
            job.details = std::move(*answer);
        }
        if (job.details && job.details->expiry <= now) job.txtReady = false;
        if (job.target && job.target->expiry > now && job.txtReady) return 0;
        return {};
    }

    void pollResolutions(std::deque<char>& out) {
        for (auto it = resolutions.begin(); it != resolutions.end() && out.size() <= 65536 - 4096;) {
            auto result = advanceResolve(it->second);
            if (!result) { ++it; continue; }
            resolveRecord(out, it->first, it->second, *result);
            if (trace) std::fprintf(stderr, " dns=resolve done status=%d port=%u\n", *result,
                                    *result ? 0 : it->second.target->port);
            it = resolutions.erase(it);
        }
    }

    // Apple's DNSServiceQueryRecord uses presentation names with escaped
    // characters. Accept only owners observed in this connection's browse.
    static std::optional<std::string> unescape(std::string_view name) {
        if (name.empty() || name.size() > 4 * 253) return {};
        std::string decoded;
        for (size_t i = 0; i < name.size(); ++i) {
            unsigned char c = name[i];
            if (c == '\\') {
                if (++i == name.size()) return {};
                c = name[i];
                if (c >= '0' && c <= '9') {
                    if (i + 2 >= name.size()) return {};
                    unsigned d = name[i + 1] - '0', e = name[i + 2] - '0';
                    auto value = 100 * (c - '0') + 10 * d + e;
                    if (d > 9 || e > 9 || value > 255) return {};
                    c = uint8_t(value);
                    i += 2;
                }
                // Winsock's name writer does not escape separators.
                if (c == '.' || c == '\\') return {};
            }
            if (c < 32 || c == 127 || decoded.size() == 253) return {};
            decoded.push_back(char(c));
        }
        return decoded;
    }

    std::optional<std::string> seenOwner(std::string_view name) const {
        const auto key = LoopbackQuery::dnsKey(name);
        const auto now = std::chrono::steady_clock::now();
        for (const auto& [id, sub] : subscriptions) {
            for (const auto& [instance, ttl] : sub.records) {
                if (ttl <= now || instance.find_first_of(".\\") != std::string::npos) continue;
                auto owner = instance + "." + sub.service + std::string(localDomain);
                if (LoopbackQuery::dnsKey(owner) == key) return owner;
            }
        }
        return {};
    }

    int32_t queryTxt(const Context& id, std::string_view guestOwner) {
        if (occupied(id)) return -65547;
        auto name = unescape(guestOwner);
        if (!name) return badParam;
        auto owner = seenOwner(*name);
        if (!owner) return noRecord;
        if (LoopbackQuery::full()) return -65539;
        auto link = std::make_unique<LoopbackQuery>(*owner, browsePort, DNS_TYPE_TEXT);
        if (!link->good()) return -65562;
        metadata.emplace(id, TxtSubscription{std::string(guestOwner), std::move(*owner), std::move(link), {}, false});
        return 0;
    }

    void pollMetadata(std::deque<char>& out) {
        for (auto it = metadata.begin(); it != metadata.end() && out.size() <= 65536 - 4096;) {
            auto& [id, sub] = *it;
            const auto emit = [&](const auto& value, int32_t error, uint32_t flags) {
                record(out, id, 8, sub.guestOwner, DNS_TYPE_TEXT, value ? Bytes(value->bytes) : Bytes{},
                       value && (flags & 2) ? value->ttl : 0, error, 1, flags);
            };
            const bool observed = seenOwner(sub.providerOwner).has_value();
            auto answer = observed ? sub.query->txt() : std::optional<std::optional<LoopbackQuery::Txt>>{};
            if (!observed || sub.query->unreachable()) {
                if (sub.last) emit(sub.last, 0, 0);
                else if (!sub.reportedMissing) emit(sub.last, observed ? -65568 : noRecord, 2);
                it = metadata.erase(it);
                continue;
            }
            if (!answer && sub.last && sub.last->expiry <= std::chrono::steady_clock::now())
                answer.emplace();
            if (answer) {
                auto& next = *answer;
                bool hasNew = next && (!sub.last || next->bytes != sub.last->bytes);
                if (sub.last && (!next || hasNew)) emit(sub.last, 0, unsigned(hasNew)); // Remove, MoreComing
                if (hasNew) emit(next, 0, 2);
                if (!next && !sub.last && !sub.reportedMissing) emit(next, noRecord, 2);
                sub.reportedMissing = !next;
                sub.last = std::move(next);
            }
            ++it;
        }
    }

    int32_t query(std::deque<char>& out, Bytes request) {
        auto body = request.subspan(header);
        auto op = get(request, 12);
        bool addr = op == 15;
        size_t pos = addr ? 13 : 9;
        if (body.size() < 15 || body.front()) return badParam;
        auto flags = get(body, 1);
        auto index = get(body, 5);
        auto end = std::find(body.begin() + pos, body.end(), 0);
        if (end == body.end()) return badParam;
        std::string_view name(reinterpret_cast<const char*>(body.data() + pos), end - (body.begin() + pos));
        if (name.ends_with('.')) name.remove_suffix(1);
        auto tail = body.subspan(size_t(end - body.begin()) + 1);
        if (!addr && tail.size() >= 4 && get(tail, 0) == 0x00100001) {
            if (trace) std::fprintf(stderr, " dns=rr type=16 class=1 iface=%u", index);
            if (tail.size() != 4 || (flags & ~localBrowseFlags) || index > 1 || !browsePort)
                return unsupported;
            return queryTxt(context(request), name);
        }
        constexpr uint32_t includeAWDL = 0x100000; // kDNSServiceFlagsIncludeAWDL
        bool local = localhost(name);
        auto allowedFlags = (addr ? 0xc001d000u : 0x1d000u) | 0x38082000u;
        // Network.framework carries IncludeAWDL from Bonjour resolution
        // to the unicast address request, even for an explicitly scoped
        // lo0 query. Only the virtual loopback address remains eligible.
        if (addr && browsePort && index == 1 && local) allowedFlags |= includeAWDL;
        if (flags & ~allowedFlags) return unsupported;
        if (index && index != 1 && index != UINT32_MAX && !(client && index == 4)) return unsupported;
        if (!validName(name)) return badParam;
        unsigned protocols;
        if (addr) {
            protocols = get(body, 9);
            if (protocols & ~3u) return unsupported;
            if (!protocols) protocols = 3;
        } else {
            if (tail.size() < 4) return badParam;
            auto rr = get(tail, 0);
            if (rr != 0x00010001 && rr != 0x001c0001) return unsupported;
            protocols = rr == 0x00010001 ? 1 : 2;
            tail = tail.subspan(4);
        }
        // libinfo appends network-order query attributes. As in ioswine,
        // reject unknown overrides instead of dropping privacy constraints.
        while (!tail.empty()) {
            if (tail.size() < 4) return badParam;
            unsigned attr = get(tail, 0), tag = attr >> 16, size = attr & 0xffff;
            if (size > tail.size() - 4) return badParam;
            if (size != 4) return unsupported;
            auto value = get(tail, 4);
            if (!((tag == 4 && value <= 1) || ((tag == 3 || tag == 6) && !value))) return unsupported;
            tail = tail.subspan(8);
        }
        auto id = context(request);
        if (occupied(id)) return -65547; // duplicate
        if (!local && client && index != 1 && index != UINT32_MAX && !reserved(name)) {
            // Windows name service does not guarantee a particular egress
            // interface or cost. Never turn a scoped lookup into a global one.
            if (index || (flags & 0x28000000u)) return unsupported;
            if (DnsLookup::full()) return -65539;
            jobs.try_emplace(id, name, op, protocols);
            if (trace) std::fprintf(stderr, " dns=windows op=%u families=%u", op, protocols);
            return 0;
        }
        int32_t error = local && index != 4 ? 0 : noRecord;
        if (trace && (flags & includeAWDL))
            std::fprintf(stderr, " dns=loopback addrinfo host=%.*s iface=%u families=%u",
                         int(name.size()), name.data(), index, protocols);
        if (protocols & 1) addressRecord(out, id, op, name, {1, {127,0,0,1}}, error, 1, protocols & 2);
        if (protocols & 2) {
            DnsLookup::Address loop{28};
            loop.bytes.back() = 1;
            addressRecord(out, id, op, name, loop, error, 1, false);
        }
        return 0;
    }
    static bool suffix(std::string_view name, std::string_view label) {
        return name.size() >= label.size() &&
            (name.size() == label.size() || name[name.size() - label.size() - 1] == '.') &&
            std::equal(label.rbegin(), label.rend(), name.rbegin(), [](char a, char b) { return a == (b | 32); });
    }
    static bool reserved(std::string_view name) {
        return suffix(name, "invalid") || suffix(name, "onion");
    }
public:
    DnsSd(NetworkMode mode, bool verbose)
        : client(mode == NetworkMode::client), trace(verbose),
          browsePort(mode == NetworkMode::loopback ? LoopbackQuery::configuredPort() : 0) {}
    static bool validName(std::string_view name) {
        if (name.empty() || name.size() > 253) return false;
        size_t label = 0;
        for (unsigned char c : name) {
            if (c == '.') {
                if (!label) return false;
                label = 0;
                continue;
            }
            if (!(((c | 32) >= 'a' && (c | 32) <= 'z') || (c >= '0' && c <= '9') ||
                  c == '-' || c == '_') || ++label > 63) return false;
        }
        return label != 0;
    }
    static bool localhost(std::string_view name) {
        return suffix(name, "localhost");
    }
    void poll(std::deque<char>& out) {
        pollBrowses(out);
        pollMetadata(out);
        pollResolutions(out);
        // Keep groups atomic. 32 records of the longest legal owner fit
        // within 32 * 321 bytes. The guest may be partway through a read.
        for (auto it = jobs.begin(); it != jobs.end() && out.size() <= 65536 - 32 * 321;) {
            auto& q = it->second;
            if (!q.lookup.completed()) { ++it; continue; }
            std::vector<DnsLookup::Address> answers;
            auto error = q.lookup.result(answers);
            if (trace) std::fprintf(stderr, " dns=complete count=%zu error=%d\n", answers.size(), error);
            if (answers.empty()) {
                if (q.protocols & 1) answers.push_back({1});
                if (q.protocols & 2) answers.push_back({28});
            }
            for (size_t i = 0; i < answers.size(); ++i)
                addressRecord(out, it->first, q.op, q.name, answers[i], error, 0, i + 1 < answers.size());
            it = jobs.erase(it);
        }
    }
    Result send(std::span<const char> bytes, std::deque<char>& out, std::deque<char>* status) {
        using namespace idroid::darwin;
        if (bytes.size() > 4096 - frame.size()) return {EINVAL_, true};
        if (out.size() > 65536 - 640 || (status && status->size() > 65536 - 4)) return {EAGAIN_, true};
        frame.insert(frame.end(), bytes.begin(), bytes.end());
        if (frame.size() >= header && get(frame, 0) == 1 && get(frame, 4) <= 4096 - header) {
            auto length = header + get(frame, 4);
            if (frame.size() < length && !status) return {bytes.size()};
            if (frame.size() == length) {
                auto op = get(frame, 12);
                if (op == 1 && !started && !status && length == header) {
                    started = true;
                    put(out, 0);
                } else if (started && status && (op == 15 || op == 8)) {
                    put(*status, query(out, frame));
                } else if (started && status && op == browseRequest) {
                    put(*status, browse(frame));
                } else if (started && status && op == resolveRequest) {
                    put(*status, resolve(frame));
                } else if (started && !status && op == cancelRequest && length == header) {
                    jobs.erase(context(frame));
                    subscriptions.erase(context(frame));
                    metadata.erase(context(frame));
                    resolutions.erase(context(frame));
                } else {
                    if (trace) std::fprintf(stderr, " dns=unsupported op=%u", op);
                    frame.clear();
                    return {EOPNOTSUPP_, true};
                }
                frame.clear();
                return {bytes.size()};
            }
        } else if (frame.size() < header && !status) return {bytes.size()};
        frame.clear();
        return {EINVAL_, true};
    }
};
} // namespace iuwp
