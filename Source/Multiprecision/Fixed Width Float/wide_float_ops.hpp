#ifndef FIZMO_MULTIPRECISION_WIDE_FLOAT_OPS_HPP
#define FIZMO_MULTIPRECISION_WIDE_FLOAT_OPS_HPP

#include <cstddef>
#include <cstdint>
#include <cmath>
#include <vector>
#include <utility>
#include "../Fixed Width int/integer.hpp"
#include "../limb_kernels.hpp"

#ifndef FIZMO_WIDE_FLOAT_FAST
#define FIZMO_WIDE_FLOAT_FAST 1
#endif

#if !defined(FIZMO_NO_ASM_MUL) && (defined(__x86_64__) || defined(_M_X64))
#define FIZMO_WMATH_ADC 1
#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#else
#include <x86intrin.h>
#endif // _MSC_VER
#endif // FIZMO_NO_ASM_MUL

#ifndef FIZMO_WIDE_DIV_NEWTON_LIMBS
#define FIZMO_WIDE_DIV_NEWTON_LIMBS 512
#endif

#ifndef FIZMO_WIDE_RECIP_NEWTON_LIMBS
#define FIZMO_WIDE_RECIP_NEWTON_LIMBS 128
#endif

#if defined(__clang__)
#define FIZMO_WIDE_UNROLL _Pragma("unroll")
#elif defined(__GNUC__)
#define FIZMO_WIDE_UNROLL _Pragma("GCC unroll 16")
#else
#define FIZMO_WIDE_UNROLL
#endif

