#pragma once
#include "image.hpp"
#include "../../third_party/ioswine/fixups.hpp"

namespace iuwp {
inline Bytes range(Bytes data, size_t offset, size_t size) {
    if (offset > data.size() || size > data.size() - offset)
        throw std::runtime_error("dyld data outside image");
    return data.subspan(offset, size);
}

// Export trie edges store a string fragment followed by a root-relative node offset.
inline Bytes trieEntry(Bytes trie, std::string_view name) {
    auto node = trie;
    while (!node.empty()) {
        auto length = ioswine::leb(node);
        auto terminal = range(node, 0, length);
        if (name.empty()) return terminal;
        node = node.subspan(length);
        auto children = ioswine::byte(node);
        Bytes match;
        for (unsigned child = 0; child < children; ++child) {
            auto edge = ioswine::symbol(node);
            auto next = ioswine::leb(node);
            if (next >= trie.size()) throw std::runtime_error("invalid export node");
            if (name.starts_with(edge)) {
                name.remove_prefix(edge.size());
                match = trie.subspan(next);
                break;
            }
        }
        node = match;
    }
    return {};
}

} // namespace iuwp
