// Minimal header-only boost/variant.hpp shim implemented on C++20 std::variant
// for WSM's bundled x86sim/dynarmic build on Windows MSVC without external Boost.
#pragma once

#include <memory>
#include <type_traits>
#include <utility>
#include <variant>

namespace boost {

template<typename T>
class recursive_wrapper {
public:
    using type = T;

    recursive_wrapper() : ptr_(std::make_unique<T>()) {}
    recursive_wrapper(const T& v) : ptr_(std::make_unique<T>(v)) {}
    recursive_wrapper(T&& v) : ptr_(std::make_unique<T>(std::move(v))) {}
    recursive_wrapper(const recursive_wrapper& other)
        : ptr_(other.ptr_ ? std::make_unique<T>(*other.ptr_) : nullptr) {}
    recursive_wrapper(recursive_wrapper&&) noexcept = default;

    recursive_wrapper& operator=(const recursive_wrapper& other) {
        if (this != &other) {
            ptr_ = other.ptr_ ? std::make_unique<T>(*other.ptr_) : nullptr;
        }
        return *this;
    }
    recursive_wrapper& operator=(recursive_wrapper&&) noexcept = default;
    recursive_wrapper& operator=(const T& v) {
        ptr_ = std::make_unique<T>(v);
        return *this;
    }
    recursive_wrapper& operator=(T&& v) {
        ptr_ = std::make_unique<T>(std::move(v));
        return *this;
    }

    T& get() { return *ptr_; }
    const T& get() const { return *ptr_; }
    operator T&() { return *ptr_; }
    operator const T&() const { return *ptr_; }

private:
    std::unique_ptr<T> ptr_;
};

template<typename R = void>
struct static_visitor {
    using result_type = R;
};

template<typename... Ts>
class variant : public std::variant<Ts...> {
public:
    using Base = std::variant<Ts...>;
    using Base::Base;
    using Base::operator=;

    int which() const noexcept { return static_cast<int>(this->index()); }
};

namespace detail {
template<typename T>
inline T& unwrap_recursive(T& v) {
    return v;
}
template<typename T>
inline const T& unwrap_recursive(const T& v) {
    return v;
}
template<typename T>
inline T& unwrap_recursive(recursive_wrapper<T>& w) {
    return w.get();
}
template<typename T>
inline const T& unwrap_recursive(const recursive_wrapper<T>& w) {
    return w.get();
}
}  // namespace detail

template<typename Visitor, typename Variant>
decltype(auto) apply_visitor(Visitor&& visitor, Variant&& var) {
    return std::visit(
        [&visitor](auto&& alt) -> decltype(auto) {
            return visitor(detail::unwrap_recursive(alt));
        },
        std::forward<Variant>(var));
}

template<typename T, typename... Ts>
T* get(variant<Ts...>* v) noexcept {
    if (!v) return nullptr;
    auto* base = static_cast<std::variant<Ts...>*>(v);
    if constexpr ((std::is_same_v<T, Ts> || ...)) {
        return std::get_if<T>(base);
    } else if constexpr ((std::is_same_v<recursive_wrapper<T>, Ts> || ...)) {
        auto* w = std::get_if<recursive_wrapper<T>>(base);
        return w ? &w->get() : nullptr;
    } else {
        return nullptr;
    }
}

template<typename T, typename... Ts>
const T* get(const variant<Ts...>* v) noexcept {
    if (!v) return nullptr;
    const auto* base = static_cast<const std::variant<Ts...>*>(v);
    if constexpr ((std::is_same_v<T, Ts> || ...)) {
        return std::get_if<T>(base);
    } else if constexpr ((std::is_same_v<recursive_wrapper<T>, Ts> || ...)) {
        auto* w = std::get_if<recursive_wrapper<T>>(base);
        return w ? &w->get() : nullptr;
    } else {
        return nullptr;
    }
}

template<typename T, typename... Ts>
T& get(variant<Ts...>& v) {
    auto& base = static_cast<std::variant<Ts...>&>(v);
    if constexpr ((std::is_same_v<T, Ts> || ...)) {
        return std::get<T>(base);
    } else {
        return std::get<recursive_wrapper<T>>(base).get();
    }
}

template<typename T, typename... Ts>
const T& get(const variant<Ts...>& v) {
    const auto& base = static_cast<const std::variant<Ts...>&>(v);
    if constexpr ((std::is_same_v<T, Ts> || ...)) {
        return std::get<T>(base);
    } else {
        return std::get<recursive_wrapper<T>>(base).get();
    }
}

}  // namespace boost