namespace fizmo {
namespace multiprecision {
namespace fdetail {

template <std::size_t TB, std::size_t MB>
struct wide_format {
    static constexpr bool value = FIZMO_WIDE_FLOAT_FAST && TB >= 128 && TB % 64 == 0 && TB - MB <= 62 && MB >= 64;
};

namespace wmath {

inline void mul64(std::uint64_t a, std::uint64_t b, std::uint64_t& hi, std::uint64_t& lo) noexcept {
    mdetail::mul_wide64(a, b, hi, lo);
}

inline std::uint64_t div_2by1(std::uint64_t hi, std::uint64_t lo, std::uint64_t d, std::uint64_t& rem) noexcept {
#if !defined(FIZMO_NO_ASM_MUL) && (defined(__GNUC__) || defined(__clang__)) && defined(__x86_64__)
    std::uint64_t q, r;
    __asm__ __volatile__("divq %4" : "=a"(q), "=d"(r) : "a"(lo), "d"(hi), "rm"(d) : "cc");
    rem = r;
    return q;
#else
    if (d <= 0xFFFFFFFFull) {
        std::uint64_t cur = (hi << 32) | (lo >> 32);
        const std::uint64_t qh = cur / d;
        cur -= qh * d;
        cur = (cur << 32) | (lo & 0xFFFFFFFFull);
        const std::uint64_t ql = cur / d;
        rem = cur - ql * d;
        return (qh << 32) | ql;
    }
    std::uint64_t q = 0, r = hi;
    for (int i = 63; i >= 0; --i) {
        const bool top = (r >> 63) != 0;
        r = (r << 1) | ((lo >> i) & 1u);
        if (top || r >= d) { r -= d; q |= std::uint64_t(1) << i; }
    }
    rem = r;
    return q;
#endif // FIZMO_NO_ASM_MUL
}

inline std::uint64_t div_small(std::uint64_t* r, const std::uint64_t* a, std::size_t n, std::uint64_t d) noexcept {
    if (n < 3) {
        std::uint64_t rem = 0;
        for (std::size_t i = n; i-- > 0;) r[i] = div_2by1(rem, a[i], d, rem);
        return rem;
    }
    const unsigned sh = static_cast<unsigned>(clz64(d));
    const std::uint64_t dn = d << sh;
    std::uint64_t junk;
    const std::uint64_t inv = div_2by1(~dn, ~std::uint64_t(0), dn, junk);
    std::uint64_t rr = (sh == 0) ? 0 : (a[n - 1] >> (64 - sh));
    for (std::size_t i = n; i-- > 0;) {
        const std::uint64_t cur = a[i];
        const std::uint64_t nlo = (sh == 0) ? cur : ((cur << sh) | ((i > 0) ? (a[i - 1] >> (64 - sh)) : 0));
        std::uint64_t q1, q0;
        mul64(inv, rr, q1, q0);
        const std::uint64_t t0 = q0 + nlo;
        q1 += rr + 1 + ((t0 < q0) ? 1u : 0u);
        q0 = t0;
        std::uint64_t rm = nlo - q1 * dn;
        if (rm > q0) { --q1; rm += dn; }
        if (rm >= dn) { ++q1; rm -= dn; }
        r[i] = q1;
        rr = rm;
    }
    return rr >> sh;
}

inline long long top_bit(const std::uint64_t* a, std::size_t n) noexcept {
    for (std::size_t i = n; i-- > 0;) {
        if (a[i]) return static_cast<long long>(i * 64) + 63 - clz64(a[i]);
    }
    return -1;
}

inline bool is_zero(const std::uint64_t* a, std::size_t n) noexcept {
    for (std::size_t i = 0; i < n; ++i) if (a[i]) return false;
    return true;
}

inline bool get_bit(const std::uint64_t* a, std::size_t n, long long i) noexcept {
    if (i < 0) return false;
    const std::size_t w = static_cast<std::size_t>(i) / 64;
    return w < n && ((a[w] >> (static_cast<std::size_t>(i) % 64)) & 1u) != 0;
}

inline bool any_below(const std::uint64_t* a, std::size_t n, long long bits) noexcept {
    if (bits <= 0) return false;
    const std::size_t full = static_cast<std::size_t>(bits) / 64;
    const std::size_t rest = static_cast<std::size_t>(bits) % 64;
    for (std::size_t i = 0; i < full && i < n; ++i) if (a[i]) return true;
    if (rest && full < n && (a[full] & ((std::uint64_t(1) << rest) - 1u))) return true;
    return false;
}

inline void shl(std::uint64_t* a, std::size_t n, std::size_t s) noexcept {
    if (s == 0) return;
    const std::size_t w = s / 64, b = s % 64;
    for (std::size_t i = n; i-- > 0;) {
        std::uint64_t v = 0;
        if (i >= w) {
            v = a[i - w] << b;
            if (b && i >= w + 1) v |= a[i - w - 1] >> (64 - b);
        }
        a[i] = v;
    }
}

inline void shr(std::uint64_t* a, std::size_t n, std::size_t s) noexcept {
    if (s == 0) return;
    const std::size_t w = s / 64, b = s % 64;
    for (std::size_t i = 0; i < n; ++i) {
        std::uint64_t v = 0;
        if (i + w < n) {
            v = a[i + w] >> b;
            if (b && i + w + 1 < n) v |= a[i + w + 1] << (64 - b);
        }
        a[i] = v;
    }
}

inline void add_one(std::uint64_t* a, std::size_t n) noexcept {
    for (std::size_t i = 0; i < n; ++i) { if (++a[i] != 0) return; }
}

inline void add(std::uint64_t* r, const std::uint64_t* a, const std::uint64_t* b, std::size_t n) noexcept {
#if defined(FIZMO_WMATH_ADC)
    unsigned char c = 0;
    for (std::size_t i = 0; i < n; ++i) {
        unsigned long long t;
        c = _addcarry_u64(c, a[i], b[i], &t);
        r[i] = t;
    }
#else
    std::uint64_t c = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const std::uint64_t s = a[i] + c;
        const std::uint64_t c1 = s < c ? 1u : 0u;
        r[i] = s + b[i];
        c = c1 + (r[i] < s ? 1u : 0u);
    }
#endif // FIZMO_WMATH_ADC
}

inline void sub(std::uint64_t* r, const std::uint64_t* a, const std::uint64_t* b, std::size_t n) noexcept {
#if defined(FIZMO_WMATH_ADC)
    unsigned char c = 0;
    for (std::size_t i = 0; i < n; ++i) {
        unsigned long long t;
        c = _subborrow_u64(c, a[i], b[i], &t);
        r[i] = t;
    }
#else
    std::uint64_t br = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const std::uint64_t d = a[i] - b[i];
        const std::uint64_t b1 = a[i] < b[i] ? 1u : 0u;
        r[i] = d - br;
        br = b1 + (d < br ? 1u : 0u);
    }
#endif // FIZMO_WMATH_ADC
}

inline int compare(const std::uint64_t* a, const std::uint64_t* b, std::size_t n) noexcept {
    for (std::size_t i = n; i-- > 0;) {
        if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    }
    return 0;
}

inline void mul_any(std::uint64_t* r, const std::uint64_t* a, std::size_t na, const std::uint64_t* b, std::size_t nb, std::uint64_t* pad) noexcept;

inline void mul(std::uint64_t* r, const std::uint64_t* a, std::size_t na, const std::uint64_t* b, std::size_t nb) noexcept {
    if (na == nb && na >= mdetail::mul_threshold::karatsuba) {
        thread_local std::vector<std::uint64_t> scratch;
        const std::size_t need = mdetail::mul_n_scratch(na) + 1;
        if (scratch.size() < need) scratch.resize(need);
        mdetail::mul_n(r, a, b, na, scratch.data());
        return;
    }
    if (na != nb && (na < nb ? na : nb) >= mdetail::mul_threshold::karatsuba) {
        thread_local std::vector<std::uint64_t> pad;
        const std::size_t need = 3 * (na > nb ? na : nb) + 4;
        if (pad.size() < need) pad.resize(need);
        mul_any(r, a, na, b, nb, pad.data());
        return;
    }
    for (std::size_t i = 0; i < na + nb; ++i) r[i] = 0;
    for (std::size_t i = 0; i < na; ++i) {
        if (!a[i]) continue;
        std::uint64_t carry = 0;
        for (std::size_t j = 0; j < nb; ++j) {
            std::uint64_t hi, lo;
            mul64(a[i], b[j], hi, lo);
            lo += carry;
            hi += lo < carry ? 1u : 0u;
            const std::uint64_t t = r[i + j] + lo;
            hi += t < lo ? 1u : 0u;
            r[i + j] = t;
            carry = hi;
        }
        r[i + nb] = carry;
    }
}

inline std::uint64_t get_field(const std::uint64_t* a, std::size_t pos, std::size_t count) noexcept {
    const std::size_t w = pos / 64, b = pos % 64;
    std::uint64_t v = a[w] >> b;
    if (b + count > 64) v |= a[w + 1] << (64 - b);
    return count >= 64 ? v : (v & ((std::uint64_t(1) << count) - 1u));
}

inline void mul_any(std::uint64_t* r, const std::uint64_t* a, std::size_t na, const std::uint64_t* b, std::size_t nb, std::uint64_t* pad) noexcept;

inline bool divide(std::uint64_t* q, std::size_t nq, const std::uint64_t* num, std::size_t nn, const std::uint64_t* den, std::size_t nd) noexcept {
    constexpr std::size_t cap = 2 * (4096 / 64) + 4;
    std::uint32_t su[2 * cap], sv[2 * cap], sqq[2 * cap], srr[2 * cap], sun[2 * cap + 1], svn[2 * cap];
    std::uint32_t *u = su, *v = sv, *qq = sqq, *rr = srr, *un = sun, *vn = svn;
    std::vector<std::uint32_t> heap;
    const std::size_t need = (nn > nd ? nn : nd) + 2;
    if (need > cap) {
        const std::size_t sz = 2 * need;
        heap.assign(6 * sz + 1, 0u);
        u = heap.data(); v = u + sz; qq = v + sz; rr = qq + sz; vn = rr + sz; un = vn + sz;
    }
    for (std::size_t i = 0; i < nn; ++i) { u[2 * i] = static_cast<std::uint32_t>(num[i]); u[2 * i + 1] = static_cast<std::uint32_t>(num[i] >> 32); }
    for (std::size_t i = 0; i < nd; ++i) { v[2 * i] = static_cast<std::uint32_t>(den[i]); v[2 * i + 1] = static_cast<std::uint32_t>(den[i] >> 32); }
    int m = static_cast<int>(2 * nn), n = static_cast<int>(2 * nd);
    while (m > 1 && u[m - 1] == 0u) --m;
    while (n > 1 && v[n - 1] == 0u) --n;
    for (std::size_t i = 0; i < nq; ++i) q[i] = 0;
    if (m < n) return !is_zero(num, nn);
    for (int i = 0; i < m; ++i) qq[i] = 0u;
    for (int i = 0; i < n; ++i) rr[i] = 0u;
    udiv::knuth_divide(qq, rr, u, v, m, n, un, vn);
    for (int i = 0; i <= m - n; ++i) {
        const std::size_t w = static_cast<std::size_t>(i) / 2;
        if (w < nq) q[w] |= static_cast<std::uint64_t>(qq[i]) << (32 * (i % 2));
    }
    for (int i = 0; i < n; ++i) if (rr[i]) return true;
    return false;
}


template <std::size_t N>
inline long long top_bit_n(const std::uint64_t* a) noexcept {
    for (std::size_t i = N; i-- > 0;) {
        if (a[i]) return static_cast<long long>(i * 64) + 63 - clz64(a[i]);
    }
    return -1;
}

template <std::size_t N>
inline bool any_below_n(const std::uint64_t* a, long long bits) noexcept {
    if (bits <= 0) return false;
    const std::size_t full = static_cast<std::size_t>(bits) / 64;
    const std::size_t rest = static_cast<std::size_t>(bits) % 64;
    std::uint64_t acc = 0;
    FIZMO_WIDE_UNROLL
    for (std::size_t i = 0; i < N; ++i) {
        if (i < full) acc |= a[i];
        else if (i == full && rest) acc |= a[i] & ((std::uint64_t(1) << rest) - 1u);
    }
    return acc != 0;
}

template <std::size_t N, std::size_t M, std::size_t W>
inline void extract_shr_w(std::uint64_t* r, const std::uint64_t* a, unsigned b) noexcept {
    FIZMO_WIDE_UNROLL
    for (std::size_t i = 0; i < M; ++i) {
        const std::size_t j = i + W;
        const std::uint64_t v  = j < N ? a[j] : 0;
        const std::uint64_t hi = j + 1 < N ? a[j + 1] : 0;
        r[i] = (v >> b) | ((hi << 1) << (63 - b));
    }
}

template <std::size_t N, std::size_t M, std::size_t W>
inline void extract_shl_w(std::uint64_t* r, const std::uint64_t* a, unsigned b) noexcept {
    FIZMO_WIDE_UNROLL
    for (std::size_t i = 0; i < M; ++i) {
        const std::uint64_t v  = (i >= W && i - W < N) ? a[i - W] : 0;
        const std::uint64_t lo = (i >= W + 1 && i - W - 1 < N) ? a[i - W - 1] : 0;
        r[i] = (v << b) | ((lo >> 1) >> (63 - b));
    }
}

template <std::size_t N, std::size_t M, std::size_t... Ws>
inline void extract_shr_dispatch(std::uint64_t* r, const std::uint64_t* a, std::size_t w, unsigned b, std::index_sequence<Ws...>) noexcept {
    const bool done = ((w == Ws ? (extract_shr_w<N, M, Ws>(r, a, b), true) : false) || ...);
    if (!done) for (std::size_t i = 0; i < M; ++i) r[i] = 0;
}

template <std::size_t N, std::size_t M, std::size_t... Ws>
inline void extract_shl_dispatch(std::uint64_t* r, const std::uint64_t* a, std::size_t w, unsigned b, std::index_sequence<Ws...>) noexcept {
    const bool done = ((w == Ws ? (extract_shl_w<N, M, Ws>(r, a, b), true) : false) || ...);
    if (!done) for (std::size_t i = 0; i < M; ++i) r[i] = 0;
}

template <std::size_t N, std::size_t M>
inline void extract_shr(std::uint64_t* r, const std::uint64_t* a, std::size_t s) noexcept {
    if constexpr (N <= 32) {
        extract_shr_dispatch<N, M>(r, a, s / 64, static_cast<unsigned>(s % 64), std::make_index_sequence<N>{});
    } else {
        const std::size_t w = s / 64;
        const unsigned b = static_cast<unsigned>(s % 64);
        for (std::size_t i = 0; i < M; ++i) {
            const std::size_t j = i + w;
            const std::uint64_t v  = j < N ? a[j] : 0;
            const std::uint64_t hi = j + 1 < N ? a[j + 1] : 0;
            r[i] = (v >> b) | ((hi << 1) << (63 - b));
        }
    }
}

template <std::size_t N, std::size_t M>
inline void extract_shl(std::uint64_t* r, const std::uint64_t* a, std::size_t s) noexcept {
    if constexpr (M <= 32) {
        extract_shl_dispatch<N, M>(r, a, s / 64, static_cast<unsigned>(s % 64), std::make_index_sequence<M>{});
    } else {
        const std::size_t w = s / 64;
        const unsigned b = static_cast<unsigned>(s % 64);
        for (std::size_t i = 0; i < M; ++i) {
            const std::uint64_t v  = (i >= w && i - w < N) ? a[i - w] : 0;
            const std::uint64_t lo = (i >= w + 1 && i - w - 1 < N) ? a[i - w - 1] : 0;
            r[i] = (v << b) | ((lo >> 1) >> (63 - b));
        }
    }
}

template <std::size_t N>
inline void shr_sticky_n(std::uint64_t* a, long long s) noexcept {
    if (s <= 0) return;
    if (s >= static_cast<long long>(N * 64)) {
        std::uint64_t acc = 0;
        for (std::size_t i = 0; i < N; ++i) { acc |= a[i]; a[i] = 0; }
        a[0] = acc != 0 ? 1u : 0u;
        return;
    }
    const bool st = any_below_n<N>(a, s);
    std::uint64_t t[N];
    extract_shr<N, N>(t, a, static_cast<std::size_t>(s));
    for (std::size_t i = 0; i < N; ++i) a[i] = t[i];
    a[0] |= st ? 1u : 0u;
}

template <std::size_t N>
inline void add_n(std::uint64_t* r, const std::uint64_t* a, const std::uint64_t* b) noexcept {
#if defined(__SIZEOF_INT128__)
    unsigned __int128 c = 0;
    FIZMO_WIDE_UNROLL
    for (std::size_t i = 0; i < N; ++i) {
        c += static_cast<unsigned __int128>(a[i]) + b[i];
        r[i] = static_cast<std::uint64_t>(c);
        c >>= 64;
    }
#else
    add(r, a, b, N);
#endif
}

template <std::size_t N>
inline void sub_n(std::uint64_t* r, const std::uint64_t* a, const std::uint64_t* b) noexcept {
#if defined(__SIZEOF_INT128__)
    std::uint64_t br = 0;
    FIZMO_WIDE_UNROLL
    for (std::size_t i = 0; i < N; ++i) {
        const unsigned __int128 d = static_cast<unsigned __int128>(a[i]) - b[i] - br;
        r[i] = static_cast<std::uint64_t>(d);
        br = static_cast<std::uint64_t>(d >> 64) & 1u;
    }
#else
    sub(r, a, b, N);
#endif
}

template <std::size_t N>
inline int compare_n(const std::uint64_t* a, const std::uint64_t* b) noexcept {
    for (std::size_t i = N; i-- > 0;) {
        if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    }
    return 0;
}

template <std::size_t N>
inline bool add_one_n(std::uint64_t* a) noexcept {
    for (std::size_t i = 0; i < N; ++i) { if (++a[i] != 0) return false; }
    return true;
}

template <std::size_t N>
inline void mul_n(std::uint64_t* r, const std::uint64_t* a, const std::uint64_t* b) noexcept {
    if constexpr (N >= FIZMO_MUL_KARATSUBA_THRESHOLD) {
        mul(r, a, N, b, N);
    } else {
        for (std::size_t i = 0; i < 2 * N; ++i) r[i] = 0;
        for (std::size_t i = 0; i < N; ++i) {
            std::uint64_t carry = 0;
            const std::uint64_t ai = a[i];
            FIZMO_WIDE_UNROLL
            for (std::size_t j = 0; j < N; ++j) {
#if defined(__SIZEOF_INT128__)
                const unsigned __int128 t = static_cast<unsigned __int128>(ai) * b[j] + r[i + j] + carry;
                r[i + j] = static_cast<std::uint64_t>(t);
                carry = static_cast<std::uint64_t>(t >> 64);
#else
                std::uint64_t hi, lo;
                mul64(ai, b[j], hi, lo);
                lo += carry;
                hi += lo < carry ? 1u : 0u;
                const std::uint64_t t = r[i + j] + lo;
                hi += t < lo ? 1u : 0u;
                r[i + j] = t;
                carry = hi;
#endif
            }
            r[i + N] = carry;
        }
    }
}

template <std::size_t M, std::size_t N>
inline void knuth_div_n_sd(std::uint64_t* q, std::uint64_t* un, const std::uint64_t* vn, const mdetail::small_div& sd) noexcept {
    const std::uint64_t vh = vn[N - 1];
    const std::uint64_t vl = N >= 2 ? vn[N - 2] : 0;
    for (std::size_t jj = M - N + 1; jj-- > 0;) {
        const std::uint64_t u2 = un[jj + N], u1 = un[jj + N - 1], u0 = N >= 2 ? un[jj + N - 2] : 0;
        std::uint64_t qhat, rhat;
        bool big = false;
        if (u2 >= vh) {
            qhat = ~std::uint64_t(0);
            rhat = u1 + vh;
            big = rhat < u1;
        } else {
            qhat = mdetail::udiv_qrnnd_preinv(u2, u1, sd.dn, sd.di, rhat);
        }
        while (!big && N >= 2) {
            std::uint64_t ph, pl;
            mul64(qhat, vl, ph, pl);
            if (ph > rhat || (ph == rhat && pl > u0)) {
                --qhat;
                const std::uint64_t r2 = rhat + vh;
                big = r2 < rhat;
                rhat = r2;
            } else {
                break;
            }
        }
        std::uint64_t borrow = 0, carry = 0;
        FIZMO_WIDE_UNROLL
        for (std::size_t i = 0; i < N; ++i) {
#if defined(__SIZEOF_INT128__)
            const unsigned __int128 pr = static_cast<unsigned __int128>(qhat) * vn[i] + carry;
            const std::uint64_t pl = static_cast<std::uint64_t>(pr);
            carry = static_cast<std::uint64_t>(pr >> 64);
#else
            std::uint64_t ph, pl;
            mul64(qhat, vn[i], ph, pl);
            pl += carry;
            ph += pl < carry ? 1u : 0u;
            carry = ph;
#endif
            const std::uint64_t t = un[jj + i];
            const std::uint64_t d1 = t - pl;
            const std::uint64_t b1 = t < pl ? 1u : 0u;
            const std::uint64_t d = d1 - borrow;
            borrow = b1 | (d1 < borrow ? 1u : 0u);
            un[jj + i] = d;
        }
        const std::uint64_t t = un[jj + N];
        const std::uint64_t d = t - carry - borrow;
        const bool neg = t < carry || (t - carry) < borrow;
        un[jj + N] = d;
        if (neg) {
            --qhat;
            std::uint64_t c = 0;
            FIZMO_WIDE_UNROLL
            for (std::size_t i = 0; i < N; ++i) {
                const std::uint64_t s1 = un[jj + i] + c;
                const std::uint64_t c1 = s1 < c ? 1u : 0u;
                const std::uint64_t s2 = s1 + vn[i];
                c = c1 + (s2 < s1 ? 1u : 0u);
                un[jj + i] = s2;
            }
            un[jj + N] += c;
        }
        q[jj] = qhat;
    }
}

template <std::size_t M, std::size_t N>
inline void knuth_div_n(std::uint64_t* q, std::uint64_t* un, const std::uint64_t* vn) noexcept {
    knuth_div_n_sd<M, N>(q, un, vn, mdetail::make_small_div(vn[N - 1]));
}


inline void sub_one(std::uint64_t* a, std::size_t n) noexcept {
    for (std::size_t i = 0; i < n; ++i) { if (a[i]-- != 0) return; }
}

inline void mul_any(std::uint64_t* r, const std::uint64_t* a, std::size_t na, const std::uint64_t* b, std::size_t nb, std::uint64_t* pad) noexcept {
    if (na < nb) { const std::uint64_t* t = a; a = b; b = t; const std::size_t tn = na; na = nb; nb = tn; }
    if (nb < mdetail::mul_threshold::karatsuba) { mul(r, a, na, b, nb); return; }
    if (na == nb) { mul(r, a, na, b, nb); return; }
    if ((na - nb) * 8 <= na) {
        std::uint64_t* pb = pad;
        std::uint64_t* pr = pad + na;
        for (std::size_t i = 0; i < na; ++i) pb[i] = i < nb ? b[i] : 0;
        mul(pr, a, na, pb, na);
        for (std::size_t i = 0; i < na + nb; ++i) r[i] = pr[i];
        return;
    }
    for (std::size_t i = 0; i < na + nb; ++i) r[i] = 0;
    std::uint64_t* pa = pad;
    std::uint64_t* pr = pad + nb;
    for (std::size_t off = 0; off < na; off += nb) {
        const std::size_t len = na - off < nb ? na - off : nb;
        for (std::size_t i = 0; i < nb; ++i) pa[i] = i < len ? a[off + i] : 0;
        mul(pr, pa, nb, b, nb);
        std::uint64_t c = 0;
        const std::size_t span = len + nb;
        for (std::size_t i = 0; i < span; ++i) {
            const std::uint64_t t1 = r[off + i] + pr[i];
            const std::uint64_t c1 = t1 < pr[i] ? 1u : 0u;
            const std::uint64_t t2 = t1 + c;
            c = c1 + (t2 < t1 ? 1u : 0u);
            r[off + i] = t2;
        }
        for (std::size_t i = off + span; c && i < na + nb; ++i) { r[i] += c; c = r[i] == 0 ? 1u : 0u; }
    }
}

template <std::size_t L>
inline void reciprocal_n(std::uint64_t* X, const std::uint64_t* V) noexcept {
    std::size_t sizes[72];
    std::size_t ns = 0;
    for (std::size_t n = L; n > 1; n = (n + 2) / 2) {
        sizes[ns++] = n;
        if (n == 2) break;
    }
    const mdetail::small_div sd = mdetail::make_small_div(V[L - 1]);
    std::uint64_t Xp[L + 1];
    Xp[0] = sd.di;
    Xp[1] = 1;
    std::size_t p = 1;
    std::uint64_t Q[2 * L + 2], T[2 * L + 4], Xn[L + 1];
    std::uint64_t pad[8 * L + 16];
    while (ns > 0) {
        const std::size_t n = sizes[--ns];
        const std::uint64_t* Vn = V + (L - n);
        mul_any(Q, Vn, n, Xp, p + 1, pad);
        const std::size_t ql = n + p + 1;
        const bool neg = Q[ql - 1] != 0;
        std::size_t el = ql - 1;
        if (!neg) {
            std::uint64_t c = 1;
            for (std::size_t i = 0; i < el; ++i) {
                const std::uint64_t t = ~Q[i] + c;
                c = (c && t == 0) ? 1u : 0u;
                Q[i] = t;
            }
        }
        while (el > 0 && Q[el - 1] == 0) --el;
        for (std::size_t i = 0; i <= n; ++i) Xn[i] = (i >= n - p) ? Xp[i - (n - p)] : 0;
        if (el > 0) {
            mul_any(T, Xp, p + 1, Q, el, pad);
            const std::size_t tl = p + 1 + el;
            const std::size_t sh = 2 * p;
            std::uint64_t c = 0;
            for (std::size_t i = 0; i <= n; ++i) {
                const std::uint64_t d = (i + sh < tl) ? T[i + sh] : 0;
                if (neg) {
                    const std::uint64_t x = Xn[i];
                    const std::uint64_t t1 = x - d;
                    const std::uint64_t b1 = x < d ? 1u : 0u;
                    const std::uint64_t t2 = t1 - c;
                    c = b1 | (t1 < c ? 1u : 0u);
                    Xn[i] = t2;
                } else {
                    const std::uint64_t t1 = Xn[i] + d;
                    const std::uint64_t c1 = t1 < d ? 1u : 0u;
                    const std::uint64_t t2 = t1 + c;
                    c = c1 + (t2 < t1 ? 1u : 0u);
                    Xn[i] = t2;
                }
            }
        }
        for (std::size_t i = 0; i <= n; ++i) Xp[i] = Xn[i];
        p = n;
    }
    for (std::size_t i = 0; i <= L; ++i) X[i] = Xp[i];
}

} // namespace wmath

template <std::size_t TB, std::size_t MB>
struct wide_ops {
    static constexpr std::size_t L    = TB / 64;
    static constexpr std::size_t W    = 2 * L + 2;
    static constexpr std::size_t EB   = TB - MB;
    static constexpr long long   bias = (1LL << (EB - 1)) - 1;
    static constexpr std::uint64_t emax = (std::uint64_t(1) << EB) - 1u;
    static constexpr long long   MI   = static_cast<long long>(MB);
    static constexpr long long   min_exp = 1 - bias;

