// The last N of something, in order, in memory taken once: a full ring loses its oldest. Pure, no system header.
#pragma once
#include <array>
#include <cstddef>

namespace pm {

template <class T, size_t N> class Ring {
public:
    static constexpr size_t kMost = N;
    size_t size() const { return count_; }
    bool empty() const { return !count_; }
    bool full() const { return count_ == N; }
    T& operator[](size_t i) { return at_[(first_ + i) % N]; }   // 0 = the oldest
    const T& operator[](size_t i) const { return at_[(first_ + i) % N]; }
    T& front() { return (*this)[0]; }
    const T& front() const { return (*this)[0]; }
    T& back() { return (*this)[count_ - 1]; }
    const T& back() const { return (*this)[count_ - 1]; }
    T& push(const T& v) { if (full()) pop(); T& to = at_[(first_ + count_++) % N]; to = v; return to; }
    void pop() { first_ = (first_ + 1) % N; --count_; }   // the oldest
    void clear() { first_ = count_ = 0; }
    template <class Is> T* find(Is&& is) { for (size_t i = 0; i < count_; ++i) if (is((*this)[i])) return &(*this)[i]; return nullptr; }

    template <class R, class V> struct Iter {
        R* ring; size_t i;
        V& operator*() const { return (*ring)[i]; }
        Iter& operator++() { ++i; return *this; }
        bool operator!=(const Iter& o) const { return i != o.i; }
    };
    auto begin() { return Iter<Ring, T>{ this, 0 }; }
    auto end() { return Iter<Ring, T>{ this, count_ }; }
    auto begin() const { return Iter<const Ring, const T>{ this, 0 }; }
    auto end() const { return Iter<const Ring, const T>{ this, count_ }; }

private:
    std::array<T, N> at_{};
    size_t first_ = 0, count_ = 0;
};

}  // namespace pm
