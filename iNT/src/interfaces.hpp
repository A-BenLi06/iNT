// SPDX-License-Identifier: GPL-3.0-or-later
// Adapted from iDroid a64df1ce kernel/bsd_if.cpp. The guest exposes only
// its loopback interface. No host adapters or routes are enumerated.
#pragma once
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <vector>

namespace iuwp {
inline std::optional<std::vector<uint8_t>> interfaceList(std::span<const uint32_t> oid) {
    // CTL_NET / PF_ROUTE / 0 / family / NET_RT_IFLIST{,2} / index
    if (oid.size() != 6 || oid[0] != 4 || oid[1] != 17 || oid[2] ||
        (oid[4] != 3 && oid[4] != 6)) return std::nullopt;
    std::vector<uint8_t> out;
    constexpr uint16_t index = 1;
    if (oid[5] && oid[5] != index) return out;

    // Darwin arm64 if_msghdr, if_msghdr2 and ifa_msghdr share this prefix.
    struct Header {
        uint16_t length;
        uint8_t version, type;
        uint32_t addresses, flags;
        uint16_t index, pad;
    };
    static_assert(sizeof(Header) == 16);
    auto append = [&](uint16_t length, uint8_t type, uint32_t addresses, uint32_t flags) {
        Header h{length, 5, type, addresses, flags, index, 0};
        auto base = out.size();
        out.resize(base + length);
        std::memcpy(out.data() + base, &h, sizeof h);
        return out.data() + base;
    };

    // RTM_IFINFO{,2} with RTA_IFP. IFF_UP | LOOPBACK | RUNNING | MULTICAST.
    const bool wide = oid[4] == 6;
    const uint16_t header = wide ? 160 : 112;
    constexpr uint8_t linkSize = 24, loop = 0x18; // sockaddr_dl, IFT_LOOP
    constexpr uint32_t mtu = 16384;
    out.reserve(header + linkSize + 68 + 104);
    auto* info = append(header + linkSize, wide ? 0x12 : 0x0e, 0x10, 0x8049);
    auto* data = info + (wide ? 32 : 16);
    data[0] = loop;
    std::memcpy(data + 8, &mtu, sizeof mtu);
    auto* link = info + header;
    link[0] = linkSize;
    link[1] = 18; // AF_LINK
    std::memcpy(link + 2, &index, sizeof index);
    link[4] = loop;
    link[5] = 3;
    std::memcpy(link + 8, "lo0", 3);

    // RTM_NEWADDR uses a 20-byte header and 4-byte-aligned sockaddrs in
    // RTA_NETMASK, RTA_IFA, RTA_BRD order. Loopback's destination is itself.
    auto address = [&](uint8_t family, uint8_t size, uint8_t offset, uint8_t prefixBytes) {
        if (oid[3] && oid[3] != family) return;
        auto* mask = append(20 + 3 * size, 0x0c, 0x04 | 0x20 | 0x80, 0) + 20;
        auto* addr = mask + size;
        mask[0] = addr[0] = size;
        mask[1] = addr[1] = family;
        std::memset(mask + offset, 0xff, prefixBytes);
        if (family == 2) addr[4] = 127;
        addr[family == 2 ? 7 : 23] = 1;
        std::memcpy(addr + size, addr, size);
    };
    address(2, 16, 4, 1);    // 127.0.0.1/8
    address(30, 28, 8, 16);  // ::1/128
    return out;
}
} // namespace iuwp