    struct unpacked {
        std::uint64_t m[L];
        long long     e;
    };

    static std::uint64_t exponent_field(const std::uint64_t* bits) noexcept { return wmath::get_field(bits, MB, EB); }

    static bool mantissa_zero(const std::uint64_t* bits) noexcept {
        const std::size_t full = MB / 64, rest = MB % 64;
        for (std::size_t i = 0; i < full; ++i) if (bits[i]) return false;
        return !(rest && (bits[full] & ((std::uint64_t(1) << rest) - 1u)));
    }

    static bool finite_nonzero(const std::uint64_t* bits) noexcept {
        const std::uint64_t e = exponent_field(bits);
        if (e == emax) return false;
        return e != 0 || !mantissa_zero(bits);
    }

    static bool ordered_finite(const std::uint64_t* bits) noexcept { return exponent_field(bits) != emax; }

    static bool less_finite(bool an, const std::uint64_t* a, bool bn, const std::uint64_t* b) noexcept {
        if (an != bn) {
            std::uint64_t nz = 0;
            for (std::size_t i = 0; i < L; ++i) nz |= a[i] | b[i];
            return an && nz != 0;
        }
        const int c = wmath::compare_n<L>(a, b);
        return an ? c > 0 : c < 0;
    }

    static bool less_equal_finite(bool an, const std::uint64_t* a, bool bn, const std::uint64_t* b) noexcept {
        if (an != bn) {
            std::uint64_t nz = 0;
            for (std::size_t i = 0; i < L; ++i) nz |= a[i] | b[i];
            return an || nz == 0;
        }
        const int c = wmath::compare_n<L>(a, b);
        return an ? c >= 0 : c <= 0;
    }

