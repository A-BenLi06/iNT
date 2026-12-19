// Included inside Engine only in the X3 test host.
    struct Bridge {
        uc_hook hook{};
        uint64_t calls{}, copied{}, bytes{}, shortCalls{}, longCalls{}, unsafe{}, budget{};
        std::array<uint8_t, kPage> scratch;

        ~Bridge() {
            if (hook) std::fprintf(stderr,
                "X3 calls=%llu copied=%llu bytes=%llu short=%llu long=%llu unsafe=%llu budget=%llu\n",
                calls, copied, bytes, shortCalls, longCalls, unsafe, budget);
        }
    } bridge;

    void copyOrFallThrough() {
        ++bridge.calls;
        const auto n = reg(UC_ARM64_REG_X2);
        if (n < 256) { ++bridge.shortCalls; return; }
        if (n > bridge.scratch.size()) { ++bridge.longCalls; return; }
        const auto dst = reg(UC_ARM64_REG_X0), src = reg(UC_ARM64_REG_X1);
        const auto lr = reg(UC_ARM64_REG_LR);
        if (!in_guest(lr) || (lr & 3) || !process.bridgeBuffer(dst, n, 3) ||
            !process.bridgeBuffer(src, n, 1)) {
            ++bridge.unsafe;
            return;
        }

        // Retain the entry TB charge. Additionally reserve one instruction
        // per byte plus setup. Fall through near the end of a quantum.
        finishBatch();
        const auto charge = n + 64;
        if (remainingInstructions < charge || (quantumLeft && quantumLeft <= charge)) {
            ++bridge.budget;
            return;
        }
        remainingInstructions -= charge;
        if (quantumLeft) quantumLeft -= charge;
        startBatch();

        // Take the complete source snapshot before the first write. No
        // guest pointer is ever dereferenced as a Windows address.
        read(src, bridge.scratch.data(), n);
        write(dst, bridge.scratch.data(), n);
        set(UC_ARM64_REG_PC, lr); // x0 already holds memmove's result.
        ++bridge.copied;
        bridge.bytes += n;
    }

    static void onCopy(uc_engine* uc, uint64_t, uint32_t, void* data) noexcept {
        auto self = static_cast<Engine*>(data);
        try {
            self->copyOrFallThrough();
        } catch (...) {
            self->failure = std::current_exception();
            uc_emu_stop(uc);
        }
    }

    void armBridge() {
        const auto setting = std::getenv("INT_EXPERIMENT_X3");
        if (!setting || std::string_view(setting) != "1") return;
        // 24C69 has an empty __DATA_CONST. The regular library loader
        // rejects that segment. Match the inspected layout in one RX page,
        // including LC_UUID and a drift check over the complete 0x300-byte
        // __platform_memmove range. Do not relax the production loader.
        constexpr std::array<uint8_t, 16> expected{
            0x43, 0x07, 0x23, 0x40, 0x00, 0xeb, 0x30, 0xe6,
            0xb8, 0x97, 0x5a, 0x69, 0x9b, 0x44, 0xb3, 0xd5};
        const auto base = cache->addressOf("/usr/lib/system/libsystem_platform.dylib");
        if (base % kPage != 0x1000) return;
        unsigned prot, maximum;
        std::array<uint8_t, kPage> page;
        if (!cache->permissions(round_down(base), prot, maximum) || prot != 5 || maximum != 5 ||
            !cache->readPage(round_down(base), page)) return;
        auto image = page.data() + 0x1000;
        if (field<uint32_t>(image + 0x788) != 0x1b || field<uint32_t>(image + 0x78c) != 24 ||
            std::memcmp(image + 0x790, expected.data(), expected.size())) return;
        uint32_t fingerprint = 2166136261u;
        for (size_t i = 0xfa0; i < 0x12a0; ++i)
            fingerprint = (fingerprint ^ image[i]) * 16777619u;
        if (fingerprint != 0x6f54763bu) return;
        auto pc = base + 0xfa0;
        check(uc_hook_add(uc, &bridge.hook, UC_HOOK_CODE, reinterpret_cast<void*>(onCopy), this, pc, pc));
    }
