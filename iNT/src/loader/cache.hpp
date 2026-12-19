#pragma once
#include "image.hpp"
#include "trie.hpp"
#include "../../third_party/ioswine/dsc.hpp"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <array>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>

namespace iuwp {
class SharedCache {
    struct File {
        std::unique_ptr<void, decltype(&CloseHandle)> input{nullptr, CloseHandle};
        uint64_t length;
        explicit File(const std::filesystem::path& path) {
            auto handle = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                      nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (handle == INVALID_HANDLE_VALUE) throw std::runtime_error("cannot open dyld shared cache file");
            input.reset(handle);
            LARGE_INTEGER size{};
            if (GetFileType(handle) != FILE_TYPE_DISK || !GetFileSizeEx(handle, &size) || size.QuadPart < 0)
                throw std::runtime_error("cannot open dyld shared cache file");
            length = uint64_t(size.QuadPart);
        }
        void bounds(uint64_t pos, uint64_t lengthNeeded) const {
            if (pos > length || lengthNeeded > length - pos)
                throw std::runtime_error("dyld shared cache range outside file");
        }
        void read(uint64_t pos, void* dest, size_t count) const {
            bounds(pos, count);
            if (!count) return;
            // ReadFile is synchronous on this handle and consumes the explicit
            // byte offset without a separate seek.
            OVERLAPPED offset{};
            offset.Offset = DWORD(pos);
            offset.OffsetHigh = DWORD(pos >> 32);
            DWORD read = 0;
            if (count > MAXDWORD || !ReadFile(input.get(), dest, DWORD(count), &read, &offset) || read != count)
                throw std::runtime_error("cannot read dyld shared cache file");
        }
        template<class T> T get(uint64_t pos) {
            T value;
            read(pos, &value, sizeof value);
            return value;
        }
    };

    struct Mapping {
        ioswine::dsc::MapSlide table;
        File* file;
        ioswine::dsc::Slide5 slide{};
    };
    std::deque<File> files;
    std::map<uint64_t, Mapping> mappings;
    std::map<std::string, uint64_t, std::less<>> names;
    std::vector<uint64_t> headers;
    std::vector<uint8_t> aliases;
    bool indexed = false;
    uint64_t first = 0, limit = 0;

    const Mapping* find(uint64_t address) const {
        auto it = mappings.upper_bound(address);
        if (it == mappings.begin()) return nullptr;
        auto& mapping = std::prev(it)->second;
        return address - mapping.table.address < mapping.table.size ? &mapping : nullptr;
    }

    void mapFile(File& file, const ioswine::dsc::Subcache* expected) {
        using namespace ioswine::dsc;
        auto magic = file.get<std::array<char, 16>>(0);
        if (std::memcmp(magic.data(), "dyld_v1", 7) ||
            std::string_view(magic.data(), magic.size()).find("arm64") == std::string_view::npos ||
            file.get<uint32_t>(mappingOffset) < imagesCount + 4)
            throw std::runtime_error("expected modern ARM64 dyld shared cache");
        auto id = file.get<std::array<uint8_t, 16>>(uuid);
        if (expected && std::memcmp(id.data(), expected->uuid, id.size()))
            throw std::runtime_error("dyld subcache UUID mismatch");
        auto offset = file.get<uint32_t>(mapSlideOffset);
        auto count = file.get<uint32_t>(mapSlideCount);
        if (!count || count > 512 || mappings.size() + count > 4096)
            throw std::runtime_error("invalid cache mapping count");
        for (size_t i = 0; i < count; ++i) {
            auto m = file.get<MapSlide>(offset + i * sizeof(MapSlide));
            if (!m.size || (m.address | m.size | m.fileOffset) % kPage ||
                m.address < first || m.address >= limit || m.size > limit - m.address ||
                m.protection > 7 || (m.protection & ~m.maxProtection) || (m.protection & 6) == 6)
                throw std::runtime_error("invalid dyld cache mapping");
            if (i == 0 && m.address - first != (expected ? expected->offset : 0))
                throw std::runtime_error("dyld subcache address mismatch");
            file.bounds(m.fileOffset, m.size);
            Mapping entry{m, &file};
            if (m.slideSize) {
                file.bounds(m.slideOffset, m.slideSize);
                auto& slide = entry.slide;
                slide = file.get<Slide5>(m.slideOffset);
                if (slide.version != 5 || slide.pageSize != kPage ||
                    slide.count > m.size / kPage || sizeof slide + 2ull * slide.count > m.slideSize)
                    throw std::runtime_error("unsupported or truncated dyld slide table");
            }
            auto next = mappings.lower_bound(m.address);
            if ((next != mappings.end() && next->first < m.address + m.size) || find(m.address))
                throw std::runtime_error("overlapping cache mappings");
            mappings.emplace(m.address, entry);
        }
    }

