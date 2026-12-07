#include "fizmo_library.hpp"

namespace fizmo {
namespace math {
namespace detail {

void sqrtrem_rec(const BigUInt& N, std::size_t k, BigUInt& s, BigUInt& r) {
    if (k <= 128) {
        s = isqrt_newton(N);
        r = N;
        r.sub_mutable(s * s);
        return;
    }
    BigUInt mask = BigUInt::one();
    mask.shift_left_mutable(k);
    mask.sub_small_mutable(1);
    BigUInt a0 = N;
    a0.and_mutable(mask);
    BigUInt a1 = N;
    a1.shift_right_mutable(k);
    a1.and_mutable(mask);
    BigUInt hi = N;
    hi.shift_right_mutable(2 * k);
    BigUInt s1, r1;
    sqrtrem_rec(hi, k / 2, s1, r1);
    BigUInt num = r1;
    num.shift_left_mutable(k);
    num.or_mutable(a1);
    BigUInt den = s1;
    den.shift_left_mutable(1);
    BigUInt u;
    BigUInt q = multiprecision::mdetail::divmod(num, den, u);
    s = s1;
    s.shift_left_mutable(k);
    s.add_mutable(q);
    r = u;
    r.shift_left_mutable(k);
    r.or_mutable(a0);
    const BigUInt q2 = q * q;
    if (!(r < q2)) {
        r.sub_mutable(q2);
    } else {
        r.add_mutable(s);
        r.add_mutable(s);
        r.sub_small_mutable(1);
        r.sub_mutable(q2);
        s.sub_small_mutable(1);
    }
}

BigUInt isqrt(const BigUInt& v) {
    if (v.is_undefined()) return v;
    const std::size_t L = v.bit_length();
    if (L <= 2) return v.is_zero() ? BigUInt::zero() : BigUInt::one();
    if (L <= 512) return isqrt_newton(v);
    std::size_t d = 0;
    while (((L + 3) / 4 >> d) > 64) ++d;
    const std::size_t unitk = std::size_t(1) << d;
    const std::size_t k = (((L + 3) / 4) + unitk - 1) / unitk * unitk;
    const std::size_t t = (4 * k - L) / 2;
    BigUInt N = v;
    N.shift_left_mutable(2 * t);
    BigUInt s, r;
    sqrtrem_rec(N, k, s, r);
    s.shift_right_mutable(t);
    return s;
}

BigUInt isqrt_newton(const BigUInt& v) {
    if (v.is_undefined()) return v;
    const std::size_t L = v.bit_length();
    if (L <= 2) return v.is_zero() ? BigUInt::zero() : BigUInt::one();
    BigUInt x;
#if defined(__SIZEOF_INT128__)
    if (L <= 128) {
        const unsigned __int128 vv = (v.limb_count() > 1) ? ((static_cast<unsigned __int128>(v.limbs()[1]) << 64) | v.limbs()[0]) : v.limbs()[0];
        const std::size_t hb = (L + 1) / 2;
        unsigned __int128 x = static_cast<unsigned __int128>(1) << hb;
        {
            const long double ld = std::sqrt(static_cast<long double>(static_cast<std::uint64_t>(vv >> 64)) * 18446744073709551616.0L + static_cast<long double>(static_cast<std::uint64_t>(vv)));
            if (ld >= 1.0L && ld < 18446744073709551615.0L) {
                const unsigned __int128 g = static_cast<unsigned __int128>(static_cast<std::uint64_t>(ld)) + 2;
                if (g * g > vv) x = g;
            }
        }
        for (;;) {
            const unsigned __int128 nr = (x + vv / x) >> 1;
            if (nr >= x) break;
            x = nr;
        }
        std::uint64_t r = (x >> 64) ? ~std::uint64_t(0) : static_cast<std::uint64_t>(x);
        while (static_cast<unsigned __int128>(r) * r > vv) --r;
        while (r != ~std::uint64_t(0) && static_cast<unsigned __int128>(r + 1) * (r + 1) <= vv) ++r;
        return BigUInt(r);
    }
#endif

    if (L <= 128) {
        x = BigUInt::one();
        x.shift_left_mutable((L + 1) / 2);                
    } else {
        const std::size_t h = L / 4;
        BigUInt top = v;
        top.shift_right_mutable(2 * h);
        x = isqrt_newton(top);
        x.add_small_mutable(1);
        x.shift_left_mutable(h);                           
    }

    for (;;) {
        BigUInt y = v / x;
        y.add_mutable(x);
        y.shift_right_mutable(1);
        if (!(y < x)) return x;
        x = std::move(y);
    }
}

BigFloat sqrt_finite(const BigFloat& x, const BigFloatContext& ctx) {
    const std::size_t   p    = ctx.precision;
    const BigUInt&      m    = x.significand();
    const std::size_t   L    = m.bit_length();
    const std::int64_t  e    = x.exponent();
    const std::size_t   need = 2 * (p + 2);
    std::size_t s = (L < need) ? (need - L) : 0;
    if ((e - static_cast<std::int64_t>(s)) % 2 != 0) ++s;
    if (L + s + 1 > BigUInt::max_bits) return BigFloat::undefined();
    BigUInt M = m;
    M.shift_left_mutable(s);
    BigUInt r = isqrt(M);
    const bool inexact = (r * r) < M;
    const std::int64_t re = (e - static_cast<std::int64_t>(s)) / 2;
    r.shift_left_mutable(1);
    if (inexact) r.add_small_mutable(1);
    return BigFloat(std::move(r), false, re - 1).rounded(ctx);
}

BigUInt icbrt(const BigUInt& v) {
    if (v.is_undefined()) return v;
    const std::size_t L = v.bit_length();
    if (L <= 3) return v.is_zero() ? BigUInt::zero() : BigUInt::one();
    BigUInt x;

    if (L <= 192) {
        x = BigUInt::one();
        x.shift_left_mutable((L + 2) / 3);                 
    } else {
        const std::size_t h = L / 6;
        BigUInt top = v;
        top.shift_right_mutable(3 * h);
        x = icbrt(top);
        x.add_small_mutable(1);
        x.shift_left_mutable(h);                           
    }

    for (;;) {
        BigUInt y = v / (x * x);
        BigUInt twice = x;
        twice.shift_left_mutable(1);
        y.add_mutable(twice);
        y.div_small_mutable(3);
        if (!(y < x)) return x;
        x = std::move(y);
    }
}

BigFloat cbrt_finite(const BigFloat& x, const BigFloatContext& ctx) {
    const std::size_t   p    = ctx.precision;
    const BigUInt&      m    = x.significand();
    const std::size_t   L    = m.bit_length();
    const std::int64_t  e    = x.exponent();
    const std::size_t   need = 3 * (p + 2);
    std::size_t s = (L < need) ? (need - L) : 0;
    std::int64_t rem = (e - static_cast<std::int64_t>(s)) % 3;
    if (rem < 0) rem += 3;
    s += static_cast<std::size_t>(rem);
    if (L + s + 1 > BigUInt::max_bits) return BigFloat::undefined();
    BigUInt M = m;
    M.shift_left_mutable(s);
    BigUInt r = icbrt(M);
    const bool inexact = (r * r * r) < M;
    const std::int64_t re = (e - static_cast<std::int64_t>(s)) / 3;
    r.shift_left_mutable(1);
    if (inexact) r.add_small_mutable(1);
    return BigFloat(std::move(r), x.signbit(), re - 1).rounded(ctx);
}

} // namespace detail
} // namespace math
} // namespace fizmo

