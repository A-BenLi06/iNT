#pragma once
#include <functional>

namespace iuwp::trust {
class Channel;
using Client = std::function<Channel&()>;
}
