// SPDX-License-Identifier: GPL-3.0-or-later
// Cache directory search adapted from iDroid kernel/loader.cpp
// shared_cache_dir() and tools/fwprep/cache.go on 2026-12-15.
#pragma once
#include "../runtime/mounts.hpp"
#include "link.hpp"
#include <stdexcept>

namespace iuwp {
inline std::filesystem::path systemInterpreter(const std::filesystem::path& root, std::string_view name) {
    std::wstring host;
    if (!name.starts_with('/') || Mounts::resolve(root, name.substr(1), host))
        throw std::runtime_error("invalid interpreter path in system directory");
    if (!std::filesystem::is_regular_file(host))
        throw std::runtime_error("missing system interpreter: " + std::string(name));
    return host;
}

inline std::filesystem::path systemCache(const std::filesystem::path& root, std::string& guest) {
    constexpr std::string_view directories[] = {
        "System/Cryptexes/OS/System/Library/Caches/com.apple.dyld",
        "System/Cryptexes/OS/System/Library/dyld",
        "System/Volumes/Preboot/Cryptexes/OS/System/Library/dyld",
        "System/Library/Caches/com.apple.dyld",
        "System/Library/dyld"
    };
    for (auto dir : directories) {
        for (auto arch : {"arm64e", "arm64"}) {
            auto name = std::string(dir) + "/dyld_shared_cache_" + arch;
            std::wstring host;
            if (Mounts::resolve(root, name, host))
                throw std::runtime_error("invalid system cache path");
            if (std::filesystem::is_regular_file(host)) {
                guest = "/" + name;
                return host;
            }
        }
    }
    throw std::runtime_error("no ARM64 dyld shared cache in system directory");
}
// Windowed and headless launches share the same read-only system directory.
inline void prepareSystem(Image& image, std::vector<uint8_t>& bytes, Mounts& paths) {
    if (!paths.sysroot.empty()) {
        if (!fs::is_directory(paths.sysroot))
            throw std::runtime_error("expected an extracted system directory");
        if (paths.interpreter.empty())
            paths.interpreter = systemInterpreter(paths.sysroot, image.interpreter);
        if (paths.cache.empty()) paths.cache = systemCache(paths.sysroot, paths.cacheName);
    }
    if (!paths.cache.empty()) image.cache = std::make_shared<SharedCache>(paths.cache);
    if (!paths.interpreter.empty()) loadInterpreter(image, bytes, readImage(paths.interpreter));
    if (image.arm64e || image.interpreterArm64e || image.cache)
        image.auth = makeAuth(!image.viaDyld || image.arm64e);
    if (image.cache) image.cache->auth = image.auth;
}
} // namespace iuwp
