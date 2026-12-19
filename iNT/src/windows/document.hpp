// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "../runtime/display.hpp"
#include "../vfs/inbox.hpp"

namespace iuwp {
// The shell's filter is only advisory. Check the selected name again for
// typed filenames and use the same rules for unattended captures.
inline bool acceptsDocument(const std::filesystem::path& file, std::string_view types) {
    if (file.empty() || !validDocumentTypes(types)) return false;
    if (types.empty()) return true;
    auto name = file.filename().wstring();
    while (!types.empty()) {
        auto end = types.find(';');
        auto type = types.substr(0, end);
        std::wstring suffix = L".";
        suffix.append(type.begin(), type.end());
        if (name.size() > suffix.size() &&
            CompareStringOrdinal(name.c_str() + name.size() - suffix.size(), -1,
                                 suffix.c_str(), -1, TRUE) == CSTR_EQUAL) return true;
        if (end == types.npos) break;
        types.remove_prefix(end + 1);
    }
    return false;
}

inline std::vector<std::string> stageDocuments(const std::filesystem::path& home,
        const std::vector<std::filesystem::path>& files, PickFilter filter,
        const std::function<bool()>& cancelled = {}) {
    if (files.empty() || files.size() > IUWP_DOCUMENT_COUNT ||
        (files.size() > 1 && (!filter.multiple || filter.photo))) return {};
    for (const auto& file : files)
        if (!acceptsDocument(file, filter.types)) return {};
    return importDocuments(home, files, cancelled, filter.photo);
}

inline std::optional<std::string> stageDocument(const std::filesystem::path& home,
        const std::filesystem::path& file, PickFilter filter,
        const std::function<bool()>& cancelled = {}) {
    if (!acceptsDocument(file, filter.types)) return {};
    return importDocument(home, file, cancelled, filter.photo);
}
} // namespace iuwp
