// SPDX-License-Identifier: GPL-3.0-or-later
#include "../src/mig.hpp"
#include "../src/pointer.hpp"
#include <cstdio>

#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "input test line %d\n", __LINE__); return 1; } } while (false)

int main() {
    using namespace iuwp;
    PointerQueue queue;
    KernelMessages kernel;
    kernel.pollInput = [&] { return queue.pollInput(); };
    kernel.pollPointer = [&] { return queue.poll(); };
    constexpr uint64_t base = 0x40000;
    std::u16string source(63, u'a');
    source += u"\U0001f642中文";
    std::u16string destination;
    unsigned reads = 0, writes = 0, gets = 0, sets = 0;
    auto read = [&](uint64_t address, void* data, size_t length) {
        ++reads;
        if (address != base || length != source.size() * 2) return false;
        std::memcpy(data, source.data(), length);
        return true;
    };
    auto write = [&](uint64_t address, const void* data, size_t length) {
        ++writes;
        if (address != base || length % 2) return false;
        destination.assign(static_cast<const char16_t*>(data), length / 2);
        return true;
    };
    std::u16string local;
    ClipboardAction copy{[&](std::u16string_view text) {
        ++sets;
        local = text;
        return true;
    }, {}};
    ClipboardAction paste{{}, [&] {
        ++gets;
        return local;
    }};
    auto submit = [&](uint32_t id, uint32_t units = 0, uint64_t address = base,
                      size_t size = 44, uint32_t ndr = 1) {
        idroid::ipc::MsgArgs message{};
        message.id = id;
        message.local = 0x203;
        uint32_t args[11]{};
        args[7] = ndr;
        args[8] = uint32_t(address);
        args[9] = uint32_t(address >> 32);
        args[10] = units;
        auto result = kernel.submit(message, {reinterpret_cast<uint8_t*>(args), size}, read, write);
        if (result.size() < 36 || field<uint32_t>(&result[4]) != result.size() ||
            field<uint32_t>(&result[20]) != id + 100) return -1;
        auto kr = field<int32_t>(&result[32]);
        if (kr) return result.size() == 36 ? kr : -1;
        if (id == IUWP_POLL_INPUT)
            return result.size() == 36 + sizeof(IuwpInput) ?
                field<int32_t>(&result[36 + offsetof(IuwpInput, key)]) : -1;
        if (id == IUWP_PASTE_TEXT)
            return result.size() == 40 && field<uint32_t>(&result[36]) == destination.size() ? 0 : -1;
        return 0;
    };
    auto poll = [&] { return submit(IUWP_POLL_INPUT, 0, 0, 24); };
    const uint32_t length = uint32_t(source.size());
    CHECK(!queue.pushKey(IUWP_KEY_COPY) && !queue.pushKey(IUWP_KEY_PASTE, {}, copy));
    CHECK(!queue.pushKey(IUWP_KEY_CUT, u"x", copy) && !queue.pushKey(IUWP_KEY_RETURN, {}, paste));
    CHECK(queue.pushKey(IUWP_KEY_SELECT_ALL));
    CHECK(queue.pushKey(IUWP_KEY_COPY, {}, copy));
    CHECK(queue.pushKey(IUWP_KEY_PASTE, {}, paste));
    CHECK(submit(IUWP_COPY_TEXT, length) == 4 && submit(IUWP_PASTE_TEXT, length) == 4);
    CHECK(poll() == IUWP_KEY_SELECT_ALL && submit(IUWP_PASTE_TEXT, length) == 4);
    CHECK(!gets && !sets && !reads && !writes);
    CHECK(poll() == IUWP_KEY_COPY && !submit(IUWP_COPY_TEXT, length) && local == source);
    CHECK(submit(IUWP_COPY_TEXT, length) == 4 && sets == 1 && reads == 1);
    CHECK(poll() == IUWP_KEY_PASTE && !submit(IUWP_PASTE_TEXT, length) && destination == source);
    CHECK(submit(IUWP_PASTE_TEXT, length) == 4 && gets == 1 && writes == 1);

    // Expiry, wrong direction, malformed requests and bad guest memory.
    auto grant = [&] { return queue.pushKey(IUWP_KEY_CUT, {}, copy) && poll() == IUWP_KEY_CUT; };
    CHECK(grant() && !poll() && submit(IUWP_COPY_TEXT, length) == 4);
    CHECK(grant() && submit(IUWP_PASTE_TEXT, length) == 4 && submit(IUWP_COPY_TEXT, length) == 4);
    CHECK(grant() && submit(IUWP_COPY_TEXT, length, base, 40) == -304);
    CHECK(grant() && submit(IUWP_COPY_TEXT, length, base, 44, 0) == -304);
    CHECK(grant() && submit(IUWP_COPY_TEXT, IUWP_CLIPBOARD_UNITS + 1) == 4);
    CHECK(grant() && submit(IUWP_COPY_TEXT, length, UINT64_MAX - 1) == 4);
    CHECK(grant() && submit(IUWP_COPY_TEXT, length, base + 8) == 1);
    CHECK(sets == 1 && gets == 1 && reads == 2 && writes == 1);
    CHECK(queue.pushKey(IUWP_KEY_PASTE, {}, paste) && poll() == IUWP_KEY_PASTE);
    CHECK(submit(IUWP_PASTE_TEXT, length - 1) == 5 && writes == 1);
    CHECK(queue.pushKey(IUWP_KEY_PASTE, {}, paste) && poll() == IUWP_KEY_PASTE);
    CHECK(submit(IUWP_PASTE_TEXT, length, base + 8) == 1 && writes == 2);
    CHECK(queue.pushKey(IUWP_KEY_COPY, {}, copy) && !submit(IUWP_POLL_POINTER, 0, 0, 24));
    CHECK(submit(IUWP_COPY_TEXT, length) == 4 && sets == 1);
    CHECK(queue.pushKey(IUWP_KEY_CUT, {}, {[](std::u16string_view) { return false; }, {}}));
    CHECK(poll() == IUWP_KEY_CUT && submit(IUWP_COPY_TEXT, length) == 5);
    std::puts("Clipboard shortcut delivery, one-shot access and guest memory: ok");
}
