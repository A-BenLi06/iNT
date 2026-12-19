// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "unicorn_auth.hpp"

namespace iuwp {
// x86sim/dynarmic fa4b9619 lists these encodings in frontend/A64/decoder/a64.inc
// but leaves them unimplemented. Use the same per-process signer as the loader.
// The supplied PC is the address of the instruction, including for HINT aliases.
inline bool executeAuth(UnicornAuth& auth, uint32_t insn, uint64_t* x, uint64_t& sp,
                        uint64_t& pc, Process& process, Memory& memory) {
    const unsigned rd = insn & 31, rn = (insn >> 5) & 31;
    auto reg = [&](unsigned r) { return r == 31 ? uint64_t(0) : x[r]; };
    auto base = [&](unsigned r) -> uint64_t& { return r == 31 ? sp : x[r]; };
    auto store = [&](unsigned r, uint64_t value) {
        if (r != 31) x[r] = value;
        pc += 4;
        return true;
    };
    auto transform = [&](unsigned r, unsigned key, uint64_t modifier, bool verify) {
        return store(r, verify ? auth.authenticate(reg(r), key, modifier)
                               : auth.sign(reg(r), key, modifier));
    };

    // Match UnicornAuth's TCR_EL1. Bit 55 selects the extension for a
    // 47-bit guest address. Only data pointers retain the tag byte.
    constexpr uint64_t addressMask = (1ull << 47) - 1;
    constexpr uint64_t tagMask = 0xff00000000000000ull;
    auto strip = [&](unsigned r, bool data) {
        auto value = reg(r);
        auto keep = addressMask | (data ? tagMask : 0);
        return store(r, (value & keep) | ((value & (1ull << 55)) ? ~keep : 0));
    };
    if ((insn & 0xfffff01f) == 0xd503201f) {
        unsigned hint = (insn >> 5) & 127;
        if (hint == 7) return strip(30, false); // XPACLRI
        if (hint >= 8 && hint <= 14 && !(hint & 1)) // PAC/AUT I{A,B}1716
            return transform(17, (hint >> 1) & 1, x[16], hint & 4);
        if (hint >= 24 && hint <= 31) // PAC/AUT I{A,B}{Z,SP}
            return transform(30, (hint >> 1) & 1, (hint & 1) ? sp : 0, hint & 4);
        return false;
    }
    if ((insn & 0xffe0fc00) == 0x9ac03000) // PACGA
        return store(rd, auth.generic(reg(rn), base((insn >> 16) & 31)));
    if ((insn & 0xffffc000) == 0xdac10000) { // PAC/AUT, register or zero modifier
        unsigned op = (insn >> 10) & 15;
        if ((op & 8) && rn != 31) return false;
        return transform(rd, op & 3, (op & 8) ? 0 : base(rn), op & 4);
    }
    if ((insn & 0xfffffbe0) == 0xdac143e0) // XPACI, XPACD
        return strip(rd, insn & (1u << 10));

    auto branch = [&](uint64_t value, uint64_t modifier, bool link) {
        auto target = auth.authenticate(value, (insn >> 10) & 1, modifier);
        // Dynarmic stores a 56-bit PC. Reject a poisoned code pointer
        // before it can lose the authentication error in its upper bits.
        if ((target & ~addressMask) || (target & 3))
            throw std::runtime_error("invalid authenticated branch target");
        if (link) x[30] = pc + 4;
        pc = target;
        return true;
    };
    if ((insn & 0xfffffbff) == 0xd65f0bff) // RETAA, RETAB
        return branch(x[30], sp, false);
    if ((insn & 0xfedff800) == 0xd61f0800) { // BRA / BLRA, including Z forms
        bool withModifier = insn & (1u << 24);
        if (!withModifier && rd != 31) return false;
        return branch(reg(rn), withModifier ? base(rd) : 0, insn & (1u << 21));
    }
    if ((insn & 0xff200400) == 0xf8200400) { // LDRAA, LDRAB
        bool writeback = insn & (1u << 11);
        if (writeback && rn == rd && rn != 31) return false;
        unsigned key = 2 + ((insn >> 23) & 1);
        // Match the pinned Unicorn translator's disas_ldst_pac.
        uint64_t pointer = auth.authenticate(base(rn), key, sp);
        int offset = int((insn >> 12) & 511) - int((insn >> 22) & 1) * 512;
        uint64_t updated = pointer + int64_t(offset) * 8;
        uint64_t addr = updated & ~tagMask, value;
        if (addr > addressMask - 7)
            throw std::runtime_error("invalid authenticated load address");
        for (auto page = round_down(addr); page <= round_down(addr + 7); page += kPage) {
            auto prot = process.pageProtection(page, true);
            if (prot ? !(*prot & 1) : !process.pageIn(page, 1))
                throw std::runtime_error("unreadable authenticated load address");
        }
        memory.read(addr, &value, sizeof(value));
        if (writeback) base(rn) = updated;
        return store(rd, value);
    }
    return false;
}
} // namespace iuwp
