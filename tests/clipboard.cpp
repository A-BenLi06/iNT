// SPDX-License-Identifier: GPL-3.0-or-later
#include "../src/clipboard.hpp"
#include <cstdio>

using namespace iuwp;
using namespace std::literals;
#define CHECK(expr) do { if (!(expr)) return __LINE__; } while (false)

static int conversion() {
    using namespace clipboard;
    for (bool enabled : {true, false}) {
        CHECK(shortcutKey(VK_LEFT, false, false, false, enabled) == IUWP_KEY_LEFT);
        CHECK(shortcutKey(VK_RIGHT, false, false, true, enabled) == IUWP_KEY_SELECT_RIGHT);
        CHECK(shortcutKey(VK_HOME, true, false, true, enabled) == IUWP_KEY_SELECT_HOME);
        CHECK(shortcutKey(VK_END, false, false, false, enabled) == IUWP_KEY_END);
        CHECK(shortcutKey(VK_DELETE, false, false, false, enabled) == IUWP_KEY_FORWARD_DELETE);
        CHECK(!shortcutKey(VK_DELETE, false, false, true, enabled));
        CHECK(!shortcutKey(VK_LEFT, true, false, false, enabled));
        CHECK(!shortcutKey(VK_RIGHT, false, true, false, enabled));
        CHECK(shortcutKey('A', true, false, false, enabled) == IUWP_KEY_SELECT_ALL);
        CHECK(shortcutKey('C', true, false, false, enabled) == IUWP_KEY_COPY);
        CHECK(shortcutKey('X', true, false, false, enabled) == IUWP_KEY_CUT);
        CHECK(shortcutKey('V', true, false, false, enabled) == IUWP_KEY_PASTE);
        CHECK(shortcutKey('C', true, false, true, enabled) == (enabled ? IUWP_KEY_EXPORT_BOARD : 0));
        CHECK(shortcutKey('V', true, false, true, enabled) == (enabled ? IUWP_KEY_IMPORT_BOARD : 0));
        CHECK(!shortcutKey('X', true, false, true, enabled));
        CHECK(!shortcutKey('C', false, false, true, enabled));
        CHECK(!shortcutKey('V', true, true, true, enabled));
    }
    constexpr auto mixed = u"中\r\n文\ra\n\U0001f642"sv;
    CHECK(convert(mixed, Target::guest) == u"中\n文\na\n\U0001f642");
    CHECK(convert(mixed, Target::windows) == u"中\r\n文\r\na\r\n\U0001f642");
    for (auto invalid : {u""sv, u"a\0b"sv, u"\xdc00"sv, u"a\xd800"sv, u"\xd800\n"sv}) {
        CHECK(!convert(invalid, Target::guest));
        CHECK(!convert(invalid, Target::windows));
    }
    std::u16string lines(limit, u'\n');
    auto expanded = convert(lines, Target::windows);
    CHECK(expanded && expanded->size() == 2 * limit);
    CHECK(decode(expanded->c_str(), (expanded->size() + 1) * sizeof(char16_t)) == lines);
    CHECK(!convert(*expanded + u"x", Target::guest));
    CHECK(!convert(lines + u"x", Target::guest));
    CHECK(!convert(lines + u"x", Target::windows));
    CHECK(!decode(nullptr, 0));
    CHECK(!decode(u"a", 3));
    CHECK(!decode(u"a", sizeof(char16_t)));
    CHECK(decode(u"a\0b", sizeof(u"a\0b")) == u"a"); // Ignore bytes beyond the terminator.
    CHECK(decode(u"a\0\0", sizeof(u"a\0\0")) == u"a");
    return 0;
}

// Replace only the clipboard service. Handles and lock counts are real.
struct MemoryClipboard {
    HGLOBAL data = nullptr, rejected = nullptr;
    DWORD version = 1;
    bool busy = false, changeOnOpen = false, failEmpty = false, failSet = false;
    bool opened = false, valid = true;
    unsigned reads = 0, clears = 0, writes = 0, closes = 0;

