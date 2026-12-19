#pragma once
#include <functional>
#include <string_view>

namespace iuwp {
struct Mounts;
enum class DesktopLaunch { direct, reuse, exclusive };
bool activateDesktop(const wchar_t* home);
int runDesktop(std::wstring_view title, Mounts paths, std::function<int(const Mounts&)> runGuest,
               bool trace, DesktopLaunch launch);
} // namespace iuwp
