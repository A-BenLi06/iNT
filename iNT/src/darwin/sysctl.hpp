// SPDX-License-Identifier: GPL-3.0-or-later
// Based on iDroid kernel/bsd_sysctl.cpp. Return data from the guest model,
// not the Windows host CPU or a fixed iPhone firmware identity.
#pragma once
#include "kernel/sysctl_reply.h"
#include "kernel/commpage.h"
#include "../ipc/ports.hpp"
#include "../vfs/files.hpp"
#include "../network/interfaces.hpp"
#include "system_process.hpp"

namespace iuwp {
class Sysctls {
    struct Entry {
        std::string_view name;
        std::array<uint32_t, 2> oid;
        std::vector<uint8_t> data;
        bool numeric;
    };
    std::vector<Entry> entries;
    system_process::Table* bootSession = nullptr;

    template<class T>
    void add(std::string_view name, const T& value, uint32_t group = 0, uint32_t leaf = 0) {
        auto bytes = reinterpret_cast<const uint8_t*>(&value);
        std::array<uint32_t, 2> oid{group, leaf};
        if (!group) oid[0] = 0x1000 + uint32_t(entries.size());
        entries.push_back({name, oid, {bytes, bytes + sizeof value}, std::is_integral_v<T>});
    }

    // A single-target firmware can identify its jetsam profile without a
    // device tree. Leave the key absent if the directory is ambiguous.
    void addJetsamProfile(Files& files) {
        auto dir = files.open("/System/Library/LaunchDaemons", idroid::darwin::O_DIRECTORY_);
        if (dir.error) return;
        std::string product;
        size_t count = 0;
        auto result = files.bulkEntries(dir.value, count, [&](std::string_view name) {
            constexpr std::string_view prefix = "com.apple.jetsamproperties.", suffix = ".plist";
            if (!name.starts_with(prefix)) return true;
            name.remove_prefix(prefix.size());
            if (!name.ends_with(suffix)) return true;
            name.remove_suffix(suffix.size());
            if (name.empty() || name == "NonUI" || name.size() > 31 ||
                name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") != name.npos)
                return true;
            if (!product.empty()) {
                product.clear();
                return false;
            }
            product = name;
            return true;
        });
        files.close(dir.value);
        if (result.error || product.empty()) return;
        product.push_back('\0');
        entries.push_back({"hw.jetsam_properties_product_type", {0x1000 + uint32_t(entries.size()), 0},
                           {product.begin(), product.end()}, false});
    }

public:
    void configure(Bytes page, bool auth, int32_t processLimit = 1, Files* system = nullptr,
                   system_process::Table* boot = nullptr) {
        entries.clear();
        bootSession = boot;
        auto ncpu = uint32_t(page[0x034]);
        auto memory = field<uint64_t>(page.data() + 0x038);
        auto bootTime = field<uint64_t>(page.data() + 0x0a0);
        add("kern.ostype", "Darwin", 1, 1);
        // No ExclaveOS coprocessor or specialized boot environment is
        // present on this host. See iDroid kernel/bsd_sysctl.cpp.
        add("kern.exclaves_status", int32_t{0xff}); // EXCLAVES_STATUS_NOT_SUPPORTED
        add("hw.osenvironment", "");
        add("kern.hostname", "localhost", 1, 10);
        add("kern.bootargs", ""); // The host supplies no kernel command line.
        add("kern.maxproc", processLimit, 1, 6);
        add("kern.maxfilesperproc", int32_t(Files::descriptorLimit), 1, 29);
        add("kern.boottime", std::array<uint64_t, 2>{bootTime / 1000000, bootTime % 1000000}, 1, 21);
        add("kern.usrstack64", guest_hi(), 1, 59);
        // The virtual machine exposes an ARM64 guest without an Apple device model.
        add("hw.machine", "arm64", 6, 1);
        add("hw.ncpu", ncpu, 6, 3);
        add("hw.byteorder", uint32_t(1234), 6, 4);
        add("hw.pagesize", kPage, 6, 7);
        add("hw.memsize", memory, 6, 24);
        for (auto name : {"hw.physicalcpu", "hw.physicalcpu_max", "hw.logicalcpu", "hw.logicalcpu_max"})
            add(name, ncpu);
        add("hw.cputype", idroid::macho::kCpuTypeArm64);
        add("hw.cpusubtype", auth ? ioswine::CPU_SUBTYPE_ARM64E : ioswine::CPU_SUBTYPE_ARM64_ALL);
        add("hw.cpu64bit_capable", 1u);
        add("hw.cachelinesize", uint64_t(field<uint16_t>(page.data() + 0x026)));
        add("hw.tbfrequency", idroid::commpage::kFrequency);
        add("hw.pagesize32", kPage);
        add("hw.optional.arm64", 1u);
        add("hw.optional.arm.FEAT_PAuth", uint32_t(auth));
        // ARM capability bits are a separate ABI from the commpage bitmap.
        // XNU arm/cpu_capabilities_public.h: PAuth=19, AdvSIMD=49, 80 bits in all.
        std::array<uint8_t, 10> caps{};
        auto feature = [&](unsigned bit) { caps[bit / 8] |= uint8_t(1u << (bit % 8)); };
        if (auth) feature(19);
        feature(49);
        add("hw.optional.arm.caps", caps);
        if (system) {
            // iDroid kernel/bsd_sysctl.cpp. The virtual device has no
            // user-selected Lockdown Mode configuration.
            add("security.mac.lockdown_mode_state_public", int32_t{0});
            addJetsamProfile(*system);
            add("hw.mempath", "");
        }
        if (bootSession) {
            add("kern.osproductversion", "");
            add("kern.osreleasetype", "");
        }
    }

    template<class Guest>
    Result query(Guest& guest, const Args& a, bool byName) {
        using namespace idroid::darwin;
        std::array<uint32_t, 12> oid{};
        auto count = a[1];
        if (!byName) {
            if (!count || count > oid.size()) return {EINVAL_, true};
            if (!guest.copyIn(a[0], oid.data(), count * 4)) return {EFAULT_, true};
        }
        const bool nameToOid = !byName && count == 2 && oid[0] == 0 && oid[1] == 3;
        std::array<char, 256> buffer;
        std::string_view name;
        if (byName || nameToOid) {
            uint64_t length = nameToOid ? a[5] : count;
            if (!length || length > buffer.size()) return {EINVAL_, true};
            if (!guest.copyIn(nameToOid ? a[4] : a[0], buffer.data(), length)) return {EFAULT_, true};
            name = {buffer.data(), size_t(length)};
            while (!name.empty() && !name.back()) name.remove_suffix(1);
            if (guest.ports.trace) std::fprintf(stderr, " sysctl-name=%.*s", int(name.size()), name.data());
        }
        auto reply = [&](std::span<const uint8_t> data, bool numeric) -> Result {
            if (!a[3]) return a[2] ? Result{EFAULT_, true} : Result{0};
            uint64_t capacity = 0, length = data.size();
            bool truncated = false;
            if (a[2]) {
                if (!guest.copyIn(a[3], &capacity, sizeof capacity)) return {EFAULT_, true};
                // Darwin allows a 32-bit reader for a representable 64-bit number.
                if (numeric && length == 8 && capacity == 4 && field<uint64_t>(data.data()) <= INT32_MAX) length = 4;
                if (capacity < length && numeric) return {ENOMEM_, true};
                truncated = capacity < length;
                length = std::min(capacity, length);
                if (length && !guest.copyOut(a[2], data.data(), length)) return {EFAULT_, true};
            }
            if (!guest.copyOut(a[3], &length, sizeof length)) return {EFAULT_, true};
            return truncated ? Result{ENOMEM_, true} : Result{0};
        };
        if (!byName && guest.network.mode != NetworkMode::off) {
            if (auto interfaces = interfaceList(std::span(oid).first(count))) {
                if (a[4] || a[5]) return {EPERM_, true};
                return reply(*interfaces, false);
            }
        }
        for (auto& entry : entries) {
            uint64_t words = entry.oid[1] ? 2 : 1;
            if (byName || nameToOid) {
                if (name != entry.name) continue;
            } else if (count != words || !std::equal(entry.oid.begin(), entry.oid.end(), oid.begin())) continue;
            if (nameToOid) {
                auto err = idroid::trap::sysctl_detail::write_oid_reply(a[2], a[3], entry.oid.data(), 4 * words,
                    [&](void* dst, uint64_t src, size_t size) { return guest.copyIn(src, dst, size); },
                    [&](uint64_t dst, const void* src, size_t size) { return guest.copyOut(dst, src, size); });
                return {uint64_t(err), err != 0};
            }
            if (bootSession && (entry.name == "kern.osproductversion" || entry.name == "kern.osreleasetype")) {
                auto& slot = bootSession->bootString(entry.name == "kern.osproductversion");
                auto value = slot.read();
                if (!a[4] && !a[5]) return reply(value, false);
                if (guest.ports.selfPid != 1 || value.size() > 1) return {EPERM_, true};
                std::array<uint8_t, system_process::BootString::capacity> next{};
                if (a[5] >= next.size()) return {EINVAL_, true};
                if (a[5] && !guest.copyIn(a[4], next.data(), a[5])) return {EFAULT_, true};
                auto status = reply(value, false);
                if (!status.error) slot.publish(Bytes(next).first(std::ranges::find(next, 0) - next.begin() + 1));
                return status;
            }
            if (!a[4] && !a[5]) return reply(entry.data, entry.numeric);
            // launchd publishes its selected memory policy path in the guest.
            bool path = entry.name == "hw.mempath";
            if ((!path && entry.name != "kern.hostname") || guest.ports.kernel.uid) return {EPERM_, true};
            if (a[5] >= (path ? 1024u : 256u)) return {EINVAL_, true};
            std::vector<uint8_t> next(a[5] + 1);
            if (a[5] && !guest.copyIn(a[4], next.data(), a[5])) return {EFAULT_, true};
            next.erase(std::find(next.begin(), next.end(), 0) + 1, next.end());
            auto status = reply(entry.data, false);
            if (!status.error) entry.data = std::move(next);
            return status;
        }
        return {ENOENT_, true};
    }
};
} // namespace iuwp
