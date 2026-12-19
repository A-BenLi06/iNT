// SPDX-License-Identifier: GPL-3.0-or-later
// Per-open network policy objects, adapted from iDroid kernel/bsd_net.cpp
// and ioswine libsystem_kernel/src/necp.c for the guest's local interface.
#pragma once
#include "../vfs/files.hpp"
#include "dnssd.hpp"
#include <array>
#include <bcrypt.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>

namespace iuwp {
class Necp {
public:
    using Uuid = std::array<uint8_t, 16>;
    static bool loopback(uint32_t family, const uint8_t* address) {
        // The final four bytes after ::1 are the IPv6 scope ID.
        constexpr uint8_t loop6[20] = {0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,1};
        return family == 2 ? address[4] == 127 :
               family == 30 && !std::memcmp(address + 8, loop6, sizeof loop6);
    }
private:
    struct Route {
        uint32_t index, flags, mtu;
    };
    static constexpr Route local{1, 0x2f, 16384}; // local, direct, IPv4, IPv6, satisfied
    struct Client {
        std::vector<uint8_t> params;
        bool unread = true;
        Route route = local;
    };
    std::map<Uuid, Client> clients;
    std::map<Uuid, Uuid> flows;
    enum : uint32_t { add = 1, remove = 2, copyParameters = 3, copyResult = 4, copyInterface = 9,
                      copyUpdated = 16, addFlow = 17, removeFlow = 18, copyFinal = 26 };

