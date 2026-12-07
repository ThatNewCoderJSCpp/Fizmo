#include "fizmo_library.hpp"

namespace fizmo {
namespace math {

namespace fmdetail {

BigUInt fm_pow2_mod(std::uint64_t k, const BigUInt& m) {
    BigUInt r = BigUInt::one() % m;
    BigUInt b = BigUInt(std::uint64_t(2)) % m;
    while (k != 0) {
        if ((k & 1u) != 0) r = (r * b) % m;
        b = (b * b) % m;
        k >>= 1;
    }
    return r;
}

BigFloat fm_mode(const BigFloat& x, const BigFloat& y, fm_kind kind) {
    const bool xn = x.signbit();
    const bool yn = y.signbit();
    BigUInt Y;
    BigUInt R;
    std::int64_t e = 0;
    bool odd = false;
    if (BigFloat::compare(x.abs(), y.abs()) == BigFloat::ordering::less) {
        const std::int64_t ex = x.exponent();
        const std::int64_t ey = y.exponent();
        e = ex < ey ? ex : ey;
        R = x.significand() << static_cast<std::size_t>(ex - e);
        Y = y.significand() << static_cast<std::size_t>(ey - e);
    } else {
        const std::int64_t ex = x.exponent();
        const std::int64_t ey = y.exponent();
        BigUInt R2;
        if (ex >= ey) {
            Y = y.significand();
            const BigUInt Y2 = Y << 1;
            const std::uint64_t k = static_cast<std::uint64_t>(ex) - static_cast<std::uint64_t>(ey);
            if (k <= 4096) R2 = (x.significand() << static_cast<std::size_t>(k)) % Y2;
            else           R2 = ((x.significand() % Y2) * fm_pow2_mod(k, Y2)) % Y2;
            e = ey;
        } else {
            Y = y.significand() << static_cast<std::size_t>(ey - ex);
            R2 = x.significand() % (Y << 1);
            e = ex;
        }
        if (R2 >= Y) {
            odd = true;
            R2 = R2 - Y;
        }
        R = std::move(R2);
    }
    if (R.is_zero()) return BigFloat::zero(kind == fm_kind::euclid_v ? false : (kind == fm_kind::floor_v ? yn : xn));
    bool neg = xn;
    switch (kind) {
        case fm_kind::trunc_v:
            break;
        case fm_kind::floor_v:
            if (xn != yn) { R = Y - R; neg = yn; }
            break;
        case fm_kind::euclid_v:
            if (xn) R = Y - R;
            neg = false;
            break;
        case fm_kind::nearest_v: {
            const BigUInt twice = R << 1;
            const bool up = (twice >= Y) && !(twice == Y && !odd);
            if (up) { R = Y - R; neg = !xn; }
            if (R.is_zero()) return BigFloat::zero(xn);
            break;
        }
    }
    return BigFloat(std::move(R), neg, e);
}

} // namespace fmdetail

BigFloat fmod(const BigFloat& x, const BigFloat& y) {
    if (x.is_nan() || y.is_nan()) return BigFloat::nan();
    if (x.is_undefined() || y.is_undefined()) return BigFloat::undefined();
    if (x.is_indeterminate() || y.is_indeterminate()) return BigFloat::indeterminate();
    if (y.is_zero()) return BigFloat::undefined();
    if (x.is_infinite()) return BigFloat::undefined();
    if (x.is_zero() || y.is_infinite()) return x;
    return fmdetail::fm_mode(x, y, fmdetail::fm_kind::trunc_v);
}

BigUInt gcd(const BigUInt& a, const BigUInt& b) {
    BigUInt x = a;
    BigUInt y = b;

    while (!y.is_zero()) {
        BigUInt r = x % y;
        if (r.is_undefined()) return r;
        x = std::move(y);
        y = std::move(r);
    }

    return x;
}

BigUInt lcm(const BigUInt& a, const BigUInt& b) {
    if (a.is_undefined() || b.is_undefined()) return BigUInt::undefined();
    if (a.is_zero() || b.is_zero()) return BigUInt::zero();
    const BigUInt g = gcd(a, b);
    if (g.is_undefined()) return g;
    return (a / g) * b;
}

BigFloat trunc(const BigFloat& x) {
    if (x.is_unordered() || x.is_infinite() || x.is_zero()) return x;
    return BigFloat(x.get_integer_part());
}

namespace {

BigFloatContext exact_context(const BigFloat& x) {
    const std::int64_t e = x.exponent();
    const std::size_t whole = e > 0 ? static_cast<std::size_t>(e) : 0;
    return BigFloatContext(BigFloatContext::clamp_precision(x.significand().bit_length() + whole + 4), RoundingMode::nearest_even);
}

}

BigFloat round(const BigFloat& x) {
    if (x.is_unordered() || x.is_infinite() || x.is_zero()) return x;
    const BigFloatContext ctx = exact_context(x);
    const BigFloat t = trunc(x);
    const BigFloat fraction = BigFloat::sub(x, t, ctx);
    const BigFloat half("0.5");
    if (fraction >= half) return BigFloat::add(t, BigFloat(1), ctx);
    if (fraction <= -half) return BigFloat::sub(t, BigFloat(1), ctx);
    return t;
}

BigFloat floor(const BigFloat& x) {
    if (x.is_unordered() || x.is_infinite() || x.is_zero()) return x;
    const BigFloat t = trunc(x);
    return x < t ? BigFloat::sub(t, BigFloat(1), exact_context(x)) : t;
}

BigFloat ceiling(const BigFloat& x) {
    if (x.is_unordered() || x.is_infinite() || x.is_zero()) return x;
    const BigFloat t = trunc(x);
    return x > t ? BigFloat::add(t, BigFloat(1), exact_context(x)) : t;
}

} // namespace math
} // namespace fizmo
