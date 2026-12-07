#include "fizmo_library.hpp"

namespace fizmo {
namespace math {
namespace detail {

bool ziv_round_safe(const BigFloat& v, std::size_t w, std::size_t err, std::size_t prec) {
    if (!v.is_finite() || v.is_zero()) return false;
    BigUInt           m = v.significand();
    const std::size_t L = m.bit_length();
    std::size_t     len = L;
    if (L < w) { m.shift_left_mutable(w - L); len = w; }
    else       { err += L - w; }
    if (err + prec + 2 > len) return false;
    return multiprecision::constants::bfdetail::round_is_safe(m, prec, err);
}

BigFloat exp_taylor_small(const BigFloat& r, const BigFloatContext& wc, std::size_t splits, std::size_t& nterms) {
    const std::size_t p    = wc.precision;
    const BigFloat    y    = r.scaled_pow2(-static_cast<std::int64_t>(splits));
    BigFloat          term = BigFloat::one();
    BigFloat          sum  = BigFloat::one();
    std::size_t       n    = 1;

    for (;; ++n) {
        term = BigFloat::mul(term, y, wc);
        term = BigFloat::div(term, BigFloat(static_cast<std::uint64_t>(n)), wc);
        sum  = BigFloat::add(sum, term, wc);
        if (term.is_zero() || term.get_exp_base2() < -static_cast<std::int64_t>(p + 8)) break;
        if (n > p * 2 + 64) break;                      
    }

    nterms = n;
    for (std::size_t i = 0; i < splits; ++i) sum = BigFloat::mul(sum, sum, wc);
    return sum;
}

BigUInt fx_mul(const BigUInt& a, const BigUInt& b, std::size_t n) {
    BigUInt r = a * b;
    r.shift_right_mutable(n);
    return r;
}

std::size_t fx_reduce_steps(std::size_t n) noexcept {
    const double c = std::cbrt(static_cast<double>(n));
    std::size_t s = static_cast<std::size_t>(c * 0.9);
    if (s < 2) s = 2;
    return s;
}

bool to_fixed_floor(const BigFloat& x, std::size_t n, BigUInt& out) {
    if (x.is_zero()) { out = BigUInt::zero(); return true; }
    if (!x.is_finite() || x.signbit()) return false;
    out = x.significand();
    const std::int64_t sh = x.exponent() + static_cast<std::int64_t>(n);
    if (sh >= 0) out.shift_left_mutable(static_cast<std::size_t>(sh));
    else         out.shift_right_mutable(static_cast<std::size_t>(-sh));
    return true;
}

BigUInt exp_fx(const BigUInt& r, std::size_t n, std::size_t s, std::size_t& err_bits) {
    const std::size_t nw  = n + s;
    BigUInt           one = BigUInt::one();
    one.shift_left_mutable(nw);
    if (r.is_zero()) { err_bits = 0; BigUInt o = BigUInt::one(); o.shift_left_mutable(n); return o; }
    const double lr = static_cast<double>(r.bit_length()) - static_cast<double>(nw);
    std::size_t  T  = 1;
    double       lt = 0.0;
    for (;; ++T) {
        lt += lr - std::log2(static_cast<double>(T));
        if (lt < -static_cast<double>(nw) - 2.0) break;
        if (T > 4 * nw + 64) break;
    }
    std::size_t m = static_cast<std::size_t>(std::sqrt(static_cast<double>(T) / 1.5));
    if (m < 2) m = 2;
    if (m > T) m = T;
    std::vector<BigUInt> pw(m + 1);
    pw[0] = one;
    pw[1] = r;
    for (std::size_t i = 2; i <= m; ++i) pw[i] = fx_mul(pw[i - 1], r, nw);
    const std::size_t J   = (T + m) / m;
    BigUInt           acc = BigUInt::zero();
    for (std::size_t jj = J; jj-- > 0;) {
        const std::uint64_t k0 = static_cast<std::uint64_t>(jj) * m;
        BigUInt x = acc.is_zero() ? BigUInt::zero() : fx_mul(acc, pw[m], nw);
        for (std::size_t lvl = m; lvl >= 1; --lvl) {
            x.div_small_mutable(k0 + lvl);
            x.add_mutable(pw[lvl - 1]);
        }
        acc = std::move(x);
    }
    for (std::size_t i = 0; i < s; ++i) acc = fx_mul(acc, acc, nw);
    acc.shift_right_mutable(s);
    const std::size_t e0 = T + 2 * J + m + 8;
    err_bits = 4 + exp_bits_u64(e0);
    return acc;
}

std::vector<BigUInt> fx_powers(const BigUInt& w, std::size_t n, std::size_t m) {
    std::vector<BigUInt> pw(m + 1);
    pw[0] = BigUInt::one();
    pw[0].shift_left_mutable(n);
    if (m >= 1) pw[1] = w;
    for (std::size_t i = 2; i <= m; ++i) pw[i] = (i % 2 == 0) ? fx_mul(pw[i / 2], pw[i / 2], n) : fx_mul(pw[i - 1], w, n);
    return pw;
}

BigUInt fx_series(const std::vector<BigUInt>& pw, std::size_t n, std::size_t T, std::uint64_t (*d)(std::uint64_t)) {
    const std::size_t m   = pw.size() - 1;
    const std::size_t J   = (T + m) / m;
    BigUInt           acc = BigUInt::zero();
    for (std::size_t jj = J; jj-- > 0;) {
        const std::uint64_t k0 = static_cast<std::uint64_t>(jj) * m;
        BigUInt x = acc.is_zero() ? BigUInt::zero() : fx_mul(acc, pw[m], n);
        for (std::size_t lvl = m; lvl >= 1; --lvl) {
            x.div_small_mutable(d(k0 + lvl));
            x.add_mutable(pw[lvl - 1]);
        }
        acc = std::move(x);
    }
    return acc;
}

std::size_t fx_series_terms(double lw, std::size_t n, std::uint64_t (*d)(std::uint64_t)) {
    double      lt = 0.0;
    std::size_t T  = 1;
    for (;; ++T) {
        lt += lw - std::log2(static_cast<double>(d(T)));
        if (lt < -static_cast<double>(n) - 4.0) break;
        if (T > 4 * n + 64) break;
    }
    return T;
}

BigUInt exp_fx(const BigUInt& r, std::size_t n, std::size_t& err_bits) {
    return exp_fx(r, n, fx_reduce_steps(n), err_bits);
}

BigFloat exp_finite(const BigFloat& x, const BigFloatContext& ctx) {
    const std::size_t  p  = ctx.precision;
    const std::int64_t ex = x.get_exp_base2();
    if (ex >= 50) return x.signbit() ? BigFloat::zero() : BigFloat::infinity();
    if (ex < -static_cast<std::int64_t>(p + 4)) return BigFloat::add(BigFloat::one(), x, ctx);
    const std::size_t     ib = (ex > 0) ? static_cast<std::size_t>(ex) : 0;
    const BigFloatContext kc(ib + 64, RoundingMode::nearest_even);
    const BigFloat        q  = BigFloat::mul(x, multiprecision::constants::inv_ln2(kc), kc);
    BigInt                k  = q.get_integer_part();
    if (k.is_unordered()) return BigFloat::undefined();
    if (q.signbit() && !BigFloat(k).is_zero() && BigFloat::compare(BigFloat(k), q) != BigFloat::ordering::equal) k.sub_mutable(BigInt(static_cast<std::int64_t>(1)));
    else if (q.signbit() && BigFloat(k).is_zero()) k = BigInt(static_cast<std::int64_t>(-1));
    std::size_t guard = 24 + exp_bits_u64(p);

    for (;;) {
        const std::size_t   w     = p + guard;
        const std::uint64_t ak    = k.magnitude().is_zero() ? 0 : k.get_lowest_bits();
        const std::int64_t  ik    = k.is_negative() ? -static_cast<std::int64_t>(ak) : static_cast<std::int64_t>(ak);
        const std::size_t   kbits = exp_bits_u64(ak);
        BigFloat r = x;
        if (ak != 0) {
            const BigFloatContext rc(w + kbits + 8, RoundingMode::nearest_even);
            r = BigFloat::sub(x, BigFloat::mul(BigFloat(k), multiprecision::constants::ln2(rc), rc), rc);
        }
        if (r.signbit() && !r.is_zero()) { k.sub_mutable(BigInt(static_cast<std::int64_t>(1))); continue; }
        BigUInt R;
        if (!to_fixed_floor(r, w, R)) return BigFloat::undefined();
        if (R.bit_length() > w) { k.add_mutable(BigInt(static_cast<std::int64_t>(1))); continue; }
        std::size_t err = 0;
        BigUInt     M   = exp_fx(R, w, err);
        const BigFloat v(std::move(M), false, ik - static_cast<std::int64_t>(w));
        if (!v.is_finite() || v.is_zero()) return v;
        if (ziv_round_safe(v, w, err + 2, p)) return v.rounded(ctx);
        if (exp_guard_exhausted(p, guard)) return v.rounded(ctx);
        guard *= 2;
    }
}

} // namespace detail
} // namespace math
} // namespace fizmo

namespace fizmo {
namespace math {

BigFloat exp(const BigFloat& x, const BigFloatContext& ctx) {
    if (x.is_nan())       return BigFloat::nan();
    if (x.is_undefined()) return BigFloat::undefined();
    if (x.is_indeterminate()) return BigFloat::indeterminate();
    if (x.is_infinite())  return x.is_negative() ? BigFloat::zero() : BigFloat::infinity();
    if (x.is_zero())      return BigFloat::one();
    return detail::exp_finite(x, ctx);
}

BigFloat exp(const BigInt& x, const BigFloatContext& ctx) {
    if (x.is_nan())       return BigFloat::nan();
    if (x.is_undefined()) return BigFloat::undefined();
    if (x.is_indeterminate()) return BigFloat::indeterminate();
    return exp(BigFloat(x), ctx);
}

} // namespace math
} // namespace fizmo
