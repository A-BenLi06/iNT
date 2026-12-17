// SPDX-License-Identifier: GPL-3.0-or-later
// Cache directory search adapted from iDroid kernel/loader.cpp
// shared_cache_dir() and tools/fwprep/cache.go on 2026-12-15.
#pragma once
#include "files.hpp"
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
} // namespace iuwp
