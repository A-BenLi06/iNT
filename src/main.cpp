#include "trust.hpp"
#include "link.hpp"
#include "cache.hpp"
#include "files.hpp"
#include "sysroot.hpp"
#include "pointer.hpp"
#include "desktop.hpp"
#include "document.hpp"
#include "codesign.hpp"
#include "system_process.hpp"
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <memory>
#include <optional>
#include <set>
#include <thread>
#include <string>
#include <vector>
#include <utility>
#include <cwchar>
#include <cerrno>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#ifndef IUWP_NATIVE_BACKEND
#include "trust_process.hpp"
#endif
#endif

namespace iuwp {
int run(const Image&, Bytes, std::span<const std::string>, const Mounts&);

static int runSystemProcess(Mounts& paths, bool trace, std::span<const std::string> args,
                            const inbox::Entry* pinned = nullptr,
                            system_process::IdentityUpdates* identities = nullptr) {
    auto resolved = system_process::executable(paths.sysroot, paths.executableName, paths.executable);
    if (resolved.error) throw std::runtime_error("invalid system executable " + paths.executableName);
    inbox::Entry program;
    if (!pinned && !openMountedImage(paths.executable, program))
        throw std::runtime_error("cannot load system executable " + paths.executableName);
    auto file = readMountedImage(pinned ? *pinned : program);
    auto image = parse(file, LoadMode::dynamic);
    image.trace = trace;
    if (paths.init) {
        paths.bootTrust = codesign::BootTrust::open(paths.sysroot);
        paths.systemAuditVersion = system_process::Table::initAuditVersion;
    }
    if (paths.init || paths.systemPid) {
        auto checked = codesign::bootSigning(image, file, paths.bootTrust.get());
        paths.signing = std::move(checked.identity);
        if (paths.init) {
            if (image.hasCodeSignature && !(paths.signing.flags & codesign::bootStatusSigned))
                throw std::runtime_error("invalid system init signature");
            if (checked.embedded != codesign::EmbeddedLaunchPolicy::none &&
                checked.embedded != codesign::EmbeddedLaunchPolicy::kernelParent)
                throw std::runtime_error("unsupported system init launch constraint");
            if (checked.embedded == codesign::EmbeddedLaunchPolicy::kernelParent) {
                if (!(paths.signing.flags & codesign::bootStatusPlatform))
                    throw std::runtime_error("system init parent constraint requires a trusted image");
                // Only the host's initial execution of this fixed image models
                // a kernel parent. A guest-provided PID never establishes it.
                paths.signing.verifiedInitParent = true;
                paths.signing.systemServiceLauncher =
                    checked.matchesSystemCategory(2) && paths.bootTrust->matchesSystemLaunchProfile();
                if (trace) std::fprintf(stderr, "system-init=verified kernel-parent\n");
            }
        }
    }
    prepareSystem(image, file, paths);
    if (!paths.systemPid) return run(image, file, args, paths);
    // Prepare the next address space before stopping the old engine. The
    // Windows worker, job membership and guest process identity survive exec.
    struct Replacement {
        Mounts::Exec request;
        Image image;
        std::vector<uint8_t> bytes;
        Mounts mounts;
    };
    std::optional<Replacement> pending;
    paths.execBudget = std::make_shared<Mounts::ExecutionBudget>();
    auto replace = [&](Mounts::Exec request) -> Result {
        using namespace idroid::darwin;
        Replacement next{};
        auto& target = next.mounts;
        target = paths;
        target.replaceImage = {};
        target.nanoAllocator = false;
        if (!request.keepBootstrap) target.systemBootstrap.reset();
        target.registeredBootstrap = request.registeredBootstrap;
        if (!request.keepRegisteredMemory) target.registeredMemory.reset();
        target.executableName = request.path;
        auto resolved = system_process::executable(paths.sysroot, request.path, target.executable);
        if (resolved.error) return resolved;
        inbox::Entry input;
        if (!openMountedImage(target.executable, input)) return {ENOENT_, true};
        try {
            next.bytes = readMountedImage(input);
            next.image = parse(next.bytes, LoadMode::dynamic);
            next.image.trace = trace;
            auto checked = codesign::bootSigning(next.image, next.bytes, paths.bootTrust.get());
            target.signing = std::move(checked.identity);
            if (next.image.hasCodeSignature && !(target.signing.flags & codesign::bootStatusSigned))
                return {8, true};
            if (checked.embedded != codesign::EmbeddedLaunchPolicy::none) return {ENOTSUP_, true};
            if (paths.signing.flags & codesign::bootStatusPlatform) {
                if (!(target.signing.flags & codesign::bootStatusPlatform)) return {EACCES_, true};
            }
            // Category 2 is qualified by the same firmware policy as launch type 1.
            // A differently sourced cache can identify platform code without
            // establishing what its constraint categories require at exec.
            if (checked.hasImplicitConstraint() && (!checked.matchesSystemCategory(2) ||
                !paths.bootTrust || !paths.bootTrust->matchesSystemLaunchProfile()))
                return {ENOTSUP_, true};
            target.interpreter.clear();
            prepareSystem(next.image, next.bytes, target);
        } catch (const std::runtime_error&) {
            return {8, true};
        }
        target.environment = std::move(request.env);
        target.systemFiles = std::move(request.files);
        target.systemSignalMask = request.signalMask;
        target.systemGroup = request.group;
        target.systemSession = request.session;
        target.systemLogin = request.login;
        target.systemAuditVersion = paths.systemChildren->allocateAuditVersion();
        if (!target.systemAuditVersion) return {EAGAIN_, true};
        next.request = std::move(request);
        pending.emplace(std::move(next));
        return {0};
    };
    std::vector<std::string> replacementArgs;
    for (;;) {
        paths.replaceImage = replace;
        int result = run(image, file, args, paths);
        paths.replaceImage = {};
        if (!pending) return result;
        paths = std::move(pending->mounts);
        file = std::move(pending->bytes);
        image = std::move(pending->image);
        replacementArgs = std::move(pending->request.args);
        args = replacementArgs;
        pending.reset();
        if (paths.systemBootstrap && !SessionIpc::bootExec(*paths.systemBootstrap, paths.systemAuditVersion))
            throw std::runtime_error("cannot advance inherited bootstrap audit version");
        if (identities) identities->publish(paths.signing, paths.systemAuditVersion);
    }
}

static int runSystemProcess(Mounts& paths, bool trace) {
    return runSystemProcess(paths, trace, {&paths.executableName, 1});
}

static bool overlap(const fs::path& first, const fs::path& second) {
    auto contains = [](const fs::path& root, fs::path item) {
        for (;;) {
            if (fs::equivalent(root, item)) return true;
            if (item == item.root_path()) return false;
            item = item.parent_path();
        }
    };
    return contains(first, second) || contains(second, first);
}

static void mountSystemData(Mounts& paths, const wchar_t* directory) {
    paths.systemData = fs::canonical(directory);
    if (!fs::is_directory(paths.systemData) || overlap(paths.systemData, paths.sysroot))
        throw std::runtime_error("system data must be a directory that does not overlap the system root");
}

static int runApplicationChild(Mounts& paths, bool trace, std::span<const std::string> args,
                               const inbox::Entry& program) {
    auto resolved = system_process::applicationExecutable(paths.bundle, paths.executableName, paths.executable);
    if (resolved.error) throw std::runtime_error("invalid installed helper path");
    auto file = readMountedImage(program);
    auto mode = paths.sysroot.empty() ? LoadMode::embedded : LoadMode::dynamic;
    auto image = parse(file, mode);
    image.trace = trace;
    paths.signing = codesign::bootSigning(image, file).identity;
    prepareSystem(image, file, paths);
    if (!image.viaDyld) BundleLinker{}.resolve(paths.executable, image, file);
    return run(image, file, args, paths);
}

static int runSystemChild(int argc, wchar_t** argv) {
    using namespace system_process;
    if (argc != 6 && argc != 7) return 125;
    try {
        auto length = std::stoul(argv[3]);
        if (length <= sizeof(Startup) || length > maxStartup) return 125;
        Handle data(reinterpret_cast<HANDLE>(std::stoull(argv[2])));
        View view(MapViewOfFile(data.get(), FILE_MAP_READ, 0, 0, length));
        if (!view) return 125;
        Startup state;
        std::memcpy(&state, view.get(), sizeof state);
        auto fileBytes = size_t(state.descriptorCount) * sizeof(BootDescriptor);
        if (state.applicationChild > 1 || state.pid < 2 || state.pid > INT32_MAX ||
            state.arguments > maxStrings || state.environment > maxStrings ||
            state.descriptorCount > maxBootDescriptors || state.textBytes > maxText || !state.executable ||
            bool(state.trustMapping) != bool(state.trustBytes) || !state.credentials.valid() ||
            state.login.back() || state.posixCredentials > 1 || state.foregroundApplication > 1 ||
            (state.posixCredentials && !state.credentials.uid) ||
            ((state.posixCredentials || state.foregroundApplication || state.portHardLimit) &&
             (state.applicationChild || state.parent != 1 || !state.trustMapping)) ||
            length != sizeof state + fileBytes + state.textBytes) return 125;
        if (state.applicationChild) {
            if (state.parent <= 1 || state.trustMapping || state.bootstrapName || state.pidMapping ||
                state.identityMapping || state.credentials.uid || state.auditVersion ||
                state.networkMode > uint32_t(NetworkMode::client)) return 125;
        } else if (!state.parent || state.parent >= state.pid || state.networkMode ||
                   !state.pidMapping || !state.identityMapping ||
                   state.auditVersion <= Table::initAuditVersion || state.auditVersion > INT32_MAX) return 125;
        inbox::Entry program;
        program.handle = reinterpret_cast<HANDLE>(state.executable);
        if (GetFileType(program.handle) != FILE_TYPE_DISK ||
            !SetFilePointerEx(program.handle, LARGE_INTEGER{}, nullptr, FILE_BEGIN)) return 125;
        auto payload = static_cast<const char*>(view.get()) + sizeof state;
        auto input = std::string_view(payload + fileBytes, state.textBytes);
        auto next = [&] {
            auto boundary = input.find(char{});
            if (boundary == input.npos) throw std::runtime_error("invalid system child startup data");
            std::string value(input.substr(0, boundary));
            input.remove_prefix(boundary + 1);
            return value;
        };
        Mounts paths;
        if (state.entryMapping || state.entryLength || state.entryProtection) {
            if (state.applicationChild || !state.entryMapping) return 125;
            paths.registeredMemory = SharedEntry::map(IpcHandle(reinterpret_cast<HANDLE>(state.entryMapping)),
                                                      state.entryLength, state.entryProtection);
            if (!paths.registeredMemory) return 125;
        }
        View identityView;
        if (!state.applicationChild) {
            BOOL inJob = FALSE;
            if (!IsProcessInJob(GetCurrentProcess(), nullptr, &inJob) || !inJob) return 125;
            paths.systemChildren = std::make_shared<Table>(Handle(reinterpret_cast<HANDLE>(state.pidMapping)));
            Handle identity(reinterpret_cast<HANDLE>(state.identityMapping));
            identityView.reset(MapViewOfFile(identity.get(), FILE_MAP_WRITE, 0, 0, sizeof(IdentityUpdates)));
            if (!identityView) return 125;
        }
        if (*argv[4]) paths.sysroot = fs::canonical(argv[4]);
        if (argc == 7) {
            if (state.applicationChild || paths.sysroot.empty()) return 125;
            mountSystemData(paths, argv[6]);
        }
        paths.executableName = next();
        if (state.applicationChild) {
            auto path = [&] {
                auto value = next();
                return fs::path(std::u8string_view(reinterpret_cast<const char8_t*>(value.data()), value.size()));
            };
            paths.applicationChild = true;
            paths.home = path();
            paths.bundle = path();
            paths.bundleIdentifier = next();
            if (!paths.home.is_absolute() || !paths.bundle.is_absolute() || paths.home.filename() != L"data" ||
                paths.home.parent_path() != paths.bundle.parent_path() || paths.bundleIdentifier.empty()) return 125;
            paths.network = NetworkMode(state.networkMode);
        } else if (paths.sysroot.empty()) return 125;
        paths.systemPid = state.pid;
        paths.systemParent = state.parent;
        paths.systemAuditVersion = state.auditVersion;
        paths.systemGroup = state.group;
        paths.systemSession = state.session;
        paths.systemSignalMask = state.signalMask;
        paths.membership = state.membership;
        paths.credentials = state.credentials;
        paths.systemLogin = state.login;
        paths.registeredBootstrap = state.registeredBootstrap;
        paths.nanoAllocator = state.nanoAllocator;
        paths.foregroundApplication = state.foregroundApplication != 0;
        paths.systemPortHardLimit = state.portHardLimit;
        if (state.trustMapping)
            paths.bootTrust = codesign::BootTrust::adopt(reinterpret_cast<HANDLE>(state.trustMapping), state.trustBytes);
        paths.systemFiles.resize(state.descriptorCount);
        if (fileBytes) std::memcpy(paths.systemFiles.data(), payload, fileBytes);
        if (state.bootstrapName) {
            if (!state.bootstrapInput || !state.bootstrapOutput || state.bootstrapInput == state.bootstrapOutput)
                return 125;
            IpcHandle input(reinterpret_cast<HANDLE>(state.bootstrapInput));
            IpcHandle output(reinterpret_cast<HANDLE>(state.bootstrapOutput));
            if (GetFileType(input.get()) != FILE_TYPE_PIPE || GetFileType(output.get()) != FILE_TYPE_PIPE)
                return 125;
            paths.systemBootstrap = std::make_shared<BootstrapEndpoint>(
                BootstrapEndpoint{std::move(input), std::move(output), state.bootstrapName});
        } else if (state.bootstrapInput || state.bootstrapOutput) {
            return 125;
        }
        paths.timeoutMs = state.timeout;
        paths.instructionLimit = state.instructions;
        std::vector<std::string> arguments;
        for (uint32_t n = 0; n < state.arguments; ++n) arguments.push_back(next());
        for (uint32_t n = 0; n < state.environment; ++n) paths.environment.push_back(next());
        if (!input.empty()) return 125;
        view.reset();
        data.reset();
        bool trace = std::wstring_view(argv[5]) == L"1";
        auto identity = static_cast<IdentityUpdates*>(const_cast<void*>(identityView.get()));
        if (identity) paths.systemDirtyStatus = &identity->dirtyStatus;
        int status = paths.applicationChild ? runApplicationChild(paths, trace, arguments, program) :
            runSystemProcess(paths, trace, arguments, &program, identity);
        return status >= 0 && status <= 255 ? int(guestExitTag) | status : 0x100;
    } catch (const SignaledExit& error) {
        std::fprintf(stderr, "system child: %s\n", error.what());
        return error.status();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "system child: %s\n", error.what());
        return 0x100;
    }
}

