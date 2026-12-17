#include "link.hpp"
#include "cache.hpp"
#include "files.hpp"
#include "sysroot.hpp"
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
    bool trace = false;
    const wchar_t *dyld = nullptr, *home = nullptr, *cache = nullptr, *sysroot = nullptr;
    while (first < argc) {
        auto arg = std::wstring_view(argv[first]);
        if (arg == L"--trace") { trace = true; ++first; continue; }
        if (arg != L"--dyld" && arg != L"--home" && arg != L"--cache" && arg != L"--sysroot") break;
        if (++first == argc) break;
        if (arg == L"--dyld") dyld = argv[first++];
        else if (arg == L"--home") home = argv[first++];
        else if (arg == L"--sysroot") sysroot = argv[first++];
        else cache = argv[first++];
    }
    if (argc <= first) {
        std::fprintf(stderr, "usage: iuwp [--trace] [--sysroot <dir>] [--dyld <MH_DYLINKER>] [--cache <dyld_shared_cache>] [--home <dir>] <ARM64 Mach-O> [args...]\n");
        return 125;
    }
    try {
#ifdef _WIN32
        _setmode(_fileno(stdout), _O_BINARY);
        _setmode(_fileno(stderr), _O_BINARY);
#endif
        auto bytes = iuwp::readImage(argv[first]);
        auto mode = (dyld || sysroot) ? iuwp::LoadMode::dynamic :
                    (home || cache) ? iuwp::LoadMode::embedded : iuwp::LoadMode::direct;
        auto image = iuwp::parse(bytes, mode);
        image.trace = trace;
        iuwp::Mounts paths;
        std::filesystem::path interpreter, cachePath;
        if (dyld) interpreter = dyld;
        if (cache) cachePath = cache;
        if (sysroot) {
            paths.sysroot = std::filesystem::canonical(sysroot);
            if (!std::filesystem::is_directory(paths.sysroot))
                throw std::runtime_error("expected an extracted system directory");
            if (!dyld) interpreter = iuwp::systemInterpreter(paths.sysroot, image.interpreter);
            if (!cache) cachePath = iuwp::systemCache(paths.sysroot, paths.cacheName);
        }
        if (!cachePath.empty()) {
            paths.cache = cachePath;
            if (paths.cacheName.empty()) paths.cacheName = "/" + utf8(cachePath.filename().native());
            image.cache = std::make_shared<iuwp::SharedCache>(cachePath);
        }
        if (!interpreter.empty()) {
            paths.interpreter = interpreter;
            paths.executable = std::filesystem::canonical(argv[first]);
            iuwp::loadInterpreter(image, bytes, iuwp::readImage(interpreter));
        }
        if (image.arm64e || image.interpreterArm64e || image.cache)
            image.auth = iuwp::makeAuth(!image.viaDyld || image.arm64e);
        if (image.cache) image.cache->auth = image.auth;
        std::vector<std::string> args;
        for (auto i = first; i < argc; ++i) args.push_back(utf8(argv[i]));
        if (!image.viaDyld && (home || cache || !image.initSections.empty()))
            iuwp::BundleLinker{}.resolve(std::filesystem::canonical(argv[first]), image, bytes);
        if (home || image.viaDyld) {
            auto exe = std::filesystem::canonical(argv[first]);
            if (home) {
                paths.home = std::filesystem::canonical(home);
                if (!std::filesystem::is_directory(paths.home))
                    throw std::runtime_error("expected an application data directory");
                paths.bundle = exe.parent_path();
            }
            paths.executableName = std::string(iuwp::Mounts::app) + utf8(exe.filename().native());
            args[0] = paths.executableName;
        }
        return iuwp::run(image, bytes, args, paths);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "iuwp: %s\n", e.what());
        return 125;
    }
}