    static void unpack(const std::uint64_t* bits, unpacked& u) noexcept {
        const std::size_t full = MB / 64, rest = MB % 64;
        for (std::size_t i = 0; i < L; ++i) u.m[i] = 0;
        for (std::size_t i = 0; i < full; ++i) u.m[i] = bits[i];
        if (rest) u.m[full] = bits[full] & ((std::uint64_t(1) << rest) - 1u);
        const std::uint64_t e = exponent_field(bits);
        if (e == 0) {
            u.e = min_exp - MI;
        } else {
            u.m[full] |= std::uint64_t(1) << rest;
            u.e = static_cast<long long>(e) - bias - MI;
        }
    }

    enum class kind { zero, finite, infinite };

    static kind pack(std::uint64_t* buf, std::size_t n, long long e, bool sticky, std::uint64_t* out) noexcept {
        for (std::size_t i = 0; i < L; ++i) out[i] = 0;
        const long long lead = wmath::top_bit(buf, n);
        if (lead < 0) return kind::zero;
        long long E = e + lead;
        if (E < min_exp) E = min_exp;
        const long long drop = E - MI - e;

        if (drop > 0) {
            if (drop > static_cast<long long>(n * 64)) return kind::zero;
            const bool rb = wmath::get_bit(buf, n, drop - 1);
            if (!sticky && drop >= 2) sticky = wmath::any_below(buf, n, drop - 1);
            wmath::shr(buf, n, static_cast<std::size_t>(drop));
            if (rb && (sticky || (buf[0] & 1u))) wmath::add_one(buf, n);
        } else if (drop < 0) {
            wmath::shl(buf, n, static_cast<std::size_t>(-drop));
        }

        if (wmath::get_bit(buf, n, MI + 1)) { wmath::shr(buf, n, 1); ++E; }
        if (wmath::is_zero(buf, n)) return kind::zero;

        const std::size_t full = MB / 64, rest = MB % 64;
        const bool normal = wmath::get_bit(buf, n, MI);
        for (std::size_t i = 0; i < full; ++i) out[i] = buf[i];
        if (rest) out[full] = buf[full] & ((std::uint64_t(1) << rest) - 1u);
        if (!normal) return kind::finite;

        const long long biased = E + bias;
        if (biased >= static_cast<long long>(emax)) return kind::infinite;
        const std::uint64_t be = static_cast<std::uint64_t>(biased);
        out[full] |= be << rest;
        if (rest + EB > 64 && full + 1 < L) out[full + 1] |= be >> (64 - rest);
        return kind::finite;
    }