#ifndef IUWP_NATIVE_BACKEND
static int runTrustDaemon(trust::Channel& txn, const wchar_t* root, bool trace) {
    if (!txn.receive()) return 125;
    Mounts daemon;
    daemon.trustServer = &txn;
    daemon.network = NetworkMode::off;
    daemon.sysroot = std::filesystem::canonical(root);
    daemon.executableName = "/usr/libexec/trustd";
    daemon.interactive = true;
    daemon.cancelled = [&] { return txn.closed(); };
    return runSystemProcess(daemon, trace);
}

static HANDLE trustHandle(const wchar_t* arg) {
    size_t digits = 0;
    auto handle = reinterpret_cast<HANDLE>(std::stoull(arg, &digits));
    return arg[digits] ? nullptr : handle;
}

static HANDLE inheritedTrustPipe(const wchar_t* arg) {
    auto handle = trustHandle(arg);
    if (!handle || GetFileType(handle) != FILE_TYPE_PIPE)
        throw std::runtime_error("invalid inherited trust pipe");
    return handle;
}

static int runSharedTrust(int argc, wchar_t** argv) {
    if (argc != 12) return 125;
    try {
        const auto processA = trustHandle(argv[4]), processB = trustHandle(argv[7]);
        const auto a = trust::MachRoute::SharedClient{inheritedTrustPipe(argv[2]), inheritedTrustPipe(argv[3]),
                                                    GetProcessId(processA)};
        const auto b = trust::MachRoute::SharedClient{inheritedTrustPipe(argv[5]), inheritedTrustPipe(argv[6]),
                                                    GetProcessId(processB)};
        const auto control = inheritedTrustPipe(argv[8]), report = inheritedTrustPipe(argv[9]);
        const std::set distinct{a.input, a.output, b.input, b.output, processA, processB, control, report};
        DWORD statusA = 0, statusB = 0;
        if (distinct.size() != 8 || a.pid <= 2 || b.pid <= 2 || a.pid == b.pid ||
            !GetExitCodeProcess(processA, &statusA) || statusA != STILL_ACTIVE ||
            !GetExitCodeProcess(processB, &statusB) || statusB != STILL_ACTIVE) return 125;
        // Keep the verified native identities pinned while the daemon can
        // still present their audit trailers to the original framework.
        IpcHandle callerA(processA), callerB(processB);
        const bool trace = std::wstring_view(argv[11]) == L"1";
        trust::MachRoute route(true, trace);
        if (!route.openShared(a, b, control, report)) return 125;
        trust::Channel channel;
        channel.shared = true;
        channel.exchange = [&](const auto& reply, auto& request) {
            const auto* outgoing = &reply;
            std::vector<uint8_t> denied;
            auto decoded = std::make_unique<trust::Request>();
            while (route.call(*outgoing, request, &channel.client)) {
                const auto type = ioswine::trust::trust_decode_request(request.data(), uint32_t(request.size()), decoded.get());
                ioswine::trust::detail::xw_value root;
                if (trust::sharedEvaluation(*decoded, type) && trust::bootstrap::dictionary(request, root) &&
                    trust::bootstrap::inlineValue(root)) return true;
                denied = trust::reply(trust::Verdict::unsupported, {});
                outgoing = &denied;
            }
            return false;
        };
        return runTrustDaemon(channel, argv[10], trace);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "shared trustd stopped: %s\n", error.what());
        return 125;
    }
}

