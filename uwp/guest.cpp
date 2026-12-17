#include "link.hpp"
#include "files.hpp"
#include "sysroot.hpp"
#include <string>
#include <utility>

namespace iuwp {
int run(const Image&, Bytes, std::span<const std::string>, const Mounts&);

int launch(const std::wstring& installed, const std::wstring& local,
           const std::wstring& cache, std::string& output, Display display, Present present,
           PollPointer pollPointer) {
    auto bundle = fs::path(installed) / L"Guest";
    auto home = fs::path(local) / L"Data";
    for (auto dir : {L"Documents", L"Library", L"tmp"}) fs::create_directories(home / dir);
    std::ifstream config(fs::path(installed) / L"Executable.txt", std::ios::binary);
    std::string name;
    if (!std::getline(config, name) || name.empty() || name.find_first_of("/\\:") != name.npos ||
        name == "." || name == "..") throw std::runtime_error("invalid bundle executable");
    auto path = bundle / fs::path(std::u8string_view(reinterpret_cast<const char8_t*>(name.data()), name.size()));
    auto file = readImage(path);
    Mounts paths{home, bundle, &output};
    std::ifstream identifier(fs::path(installed) / L"BundleID.txt", std::ios::binary);
    if (!std::getline(identifier, paths.bundleIdentifier) || paths.bundleIdentifier.empty())
        throw std::runtime_error("missing bundle identifier");
    paths.display = display;
    paths.present = std::move(present);
    paths.pollPointer = std::move(pollPointer);
    paths.executableName = std::string(Mounts::app) + name;
    auto root = fs::path(cache) / L"SystemRoot";
    bool dynamic = fs::exists(root);
    auto image = parse(file, dynamic ? LoadMode::dynamic : LoadMode::embedded);
    if (dynamic) {
        paths.sysroot = root;
        paths.executable = path;
        // Loading UIKit and starting its first scene takes substantially
        // more guest execution than a short Foundation client.
        paths.timeoutMs = 180000;
        paths.instructionLimit = 400'000'000;
        paths.interactive = true;
        prepareSystem(image, file, paths);
    } else {
        BundleLinker{}.resolve(path, image, file);
    }
    std::vector<std::string> args{paths.executableName};
    std::ifstream arguments(fs::path(installed) / L"Arguments.bin", std::ios::binary);
    for (std::string value; std::getline(arguments, value, '\0');) args.push_back(value);
    return run(image, file, args, paths);
}
} // namespace iuwp
