// Included inside Process. Each child owns a separate translated address
// space. Only the parent scheduler edits the PID table or reaps a child.
struct Child {
    std::shared_ptr<std::atomic_bool> stop = std::make_shared<std::atomic_bool>(false);
    Mounts::Start start;
    std::future<int> running;
    std::optional<int> status;
    Mounts::Signing signing;

    ~Child() { stop->store(true); }
    bool resume() {
        if (!start) return true;
        try {
            running = std::async(std::launch::async, start);
            start = {};
            return true;
        } catch (const std::system_error&) {
            return false;
        }
    }
};
std::optional<Mounts> bootMounts;
std::optional<Mounts::Signing> signing;
std::map<uint32_t, Child> children;
std::map<size_t, Args> childWaits;
uint32_t nextPid = 2;

bool hasChild(uint32_t pid) const { return children.contains(pid); }
std::optional<int> childStatus(uint32_t pid) {
    auto it = children.find(pid);
    if (it == children.end()) return {};
    auto& child = it->second;
    if (!child.status && child.running.valid() &&
        child.running.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        try {
            child.status = (child.running.get() & 255) << 8;
        } catch (const std::exception& e) {
            if (ports.trace) std::fprintf(stderr, "child %u stopped: %s\n", pid, e.what());
            child.status = 6; // SIGABRT for an abnormal guest stop
        }
    }
    return child.status;
}

Result signalChild(uint32_t pid, int signal) {
    using namespace idroid::darwin;
    if (!bootMounts) return {ENOSYS_, true};
    if (!hasChild(pid)) return {ESRCH_, true};
    if (!signal) return {0};
    if (signal != 19) return {ENOTSUP_, true}; // SIGCONT
    if (childStatus(pid)) return {ESRCH_, true};
    return children.at(pid).resume() ? Result{0} : Result{EAGAIN_, true};
}

std::optional<Result> reap(const Args& a) {
    using namespace idroid::darwin;
    if (children.empty()) return Result{ECHILD_, true};
    if (a[3] || (a[2] & ~1ull)) return Result{ENOTSUP_, true};
    auto requested = int32_t(a[0]);
    bool found = false;
    for (auto& [pid, child] : children) {
        if (requested > 0 && pid != uint32_t(requested)) continue;
        if (requested < -1 && uint32_t(-int64_t(requested)) != groupId) continue;
        found = true;
        if (auto status = childStatus(pid)) {
            if (a[1] && !copyOut(a[1], &*status, sizeof(int))) return Result{EFAULT_, true};
            auto result = Result{pid};
            work.childExited(pid, *status);
            children.erase(pid);
            return result;
        }
    }
    if (!found) return Result{ECHILD_, true};
    if (a[2] & 1) return Result{0}; // WNOHANG
    return {};
}

// Darwin's user64 spawn descriptor contains size/address pairs. Decode
// only supported actions and reject unmodelled transfers before loading.
Result spawnAttributes(uint64_t address, Mounts& child, bool& suspended) {
    using namespace idroid::darwin;
    if (!address) return {0};
    struct Pair { uint64_t size, address; };
    std::array<Pair, 8> desc;
    if (!copyIn(address, desc.data(), sizeof desc)) return {EFAULT_, true};
    for (size_t i = 2; i < desc.size(); ++i)
        if (desc[i].size || desc[i].address) return {ENOTSUP_, true};
    if (desc[0].size) {
        struct Attributes { uint16_t flags, pad; uint32_t defaults, mask; } attr;
        if (desc[0].size < sizeof attr) return {EINVAL_, true};
        if (!copyIn(desc[0].address, &attr, sizeof attr)) return {EFAULT_, true};
        constexpr unsigned setDefault = 4, setMask = 8, startSuspended = 0x80, cloexecDefault = 0x4000;
        if (attr.flags & ~(setDefault | setMask | startSuspended | cloexecDefault)) return {ENOTSUP_, true};
        suspended = attr.flags & startSuspended;
        child.closeDefault = attr.flags & cloexecDefault;
        if (attr.flags & setMask) child.signalMask = attr.mask & ~((1u << 8) | (1u << 16));
    }
    auto [length, actions] = desc[1];
    if (!length) return {0};
    uint32_t header[2];
    if (length < sizeof header) return {EINVAL_, true};
    if (!copyIn(actions, header, sizeof header)) return {EFAULT_, true};
    constexpr size_t stride = 1040;
    if (header[1] > header[0] || header[1] > Files::descriptorLimit ||
        header[1] > (length - sizeof header) / stride) return {EINVAL_, true};
    for (size_t i = 0; i < header[1]; ++i) {
        auto action = actions + sizeof header + stride * i;
        uint32_t words[3];
        if (!copyIn(action, words, sizeof words)) return {EFAULT_, true};
        if (words[0] != 0) return {ENOTSUP_, true}; // PSFA_OPEN
        if (words[1] >= Files::descriptorLimit) return {EBADF_, true};
        std::string device;
        auto result = copyPath(action + 14, device);
        if (result.error) return result;
        if (device != "/dev/console" && device != "/dev/null") return {ENOTSUP_, true};
        if ((words[2] & O_ACCMODE_) == O_ACCMODE_ ||
            (words[2] & ~(O_ACCMODE_ | O_NOCTTY_ | O_NONBLOCK_))) return {ENOTSUP_, true};
        child.devices[words[1]] = {device, words[2]};
    }
    return {0};
}

