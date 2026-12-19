// SPDX-License-Identifier: GPL-3.0-or-later
#include "../src/ipc/mig.hpp"
#include "../src/windows/pointer.hpp"
#include <cstdio>

#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "input test line %d\n", __LINE__); return 1; } } while (false)

static int subtreeRequests() {
    using namespace iuwp;
    // Use independent addresses above 4 GiB and insist on exact read sizes.
    constexpr uint64_t pixels = 0x100004000, texture = 0x100008000, commands = 0x10000c000;
    constexpr uint32_t width = 4, height = 32, pitch = width * 4;
    struct Request {
        uint32_t header[6]{}, ndr[2]{0, 1};
        uint64_t bgra = pixels;
        uint32_t w = width, h = height, count = 1, format = IUWP_BGRA_PREMULTIPLIED;
        IuwpList list{4, 28, 1, 7};
        uint64_t layer = texture, scene = commands;
    } request;
    static_assert(IUWP_PRESENT_SUBTREE == 19 && sizeof(Request) == 88 &&
                  offsetof(Request, layer) == 72 && offsetof(Request, scene) == 80);
    IuwpRetainedScene scene{};
    scene.scene = {width, height, 1, IW_SCENE_READBACK, 41};
    scene.changed = 1;
    scene.draws[0] = {.kind = IW_SCENE_TEXTURE, .texture = 1,
                      .dst = {0, 0, width, height}, .clip = {0, 0, width, height},
                      .mask = {}, .uv = {0, 0, 1, 1}, .rgba = {},
                      .opacity = 1, .corner = 0, .sigma = 0};
    std::vector<uint8_t> window(height * pitch, 0x44);
    // Two rows above, 24 visible and one below. Legacy edges have only three.
    std::vector<uint8_t> list(27 * pitch);
    for (size_t i = 0; i < list.size(); ++i) list[i] = uint8_t(i);
    KernelMessages kernel;
    unsigned presented = 0, reads = 0, windowReads = 0;
    Frame frame{};
    kernel.present = [&](Frame next) { ++presented; frame = std::move(next); };
    auto read = [&](uint64_t address, void* dest, size_t length) {
        ++reads;
        if (address == commands && length == offsetof(IuwpRetainedScene, draws) + sizeof(IWLayerDraw)) {
            std::memcpy(dest, &scene, length);
        } else if (address == texture && length == list.size()) {
            std::memcpy(dest, list.data(), length);
        } else if (address == pixels && length == window.size()) {
            ++windowReads;
            std::memcpy(dest, window.data(), length);
        } else return false;
        return true;
    };
    auto submit = [&](Request input, size_t size = sizeof(Request), uint32_t id = IUWP_PRESENT_SUBTREE) {
        idroid::ipc::MsgArgs m{};
        m.id = id;
        m.local = 0x203;
        auto reply = kernel.submit(m, {reinterpret_cast<const uint8_t*>(&input), size}, read,
                                   [](uint64_t, const void*, size_t) { return false; });
        if (reply.size() != 36 || field<uint32_t>(&reply[4]) != 36 ||
            field<uint32_t>(&reply[20]) != id + 100) return -1;
        return field<int32_t>(&reply[32]);
    };
    CHECK(!submit(request) && presented == 1 && windowReads == 1);
    CHECK(frame.bgra == window && frame.edges.empty() && frame.listTexture == list);
    CHECK(frame.list.top == 4 && frame.list.bottom == 28 && frame.list.up == 1 && frame.list.down == 7);
    CHECK(frame.retainedFrame == 41 && !frame.retainedBase && frame.changedLayers == 1);
    const auto stamp = frame.retainedStamp;
    CHECK(stamp && !frame.retainedBaseStamp);

    // Reject malformed envelopes and impossible regions before any copyin.
    reads = 0;
    CHECK(submit(request, 87) == -304);
    CHECK(submit({.ndr = {1, 1}}) == -304 && submit({.ndr = {0, 0x101}}) == -304);
    CHECK(submit({.list = {}}) == 4 && submit({.list = {28, 28, 1, 7}}) == 4);
    CHECK(submit({.list = {4, 33, 1, 7}}) == 4 && submit({.list = {4, 28, 33, 0}}) == 4);
    CHECK(submit({.list = {4, 28, 0, 0}}) == 4 && submit({.list = {0, 32, 1, 7}}) == 4);
    CHECK(submit({.bgra = 0}) == 1 && submit({.bgra = UINT64_MAX - 1}) == 1);
    CHECK(submit({.layer = 0}) == 1 && submit({.layer = UINT64_MAX - 3 * pitch}) == 1);
    // Each texture fits separately, but together they exceed 64 MiB.
    CHECK(submit({.w = 4096, .h = 2200, .list = {100, 2100, 1, 1}}) == 4);
    CHECK(!reads && presented == 1);

    // Even errors after reading the new list must not consume a generation.
    scene.base = 41;
    scene.scene.frame = 42;
    scene.changed = 0;
    window[0] = 0x99;
    list[0] = 0xaa;
    CHECK(submit({.layer = texture + 1}) == 1);
    CHECK(submit({.scene = 0}) == 1 && submit({.scene = UINT64_MAX - 1}) == 1);
    scene.base = 40;
    CHECK(submit(request) == 4);
    scene.base = 41;
    scene.draws[0].clip[3] = height + 1;
    CHECK(submit(request) == 4 && presented == 1);
    scene.draws[0].clip[3] = height;
    CHECK(!submit(request) && presented == 2 && windowReads == 1);
    CHECK(frame.retainedFrame == 42 && frame.retainedBase == 41 && !frame.changedLayers);
    CHECK(frame.retainedBaseStamp == stamp && frame.retainedStamp == stamp + 1);
    CHECK(frame.bgra.size() == window.size() && frame.bgra[0] == 0x44);
    CHECK(frame.listTexture == list && frame.edges.empty());

    // A packed-edge fallback can reuse the window, never the subtree.
    scene.base = 42;
    scene.scene.frame = 43;
    list.resize(3 * pitch);
    CHECK(!submit(request, sizeof request, IUWP_PRESENT_RETAINED) && presented == 3);
    CHECK(frame.listTexture.empty() && frame.edges == list && frame.retainedBaseStamp == stamp + 1);
    std::puts("Scroll subtree messages, bounds and retained generations: ok");
    return 0;
}

