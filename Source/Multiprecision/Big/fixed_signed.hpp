#ifndef FIZMO_MULTIPRECISION_BIG_FIXED_SIGNED_HPP
#define FIZMO_MULTIPRECISION_BIG_FIXED_SIGNED_HPP

#include <cstdint>
#include <cstddef>

#include "big_float.hpp"
#include "../limb_kernels.hpp"

namespace fizmo {
namespace multiprecision {

class FixedSigned {
private:
    budetail::limb_vec m_w;
    std::size_t        m_frac = 0;
    std::size_t        m_int  = 1;

    static void neg_range(std::uint64_t* x, std::size_t lo, std::size_t hi) noexcept {
        unsigned char c = 1;
        for (std::size_t t = lo; t < hi; ++t) {
            const std::uint64_t v = ~x[t] + c;
            c = static_cast<unsigned char>(c && v == 0);
            x[t] = v;
        }
    }

public:
    FixedSigned() = default;

    FixedSigned(std::size_t frac_bits, std::size_t int_limbs) : m_frac((frac_bits + 63) / 64), m_int(int_limbs == 0 ? 1 : int_limbs) {
        m_w.resize(m_frac + m_int);
        for (std::size_t i = 0; i < m_w.size(); ++i) m_w[i] = 0;
    }

    std::size_t frac_limbs() const noexcept { return m_frac; }
    std::size_t frac_bits()  const noexcept { return 64 * m_frac; }
    std::size_t int_limbs()  const noexcept { return m_int; }
    std::size_t limbs()      const noexcept { return m_w.size(); }

    std::uint64_t*       data()       noexcept { return m_w.data(); }
    const std::uint64_t* data() const noexcept { return m_w.data(); }

    bool is_negative() const noexcept { return !m_w.empty() && static_cast<std::int64_t>(m_w[m_w.size() - 1]) < 0; }

    bool is_zero() const noexcept {
        for (std::size_t i = 0; i < m_w.size(); ++i) if (m_w[i] != 0) return false;
        return true;
    }

    void set_zero() noexcept { for (std::size_t i = 0; i < m_w.size(); ++i) m_w[i] = 0; }

    void negate(std::size_t lo = 0) noexcept { neg_range(m_w.data(), lo, m_w.size()); }

    std::size_t window_low(std::size_t bits) const noexcept {
        const std::size_t n = (bits + 63) / 64;
        return (n >= m_frac) ? 0 : (m_frac - n);
    }

    bool assign(const BigUInt& mag, bool neg, std::int64_t exp2) {
        set_zero();
        if (mag.is_undefined()) return false;
        if (mag.is_zero()) return true;
        const std::int64_t sh = exp2 + static_cast<std::int64_t>(64 * m_frac);
        BigUInt m = mag;
        if (sh >= 0) m.shift_left_mutable(static_cast<std::size_t>(sh));
        else         m.shift_right_mutable(static_cast<std::size_t>(-sh));
        if (m.limb_count() > m_w.size() || (m.limb_count() == m_w.size() && static_cast<std::int64_t>(m.limbs()[m.limb_count() - 1]) < 0)) return false;
        for (std::size_t i = 0; i < m.limb_count(); ++i) m_w[i] = m.limbs()[i];
        if (neg) negate();
        return true;
    }

    bool assign(const BigFloat& v) {
        if (!v.is_finite()) return false;
        if (v.is_zero()) { set_zero(); return true; }
        return assign(v.significand(), v.signbit(), v.exponent());
    }

    void add(const FixedSigned& o, std::size_t lo = 0) noexcept {
        const std::size_t n = m_w.size();
        mdetail::add_n(m_w.data() + lo, m_w.data() + lo, o.m_w.data() + lo, n - lo);
    }

    void sub(const FixedSigned& o, std::size_t lo = 0) noexcept {
        const std::size_t n = m_w.size();
        mdetail::sub_n(m_w.data() + lo, m_w.data() + lo, o.m_w.data() + lo, n - lo);
    }

    void div_small(const SmallDivisor& d, std::size_t lo = 0) noexcept {
        const mdetail::small_div& sd = d.detail();
        const std::size_t         n  = m_w.size();
        std::uint64_t*            x  = m_w.data();
        const std::int64_t        dv = static_cast<std::int64_t>(sd.d);
        const std::int64_t        top = static_cast<std::int64_t>(x[n - 1]);
        std::int64_t q = top / dv;
        std::int64_t r = top - q * dv;
        if (r < 0) { --q; r += dv; }
        x[n - 1] = static_cast<std::uint64_t>(q);
        std::uint64_t rr = static_cast<std::uint64_t>(r) << sd.sh;
        const unsigned ls = 64u - sd.sh;

        for (std::size_t t = n - 1; t-- > lo;) {
            const std::uint64_t v  = x[t];
            const std::uint64_t nh = sd.sh ? (rr | (v >> ls)) : rr;
            const std::uint64_t nl = v << sd.sh;
            x[t] = mdetail::udiv_qrnnd_preinv_flat(nh, nl, sd.dn, sd.di, rr);
        }
    }

    void mul_small(std::uint64_t m, std::size_t lo = 0) noexcept {
        const std::size_t n   = m_w.size();
        const bool        neg = is_negative();
        if (neg) neg_range(m_w.data(), lo, n);
        mdetail::mul_1(m_w.data() + lo, m_w.data() + lo, n - lo, m);
        if (neg) neg_range(m_w.data(), lo, n);
    }

    BigFloat to_big_float() const {
        const std::size_t n   = m_w.size();
        const bool        neg = is_negative();
        budetail::limb_vec v;
        v.resize(n);
        for (std::size_t i = 0; i < n; ++i) v[i] = m_w[i];
        if (neg) neg_range(v.data(), 0, n);
        std::size_t k = n;
        while (k > 1 && v[k - 1] == 0) --k;
        v.set_size_unchecked(k);
        return BigFloat(BigUInt(std::move(v)), neg, -static_cast<std::int64_t>(64 * m_frac));
    }

    BigUInt magnitude_scaled() const {
        const std::size_t n   = m_w.size();
        budetail::limb_vec v;
        v.resize(n);
        for (std::size_t i = 0; i < n; ++i) v[i] = m_w[i];
        if (is_negative()) neg_range(v.data(), 0, n);
        std::size_t k = n;
        while (k > 1 && v[k - 1] == 0) --k;
        v.set_size_unchecked(k);
        return BigUInt(std::move(v));
    }
};

} // namespace multiprecision

namespace math {
using multiprecision::FixedSigned;
using multiprecision::SmallDivisor;
} // namespace math
} // namespace fizmo

#endif // FIZMO_MULTIPRECISION_BIG_FIXED_SIGNED_HPP
