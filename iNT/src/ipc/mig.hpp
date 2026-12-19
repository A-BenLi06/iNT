// SPDX-License-Identifier: GPL-3.0-or-later
// Simple inline MIG replies adapted from iDroid kernel/mig.cpp, 2026-12-16.
#pragma once
#include "session_ipc.hpp"
#include "../loader/image.hpp"
#include "../runtime/display.hpp"
#include "../guest/present.h"
#include <bit>
#include "../../third_party/ioswine/xpcwire.hpp"
#include "../../third_party/ioswine/scene.hpp"
#include "kernel/gen/mig_names.inc"
#include "kernel/ipc_types.h"
#include "kernel/commpage.h"
#include <array>
#include <utility>

namespace iuwp {
class KernelMessages {
    static constexpr int32_t badId = -303, badArguments = -304, invalidArgument = 4;
    // XNU osfmk/mach/restartable.defs, outside the generated MIG table.
    static constexpr uint32_t registerRanges = 8000, synchronizeRanges = 8001;
    struct Range { uint64_t start; uint16_t length, recovery; uint32_t flags; };
    static_assert(sizeof(Range) == 16);
    std::vector<Range> ranges;
    ClipboardAction clipboard;
    TakeDocuments documentDrop;
    uint32_t clipboardListener = 0;
    std::optional<IuwpImeCaret> stagedCaret;
    Frame retained{};
    uint64_t retainedSerial = 0;
    Image::Code allImages{};
    bool finalDyldInfo = false;

    // Inline lookup replies follow ioswine libsystem_kernel/src/launchd.c.
    std::vector<uint8_t> lookup(const idroid::ipc::MsgArgs& m, Bytes request) const {
        auto name = ioswine::xpc::lookupName(request.subspan(24));
        uint32_t port = name ? displayService(*name) : 0;
        if (name && *name == "com.apple.frontboard.systemappservices") port = frontBoardPort;
        if (name && *name == "com.apple.backboard.hid-services.xpc") port = hidPort;
        if (name && *name == "com.apple.trustd") port = trustPort;
        if (name && *name == "com.apple.securityd") port = keychainPort;
        if (name && *name == IUWP_DISPLAY_SERVICE) port = presentPort;
        auto body = port ? ioswine::xpc::reply(0, true, pid, 1) : ioswine::xpc::reply(name ? 124 : 22);
        uint32_t size = uint32_t(body.size()) + (port ? 40u : 24u);
        uint32_t header[] = {(18u << 8) | (port ? 0x80000000u : 0u), size, 0, m.local, 0, 0x20000000,
                             1, port, 0, 17u << 16};
        std::vector<uint8_t> bytes(size);
        auto offset = size - body.size();
        std::memcpy(bytes.data(), header, offset);
        std::memcpy(bytes.data() + offset, body.data(), body.size());
        return bytes;
    }

    int32_t registerRestartable(Bytes request) {
        if (request.size() < 36 || request[28] != 1) return badArguments;
        auto count = field<uint32_t>(request.data() + 32);
        if (count > 64 || request.size() != 36 + count * sizeof(Range)) return badArguments;
        if (!count) return invalidArgument;
        std::vector<Range> input(count);
        std::memcpy(input.data(), request.data() + 36, count * sizeof(Range));
        std::sort(input.begin(), input.end(), [](const Range& a, const Range& b) {
            return a.start < b.start || (a.start == b.start && a.length < b.length);
        });
        uint64_t end = 0;
        for (auto r : input) {
            if (r.flags || r.length > 4096 || r.recovery > 4096 || r.start < end ||
                r.start > UINT64_MAX - std::max(r.length, r.recovery)) return invalidArgument;
            end = r.start + r.length;
        }
        if (!ranges.empty()) return 46;
        ranges = std::move(input);
        return 0;
    }

    static std::vector<uint8_t> response(const idroid::ipc::MsgArgs& m, int32_t kr,
                                         std::span<const uint32_t> payload = {}) {
        // Delivered send-once reply, NDR for little-endian ARM64, return code.
        uint32_t size = 36 + uint32_t(payload.size_bytes());
        uint32_t header[] = {18u << 8, size, 0, m.local, 0, m.id + 100, 0, 1, uint32_t(kr)};
        std::vector<uint8_t> bytes(size);
        std::memcpy(bytes.data(), header, sizeof header);
        if (!payload.empty()) std::memcpy(bytes.data() + sizeof header, payload.data(), payload.size_bytes());
        return bytes;
    }

