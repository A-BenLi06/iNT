#pragma once
#include "cache.hpp"
#include "../vfs/mutations.hpp"
#include "../../third_party/ioswine/fixups.hpp"
#include "../../third_party/ioswine/chains.hpp"
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>

namespace iuwp {
namespace fs = std::filesystem;

inline std::vector<uint8_t> selectImage(std::vector<uint8_t> bytes) {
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

inline std::vector<uint8_t> readImage(const fs::path& path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    auto size = input.tellg();
    if (size < 0 || size > std::streamoff(maxMapped))
        throw std::runtime_error("cannot open image or file exceeds memory budget");
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    if (!input.seekg(0).read(reinterpret_cast<char*>(bytes.data()), size))
        throw std::runtime_error("cannot read image");
    return selectImage(std::move(bytes));
}

// Directly loaded application code must meet the same link policy as
// guest open(). Keep the validated file handle through the complete read.
inline bool openMountedImage(const fs::path& path, inbox::Entry& file) {
    std::deque<inbox::Entry> chain;
    auto parent = inbox::directory(chain, path.parent_path());
    BY_HANDLE_FILE_INFORMATION info{};
    return parent && !mutations::open(parent, path.filename().native(), GENERIC_READ, FILE_OPEN,
                                      FILE_NON_DIRECTORY_FILE, FILE_SHARE_READ, file.handle, info);
}

inline std::vector<uint8_t> readMountedImage(const inbox::Entry& file) {
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file.handle, &size) || size.QuadPart < 0 || uint64_t(size.QuadPart) > maxMapped)
        throw std::runtime_error("cannot open image or file exceeds memory budget");
    std::vector<uint8_t> bytes(size_t(size.QuadPart));
    DWORD n = 0;
    if (!ReadFile(file.handle, bytes.data(), DWORD(bytes.size()), &n, nullptr) || n != bytes.size())
        throw std::runtime_error("cannot read image");
    return selectImage(std::move(bytes));
}

inline std::vector<uint8_t> readMountedImage(const fs::path& path) {
    inbox::Entry file;
    if (!openMountedImage(path, file)) throw std::runtime_error("invalid mounted image");
    return readMountedImage(file);
}

class BundleLinker {
    struct Module {
        fs::path path;
        Image image;
        std::vector<uint8_t> bytes;
        uint64_t slide;
        std::vector<size_t> children;
        bool visited = false;
        bool cached = false;
    };
    std::deque<Module> modules;
    std::map<fs::path, size_t> indices;
    std::map<uint64_t, size_t> cachedIndices;
    struct Signature { unsigned key; uint64_t disc; };
    std::map<uint64_t, Signature> signedInitializers;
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

    fs::path locate(const Module& parent, std::string_view name, inbox::Entry& file) const {
        auto sep = name.find('/');
        auto token = name.substr(0, sep);
        if (sep == name.npos || (token != "@executable_path" && token != "@loader_path"))
            return {};
        auto path = token == "@executable_path" ? root : parent.path.parent_path();
        auto relative = name.substr(sep + 1);
        if (relative.find_first_of("\\:") != relative.npos || relative.starts_with('/')) return {};
        path /= fs::path(std::u8string_view(reinterpret_cast<const char8_t*>(relative.data()), relative.size()));
        path = path.lexically_normal();
        auto local = path.lexically_relative(root);
        if (local.empty() || *local.begin() == ".." || !openMountedImage(path, file)) return {};
        return path;
    }

    Module& child(Module& parent, size_t index) {
        auto& deps = parent.children;
        if (std::find(deps.begin(), deps.end(), index) == deps.end()) deps.push_back(index);
        return modules[index];
    }

    Module& dependency(Module& parent, int ordinal) {
        if (ordinal == -1) return modules.front();
        if (ordinal <= 0 || size_t(ordinal) > parent.image.dependencies.size())
            throw std::runtime_error("invalid or unsupported library ordinal");
        auto& name = parent.image.dependencies[ordinal - 1];
        auto& cache = modules.front().image.cache;
        if (name.starts_with('/') && cache) {
            auto address = cache->addressOf(name);
            if (!address) throw std::runtime_error("unavailable cached library: " + name);
            if (!cachedIndices.contains(address)) {
                if (modules.size() >= 1024) throw std::runtime_error("excessive cache dependencies");
                std::vector<uint8_t> metadata;
                auto image = cache->library(address, metadata, budget);
                cachedIndices.emplace(address, modules.size());
                modules.push_back({{}, std::move(image), std::move(metadata), 0, {}, false, true});
            }
            return child(parent, cachedIndices.at(address));
        }
        if (parent.cached) throw std::runtime_error("unsupported cache dependency: " + name);
        inbox::Entry file;
        auto path = locate(parent, name, file);
        if (name.starts_with("@rpath/")) {
            for (auto owner : {&parent, &modules.front()}) {
                for (auto& dir : owner->image.rpaths) {
                    path = locate(*owner, dir + name.substr(6), file);
                    if (!path.empty()) break;
                }
                if (!path.empty() || &parent == &modules.front()) break;
            }
        }
        if (path.empty()) throw std::runtime_error("unavailable library: " + name);
        if (!indices.contains(path)) {
            auto bytes = readMountedImage(file);
            auto image = parse(bytes, LoadMode::library, next);
            add(path, std::move(image), std::move(bytes), next);
        }
        return child(parent, indices.at(path));
    }

