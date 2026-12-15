#include "link.hpp"
#include "files.hpp"
#include <string>

namespace iuwp {
int run(const Image&, Bytes, std::span<const std::string>, const Mounts&);

int launch(const std::wstring& installed, const std::wstring& local, std::string& output) {
    auto bundle = fs::path(installed) / L"Guest";
    auto home = fs::path(local) / L"Data";
    for (auto dir : {L"Documents", L"Library", L"tmp"}) fs::create_directories(home / dir);
    std::ifstream config(fs::path(installed) / L"Executable.txt", std::ios::binary);
    std::string name;
    if (!std::getline(config, name) || name.empty() || name.find_first_of("/\\:") != name.npos ||
        name == "." || name == "..") throw std::runtime_error("invalid bundle executable");
    auto path = bundle / fs::path(std::u8string_view(reinterpret_cast<const char8_t*>(name.data()), name.size()));
    auto file = readImage(path);
    auto image = parse(file, LoadMode::embedded);
    BundleLinker{}.resolve(path, image, file);
    std::vector<std::string> args{std::string(Mounts::app) + name};
    return run(image, file, args, Mounts{home, bundle, &output});
}
} // namespace iuwp