    template <std::size_t N>
    static kind pack_n(const std::uint64_t* buf, long long e, bool sticky, std::uint64_t* out) noexcept {
        const long long lead = wmath::top_bit_n<N>(buf);
        if (lead < 0) { for (std::size_t i = 0; i < L; ++i) out[i] = 0; return kind::zero; }
        long long E = e + lead;
        if (E < min_exp) E = min_exp;
        const long long drop = E - MI - e;
        std::uint64_t res[L];
        if (drop > 0) {
            if (drop > static_cast<long long>(N * 64)) { for (std::size_t i = 0; i < L; ++i) out[i] = 0; return kind::zero; }
            const std::size_t rbi = static_cast<std::size_t>(drop - 1);
            const bool rb = ((buf[rbi / 64] >> (rbi % 64)) & 1u) != 0;
            if (rb && !sticky) sticky = wmath::any_below_n<N>(buf, drop - 1);
            wmath::extract_shr<N, L>(res, buf, static_cast<std::size_t>(drop));
            if (rb && (sticky || (res[0] & 1u))) wmath::add_one_n<L>(res);
        } else {
            wmath::extract_shl<N, L>(res, buf, static_cast<std::size_t>(-drop));
        }
        constexpr std::size_t full = MB / 64, rest = MB % 64;
        constexpr std::size_t cw = (MB + 1) / 64, cb = (MB + 1) % 64;
        if (cw < L && ((res[cw] >> cb) & 1u)) {
            for (std::size_t i = 0; i < L; ++i) res[i] = 0;
            res[full] = std::uint64_t(1) << rest;
            ++E;
        }
        std::uint64_t nz = 0;
        for (std::size_t i = 0; i < L; ++i) nz |= res[i];
        if (nz == 0) { for (std::size_t i = 0; i < L; ++i) out[i] = 0; return kind::zero; }
        const bool normal = ((res[full] >> rest) & 1u) != 0;
        for (std::size_t i = 0; i < L; ++i) out[i] = i < full ? res[i] : 0;
        if (rest) out[full] = res[full] & ((std::uint64_t(1) << rest) - 1u);
        if (!normal) return kind::finite;
        const long long biased = E + bias;
        if (biased >= static_cast<long long>(emax)) return kind::infinite;
        const std::uint64_t be = static_cast<std::uint64_t>(biased);
        out[full] |= be << rest;
        if (rest + EB > 64 && full + 1 < L) out[full + 1] |= be >> (64 - rest);
        return kind::finite;
    }

#if defined(__SIZEOF_INT128__)
    using u128 = unsigned __int128;
    static constexpr bool use_u128 = L == 2 && MB + 4 <= 126;
    static constexpr int  P128 = static_cast<int>(MB) + 1;
    static constexpr int  G128 = 126 - P128;

    static u128 load128(const std::uint64_t* a) noexcept { return (static_cast<u128>(a[1]) << 64) | a[0]; }
    static void store128(std::uint64_t* o, u128 v) noexcept { o[0] = static_cast<std::uint64_t>(v); o[1] = static_cast<std::uint64_t>(v >> 64); }
    static int bit_length128(u128 v) noexcept {
        const std::uint64_t hi = static_cast<std::uint64_t>(v >> 64);
        if (hi) return 128 - clz64(hi);
        const std::uint64_t lo = static_cast<std::uint64_t>(v);
        return lo ? 64 - clz64(lo) : 0;
    }

    static bool add128(bool sa, const std::uint64_t* a, bool sb, const std::uint64_t* b, bool& sr, std::uint64_t* out, kind& k) noexcept {
        constexpr u128 hidden = static_cast<u128>(1) << MB;
        constexpr u128 fmask  = hidden - 1u;
        constexpr long long emaxl = static_cast<long long>(emax);
        const u128 va = load128(a), vb = load128(b);
        const bool swap = va < vb;
        const u128 X = swap ? vb : va, Y = swap ? va : vb;
        const bool sx = swap ? sb : sa, sy = swap ? sa : sb;
        const long long ex = static_cast<long long>(X >> MB), ey = static_cast<long long>(Y >> MB);
        if (ey == 0 || ex >= emaxl) return false;
        const long long d = ex - ey;
        const u128 A = ((X & fmask) | hidden) << G128;
        u128 B = ((Y & fmask) | hidden) << G128;
        if (d >= 127) {
            B = 1u;
        } else if (d > 0) {
            const u128 Bs = B >> d;
            B = Bs | static_cast<u128>((Bs << d) != B);
        }
        u128 S;
        if (sx == sy) {
            S = A + B;
        } else {
            S = A - B;
            if (S == 0) { sr = false; out[0] = 0; out[1] = 0; k = kind::zero; return true; }
        }
        const int Lb = bit_length128(S);
        const int shift = Lb - P128;
        const long long b0 = ex + (Lb - 1) - (P128 - 1 + G128);
        if (b0 < 1 || b0 >= emaxl) return false;
        u128 sig;
        if (shift > 0) {
            const u128 c = (S >> shift) & 1u;
            sig = (S + ((static_cast<u128>(1) << (shift - 1)) - 1u) + c) >> shift;
        } else {
            sig = S << (-shift);
        }
        const u128 bits = (static_cast<u128>(b0 - 1) << MB) + sig;
        if ((bits >> MB) >= static_cast<u128>(emax)) return false;
        sr = sx;
        store128(out, bits);
        k = kind::finite;
        return true;
    }

    static bool mul128(const std::uint64_t* a, const std::uint64_t* b, std::uint64_t* out, kind& k) noexcept {
        constexpr u128 hidden = static_cast<u128>(1) << MB;
        constexpr u128 fmask  = hidden - 1u;
        constexpr long long emaxl = static_cast<long long>(emax);
        const u128 va = load128(a), vb = load128(b);
        const long long Ba = static_cast<long long>(va >> MB), Bb = static_cast<long long>(vb >> MB);
        if (Ba == 0 || Bb == 0) return false;
        const u128 ma = (va & fmask) | hidden, mb = (vb & fmask) | hidden;
        const std::uint64_t a0 = static_cast<std::uint64_t>(ma), a1 = static_cast<std::uint64_t>(ma >> 64);
        const std::uint64_t b0 = static_cast<std::uint64_t>(mb), b1 = static_cast<std::uint64_t>(mb >> 64);
        const u128 p00 = static_cast<u128>(a0) * b0;
        const u128 p01 = static_cast<u128>(a0) * b1;
        const u128 p10 = static_cast<u128>(a1) * b0;
        const u128 p11 = static_cast<u128>(a1) * b1;
        const u128 mid = (p00 >> 64) + static_cast<std::uint64_t>(p01) + static_cast<std::uint64_t>(p10);
        const u128 lo  = (mid << 64) | static_cast<std::uint64_t>(p00);
        const u128 hi  = p11 + (p01 >> 64) + (p10 >> 64) + (mid >> 64);
        constexpr int topbit = 2 * P128 - 1 - 128;
        const int T = static_cast<int>((hi >> topbit) & 1u);
        const int drop = P128 - 1 + T;
        u128 sig = (hi << (128 - drop)) | (lo >> drop);
        const u128 rb = (lo >> (drop - 1)) & 1u;
        const bool st = (lo & ((static_cast<u128>(1) << (drop - 1)) - 1u)) != 0;
        sig += rb & (static_cast<u128>(st) | (sig & 1u));
        const long long r0 = Ba + Bb - bias + T;
        if (r0 < 1 || r0 >= emaxl) return false;
        const u128 bits = (static_cast<u128>(r0 - 1) << MB) + sig;
        if ((bits >> MB) >= static_cast<u128>(emax)) return false;
        store128(out, bits);
        k = kind::finite;
        return true;
    }

    static bool div128(const std::uint64_t* a, const std::uint64_t* b, std::uint64_t* out, kind& k) noexcept {
        constexpr u128 hidden = static_cast<u128>(1) << MB;
        constexpr u128 fmask  = hidden - 1u;
        constexpr long long emaxl = static_cast<long long>(emax);
        constexpr int ns = 127 - static_cast<int>(MB);
        const u128 va = load128(a), vb = load128(b);
        const long long Ba = static_cast<long long>(va >> MB), Bb = static_cast<long long>(vb >> MB);
        if (Ba == 0 || Bb == 0) return false;
        const u128 an = ((va & fmask) | hidden) << ns;
        const u128 bn = ((vb & fmask) | hidden) << ns;
        const std::uint64_t ah = static_cast<std::uint64_t>(an >> 64), al = static_cast<std::uint64_t>(an);
        std::uint64_t un[4] = { 0, al << 63, (al >> 1) | (ah << 63), ah >> 1 };
        const std::uint64_t vn[2] = { static_cast<std::uint64_t>(bn), static_cast<std::uint64_t>(bn >> 64) };
        std::uint64_t qq[2];
        wmath::knuth_div_n<3, 2>(qq, un, vn);
        const u128 q = (static_cast<u128>(qq[1]) << 64) | qq[0];
        const bool rem = (un[0] | un[1]) != 0;
        const int T = static_cast<int>(q >> 127);
        const int drop = 126 + T - static_cast<int>(MB);
        const u128 rb = (q >> (drop - 1)) & 1u;
        const bool st = rem || (q & ((static_cast<u128>(1) << (drop - 1)) - 1u)) != 0;
        u128 sig = q >> drop;
        sig += rb & (static_cast<u128>(st) | (sig & 1u));
        const long long r0 = Ba - Bb + bias - 1 + T;
        if (r0 < 1 || r0 >= emaxl) return false;
        const u128 bits = (static_cast<u128>(r0 - 1) << MB) + sig;
        if ((bits >> MB) >= static_cast<u128>(emax)) return false;
        store128(out, bits);
        k = kind::finite;
        return true;
    }
#endif

    static constexpr std::size_t nrest = MB % 64;
    static constexpr bool use_norm = L >= 3 && MB / 64 == L - 1 && nrest >= 2 && nrest <= 60;

