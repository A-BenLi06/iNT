// SPDX-License-Identifier: MIT
// Copyright (c) 2026 ioswine contributors. See third_party/ioswine/LICENSE.
// Adapted from ioswine libsystem_kernel/src/dnssd.c (uds_query/uds_record).
#pragma once
#include "files.hpp"
#include "dns_lookup.hpp"
#include <deque>
#include <span>
#include <string_view>

namespace iuwp {
// Shared mDNSResponder connections use network-order frames. Each subquery
// carries a separate status fd with its last byte. Only client mode may
// submit a name to Windows. All UDS traffic stays inside the guest.
class DnsSd {
    using Bytes = std::span<const uint8_t>;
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
    const bool client, trace;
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
                       std::string_view name, const DnsLookup::Address& address,
                       int32_t error, unsigned index, bool more) {
        unsigned count = error ? 0 : address.type == 1 ? 4 : 16;
        put(out, 1);
        put(out, uint32_t(12 + name.size() + 2 + 10 + count));
        put(out, 0);
        put(out, op == 15 ? 72 : 68);
        out.insert(out.end(), id.begin(), id.end());
        put(out, 0);
        put(out, 2u | unsigned(more)); // Add, MoreComing
        put(out, error ? 0 : index);
        put(out, error);
        out.insert(out.end(), name.begin(), name.end());
        out.push_back('.');
        out.push_back(0);
        put(out, address.type, 2);
        put(out, 1, 2); // IN
        put(out, count, 2);
        out.insert(out.end(), address.bytes.begin(), address.bytes.begin() + count);
        // Winsock does not return wire TTLs. Limit the guest cache to a minute.
        put(out, error ? 0 : 60);
    }
    int32_t query(std::deque<char>& out, Bytes request) {
        auto body = request.subspan(header);
        auto op = get(request, 12);
        bool addr = op == 15;
        size_t pos = addr ? 13 : 9;
        if (body.size() < 15 || body.front()) return badParam;
        auto flags = get(body, 1);
        if (flags & ~((addr ? 0xc001d000u : 0x1d000u) | 0x38082000u)) return unsupported;
        auto index = get(body, 5);
        if (index && index != 1 && index != UINT32_MAX && !(client && index == 4)) return unsupported;
        auto end = std::find(body.begin() + pos, body.end(), 0);
        if (end == body.end()) return badParam;
        std::string_view name(reinterpret_cast<const char*>(body.data() + pos), end - (body.begin() + pos));
        if (name.ends_with('.')) name.remove_suffix(1);
        if (!validName(name)) return badParam;
        auto tail = body.subspan(size_t(end - body.begin()) + 1);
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
        if (jobs.contains(id)) return -65547; // duplicate
        bool local = localhost(name);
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
        if (protocols & 1) record(out, id, op, name, {1, {127,0,0,1}}, error, 1, protocols & 2);
        if (protocols & 2) {
            DnsLookup::Address loop{28};
            loop.bytes.back() = 1;
            record(out, id, op, name, loop, error, 1, false);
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
    DnsSd(NetworkMode mode, bool verbose) : client(mode == NetworkMode::client), trace(verbose) {}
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
                record(out, it->first, q.op, q.name, answers[i], error, 0, i + 1 < answers.size());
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
                } else if (started && !status && op == 63 && length == header) {
                    jobs.erase(context(frame));
                } else {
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