    uint64_t lookup(Module& module, std::string_view name, size_t& visits, unsigned depth = 0) {
        if (!visits-- || depth >= 64) throw std::runtime_error("cyclic or excessive re-exports");
        auto& image = module.image;
        auto info = image.info;
        auto terminal = trieEntry(range(module.bytes, info.export_off, info.export_size), name);
        if (terminal.empty()) {
            for (auto index : image.reexports)
                if (auto found = lookup(dependency(module, int(index)), name, visits, depth + 1))
                    return found;
            return 0;
        }
        auto flags = ioswine::leb(terminal);
        if (flags & 8) {
            auto index = ioswine::leb(terminal);
            if (!index || index > image.dependencies.size() || terminal.empty())
                throw std::runtime_error("invalid export forwarding ordinal");
            auto symbol = terminal.front() ? ioswine::symbol(terminal) : name;
            return lookup(dependency(module, int(index)), symbol, visits, depth + 1);
        }
        if (flags & ~uint64_t(4)) throw std::runtime_error("unsupported export kind");
        auto address = ioswine::leb(terminal);
        if (address > UINT64_MAX - image.header) throw std::runtime_error("export overflow");
        address += image.header;
        for (auto s : image.segments)
            if (address >= s.base && address - s.base < s.size) return address;
        throw std::runtime_error("export outside image");
    }

    void initializers(Module& m, std::vector<uint64_t>& order) {
        if (m.visited) return;
        m.visited = true;
        for (auto index : m.children) initializers(modules[index], order);
        for (auto section : m.image.initSections) {
            auto data = range(m.bytes, section.offset, section.length);
            auto slot = section.address;
            while (!data.empty()) {
                auto addr = section.relative ? m.image.header + field<uint32_t>(data.data())
                                             : field<uint64_t>(data.data());
                if (auto it = signedInitializers.find(slot); it != signedInitializers.end()) {
                    auto [key, disc] = it->second;
                    addr = modules.front().image.auth->authenticate(addr, key, disc);
                }
                auto code = [addr](auto s) { return addr >= s.base && addr + 4 <= s.base + s.size; };
                auto& text = m.image.instructions;
                if (addr > guest_hi() || addr % 4 || !std::any_of(text.begin(), text.end(), code))
                    throw std::runtime_error("initializer outside code section");
                if (order.size() >= 16384) throw std::runtime_error("too many initializers");
                order.push_back(addr);
                data = data.subspan(section.relative ? 4 : 8);
                slot += section.relative ? 4 : 8;
            }
        }
    }

    void link(Module& m) {
        using ioswine::Action;
        auto info = m.image.info;
        auto& auth = modules.front().image.auth;
        if (m.image.arm64e && !auth) auth = makeAuth();
        if (info.weak_bind_size) throw std::runtime_error("weak coalescing requires dyld");
        auto resolve = [&](int ordinal, std::string_view name, bool weak) {
            auto& target = ordinal == 0 ? m : dependency(m, ordinal);
            size_t visits = 4096;
            uint64_t value = lookup(target, name, visits);
            if (!value && !weak) throw std::runtime_error("missing export: " + std::string(name));
            return value;
        };
        auto chains = m.image.chains;
        if (chains.datasize) {
            if (info.rebase_size || info.bind_size || info.lazy_bind_size)
                throw std::runtime_error("mixed classic and chained fixups");
            auto blob = range(m.bytes, chains.dataoff, chains.datasize);
            auto sign = [&](uint64_t slot, uint64_t value, unsigned key, uint64_t disc) {
                if (!auth) auth = makeAuth();
                for (auto s : m.image.initSections)
                    if (!s.relative && slot >= s.address && slot - s.address < s.length)
                        signedInitializers[slot] = {key, disc};
                return auth->sign(value, key, disc);
            };
            ioswine::chained(blob, m.bytes, m.image.byOrdinal, m.image.header, m.slide,
                             remainingFixups, resolve, sign);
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
                if (deps[d].starts_with('@') || modules.front().image.cache)
                    dependency(module, int(d + 1));
            if (!module.cached) link(module);
        }
        initializers(modules.front(), modules.front().image.initializers);
        image = std::move(modules.front().image);
        bytes = std::move(modules.front().bytes);
        for (size_t i = 1; i < modules.size(); ++i) {
            auto& module = modules[i];
            if (module.cached) continue;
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