Result spawnChild(const Args& a) {
    using namespace idroid::darwin;
    if (!bootMounts || !bootMounts->prepareChild) return {ENOSYS_, true};
    if (children.size() >= Mounts::bootProcessLimit - 1 || nextPid > INT32_MAX) return {EAGAIN_, true};
    if (a[0] && !accessible(a[0], 4, 2)) return {EFAULT_, true};
    Mounts child;
    child.sysroot = bootMounts->sysroot;
    child.trustCache = bootMounts->trustCache;
    child.timeoutMs = bootMounts->timeoutMs;
    child.instructionLimit = bootMounts->instructionLimit;
    child.network = network.mode;
    child.childPid = nextPid;
    child.sessionId = sessionId;
    child.groupId = groupId;
    child.signalMask = threads[current].signalMask;
    auto result = copyPath(a[1], child.executableName);
    if (result.error) return result;
    if (!child.executableName.starts_with('/')) return {ENOENT_, true};
    std::wstring host;
    if (auto err = Mounts::resolve(child.sysroot, std::string_view(child.executableName).substr(1), host))
        return {err, true};
    if (!std::filesystem::is_regular_file(host)) return {ENOENT_, true};
    bool suspended = false;
    result = spawnAttributes(a[2], child, suspended);
    if (result.error) return result;
    size_t remaining = 256 * 1024;
    auto strings = [&](uint64_t base, std::vector<std::string>& values) -> Result {
        if (!base) return {0};
        for (;;) {
            uint64_t ptr;
            if (!copyIn(base, &ptr, sizeof ptr)) return {EFAULT_, true};
            if (!ptr) return {0};
            auto& value = values.emplace_back();
            auto error = copyPath(ptr, value, false);
            if (error.error) return error;
            auto size = value.size() + 1 + sizeof ptr;
            if (size > remaining) return {7, true}; // E2BIG
            remaining -= size;
            base += sizeof ptr;
        }
    };
    std::vector<std::string> args;
    result = strings(a[3], args);
    if (result.error) return result;
    if (args.empty()) return {EINVAL_, true};
    result = strings(a[4], child.environment);
    if (result.error) return result;

    auto& slot = children[nextPid];
    child.cancelled = [stop=slot.stop] { return stop->load(); };
    try {
        slot.start = bootMounts->prepareChild(std::move(child), std::move(args), slot.signing);
    } catch (const std::exception& e) {
        if (ports.trace) std::fprintf(stderr, " child load failed: %s", e.what());
        children.erase(nextPid);
        return {8, true}; // ENOEXEC
    }
    if (!suspended && !slot.resume()) {
        children.erase(nextPid);
        return {EAGAIN_, true};
    }
    if (a[0]) copyOut(a[0], &nextPid, sizeof nextPid);
    if (ports.trace) std::fprintf(stderr, " pid=%u suspended=%d", nextPid, suspended);
    ++nextPid;
    return {0};
}
