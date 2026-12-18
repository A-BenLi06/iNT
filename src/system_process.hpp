// A boot session creates only translated ARM64 children from its mounted root.
#pragma once
#include "link.hpp"
#include <chrono>
#include <type_traits>

namespace iuwp::system_process {
struct CloseHandleOnExit {
    void operator()(HANDLE handle) const { CloseHandle(handle); }
};
using Handle = std::unique_ptr<void, CloseHandleOnExit>;
struct UnmapOnExit {
    void operator()(const void* view) const { UnmapViewOfFile(view); }
};
using View = std::unique_ptr<const void, UnmapOnExit>;

struct Startup {
    uint32_t parent, group, session;
    uint32_t arguments, environment, textBytes, timeout;
    uint64_t instructions;
};
inline constexpr size_t maxText = 128 * 1024, maxStrings = 1024;

inline Result executable(const std::filesystem::path& root, std::string_view guest,
                         std::filesystem::path& target) {
    using namespace idroid::darwin;
    if (guest.empty() || guest.front() != '/') return {EINVAL_, true};
    std::wstring extended;
    if (auto error = Mounts::resolve(root, guest.substr(1), extended)) return {error, true};
    auto relative = guest.substr(1);
    auto utf8 = std::u8string_view(reinterpret_cast<const char8_t*>(relative.data()), relative.size());
    target = root / std::filesystem::path(utf8);
    return {0};
}

inline Handle duplicate(HANDLE original) {
    HANDLE copy = nullptr;
    if (!original || original == INVALID_HANDLE_VALUE ||
        !DuplicateHandle(GetCurrentProcess(), original, GetCurrentProcess(), &copy, 0,
                         TRUE, DUPLICATE_SAME_ACCESS)) return {};
    return Handle(copy);
}

struct Child {
    uint32_t pid, group;
    Handle process;
};

class Table {
    Handle job;
    std::vector<Child> children;

public:
    Table() {
        job.reset(CreateJobObjectW(nullptr, nullptr));
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION config{};
        config.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!job || !SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation,
                                             &config, sizeof config))
            throw std::runtime_error("cannot create system process job");
        children.reserve(MAXIMUM_WAIT_OBJECTS);
    }

    bool full() const { return children.size() == MAXIMUM_WAIT_OBJECTS; }
    void idleUntil(std::chrono::steady_clock::time_point when) const {
        using namespace std::chrono;
        std::array<HANDLE, MAXIMUM_WAIT_OBJECTS> handles;
        DWORD count = 0;
        for (auto& child : children)
            if (WaitForSingleObject(child.process.get(), 0) == WAIT_TIMEOUT)
                handles[count++] = child.process.get();
        if (!count) return;
        auto remaining = ceil<milliseconds>(when - steady_clock::now()).count();
        if (remaining > 0) WaitForMultipleObjects(count, handles.data(), FALSE, DWORD(remaining));
    }

    template<class Write>
    std::optional<Result> wait(int32_t selector, uint32_t group, bool noHang, Write write) {
        using namespace idroid::darwin;
        bool found = false;
        for (auto it = children.begin(); it != children.end(); ++it) {
            bool match = selector > 0 ? it->pid == uint32_t(selector) : selector == -1 ||
                it->group == (selector == 0 ? group : uint32_t(-int64_t(selector)));
            if (!match) continue;
            found = true;
            auto state = WaitForSingleObject(it->process.get(), 0);
            if (state == WAIT_TIMEOUT) continue;
            DWORD code;
            if (state != WAIT_OBJECT_0 || !GetExitCodeProcess(it->process.get(), &code)) return Result{EIO_, true};
            uint32_t status = code <= 255 ? code << 8 : 9; // Host fault or cancellation terminates the guest.
            if (!write(status)) return Result{EFAULT_, true};
            auto pid = it->pid;
            children.erase(it);
            return Result{pid};
        }
        if (!found) return Result{ECHILD_, true};
        if (noHang) return Result{0};
        return std::nullopt;
    }

    Result create(const std::filesystem::path& root, std::string_view guest, Startup state,
                  const std::vector<std::string>& argv, const std::vector<std::string>& env, bool trace) {
        using namespace idroid::darwin;
        if (full()) return {EAGAIN_, true};
        std::filesystem::path target;
        if (auto resolved = executable(root, guest, target); resolved.error) return resolved;
        inbox::Entry program;
        if (!openMountedImage(target, program)) return {ENOENT_, true};
        try {
            auto file = readMountedImage(program);
            parse(file, LoadMode::dynamic);
        } catch (const std::runtime_error&) {
            return {8, true}; // Darwin ENOEXEC.
        }
        std::string strings(guest);
        strings.push_back(0);
        for (const auto* vector : {&argv, &env}) {
            for (const auto& value : *vector) {
                strings += value;
                strings.push_back(0);
            }
        }
        if (strings.size() > maxText) return {7, true}; // Darwin E2BIG.
        state.arguments = uint32_t(argv.size());
        state.environment = uint32_t(env.size());
        state.textBytes = uint32_t(strings.size());
        auto bytes = DWORD(sizeof state + strings.size());
        Handle memory(CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, bytes, nullptr));
        if (!memory) return {ENOMEM_, true};
        View view(MapViewOfFile(memory.get(), FILE_MAP_WRITE, 0, 0, bytes));
        if (!view) return {ENOMEM_, true};
        auto writable = const_cast<uint8_t*>(static_cast<const uint8_t*>(view.get()));
        std::memcpy(writable, &state, sizeof state);
        std::memcpy(writable + sizeof state, strings.data(), strings.size());
        HANDLE copy = nullptr;
        if (!DuplicateHandle(GetCurrentProcess(), memory.get(), GetCurrentProcess(), &copy,
                             FILE_MAP_READ, TRUE, 0)) return {EAGAIN_, true};
        Handle shared(copy);
        auto out = duplicate(GetStdHandle(STD_OUTPUT_HANDLE)), err = duplicate(GetStdHandle(STD_ERROR_HANDLE));
        std::vector<HANDLE> inherited{shared.get()};
        if (out) inherited.push_back(out.get());
        if (err) inherited.push_back(err.get());
        SIZE_T attrBytes = 0;
        InitializeProcThreadAttributeList(nullptr, 2, 0, &attrBytes);
        std::vector<uint8_t> storage(attrBytes);
        auto attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        if (!InitializeProcThreadAttributeList(attributes, 2, 0, &attrBytes)) return {EAGAIN_, true};
        std::unique_ptr<std::remove_pointer_t<LPPROC_THREAD_ATTRIBUTE_LIST>, decltype(&DeleteProcThreadAttributeList)>
            owned(attributes, DeleteProcThreadAttributeList);
        HANDLE owner = job.get();
        if (!UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited.data(),
                                       inherited.size() * sizeof(HANDLE), nullptr, nullptr) ||
            !UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, &owner,
                                       sizeof owner, nullptr, nullptr)) return {EAGAIN_, true};

        std::wstring host(32768, 0);
        auto length = GetModuleFileNameW(nullptr, host.data(), DWORD(host.size()));
        if (!length || length >= host.size()) return {EIO_, true};
        host.resize(length);
        auto command = L"iuwp --system-child " + std::to_wstring(uintptr_t(shared.get())) + L" " +
            std::to_wstring(bytes) + L" \"" + (root / L".").wstring() + (trace ? L"\" 1" : L"\" 0");
        wchar_t system[MAX_PATH]{};
        length = GetSystemWindowsDirectoryW(system, MAX_PATH);
        if (!length || length >= MAX_PATH) return {EIO_, true};
        std::wstring environment = L"SystemRoot=";
        environment += system;
        environment.push_back(0);

        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof startup;
        startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        startup.StartupInfo.hStdOutput = out.get();
        startup.StartupInfo.hStdError = err.get();
        startup.lpAttributeList = attributes;
        PROCESS_INFORMATION process{};
        if (!CreateProcessW(host.c_str(), command.data(), nullptr, nullptr, TRUE,
                            EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
                            environment.data(), system, &startup.StartupInfo, &process)) return {EAGAIN_, true};
        CloseHandle(process.hThread);
        children.push_back({uint32_t(process.dwProcessId), state.group, Handle(process.hProcess)});
        if (trace) std::fprintf(stderr, " child-pid=%lu", process.dwProcessId);
        return {process.dwProcessId};
    }
};
}
