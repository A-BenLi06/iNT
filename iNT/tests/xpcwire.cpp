#include "../third_party/ioswine/xpcwire.hpp"

using Bytes = std::vector<uint8_t>;

static Bytes hex(std::string_view text) {
    auto digit = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
    Bytes result;
    for (size_t i = 0; i < text.size(); i += 2)
        result.push_back(uint8_t(digit(text[i]) * 16 + digit(text[i + 1])));
    return result;
}

// A single unrecognized key containing nested one-element arrays and a null.
static Bytes nested(unsigned arrays) {
    auto bytes = hex("435058400500000000f00000000000000100000078000000");
    auto size = uint8_t(12 + arrays * 12);
    bytes[12] = size;
    while (arrays--) {
        size -= 12;
        bytes.insert(bytes.end(), {0, 0xe0, 0, 0, uint8_t(size - 4u), 0, 0, 0, 1, 0, 0, 0});
    }
    bytes.insert(bytes.end(), {0, 0x10, 0, 0});
    return bytes;
}

#define CHECK(expr) do { if (!(expr)) return __LINE__; } while (false)

int main() {
    using namespace ioswine::xpc;
    // iOS 27.3 FrontBoard packets after removing the Mach header and any descriptors.
    const auto handshake = hex(
        "423713420500000000f0000024000000020000006c70000000900000060000005b433a315d0000006d780000"
        "0020000001000000");
    const auto activate = hex(
        "435058400500000000f000002000000001000000627378706300000000900000090000006163746976617465"
        "00000000");
    const auto connect = hex(
        "435058400500000000f00000e00000000400000062737870635f434944720000002000000000000062737870"
        "635f43494400000000400000010000000000000062737870635f636f6e7465787400000000f0000080000000"
        "020000006273785f636c617373000000009000000b0000004253585043436f64657200006d65737361676500"
        "00f000004c00000002000000730000000090000028000000636f6d2e6170706c652e7569732e6170706c6963"
        "6174696f6e537570706f727453657276696365006c70000000900000080000005b433a312d315d0062737870"
        "630000000090000008000000636f6e6e65637400");
    const auto invoke = hex(
        "435058400500000000f00000700000000300000062737870635f434944720000002000000000000062737870"
        "635f43494400000000400000010000000000000062737870635f53454c000000009000002b000000696e6974"
        "69616c697a65436c69656e7457697468506172616d65746572733a636f6d706c6574696f6e3a0000");

    CHECK(!decode(handshake));
    auto hello = decode(handshake, 0x42133742);
    CHECK(hello && !hello->cid && !hello->reverse && hello->command.empty());
    auto start = decode(activate);
    CHECK(start && start->command == "activate" && !start->cid && !start->reverse);
    auto open = decode(connect);
    CHECK(open && open->cid == 1 && open->reverse == false && open->command == "connect");
    CHECK(open->service == "com.apple.uis.applicationSupportService" && open->selector.empty());
    auto call = decode(invoke);
    CHECK(call && call->cid == 1 && call->reverse == false && call->service.empty());
    CHECK(call->selector == "initializeClientWithParameters:completion:" && call->command.empty());

    for (auto p : {&activate, &connect, &invoke}) {
        for (size_t i = 0; i < p->size(); ++i) CHECK(!decode(std::span(*p).first(i)));
        auto extra = *p;
        extra.push_back(0);
        CHECK(!decode(extra));
    }
    auto changed = connect;
    changed[64] = 'x'; // A service under an unrelated parent must be ignored.
    auto unrelated = decode(changed);
    CHECK(unrelated && unrelated->service.empty() && unrelated->command == "connect");
    changed = connect;
    changed[196] = 's';
    changed[197] = 0; // Duplicate nested service key.
    CHECK(!decode(changed));
    changed = activate;
    changed.insert(changed.end(), activate.begin() + 20, activate.end());
    changed[12] += uint8_t(activate.size() - 20);
    changed[16] = 2;
    CHECK(!decode(changed)); // Duplicate top-level command.
    auto rejected = [&](size_t offset, uint8_t byte) {
        auto malformed = connect;
        malformed[offset] = byte;
        return !decode(malformed);
    };
    CHECK(rejected(4, 6) && rejected(9, 0xe0) && rejected(16, 5));
    CHECK(rejected(36, 2) && rejected(53, 0x30)); // Non-boolean flag and signed CID.
    CHECK(rejected(81, 0xe0) && rejected(133, 0xe0) && rejected(149, 0x80));
    CHECK(rejected(84, 124) && rejected(136, 80) && rejected(152, 255));
    CHECK(rejected(156, 0) && rejected(195, 'x')); // Interior NUL or missing terminator.
    CHECK(decode(nested(15)) && !decode(nested(16)));
    CHECK(!decode(reply(0, true))); // No descriptor table in an inline body.

    auto bytes = channelReply(0xfedcba9876543210ull, -2);
    CHECK(bytes == hex("435058400500000000f000004400000003000000"
                       "6572726f7200000000300000feffffffffffffff"
                       "62737870635f434944000000004000001032547698badcfe"
                       "62737870635f4349447200000020000001000000"));
    auto response = decode(bytes);
    CHECK(response && response->reverse == true && response->cid == 0xfedcba9876543210ull);
    bytes = channelReply(0);
    response = decode(bytes);
    CHECK(response && response->cid == 0 && response->reverse == true);

    auto lookup = hex("435058400500000000f0000018000000010000006e616d6500000000009000000400000061626300");
    CHECK(lookupName(lookup) == "abc");
    CHECK(!lookupName(connect));
    CHECK(reply(0) == hex("435058400500000000f0000018000000010000006572726f72000000003000000000000000000000"));
    return 0;
}
