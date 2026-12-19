#pragma once
#include "display.hpp"
#include "types.hpp"
#include "trust_client.hpp"
#include "kernel/darwin.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace iuwp {
struct BootstrapEndpoint;
struct NotificationEndpoint;
struct SharedEntry;
namespace codesign { class BootTrust; }
namespace system_process { class Table; }

// Boot children pass only synthetic descriptors. This table never grants a host handle.
struct BootDescriptor {
    uint32_t fd, flags, console;
    static constexpr uint32_t allowedFlags = idroid::darwin::O_ACCMODE_ | idroid::darwin::O_NONBLOCK_ |
                                             idroid::darwin::O_APPEND_ | idroid::darwin::O_CLOFORK_;
};
inline constexpr size_t maxBootDescriptors = 64;

struct Mounts {
    struct Membership {
        std::array<uint64_t, 2> ids{};
        std::array<uint32_t, 2> roles{};
        int32_t jetsamPriority = -1;
        uint32_t memoryLimitMB = 0, threadLimit = 0, role = 0;
        uint32_t crashCount = 0, throttleSeconds = 0;
        uint32_t portSoftLimit = 0, portHardLimit = 0;
    };
    Membership membership{};
    struct Credentials {
        uint32_t uid = 0, gid = 0, groupCount = 1;
        std::array<uint32_t, 16> groups{};

        bool valid() const {
            if (uid > INT32_MAX || gid > INT32_MAX || !groupCount || groupCount > groups.size() ||
                groups.front() != gid) return false;
            if (!uid) return !gid && groupCount == 1;
            return std::ranges::all_of(std::span(groups).first(groupCount), [](uint32_t group) {
                return group && group <= INT32_MAX;
            });
        }
    } credentials{};
    bool registeredBootstrap = false, nanoAllocator = false, foregroundApplication = false;
    bool init = false;
    uint32_t systemPid = 0, systemParent = 0, systemAuditVersion = 0;
    uint32_t parentVersion = 0;
    uint64_t processUniqueId = 0, parentUniqueId = 0;
    uint32_t systemGroup = 0, systemSession = 0, systemSignalMask = 0;
    uint32_t systemPortHardLimit = 0;
    // Private worker state. Only the host maps it into the process.
    uint32_t* systemDirtyStatus = nullptr;
    using Login = std::array<char, 256>;
    Login systemLogin{};
    std::vector<BootDescriptor> systemFiles;
    struct Exec {
        std::string path;
        std::vector<std::string> args, env;
        std::vector<BootDescriptor> files;
        uint32_t signalMask, group, session;
        Login login;
        bool keepBootstrap = false, registeredBootstrap = false, keepRegisteredMemory = false;
        Membership membership{};
        Credentials credentials{};
        bool systemService = false;
        uint32_t bootstrap = 0, registered = 0;
    };
    std::function<Result(Exec)> replaceImage;
    struct ExecutionBudget {
        std::chrono::steady_clock::time_point deadline{};
        uint64_t remaining = 0;
    };
    std::shared_ptr<ExecutionBudget> execBudget;
    std::shared_ptr<system_process::Table> systemChildren;
    uint32_t bootProcessLimit = 0;
    std::shared_ptr<BootstrapEndpoint> systemBootstrap;
    // An explicitly authorized application can inherit one notification service.
    std::shared_ptr<NotificationEndpoint> notificationService;
    std::shared_ptr<SharedEntry> registeredMemory;
    struct Signing {
        static constexpr size_t maxDerEntitlements = 64 * 1024;

        uint32_t flags = 0;
        std::string identifier;
        bool panicCrashEntitled = false;
        bool verifiedInitParent = false;
        bool systemServiceLauncher = false;
        uint32_t derEntitlementsError = idroid::darwin::EINVAL_;
        bool serviceProxy = false;
        bool lowSpaceWritesEntitled = false;
        std::vector<uint8_t> derEntitlements{};
    };
    Signing signing;
    std::shared_ptr<const codesign::BootTrust> bootTrust;
    trust::Client systemTrust;
    trust::Channel* trustServer = nullptr;
    std::filesystem::path home;
    std::filesystem::path systemData;
    std::filesystem::path bundle;
    std::filesystem::path sysroot;
    std::filesystem::path runtime;
    std::vector<std::string_view> runtimeLibraries;
    bool localInfo = false;
    bool localPasteboard = false, isolatedPasteboard = false;
    std::filesystem::path executable, interpreter;
    std::filesystem::path cache;
    std::string cacheName, executableName, bundleIdentifier;
    std::map<std::string, std::string> spawnHelpers;
    bool applicationChild = false;
    Display display;
    Present present;
    SceneVisibility* visibility = nullptr;
    PollPointer pollPointer;
    PollInput pollInput;
    std::function<bool(bool wheelOnly)> inputWaiting;
    PickDocument pickDocument;
    std::vector<std::string> environment;
    std::function<bool()> cancelled;
    bool interactive = false;
    NetworkMode network = NetworkMode::off;
    uint64_t instructionLimit = 0;
    uint32_t timeoutMs = 0;

    bool systemMode() const { return !applicationChild && (init || systemPid); }

    static uint32_t resolve(const std::filesystem::path& base, std::string_view path, std::wstring& host) {
        using namespace idroid::darwin;
        if (base.empty() || path.empty()) return ENOENT_;
        host = L"\\\\?\\" + base.native();
        while (true) {
            auto sep = path.find('/');
            auto part = path.substr(0, sep);
            if (part.empty() || part.back() == '.' || part.back() == ' ' ||
                part.find_first_of("\\:*?\"<>|") != std::string_view::npos) return EACCES_;
            wchar_t component[256];
            int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, part.data(), int(part.size()),
                                        component, 255);
            if (!n) return EINVAL_;
            host += L'\\';
            host.append(component, n);
            auto attrs = GetFileAttributesW(host.c_str());
            if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_REPARSE_POINT))
                return ELOOP_;
            if (sep == path.npos) break;
            path.remove_prefix(sep + 1);
        }
        return 0;
    }
    static constexpr std::string_view app = "/App/";
    static constexpr std::string_view data = "/Data/";
    static constexpr std::string_view systemDataRoot = "/private/var";
    static constexpr std::string_view runtimeRoot = "/Runtime/";
    static constexpr std::string_view uiLibrary = "iUWPUIKit.dylib";
    static constexpr std::string_view pasteboardLibrary = "iUWPPasteboard.dylib";
    static constexpr std::string_view localPlist = "Application.plist";
};
}
