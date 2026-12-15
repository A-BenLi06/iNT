#include "image.hpp"
#include <cstdio>
#include <fstream>
#include <string>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

namespace iuwp {
int run(const Image&, Bytes, std::span<const std::string>);
}

static std::vector<uint8_t> readImage(const char* path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    auto size = input.tellg();
    if (size < 0 || size > std::streamoff(iuwp::maxMapped))
        throw std::runtime_error(std::string("cannot open image or file exceeds memory budget: ") + path);
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    if (!input.seekg(0).read(reinterpret_cast<char*>(bytes.data()), size))
        throw std::runtime_error("cannot read image");
    return bytes;
}

int main(int argc, char** argv) {
    const bool dynamic = argc > 1 && std::string_view(argv[1]) == "--dyld";
    const int first = dynamic ? 3 : 1;
    if (argc <= first) {
        std::fprintf(stderr, "usage: iuwp [--dyld <MH_DYLINKER>] <ARM64 Mach-O> [args...]\n");
        return 125;
    }
    try {
#ifdef _WIN32
        _setmode(_fileno(stdout), _O_BINARY);
        _setmode(_fileno(stderr), _O_BINARY);
#endif
        auto bytes = readImage(argv[first]);
        auto image = iuwp::parse(bytes, dynamic ? iuwp::LoadMode::dynamic : iuwp::LoadMode::direct);
        if (dynamic) iuwp::loadInterpreter(image, bytes, readImage(argv[2]));
        std::vector<std::string> args(argv + first, argv + argc);
        return iuwp::run(image, bytes, args);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "iuwp: %s\n", e.what());
        return 125;
    }
}
