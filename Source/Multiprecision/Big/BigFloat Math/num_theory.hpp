#ifndef FIZMO_MULTIPRECISION_BIG_NUM_THEORY_HPP
#define FIZMO_MULTIPRECISION_BIG_NUM_THEORY_HPP

#include "abs_min_max.hpp"

namespace fizmo {
namespace math {

BigFloat fmod(const BigFloat& x, const BigFloat& y);

BigUInt gcd(const BigUInt& a, const BigUInt& b);

BigUInt lcm(const BigUInt& a, const BigUInt& b);

namespace fmdetail {

enum class fm_kind { trunc_v, floor_v, euclid_v, nearest_v };

BigFloat fm_mode(const BigFloat& x, const BigFloat& y, fm_kind k);

} // namespace fmdetail

BigFloat trunc(const BigFloat& x);

BigFloat round(const BigFloat& x);

BigFloat floor(const BigFloat& x);

BigFloat ceiling(const BigFloat& x);

inline BigFloat mod_floor(const BigFloat& x, const BigFloat& y) {
    BigFloat r = fmod(x, y);
    if (!r.is_finite() || r.is_zero() || !y.is_finite()) return r;
    return fmdetail::fm_mode(x, y, fmdetail::fm_kind::floor_v);
}

inline BigFloat mod_euclid(const BigFloat& x, const BigFloat& y) {
    BigFloat r = fmod(x, y);
    if (!r.is_finite() || r.is_zero() || !y.is_finite()) return r;
    return fmdetail::fm_mode(x, y, fmdetail::fm_kind::euclid_v);
}

inline BigFloat remainder(const BigFloat& x, const BigFloat& y) {
    BigFloat r = fmod(x, y);
    if (!r.is_finite() || r.is_zero() || !y.is_finite()) return r;
    return fmdetail::fm_mode(x, y, fmdetail::fm_kind::nearest_v);
}

} // namespace math
} // namespace fizmo

#endif // FIZMO_MULTIPRECISION_BIG_NUM_THEORY_HPP