static int runTrust(int argc, wchar_t** argv) {
    try {
        bool mach = argc == 8 && std::wstring_view(argv[7]) == L"--mach";
        if (!mach && argc != 7) return 125;
        bool trace = std::wstring_view(argv[6]) == L"1";
        trust::MachRoute route(true, trace);
        trust::Channel txn;
        txn.client = std::stoul(argv[2]);
        auto input = reinterpret_cast<HANDLE>(std::stoull(argv[3]));
        auto output = reinterpret_cast<HANDLE>(std::stoull(argv[4]));
        if (!txn.client || GetFileType(input) != FILE_TYPE_PIPE || GetFileType(output) != FILE_TYPE_PIPE)
            return 125;
        if (mach && (input == output || !route.open(input, output))) return 125;
        txn.exchange = [=, &route](const auto& reply, auto& request) {
            if (mach) return route.call(reply, request);
            return (reply.empty() || trust::sendBody(output, reply)) && trust::readBody(input, request);
        };
        return runTrustDaemon(txn, argv[5], trace);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "trustd stopped: %s\n", e.what());
        return 125;
    }
}

static void configureTrust(Mounts& paths, bool trace) {
    std::wstring program;
    if (paths.sysroot.empty()) return;
    if (Mounts::resolve(paths.sysroot, "usr/libexec/trustd", program))
        throw std::runtime_error("invalid trustd path in system directory");
    if (!std::filesystem::exists(program)) return;
    if (!std::filesystem::is_regular_file(program))
        throw std::runtime_error("expected a regular trustd executable");
    paths.systemTrust = [root=paths.sysroot, trace, helper=std::make_shared<trust::Worker>()]() -> trust::Channel& {
        return helper->start(root, trace);
    };
}
#endif
}

