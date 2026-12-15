#include "image.hpp"
#include "files.hpp"
#include <cstdio>
#include <fstream>
#include <string>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

namespace iuwp {
int run(const Image&, Bytes, std::span<const std::string>, const Mounts&);
}

static std::vector<uint8_t> readImage(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    auto size = input.tellg();
    if (size < 0 || size > std::streamoff(iuwp::maxMapped))
        throw std::runtime_error("cannot open image or file exceeds memory budget");
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    if (!input.seekg(0).read(reinterpret_cast<char*>(bytes.data()), size))
        throw std::runtime_error("cannot read image");
    return bytes;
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

int wmain(int argc, wchar_t** argv) {
    int first = 1;
    const wchar_t *dyld = nullptr, *home = nullptr;
    while (first < argc) {
        auto arg = std::wstring_view(argv[first]);
        if (arg != L"--dyld" && arg != L"--home") break;
        if (++first == argc) break;
        (arg == L"--dyld" ? dyld : home) = argv[first++];
    }
    if (argc <= first) {
        std::fprintf(stderr, "usage: iuwp [--dyld <MH_DYLINKER>] [--home <dir>] <ARM64 Mach-O> [args...]\n");
        return 125;
    }
    try {
#ifdef _WIN32
        _setmode(_fileno(stdout), _O_BINARY);
        _setmode(_fileno(stderr), _O_BINARY);
#endif
        auto bytes = readImage(argv[first]);
        auto image = iuwp::parse(bytes, dyld ? iuwp::LoadMode::dynamic : iuwp::LoadMode::direct);
        if (dyld) iuwp::loadInterpreter(image, bytes, readImage(dyld));
        std::vector<std::string> args;
        for (auto i = first; i < argc; ++i) args.push_back(utf8(argv[i]));
        iuwp::Mounts paths;
        if (home) {
            paths.home = std::filesystem::canonical(home);
            auto exe = std::filesystem::canonical(argv[first]);
            paths.bundle = exe.parent_path();
            args[0] = std::string(iuwp::Mounts::app) + utf8(exe.filename().native());
        }
        return iuwp::run(image, bytes, args, paths);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "iuwp: %s\n", e.what());
        return 125;
    }
}