    ~MemoryClipboard() { if (data) GlobalFree(data); }
    bool open(HWND owner) {
        valid &= !opened && owner == reinterpret_cast<HWND>(this);
        if (busy) return false;
        if (changeOnOpen) ++version;
        return opened = true;
    }
    void close() {
        valid &= opened && (!data || !(GlobalFlags(data) & GMEM_LOCKCOUNT));
        opened = false;
        ++closes;
    }
    DWORD sequence() {
        valid &= opened;
        return version;
    }
    HGLOBAL get(UINT format) {
        valid &= opened && format == CF_UNICODETEXT;
        ++reads;
        return data;
    }
    bool empty() {
        valid &= opened;
        ++clears;
        if (failEmpty) return false;
        if (data) data = GlobalFree(data);
        ++version;
        return true;
    }
    bool set(UINT format, HGLOBAL handle) {
        valid &= opened && !data && format == CF_UNICODETEXT && !(GlobalFlags(handle) & GMEM_LOCKCOUNT);
        ++writes;
        if (failSet) {
            rejected = handle;
            return false;
        }
        data = handle;
        return true;
    }
};

static int adapter() {
    MemoryClipboard api;
    auto owner = reinterpret_cast<HWND>(&api);
    auto read = [&](DWORD seq = 0) { return clipboard::read(api, owner, seq); };
    auto write = [&](std::u16string_view text, DWORD seq = 0) { return clipboard::write(api, owner, text, seq); };
    api.busy = true;
    CHECK(!read() && !write(u"busy") && !api.closes && !api.reads && !api.clears);
    api.busy = false;
    CHECK(!read() && api.closes == 1);
    CHECK(write(u"A\n\U0001f600\rB", api.version) && api.writes == 1);
    CHECK(read(api.version) == u"A\n\U0001f600\nB");
    {
        clipboard::Lock locked(api.data);
        constexpr char16_t expected[] = u"A\r\n\U0001f600\r\nB";
        CHECK(locked.data && GlobalSize(api.data) >= sizeof expected);
        CHECK(!std::memcmp(locked.data, expected, sizeof expected));
    }
    // A competing copy can occur between the key press and OpenClipboard.
    api.changeOnOpen = true;
    CHECK(!read(api.version) && !write(u"stale", api.version));
    CHECK(api.reads == 2 && api.clears == 1 && api.closes == 5);
    api.changeOnOpen = false;
    api.failEmpty = true;
    CHECK(!write(u"replacement") && api.writes == 1);
    CHECK(!write(u"a\0b"sv) && api.clears == 2 && read() == u"A\n\U0001f600\nB");
    api.failEmpty = false;
    api.failSet = true;
    CHECK(!write(u"rejected") && api.rejected && !api.data);
    CHECK(GlobalFlags(api.rejected) == GMEM_INVALID_HANDLE);
    api.failSet = false;
    std::u16string lines(IUWP_CLIPBOARD_UNITS, u'\n');
    CHECK(write(lines) && read() == lines);
    CHECK(api.valid && !api.opened);
    return 0;
}

// Never open the inherited clipboard, even for a read. Require a freshly
// created noninteractive station and verify both object names after switching.
struct PrivateStation {
    HWINSTA inherited = GetProcessWindowStation(), station = nullptr;
    HDESK original = GetThreadDesktop(GetCurrentThreadId()), desktop = nullptr;
    HWND owner = nullptr;

    static std::wstring objectName(HANDLE handle) {
        wchar_t buffer[128]{};
        if (!GetUserObjectInformationW(handle, UOI_NAME, buffer, sizeof buffer, nullptr)) return {};
        return buffer;
    }