static std::string utf8(std::wstring_view arg) {
    std::string out(arg.size() * 4, 0);
    if (!arg.empty()) {
        auto n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, arg.data(), int(arg.size()),
                                    out.data(), int(out.size()), nullptr, nullptr);
        if (!n) throw std::runtime_error("invalid argument encoding");
        out.resize(n);
    }
    return out;
}

static void saveFrame(const std::filesystem::path& path, const iuwp::Frame& frame) {
    BITMAPFILEHEADER file{};
    BITMAPINFOHEADER info{};
    file.bfType = 0x4d42;
    file.bfOffBits = sizeof file + sizeof info;
    file.bfSize = file.bfOffBits + DWORD(frame.bgra.size());
    info.biSize = sizeof info;
    info.biWidth = LONG(frame.width);
    info.biHeight = -LONG(frame.height);
    info.biPlanes = 1;
    info.biBitCount = 32;
    info.biSizeImage = DWORD(frame.bgra.size());
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(&file), sizeof file);
    out.write(reinterpret_cast<const char*>(&info), sizeof info);
    out.write(reinterpret_cast<const char*>(frame.bgra.data()), frame.bgra.size());
    out.close();
    if (!out) throw std::runtime_error("cannot save display frame");
}

static uint32_t editingKey(std::wstring_view name) {
    if (name == L"select-all") return IUWP_KEY_SELECT_ALL;
    if (name == L"copy") return IUWP_KEY_COPY;
    if (name == L"cut") return IUWP_KEY_CUT;
    if (name == L"paste") return IUWP_KEY_PASTE;
    if (name == L"export-pasteboard") return IUWP_KEY_EXPORT_BOARD;
    if (name == L"import-pasteboard") return IUWP_KEY_IMPORT_BOARD;
    if (name == L"left") return IUWP_KEY_LEFT;
    if (name == L"right") return IUWP_KEY_RIGHT;
    if (name == L"home") return IUWP_KEY_HOME;
    if (name == L"end") return IUWP_KEY_END;
    if (name == L"shift-left") return IUWP_KEY_SELECT_LEFT;
    if (name == L"shift-right") return IUWP_KEY_SELECT_RIGHT;
    if (name == L"shift-home") return IUWP_KEY_SELECT_HOME;
    if (name == L"shift-end") return IUWP_KEY_SELECT_END;
    if (name == L"delete") return IUWP_KEY_FORWARD_DELETE;
    if (name == L"backspace") return IUWP_KEY_DELETE;
    if (name == L"enter") return IUWP_KEY_RETURN;
    if (name == L"escape") return IUWP_KEY_ESCAPE;
    return 0;
}

static int inspectSystem(const wchar_t* directory) {
    try {
        if (!std::filesystem::is_directory(directory))
            throw std::runtime_error("expected an extracted system directory");
        const auto root = std::filesystem::canonical(directory);
        const auto interpreter = iuwp::systemInterpreter(root, "/usr/lib/dyld");
        // Startup registers dyld by Windows file identity for the guest VFS.
        // For example, a mounted CDFS volume can be readable without FileIdInfo.
        iuwp::Files::identity(interpreter);
        const auto image = iuwp::readImage(interpreter);
        iuwp::parse(image, iuwp::LoadMode::linker, idroid::vm::kGuestLo);
        std::string guestPath;
        const auto cachePath = iuwp::systemCache(root, guestPath);
        iuwp::SharedCache cache(cachePath);
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 125;
    }
}

