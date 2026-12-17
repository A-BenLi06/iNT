#include "../src/codesign.hpp"
#include <filesystem>
#include <fstream>
#include <iostream>

int wmain(int argc, wchar_t** argv) {
    if (argc != 2) return 1;
    std::ifstream in(std::filesystem::path(argv[1]), std::ios::binary | std::ios::ate);
    auto size = in.tellg();
    if (size <= 0 || size > std::streamoff(iuwp::maxMapped)) return 2;
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    if (!in.seekg(0).read(reinterpret_cast<char*>(bytes.data()), size)) return 3;
    iuwp::Bytes image(bytes);
    auto sig = iuwp::codesign::signature(image);
    if (!sig) return 4;
    auto start = sig->dataoff, length = sig->datasize;
    auto check = [&] { return iuwp::signedRange(image, start, length); };
    if (check() != start) return 5;
    if (iuwp::signedRange(image, uint64_t(start) + (1ull << 32), length) ||
        iuwp::signedRange(image, start, length - 1) ||
        iuwp::signedRange(image.first(start + length - 1), start, length)) return 6;
    auto cd = iuwp::codesign::directory(image.subspan(start, length));
    auto base = static_cast<size_t>(cd.data() - bytes.data());
    auto hashes = base + iuwp::codesign::be32(cd.data() + 16);
    auto flip = [&](size_t pos) {
        bytes.at(pos) ^= 1;
        auto rejected = !check();
        bytes.at(pos) ^= 1;
        if (!rejected) std::cerr << "Accepted change at byte " << pos << '\n';
        return rejected;
    };
    // Data from every page, including the unpadded last one, and each digest.
    auto page = 1u << cd[39];
    for (size_t offset = 0; offset < start; offset += page)
        if (!flip(std::min<size_t>(start, offset + page) - 1) ||
            !flip(hashes + offset / page * 32)) return 7;
    if (!flip(0) || !flip(4) || !flip(16) || !flip(start) || !flip(start + 8) ||
        !flip(start + 16) || !flip(base) || !flip(base + 16) || !flip(base + 24) ||
        !flip(base + 28) || !flip(base + 32) || !flip(base + 36) || !flip(base + 37) ||
        !flip(base + 39)) return 8;
    if (iuwp::codesign::be32(cd.data() + 8) >= 0x20100 && !flip(base + 44)) return 9;
    if (check() != start) return 10;
    std::cout << "Verified " << start << " bytes in " << iuwp::codesign::be32(cd.data() + 28)
              << " SHA-256 slots and rejected corrupt copies\n";
    return 0;
}