    void read(uint64_t address, std::span<uint8_t> dest, bool rebase = false) {
        while (!dest.empty()) {
            auto mapping = find(address);
            if (!mapping || !(mapping->table.protection & 1))
                throw std::runtime_error("unmapped shared cache metadata");
            auto& m = mapping->table;
            auto off = address - m.address;
            size_t count = std::min<uint64_t>(dest.size(), m.size - off);
            if (rebase && m.slideSize) {
                std::array<uint8_t, kPage> page;
                if (!readPage(round_down(address), page, true))
                    throw std::runtime_error("cannot load cached initializer");
                count = std::min(count, page.size() - off % kPage);
                std::memcpy(dest.data(), page.data() + off % kPage, count);
            } else {
                mapping->file->read(m.fileOffset + off, dest.data(), count);
            }
            dest = dest.subspan(count);
            address += count;
        }
    }

    void indexNames() {
        using namespace ioswine::dsc;
        auto& main = files.front();
        auto offset = main.get<uint32_t>(imagesOffset);
        auto count = main.get<uint32_t>(imagesCount);
        if (count > 65536) throw std::runtime_error("excessive cache image count");
        main.bounds(offset, count * sizeof(ImageInfo));
        for (size_t i = 0; i < count; ++i) {
            auto entry = main.get<ImageInfo>(offset + i * sizeof(ImageInfo));
            main.bounds(entry.pathOffset, 1);
            std::array<char, 1024> buf;
            size_t n = std::min<uint64_t>(buf.size(), main.length - entry.pathOffset);
            main.read(entry.pathOffset, buf.data(), n);
            auto end = std::find(buf.begin(), buf.begin() + n, char{});
            if (end == buf.begin() + n || buf.front() != '/' || !find(entry.address))
                throw std::runtime_error("invalid shared cache image entry");
            auto [it, inserted] = names.emplace(std::string(buf.begin(), end), entry.address);
            if (!inserted && it->second != entry.address)
                throw std::runtime_error("ambiguous cache install name");
            headers.push_back(entry.address);
        }
        auto size = main.get<uint64_t>(trieSize);
        if (size > 16ull << 20) throw std::runtime_error("excessive cache path trie");
        aliases.resize(size);
        if (size) read(main.get<uint64_t>(trieAddress), aliases);
        indexed = true;
    }

    Image imageCommands(uint64_t address, uint64_t& budget) {
        using namespace idroid::macho;
        std::array<uint8_t, kHeaderSize> header;
        read(address, header);
        auto size = kHeaderSize + uint64_t(parse_header(header.data()).sizeofcmds);
        if (size > budget || size > (4ull << 20)) throw std::runtime_error("excessive cached commands");
        budget -= size;
        std::vector<uint8_t> commands(size);
        read(address, commands);
        return parse(commands, LoadMode::cached, 0, address);
    }

public:
    std::shared_ptr<PointerAuth> auth;
    uint64_t dynamicAddress = 0, dynamicSize = 0;
    explicit SharedCache(const std::filesystem::path& path) {
        using namespace ioswine::dsc;
        auto& main = files.emplace_back(path);
        first = main.get<uint64_t>(regionStart);
        auto size = main.get<uint64_t>(regionSize);
        if (!size || !range_in_guest(first, size)) throw std::runtime_error("invalid dyld shared region");
        limit = first + size;
        mapFile(main, nullptr);
        auto start = main.get<uint32_t>(subcacheOffset);
        auto count = main.get<uint32_t>(subcacheCount);
        if (count > 256) throw std::runtime_error("excessive dyld subcache count");
        for (size_t i = 0; i < count; ++i) {
            auto sub = main.get<Subcache>(start + i * sizeof(Subcache));
            auto end = std::find(std::begin(sub.suffix), std::end(sub.suffix), char{});
            std::string suffix(sub.suffix, end);
            if (end == std::end(sub.suffix) || suffix.size() < 2 || suffix.front() != '.' ||
                suffix.back() == '.' || suffix.find_first_not_of(
                    ".-_0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ") != suffix.npos)
                throw std::runtime_error("invalid dyld subcache suffix");
            auto subpath = path;
            subpath += suffix;
            if (std::filesystem::is_symlink(std::filesystem::symlink_status(subpath)))
                throw std::runtime_error("unexpected dyld subcache symlink");
            mapFile(files.emplace_back(subpath), &sub);
        }
        // dyld_cache_header.dynamicDataOffset / dynamicDataMaxSize
        if (main.get<uint32_t>(mappingOffset) >= 0x200) {
            auto offset = main.get<uint64_t>(0x1f0);
            auto length = main.get<uint64_t>(0x1f8);
            if (!offset && !length) return;
            if (!length || offset % kPage || offset >= size || length > size - offset ||
                round_up(length) > size - offset)
                throw std::runtime_error("invalid dyld dynamic region");
            dynamicAddress = first + offset;
            dynamicSize = length;
            auto next = mappings.lower_bound(dynamicAddress);
            if (find(dynamicAddress) || (next != mappings.end() && next->first < dynamicAddress + round_up(length)))
                throw std::runtime_error("overlapping dyld dynamic region");
        }
    }

