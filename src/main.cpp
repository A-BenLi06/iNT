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

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: iuwp <ARM64 Mach-O> [args...]\n");
        return 125;
    }
    try {
#ifdef _WIN32
        _setmode(_fileno(stdout), _O_BINARY);
        _setmode(_fileno(stderr), _O_BINARY);
#endif
        std::ifstream input(argv[1], std::ios::binary | std::ios::ate);
        auto size = input.tellg();
        if (size < 0 || size > std::streamoff(iuwp::maxMapped))
            throw std::runtime_error("cannot open image or file exceeds memory budget");
        std::vector<uint8_t> bytes(static_cast<size_t>(size));
        if (!input.seekg(0).read(reinterpret_cast<char*>(bytes.data()), size))
            throw std::runtime_error("cannot read image");
        auto image = iuwp::parse(bytes);
        std::vector<std::string> args(argv + 1, argv + argc);
        return iuwp::run(image, bytes, args);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "iuwp: %s\n", e.what());
        return 125;
    }
}
