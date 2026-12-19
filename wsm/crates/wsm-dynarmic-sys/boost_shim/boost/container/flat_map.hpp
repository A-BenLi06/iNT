// Minimal header-only boost/container/flat_map.hpp shim for WSM's bundled x86sim/dynarmic build.
#pragma once

#include <functional>
#include <map>
#include <memory>
#include <set>
#include <utility>

namespace boost::container {

template<typename K, typename V, typename Compare = std::less<K>, typename Alloc = std::allocator<std::pair<const K, V>>>
class flat_map : public std::map<K, V, Compare, Alloc> {
public:
    using Base = std::map<K, V, Compare, Alloc>;
    using Base::Base;
    void reserve(std::size_t) {}
    void shrink_to_fit() {}
};

}  // namespace boost::container
