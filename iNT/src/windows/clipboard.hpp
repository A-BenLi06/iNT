// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "../guest/present.h"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace iuwp {
namespace clipboard {
inline uint32_t shortcutKey(WPARAM vk, bool control, bool alt, bool shift, bool localPasteboard) {
    if (alt) return 0;
    if (!control) {
        if (vk == VK_LEFT) return shift ? IUWP_KEY_SELECT_LEFT : IUWP_KEY_LEFT;
        if (vk == VK_RIGHT) return shift ? IUWP_KEY_SELECT_RIGHT : IUWP_KEY_RIGHT;
        if (vk == VK_DELETE && !shift) return IUWP_KEY_FORWARD_DELETE;
    }
    if (vk == VK_HOME) return shift ? IUWP_KEY_SELECT_HOME : IUWP_KEY_HOME;
    if (vk == VK_END) return shift ? IUWP_KEY_SELECT_END : IUWP_KEY_END;
    if (!control) return 0;
    if (shift) {
        if (localPasteboard && vk == 'C') return IUWP_KEY_EXPORT_BOARD;
        if (localPasteboard && vk == 'V') return IUWP_KEY_IMPORT_BOARD;
        return 0;
    }
    switch (vk) {
    case 'A': return IUWP_KEY_SELECT_ALL;
    case 'C': return IUWP_KEY_COPY;
    case 'X': return IUWP_KEY_CUT;
    case 'V': return IUWP_KEY_PASTE;
    default: return 0;
    }
}

// Like ioswine's pasteboard_bridge, validate and bound the entire payload.
// Clipboard contents must never appear in diagnostics.
constexpr size_t limit = IUWP_CLIPBOARD_UNITS;
enum class Target { guest, windows };

inline std::optional<std::u16string> convert(std::u16string_view text, Target target) {
    bool windows = target == Target::windows;
    if (text.empty() || text.size() > (windows ? limit : 2 * limit)) return {};
    std::u16string out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        auto c = text[i];
        if (!c || IS_LOW_SURROGATE(c)) return {};
        if (IS_HIGH_SURROGATE(c)) {
            if (i + 1 == text.size() || !IS_LOW_SURROGATE(text[i + 1])) return {};
            out += c;
            out += text[++i];
        } else if (c == u'\r' || c == u'\n') {
            if (c == u'\r' && i + 1 < text.size() && text[i + 1] == u'\n') ++i;
            if (windows) out += u'\r';
            out += u'\n';
        } else {
            out += c;
        }
    }
    if (!windows && out.size() > limit) return {};
    return out;
}

inline std::optional<std::u16string> decode(const void* data, size_t bytes) {
    // CF_UNICODETEXT ends at the first NUL. GlobalSize can include unused
    // allocation space whose contents are not part of the clipboard text.
    static_assert(sizeof(WCHAR) == sizeof(char16_t));
    if (!data || bytes < sizeof(char16_t)) return {};
    const size_t units = bytes / sizeof(char16_t);
    std::u16string_view block(static_cast<const char16_t*>(data),
                              units > 2 * limit + 1 ? 2 * limit + 1 : units);
    auto end = block.find(u'\0');
    if (end == block.npos) return {};
    return convert(block.substr(0, end), Target::guest);
}

struct Win32 {
    static bool open(HWND owner) { return OpenClipboard(owner); }
    static void close() { CloseClipboard(); }
    static DWORD sequence() { return GetClipboardSequenceNumber(); }
    static HGLOBAL get(UINT format) { return GetClipboardData(format); }
    static bool empty() { return EmptyClipboard(); }
    static bool set(UINT format, HGLOBAL memory) { return SetClipboardData(format, memory) != nullptr; }
};

template<class Api>
class Session {
    Api& api;
    bool opened;
public:
    Session(Api& api, HWND owner) : api(api), opened(owner && api.open(owner)) {}
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
    ~Session() { if (opened) api.close(); }
    bool current(DWORD sequence) const {
        return opened && (!sequence || api.sequence() == sequence);
    }
};

class Lock {
    HGLOBAL memory;
public:
    void* const data;
    explicit Lock(HGLOBAL handle) : memory(handle), data(GlobalLock(handle)) {}
    Lock(const Lock&) = delete;
    Lock& operator=(const Lock&) = delete;
    ~Lock() { if (data) GlobalUnlock(memory); }
};

inline std::optional<std::u16string> read(auto& api, HWND owner, DWORD expectedSequence) {
    Session session(api, owner);
    if (!session.current(expectedSequence)) return {};
    auto handle = api.get(CF_UNICODETEXT);
    if (!handle) return {};
    Lock locked(handle);
    return decode(locked.data, GlobalSize(handle));
}

inline bool write(auto& api, HWND owner, std::u16string_view text, DWORD expectedSequence) {
    auto encoded = convert(text, Target::windows);
    if (!encoded) return false;
    size_t bytes = (encoded->size() + 1) * sizeof(char16_t);
    std::unique_ptr<void, decltype(&GlobalFree)> memory(
        GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes), &GlobalFree);
    if (!memory) return false;
    {
        Lock locked(memory.get());
        if (!locked.data) return false;
        std::memcpy(locked.data, encoded->c_str(), bytes);
    }
    Session session(api, owner);
    if (!session.current(expectedSequence) || !api.empty() ||
        !api.set(CF_UNICODETEXT, memory.get())) return false;
    memory.release(); // SetClipboardData transferred ownership to Windows.
    return true;
}
} // namespace clipboard

inline std::optional<std::u16string> readClipboard(HWND owner, DWORD expectedSequence = 0) {
    clipboard::Win32 api;
    return clipboard::read(api, owner, expectedSequence);
}

inline bool writeClipboard(HWND owner, std::u16string_view text, DWORD expectedSequence = 0) {
    clipboard::Win32 api;
    return clipboard::write(api, owner, text, expectedSequence);
}
} // namespace iuwp
