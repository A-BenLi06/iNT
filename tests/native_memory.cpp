#include "windows_memory.hpp"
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
        require(!process.syscall(74, {base, size, 1}).error);
        require(!process.syscall(73, {base, size}).error);
        require(process.syscall(4, {1, base, 1}).error);
    }
    std::puts("Windows native mappings, trap sites and cleanup: ok");
}