    static bool uuid(Uuid& id, bool flow) {
        if (BCryptGenRandom(nullptr, id.data(), ULONG(id.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0)
            return false;
        id[6] = (id[6] & 15) | 0x40;
        id[8] = (id[8] & 63) | 0x80;
        id[9] = (id[9] & 0xfe) | flow;
        return true;
    }

    // Like ioswine's route lookup, ask the host about this destination
    // without opening a connection. Expose one guest uplink, not Windows
    // interface names, MAC addresses or all the user's network adapters.
    static Route uplink(SOCKADDR_INET destination, bool requireDefault) {
        SOCKADDR_INET source{};
        MIB_IPFORWARD_ROW2 best{};
        if (GetBestRoute2(nullptr, 0, nullptr, &destination, 0, &best, &source) != NO_ERROR) return {};
        if (requireDefault && best.DestinationPrefix.PrefixLength != 0) return {};
        MIB_IPINTERFACE_ROW row{};
        row.Family = destination.si_family;
        row.InterfaceLuid = best.InterfaceLuid;
        if (GetIpInterfaceEntry(&row) != NO_ERROR || !row.Connected) return {};
        return {4, destination.si_family == AF_INET ? 0x24u : 0x28u, row.NlMtu};
    }
    static Route lookup(std::span<const uint8_t> address, NetworkMode mode, std::string_view domain) {
        if (address.size() < 28) return {};
        if (address[1] == 0) {
            // ioswine host_endpoint: endpoint type 2 followed by a C string.
            // A name here describes a path, not a resolved peer address.
            uint32_t kind;
            std::memcpy(&kind, address.data() + 4, 4);
            if (kind != 2) return {};
            std::string_view name(reinterpret_cast<const char*>(address.data() + 8), address.size() - 8);
            auto end = name.find('\0');
            if (end == name.npos) return {};
            name = name.substr(0, end);
            // Network.framework caps the endpoint length at 255 bytes.
            // The separate domain TLV can carry the complete owner name.
            if (name.size() == 246 && address.size() == 255) {
                if (!domain.starts_with(name)) return {};
                name = domain;
            }
            if (name.ends_with('.')) name.remove_suffix(1);
            if (!DnsSd::validName(name)) return {};
            if (DnsSd::localhost(name)) return local;
            if (mode != NetworkMode::client) return {};
            // ioswine route_lookup uses documentation addresses solely for
            // routing-table lookups until an actual IP has been resolved.
            SOCKADDR_INET v4{}, v6{};
            v4.si_family = AF_INET;
            v4.Ipv4.sin_addr.s_addr = htonl(0xc0000201);
            v6.si_family = AF_INET6;
            auto& ip = v6.Ipv6.sin6_addr.s6_addr;
            ip[0] = 0x20; ip[1] = 1; ip[2] = 0x0d; ip[3] = 0xb8; ip[15] = 1;
            auto a = uplink(v4, true), b = uplink(v6, true);
            if (!a.index) return b;
            if (!b.index) return a;
            return {4, a.flags | b.flags, std::min(a.mtu, b.mtu)};
        }
        if ((address[1] == 2 && address[0] != 16) || (address[1] == 30 && address[0] != 28) ||
            (address[1] != 2 && address[1] != 30)) return {};
        if (loopback(address[1], address.data())) return local;
        if (mode != NetworkMode::client) return {};
        SOCKADDR_INET destination{};
        std::memcpy(&destination, address.data(), address[0]);
        destination.si_family = address[1] == 2 ? AF_INET : AF_INET6;
        return uplink(destination, false);
    }

    static bool parse(Client& client, NetworkMode mode, bool trace) {
        // Client parameters and results are packed TLVs with no padding.
        std::span<const uint8_t> bytes(client.params);
        std::span<const uint8_t> remote;
        std::string_view domain;
        while (!bytes.empty()) {
            if (bytes.size() < 5) return false;
            auto type = bytes[0];
            uint32_t size;
            std::memcpy(&size, bytes.data() + 1, 4);
            bytes = bytes.subspan(5);
            if (size > bytes.size()) return false;
            auto value = bytes.first(size);
            bytes = bytes.subspan(size);
            if (trace) std::fprintf(stderr, " tlv=%u/%u", type, size);
            if (type == 3 && !value.empty() && value.back() == 0)
                domain = std::string_view(reinterpret_cast<const char*>(value.data()), value.size() - 1);
            if (type == 13 || type == 201) { // remote address or endpoint
                if (type == 13 && !value.empty()) value = value.subspan(1);
                if (value.size() < 28 || value[0] > value.size()) return false;
                if (trace) std::fprintf(stderr, " af=%u", value[1]);
                if ((value[1] == 2 && value[0] != 16) || (value[1] == 30 && value[0] != 28))
                    return false;
                remote = value;
            }
        }
        if (!remote.empty()) client.route = lookup(remote, mode, domain);
        if (trace) std::fprintf(stderr, " interface=%u mtu=%u", client.route.index, client.route.mtu);
        return true;
    }

    static std::vector<uint8_t> result(const Uuid& id, const Client& c) {
        std::vector<uint8_t> out;
        auto put = [&](uint8_t type, const auto& value) {
            uint32_t size = sizeof value;
            auto pos = out.size();
            out.resize(pos + 5 + size);
            out[pos] = type;
            std::memcpy(out.data() + pos + 1, &size, 4);
            std::memcpy(out.data() + pos + 5, &value, size);
        };
        put(7, c.route.flags);
        put(1, id);
        put(2, c.route.index ? 1u : 0u); // policy result
        if (c.route.index) {
            put(5, c.route.index);
            put(10, c.route.mtu);
            put(8, std::array<uint32_t, 2>{1, c.route.index}); // generation and index
        }
        return out;
    }
public:
    bool unread() const {
        return std::any_of(clients.begin(), clients.end(), [](auto& item) { return item.second.unread; });
    }
    bool owns(const Uuid& id) const { return flows.contains(id) || clients.contains(id); }

    template<class P>
    Result action(P& p, const std::array<uint64_t, 8>& a) {
        using namespace idroid::darwin;
        auto op = uint32_t(a[1]);
        auto address = a[2], length = a[3], buf = a[4], size = a[5];
        if (op == copyInterface) {
            struct Interface {
                char name[24];
                uint32_t index, generation, type, delegate, flags, mtu;
                uint8_t details[68];
            } iface{"lo0", 1, 1, 1, 0, 0, 16384, {}};
            static_assert(sizeof(Interface) == 116);
            uint32_t index;
            if (length != 4 || size < sizeof iface) return {EINVAL_, true};
            if (!p.copyIn(address, &index, 4)) return {EFAULT_, true};
            if (index != local.index) {
                auto route = std::find_if(clients.begin(), clients.end(), [&](auto& item) {
                    return index && item.second.route.index == index;
                });
                if (route == clients.end()) return {ENOENT_, true};
                iface = {"en0", index, 1, 2, 0, 0, route->second.route.mtu, {}};
            }
            if (!p.copyOut(buf, &iface, sizeof iface)) return {EFAULT_, true};
            return {0};
        }
        Uuid id{};
        bool copy = op == copyUpdated || op == copyResult || op == copyFinal;
        if ((copy || op == copyParameters) && address && length != id.size()) return {ERANGE_, true};
        if (!copy && length != id.size()) return {EINVAL_, true};
        if (op == add) {
            if (!address || !buf || !size || size > 1024) return {EINVAL_, true};
            if (clients.size() >= 512) return {ENOMEM_, true};
            Client c;
            c.params.resize(size);
            if (!p.copyIn(buf, c.params.data(), size)) return {EFAULT_, true};
            if (!parse(c, p.network.mode, p.ports.trace)) return {EINVAL_, true};
            if (!uuid(id, false)) return {EIO_, true};
            if (!p.copyOut(address, id.data(), id.size())) return {EFAULT_, true};
            clients.emplace(id, std::move(c));
            return {0};
        }
        if ((address || !copy) && !p.copyIn(address, id.data(), id.size())) return {EFAULT_, true};
        if (op == removeFlow) {
            flows.erase(id);
            return {0};
        }
        if (op == remove) {
            std::erase_if(flows, [&](auto& f) { return f.second == id; });
            clients.erase(id);
            return {0};
        }
        if (auto flow = flows.find(id); flow != flows.end()) id = flow->second;
        auto it = clients.find(id);
        if (copy && id == Uuid{})
            it = std::find_if(clients.begin(), clients.end(), [](auto& item) { return item.second.unread; });
        if (it == clients.end()) return {ENOENT_, true};
        auto& c = it->second;
        if (op == addFlow) {
            if (size < 36 || size > 4096) return {EINVAL_, true};
            if (!p.accessible(buf, size, 3)) return {EFAULT_, true};
            if (flows.size() >= 2048) return {ENOMEM_, true};
            Uuid flow;
            if (!uuid(flow, true)) return {EIO_, true};
            if (!p.copyOut(buf + 16, flow.data(), flow.size())) return {EFAULT_, true};
            flows.emplace(flow, id);
            return {0};
        }
        if (!copy && op != copyParameters) return {ENOTSUP_, true};
        if (!buf || !size) return {EINVAL_, true};
        if (copy && op != copyResult && !c.unread) return {0};
        auto data = copy ? result(it->first, c) : c.params;
        if (data.size() > size) {
            if (op == copyFinal) c.unread = false;
            return {EINVAL_, true};
        }
        if (!p.copyOut(buf, data.data(), data.size())) return {EFAULT_, true};
        if (copy) c.unread = false;
        return {data.size()};
    }
};
} // namespace iuwp