int main() {
    using namespace iuwp;
    CHECK(!subtreeRequests());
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
    uint32_t listener = 0;
    unsigned grants = 0, checks = 0;
    bool live = true;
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
        auto result = kernel.submit(message, {reinterpret_cast<uint8_t*>(args), size}, read, write, [&](bool requireLive) {
            ++(requireLive ? checks : grants);
            return requireLive && !live ? 0u : listener;
        });
        if (result.size() < 36 || field<uint32_t>(&result[4]) != result.size() ||
            field<uint32_t>(&result[20]) != id + 100) return -1;
        auto kr = field<int32_t>(&result[32]);
        if (kr) return result.size() == 36 ? kr : -1;
        if (id == IUWP_POLL_INPUT)
            return result.size() == 36 + sizeof(IuwpInput) ?
                field<int32_t>(&result[36 + offsetof(IuwpInput, key)]) : -1;
        if (id == IUWP_PASTE_TEXT)
            return result.size() == 40 && field<uint32_t>(&result[36]) == destination.size() ? 0 : -1;
        if (id == IUWP_POLL_BACKGROUND || id == IUWP_INPUT_WAITING || id == IUWP_WHEEL_WAITING)
            return result.size() == 40 ? field<int32_t>(&result[36]) : -1;
        return 0;
    };
    auto poll = [&] { return submit(IUWP_POLL_INPUT, 0, 0, 24); };
    auto waiting = [&] { return submit(IUWP_INPUT_WAITING, 0, 0, 24); };
    CHECK(waiting() == 0 && submit(IUWP_INPUT_WAITING) == -304);
    auto wheelWaiting = [&] { return submit(IUWP_WHEEL_WAITING, 0, 0, 24); };
    CHECK(!wheelWaiting() && submit(IUWP_WHEEL_WAITING) == -304);
    kernel.inputWaiting = [&](bool wheelOnly) { return wheelOnly ? queue.wheelWaiting() : !queue.empty(); };
    CHECK(waiting() == 0 && queue.wheel({.5f, .5f}, .25f));
    CHECK(!wheelWaiting());
    CHECK(waiting() == 1 && waiting() == 1 && poll() == IUWP_KEY_WHEEL && waiting() == 0);
    CHECK(queue.wheel({.5f, .5f}, -.25f) && wheelWaiting() && wheelWaiting());
    CHECK(poll() == IUWP_KEY_WHEEL && !wheelWaiting());
    CHECK(queue.wheel({.5f, .5f}, .25f) && queue.wheel({.5f, .5f}, -.25f));
    CHECK(!wheelWaiting() && waiting() && poll() == IUWP_KEY_WHEEL);
    CHECK(queue.wheel({.6f, .5f}, .25f) && !wheelWaiting() && poll() == IUWP_KEY_WHEEL);
    auto background = [&] { return submit(IUWP_POLL_BACKGROUND, 0, 0, 24); };
    CHECK(background() == 0 && submit(IUWP_POLL_BACKGROUND) == -304);
    SceneVisibility scene;
    kernel.visibility = &scene;
    scene.show(true);
    CHECK(!scene.pending(false));
    // A slow guest must not lose a minimize/restore pair followed by close.
    scene.show(false);
    scene.show(false);
    scene.show(true);
    scene.close();
    using ClosePhase = SceneVisibility::ClosePhase;
    constexpr auto budget = SceneVisibility::closeTimeoutMs;
    CaptureCloseDeadline closeDeadline;
    closeDeadline.start(100);
    CHECK(scene.closePhase() == ClosePhase::delivery);
    CHECK(scene.pending(false) && !scene.pending(true) && !background());
    scene.delivered();
    CHECK(!scene.pending(false) && scene.pending(true) && !background());
    scene.delivered();
    CHECK(scene.pending(false) && !scene.pending(true) && !background());
    scene.delivered();
    CHECK(scene.closePhase() == ClosePhase::background);
    CHECK(!closeDeadline.expired(100 + budget - 1, scene.closePhase()));
    CHECK(submit(IUWP_POLL_BACKGROUND) == -304 && scene.closePhase() == ClosePhase::background);
    CHECK(!scene.pending(true) && background() == 1);
    CHECK(scene.closePhase() == ClosePhase::exit);
    CHECK(!closeDeadline.expired(100 + 2 * budget - 2, scene.closePhase()));
    CHECK(!closeDeadline.expired(100 + 3 * budget - 3, scene.closePhase()));
    CHECK(closeDeadline.expired(100 + 3 * budget - 2, scene.closePhase()));
    CaptureCloseDeadline missedDelivery;
    missedDelivery.start(100);
    CHECK(missedDelivery.expired(100 + budget, ClosePhase::background));
    SceneVisibility minimized;
    minimized.show(false);
    minimized.delivered();
    CHECK(!minimized.terminateInBackground());
    minimized.close();
    minimized.show(true); // A late resize may arrive during WM_CLOSE.
    CHECK(!minimized.pending(true) && minimized.terminateInBackground());
    kernel.visibility = nullptr;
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
    CHECK(grant() && !waiting() && submit(IUWP_COPY_TEXT, length) == 4);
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
    // A board key has no transfer rights until its service is published.
    CHECK(!queue.pushKey(IUWP_KEY_EXPORT_BOARD, {}, paste));
    CHECK(!queue.pushKey(IUWP_KEY_IMPORT_BOARD, {}, copy));
    CHECK(!queue.pushKey(IUWP_KEY_EXPORT_BOARD) && !queue.pushKey(IUWP_KEY_IMPORT_BOARD));
    auto fromBoard = [&] {
        return queue.pushKey(IUWP_KEY_EXPORT_BOARD, {}, copy) && poll() == IUWP_KEY_EXPORT_BOARD;
    };
    auto toBoard = [&] {
        return queue.pushKey(IUWP_KEY_IMPORT_BOARD, {}, paste) && poll() == IUWP_KEY_IMPORT_BOARD;
    };
    CHECK(fromBoard() && submit(IUWP_COPY_TEXT, length) == 4);
    CHECK(toBoard() && submit(IUWP_PASTE_TEXT, length) == 4);
    auto previousGets = gets, previousSets = sets;
    CHECK(grants == 2 && !checks); // ordinary edits never consult the service
    listener = 0x1203;
    live = false;
    CHECK(toBoard() && submit(IUWP_PASTE_TEXT, length) == 4);
    CHECK(fromBoard());
    live = true;
    CHECK(!submit(IUWP_COPY_TEXT, length)); // first demand started the service
    CHECK(sets == previousSets + 1 && gets == previousGets);
    ++previousSets;
    CHECK(toBoard());
    listener = 0x1303; // Re-registration does not inherit an earlier grant.
    CHECK(submit(IUWP_PASTE_TEXT, length) == 4);
    CHECK(fromBoard());
    listener = 0;
    CHECK(submit(IUWP_COPY_TEXT, length) == 4);
    listener = 0x1403;
    CHECK(fromBoard() && submit(IUWP_PASTE_TEXT, length) == 4 && submit(IUWP_COPY_TEXT, length) == 4);
    CHECK(toBoard() && !poll() && submit(IUWP_PASTE_TEXT, length) == 4);
    CHECK(sets == previousSets && gets == previousGets);
    local.clear();
    destination.clear();
    CHECK(fromBoard() && !submit(IUWP_COPY_TEXT, length) && local == source);
    CHECK(submit(IUWP_COPY_TEXT, length) == 4 && sets == previousSets + 1);
    CHECK(toBoard() && !submit(IUWP_PASTE_TEXT, length) && destination == source);
    CHECK(submit(IUWP_PASTE_TEXT, length) == 4 && gets == previousGets + 1);
    std::puts("Clipboard shortcuts, listener lifetime, one-shot access and guest memory: ok");

    // The guest describes acceptable file types and supplies an output
    // buffer. Never ask the user to pick a file for malformed messages.
    std::string filter = "txt;md";
    constexpr uint64_t output = base + 0x4000;
    char buffer[sizeof(IuwpDocuments)]{};
    uint32_t words[14]{};
    words[7] = 1;
    words[8] = uint32_t(base);
    words[10] = uint32_t(output);
    words[12] = uint32_t(filter.size());
    words[13] = IUWP_DOCUMENT_PATH;
    auto pick = [&](size_t size = sizeof words, uint32_t request = IUWP_PICK_DOCUMENT) {
        idroid::ipc::MsgArgs m{};
        m.id = request;
        m.local = 0x203;
        auto result = kernel.submit(m, {reinterpret_cast<uint8_t*>(words), size},
            [&](uint64_t address, void* dest, size_t n) {
                if (address != base || n > filter.size()) return false;
                std::memcpy(dest, filter.data(), n);
                return true;
            }, [&](uint64_t address, const void* src, size_t n) {
                if (address != output || n > sizeof buffer) return false;
                std::memcpy(buffer, src, n);
                return true;
            });
        if (result.size() < 36) return -1;
        if (auto error = field<int32_t>(&result[32])) return error;
        if ((request == IUWP_PICK_DOCUMENTS || request == IUWP_TAKE_DOCUMENT_DROP) && result.size() == 40)
            return int(field<uint32_t>(&result[36]));
        return result.size() == 40 && field<uint32_t>(&result[36]) == std::strlen(buffer) ? 0 : -1;
    };
    CHECK(pick() == 4);
    unsigned prompts = 0;
    std::string staged = "/Data/tmp/Inbox/r1234567812345678/文档.txt";
    unsigned refusals = 0;
    unsigned photos = 0;
    std::vector<std::string> batch;
    kernel.pickDocument = [&](std::optional<PickFilter> request) -> std::vector<std::string> {
        if (!request) {
            ++refusals;
            return {};
        }
        ++prompts;
        if (request->multiple) {
            if (request->photo) return {};
            return batch;
        }
        if (request->photo) {
            ++photos;
            if (request->types == IUWP_PHOTO_TYPES) return {staged};
        } else if (request->types == "txt;md") return {staged};
        return {};
    };
    CHECK(pick(52) == -304);
    --words[13];
    CHECK(pick() == 4);
    ++words[13];
    ++words[10];
    CHECK(pick() == 1);
    --words[10];
    ++words[8];
    CHECK(pick() == 1);
    --words[8];
    filter[1] = '\0';
    CHECK(pick() == 4 && !prompts);
    filter[1] = 'x';
    CHECK(!pick() && prompts == 1 && staged == buffer);
    words[12] = 0;
    CHECK(!pick() && prompts == 2 && !buffer[0]);
    CHECK(submit(IUWP_DECLINE_DOCUMENT) == -304 && !refusals);
    CHECK(!submit(IUWP_DECLINE_DOCUMENT, 0, 0, 24) && refusals == 1 && prompts == 2);
    // A photo uses the same wire layout but must supply the fixed filter.
    auto photo = [&] { return pick(sizeof words, IUWP_PICK_PHOTO); };
    CHECK(pick(52, IUWP_PICK_PHOTO) == -304 && photo() == 4);
    words[12] = uint32_t(filter.size());
    CHECK(photo() == 4 && prompts == 2);
    filter = IUWP_PHOTO_TYPES;
    words[12] = uint32_t(filter.size());
    ++words[10];
    CHECK(photo() == 1 && prompts == 2);
    --words[10];
    staged = "/Data/tmp/Inbox/r1234567812345678/图片.png";
    CHECK(!photo() && staged == buffer && photos == 1 && prompts == 3);
    // A regular document may happen to request those same extensions.
    CHECK(!pick() && !buffer[0] && photos == 1 && prompts == 4);
    // An older single-path buffer must never be used for multi-select.
    auto multiple = [&] { return pick(sizeof words, IUWP_PICK_DOCUMENTS); };
    CHECK(multiple() == 4 && prompts == 4);
    words[13] = sizeof buffer;
    CHECK(pick() == 4 && photo() == 4 && prompts == 4);
    ++words[10];
    CHECK(multiple() == 1 && prompts == 4);
    --words[10];
    batch = {staged, "/Data/tmp/Inbox/rabcdef1234567890/second.jpg"};
    CHECK(multiple() == 2 && prompts == 5 && photos == 1);
    CHECK(staged == buffer && batch[1] == buffer + IUWP_DOCUMENT_PATH);
    batch.push_back(std::string(IUWP_DOCUMENT_PATH, 'x'));
    CHECK(multiple() == 4 && !buffer[0] && !buffer[IUWP_DOCUMENT_PATH]);
    batch.assign(IUWP_DOCUMENT_COUNT, staged);
    CHECK(multiple() == IUWP_DOCUMENT_COUNT && staged == buffer + sizeof buffer - IUWP_DOCUMENT_PATH);
    batch.push_back(staged);
    CHECK(multiple() == 4 && !buffer[0]);
    batch.clear();
    CHECK(multiple() == 0 && !buffer[0]);

    // Drop paths only come from the queued shell action, never a picker call.
    words[8] = 0;
    words[12] = 0;
    auto take = [&] { return pick(sizeof words, IUWP_TAKE_DOCUMENT_DROP); };
    CHECK(!queue.pushKey(IUWP_INPUT_DOCUMENT_DROP) && !queue.pushDocumentDrop({}) && take() == 4);
    const unsigned promptsBeforeDrop = prompts;
    unsigned grantsTaken = 0;
    std::vector<std::string> dropped{"/Data/Documents/Inbox/r1234567812345678/拖入.txt",
                                     "/Data/Documents/Inbox/rabcdef1234567890/second.md"};
    auto queueDrop = [&] {
        return queue.pushDocumentDrop([&] {
            ++grantsTaken;
            return dropped;
        });
    };
    CHECK(queue.pushKey(IUWP_KEY_ESCAPE) && queueDrop() && poll() == IUWP_KEY_ESCAPE && take() == 4);
    CHECK(poll() == IUWP_INPUT_DOCUMENT_DROP && take() == 2 && grantsTaken == 1);
    CHECK(dropped[0] == buffer && dropped[1] == buffer + IUWP_DOCUMENT_PATH);
    CHECK(take() == 4 && queueDrop() && poll() == IUWP_INPUT_DOCUMENT_DROP);
    CHECK(waiting() == 0 && take() == 4 && grantsTaken == 1 && prompts == promptsBeforeDrop);
    std::puts("Document and photo request validation, file and drop delivery and cancellation: ok");
}
