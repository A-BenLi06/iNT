#pragma once
#include "image.hpp"
#include "../third_party/ioswine/fixups.hpp"
#include "../third_party/ioswine/chains.hpp"
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>

namespace iuwp {
namespace fs = std::filesystem;

inline std::vector<uint8_t> readImage(const fs::path& path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    auto size = input.tellg();
    if (size < 0 || size > std::streamoff(maxMapped))
        throw std::runtime_error("cannot open image or file exceeds memory budget");
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    if (!input.seekg(0).read(reinterpret_cast<char*>(bytes.data()), size))
        throw std::runtime_error("cannot read image");
    ioswine::macho_slice slice;
    auto status = ioswine::macho_select_slice(bytes.data(), bytes.size(), &slice);
    if (status == ioswine::MACHO_SLICE_OK && slice.is_fat) {
        std::memmove(bytes.data(), bytes.data() + slice.offset, slice.size);
        bytes.resize(slice.size);
    } else if (status != ioswine::MACHO_SLICE_OK && status != ioswine::MACHO_SLICE_NOT_MACHO) {
        throw std::runtime_error("truncated Mach-O or invalid universal binary");
    }
    return bytes;
}

inline Bytes range(Bytes data, size_t offset, size_t size) {
    if (offset > data.size() || size > data.size() - offset)
        throw std::runtime_error("dyld data outside image");
    return data.subspan(offset, size);
}

// Export trie edges store a string fragment followed by a root-relative node offset.
inline uint64_t lookup(const Image& image, Bytes bytes, std::string_view name) {
    auto info = image.info;
    auto trie = range(bytes, info.export_off, info.export_size);
    auto node = trie;
    while (!node.empty()) {
        auto length = ioswine::leb(node);
        auto terminal = range(node, 0, length);
        if (name.empty()) {
            if (!length) return 0;
            auto flags = ioswine::leb(terminal);
            if (flags & ~uint64_t(4)) throw std::runtime_error("unsupported export kind");
            auto address = ioswine::leb(terminal);
            if (address > UINT64_MAX - image.header) throw std::runtime_error("export overflow");
            address += image.header;
            for (auto s : image.segments)
                if (address >= s.base && address - s.base < s.size) return address;
            throw std::runtime_error("export outside image");
        }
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
    return 0;
}

class BundleLinker {
    struct Module {
        fs::path path;
        Image image;
        std::vector<uint8_t> bytes;
        uint64_t slide;
        std::vector<size_t> children;
        bool visited = false;
    };
    std::deque<Module> modules;
    std::map<fs::path, size_t> indices;
    fs::path root;
    uint64_t next = 0, budget = maxMapped;
    size_t remainingFixups = 1000000;

    void add(fs::path path, Image image, std::vector<uint8_t> bytes, uint64_t slide) {
        uint64_t size = 0;
        for (auto s : image.segments) {
            size += round_up(s.size);
            next = s.base + round_up(s.size) + kPage;
        }
        size = std::max<uint64_t>(size, bytes.size());
        if (size > budget || modules.size() >= 128 || next >= guest_hi())
            throw std::runtime_error("bundle exceeds mapping budget");
        budget -= size;
        indices.emplace(path, modules.size());
        modules.push_back({std::move(path), std::move(image), std::move(bytes), slide, {}});
    }

    fs::path locate(const Module& parent, std::string_view name) const {
        auto sep = name.find('/');
        auto token = name.substr(0, sep);
        if (sep == name.npos || (token != "@executable_path" && token != "@loader_path"))
            return {};
        auto path = token == "@executable_path" ? root : parent.path.parent_path();
        auto relative = name.substr(sep + 1);
        if (relative.find_first_of("\\:") != relative.npos || relative.starts_with('/')) return {};
        path /= fs::path(std::u8string_view(reinterpret_cast<const char8_t*>(relative.data()), relative.size()));
        std::error_code ec;
        path = fs::canonical(path, ec);
        auto local = path.lexically_relative(root);
        if (ec || local.empty() || *local.begin() == "..") return {};
        return path;
    }

    Module& dependency(Module& parent, int ordinal) {
        if (ordinal == -1) return modules.front();
        if (ordinal <= 0 || size_t(ordinal) > parent.image.dependencies.size())
            throw std::runtime_error("invalid or unsupported library ordinal");
        auto& name = parent.image.dependencies[ordinal - 1];
        auto path = locate(parent, name);
        if (name.starts_with("@rpath/")) {
            for (auto owner : {&parent, &modules.front()}) {
                for (auto& dir : owner->image.rpaths) {
                    path = locate(*owner, dir + name.substr(6));
                    if (!path.empty()) break;
                }
                if (!path.empty() || &parent == &modules.front()) break;
            }
        }
        if (path.empty()) throw std::runtime_error("unavailable library: " + name);
        if (!indices.contains(path)) {
            auto bytes = readImage(path);
            auto image = parse(bytes, LoadMode::library, next);
            add(path, std::move(image), std::move(bytes), next);
        }
        auto child = indices.at(path);
        auto& deps = parent.children;
        if (std::find(deps.begin(), deps.end(), child) == deps.end()) deps.push_back(child);
        return modules[child];
    }

    void initializers(Module& m, std::vector<uint64_t>& order) {
        if (m.visited) return;
        m.visited = true;
        for (auto index : m.children) initializers(modules[index], order);
        for (auto section : m.image.initSections) {
            auto data = range(m.bytes, section.offset, section.length);
            while (!data.empty()) {
                auto addr = section.relative ? m.image.header + field<uint32_t>(data.data())
                                             : field<uint64_t>(data.data());
                auto code = [addr](auto s) { return addr >= s.base && addr + 4 <= s.base + s.size; };
                auto& text = m.image.instructions;
                if (addr > guest_hi() || addr % 4 || !std::any_of(text.begin(), text.end(), code))
                    throw std::runtime_error("initializer outside code section");
                if (order.size() >= 16384) throw std::runtime_error("too many initializers");
                order.push_back(addr);
                data = data.subspan(section.relative ? 4 : 8);
            }
        }
    }

    void link(Module& m) {
        using ioswine::Action;
        auto info = m.image.info;
        if (info.weak_bind_size) throw std::runtime_error("weak coalescing requires dyld");
        auto resolve = [&](int ordinal, std::string_view name, bool weak) {
            auto& target = ordinal == 0 ? m : dependency(m, ordinal);
            uint64_t value = lookup(target.image, target.bytes, name);
            if (!value && !weak) throw std::runtime_error("missing export: " + std::string(name));
            return value;
        };
        auto chains = m.image.chains;
        if (chains.datasize) {
            if (info.rebase_size || info.bind_size || info.lazy_bind_size)
                throw std::runtime_error("mixed classic and chained fixups");
            auto blob = range(m.bytes, chains.dataoff, chains.datasize);
            ioswine::chained(blob, m.bytes, m.image.byOrdinal, m.image.header, m.slide,
                             remainingFixups, resolve);
            return;
        }
        auto apply = [&](uint32_t start, uint32_t size, Action action) {
            if (!size) return;
            auto stream = range(m.bytes, start, size);
            ioswine::apply(stream, action, [&](int index, uint64_t off, int ordinal,
                                               std::string_view symbol, bool weak, uint64_t addend) {
                if (!remainingFixups-- || size_t(index) >= m.image.byOrdinal.size())
                    throw std::runtime_error("invalid fixup count or segment");
                auto s = m.image.byOrdinal[index];
                if (!(s.protection & 2) || off > s.bytes || s.bytes - off < 8)
                    throw std::runtime_error("fixup outside writable data");
                auto slot = m.bytes.data() + s.offset + off;
                uint64_t value;
                if (action == Action::rebase) {
                    value = field<uint64_t>(slot) + m.slide;
                } else {
                    value = resolve(ordinal, symbol, weak);
                    if (value) value += addend;
                }
                std::memcpy(slot, &value, sizeof value);
            });
        };
        apply(info.rebase_off, info.rebase_size, Action::rebase);
        apply(info.bind_off, info.bind_size, Action::bind);
        apply(info.lazy_bind_off, info.lazy_bind_size, Action::lazy);
    }

public:
    void resolve(const fs::path& executable, Image& image, std::vector<uint8_t>& bytes) {
        root = executable.parent_path();
        budget -= image.stack;
        add(executable, std::move(image), std::move(bytes), 0);
        for (size_t i = 0; i < modules.size(); ++i) {
            auto& module = modules[i];
            auto& deps = module.image.dependencies;
            for (size_t d = 0; d < deps.size(); ++d)
                if (deps[d].starts_with('@')) dependency(module, int(d + 1));
            link(module);
        }
        initializers(modules.front(), modules.front().image.initializers);
        image = std::move(modules.front().image);
        bytes = std::move(modules.front().bytes);
        for (size_t i = 1; i < modules.size(); ++i) {
            auto& module = modules[i];
            for (auto segment : module.image.segments) {
                segment.offset += bytes.size();
                image.segments.push_back(segment);
            }
            auto& code = module.image.instructions;
            image.instructions.insert(image.instructions.end(), code.begin(), code.end());
            bytes.insert(bytes.end(), module.bytes.begin(), module.bytes.end());
        }
    }
};
} // namespace iuwp
