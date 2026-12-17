// SPDX-License-Identifier: MIT
// Copyright (c) 2026 ioswine contributors. See third_party/ioswine/LICENSE.
// Adapted from ioswine libsystem_kernel/src/dnssd.c (uds_query/uds_record).
#pragma once
#include "files.hpp"
#include <deque>
#include <span>
#include <string_view>

namespace iuwp {
// Shared mDNSResponder connections use network-order frames. Each subquery
// carries a separate status fd with its last byte. No Windows DNS or UDS I/O.
class DnsSd {
    using Bytes = std::span<const uint8_t>;
    static constexpr size_t header = 28;
    static constexpr int32_t unsupported = -65544, noRecord = -65554, badParam = -65540;
    std::vector<uint8_t> frame;
    bool started = false;

    static uint32_t get(Bytes p, size_t i) {
        return uint32_t(p[i]) << 24 | uint32_t(p[i+1]) << 16 | uint32_t(p[i+2]) << 8 | p[i+3];
    }
    static void put(std::deque<char>& out, uint32_t n, unsigned bytes = 4) {
        while (bytes) out.push_back(char(n >> (8 * --bytes)));
    }
    static void record(std::deque<char>& out, Bytes request, std::string_view name,
                       unsigned type, bool found, bool more) {
        unsigned count = !found ? 0 : type == 1 ? 4 : 16;
        put(out, 1);
        put(out, uint32_t(12 + name.size() + 2 + 10 + count));
        put(out, 0);
        put(out, get(request, 12) == 15 ? 72 : 68);
        out.insert(out.end(), request.begin() + 16, request.begin() + 24); // opaque context
        put(out, 0);
        put(out, 2u | unsigned(more)); // Add, MoreComing
        put(out, found ? 1 : 0);
        put(out, found ? 0 : noRecord);
        out.insert(out.end(), name.begin(), name.end());
        out.push_back('.');
        out.push_back(0);
        put(out, type, 2);
        put(out, 1, 2); // IN
        put(out, count, 2);
        if (count == 4) put(out, 0x7f000001);
        if (count == 16) {
            out.insert(out.end(), 15, 0);
            out.push_back(1);
        }
        put(out, found ? 60 : 0);
    }
    static int32_t query(std::deque<char>& out, Bytes request) {
        auto body = request.subspan(header);
        bool addr = get(request, 12) == 15;
        size_t pos = addr ? 13 : 9;
        if (body.size() < 15 || body.front()) return badParam;
        auto index = get(body, 5);
        if (index && index != 1 && index != UINT32_MAX) return unsupported;
        auto end = std::find(body.begin() + pos, body.end(), 0);
        if (end == body.end()) return badParam;
        std::string_view name(reinterpret_cast<const char*>(body.data() + pos), end - (body.begin() + pos));
        if (name.ends_with('.')) name.remove_suffix(1);
        if (name.empty() || name.size() > 253) return badParam;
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
        if (!tail.empty()) return unsupported;
        bool found = localhost(name);
        if (protocols & 1) record(out, request, name, 1, found, protocols & 2);
        if (protocols & 2) record(out, request, name, 28, found, false);
        return 0;
    }
public:
    static bool localhost(std::string_view name) {
        constexpr std::string_view local = "localhost";
        return name.size() == local.size() &&
            std::equal(name.begin(), name.end(), local.begin(), [](char a, char b) { return (a | 32) == b; });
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
                } else if (!started || status || op != 63 || length != header) {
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
