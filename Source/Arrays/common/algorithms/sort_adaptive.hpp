#ifndef FIZMO_ARRAYS_ALGORITHMS_SORT_ADAPTIVE_HPP
#define FIZMO_ARRAYS_ALGORITHMS_SORT_ADAPTIVE_HPP

#include "sort_integer.hpp"

namespace fizmo {
namespace arrays {
namespace algo {

static constexpr std::size_t kAdaptiveMinSize = 32;
static constexpr std::size_t kAdaptiveRunDivisor = 128;
static constexpr std::size_t kAdaptiveRadixRuns = 16;
static constexpr std::size_t kCountingSlack = 256;

template <typename T, typename Cmp>
struct stability_irrelevant : std::integral_constant<bool,
    (std::is_integral<T>::value || std::is_enum<T>::value || std::is_pointer<T>::value) &&
    (std::is_same<Cmp, Less>::value || std::is_same<Cmp, Greater>::value)> {};

template <typename T, typename Cmp>
inline std::size_t upper_bound_index(const T* a, std::size_t n, const T& v, Cmp& comp) {
    std::size_t lo = 0;
    while (n > 0) {
        const std::size_t h = n / 2;
        if (comp(v, a[lo + h])) n = h;
        else { lo += h + 1; n -= h + 1; }
    }
    return lo;
}

template <typename T, typename Cmp>
inline std::size_t lower_bound_index(const T* a, std::size_t n, const T& v, Cmp& comp) {
    std::size_t lo = 0;
    while (n > 0) {
        const std::size_t h = n / 2;
        if (comp(a[lo + h], v)) { lo += h + 1; n -= h + 1; }
        else n = h;
    }
    return lo;
}

template <typename T, typename Cmp>
inline void merge_high_with_buffer(T* a, std::size_t mid, std::size_t n, T* buf, Cmp& comp) {
    const std::size_t r = n - mid;
    detail::construct_move_n(buf, a + mid, r);
    std::size_t i = mid, j = r, k = n;
    while (i > 0 && j > 0) {
        if (comp(buf[j - 1], a[i - 1])) a[--k] = static_cast<T&&>(a[--i]);
        else a[--k] = static_cast<T&&>(buf[--j]);
    }
    while (j > 0) a[--k] = static_cast<T&&>(buf[--j]);
    detail::destroy_n(buf, r);
}

template <typename T, typename Cmp>
inline void merge_adjacent(T* a, std::size_t mid, std::size_t n, T* buf, Cmp& comp) {
    if (mid == 0 || mid == n) return;
    if (!comp(a[mid], a[mid - 1])) return;
    const std::size_t lo = upper_bound_index(a, mid, a[mid], comp);
    const std::size_t hi = mid + lower_bound_index(a + mid, n - mid, a[mid - 1], comp);
    T* base = a + lo;
    const std::size_t m = mid - lo;
    const std::size_t len = hi - lo;
    if (m <= len - m) merge_with_buffer(base, m, len, buf, comp);
    else merge_high_with_buffer(base, m, len, buf, comp);
}

template <bool Strict, typename T, typename Cmp>
inline std::size_t next_run(T* a, std::size_t start, std::size_t n, Cmp& comp) {
    std::size_t end = start + 1;
    if (end < n && comp(a[end], a[start])) {
        while (end + 1 < n && (Strict ? comp(a[end + 1], a[end]) : !comp(a[end], a[end + 1]))) ++end;
        ++end;
        detail::reverse_n(a + start, end - start);
    }
    while (end < n && !comp(a[end], a[end - 1])) ++end;
    return end;
}

template <typename T, typename Cmp>
inline void merge_runs(T* a, std::size_t* ends, std::size_t runs, T* buf, Cmp& comp) {
    while (runs > 1) {
        std::size_t out = 0;
        std::size_t start = 0;
        for (std::size_t r = 0; r < runs; r += 2) {
            if (r + 1 < runs) {
                merge_adjacent(a + start, ends[r] - start, ends[r + 1] - start, buf, comp);
                ends[out++] = ends[r + 1];
                start = ends[r + 1];
            } else {
                ends[out++] = ends[r];
                start = ends[r];
            }
        }
        runs = out;
    }
}

template <bool Strict, typename T, typename Cmp, typename Base>
inline bool sort_presorted(T* a, std::size_t n, Cmp& comp, std::size_t max_runs, Base base) {
    detail::TempBuffer<std::size_t> ends_buf(max_runs);
    std::size_t* ends = ends_buf.data();
    std::size_t runs = 0;
    std::size_t start = 0;
    while (start < n) {
        if (runs == max_runs) {
            const std::size_t p = ends[0];
            if (p < n / 2) return false;
            base(a + p, n - p);
            detail::TempBuffer<T> buf(n / 2 + 1);
            merge_adjacent(a, p, n, buf.data(), comp);
            return true;
        }
        start = next_run<Strict>(a, start, n, comp);
        ends[runs++] = start;
    }
    if (runs == 1) return true;
    detail::TempBuffer<T> buf(n / 2 + 1);
    merge_runs(a, ends, runs, buf.data(), comp);
    return true;
}

template <typename T>
inline typename std::enable_if<std::is_integral<T>::value && !std::is_same<T, bool>::value, bool>::type
try_counting_sort(T* a, std::size_t n, bool descending) {
    T lo = a[0], hi = a[0];
    for (std::size_t i = 1; i < n; ++i) { if (a[i] < lo) lo = a[i]; else if (hi < a[i]) hi = a[i]; }
    using UT = typename std::make_unsigned<T>::type;
    const unsigned long long span = static_cast<unsigned long long>(static_cast<UT>(static_cast<UT>(hi) - static_cast<UT>(lo)));
    if (span > 2ull * n + kCountingSlack) return false;
    counting_sort(a, n, descending);
    return true;
}

template <typename T>
inline typename std::enable_if<!(std::is_integral<T>::value && !std::is_same<T, bool>::value), bool>::type
try_counting_sort(T*, std::size_t, bool) { return false; }

template <typename T, typename Cmp>
inline void unstable_base_sort(T* a, std::size_t n, Cmp comp) {
    if (radix_eligible<T, Cmp>::value && n >= kRadixSortThreshold && try_counting_sort(a, n, std::is_same<Cmp, Greater>::value)) return;
    fast_sort(a, n, comp);
}

template <typename T, typename Cmp>
inline void stable_base_sort(T* a, std::size_t n, Cmp comp) {
    if (stability_irrelevant<T, Cmp>::value) unstable_base_sort(a, n, comp);
    else fast_stable_sort(a, n, comp);
}

template <typename T, typename Cmp>
inline std::size_t adaptive_run_budget(std::size_t n) {
    if (radix_eligible<T, Cmp>::value) return kAdaptiveRadixRuns;
    const std::size_t b = n / kAdaptiveRunDivisor;
    return b < 4 ? 4 : b;
}

template <typename T, typename Cmp>
inline void auto_sort(T* a, std::size_t n, Cmp comp) {
    if (n < 2) return;
    if (n <= kAdaptiveMinSize) { insertion_sort(a, n, comp); return; }
    if (sort_presorted<false>(a, n, comp, adaptive_run_budget<T, Cmp>(n), [&](T* p, std::size_t m) { unstable_base_sort(p, m, comp); })) return;
    unstable_base_sort(a, n, comp);
}

template <typename T, typename Cmp>
inline void auto_stable_sort(T* a, std::size_t n, Cmp comp) {
    if (stability_irrelevant<T, Cmp>::value) { auto_sort(a, n, comp); return; }
    if (n < 2) return;
    if (n <= kAdaptiveMinSize) { insertion_sort(a, n, comp); return; }
    if (sort_presorted<true>(a, n, comp, adaptive_run_budget<T, Cmp>(n), [&](T* p, std::size_t m) { stable_base_sort(p, m, comp); })) return;
    stable_base_sort(a, n, comp);
}

template <typename T, typename Cmp>
inline void unstable_sort(T* a, std::size_t n, Cmp comp) { fast_sort(a, n, comp); }

template <typename T, typename Cmp>
inline void sort_unstable(T* a, std::size_t n, Cmp comp) { fast_sort(a, n, comp); }

} // namespace algo
} // namespace arrays
} // namespace fizmo

#endif // FIZMO_ARRAYS_ALGORITHMS_SORT_ADAPTIVE_HPP