    uint64_t base() const { return first; }
    uint64_t end() const { return limit; }
    // Paths remain owned by the cache's stable name index.
    std::map<uint64_t, std::string_view> imageStarts() {
        if (!indexed) indexNames();
        std::map<uint64_t, std::string_view> result;
        for (const auto& [path, address] : names)
            result.emplace(address, std::string_view(path).substr(path.rfind('/') + 1));
        return result;
    }

    struct CodeLocation { std::string_view name; uint64_t offset; };
    std::optional<CodeLocation> codeLocation(uint64_t address) {
        auto mapping = find(address);
        if (!mapping || !(mapping->table.protection & 4)) return {};
        const auto starts = imageStarts();
        auto it = starts.upper_bound(address);
        if (it == starts.begin()) return {};
        auto [base, name] = *std::prev(it);
        uint64_t budget = 4ull << 20;
        const auto image = imageCommands(base, budget);
        for (const auto& segment : image.segments)
            if ((segment.protection & 4) && address >= segment.base && address - segment.base < segment.size)
                return CodeLocation{name, address - base};
        return {};
    }

    uint64_t addressOf(std::string_view path) {
        if (!indexed) indexNames();
        if (auto it = names.find(path); it != names.end()) return it->second;
        auto terminal = trieEntry(aliases, path);
        if (terminal.empty()) return 0;
        auto index = ioswine::leb(terminal);
        if (index >= headers.size()) throw std::runtime_error("invalid shared cache path alias");
        return headers[index];
    }

    // Cache segments refer to different files. Materialize only the command table,
    // exports and initializer lists for the linker. Executable pages stay lazy.
    Image library(uint64_t address, std::vector<uint8_t>& data, uint64_t& budget) {
        auto image = imageCommands(address, budget);
        auto append = [&](uint64_t start, uint64_t length, bool slide) {
            if (length > budget) throw std::runtime_error("cache metadata exceeds budget");
            budget -= length;
            auto offset = data.size();
            data.resize(offset + length);
            read(start, std::span(data).subspan(offset), slide);
            return offset;
        };
        auto& info = image.info;
        if (info.export_size) {
            auto& seg = image.linkedit;
            auto delta = info.export_off - seg.offset;
            if (info.export_off < seg.offset || delta > seg.bytes || info.export_size > seg.bytes - delta)
                throw std::runtime_error("cache exports outside __LINKEDIT");
            info.export_off = uint32_t(append(seg.base + delta, info.export_size, false));
        } else info.export_off = 0;
        for (auto& init : image.initSections)
            init.offset = append(init.offset, init.length, !init.relative);
        return image;
    }
    bool overlaps(uint64_t address, uint64_t length) const {
        return address < limit && address + length > first;
    }
    bool permissions(uint64_t address, unsigned& protection, unsigned& maximum) const {
        auto mapping = find(address);
        if (!mapping || address % kPage) return false;
        auto& m = mapping->table;
        protection = m.protection;
        // A private copy may toggle write access to constant data. Never
        // promote a cache data page to executable or let code become writable.
        maximum = protection & 4 ? protection : m.maxProtection & 3;
        return true;
    }
    bool readPage(uint64_t address, std::span<uint8_t, kPage> page, bool initializerCopy = false) {
        auto mapping = find(address);
        if (!mapping || address % kPage) return false;
        auto& m = mapping->table;
        auto relative = address - m.address;
        mapping->file->read(m.fileOffset + relative, page.data(), page.size());
        auto index = relative / kPage;
        if (index < mapping->slide.count) {
            auto start = mapping->file->get<uint16_t>(m.slideOffset + sizeof(mapping->slide) + index * 2);
            ioswine::dsc::rebase(page, start, mapping->slide.valueAdd, address,
                [&](uint64_t target, unsigned key, uint64_t disc) {
                    if (!auth) throw std::runtime_error("cache requires ARM64e PAC");
                    auto signedValue = auth->sign(target, key, disc);
                    return initializerCopy ? auth->authenticate(signedValue, key, disc) : signedValue;
                });
        }
        return true;
    }
};
} // namespace iuwp
