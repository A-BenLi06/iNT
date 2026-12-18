// The trusted sysroot supplies an IM4P containing a version 2 static trust
// cache. The firmware tool checks its digest against the supplied manifest.
static std::shared_ptr<const std::vector<uint8_t>> readBootTrustCache(const fs::path& root) {
    auto path = root / "StaticTrustCache";
    if (!fs::exists(path)) return {};
    auto invalid = std::runtime_error("invalid static trust cache");
    inbox::Entry input;
    LARGE_INTEGER size{};
    if (!openMountedImage(path, input) || !GetFileSizeEx(input.handle, &size) ||
        size.QuadPart < 24 || size.QuadPart > (16 << 20)) throw invalid;
    std::vector<uint8_t> bytes(size_t(size.QuadPart));
    DWORD n;
    if (!ReadFile(input.handle, bytes.data(), DWORD(bytes.size()), &n, nullptr) || n != bytes.size())
        throw invalid;
    auto take = [&](Bytes& data, uint8_t tag) {
        if (data.size() < 2 || data[0] != tag) throw invalid;
        size_t len = data[1];
        data = data.subspan(2);
        if (len >= 128) {
            size_t digits = len - 128;
            if (!digits || digits > 4 || digits > data.size() || !data[0]) throw invalid;
            len = 0;
            for (auto b : data.first(digits)) len = len * 256 + b;
            if (len < 128) throw invalid;
            data = data.subspan(digits);
        }
        if (len > data.size()) throw invalid;
        auto value = data.first(len);
        data = data.subspan(len);
        return value;
    };
    Bytes rest = bytes;
    auto wrapper = take(rest, 0x30);
    if (!rest.empty()) throw invalid;
    for (std::string_view expected : {"IM4P", "trst", "1"}) {
        auto text = take(wrapper, 0x16);
        if (text.size() != expected.size() || std::memcmp(text.data(), expected.data(), text.size())) throw invalid;
    }
    auto payload = take(wrapper, 4);
    if (!wrapper.empty() || payload.size() < 24 || field<uint32_t>(payload.data()) != 2 ||
        payload.size() != 24 + 24ull * field<uint32_t>(payload.data() + 20)) throw invalid;
    return std::make_shared<const std::vector<uint8_t>>(payload.begin() + 24, payload.end());
}

static Mounts::Signing bootSigning(Bytes file, const std::shared_ptr<const std::vector<uint8_t>>& cache) {
    auto sig = codesign::signature(file);
    if (!sig || !signedRange(file, sig->dataoff, sig->datasize)) return {};
    auto cd = codesign::directory(file.subspan(sig->dataoff, sig->datasize));
    // signedRange validated the bounded identifier and every covered page.
    auto id = reinterpret_cast<const char*>(cd.data() + codesign::be32(cd.data() + 20));
    constexpr uint32_t signedCode = 0x20000000, platform = 0x04000000, valid = 1;
    Mounts::Signing result{signedCode | (codesign::be32(cd.data() + 12) & 2u), id};
    if (!cache) return result;
    uint8_t digest[32];
    if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, const_cast<PUCHAR>(cd.data()),
                   ULONG(cd.size()), digest, sizeof digest) < 0)
        throw std::runtime_error("cannot hash guest CodeDirectory");
    for (size_t i = 0; i < cache->size(); i += 24) {
        if ((*cache)[i + 20] == cd[37] && !std::memcmp(cache->data() + i, digest, 20)) {
            result.flags |= platform | valid;
            break;
        }
    }
    return result;
}