    template<class Read>
    uint32_t windowScene(Frame& frame, uint64_t pixels, uint64_t commands, Read& read) {
        IuwpRetainedScene input{};
        const auto size = offsetof(IuwpRetainedScene, draws) + sizeof(IWLayerDraw) * frame.layers;
        if (!commands || commands > UINT64_MAX - size || !read(commands, &input, size)) return 1;
        uint64_t all = UINT64_MAX >> (64 - frame.layers);
        if (input.scene.width != frame.width || input.scene.height != frame.height ||
            frame.width > IW_SCENE_MAX_DIM || frame.height > IW_SCENE_MAX_DIM ||
            input.scene.count != frame.layers || input.scene.output != IW_SCENE_READBACK ||
            !input.scene.frame || input.scene.frame == input.base || (input.changed & ~all))
            return invalidArgument;
        if (input.base) {
            if (input.base != retained.retainedFrame || retained.width != frame.width ||
                retained.height != frame.height || retained.layers != frame.layers)
                return invalidArgument;
        } else if (input.changed != all) {
            return invalidArgument;
        }
        // This version accepts exactly the full viewport texture subset of
        // ioswine op20. Unrecognized geometry or effects must use snapshots.
        for (uint32_t i = 0; i < frame.layers; ++i) {
            const auto& draw = input.draws[i];
            const float rect[] = {0, 0, float(frame.width), float(frame.height)};
            const float uv[] = {0, 0, 1, 1};
            const float zero[4]{};
            const auto same = [](const float* a, const float (&b)[4]) { return std::equal(b, b + 4, a); };
            if (draw.kind != IW_SCENE_TEXTURE || draw.texture != i + 1 || draw.opacity != 1 ||
                draw.corner || draw.sigma || !same(draw.dst, rect) || !same(draw.clip, rect) ||
                !same(draw.uv, uv) || !same(draw.mask, zero) || !same(draw.rgba, zero))
                return invalidArgument;
        }
        const auto bytes = frame.bgra.size() / frame.layers;
        for (uint32_t i = 0; i < frame.layers; ++i) {
            const auto offset = i * bytes;
            auto dst = frame.bgra.data() + offset;
            if (input.changed & (1ull << i)) {
                if (!read(pixels + offset, dst, bytes)) return 1;
            } else {
                std::memcpy(dst, retained.bgra.data() + offset, bytes);
            }
        }
        frame.retainedFrame = input.scene.frame;
        frame.retainedBase = input.base;
        frame.retainedBaseStamp = input.base ? retained.retainedStamp : 0;
        // The window may have skipped a full replacement that reused a
        // guest generation number. Compare host stamps on the UI thread.
        frame.retainedStamp = ++retainedSerial;
        frame.changedLayers = input.changed;
        return 0;
    }

public:
    uint64_t synchronization = 0;
    uint64_t restartPC(uint64_t pc) const {
        for (auto r : ranges)
            if (pc > r.start && pc - r.start < r.length) return r.start + r.recovery;
        return pc;
    }
    static std::vector<uint8_t> portReply(const idroid::ipc::MsgArgs& m, uint32_t name) {
        uint32_t reply[] = {0x80000000u | (18u << 8), 40, 0, m.local, 0, m.id + 100,
                            1, name, 0, 17u << 16};
        std::vector<uint8_t> bytes(sizeof reply);
        std::memcpy(bytes.data(), reply, sizeof reply);
        return bytes;
    }
    static constexpr uint32_t systemClock = 0x403, calendarClock = 0x303;
    static constexpr uint32_t bootstrap = 0x503;
    static constexpr uint32_t taskVoucher = 0x603;
    uint32_t ioMain = 0, amfiService = 0, amfiClient = 0;
    std::function<bool(Bytes)> trustedCodeHash;
    uint32_t displayPort = 0, renderPort = 0, frontBoardPort = 0, hidPort = 0, presentPort = 0;
    uint32_t trustPort = 0, keychainPort = 0;
    bool serviceEndpoint(uint32_t name) const {
        return name && (name == frontBoardPort || name == hidPort || name == trustPort || name == keychainPort);
    }
    Present present;
    PollPointer pollPointer;
    PollInput pollInput;
    std::function<bool(bool wheelOnly)> inputWaiting;
    SceneVisibility* visibility = nullptr;
    PickDocument pickDocument;
    // The display bridge is local to this task. Never expose a guest
    // pointer to the UI thread, or copy the unused end of a padded row.
    template<class Read, class Write>
    std::vector<uint8_t> submit(const idroid::ipc::MsgArgs& m, Bytes request, Read read, Write write,
                                const std::function<uint32_t(bool)>& boardInstance = {}) {
        // The action is single use and expires on the next display request,
        // including a failed transfer, a new poll or a frame submission.
        auto action = std::exchange(clipboard, {});
        if (documentDrop && m.id != IUWP_TAKE_DOCUMENT_DROP) documentDrop = {};
        auto listener = std::exchange(clipboardListener, 0u);
        auto caret = std::exchange(stagedCaret, {});
        if (m.id == IUWP_STAGE_IME_CARET) {
            if (request.size() != 48 || field<uint32_t>(request.data() + 24) != 0 ||
                field<uint32_t>(request.data() + 28) != 1) return response(m, badArguments);
            auto bounds = field<IuwpImeCaret>(request.data() + 32);
            if (!(0 <= bounds.left && bounds.left < bounds.right && bounds.right <= 1 &&
                  0 <= bounds.top && bounds.top < bounds.bottom && bounds.bottom <= 1))
                return response(m, invalidArgument);
            stagedCaret = bounds;
            return response(m, 0);
        }
        if (m.id == IUWP_DECLINE_DOCUMENT) {
            if (request.size() != 24) return response(m, badArguments);
            if (!pickDocument) return response(m, invalidArgument);
            pickDocument(std::nullopt);
            return response(m, 0);
        }
        bool drop = m.id == IUWP_TAKE_DOCUMENT_DROP;
        if (drop || m.id == IUWP_PICK_DOCUMENT || m.id == IUWP_PICK_DOCUMENTS || m.id == IUWP_PICK_PHOTO) {
            auto takeDrop = drop ? std::exchange(documentDrop, {}) : TakeDocuments{};
            if (request.size() != 56 || field<uint32_t>(request.data() + 24) != 0 ||
                field<uint32_t>(request.data() + 28) != 1) return response(m, badArguments);
            auto types = field<uint64_t>(request.data() + 32);
            auto path = field<uint64_t>(request.data() + 40);
            auto length = field<uint32_t>(request.data() + 48);
            auto capacity = field<uint32_t>(request.data() + 52);
            bool multiple = drop || m.id == IUWP_PICK_DOCUMENTS;
            if ((drop ? !takeDrop || types || length : !pickDocument) || !path ||
                capacity != (multiple ? sizeof(IuwpDocuments) : IUWP_DOCUMENT_PATH) ||
                path > UINT64_MAX - capacity || length >= IUWP_DOCUMENT_TYPES ||
                (length && (!types || types > UINT64_MAX - length))) return response(m, invalidArgument);
            std::string extensions(length, '\0');
            if (length && !read(types, extensions.data(), length)) return response(m, 1);
            bool photo = m.id == IUWP_PICK_PHOTO;
            if (photo ? extensions != IUWP_PHOTO_TYPES : !validDocumentTypes(extensions))
                return response(m, invalidArgument);
            // Check the complete destination before prompting the user.
            std::vector<char> buffer(capacity);
            if (!write(path, buffer.data(), capacity)) return response(m, 1);
            auto result = drop ? takeDrop() : pickDocument(PickFilter{extensions, photo, multiple});
            if (result.size() > (multiple ? IUWP_DOCUMENT_COUNT : 1u)) return response(m, invalidArgument);
            for (size_t i = 0; i < result.size(); ++i) {
                const auto& name = result[i];
                if (name.empty() || name.size() >= IUWP_DOCUMENT_PATH || name.find('\0') != name.npos)
                    return response(m, invalidArgument);
                std::memcpy(buffer.data() + i * IUWP_DOCUMENT_PATH, name.data(), name.size());
            }
            if (!result.empty() && !write(path, buffer.data(), result.size() * IUWP_DOCUMENT_PATH))
                return response(m, 1);
            uint32_t value = multiple || result.empty() ? uint32_t(result.size()) : uint32_t(result.front().size());
            const uint32_t count[] = {value};
            return response(m, 0, count);
        }
        if (m.id == IUWP_COPY_TEXT || m.id == IUWP_PASTE_TEXT) {
            if (listener && (!boardInstance || listener != boardInstance(true))) return response(m, invalidArgument);
            if (request.size() != 44 || field<uint32_t>(request.data() + 24) != 0 ||
                field<uint32_t>(request.data() + 28) != 1) return response(m, badArguments);
            auto address = field<uint64_t>(request.data() + 32);
            auto units = field<uint32_t>(request.data() + 40);
            if (!address || !units || units > IUWP_CLIPBOARD_UNITS ||
                address > UINT64_MAX - units * sizeof(char16_t)) return response(m, invalidArgument);
            if (m.id == IUWP_COPY_TEXT) {
                if (!action.copy) return response(m, invalidArgument);
                std::u16string text(units, u'\0');
                if (!read(address, text.data(), units * sizeof(char16_t))) return response(m, 1);
                return response(m, action.copy(text) ? 0 : 5);
            }
            if (!action.paste) return response(m, invalidArgument);
            auto text = action.paste();
            if (!text || text->empty() || text->size() > units) return response(m, 5);
            if (!write(address, text->data(), text->size() * sizeof(char16_t))) return response(m, 1);
            const uint32_t count[] = {uint32_t(text->size())};
            return response(m, 0, count);
        }
        if (m.id == IUWP_POLL_POINTER) {
            if (request.size() != 24) return response(m, badArguments);
            static_assert(sizeof(IuwpPointer) == 24 && offsetof(IuwpPointer, time_ns) == 16);
            auto event = pollPointer ? pollPointer() : std::nullopt;
            auto words = std::bit_cast<std::array<uint32_t, 6>>(event.value_or(IuwpPointer{}));
            return response(m, 0, words);
        }
        if (m.id == IUWP_INPUT_WAITING || m.id == IUWP_WHEEL_WAITING) {
            if (request.size() != 24) return response(m, badArguments);
            const uint32_t waiting[] = {inputWaiting && inputWaiting(m.id == IUWP_WHEEL_WAITING)};
            return response(m, 0, waiting);
        }
        if (m.id == IUWP_POLL_BACKGROUND) {
            if (request.size() != 24) return response(m, badArguments);
            const uint32_t terminate[] = {visibility && visibility->acknowledgeCloseBackground()};
            return response(m, 0, terminate);
        }
        if (m.id == IUWP_POLL_INPUT) {
            if (request.size() != 24) return response(m, badArguments);
            static_assert(sizeof(IuwpInput) == 160 && offsetof(IuwpInput, text) == 32);
            auto event = pollInput ? pollInput() : std::nullopt;
            IuwpInput input{};
            if (event) {
                input = *event;
                if (event->documents) documentDrop = std::move(event->documents);
                // Bind only explicit board transfers. A lazy service may
                // start after this poll, but must be live at transfer time.
                bool boardKey = input.key == IUWP_KEY_EXPORT_BOARD || input.key == IUWP_KEY_IMPORT_BOARD;
                auto pasteboard = boardKey && boardInstance ? boardInstance(false) : 0u;
                if (!boardKey || pasteboard) {
                    clipboard = std::move(event->clipboard);
                    if (boardKey) clipboardListener = pasteboard;
                }
            }
            return response(m, 0, std::bit_cast<std::array<uint32_t, 40>>(input));
        }
        bool subtree = m.id == IUWP_PRESENT_SUBTREE;
        bool sceneRequest = subtree || m.id == IUWP_PRESENT_RETAINED;
        bool edges = m.id == IUWP_PRESENT_LIST_EDGES;
        bool list = edges || m.id == IUWP_PRESENT_LIST;
        bool layers = list || sceneRequest || m.id == IUWP_PRESENT_LAYERS;
        if (!layers && m.id != IUWP_PRESENT_FRAME) return response(m, badId);
        if (request.size() != (sceneRequest ? 88u : edges ? 80u : list ? 72u : 56u) || request[28] != 1) return response(m, badArguments);
        if (subtree && (field<uint32_t>(request.data() + 24) != 0 ||
                        field<uint32_t>(request.data() + 28) != 1)) return response(m, badArguments);
        uint64_t address = field<uint64_t>(request.data() + 32);
        auto width = field<uint32_t>(request.data() + 40);
        auto height = field<uint32_t>(request.data() + 44);
        auto stride = field<uint32_t>(request.data() + 48);
        auto format = field<uint32_t>(request.data() + 52);
        constexpr uint32_t maxSide = 16384, maxBytes = 64u << 20;
        // The layer request uses the stride field for the number of tight
        // textures. Validate the whole stack before copying any guest data.
        uint32_t count = layers ? stride : 1;
        if (!count || count > IUWP_MAX_LAYERS) return response(m, invalidArgument);
        if (layers) stride = width * 4;
        if (format != IUWP_BGRA_PREMULTIPLIED || !width || !height ||
            width > maxSide || height > maxSide || width > stride / 4 ||
            width * height > maxBytes / 4 / count) return response(m, invalidArgument);
        auto row = size_t(width) * 4;
        auto span = (uint64_t(height) * count - 1) * stride + row;
        if (!address || address > UINT64_MAX - span) return response(m, 1);
        Frame frame{width, height, std::vector<uint8_t>(row * height * count), count};
        if (list || sceneRequest) {
            auto hint = field<IuwpList>(request.data() + 56);
            list = list || hint.top || hint.bottom || hint.up || hint.down;
            if (list) {
                if (hint.top >= hint.bottom || hint.bottom > height ||
                    hint.up > height || hint.down > height) return response(m, invalidArgument);
                frame.list = hint;
            }
            auto ptr = edges || sceneRequest ? field<uint64_t>(request.data() + 72) : 0;
            if (edges || ptr || subtree) {
                if (!list) return response(m, invalidArgument);
                auto rows = iuwp_edge_rows(hint, height, 1) + iuwp_edge_rows(hint, height, 0);
                if (!rows) return response(m, invalidArgument);
                if (subtree) rows += hint.bottom - hint.top;
                auto bytes = row * rows;
                if (bytes > maxBytes - frame.bgra.size()) return response(m, invalidArgument);
                if (!ptr || ptr > UINT64_MAX - bytes) return response(m, 1);
                auto& pixels = subtree ? frame.listTexture : frame.edges;
                pixels.resize(bytes);
                if (!read(ptr, pixels.data(), bytes)) return response(m, 1);
            }
        }
        if (sceneRequest) {
            if (auto error = windowScene(frame, address, field<uint64_t>(request.data() + 80), read))
                return response(m, error);
        } else if (stride == row) {
            if (!read(address, frame.bgra.data(), frame.bgra.size())) return response(m, 1);
        } else {
            for (size_t y = 0; y < height; ++y)
                if (!read(address + y * stride, frame.bgra.data() + y * row, row)) return response(m, 1);
        }
        if (sceneRequest) {
            // Retain only the last accepted texture generation. Edge rows
            // are transient and are always supplied with the associated frame.
            retained = Frame{width, height, frame.bgra, count};
            retained.retainedFrame = frame.retainedFrame;
            retained.retainedStamp = frame.retainedStamp;
        } else {
            retained = {};
        }
        frame.imeCaret = caret;
        present(std::move(frame));
        return response(m, 0);
    }
    Display display;
    uint32_t displayService(std::string_view name) const {
        if (name == "com.apple.backboard.display.services") return displayPort;
        if (name == "com.apple.CARenderServer") return renderPort;
        return 0;
    }
    bool arm64e = false;
    // The iOS mobile account inside the guest. No Windows privileges are
    // inferred from these virtual credentials.
    uint32_t uid = 501, gid = 501, pid = 0, parentPid = 1, auditVersion = 0;
    uint32_t bootstrapPort = bootstrap;
    // XNU host_special_ports.h reserves 0..7 for the kernel.
    static constexpr uint32_t lastKernelPort = 7;
    std::array<uint32_t, 36> hostPorts{};
    std::array<uint32_t, 3> registered{};
    uint64_t memorySize = maxMapped;
    KernelMessages() = default;
    KernelMessages(Image::Code images, bool pac, uint32_t process)
        : allImages(images), arm64e(pac), pid(process) {}

