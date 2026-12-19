#define IUWP_NATIVE_BACKEND 1
#include "darwin/process.hpp"
#include "execution/windows_memory.hpp"
#include <fstream>
#include <iterator>

using namespace iuwp;
static void require(bool value) {
    if (!value) throw std::runtime_error("native mapping test failed");
}

int main() {
    std::ifstream input("build/hello", std::ios::binary);
    std::vector<uint8_t> bytes(std::istreambuf_iterator<char>{input}, {});
    auto image = parse(bytes);
    for (int pass = 0; pass < 2; ++pass) {
        WindowsMemory memory(image);
        Process process(memory);
        process.load(image, bytes, {});
        require(!memory.traps.empty());
        for (auto pc : memory.traps) {
            uint32_t inst;
            memory.read(pc, &inst, sizeof inst);
            require(inst == 0x80);
            MEMORY_BASIC_INFORMATION region;
            require(VirtualQuery(reinterpret_cast<void*>(pc), &region, sizeof region));
            require(region.Protect == PAGE_EXECUTE_READ);
        }
        constexpr uint64_t size = 9 * kPage;
        auto allocation = process.syscall(197, {0, size, 3, 0x1002, UINT64_MAX});
        require(!allocation.error);
        auto base = allocation.value;
        // This backend handles traps synchronously. An empty queue can
        // be queried, but a request to sleep must not report success.
        auto queue = process.syscall(idroid::gen::B_kqueue, {});
        require(!queue.error);
        auto query = process.syscall(idroid::gen::B_kevent64, {queue.value, 0, 0, base, 1, 1});
        require(!query.error && !query.value && !process.waiting());
        auto wait = process.syscall(idroid::gen::B_kevent, {queue.value, 0, 0, base, 1});
        require(wait.error && wait.value == idroid::darwin::ENOTSUP_ && !process.waiting());
        require(!process.syscall(idroid::gen::B_close, {queue.value}).error);
        require(!process.syscall(74, {base, size, 1}).error);
        require(!process.syscall(73, {base, size}).error);
        require(process.syscall(4, {1, base, 1}).error);
        auto task = process.syscall(-28, {}).value;
        auto out = process.sp - sizeof(uint64_t);
        uint64_t hint = kGuestLo;
        memory.write(out, &hint, sizeof hint);
        require(!process.syscall(-15, {task, out, size, 65535, 1, 3}).value);
        memory.read(out, &base, sizeof base);
        require(base && !(base % 65536));
        require(!process.syscall(-14, {task, base, size, 1, 1}).value);
        require(process.syscall(-14, {task, base, size, 0, 3}).value == 2);
        require(!process.syscall(-12, {task, base, size}).value);
    }
    std::puts("Windows native mappings, trap sites, synchronous waits and cleanup: ok");
}
