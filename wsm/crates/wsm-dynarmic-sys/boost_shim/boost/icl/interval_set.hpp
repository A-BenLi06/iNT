// Minimal header-only boost/icl/interval_set.hpp shim for WSM's bundled x86sim/dynarmic build.
#pragma once

#include <algorithm>
#include <cstdint>
#include <vector>

namespace boost::icl {

template<typename T>
class discrete_interval {
public:
    discrete_interval() : first_(1), last_(0) {}
    discrete_interval(T lo, T hi) : first_(lo), last_(hi) {}

    static discrete_interval closed(T lo, T hi) { return discrete_interval(lo, hi); }
    static discrete_interval right_open(T lo, T hi) {
        if (hi <= lo) return discrete_interval();
        return discrete_interval(lo, static_cast<T>(hi - 1));
    }

    T lower() const { return first_; }
    T upper() const { return last_; }
    bool empty() const { return last_ < first_; }

private:
    T first_;
    T last_;
};

template<typename T>
inline T first(const discrete_interval<T>& iv) {
    return iv.lower();
}

template<typename T>
inline T last(const discrete_interval<T>& iv) {
    return iv.upper();
}

template<typename T>
inline bool intersects(const discrete_interval<T>& a, const discrete_interval<T>& b) {
    if (a.empty() || b.empty()) return false;
    return !(a.upper() < b.lower() || b.upper() < a.lower());
}

template<typename T>
class interval_set {
public:
    using interval_type = discrete_interval<T>;
    using iterator = typename std::vector<interval_type>::iterator;
    using const_iterator = typename std::vector<interval_type>::const_iterator;

    interval_set() = default;
    explicit interval_set(const interval_type& iv) { add(iv); }

    void clear() { intervals_.clear(); }
    bool empty() const { return intervals_.empty(); }
    std::size_t iterative_size() const { return intervals_.size(); }

    void add(const interval_type& iv) {
        if (iv.empty()) return;
        intervals_.push_back(iv);
        std::sort(intervals_.begin(), intervals_.end(), [](const auto& a, const auto& b) {
            return a.lower() < b.lower();
        });
        std::vector<interval_type> merged;
        merged.reserve(intervals_.size());
        for (const auto& cur : intervals_) {
            if (merged.empty()) {
                merged.push_back(cur);
            } else {
                auto& back = merged.back();
                if (cur.lower() <= back.upper() ||
                    (back.upper() < ~T{0} && cur.lower() == static_cast<T>(back.upper() + 1))) {
                    const T hi = std::max(back.upper(), cur.upper());
                    back = interval_type::closed(back.lower(), hi);
                } else {
                    merged.push_back(cur);
                }
            }
        }
        intervals_ = std::move(merged);
    }

    interval_set& operator+=(const interval_type& iv) {
        add(iv);
        return *this;
    }

    iterator begin() { return intervals_.begin(); }
    iterator end() { return intervals_.end(); }
    const_iterator begin() const { return intervals_.begin(); }
    const_iterator end() const { return intervals_.end(); }

private:
    std::vector<interval_type> intervals_;
};

template<typename T>
inline bool intersects(const interval_set<T>& set, const discrete_interval<T>& iv) {
    if (iv.empty()) return false;
    for (const auto& cur : set) {
        if (intersects(cur, iv)) return true;
    }
    return false;
}

}  // namespace boost::icl
