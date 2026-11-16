#pragma once
#include <windows.h>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace nthmem {

#ifdef NTH_MEMORY_TESTING
// Observe still-allocated memory after wiping, never read freed memory in tests.
inline void (*onWipedAllocation)(const void*, std::size_t) = nullptr;
#endif

inline void WipeAllocation(void* data, std::size_t bytes) noexcept {
    SecureZeroMemory(data, bytes);
#ifdef NTH_MEMORY_TESTING
    if (onWipedAllocation) onWipedAllocation(data, bytes);
#endif
}

template<class T> struct Allocator {
    using value_type = T;
    using is_always_equal = std::true_type;
    using propagate_on_container_move_assignment = std::true_type;
    Allocator() noexcept = default;
    template<class U> Allocator(const Allocator<U>&) noexcept {}
    T* allocate(std::size_t count) { return std::allocator<T>{}.allocate(count); }
    void deallocate(T* data, std::size_t count) noexcept {
        if (data) {
            WipeAllocation(data, count * sizeof(T));
        }
        std::allocator<T>{}.deallocate(data, count);
    }
};
template<class T, class U> bool operator==(Allocator<T>, Allocator<U>) { return true; }
template<class T, class U> bool operator!=(Allocator<T>, Allocator<U>) { return false; }

// The allocator wipes retired allocations, including during growth. Keep even
// short secrets on the heap so growth cannot leave an old inline-string copy.
template<class C> class BasicString : public std::basic_string<C, std::char_traits<C>, Allocator<C>> {
    using Base = std::basic_string<C, std::char_traits<C>, Allocator<C>>;
    using View = std::basic_string_view<C>;
public:
    BasicString() { Base::reserve(32); }
    BasicString(View value) : BasicString() {
        if (!value.empty()) Base::assign(value.data(), value.size());
    }
    BasicString(const C* value) : BasicString(View(value)) {}
    BasicString(std::size_t count, C value) : BasicString() { Base::assign(count, value); }
    template<class A> BasicString(const std::basic_string<C, std::char_traits<C>, A>& value)
        : BasicString(View(value.data(), value.size())) {}
    BasicString(const BasicString& value) : BasicString(value.view()) {}
    BasicString(BasicString&& value) noexcept : Base(std::move(value)) { value.clear(); }
    ~BasicString() { clear(); }
    BasicString& operator=(View value) {
        BasicString replacement(value);
        Base::swap(replacement);
        return *this;
    }
    BasicString& operator=(const C* value) { return *this = View(value); }
    template<class A> BasicString& operator=(const std::basic_string<C, std::char_traits<C>, A>& value) {
        return *this = View(value.data(), value.size());
    }
    BasicString& operator=(const BasicString& value) { return *this = value.view(); }
    BasicString& operator=(BasicString&& value) noexcept {
        if (this != &value) {
            clear();
            Base::operator=(std::move(value));
            value.clear();
        }
        return *this;
    }
    View view() const noexcept { return {Base::data(), Base::size()}; }
    void push_back(C value) { if (Base::capacity() < 32) Base::reserve(32); Base::push_back(value); }
    BasicString& append(const C* value, std::size_t count) {
        if (!count) return *this;
        if (Base::capacity() < 32) Base::reserve(32);
        Base::append(value, count); return *this;
    }
    BasicString& operator+=(View value) { return append(value.data(), value.size()); }
    BasicString& operator+=(C value) { push_back(value); return *this; }
    void resize(std::size_t count, C value = C{}) {
        if (count && Base::capacity() < 32) Base::reserve(32);
        Base::resize(count, value);
    }
    void clear() noexcept {
        // Resize within existing capacity: no allocation, and also erase tails
        // left by shortening a string. Covers the moved-from inline buffer too.
        Base::resize(Base::capacity(), C{});
        SecureZeroMemory(Base::data(), (Base::size() + 1) * sizeof(C));
        Base::clear();
    }
    BasicString substr(std::size_t pos = 0, std::size_t count = Base::npos) const {
        return BasicString(view().substr(pos, count));
    }
};
using String = BasicString<char>;
using WideString = BasicString<wchar_t>;
using Bytes = std::vector<std::uint8_t, Allocator<std::uint8_t>>;

template<class T> class ScopedWipe {
    T& value_;
public:
    explicit ScopedWipe(T& value) : value_(value) {}
    ScopedWipe(const ScopedWipe&) = delete;
    ~ScopedWipe() { SecureZeroMemory(value_.data(), value_.size() * sizeof(typename T::value_type)); }
};
} // namespace nthmem
