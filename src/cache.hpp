#pragma once
#include "image.hpp"
#include "../third_party/ioswine/dsc.hpp"
#include <array>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>

namespace iuwp {
class SharedCache {
    struct File {
        std::ifstream input;
        uint64_t length;
        explicit File(const std::filesystem::path& path) : input(path, std::ios::binary | std::ios::ate) {
            auto size = input.tellg();
            if (size < 0) throw std::runtime_error("cannot open dyld shared cache file");
            length = uint64_t(size);
        }
        void bounds(uint64_t pos, uint64_t lengthNeeded) const {
            if (pos > length || lengthNeeded > length - pos)
                throw std::runtime_error("dyld shared cache range outside file");
        }
        void read(uint64_t pos, void* dest, size_t count) {
            bounds(pos, count);
            if (!input.seekg(std::streamoff(pos)).read(static_cast<char*>(dest), std::streamsize(count)))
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

public:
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
            mapFile(files.emplace_back(subpath), &sub);
        }
    }

    uint64_t base() const { return first; }
    bool overlaps(uint64_t address, uint64_t length) const {
        return address < limit && address + length > first;
    }
    bool readPage(uint64_t address, unsigned access, std::span<uint8_t, kPage> page,
                  unsigned& protection) {
        auto mapping = find(address);
        if (!mapping || address % kPage) return false;
        auto& m = mapping->table;
        protection = m.protection;
        if ((protection & access) != access) return false;
        auto relative = address - m.address;
        mapping->file->read(m.fileOffset + relative, page.data(), page.size());
        auto index = relative / kPage;
        if (index < mapping->slide.count) {
            auto start = mapping->file->get<uint16_t>(m.slideOffset + sizeof(mapping->slide) + index * 2);
            ioswine::dsc::rebase(page, start, mapping->slide.valueAdd);
        }
        return true;
    }
};
} // namespace iuwp