    static std::uint64_t sel64(bool c, std::uint64_t x, std::uint64_t y) noexcept {
        const std::uint64_t m = std::uint64_t(0) - static_cast<std::uint64_t>(c);
        return (x & m) | (y & ~m);
    }

    template <std::size_t N>
    static void inc_n(std::uint64_t* r, std::uint64_t c) noexcept {
        FIZMO_WIDE_UNROLL
        for (std::size_t i = 0; i < N; ++i) {
            const std::uint64_t t = r[i] + c;
            c = t < c ? 1u : 0u;
            r[i] = t;
        }
    }

    static bool finish_norm(std::uint64_t* r, long long b0, std::uint64_t* out, kind& k) noexcept {
        if (b0 < 1 || b0 >= static_cast<long long>(emax)) return false;
        const std::uint64_t top = r[L - 1] + (static_cast<std::uint64_t>(b0 - 1) << nrest);
        if ((top >> nrest) >= emax) return false;
        for (std::size_t i = 0; i + 1 < L; ++i) out[i] = r[i];
        out[L - 1] = top;
        k = kind::finite;
        return true;
    }

    static bool add_norm(bool sa, const std::uint64_t* a, bool sb, const std::uint64_t* b, bool& sr, std::uint64_t* out, kind& k) noexcept {
        constexpr std::size_t N = L + 1;
        constexpr std::uint64_t hid  = std::uint64_t(1) << nrest;
        constexpr std::uint64_t fm   = hid - 1u;
        const bool swap = wmath::compare_n<L>(a, b) < 0;
        std::uint64_t X[L], Y[L];
        FIZMO_WIDE_UNROLL
        for (std::size_t i = 0; i < L; ++i) { X[i] = sel64(swap, b[i], a[i]); Y[i] = sel64(swap, a[i], b[i]); }
        const bool sx = swap ? sb : sa;
        const bool sub = sa != sb;
        const long long ex = static_cast<long long>(X[L - 1] >> nrest);
        const long long ey = static_cast<long long>(Y[L - 1] >> nrest);
        if (ey == 0 || ex >= static_cast<long long>(emax)) return false;
        std::uint64_t A[N], B[N];
        A[0] = X[0] << 1;
        B[0] = Y[0] << 1;
        FIZMO_WIDE_UNROLL
        for (std::size_t i = 1; i < L; ++i) { A[i] = (X[i] << 1) | (X[i - 1] >> 63); B[i] = (Y[i] << 1) | (Y[i - 1] >> 63); }
        A[L - 1] = ((((X[L - 1] & fm) | hid) << 1) | (X[L - 2] >> 63));
        B[L - 1] = ((((Y[L - 1] & fm) | hid) << 1) | (Y[L - 2] >> 63));
        A[L] = 0; B[L] = 0;
        std::uint64_t A2[N], B2[N];
        A2[0] = 0; B2[0] = 0;
        FIZMO_WIDE_UNROLL
        for (std::size_t i = 0; i < L; ++i) { A2[i + 1] = A[i]; B2[i + 1] = B[i]; }
        const long long dd = ex - ey;
        if (dd < 64) {
            std::uint64_t Bt[N];
            wmath::extract_shr_w<N, N, 0>(Bt, B2, static_cast<unsigned>(dd));
            FIZMO_WIDE_UNROLL
            for (std::size_t i = 0; i < N; ++i) B2[i] = Bt[i];
        } else {
            wmath::shr_sticky_n<N>(B2, dd);
        }
        const std::uint64_t inv = std::uint64_t(0) - static_cast<std::uint64_t>(sub);
        std::uint64_t S[N];
        std::uint64_t c = static_cast<std::uint64_t>(sub);
        FIZMO_WIDE_UNROLL
        for (std::size_t i = 0; i < N; ++i) {
            const std::uint64_t bi = B2[i] ^ inv;
            const std::uint64_t t1 = A2[i] + bi;
            const std::uint64_t c1 = t1 < bi ? 1u : 0u;
            const std::uint64_t t2 = t1 + c;
            c = c1 + (t2 < t1 ? 1u : 0u);
            S[i] = t2;
        }
        const std::uint64_t v = S[L] >> nrest;
        if (v == 0) return false;
        const unsigned bs = static_cast<unsigned>((v >= 2) + (v >= 4));
        std::uint64_t r[L];
        wmath::extract_shr_w<N, L, 1>(r, S, bs);
        const std::uint64_t win = (S[1] << 1) | (S[0] >> 63);
        const std::uint64_t rb = (win >> bs) & 1u;
        const std::uint64_t st = (bs >= 1 ? S[0] : (S[0] << 1)) | (bs == 2 ? (S[1] & 1u) : 0u);
        inc_n<L>(r, rb & (static_cast<std::uint64_t>(st != 0) | (r[0] & 1u)));
        sr = sx;
        return finish_norm(r, ex + static_cast<long long>(bs) - 1, out, k);
    }

    static bool mul_norm(const std::uint64_t* a, const std::uint64_t* b, std::uint64_t* out, kind& k) noexcept {
        constexpr std::uint64_t hid = std::uint64_t(1) << nrest;
        constexpr std::uint64_t fm  = hid - 1u;
        const long long Ba = static_cast<long long>(a[L - 1] >> nrest);
        const long long Bb = static_cast<long long>(b[L - 1] >> nrest);
        if (Ba == 0 || Bb == 0) return false;
        std::uint64_t ma[L], mb[L], p[2 * L];
        FIZMO_WIDE_UNROLL
        for (std::size_t i = 0; i + 1 < L; ++i) { ma[i] = a[i]; mb[i] = b[i]; }
        ma[L - 1] = (a[L - 1] & fm) | hid;
        mb[L - 1] = (b[L - 1] & fm) | hid;
        wmath::mul_n<L>(p, ma, mb);
        constexpr std::size_t W = MB / 64;
        constexpr std::size_t tb = 2 * MB + 1;
        const unsigned T = static_cast<unsigned>((p[tb / 64] >> (tb % 64)) & 1u);
        const unsigned bs = static_cast<unsigned>(nrest) + T;
        std::uint64_t r[L];
        wmath::extract_shr_w<2 * L, L, W>(r, p, bs);
        const std::uint64_t rb = (p[W] >> (bs - 1)) & 1u;
        std::uint64_t st = p[W] & ((std::uint64_t(1) << (bs - 1)) - 1u);
        FIZMO_WIDE_UNROLL
        for (std::size_t i = 0; i < W; ++i) st |= p[i];
        inc_n<L>(r, rb & (static_cast<std::uint64_t>(st != 0) | (r[0] & 1u)));
        return finish_norm(r, Ba + Bb - bias + static_cast<long long>(T), out, k);
    }

    static bool div_norm(const std::uint64_t* a, const std::uint64_t* b, std::uint64_t* out, kind& k) noexcept {
        constexpr std::uint64_t hid = std::uint64_t(1) << nrest;
        constexpr std::uint64_t fm  = hid - 1u;
        constexpr unsigned ns = 63 - static_cast<unsigned>(nrest);
        const long long Ba = static_cast<long long>(a[L - 1] >> nrest);
        const long long Bb = static_cast<long long>(b[L - 1] >> nrest);
        if (Ba == 0 || Bb == 0) return false;
        std::uint64_t ma[L], mb[L], vn[L], an[L];
        FIZMO_WIDE_UNROLL
        for (std::size_t i = 0; i + 1 < L; ++i) { ma[i] = a[i]; mb[i] = b[i]; }
        ma[L - 1] = (a[L - 1] & fm) | hid;
        mb[L - 1] = (b[L - 1] & fm) | hid;
        wmath::extract_shl_w<L, L, 0>(an, ma, ns);
        wmath::extract_shl_w<L, L, 0>(vn, mb, ns);
        std::uint64_t un[2 * L];
        wmath::extract_shl_w<L, 2 * L, L - 1>(un, an, 63);
        std::uint64_t q[L];
        wmath::knuth_div_n<2 * L - 1, L>(q, un, vn);
        std::uint64_t rz = 0;
        FIZMO_WIDE_UNROLL
        for (std::size_t i = 0; i < L; ++i) rz |= un[i];
        const unsigned T = static_cast<unsigned>(q[L - 1] >> 63);
        const unsigned bs = 62 + T - static_cast<unsigned>(nrest);
        std::uint64_t r[L];
        wmath::extract_shr_w<L, L, 0>(r, q, bs);
        const std::uint64_t rb = (q[0] >> (bs - 1)) & 1u;
        const std::uint64_t st = (q[0] & ((std::uint64_t(1) << (bs - 1)) - 1u)) | rz;
        inc_n<L>(r, rb & (static_cast<std::uint64_t>(st != 0) | (r[0] & 1u)));
        return finish_norm(r, Ba - Bb + bias - 1 + static_cast<long long>(T), out, k);
    }

