#pragma once
#include <functional>
#include <string_view>

namespace iuwp {
struct Mounts;
int runDesktop(std::wstring_view title, Mounts paths, std::function<int(const Mounts&)> runGuest, bool trace);
} // namespace iuwp