    bool create() {
        if (!inherited || !original) return false;
        auto previousName = objectName(inherited);
        if (previousName.empty()) return false;
        // CWF_CREATE_ONLY forbids reopening an existing station. An empty
        // DACL and a non-inheritable handle keep this test's station private.
        SECURITY_DESCRIPTOR sd{};
        ACL acl{};
        SECURITY_ATTRIBUTES sa{sizeof sa, &sd, FALSE};
        if (!InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION) ||
            !InitializeAcl(&acl, sizeof acl, ACL_REVISION) ||
            !SetSecurityDescriptorDacl(&sd, TRUE, &acl, FALSE)) return false;
        auto testName = L"iUWPClipboard-" + std::to_wstring(GetCurrentProcessId()) +
                        L"-" + std::to_wstring(GetTickCount64());
        station = CreateWindowStationW(testName.c_str(), CWF_CREATE_ONLY, GENERIC_ALL, &sa);
        // Non-admins may only request a system-assigned station name.
        if (!station && GetLastError() == ERROR_ACCESS_DENIED)
            station = CreateWindowStationW(nullptr, CWF_CREATE_ONLY, GENERIC_ALL, &sa);
        if (!station) return false;
        auto name = objectName(station);
        if (name.empty() || name == previousName || !SetProcessWindowStation(station)) return false;
        auto deskName = testName + L"-Test";
        desktop = CreateDesktopW(deskName.c_str(), nullptr, nullptr, 0, GENERIC_ALL, nullptr);
        if (!desktop || !SetThreadDesktop(desktop)) return false;
        USEROBJECTFLAGS flags{};
        auto current = GetProcessWindowStation();
        if (objectName(current) != name || objectName(GetThreadDesktop(GetCurrentThreadId())) != deskName ||
            !GetUserObjectInformationW(current, UOI_FLAGS, &flags, sizeof flags, nullptr) ||
            (flags.dwFlags & WSF_VISIBLE)) return false;
        owner = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE,
                                nullptr, GetModuleHandleW(nullptr), nullptr);
        return owner != nullptr;
    }

    ~PrivateStation() {
        if (owner) DestroyWindow(owner);
        if (station) SetProcessWindowStation(inherited);
        if (desktop) {
            SetThreadDesktop(original);
            CloseDesktop(desktop);
        }
        if (station) CloseWindowStation(station);
    }
};

static int roundTrip(HWND owner) {
    CHECK(writeClipboard(owner, u"中\n\U0001f642\rB"));
    DWORD first = GetClipboardSequenceNumber();
    CHECK(first && readClipboard(owner, first) == u"中\n\U0001f642\nB");
    {
        clipboard::Win32 api;
        clipboard::Session session(api, owner);
        CHECK(session.current(first));
        auto handle = GetClipboardData(CF_UNICODETEXT);
        constexpr char16_t expected[] = u"中\r\n\U0001f642\r\nB";
        CHECK(handle && GlobalSize(handle) >= sizeof expected);
        clipboard::Lock locked(handle);
        CHECK(locked.data && !std::memcmp(locked.data, expected, sizeof expected));
    }
    CHECK(writeClipboard(owner, u"second", first));
    DWORD second = GetClipboardSequenceNumber();
    CHECK(second && second != first);
    CHECK(!readClipboard(owner, first));
    CHECK(!writeClipboard(owner, u"stale", first));
    CHECK(!writeClipboard(owner, u"bad\0text"sv));
    CHECK(!writeClipboard(owner, u"\xdc00"));
    CHECK(!writeClipboard(owner, u""));
    CHECK(!writeClipboard(owner, std::u16string(IUWP_CLIPBOARD_UNITS + 1, u'x')));
    CHECK(readClipboard(owner, second) == u"second");
    std::u16string lines(IUWP_CLIPBOARD_UNITS, u'\n');
    CHECK(writeClipboard(owner, lines) && readClipboard(owner) == lines);
    return 0;
}

int main() {
    if (int failure = conversion()) return failure;
    if (int failure = adapter()) return failure;
    std::puts("Clipboard conversion and in-memory Win32 adapter passed");
    PrivateStation isolated;
    if (!isolated.create()) {
        std::printf("SKIP Win32 clipboard: private window station unavailable (%lu)\n", GetLastError());
        return 0;
    }
    if (int failure = roundTrip(isolated.owner)) return failure;
    std::puts("Clipboard conversion and private window station round trip passed");
    return 0;
}