    static void norm_mant(const std::uint64_t* a, std::uint64_t* an) noexcept {
        constexpr std::uint64_t hid = std::uint64_t(1) << nrest;
        constexpr std::uint64_t fm  = hid - 1u;
        constexpr unsigned ns = 63 - static_cast<unsigned>(nrest);
        std::uint64_t ma[L];
        for (std::size_t i = 0; i + 1 < L; ++i) ma[i] = a[i];
        ma[L - 1] = (a[L - 1] & fm) | hid;
        wmath::extract_shl_w<L, L, 0>(an, ma, ns);
    }

    static bool quot_knuth(const std::uint64_t* an, const std::uint64_t* vn, const mdetail::small_div& sd, std::uint64_t* q) noexcept {
        std::uint64_t un[2 * L];
        wmath::extract_shl_w<L, 2 * L, L - 1>(un, an, 63);
        wmath::knuth_div_n_sd<2 * L - 1, L>(q, un, vn, sd);
        std::uint64_t rz = 0;
        for (std::size_t i = 0; i < L; ++i) rz |= un[i];
        return rz != 0;
    }

    static bool quot_newton(const std::uint64_t* an, const std::uint64_t* vn, const std::uint64_t* X, std::uint64_t* qo) noexcept {
        std::uint64_t pad[8 * L + 16];
        std::uint64_t P[2 * L + 2];
        wmath::mul_any(P, an, L, X, L + 1, pad);
        std::uint64_t q[L + 1];
        for (std::size_t i = 0; i <= L; ++i) q[i] = (P[L + i] >> 1) | (i + 1 <= L ? (P[L + i + 1] << 63) : 0);
        std::uint64_t QV[2 * L + 2];
        wmath::mul_any(QV, q, L + 1, vn, L, pad);
        constexpr std::size_t RL = 2 * L + 1;
        std::uint64_t R[RL];
        {
            std::uint64_t un[2 * L + 1];
            wmath::extract_shl_w<L, 2 * L + 1, L - 1>(un, an, 63);
            std::uint64_t br = 0;
            for (std::size_t i = 0; i < RL; ++i) {
                const std::uint64_t x = un[i], y = QV[i];
                const std::uint64_t t1 = x - y;
                const std::uint64_t b1 = x < y ? 1u : 0u;
                const std::uint64_t t2 = t1 - br;
                br = b1 | (t1 < br ? 1u : 0u);
                R[i] = t2;
            }
        }
        while (R[RL - 1] >> 63) {
            wmath::sub_one(q, L + 1);
            std::uint64_t c = 0;
            for (std::size_t i = 0; i < RL; ++i) {
                const std::uint64_t y = i < L ? vn[i] : 0;
                const std::uint64_t t1 = R[i] + y;
                const std::uint64_t c1 = t1 < y ? 1u : 0u;
                const std::uint64_t t2 = t1 + c;
                c = c1 + (t2 < t1 ? 1u : 0u);
                R[i] = t2;
            }
        }
        for (;;) {
            bool ge = true;
            for (std::size_t i = RL; i-- > 0;) {
                const std::uint64_t y = i < L ? vn[i] : 0;
                if (R[i] != y) { ge = R[i] > y; break; }
            }
            if (!ge) break;
            wmath::add_one(q, L + 1);
            std::uint64_t br = 0;
            for (std::size_t i = 0; i < RL; ++i) {
                const std::uint64_t y = i < L ? vn[i] : 0;
                const std::uint64_t t1 = R[i] - y;
                const std::uint64_t b1 = R[i] < y ? 1u : 0u;
                const std::uint64_t t2 = t1 - br;
                br = b1 | (t1 < br ? 1u : 0u);
                R[i] = t2;
            }
        }
        std::uint64_t rz = 0;
        for (std::size_t i = 0; i < RL; ++i) rz |= R[i];
        for (std::size_t i = 0; i < L; ++i) qo[i] = q[i];
        return rz != 0;
    }

    static bool round_quot(const std::uint64_t* q, bool rem, long long Ba, long long Bb, std::uint64_t* out, kind& k) noexcept {
        const unsigned T = static_cast<unsigned>(q[L - 1] >> 63);
        const unsigned bs = 62 + T - static_cast<unsigned>(nrest);
        std::uint64_t r[L];
        wmath::extract_shr_w<L, L, 0>(r, q, bs);
        const std::uint64_t rb = (q[0] >> (bs - 1)) & 1u;
        const std::uint64_t st = (q[0] & ((std::uint64_t(1) << (bs - 1)) - 1u)) | static_cast<std::uint64_t>(rem);
        inc_n<L>(r, rb & (static_cast<std::uint64_t>(st != 0) | (r[0] & 1u)));
        return finish_norm(r, Ba - Bb + bias - 1 + static_cast<long long>(T), out, k);
    }

    static bool div_newton(const std::uint64_t* a, const std::uint64_t* b, std::uint64_t* out, kind& k) noexcept {
        const long long Ba = static_cast<long long>(a[L - 1] >> nrest);
        const long long Bb = static_cast<long long>(b[L - 1] >> nrest);
        if (Ba == 0 || Bb == 0) return false;
        std::uint64_t an[L], vn[L], X[L + 1], q[L];
        norm_mant(a, an);
        norm_mant(b, vn);
        wmath::reciprocal_n<L>(X, vn);
        const bool rem = quot_newton(an, vn, X, q);
        return round_quot(q, rem, Ba, Bb, out, k);
    }

    static constexpr bool use_recip = MB / 64 == L - 1 && nrest >= 2 && nrest <= 60;
    static constexpr bool recip_newton = L >= FIZMO_WIDE_RECIP_NEWTON_LIMBS;

    struct recip {
        bool ok = false;
        long long Bb = 0;
        mdetail::small_div sd{};
        std::uint64_t vn[L] = {};
        std::uint64_t X[recip_newton ? L + 1 : 1] = {};
    };

    static void recip_init(const std::uint64_t* b, recip& r) noexcept {
        r.ok = false;
        if constexpr (use_recip) {
            const long long Bb = static_cast<long long>(b[L - 1] >> nrest);
            if (Bb == 0 || Bb >= static_cast<long long>(emax)) return;
            r.Bb = Bb;
            norm_mant(b, r.vn);
            if constexpr (recip_newton) wmath::reciprocal_n<L>(r.X, r.vn);
            else r.sd = mdetail::make_small_div(r.vn[L - 1]);
            r.ok = true;
        }
    }

    static bool div_recip(const std::uint64_t* a, const recip& r, std::uint64_t* out, kind& k) noexcept {
        if constexpr (use_recip) {
            if (!r.ok) return false;
            const long long Ba = static_cast<long long>(a[L - 1] >> nrest);
            if (Ba == 0) return false;
            std::uint64_t an[L], q[L];
            norm_mant(a, an);
            bool rem;
            if constexpr (recip_newton) rem = quot_newton(an, r.vn, r.X, q);
            else rem = quot_knuth(an, r.vn, r.sd, q);
            return round_quot(q, rem, Ba, r.Bb, out, k);
        } else {
            (void)a; (void)r; (void)out; (void)k;
            return false;
        }
    }

    static kind from_u64(std::uint64_t v, std::uint64_t* out) noexcept {
        const std::uint64_t buf[1] = { v };
        return pack_n<1>(buf, 0, false, out);
    }

    static kind from_significand(std::uint64_t sig, long long e, std::uint64_t* out) noexcept {
        const std::uint64_t buf[1] = { sig };
        return pack_n<1>(buf, e, false, out);
    }

    static kind add_fast(bool sa, const std::uint64_t* a, bool sb, const std::uint64_t* b, bool& sr, std::uint64_t* out) noexcept {
        if constexpr (use_norm) {
            kind k = kind::zero;
            if (add_norm(sa, a, sb, b, sr, out, k)) return k;
        }
#if defined(__SIZEOF_INT128__)
        if constexpr (use_u128) {
            kind k = kind::zero;
            if (add128(sa, a, sb, b, sr, out, k)) return k;
        }
#endif
        const bool swap = wmath::compare_n<L>(a, b) < 0;
        const std::uint64_t* x = swap ? b : a;
        const std::uint64_t* y = swap ? a : b;
        const bool sx = swap ? sb : sa;
        const bool sy = swap ? sa : sb;
        unpacked ux, uy;
        unpack(x, ux);
        unpack(y, uy);
        constexpr std::size_t N = L + 1;
        std::uint64_t A[N], B[N], S[N];
        A[0] = 0; B[0] = 0;
        for (std::size_t i = 0; i < L; ++i) { A[i + 1] = ux.m[i]; B[i + 1] = uy.m[i]; }
        wmath::shr_sticky_n<N>(B, ux.e - uy.e);
        if (sx == sy) {
            wmath::add_n<N>(S, A, B);
        } else {
            wmath::sub_n<N>(S, A, B);
            std::uint64_t nz = 0;
            for (std::size_t i = 0; i < N; ++i) nz |= S[i];
            if (nz == 0) { sr = false; for (std::size_t i = 0; i < L; ++i) out[i] = 0; return kind::zero; }
        }
        sr = sx;
        return pack_n<N>(S, ux.e - 64, false, out);
    }

