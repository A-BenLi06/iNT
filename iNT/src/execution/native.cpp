#include "../runtime/backend.hpp"
#include "../darwin/process.hpp"
#include "windows_memory.hpp"
#include <exception>

namespace iuwp {
namespace {
// Windows and Darwin both reserve x18. The native test ABI only uses integer
// arguments in x0-x3. Run main on a private NT thread with a Windows stack.
struct Native {
    WindowsMemory memory;
    Process process;
    uint64_t entry;
    std::span<const uint64_t> initializers;
    size_t argc;
    const std::function<bool()>& cancelled;
    std::exception_ptr failure;
    static thread_local Native* current;

    Native(const Image& image, Bytes file, std::span<const std::string> args, const Mounts& paths)
        : memory(image), process(memory), entry(image.entry), initializers(image.initializers),
          argc(args.size()), cancelled(paths.cancelled) {
        process.load(image, file, args, paths);
    }

    static LONG CALLBACK onException(EXCEPTION_POINTERS* info) noexcept {
        auto self = current;
        auto& ctx = *info->ContextRecord;
        if (!self || info->ExceptionRecord->ExceptionCode != EXCEPTION_ILLEGAL_INSTRUCTION ||
            !self->memory.traps.contains(ctx.Pc)) return EXCEPTION_CONTINUE_SEARCH;
        try {
            if (self->cancelled && self->cancelled()) {
                ctx.X0 = 0;
                ctx.Pc = reinterpret_cast<uint64_t>(&ExitThread);
                return EXCEPTION_CONTINUE_EXECUTION;
            }
            Args args{};
            std::copy_n(ctx.X, args.size(), args.begin());
            self->memory.stackLow = ctx.Sp;
            auto result = self->process.syscall(int32_t(ctx.X16), args);
            if (!self->process.exited) {
                ctx.X0 = result.value;
                if (result.second) ctx.X1 = *result.second;
                constexpr DWORD carry = 1u << 29;
                ctx.Cpsr = (ctx.Cpsr & ~carry) | (result.error ? carry : 0);
                ctx.Pc += 4;
                return EXCEPTION_CONTINUE_EXECUTION;
            }
        } catch (...) {
            self->failure = std::current_exception();
        }
        // Resume outside the handler before terminating the guest thread.
        ctx.X0 = self->process.status;
        ctx.Pc = reinterpret_cast<uint64_t>(&ExitThread);
        return EXCEPTION_CONTINUE_EXECUTION;
    }

    static DWORD WINAPI start(void* data) {
        current = static_cast<Native*>(data);
        auto& n = *current;
        n.memory.stackHigh = reinterpret_cast<uint64_t>(__builtin_frame_address(0));
        using Init = void (*)(int, uint64_t, uint64_t, uint64_t);
        for (auto addr : n.initializers)
            reinterpret_cast<Init>(addr)(int(n.argc), n.process.argv, n.process.envp, n.process.apple);
        using Main = int (*)(int, uint64_t, uint64_t, uint64_t);
        auto main = reinterpret_cast<Main>(n.entry);
        int status = main(int(n.argc), n.process.argv, n.process.envp, n.process.apple);
        current = nullptr;
        return DWORD(status & 255);
    }
};
thread_local Native* Native::current = nullptr;
} // namespace

std::shared_ptr<PointerAuth> makeAuth(bool) {
    throw std::runtime_error("ARM64e PAC requires the translated backend");
}

int run(const Image& image, Bytes file, std::span<const std::string> args, const Mounts& paths) {
    if (image.arm64e || image.auth) throw std::runtime_error("native ARM64e unsupported");
    if (image.viaDyld || image.cache)
        throw std::runtime_error("dyld startup and shared caches require the translated backend");
    Native native(image, file, args, paths);
    auto handler = AddVectoredExceptionHandler(1, Native::onException);
    winCheck(handler != nullptr, "install Darwin trap handler");
    auto thread = CreateThread(nullptr, image.stack, Native::start, &native,
                               STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    if (!thread) {
        auto error = GetLastError();
        RemoveVectoredExceptionHandler(handler);
        throw std::system_error(int(error), std::system_category(), "create guest thread");
    }
    auto done = WaitForSingleObject(thread, INFINITE);
    DWORD status = 0;
    auto ok = GetExitCodeThread(thread, &status);
    CloseHandle(thread);
    RemoveVectoredExceptionHandler(handler);
    if (done != WAIT_OBJECT_0 || !ok) throw std::runtime_error("native thread failed");
    if (native.failure) std::rethrow_exception(native.failure);
    return int(status);
}
} // namespace iuwp