    bool setDyldInfo(uint64_t address, uint32_t size) {
        // XNU task_set_dyld_info: dyld may move the loader's initial
        // image info once. The kernel only stores the guest range.
        if (!address || address > UINT64_MAX - size || finalDyldInfo) return false;
        finalDyldInfo = allImages.base || allImages.size;
        allImages = {address, size};
        return true;
    }

    // XNU mach_types.defs: mach_port_info_t is a variable length array of
    // at most 17 natural_t values, including mach_port_info_ext_t's padding.
    using PortInfo = std::array<uint32_t, 17>;
    static bool makesMemoryEntry(uint32_t id) {
        return id == idroid::gen::MIG__mach_make_memory_entry ||
               id == idroid::gen::MIG_mach_make_memory_entry_64;
    }
    template<class Create, class Destroy, class Entry, class Map, class Remap,
             class Attributes, class Context, class Connection, class Replace>
    std::vector<uint8_t> reply(const idroid::ipc::MsgArgs& m, Bytes request, std::vector<uint8_t>& outOfLine,
                               Create createSemaphore, Destroy destroySemaphore, Entry makeEntry, Map map, Remap remap,
                               Attributes attributes, Context context, Connection connection, Replace replace) {
        using namespace idroid::ipc;
        using namespace idroid::gen;
        if (ioMain && m.remote == kHostName && m.id == MIG_host_get_io_main && request.size() == 24)
            return portReply(m, ioMain);
        if (ioMain && m.remote == ioMain && m.id == MIG_io_server_version && request.size() == 24) {
            // IOKit compatibility version from iDroid kernel/iokit.cpp.
            uint32_t version[] = {0x13480000, 0};
            return response(m, 0, version);
        }
        if (ioMain && m.remote == ioMain && m.id == MIG_io_service_get_matching_service_bin) {
            // OSSerializeBinary dictionary with one symbol key and a string value.
            if (request.size() < 68 || request[28] != 1 ||
                field<uint32_t>(request.data() + 32) != request.size() - 36 ||
                field<uint32_t>(request.data() + 36) != 0xd3 ||
                field<uint32_t>(request.data() + 40) != 0x81000001 ||
                field<uint32_t>(request.data() + 44) != 0x08000010 ||
                std::memcmp(request.data() + 48, "IOProviderClass", 16))
                return response(m, badArguments);
            auto value = field<uint32_t>(request.data() + 64);
            size_t count = value & 0xffffff;
            if ((value >> 24) != 0x89 || ((count + 3) & ~size_t(3)) != request.size() - 68)
                return response(m, badArguments);
            auto type = std::string_view(reinterpret_cast<const char*>(request.data() + 68), count);
            return portReply(m, type == "AppleMobileFileIntegrity" ? amfiService : 0);
        }
        if (amfiClient && m.remote == amfiClient && m.id == MIG_io_connect_method) {
            // AMFI selector 6, static trust lookup. One scalar, one SHA-256
            // CDHash and no output buffers or out-of-line arguments.
            const uint32_t lookup[] = {0, 1, 6, 1, 1, 0, 20};
            if (request.size() != 112 || std::memcmp(request.data() + 24, lookup, sizeof lookup) ||
                !std::ranges::all_of(request.subspan(72), [](uint8_t b) { return !b; }))
                return response(m, badArguments);
            if (!trustedCodeHash || !trustedCodeHash(request.subspan(52, 20)))
                return response(m, int32_t(0xe00002f0)); // kIOReturnNotFound
            const uint32_t counts[] = {0, 0, 0, 0};
            return response(m, 0, counts);
        }
        if (amfiClient && m.remote == amfiClient && m.id == MIG_io_service_close && request.size() == 24) {
            amfiClient = 0;
            return response(m, 0);
        }
        if (amfiService && m.remote == amfiService && amfiClient && m.id == MIG_io_service_open_extended) {
            // Own task, empty OOL properties and a type-zero connection.
            const uint32_t open[] = {2, kTaskName, 0, 19u << 16, 0, 0, 1u << 24, 0, 0, 1, 0, 0, 1, 0};
            if (request.size() != 24 + sizeof open || std::memcmp(request.data() + 24, open, sizeof open))
                return response(m, badArguments);
            auto bytes = portReply(m, amfiClient);
            bytes.resize(52);
            bytes[4] = 52;
            bytes[44] = 1;
            return bytes;
        }
        if (m.remote == kTaskName && m.id == MIG_mach_port_is_connection_for_service) {
            if (request.size() != 40 || request[28] != 1) return response(m, badArguments);
            if (!connection(field<uint32_t>(request.data() + 32), field<uint32_t>(request.data() + 36)))
                return response(m, 5); // KERN_FAILURE, as in ioswine ipc_port_is_connection_for_service
            uint32_t filterPolicy[] = {0, 0};
            return response(m, 0, filterPolicy);
        }
        if (m.remote == kTaskName && (m.id == MIG_mach_port_get_context_from_user ||
                                     m.id == MIG_mach_port_set_context)) {
            bool set = m.id == MIG_mach_port_set_context;
            if (request.size() != (set ? 44u : 36u) || request[28] != 1) return response(m, badArguments);
            uint64_t value = set ? field<uint64_t>(request.data() + 36) : 0;
            auto kr = context(field<uint32_t>(request.data() + 32), value, set);
            if (kr || set) return response(m, kr);
            uint32_t words[] = {uint32_t(value), uint32_t(value >> 32)};
            return response(m, 0, words);
        }
        if (m.remote == kTaskName && m.id == MIG_mach_port_assert_attributes) {
            if (request.size() < 44 || request[28] != 1) return response(m, badArguments);
            auto count = field<uint32_t>(request.data() + 40);
            if (count > std::tuple_size_v<PortInfo> || request.size() != 44 + count * 4)
                return response(m, badArguments);
            if (field<uint32_t>(request.data() + 36) != 8) return response(m, invalidArgument);
            if (count < 2) return response(m, 5);
            return response(m, attributes(field<uint32_t>(request.data() + 32),
                                          field<uint64_t>(request.data() + 44)));
        }
        if (m.remote == kTaskName && (m.id == MIG_mach_port_get_attributes_from_user ||
                                     m.id == MIG_mach_port_set_attributes)) {
            if (request.size() < 44 || request[28] != 1) return response(m, badArguments);
            bool set = m.id == MIG_mach_port_set_attributes;
            auto count = field<uint32_t>(request.data() + 40);
            PortInfo info{};
            if (set && count > info.size()) return response(m, badArguments);
            auto bytes = set ? count * sizeof(uint32_t) : 0;
            if (request.size() != 44 + bytes) return response(m, badArguments);
            if (bytes) std::memcpy(info.data(), request.data() + 44, bytes);
            auto kr = attributes(field<uint32_t>(request.data() + 32),
                                 field<uint32_t>(request.data() + 36), info, count, set);
            if (kr || set) return response(m, kr);
            std::array<uint32_t, 1 + std::tuple_size_v<PortInfo>> result{count};
            std::copy_n(info.begin(), count, result.begin() + 1);
            return response(m, 0, std::span(result).first(1 + count));
        }
        if (m.remote == taskVoucher && m.id == MIG_mach_voucher_attr_command) {
            if (request.size() != 48 || request[28] != 1) return response(m, badArguments);
            auto key = field<uint32_t>(request.data() + 32);
            auto command = field<uint32_t>(request.data() + 36);
            if (key != 3 || (command != 3 && command != 4) ||
                field<uint32_t>(request.data() + 40) || field<uint32_t>(request.data() + 44) < 4)
                return response(m, invalidArgument);
            // No assigned persona and no permission to adopt one.
            uint32_t payload[] = {4, command == 3 ? UINT32_MAX : 0};
            return response(m, 0, payload);
        }
        if (renderPort && m.remote == renderPort) {
            if (m.id == 40233) {
                using namespace ioswine::scene;
                if (request.size() != 36 || (m.bits & 0x80000000u)) return response(m, badArguments);
                if (field<uint32_t>(request.data() + 32) != mainDisplayID) return response(m, invalidArgument);
                double width = std::round(double(display.width) * display.scale);
                double height = std::round(double(display.height) * display.scale);
                if (width < 1 || height < 1 || width > INT32_MAX || height > INT32_MAX)
                    return response(m, invalidArgument);
                // QuartzCore 24C69 display info. Five empty OOL regions and
                // a null port precede the inline NDR, dimensions and strings.
                constexpr size_t padded = (sizeof(mainDisplayName) + 3) & ~size_t(3);
                std::vector<uint8_t> bytes(0x208 + 3 * padded);
                auto put = [&](size_t offset, uint32_t v) { std::memcpy(bytes.data() + offset, &v, 4); };
                put(0, 0x80001200);
                put(4, uint32_t(bytes.size()));
                put(12, m.local);
                put(20, m.id + 100);
                put(24, 6);
                for (auto offset : {28, 44, 60, 76, 104}) bytes[offset + 11] = 1;
                bytes[102] = 17;
                put(124, 1);
                put(128, uint32_t(width));
                put(132, uint32_t(height));
                size_t cursor = 136;
                for (unsigned i = 0; i < 3; ++i) {
                    put(cursor + 4, sizeof(mainDisplayName));
                    std::memcpy(bytes.data() + cursor + 8, mainDisplayName, sizeof(mainDisplayName));
                    cursor += 8 + padded;
                }
                // CADisplay.bounds and its native rectangle have separate
                // integer origins and extents following the variable strings.
                for (size_t rect : {cursor + 0x30, cursor + 0x40}) {
                    put(rect + 8, uint32_t(width));
                    put(rect + 12, uint32_t(height));
                }
                return bytes;
            }
            // CASGetDisplays. QuartzCore needs the same display identity as
            // FrontBoard when it creates a display link for the active scene.
            if (m.id != 40232) return response(m, badId);
            if (request.size() != 36 || (m.bits & 0x80000000u)) return response(m, badArguments);
            if (field<uint32_t>(request.data() + 32)) return response(m, 5);
            using namespace ioswine::scene;
            const std::string plist = std::string("<plist version=\"1.0\"><array><dict>")
                + "<key>kCADisplayName</key><string>" + mainDisplayName + "</string>"
                  "<key>kCADisplayDeviceName</key><string>" + mainDisplayName + "</string>"
                  "<key>kCADisplayId</key><integer>" + std::to_string(mainDisplayID) + "</integer>"
                  "</dict></array></plist>";
            outOfLine.assign(plist.begin(), plist.end());
            auto count = uint32_t(outOfLine.size());
            // The receiver acquires the mapping only at successful copyout.
            uint32_t words[] = {0x80001200, 56, 0, m.local, 0, m.id + 100, 1,
                                0, 0, 0x01000101, count, 0, 1, count};
            std::vector<uint8_t> bytes(sizeof words);
            std::memcpy(bytes.data(), words, sizeof words);
            return bytes;
        }
        if (displayPort && m.remote == displayPort) {
            // iOS 27.3 BackBoardServices BKSDisplayServicesStart, main screen info.
            if (m.id != 0x5b9175) return response(m, badId);
            if (request.size() != 24) return response(m, badArguments);
            uint32_t values[] = {std::bit_cast<uint32_t>(display.width),
                                 std::bit_cast<uint32_t>(display.height),
                                 std::bit_cast<uint32_t>(display.scale), 0, 0, 0};
            return response(m, 0, values);
        }
        if (m.remote == bootstrap) {
            if ((m.id == 0x400000cf || m.id == 0x40000324) && request.size() >= 24)
                return lookup(m, request);
            // launchd protocol_jobmgr.defs. This isolated namespace has no
            // registered external services and is its own root.
            if (m.id == 406 && request.size() == 24) return portReply(m, bootstrap);
            if (m.id == 404 && request.size() > 32 && request[28] == 1)
                return response(m, 1102); // BOOTSTRAP_UNKNOWN_SERVICE
            return response(m, badId);
        }
        if (m.remote == kTaskName && m.id == registerRanges)
            return response(m, registerRestartable(request));
        if (m.remote == kTaskName && m.id == synchronizeRanges) {
            if (request.size() != 24) return response(m, badArguments);
            ++synchronization;
            return response(m, 0);
        }
        if (makesMemoryEntry(m.id) && m.remote == kTaskName) {
            // mach_vm.defs / iDroid: a null parent descriptor precedes NDR.
            // Success carries a send right and a 64-bit size, no RetCode.
            if (request.size() != 68 || field<uint32_t>(request.data() + 24) != 1 ||
                request[38] != 19 || request[39] != 0 || request[44] != 1) return response(m, badArguments);
            if (field<uint32_t>(request.data() + 28)) return response(m, invalidArgument);
            auto length = field<uint64_t>(request.data() + 48);
            uint32_t name = 0;
            auto kr = makeEntry(length, field<uint64_t>(request.data() + 56),
                                field<uint32_t>(request.data() + 64), name);
            if (kr) return response(m, kr);
            uint32_t out[] = {0x80000000u | (18u << 8), 56, 0, m.local, 0, m.id + 100,
                              1, name, 0, 17u << 16, 0, 1, uint32_t(length), uint32_t(length >> 32)};
            std::vector<uint8_t> bytes(sizeof out);
            std::memcpy(bytes.data(), out, sizeof out);
            return bytes;
        }
        if (m.id == MIG_mach_vm_map && m.remote == kTaskName) {
            if (request.size() != 100 || field<uint32_t>(request.data() + 24) != 1 ||
                request[39] != 0 || request[44] != 1) return response(m, badArguments);
            auto object = field<uint32_t>(request.data() + 28);
            if (object && request[38] != 19) return response(m, badArguments);
            const auto* args = request.data() + 48;
            auto address = field<uint64_t>(args);
            auto kr = map(address, field<uint64_t>(args + 8), field<uint64_t>(args + 16),
                          field<uint32_t>(args + 24), field<uint32_t>(args + 40), field<uint32_t>(args + 44),
                          object, field<uint64_t>(args + 28), field<uint32_t>(args + 36), field<uint32_t>(args + 48));
            if (kr) return response(m, kr);
            uint32_t out[] = {uint32_t(address), uint32_t(address >> 32)};
            return response(m, 0, out);
        }
        if ((m.id == MIG_mach_vm_remap || m.id == MIG_mach_vm_remap_new) && m.remote == kTaskName) {
            bool modern = m.id == MIG_mach_vm_remap_new;
            if (request.size() != (modern ? 100u : 92u) || field<uint32_t>(request.data() + 24) != 1 ||
                request[38] != 19 || request[39] != 0 || request[44] != 1) return response(m, badArguments);
            if (field<uint32_t>(request.data() + 28) != kTaskName ||
                field<uint32_t>(request.data() + request.size() - 4) > 2) return response(m, invalidArgument);
            auto args = request.data() + 48;
            auto address = field<uint64_t>(args), length = field<uint64_t>(args + 8);
            auto mask = field<uint64_t>(args + 16), source = field<uint64_t>(args + 28);
            auto flags = field<uint32_t>(args + 24);
            bool copy = field<uint32_t>(args + 36) != 0;
            uint32_t prot = modern ? field<uint32_t>(args + 40) : 0;
            uint32_t maximum = modern ? field<uint32_t>(args + 44) : 0;
            auto kr = remap(address, length, mask, flags, source, copy, modern, prot, maximum);
            if (kr) return response(m, kr);
            uint32_t out[] = {uint32_t(address), uint32_t(address >> 32), prot, maximum};
            return response(m, 0, out);
        }
        if (m.id == MIG_semaphore_create && m.remote == kTaskName) {
            if (request.size() != 40 || request[28] != 1) return response(m, badArguments);
            auto policy = field<uint32_t>(request.data() + 32);
            auto value = field<int32_t>(request.data() + 36);
            if ((policy & ~6u) || value < 0) return response(m, invalidArgument);
            auto name = createSemaphore(value, policy);
            return name ? portReply(m, name) : response(m, 6);
        }
        if (m.id == MIG_semaphore_destroy && m.remote == kTaskName) {
            if (request.size() != 40 || !(m.bits & 0x80000000u) ||
                field<uint32_t>(request.data() + 24) != 1 || request[39] != 0 ||
                (request[38] != 17 && request[38] != 19)) return response(m, badArguments);
            return response(m, destroySemaphore(field<uint32_t>(request.data() + 28)));
        }
        if ((m.remote == kHostName && m.id == MIG_host_get_exception_ports) ||
            (m.remote == kTaskName && m.id == MIG_task_get_exception_ports_from_user)) {
            if (request.size() != 36 || request[28] != 1) return response(m, badArguments);
            // As in iDroid, MIG uses a fixed array of null descriptors followed
            // by NDR and a shared count of zero for the variable-length arrays.
            constexpr uint32_t count = 32, ndr = 7 + 3 * count;
            std::array<uint32_t, ndr + 3> words{0x80001200, 0, 0, m.local, 0, m.id + 100, count};
            words[1] = sizeof words;
            for (size_t i = 0; i < count; ++i) words[9 + 3 * i] = 17u << 16;
            words[ndr + 1] = 1;
            std::vector<uint8_t> bytes(sizeof words);
            std::memcpy(bytes.data(), words.data(), sizeof words);
            return bytes;
        }
        if (m.remote == kTaskName && m.id == MIG_mach_ports_lookup) {
            if (request.size() != 24) return response(m, badArguments);
            // _kernelrpc_mach_ports_lookup3 returns three inline rights, including null slots.
            uint32_t words[] = {0x80001200, 64, 0, m.local, 0, m.id + 100, 3,
                                registered[0], 0, 17u << 16, registered[1], 0, 17u << 16,
                                registered[2], 0, 17u << 16};
            std::vector<uint8_t> bytes(sizeof words);
            std::memcpy(bytes.data(), words, sizeof words);
            return bytes;
        }
        if (m.remote == kTaskName && m.id == MIG_mach_ports_register) {
            if (request.size() != 64 || field<uint32_t>(request.data() + 24) != registered.size())
                return response(m, badArguments);
            std::array<uint32_t, 3> names{};
            for (size_t i = 0; i < names.size(); ++i) {
                auto d = request.data() + 28 + 12 * i;
                if (d[10] != 19 || d[11]) return response(m, badArguments);
                names[i] = field<uint32_t>(d);
                if (auto error = replace(registered[i], names[i], true)) return response(m, error);
            }
            for (size_t i = 0; i < names.size(); ++i) replace(registered[i], names[i], false);
            return response(m, 0);
        }
        if ((m.id == MIG_task_set_special_port_from_user && m.remote == kTaskName) ||
            (m.id == MIG_host_set_special_port_from_user && m.remote == kHostName)) {
            if (request.size() != 52 || field<uint32_t>(request.data() + 24) != 1 ||
                request[38] != 19 || request[39] || request[44] != 1) return response(m, badArguments);
            auto which = field<uint32_t>(request.data() + 48);
            auto name = field<uint32_t>(request.data() + 28);
            if (m.remote == kTaskName) {
                if (which != 4) return response(m, invalidArgument);
                return response(m, replace(bootstrapPort, name));
            }
            if (uid || which <= lastKernelPort || which >= hostPorts.size()) return response(m, invalidArgument);
            return response(m, replace(hostPorts[which], name));
        }
        if (m.id == MIG_host_get_special_port_from_user && m.remote == kHostName) {
            if (request.size() != 40 || request[28] != 1) return response(m, badArguments);
            auto node = field<int32_t>(request.data() + 32);
            auto which = field<uint32_t>(request.data() + 36);
            if (uid || node != -1 || which <= lastKernelPort || which >= hostPorts.size())
                return response(m, invalidArgument);
            return portReply(m, hostPorts[which]);
        }
        if (m.id == MIG_task_get_special_port_from_user && m.remote == kTaskName) {
            if (request.size() != 36 || request[28] != 1) return response(m, badArguments);
            switch (field<uint32_t>(request.data() + 32)) {
            case 1: return portReply(m, kTaskName);
            case 2: return portReply(m, kHostName);
            case 4: return portReply(m, bootstrapPort);
            case 10: return portReply(m, 0); // No TASK_DEBUG_CONTROL_PORT installed
            default: return response(m, invalidArgument);
            }
        }
        if (m.id == MIG_host_get_clock_service && m.remote == kHostName) {
            if (request.size() != 36 || request[28] != 1) return response(m, badArguments);
            auto id = field<uint32_t>(request.data() + 32);
            if (id > 1) return response(m, invalidArgument);
            return portReply(m, id ? calendarClock : systemClock);
        }
        if (m.id == MIG_clock_get_time && (m.remote == systemClock || m.remote == calendarClock)) {
            using namespace idroid::commpage;
            uint64_t ticks = m.remote == systemClock ? absolute_time() : wallMicros();
            uint64_t hz = m.remote == systemClock ? kFrequency : 1000000;
            uint32_t ts[] = {uint32_t(ticks / hz), uint32_t((ticks % hz) * 1000000000 / hz)};
            return response(m, 0, ts);
        }
        if (m.id == MIG_host_page_size && m.remote == kHostName) {
            uint32_t size[] = {uint32_t(kPage), 0};
            return response(m, 0, size);
        }
        if (m.id != MIG_task_info_from_user && m.id != MIG_host_info) return response(m, badId);
        if (request.size() != 40 || request[28] != 1) return response(m, badArguments);
        auto flavor = field<uint32_t>(request.data() + 32);
        auto capacity = field<uint32_t>(request.data() + 36);
        if (m.id == MIG_task_info_from_user && m.remote == kTaskName && flavor == 15) {
            if (capacity < 8) return response(m, invalidArgument);
            // TASK_AUDIT_TOKEN. Boot credentials and version come from the host process table.
            std::array<uint32_t, 9> info{8, uid, uid, gid, uid, gid, pid, pid, 1};
            if (auditVersion) {
                auto token = BootAudit{pid, uid, gid, auditVersion}.token();
                std::ranges::copy(token, info.begin() + 1);
            }
            return response(m, 0, info);
        }
        if (m.id == MIG_task_info_from_user && m.remote == kTaskName && flavor == 13) {
            if (capacity < 2) return response(m, invalidArgument);
            uint32_t info[] = {2, uid, gid};
            return response(m, 0, info);
        }
        if (m.id == MIG_task_info_from_user && m.remote == kTaskName && flavor == 17) {
            // TASK_DYLD_INFO predates the 64-bit format field. The capacity
            // determines which of the two layouts the caller expects.
            if (capacity < 4) return response(m, invalidArgument);
            uint32_t count = std::min(capacity, 5u);
            uint32_t info[] = {count, uint32_t(allImages.base), uint32_t(allImages.base >> 32),
                               uint32_t(allImages.size), uint32_t(allImages.size >> 32), 1};
            return response(m, 0, std::span(info).first(1 + count));
        }
        if (m.id == MIG_host_info && m.remote == kHostName && flavor == 1) {
            // HOST_BASIC_INFO reflects the same virtual CPU and budget as commpage.
            auto count = std::min(capacity, 12u);
            uint32_t info[] = {count, 1, 1, uint32_t(memorySize), idroid::macho::kCpuTypeArm64,
                               arm64e ? ioswine::CPU_SUBTYPE_ARM64E : ioswine::CPU_SUBTYPE_ARM64_ALL,
                               0, 1, 1, 1, 1, uint32_t(memorySize), uint32_t(memorySize >> 32)};
            return response(m, 0, std::span(info).first(1 + count));
        }
        if (m.id == MIG_host_info && m.remote == kHostName && flavor == 5) {
            // HOST_PRIORITY_INFO: Darwin priority classes used by libpthread.
            auto count = std::min(capacity, 8u);
            uint32_t info[] = {count, 31, 47, 31, 0, 4, 63, 80, 127};
            return response(m, 0, std::span(info).first(1 + count));
        }
        return response(m, invalidArgument);
    }
};
} // namespace iuwp