    static kind mul_fast(const std::uint64_t* a, const std::uint64_t* b, std::uint64_t* out) noexcept {
        if constexpr (use_norm) {
            kind k = kind::zero;
            if (mul_norm(a, b, out, k)) return k;
        }
#if defined(__SIZEOF_INT128__)
        if constexpr (use_u128) {
            kind k = kind::zero;
            if (mul128(a, b, out, k)) return k;
        }
#endif
        unpacked ua, ub;
        unpack(a, ua);
        unpack(b, ub);
        std::uint64_t r[2 * L];
        wmath::mul_n<L>(r, ua.m, ub.m);
        return pack_n<2 * L>(r, ua.e + ub.e, false, out);
    }

    static kind div_fast(const std::uint64_t* a, const std::uint64_t* b, std::uint64_t* out) noexcept {
        if constexpr (use_norm && L >= FIZMO_WIDE_DIV_NEWTON_LIMBS) {
            kind k = kind::zero;
            if (div_newton(a, b, out, k)) return k;
        } else if constexpr (use_norm) {
            kind k = kind::zero;
            if (div_norm(a, b, out, k)) return k;
        }
#if defined(__SIZEOF_INT128__)
        if constexpr (use_u128) {
            kind k = kind::zero;
            if (div128(a, b, out, k)) return k;
        }
#endif
        unpacked ua, ub;
        unpack(a, ua);
        unpack(b, ub);
        normalize(ua);
        normalize(ub);
        constexpr std::size_t s = 63 - (MB % 64);
        std::uint64_t vn[L], un[2 * L + 1], q[L + 1];
        wmath::extract_shl<L, L>(vn, ub.m, s);
        wmath::extract_shl<L, 2 * L + 1>(un, ua.m, MB + 2 + s);
        wmath::knuth_div_n<2 * L, L>(q, un, vn);
        std::uint64_t rz = 0;
        for (std::size_t i = 0; i < L; ++i) rz |= un[i];
        return pack_n<L + 1>(q, ua.e - ub.e - (MI + 2), rz != 0, out);
    }

    static kind add(bool sa, const std::uint64_t* a, bool sb, const std::uint64_t* b, bool& sr, std::uint64_t* out) noexcept {
        unpacked ua, ub;
        unpack(a, ua);
        unpack(b, ub);
        std::uint64_t wa[W] = {}, wb[W] = {};
        for (std::size_t i = 0; i < L; ++i) { wa[i] = ua.m[i]; wb[i] = ub.m[i]; }
        long long er;
        if (ua.e > ub.e) {
            const long long d = ua.e - ub.e;
            if (d >= static_cast<long long>(TB) + 4) { sr = sa; return pack(wa, L, ua.e, false, out); }
            wmath::shl(wa, W, static_cast<std::size_t>(d));
            er = ub.e;
        } else if (ub.e > ua.e) {
            const long long d = ub.e - ua.e;
            if (d >= static_cast<long long>(TB) + 4) { sr = sb; return pack(wb, L, ub.e, false, out); }
            wmath::shl(wb, W, static_cast<std::size_t>(d));
            er = ua.e;
        } else {
            er = ua.e;
        }

        std::uint64_t r[W];
        if (sa == sb) {
            wmath::add(r, wa, wb, W);
            sr = sa;
            return pack(r, W, er, false, out);
        }
        const int c = wmath::compare(wa, wb, W);
        if (c == 0) { sr = false; for (std::size_t i = 0; i < L; ++i) out[i] = 0; return kind::zero; }
        if (c > 0) { wmath::sub(r, wa, wb, W); sr = sa; }
        else       { wmath::sub(r, wb, wa, W); sr = sb; }
        return pack(r, W, er, false, out);
    }

    static kind mul(const std::uint64_t* a, const std::uint64_t* b, std::uint64_t* out) noexcept {
        unpacked ua, ub;
        unpack(a, ua);
        unpack(b, ub);
        std::uint64_t r[W] = {};
        wmath::mul(r, ua.m, L, ub.m, L);
        return pack(r, W, ua.e + ub.e, false, out);
    }

    static void normalize(unpacked& u) noexcept {
        const long long lead = wmath::top_bit(u.m, L);
        if (lead >= 0 && lead < MI) {
            wmath::shl(u.m, L, static_cast<std::size_t>(MI - lead));
            u.e -= MI - lead;
        }
    }

    static bool square_above(const std::uint64_t* x, const std::uint64_t* n) noexcept {
        const long long hx = wmath::top_bit(x, W);
        if (hx < 0) return false;
        const std::size_t nx = static_cast<std::size_t>(hx / 64 + 1);
        if (2 * nx > W + 1) return true;
        std::uint64_t sq[2 * W] = {};
        wmath::mul(sq, x, nx, x, nx);
        return wmath::compare(sq, n, W) > 0;
    }

    static void isqrt(const std::uint64_t* n, std::uint64_t* x) noexcept {
        for (std::size_t i = 0; i < W; ++i) x[i] = 0;
        const long long nbits = wmath::top_bit(n, W) + 1;
        if (nbits <= 0) return;

        if (nbits <= 126) {
            const long double v = static_cast<long double>(n[0]) + static_cast<long double>(n[1]) * 18446744073709551616.0L;
            x[0] = static_cast<std::uint64_t>(std::sqrt(v));
        } else {
            const long long sh = 2 * (nbits / 4);
            std::uint64_t m[W];
            for (std::size_t i = 0; i < W; ++i) m[i] = n[i];
            wmath::shr(m, W, static_cast<std::size_t>(sh));
            isqrt(m, x);
            wmath::add_one(x, W);
            wmath::shl(x, W, static_cast<std::size_t>(sh / 2));
            std::uint64_t q[W], y[W];
            wmath::divide(q, W, n, W, x, W);
            wmath::add(y, x, q, W);
            wmath::shr(y, W, 1);
            for (std::size_t i = 0; i < W; ++i) x[i] = y[i];
        }

        std::uint64_t one[W] = {};
        one[0] = 1;
        while (square_above(x, n)) wmath::sub(x, x, one, W);
        for (;;) {
            std::uint64_t t[W];
            for (std::size_t i = 0; i < W; ++i) t[i] = x[i];
            wmath::add_one(t, W);
            if (square_above(t, n)) break;
            for (std::size_t i = 0; i < W; ++i) x[i] = t[i];
        }
    }

    static kind sqrt(const std::uint64_t* a, std::uint64_t* out) noexcept {
        unpacked ua;
        unpack(a, ua);
        normalize(ua);
        long long k = MI + 5;
        if (((ua.e - k) % 2 + 2) % 2 != 0) ++k;
        std::uint64_t n[W] = {};
        for (std::size_t i = 0; i < L; ++i) n[i] = ua.m[i];
        wmath::shl(n, W, static_cast<std::size_t>(k));
        std::uint64_t x[W];
        isqrt(n, x);
        std::uint64_t sq[2 * W] = {};
        const std::size_t nx = static_cast<std::size_t>(wmath::top_bit(x, W) / 64 + 1);
        wmath::mul(sq, x, nx, x, nx);
        bool sticky = false;
        for (std::size_t i = 0; i < W; ++i) if (sq[i] != n[i]) { sticky = true; break; }
        return pack(x, W, (ua.e - k) / 2, sticky, out);
    }

    static kind div(const std::uint64_t* a, const std::uint64_t* b, std::uint64_t* out) noexcept {
        unpacked ua, ub;
        unpack(a, ua);
        unpack(b, ub);
        normalize(ua);
        normalize(ub);
        std::uint64_t num[W] = {};
        for (std::size_t i = 0; i < L; ++i) num[i] = ua.m[i];
        wmath::shl(num, W, static_cast<std::size_t>(MI + 2));
        std::uint64_t q[W] = {};
        const bool rem = wmath::divide(q, W, num, W, ub.m, L);
        return pack(q, W, ua.e - ub.e - (MI + 2), rem, out);
    }
};

} // namespace fdetail
} // namespace multiprecision
} // namespace fizmo

#endif // FIZMO_MULTIPRECISION_WIDE_FLOAT_OPS_HPP