int wmain(int argc, wchar_t** argv) {
    if (argc == 3 && std::wstring_view(argv[1]) == L"--check-system") return inspectSystem(argv[2]);
#ifndef IUWP_NATIVE_BACKEND
    if (argc > 1 && std::wstring_view(argv[1]) == L"--trust-worker") return iuwp::runTrust(argc, argv);
    if (argc > 1 && std::wstring_view(argv[1]) == L"--trust-shared-worker") return iuwp::runSharedTrust(argc, argv);
#endif
    if (argc > 1 && std::wstring_view(argv[1]) == L"--system-child") {
        _setmode(_fileno(stdout), _O_BINARY);
        _setmode(_fileno(stderr), _O_BINARY);
        return iuwp::runSystemChild(argc, argv);
    }
    if (argc == 3 && std::wstring_view(argv[1]) == L"--activate-window") {
        try { return iuwp::activateDesktop(argv[2]) ? 0 : 1; }
        catch (const std::exception& e) { std::fprintf(stderr, "%s\n", e.what()); return 125; }
    }
    int first = 1;
#ifndef IUWP_NATIVE_BACKEND
    std::shared_ptr<iuwp::trust::Worker> scopedTrust;
    if (argc > 1 && std::wstring_view(argv[1]) == L"--trust-shared-client") {
        if (argc < 5) return 125;
        try {
            auto input = iuwp::inheritedTrustPipe(argv[2]);
            auto output = iuwp::inheritedTrustPipe(argv[3]);
            if (input == output) return 125;
            scopedTrust = std::make_shared<iuwp::trust::Worker>(input, output);
            first = 4;
        } catch (const std::exception& error) {
            std::fprintf(stderr, "%s\n", error.what());
            return 125;
        }
    }
#endif
    bool boot = false;
    std::map<std::string, std::string> spawnHelpers;
    bool trace = false, window = false, reuse = false, localPasteboard = false, closeAfterFrame = false;
    auto network = iuwp::NetworkMode::off;
    iuwp::Display display;
    std::string bundleIdentifier;
    const wchar_t* framePath = nullptr;
    std::vector<std::filesystem::path> pickedFiles;
    bool cancelPicker = false;
    std::vector<std::string> environment;
    const wchar_t* runtime = nullptr;
    struct FrameStep {
        iuwp::PointerPosition point{};
        uint32_t wait = 0;
        std::optional<iuwp::PointerPosition> destination{};
        uint32_t key = 0;
        std::u16string text{};
        size_t picker = 0;
    };
    std::vector<FrameStep> steps;
    size_t pickerSteps = 0;
    bool editing = false, transferBoard = false, isolatedPasteboard = false;
    uint64_t instructions = 0;
    uint32_t timeout = 0;
    const wchar_t *dyld = nullptr, *home = nullptr, *cache = nullptr, *sysroot = nullptr, *systemData = nullptr;
    while (first < argc) {
        auto arg = std::wstring_view(argv[first]);
        if (arg == L"--boot" && !boot) { boot = true; ++first; continue; }
        if (arg == L"--trace") { trace = true; ++first; continue; }
        if (arg == L"--isolated-pasteboard") { isolatedPasteboard = true; ++first; continue; }
        if (arg == L"--local-pasteboard") { localPasteboard = true; ++first; continue; }
        if (arg == L"--network") {
            auto mode = ++first < argc ? std::wstring_view(argv[first++]) : std::wstring_view{};
            if (mode == L"off") network = iuwp::NetworkMode::off;
            else if (mode == L"loopback") network = iuwp::NetworkMode::loopback;
            else if (mode == L"client") network = iuwp::NetworkMode::client;
            else {
                std::fprintf(stderr, "expected --network off|loopback|client\n");
                return 125;
            }
#ifdef IUWP_NATIVE_BACKEND
            if (network != iuwp::NetworkMode::off) {
                std::fprintf(stderr, "guest networking requires the translated runtime\n");
                return 125;
            }
#endif
            continue;
        }
        if (arg == L"--reuse-window") { reuse = true; ++first; continue; }
        if (arg == L"--window") { window = true; ++first; continue; }
        if (arg == L"--close-after-frame") { closeAfterFrame = true; ++first; continue; }
        if (arg == L"--cancel-picker") { cancelPicker = true; ++first; continue; }
        if (arg == L"--pick-file") {
            if (first + 1 >= argc || !*argv[first + 1] || pickedFiles.size() >= IUWP_DOCUMENT_COUNT) {
                std::fprintf(stderr, "expected a nonempty --pick-file argument, up to %u files\n", IUWP_DOCUMENT_COUNT);
                return 2;
            }
            pickedFiles.emplace_back(argv[first + 1]);
            first += 2;
            continue;
        }
        if (arg == L"--guest-env" && first + 1 < argc) {
            std::string entry;
            try { entry = utf8(argv[first + 1]); }
            catch (const std::runtime_error& error) {
                std::fprintf(stderr, "iuwp: %s\n", error.what());
                return 2;
            }
            auto pos = entry.find('=');
            auto key = entry.substr(0, pos);
            if (!pos || pos == std::string::npos || key == "HOME" || key == "CFFIXED_USER_HOME" ||
                key == "TMPDIR" || key.starts_with("DYLD_") ||
                key == "FEATUREFLAGS_ENABLED" || key == "FEATUREFLAGS_DISABLED" || key == "IUWP_TRACE" ||
                key == "IUWP_INTERACTIVE" ||
                std::any_of(environment.begin(), environment.end(), [&](auto& e) { return e.starts_with(key + "="); })) {
                std::fprintf(stderr, "expected --guest-env NAME=VALUE with a unique, non-reserved name\n");
                return 2;
            }
            environment.push_back(std::move(entry));
            first += 2;
            continue;
        }
        if (arg == L"--uikit-runtime" && first + 1 < argc) {
            runtime = argv[first + 1];
            first += 2;
            continue;
        }
        if (arg == L"--tap" || arg == L"--swipe") {
            bool swipe = arg == L"--swipe";
            const wchar_t* input = first + 1 < argc ? argv[first + 1] : L"";
            auto coordinate = [&](float& value, wchar_t delimiter) {
                wchar_t* end = nullptr;
                value = std::wcstof(input, &end);
                if (end == input || *end != delimiter || !(value >= 0 && value < 1)) return false;
                input = end + (delimiter != 0);
                return true;
            };
            iuwp::PointerPosition from{}, to{};
            if (!coordinate(from.x, L',') || !coordinate(from.y, swipe ? L',' : 0) ||
                (swipe && (!coordinate(to.x, L',') || !coordinate(to.y, 0) ||
                           (from.x == to.x && from.y == to.y)))) {
                std::fprintf(stderr, "expected %s with image fractions in [0,1)\n",
                             swipe ? "--swipe X1,Y1,X2,Y2" : "--tap X,Y");
                return 125;
            }
            steps.push_back({from, 0, swipe ? std::optional{to} : std::nullopt});
            first += 2;
            continue;
        }
        if (arg == L"--wait-picker") {
            steps.push_back({.picker = ++pickerSteps});
            ++first;
            continue;
        }
        if (arg == L"--wait-frames") {
            auto input = first + 1 < argc ? argv[first + 1] : L"";
            wchar_t* end = nullptr;
            errno = 0;
            auto count = std::wcstoull(input, &end, 10);
            if (!count || errno || count > UINT32_MAX || *input < L'0' || *input > L'9' || *end) {
                std::fprintf(stderr, "expected --wait-frames N with a positive 32-bit frame count\n");
                return 125;
            }
            steps.push_back({{}, uint32_t(count)});
            first += 2;
            continue;
        }
        if (arg == L"--frame" && first + 1 < argc) {
            framePath = argv[first + 1];
            first += 2;
            continue;
        }
        if (arg == L"--type-text" && first + 1 < argc) {
            std::wstring_view value(argv[first + 1]);
            if (value.empty()) {
                std::fprintf(stderr, "expected nonempty --type-text argument\n");
                return 125;
            }
            editing = true;
            steps.push_back({.key = IUWP_KEY_TEXT, .text = std::u16string(value.begin(), value.end())});
            first += 2;
            continue;
        }
        if (arg == L"--key" && first + 1 < argc) {
            auto key = editingKey(argv[first + 1]);
            if (!key) {
                std::fprintf(stderr, "expected --key select-all, copy, cut, paste, export-pasteboard, import-pasteboard, backspace, delete, enter, escape, left, right, home, end, shift-left, shift-right, shift-home or shift-end\n");
                return 125;
            }
            editing = true;
            if (key == IUWP_KEY_EXPORT_BOARD || key == IUWP_KEY_IMPORT_BOARD) transferBoard = true;
            steps.push_back({.key = key});
            first += 2;
            continue;
        }
        if (arg == L"--spawn-helper" && first + 2 < argc) {
            auto path = utf8(argv[first + 1]), digest = utf8(argv[first + 2]);
            if (spawnHelpers.size() >= 16 || path.size() > 517 || !path.starts_with(iuwp::Mounts::app) ||
                digest.size() != 64 || digest.find_first_not_of("0123456789abcdef") != digest.npos ||
                !spawnHelpers.emplace(std::move(path), std::move(digest)).second) {
                std::fprintf(stderr, "invalid installed helper approval\n");
                return 125;
            }
            first += 3;
            continue;
        }
        if (arg == L"--bundle-id" && first + 1 < argc) {
            bundleIdentifier = utf8(argv[first + 1]);
            if (bundleIdentifier.empty() ||
                bundleIdentifier.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-")
                    != std::string::npos) {
                std::fprintf(stderr, "invalid bundle identifier\n");
                return 125;
            }
            first += 2;
            continue;
        }
        if (arg == L"--timeout-ms" || arg == L"--instruction-limit") {
#if defined(IUWP_NATIVE_BACKEND)
            std::fprintf(stderr, "execution limits require the translated backend\n");
            return 125;
#else
            wchar_t* end = nullptr;
            auto input = first + 1 < argc ? argv[first + 1] : L"";
            errno = 0;
            auto value = std::wcstoull(input, &end, 10);
            if (!value || errno || *input < L'0' || *input > L'9' || *end ||
                (arg == L"--timeout-ms" && value > UINT32_MAX)) {
                std::fprintf(stderr, "invalid execution limit\n");
                return 125;
            }
            if (arg == L"--timeout-ms") timeout = uint32_t(value);
            else instructions = value;
            first += 2;
            continue;
#endif
        }
        if (arg == L"--display" && first + 1 < argc) {
            wchar_t* end = nullptr;
            display.width = std::wcstof(argv[first + 1], &end);
            display.height = *end == L'x' ? std::wcstof(end + 1, &end) : 0;
            display.scale = *end == L'@' ? std::wcstof(end + 1, &end) : 1;
            if (*end || !display.available()) {
                std::fprintf(stderr, "invalid display, expected WIDTHxHEIGHT[@SCALE]\n");
                return 125;
            }
            first += 2;
            continue;
        }
        if (arg == L"--system-data") {
            if (systemData || ++first == argc || !*argv[first]) return 125;
            systemData = argv[first++];
            continue;
        }
        if (arg != L"--dyld" && arg != L"--home" && arg != L"--cache" && arg != L"--sysroot") break;
        if (++first == argc) break;
        if (arg == L"--dyld") dyld = argv[first++];
        else if (arg == L"--home") home = argv[first++];
        else if (arg == L"--sysroot") sysroot = argv[first++];
        else cache = argv[first++];
    }
#ifndef IUWP_NATIVE_BACKEND
    if (scopedTrust && (!sysroot || !home || boot || dyld || cache || !spawnHelpers.empty())) {
        std::fprintf(stderr, "shared trust requires an application with a system and data mount\n");
        return 125;
    }
#endif
    if (systemData && !boot) {
        std::fprintf(stderr, "--system-data requires --boot\n");
        return 125;
    }
    if (boot && (!sysroot || !*sysroot || first != argc || dyld || cache || home || runtime || !spawnHelpers.empty() ||
                 !bundleIdentifier.empty() || window || reuse || display.available() || framePath ||
                 localPasteboard || !steps.empty() || !pickedFiles.empty() || cancelPicker || closeAfterFrame)) {
        std::fprintf(stderr, "usage: iuwp --boot --sysroot <dir> [--trace] [--timeout-ms N] [--instruction-limit N] [--network off|loopback|client] [--guest-env NAME=VALUE]...\n");
        return 125;
    }
    if (reuse && (!window || !home || bundleIdentifier.empty())) {
        std::fprintf(stderr, "--reuse-window requires --window, --home and --bundle-id\n");
        return 125;
    }
    if (window && (framePath || !steps.empty())) {
        std::fprintf(stderr, "--window cannot be used with --frame, --tap, --swipe, --wait-frames, --wait-picker, --key or --type-text\n");
        return 125;
    }
    if (closeAfterFrame && (!runtime || !framePath || !display.available())) {
        std::fprintf(stderr, "--close-after-frame requires --uikit-runtime, --display and --frame\n");
        return 125;
    }
    if (editing && (!runtime || !framePath)) {
        std::fprintf(stderr, "--type-text and --key require --uikit-runtime and --frame\n");
        return 125;
    }
    if (localPasteboard && isolatedPasteboard) {
        std::fprintf(stderr, "choose only one pasteboard mode\n");
        return 125;
    }
    if (transferBoard && !localPasteboard && !isolatedPasteboard) {
        std::fprintf(stderr, "pasteboard keys require --local-pasteboard or --isolated-pasteboard\n");
        return 125;
    }
    const bool requirePicker = !pickedFiles.empty() || cancelPicker;
    if (pickerSteps && !requirePicker) {
        std::fprintf(stderr, "--wait-picker requires --pick-file or --cancel-picker\n");
        return 2;
    }
    if (requirePicker && (!runtime || !framePath || (!pickedFiles.empty() && cancelPicker))) {
        std::fprintf(stderr, "use either --pick-file or --cancel-picker with --uikit-runtime and --frame\n");
        return 2;
    }
    if ((!boot && argc <= first) || (framePath && !display.available()) || (!steps.empty() && !framePath)) {
        std::fprintf(stderr, "usage: iuwp [--trace] [--local-pasteboard] [--network off|loopback|client] [--timeout-ms N] [--instruction-limit N] [--window [--reuse-window]] [--display WIDTHxHEIGHT[@SCALE] [--frame FILE.bmp [--close-after-frame] [--tap X,Y | --swipe X1,Y1,X2,Y2 | --wait-frames N | --wait-picker]... [--type-text TEXT] [--key ACTION]... [--pick-file FILE ... | --cancel-picker]]] [--guest-env NAME=VALUE]... [--bundle-id ID] [--sysroot <dir>] [--uikit-runtime <dir>] [--dyld <MH_DYLINKER>] [--cache <dyld_shared_cache>] [--home <dir>] <ARM64 Mach-O> [args...]\n");
        std::fprintf(stderr, "Use --isolated-pasteboard in place of --local-pasteboard for a private WSM service.\n");
        return 125;
    }
    try {
#ifdef _WIN32
        _setmode(_fileno(stdout), _O_BINARY);
        _setmode(_fileno(stderr), _O_BINARY);
#endif
        iuwp::Mounts paths;
        paths.localPasteboard = localPasteboard;
        paths.network = network;
        paths.display = display;
        paths.environment = std::move(environment);
        if (sysroot) paths.sysroot = std::filesystem::canonical(sysroot);
        if (boot) {
            paths.init = true;
            if (systemData) iuwp::mountSystemData(paths, systemData);
            paths.executableName = "/sbin/launchd";
            paths.instructionLimit = instructions;
            paths.timeoutMs = timeout;
            return iuwp::runSystemProcess(paths, trace);
        }
        for (auto& pickedFile : pickedFiles) {
            pickedFile = std::filesystem::absolute(pickedFile);
            if (!std::filesystem::is_regular_file(pickedFile))
                throw std::runtime_error("--pick-file requires an existing regular file");
            // The first frame is written before UIKit requests its import.
            // Compare file identity, including case variants and hard links.
            if (std::filesystem::exists(framePath) && std::filesystem::equivalent(pickedFile, framePath))
                throw std::runtime_error("--frame and --pick-file must refer to different files");
        }
        if (reuse && iuwp::activateDesktop(home)) return 0;
        std::filesystem::path executable;
        iuwp::system_process::Handle installation;
        if (home) executable = std::filesystem::absolute(argv[first]).lexically_normal();
        if (home && !bundleIdentifier.empty()) {
            auto data = std::filesystem::absolute(home).lexically_normal();
            if (data.filename() == L"data" && executable.parent_path().parent_path() == data.parent_path()) {
                // Keep the installed tree in place even if its Python launcher exits early.
                auto dir = CreateFileW(data.parent_path().c_str(), FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES,
                    FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                    FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
                if (dir == INVALID_HANDLE_VALUE) throw std::runtime_error("cannot open the installed app directory");
                installation.reset(dir);
                FILE_ATTRIBUTE_TAG_INFO info{};
                if (!GetFileInformationByHandleEx(dir, FileAttributeTagInfo, &info, sizeof info) ||
                    !(info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
                    (info.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
                    throw std::runtime_error("invalid installed app directory");
            }
        }
        if (!spawnHelpers.empty()) {
            if (!installation || dyld || cache)
                throw std::runtime_error("app helper approvals require an installed bundle and its standard loader");
            paths.spawnHelpers = std::move(spawnHelpers);
        }
        auto bytes = home ? iuwp::readMountedImage(executable) : iuwp::readImage(argv[first]);
        auto mode = (dyld || sysroot) ? iuwp::LoadMode::dynamic :
                    (home || cache) ? iuwp::LoadMode::embedded : iuwp::LoadMode::direct;
        auto image = iuwp::parse(bytes, mode);
        image.trace = trace;
        if (runtime) {
            if (!sysroot || !home || bundleIdentifier.empty() || (!window && !framePath && !localPasteboard))
                throw std::runtime_error("runtime requires an installed app, a sysroot and a window, frame or local pasteboard");
            paths.runtime = std::filesystem::absolute(runtime).lexically_normal();
            if (window || framePath) paths.runtimeLibraries.push_back(iuwp::Mounts::uiLibrary);
            if (localPasteboard) paths.runtimeLibraries.push_back(iuwp::Mounts::pasteboardLibrary);
            for (auto name : paths.runtimeLibraries) {
                auto library = iuwp::readMountedImage(paths.runtime / name);
                auto sig = iuwp::codesign::signature(library);
                if (!sig || !iuwp::signedRange(library, sig->dataoff, sig->datasize))
                    throw std::runtime_error("invalid UIKit runtime signature");
                if (idroid::macho::parse_header(library.data()).filetype != a64::MH_DYLIB)
                    throw std::runtime_error("expected a UIKit runtime dylib");
            }
            if (window || framePath) {
                std::wstring file;
                if (iuwp::Mounts::resolve(paths.runtime, iuwp::Mounts::localPlist, file))
                    throw std::runtime_error("invalid UIKit metadata path");
                paths.localInfo = std::filesystem::is_regular_file(file);
            }
        }
        // The isolated service also supports headless clients without UIKit.
        paths.isolatedPasteboard = isolatedPasteboard;
        bool done = false, closeTimedOut = false;
        iuwp::SceneVisibility scene;
        uint64_t closeDeadline = 0;
        size_t pickerReplies = 0;
        // A standalone guest may consume a single tap and exit without redrawing.
        const bool requireFinalFrame = runtime || steps.size() > 1 ||
            (!steps.empty() && (steps.front().wait || steps.front().destination));
        if (framePath) {
            auto queue = std::make_shared<iuwp::PointerQueue>();
            // Captures never touch the Windows clipboard. Preserve the private
            // clipboard across taps and waits within the same launch.
            auto local = std::make_shared<std::optional<std::u16string>>();
            paths.present = [framePath, queue, &steps, next = size_t{0}, local,
                             &done, requirePicker, &pickerReplies, closeAfterFrame,
                             &scene, &closeDeadline](iuwp::Frame frame) mutable {
                if (done && closeAfterFrame) return; // Preserve the requested foreground frame.
                frame.flatten();
                saveFrame(framePath, frame);
                if (!queue->empty()) return;
                if (next < steps.size()) {
                    // Leave input idle until the guest submits N more frames.
                    auto& step = steps[next];
                    // UIKit can delay presentation across many frames. Count
                    // each pick or cancellation once, including an early
                    // reply between the triggering tap and this frame.
                    if (step.picker) {
                        if (pickerReplies >= step.picker) ++next;
                        return;
                    }
                    if (step.wait) {
                        if (!--step.wait) ++next;
                        return;
                    }
                    if (step.key == IUWP_KEY_TEXT) {
                        ++next;
                        if (!queue->pushKey(step.key, step.text))
                            throw std::runtime_error("invalid or oversized --type-text argument");
                        return;
                    }
                    if (step.key) {
                        // Keep consecutive shortcuts in one queue so UIKit
                        // edits between keys without waiting for a screenshot.
                        do {
                            auto key = steps[next++].key;
                            iuwp::ClipboardAction action;
                            if (iuwp::writesClipboard(key))
                                action.copy = [local](std::u16string_view value) {
                                    local->emplace(value);
                                    return true;
                                };
                            if (iuwp::readsClipboard(key)) action.paste = [local] { return *local; };
                            if (!queue->pushKey(key, {}, std::move(action)))
                                throw std::runtime_error("too many --key events");
                        } while (next < steps.size() && steps[next].key && steps[next].key != IUWP_KEY_TEXT);
                        return;
                    }
                    ++next;
                    if (step.destination) {
                        if (!queue->swipe(step.point, *step.destination))
                            throw std::runtime_error("cannot enqueue swipe");
                        return;
                    }
                    queue->push(IUWP_POINTER_DOWN, 1, step.point);
                    queue->push(IUWP_POINTER_UP, 1, step.point);
                } else if (!requirePicker || pickerReplies) {
                    done = true;
                    if (closeAfterFrame) {
                        closeDeadline = GetTickCount64() + iuwp::SceneVisibility::closeTimeoutMs;
                        scene.close();
                    }
                }
            };
            paths.pollPointer = [queue] { return queue->poll(); };
            paths.pollInput = [queue] { return queue->pollInput(); };
            // Opt-in captures use the same FrontBoard transition as WM_CLOSE.
            // A timeout cannot stand in for a successful scripted shutdown.
            if (closeAfterFrame) {
                paths.visibility = &scene;
                paths.cancelled = [&] {
                    if (done && GetTickCount64() >= closeDeadline) closeTimedOut = true;
                    return closeTimedOut;
                };
            } else if (runtime) paths.cancelled = [&done] { return done; };
        }
        paths.bundleIdentifier = bundleIdentifier;
        // A UIKit capture covers framework startup and a main loop iteration.
        // Window sessions still run until close unless explicitly limited.
        paths.instructionLimit = !instructions && runtime && framePath ? 600'000'000 : instructions;
        paths.timeoutMs = !timeout && runtime && framePath ? 180'000 : timeout;
        if (dyld) paths.interpreter = dyld;
        if (cache) {
            paths.cache = cache;
            paths.cacheName = "/" + utf8(paths.cache.filename().native());
        }
        iuwp::prepareSystem(image, bytes, paths);
        std::vector<std::string> args;
        for (auto i = first; i < argc; ++i) args.push_back(utf8(argv[i]));
        if (runtime && std::find(args.begin() + 1, args.end(), "-_UIRemoteKeyboardsEnabled") == args.end()) {
            // Standard NSArgumentDomain preference used by ioswine's qrun.
            args.insert(args.begin() + 1, {"-_UIRemoteKeyboardsEnabled", "NO"});
        }
        bool embedded = !image.viaDyld && (home || cache || !image.initSections.empty());
        if (!home && (embedded || image.viaDyld)) executable = std::filesystem::canonical(argv[first]);
        if (embedded)
            iuwp::BundleLinker{}.resolve(executable, image, bytes);
        if (home || image.viaDyld) {
            const auto& exe = executable;
            if (image.viaDyld) paths.executable = exe;
            if (home) {
                paths.home = std::filesystem::canonical(home);
                if (!std::filesystem::is_directory(paths.home))
                    throw std::runtime_error("expected an application data directory");
                paths.bundle = exe.parent_path();
            }
            paths.executableName = std::string(iuwp::Mounts::app) + utf8(exe.filename().native());
            args[0] = paths.executableName;
        }
        if (!paths.home.empty() && !paths.sysroot.empty()) {
            if (iuwp::overlap(paths.home, paths.sysroot))
                throw std::runtime_error("application home and system directory must not overlap");
        }
#ifndef IUWP_NATIVE_BACKEND
        if (scopedTrust) {
            if (!image.viaDyld || !image.cache) throw std::runtime_error("shared trust requires the guest system libraries");
            paths.scopedTrust = true;
            paths.systemTrust = [trace, worker=std::move(scopedTrust)]() -> iuwp::trust::Channel& {
                return worker->start({}, trace);
            };
        } else if (image.viaDyld && image.cache) iuwp::configureTrust(paths, trace);
#endif
        if (framePath && runtime) {
            // Repeated --pick-file arguments form one selection. Consume
            // it even on a refused mode, so later requests cannot reuse it.
            paths.pickDocument = [home = paths.home, files = std::move(pickedFiles), &pickerReplies]
                                 (std::optional<iuwp::PickFilter> filter) mutable -> std::vector<std::string> {
                ++pickerReplies;
                auto choice = std::exchange(files, {});
                if (!filter) return {};
                return iuwp::stageDocuments(home, choice, *filter);
            };
        }
        auto run = [&](const iuwp::Mounts& mounts) {
            return iuwp::run(image, bytes, args, mounts);
        };
        if (window) {
            auto name = std::filesystem::path(argv[first]).filename().wstring();
            return iuwp::runDesktop(L"iNT · " + name, std::move(paths), run, trace, reuse);
        }
        int status = run(paths);
        if (!status && requireFinalFrame && framePath && !done)
            throw std::runtime_error("application exited before the requested frame");
        if (!status && closeAfterFrame && (closeTimedOut || !scene.terminateInBackground()))
            throw std::runtime_error("UIKit did not finish closing after capture");
        return status;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "iuwp: %s\n", e.what());
        return 125;
    }
}
