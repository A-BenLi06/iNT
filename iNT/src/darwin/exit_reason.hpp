#pragma once
#include "../loader/image.hpp"

namespace iuwp::system_process {
// Darwin proc_info exit reason wire structures.
#pragma pack(push, 1)
struct ExitReasonInfo {
    uint32_t nameSpace = 0;
    uint64_t code = 0, flags = 0;
    uint32_t dataSize = 0;
};
struct ExitReasonQuery {
    ExitReasonInfo info{};
    uint64_t dataAddress = 0;
};
#pragma pack(pop)
static_assert(sizeof(ExitReasonInfo) == 24 && sizeof(ExitReasonQuery) == 32);

struct ExitReason {
    static constexpr uint32_t descriptionLimit = 1024, payloadLimit = 2048;
    static constexpr uint64_t noCrashReport = 0x1, generateCrashReport = 0x2, fromUser = 0x4,
                              failedCopy = 0x8, truncatedPayload = 0x10, badParameters = 0x20,
                              abort = 0x200, userFlags = 0x1ac1;
    ExitReasonInfo info{};
    std::vector<uint8_t> data;

    void encode(std::string_view description, Bytes payload) {
        struct Item { uint32_t type, size; uint64_t flags; };
        static_assert(sizeof(Item) == 16);
        const auto append = [&](uint32_t type, Bytes body) {
            const auto offset = data.size();
            const auto paddedSize = (body.size() + 15) & ~size_t(15);
            const Item item{type, uint32_t(paddedSize), body.empty() ? 0 : 0x80 | (paddedSize - body.size())};
            data.resize(offset + sizeof item + paddedSize);
            std::memcpy(data.data() + offset, &item, sizeof item);
            if (!body.empty()) std::memcpy(data.data() + offset + sizeof item, body.data(), body.size());
        };
        if (description.empty() && payload.empty()) return;
        append(0x53a20900, {}); // KCDATA_BUFFER_BEGIN_OS_REASON
        if (!description.empty())
            append(0x1002, Bytes(reinterpret_cast<const uint8_t*>(description.data()), description.size()));
        if (!payload.empty()) append(0x1003, payload);
        append(0xf19158ed, {}); // KCDATA_TYPE_BUFFER_END
        info.dataSize = uint32_t(data.size());
    }
};
}