namespace fizmo {
namespace math {

BigFloat sqrt(const BigFloat& x, const BigFloatContext& ctx) {
    if (x.is_nan())       return BigFloat::nan();
    if (x.is_undefined()) return BigFloat::undefined();
    if (x.is_indeterminate()) return BigFloat::indeterminate();
    if (x.is_zero())      return x;                       
    if (x.is_negative())  return BigFloat::nan();
    if (x.is_infinite())  return x;
    return detail::sqrt_finite(x, ctx);
}

BigFloat sqrt(const BigInt& x, const BigFloatContext& ctx) {
    if (x.is_nan())       return BigFloat::nan();
    if (x.is_undefined()) return BigFloat::undefined();
    if (x.is_indeterminate()) return BigFloat::indeterminate();
    return sqrt(BigFloat(x), ctx);
}

BigFloat cbrt(const BigFloat& x, const BigFloatContext& ctx) {
    if (x.is_nan())       return BigFloat::nan();
    if (x.is_undefined()) return BigFloat::undefined();
    if (x.is_indeterminate()) return BigFloat::indeterminate();
    if (x.is_zero() || x.is_infinite()) return x;
    return detail::cbrt_finite(x, ctx);
}

BigFloat cbrt(const BigInt& x, const BigFloatContext& ctx) {
    if (x.is_nan())       return BigFloat::nan();
    if (x.is_undefined()) return BigFloat::undefined();
    if (x.is_indeterminate()) return BigFloat::indeterminate();
    return cbrt(BigFloat(x), ctx);
}

} // namespace math
} // namespace fizmo
