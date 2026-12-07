#include "fizmo_library.hpp"

namespace fizmo {
namespace math {
namespace ztdetail {

double zt_to_double(const BigFloat& x) {
    if (x.is_zero()) return 0.0;
    const double m = std::exp2(gmdetail::gm_log2_fine(x));
    return x.signbit() ? -m : m;
}

BigFloat zt_one_minus(const BigFloat& x) {                      
    if (x.is_zero()) return BigFloat::one();
    const std::int64_t e   = x.get_exp_base2();
    const std::int64_t top = (e > 0) ? e : 0;
    const std::int64_t lsb = (x.exponent() < 0) ? x.exponent() : 0;
    const std::size_t  p   = BigFloatContext::clamp_precision(static_cast<std::size_t>(top - lsb) + 3);
    return BigFloat::sub(BigFloat::one(), x, BigFloatContext(p, RoundingMode::nearest_even));
}

void zt_reduce_half(const BigFloat& y, BigFloat& f, bool& flip) {
    const BigInt q = y.get_integer_part();
    f    = y.get_fractional_part();
    flip = q.is_odd();
    if (f.is_zero()) return;
    if (BigFloat::compare(f.abs(), BigFloat::one().scaled_pow2(-1)) != BigFloat::ordering::greater) return;
    const BigFloatContext ec(BigFloatContext::clamp_precision(static_cast<std::size_t>(-f.exponent()) + 4), RoundingMode::nearest_even);
    f    = f.signbit() ? BigFloat::add(f, BigFloat::one(), ec) : BigFloat::sub(f, BigFloat::one(), ec);
    flip = !flip;
}

BigFloat zt_sticky(const BigFloat& base, bool neg, std::size_t gap, const BigFloatContext& ctx) {
    const BigFloatContext hc(BigFloatContext::clamp_precision(gap + 16), RoundingMode::nearest_even);
    return BigFloat::add(base, BigFloat::one(neg).scaled_pow2(-static_cast<std::int64_t>(gap)), hc).rounded(ctx);
}

bool zt_safe(const BigFloat& v, std::size_t want, double lost, std::size_t prec) {
    if (v.is_zero()) return false;
    BigUInt           sig = v.significand();
    const std::size_t L   = sig.bit_length();
    if (L < want) sig.shift_left_mutable(want - L);                     
    const double e = std::ceil(lost) + ((L > want) ? static_cast<double>(L - want) : 0.0);
    if (!(e + 4.0 < static_cast<double>(sig.bit_length()))) return false;
    const std::size_t err = (e <= 0.0) ? 0 : static_cast<std::size_t>(e);
    return multiprecision::constants::bfdetail::round_is_safe(sig, prec, err + 2);
}

std::size_t zt_guard0(const BigFloat& s) {
    const std::int64_t e = s.get_exp_base2();
    return 32 + ((e > 0 && e < 4096) ? static_cast<std::size_t>(e) : 0);
}

std::vector<BigFloat> zt_powers_exp(const BigFloat& s, std::uint64_t M, const BigFloatContext& wc) {
    std::vector<BigFloat>      pw(static_cast<std::size_t>(M) + 1, BigFloat::one());
    std::vector<std::uint64_t> spf(static_cast<std::size_t>(M) + 1, 0);

    for (std::uint64_t k = 2; k <= M; ++k) {
        if (spf[k] == 0) {
            for (std::uint64_t j = k; j <= M; j += k) if (spf[j] == 0) spf[j] = k;
        }

        if (spf[k] == k) pw[k] = exp(-BigFloat::mul(s, ln(BigFloat(k), wc), wc), wc);
        else             pw[k] = BigFloat::mul(pw[spf[k]], pw[k / spf[k]], wc);
    }

    return pw;
}

namespace {

void zt_raw_divsmall(std::uint64_t* x, std::size_t len, std::uint64_t d) {
    const unsigned      sh = static_cast<unsigned>(__builtin_clzll(d));
    const std::uint64_t dn = d << sh;
    const std::uint64_t di = static_cast<std::uint64_t>(~static_cast<unsigned __int128>(0) / dn);
    std::uint64_t rr = 0;
    for (std::size_t t = len; t-- > 0;) {
        const std::uint64_t v  = x[t];
        const std::uint64_t nh = sh ? (rr | (v >> (64 - sh))) : rr;
        const std::uint64_t nl = v << sh;
        unsigned __int128 qq = static_cast<unsigned __int128>(di) * nh;
        qq += (static_cast<unsigned __int128>(nh + 1) << 64) | nl;
        std::uint64_t       q1 = static_cast<std::uint64_t>(qq >> 64);
        const std::uint64_t q0 = static_cast<std::uint64_t>(qq);
        std::uint64_t rem = nl - q1 * dn;
        { const std::uint64_t mk = static_cast<std::uint64_t>(0) - static_cast<std::uint64_t>(rem > q0); q1 += mk; rem += dn & mk; }
        if (__builtin_expect(rem >= dn, 0)) { ++q1; rem -= dn; }
        x[t] = q1;
        rr   = rem;
    }
}

BigUInt zt_one_minus_pow_raw(std::uint64_t m, unsigned q, std::uint64_t D, std::size_t W) {
    const std::size_t n = W / 64 + 3;
    std::vector<std::uint64_t> t(n + 3, 0), acc(n + 3, 0);
    {
        const std::size_t pos = W - q;
        t[pos / 64] = m << (pos % 64);
        if (pos % 64 != 0) t[pos / 64 + 1] = m >> (64 - pos % 64);
    }
    std::size_t len = n;
    zt_raw_divsmall(t.data(), len, D);
    while (len > 0 && t[len - 1] == 0) --len;
    for (std::uint64_t j = 2; len > 0; ++j) {
        const unsigned __int128 N  = (static_cast<unsigned __int128>(j - 1) << q) - m;
        const std::uint64_t     Nl = static_cast<std::uint64_t>(N);
        const std::uint64_t     Nh = static_cast<std::uint64_t>(N >> 64);
        std::uint64_t c0 = 0, c1 = 0;
        unsigned char cy = 0;
        for (std::size_t i = 0; i < len; ++i) {
            const std::uint64_t     ti = t[i];
            const std::uint64_t     ai = acc[i];
            const std::uint64_t     s1 = ai + ti;
            const unsigned char     k1 = s1 < ai;
            const std::uint64_t     s2 = s1 + cy;
            cy     = static_cast<unsigned char>(k1 | (s2 < s1));
            acc[i] = s2;
            const unsigned __int128 x = static_cast<unsigned __int128>(ti) * Nl + c0;
            const unsigned __int128 y = static_cast<unsigned __int128>(ti) * Nh + c1 + static_cast<std::uint64_t>(x >> 64);
            t[i] = static_cast<std::uint64_t>(x);
            c0   = static_cast<std::uint64_t>(y);
            c1   = static_cast<std::uint64_t>(y >> 64);
        }
        for (std::size_t i = len; cy && i < acc.size(); ++i) { acc[i] += 1; cy = acc[i] == 0; }
        t[len]     = c0;
        t[len + 1] = c1;
        std::size_t ln = len + 2;
        const std::uint64_t d  = j * D;
        const unsigned      sh = static_cast<unsigned>(__builtin_clzll(d));
        const std::uint64_t dn = d << sh;
        const std::uint64_t di = static_cast<std::uint64_t>(~static_cast<unsigned __int128>(0) / dn);
        std::uint64_t rr = 0, p1 = 0, p2 = 0;
        for (std::size_t i = ln; i-- > 0;) {
            const std::uint64_t v  = t[i];
            const std::uint64_t nh = sh ? (rr | (v >> (64 - sh))) : rr;
            const std::uint64_t nl = v << sh;
            unsigned __int128 qq = static_cast<unsigned __int128>(di) * nh;
            qq += (static_cast<unsigned __int128>(nh + 1) << 64) | nl;
            std::uint64_t       q1 = static_cast<std::uint64_t>(qq >> 64);
            const std::uint64_t q0 = static_cast<std::uint64_t>(qq);
            std::uint64_t rem = nl - q1 * dn;
            { const std::uint64_t mk = static_cast<std::uint64_t>(0) - static_cast<std::uint64_t>(rem > q0); q1 += mk; rem += dn & mk; }
            if (__builtin_expect(rem >= dn, 0)) { ++q1; rem -= dn; }
            rr = rem;
            if (q == 0) {
                t[i] = q1;
            } else {
                if (i + 1 < ln) t[i + 1] = (p1 >> q) | (p2 << (64 - q));
                p2 = p1;
                p1 = q1;
            }
        }
        if (q != 0) t[0] = (p1 >> q) | (p2 << (64 - q));
        while (ln > 0 && t[ln - 1] == 0) --ln;
        len = ln;
    }
    std::size_t al = acc.size();
    while (al > 1 && acc[al - 1] == 0) --al;
    multiprecision::budetail::limb_vec lv;
    lv.resize(al);
    for (std::size_t i = 0; i < al; ++i) lv[i] = acc[i];
    BigUInt r = multiprecision::constants::bfdetail::unit(W);
    r.sub_mutable(BigUInt(std::move(lv)));
    return r;
}

} // namespace

BigUInt zt_one_minus_pow(std::uint64_t m, unsigned q, std::uint64_t u, std::uint64_t D, std::size_t W) {
    using multiprecision::constants::bfdetail::unit;
    if (u == 1 && q < 64 && W >= q + 64 && D >= 2 && D < (std::uint64_t(1) << 32) && m != 0 && (q == 63 || m < (std::uint64_t(1) << q))) return zt_one_minus_pow_raw(m, q, D, W);
    BigUInt t = unit(W);
    t.mul_small_mutable(m);
    t.shift_right_mutable(q);
    t.mul_small_mutable(u);
    t.div_small_mutable(D);
    BigUInt acc = t;
    BigUInt v;
    const bool fuse = D < (std::uint64_t(1) << 40);

    for (std::uint64_t j = 2; !t.is_zero(); ++j) {
        v = t;
        v.mul_small_mutable(m);
        v.shift_right_mutable(q);
        t.mul_small_mutable(j - 1);
        t.sub_mutable(v);
        if (u != 1) t.mul_small_mutable(u);
        if (fuse) t.div_small_mutable(j * D);
        else { t.div_small_mutable(j); t.div_small_mutable(D); }
        acc.add_mutable(t);
    }

    BigUInt r = unit(W);
    r.sub_mutable(acc);
    return r;
}

BigUInt zt_one_minus_pow_x(std::uint64_t m, unsigned q, unsigned e, std::uint64_t D, std::size_t W) {
    using multiprecision::constants::bfdetail::unit;
    BigUInt t = unit(W + e);
    t.mul_small_mutable(m);
    t.shift_right_mutable(q);
    t.div_small_mutable(D);
    BigUInt             acc  = t;
    const std::uint64_t jcap = ~std::uint64_t(0) / D;

    for (std::uint64_t j = 2; !t.is_zero(); ++j) {
        t.mul_small_mutable(((j - 1) << q) - m);
        if (e >= q) t.shift_left_mutable(e - q); else t.shift_right_mutable(q - e);
        if (j <= jcap) t.div_small_mutable(j * D);
        else { t.div_small_mutable(j); t.div_small_mutable(D); }
        acc.add_mutable(t);
    }

    BigUInt r = unit(W);
    r.sub_mutable(acc);
    return r;
}

BigUInt zt_one_minus_pow_short(std::uint64_t m, unsigned q, std::uint64_t D, std::size_t W) {
    if (q < 64 && W >= q + 64 && D >= 2 && D < (std::uint64_t(1) << 32) && m != 0 && m < (std::uint64_t(1) << q)) return zt_one_minus_pow_raw(m, q, D, W);
    return zt_one_minus_pow_x(m, q, 0, D, W);
}

BigUInt zt_atanh_pow2_fixed(unsigned e, std::uint64_t v, std::size_t W) {
    using multiprecision::constants::bfdetail::unit;
    BigUInt term = unit(W + e);
    term.div_small_mutable(v);
    BigUInt sum = term;

    for (std::uint64_t k = 3; ; k += 2) {
        term.shift_left_mutable(2 * e);
        term.div_small_mutable(v);
        term.div_small_mutable(v);
        if (term.is_zero()) break;
        BigUInt t = term;
        t.div_small_mutable(k);
        if (t.is_zero()) break;
        sum.add_mutable(t);
    }

    return sum;
}

bool zt_short_fraction(const BigUInt& ffix, std::size_t W, unsigned qmax, std::uint64_t& m, unsigned& q, BigUInt& fl) {
    using multiprecision::constants::bfdetail::unit;
    BigUInt hi = ffix;
    hi.shift_right_mutable(W - qmax);
    m  = hi.is_zero() ? 0 : hi.get_lowest_bits();
    q  = qmax;
    hi.shift_left_mutable(W - qmax);
    fl = ffix;
    fl.sub_mutable(hi);
    while (m != 0 && (m & 1u) == 0 && q > 0) { m >>= 1; --q; }
    return fl.is_zero();
}

std::uint64_t zt_d_even(std::uint64_t i) { return (2 * i - 1) * (2 * i); }
std::uint64_t zt_d_odd(std::uint64_t i)  { return (2 * i) * (2 * i + 1); }

BigUInt zt_exp_small_neg(const BigUInt& y, std::size_t W) {
    using multiprecision::constants::bfdetail::unit;
    if (y.is_zero()) return unit(W);
    const BigUInt w  = ::fizmo::math::detail::fx_mul(y, y, W);
    const double  lw = w.is_zero() ? -static_cast<double>(W) - 8.0 : static_cast<double>(w.bit_length()) - static_cast<double>(W);
    const std::size_t T = ::fizmo::math::detail::fx_series_terms(lw, W, zt_d_even) + 1;
    std::size_t m = static_cast<std::size_t>(std::sqrt(static_cast<double>(2 * T)));
    if (m < 1) m = 1;
    const std::vector<BigUInt> pw = ::fizmo::math::detail::fx_powers(w, W, m);
    BigUInt ch = (m >= 1 && T >= 1) ? ::fizmo::math::detail::fx_series(pw, W, T, zt_d_even) : unit(W);
    BigUInt sh = ::fizmo::math::detail::fx_series(pw, W, T, zt_d_odd);
    sh = ::fizmo::math::detail::fx_mul(sh, y, W);
    ch.sub_mutable(sh);
    return ch;
}

bool zt_split(const BigFloat& s, std::size_t W, std::int64_t& n, BigUInt& ffix) {
    using multiprecision::constants::bfdetail::unit;
    if (!s.is_finite()) return false;
    ffix = BigUInt::zero();
    if (s.is_zero()) { n = 0; return true; }
    const BigUInt&     M = s.significand();
    const std::int64_t E = s.exponent();

    if (E >= 0) {
        if (static_cast<std::int64_t>(M.bit_length()) + E > 40) return false;
        n = static_cast<std::int64_t>(M.get_lowest_bits() << E);
        if (s.signbit()) n = -n;
        return true;
    }

    const std::size_t e  = static_cast<std::size_t>(-E);
    BigUInt           ip = M;
    ip.shift_right_mutable(e);
    if (ip.bit_length() > 40) return false;
    BigUInt fr = M;
    BigUInt mask = unit(e);
    mask.sub_small_mutable(1);
    fr.and_mutable(mask);
    n = static_cast<std::int64_t>(ip.is_zero() ? 0 : ip.get_lowest_bits());
    if (e <= W) fr.shift_left_mutable(W - e); else fr.shift_right_mutable(e - W);

    if (!s.signbit()) {
        ffix = std::move(fr);
        return true;
    }

    n = -n;
    if (fr.is_zero()) return true;
    n -= 1;
    ffix = unit(W);
    ffix.sub_mutable(fr);
    return true;
}

namespace {

struct zt_bseries {
    std::size_t              Lf = 0;
    std::size_t              FB = 0;
    std::size_t              nc = 0;
    std::vector<FixedSigned> CA;
    std::vector<double>      lc;
};

bool zt_bs_build(const BigUInt& ffix, std::size_t W, double ljmin, zt_bseries& bs) {
    using multiprecision::constants::bfdetail::unit;
    bs.Lf = (W + 63) / 64;
    bs.FB = bs.Lf * 64;
    BigUInt fb = ffix;
    fb.shift_left_mutable(bs.FB - W);
    const BigUInt one = unit(bs.FB);
    BigUInt       c   = one;
    for (std::uint64_t i = 0; ; ++i) {
        if (c.is_zero()) break;
        const double l = static_cast<double>(c.bit_length()) - static_cast<double>(bs.FB);
        FixedSigned row(bs.FB, 1);
        if (!row.assign(c, (i & 1u) != 0, -static_cast<std::int64_t>(bs.FB))) return false;
        bs.CA.push_back(std::move(row));
        bs.lc.push_back(l);
        if (l - static_cast<double>(i) * ljmin < -static_cast<double>(bs.FB) - 8.0) break;
        if (i > 16 * W) return false;
        BigUInt g = fb;
        g.add_mutable(one.mul_small(i));
        c = ::fizmo::math::detail::fx_mul(c, g, bs.FB);
        c.div_small_mutable(i + 1);
    }
    bs.nc = bs.lc.size();
    return bs.nc > 0;
}

BigUInt zt_bs_eval(const zt_bseries& bs, std::uint64_t j, std::size_t wj) {
    const double      ljj = std::log2(static_cast<double>(j));
    std::size_t       I   = 0;
    while (I + 1 < bs.nc && bs.lc[I + 1] - static_cast<double>(I + 1) * ljj >= -static_cast<double>(wj) - 8.0) ++I;
    const double      ljl = ljj - 1.0e-9;
    const std::size_t gd  = 8 + zt_bitlen(I + 1);
    FixedSigned       acc(bs.FB, 1);
    auto lowlimb = [&](std::size_t i) -> std::size_t {
        const double v  = static_cast<double>(wj + gd) - std::floor(static_cast<double>(i) * ljl);
        const double vb = std::min(std::max(v, 1.0), static_cast<double>(bs.FB));
        return acc.window_low(static_cast<std::size_t>(vb));
    };
    const SmallDivisor dj(j);
    std::size_t lo = lowlimb(I);
    acc.add(bs.CA[I], lo);
    for (std::size_t i = I; i-- > 0;) {
        lo = lowlimb(i);
        acc.div_small(dj, lo);
        acc.add(bs.CA[i], lo);
    }
    if (acc.is_negative()) return BigUInt::zero();
    return acc.magnitude_scaled();
}

} // namespace

std::vector<BigFloat> zt_powers(const BigFloat& s, std::uint64_t M, const BigFloatContext& wc) {
    using multiprecision::constants::bfdetail::unit;
    using multiprecision::constants::bfdetail::fx_mul;
    using multiprecision::constants::bfdetail::atanh_inv_fixed;
    using multiprecision::constants::bfdetail::ln2_fixed;
    const std::size_t W = wc.precision + 2 * zt_bitlen(M) + zt_bitlen(wc.precision) + 24;
    std::int64_t      n = 0;
    BigUInt           ffix;
    if (M < 2 || M >= (std::uint64_t(1) << 32) || !zt_split(s, W, n, ffix)) return zt_powers_exp(s, M, wc);
    const std::uint64_t an = static_cast<std::uint64_t>(n < 0 ? -n : n);
    if (static_cast<double>(an) * std::log2(static_cast<double>(M)) > 64.0 * static_cast<double>(wc.precision) + 4096.0) return zt_powers_exp(s, M, wc);

    std::vector<BigFloat>      pw(static_cast<std::size_t>(M) + 1, BigFloat::one());
    std::vector<std::uint64_t> spf(static_cast<std::size_t>(M) + 1, 0);
    const bool                 frac = !ffix.is_zero();
    std::uint64_t              m = 0;
    unsigned                   q = 62;
    BigUInt                    fl = BigUInt::zero();

    bool short_f = false;

    if (frac) {
        BigUInt lo = ffix;
        BigUInt msk = unit(W - 40);
        msk.sub_small_mutable(1);
        lo.and_mutable(msk);
        if (lo.is_zero()) {
            BigUInt hi = ffix;
            hi.shift_right_mutable(W - 40);
            m = hi.get_lowest_bits();
            q = 40;
            while ((m & 1u) == 0 && q > 0) { m >>= 1; --q; }
            short_f = true;
        }
    }

    if (frac && !short_f) {
        BigUInt hi = ffix;
        hi.shift_right_mutable(W - 62);
        m  = hi.is_zero() ? 0 : hi.get_lowest_bits();
        hi.shift_left_mutable(W - 62);
        fl = ffix;
        fl.sub_mutable(hi);
        while (m != 0 && (m & 1u) == 0 && q > 0) { m >>= 1; --q; }
    }

    const bool          use_lo = frac && !fl.is_zero();
    zt_bseries          bs;
    bool                bs_tried = false;
    bool                bs_ok    = false;
    BigUInt             L2     = BigUInt::zero();
    std::vector<BigUInt> P, L;
    if (frac) P.assign(static_cast<std::size_t>(M) + 1, unit(W));
    if (use_lo) L.assign(static_cast<std::size_t>(M) + 1, BigUInt::zero());

    for (std::uint64_t k = 2; k <= M; ++k) {
        if (spf[k] == 0) {
            for (std::uint64_t j = k; j <= M; j += k) if (spf[j] == 0) spf[j] = k;
        }

        const std::uint64_t a = spf[k], b = k / spf[k];

        if (a != k) {
            if (use_lo) { L[k] = L[a]; L[k].add_mutable(L[b]); }
            if (frac && !use_lo) {
                P[k] = fx_mul(P[a], P[b], W);
                if (n == 0) {
                    pw[k] = BigFloat(P[k], false, -static_cast<std::int64_t>(W)).rounded(wc);
                } else if (static_cast<double>(an) * std::log2(static_cast<double>(k)) < 62.0) {
                    std::uint64_t kn = 1;
                    for (std::uint64_t t = 0; t < an; ++t) kn *= k;
                    if (n > 0) {
                        BigUInt q = P[k];
                        q.shift_left_mutable(64);
                        q.div_small_mutable(kn);
                        pw[k] = BigFloat(std::move(q), false, -static_cast<std::int64_t>(W) - 64).rounded(wc);
                    } else {
                        pw[k] = BigFloat(P[k].mul_small(kn), false, -static_cast<std::int64_t>(W)).rounded(wc);
                    }
                } else {
                    pw[k] = BigFloat::mul(pw[a], pw[b], wc);
                }
                continue;
            }
            if (frac) P[k] = fx_mul(P[a], P[b], W);
            pw[k] = BigFloat::mul(pw[a], pw[b], wc);
            continue;
        }

        BigFloat v = BigFloat::one();

        if (frac && use_lo && W >= zt_exp_path_min_bits && k >= 11) {
            if (!bs_tried) {
                bs_tried = true;
                bs_ok    = zt_bs_build(ffix, W, std::log2(10.0), bs);
            }
            if (bs_ok) {
                BigUInt R = zt_bs_eval(bs, k - 1, W + 8);
                if (!R.is_zero()) {
                    R.shift_right_mutable(bs.FB - W);
                    BigUInt pk = ::fizmo::math::detail::fx_mul(P[k - 1], R, W);
                    P[k] = pk;
                    BigFloat v(std::move(pk), false, -static_cast<std::int64_t>(W));
                    if (n != 0) {
                        const BigFloat kn(hzdetail::hz_upow(BigUInt(k), an));
                        v = (n > 0) ? BigFloat::div(v, kn, wc) : BigFloat::mul(v, kn, wc);
                    } else {
                        v = v.rounded(wc);
                    }
                    pw[k] = std::move(v);
                    continue;
                }
            }
        }

        if (frac && use_lo && W >= zt_exp_path_min_bits) {
            if (k == 2) L[k] = ln2_fixed(W);
            else {
                BigUInt t = atanh_inv_fixed(2 * k - 1, W);
                t.shift_left_mutable(1);
                L[k] = L[k - 1];
                L[k].add_mutable(t);
            }
            if (L2.is_zero()) L2 = ln2_fixed(W);
            BigUInt y = ::fizmo::math::detail::fx_mul(ffix, L[k], W);
            std::uint64_t sh = 0;
            {
                BigUInt q2 = y;
                q2.shift_left_mutable(8);
                q2 = q2 / L2;
                sh = q2.get_lowest_bits() >> 8;
            }
            BigUInt r = y;
            r.sub_mutable(L2.mul_small(sh));
            while (!(r < L2)) { r.sub_mutable(L2); ++sh; }
            BigUInt arg = L2;
            arg.sub_mutable(r);
            std::size_t eb = 0;
            BigUInt pk = ::fizmo::math::detail::exp_fx(arg, W, eb);
            pk.shift_right_mutable(static_cast<std::size_t>(sh) + 1);
            P[k] = pk;
            BigFloat v(std::move(pk), false, -static_cast<std::int64_t>(W));
            if (n != 0) {
                const BigFloat kn(hzdetail::hz_upow(BigUInt(k), an));
                v = (n > 0) ? BigFloat::div(v, kn, wc) : BigFloat::mul(v, kn, wc);
            } else {
                v = v.rounded(wc);
            }
            pw[k] = std::move(v);
            continue;
        }

        if (frac) {
            if (short_f)     P[k] = fx_mul(P[k - 1], zt_one_minus_pow_short(m, q, k, W), W);
            else if (m != 0) P[k] = fx_mul(P[k - 1], zt_one_minus_pow(m, q, 1, k, W), W);
            else        P[k] = P[k - 1];
            BigUInt pk = P[k];

            if (use_lo) {
                if (k == 2) L[k] = ln2_fixed(W);
                else {
                    BigUInt t = atanh_inv_fixed(2 * k - 1, W);
                    t.shift_left_mutable(1);
                    L[k] = L[k - 1];
                    L[k].add_mutable(t);
                }
                pk = fx_mul(pk, zt_exp_small_neg(fx_mul(fl, L[k], W), W), W);
            }

            v = BigFloat(std::move(pk), false, -static_cast<std::int64_t>(W));
        }

        if (n != 0) {
            const BigFloat kn(hzdetail::hz_upow(BigUInt(k), an));
            v = (n > 0) ? BigFloat::div(v, kn, wc) : BigFloat::mul(v, kn, wc);
        } else {
            v = v.rounded(wc);
        }

        pw[k] = std::move(v);
    }

    return pw;
}

std::vector<BigFloat> zt_powers_graded(const BigFloat& s, std::uint64_t M, const BigFloatContext& wc, double rate) {
    using multiprecision::constants::bfdetail::unit;
    using multiprecision::constants::bfdetail::fx_mul;
    if (!(rate > 0.0) || M < 2 || M >= (std::uint64_t(1) << 32)) return zt_powers(s, M, wc);
    const std::size_t G = 2 * zt_bitlen(M) + zt_bitlen(wc.precision) + 24;
    const std::size_t W = wc.precision + G;
    std::int64_t      n = 0;
    BigUInt           ffix;
    if (!zt_split(s, W, n, ffix) || ffix.is_zero()) return zt_powers(s, M, wc);
    const std::uint64_t an = static_cast<std::uint64_t>(n < 0 ? -n : n);
    if (static_cast<double>(an) * std::log2(static_cast<double>(M)) > 64.0 * static_cast<double>(wc.precision) + 4096.0) return zt_powers(s, M, wc);
    std::uint64_t m = 0;
    unsigned      q = 62;
    bool          short_f = false;
    bool          full    = false;
    {
        BigUInt lo  = ffix;
        BigUInt msk = unit(W - 40);
        msk.sub_small_mutable(1);
        lo.and_mutable(msk);
        if (lo.is_zero()) {
            BigUInt hi = ffix;
            hi.shift_right_mutable(W - 40);
            m = hi.get_lowest_bits();
            q = 40;
            while ((m & 1u) == 0 && q > 0) { m >>= 1; --q; }
            short_f = true;
        } else {
            BigUInt hi = ffix;
            hi.shift_right_mutable(W - 62);
            m = hi.is_zero() ? 0 : hi.get_lowest_bits();
            hi.shift_left_mutable(W - 62);
            BigUInt fl = ffix;
            fl.sub_mutable(hi);
            if (!fl.is_zero()) full = true;
            while (m != 0 && (m & 1u) == 0 && q > 0) { m >>= 1; --q; }
        }
    }
    auto scale = [&](std::uint64_t k) -> std::size_t {
        const double v = static_cast<double>(W) - rate * static_cast<double>(k - 1);
        const double lo = static_cast<double>(64 + G);
        return (v < lo) ? (64 + G) : static_cast<std::size_t>(v);
    };
    zt_bseries bs;
    BigFloat   Ff;
    if (full) {
        if (W < zt_exp_path_min_bits || !zt_bs_build(ffix, W, std::log2(10.0), bs)) return zt_powers(s, M, wc);
        Ff = BigFloat(ffix, false, -static_cast<std::int64_t>(W));
    }
    std::vector<BigFloat>      pw(static_cast<std::size_t>(M) + 1, BigFloat::one());
    std::vector<std::uint64_t> spf(static_cast<std::size_t>(M) + 1, 0);
    std::vector<BigUInt>       P(static_cast<std::size_t>(M) + 1);
    std::vector<std::size_t>   S(static_cast<std::size_t>(M) + 1, W);
    P[1] = unit(W);
    auto take = [&](std::uint64_t i, std::size_t sk) {
        BigUInt t = P[i];
        if (S[i] > sk) t.shift_right_mutable(S[i] - sk);
        return t;
    };
    for (std::uint64_t k = 2; k <= M; ++k) {
        if (spf[k] == 0) {
            for (std::uint64_t j = k; j <= M; j += k) if (spf[j] == 0) spf[j] = k;
        }
        const std::uint64_t   a  = spf[k], b = k / spf[k];
        const std::size_t     sk = scale(k);
        const BigFloatContext oc(BigFloatContext::clamp_precision(sk - G), RoundingMode::nearest_even);
        if (a != k) {
            P[k] = fx_mul(take(a, sk), take(b, sk), sk);
        } else if (full && k < 11) {
            const BigFloatContext ec(BigFloatContext::clamp_precision(sk + 16), RoundingMode::nearest_even);
            const BigFloat        e = exp(-BigFloat::mul(Ff, ln(BigFloat(k), ec), ec), ec);
            if (!::fizmo::math::detail::to_fixed_floor(e, sk, P[k])) return zt_powers(s, M, wc);
        } else if (full) {
            BigUInt R = zt_bs_eval(bs, k - 1, sk + 8);
            if (R.is_zero()) return zt_powers(s, M, wc);
            R.shift_right_mutable(bs.FB - sk);
            P[k] = fx_mul(take(k - 1, sk), R, sk);
        } else if (m == 0) {
            P[k] = take(k - 1, sk);
        } else {
            P[k] = fx_mul(take(k - 1, sk), short_f ? zt_one_minus_pow_short(m, q, k, sk) : zt_one_minus_pow(m, q, 1, k, sk), sk);
        }
        S[k] = sk;
        if (n == 0) {
            pw[k] = BigFloat(P[k], false, -static_cast<std::int64_t>(sk)).rounded(oc);
        } else if (static_cast<double>(an) * std::log2(static_cast<double>(k)) < 62.0) {
            std::uint64_t kn = 1;
            for (std::uint64_t t = 0; t < an; ++t) kn *= k;
            if (n > 0) {
                BigUInt v = P[k];
                v.shift_left_mutable(64);
                v.div_small_mutable(kn);
                pw[k] = BigFloat(std::move(v), false, -static_cast<std::int64_t>(sk) - 64).rounded(oc);
            } else {
                pw[k] = BigFloat(P[k].mul_small(kn), false, -static_cast<std::int64_t>(sk)).rounded(oc);
            }
        } else {
            const BigFloat kn(hzdetail::hz_upow(BigUInt(k), an));
            const BigFloat v(P[k], false, -static_cast<std::int64_t>(sk));
            pw[k] = (n > 0) ? BigFloat::div(v, kn, oc) : BigFloat::mul(v, kn, oc);
        }
    }
    return pw;
}

void zt_borwein_step(BigUInt& c, std::uint64_t n, std::uint64_t i) {
    c.mul_small_mutable(2 * (n + i - 1));
    c.mul_small_mutable(n - i + 1);
    c.div_small_mutable(i * (2 * i - 1));
}

bool zt_em_tail(const BigFloat& s, const BigFloat& om, const BigFloat& Nb, const BigFloat& NS, std::size_t w, BigFloat& out, std::uint64_t& terms) {
    using multiprecision::constants::bfdetail::unit;
    const BigFloatContext wc(w, RoundingMode::nearest_even);
    const double          wd  = static_cast<double>(w);
    const double          lS  = NS.is_zero() ? 0.0 : gmdetail::gm_log2_fine(NS.abs());
    BigFloat S = -BigFloat::div(BigFloat::mul(NS, Nb, wc), om, wc);
    S = BigFloat::add(S, NS.scaled_pow2(-1), wc);
    const BigFloat s2  = BigFloat::mul(s, s, wc);
    const BigFloat N2  = BigFloat::mul(Nb, Nb, wc);
    const BigFloat iN2 = N2.reciprocal(wc);
    auto qj = [&](std::uint64_t j, const BigFloatContext& c) {
        BigFloat q = BigFloat::add(s2, BigFloat::mul(s, BigFloat(4 * j - 1), c), c);
        return BigFloat::add(q, BigFloat((2 * j) * (2 * j - 1)), c);
    };
    const std::uint64_t J0 = static_cast<std::uint64_t>(wd / 16.0) + 8;
    multiprecision::constants::detail::tangent_reserve(static_cast<std::size_t>(J0) + 2);
    BigFloat      U    = BigFloat::div(s, BigFloat::mul(Nb, BigFloat(static_cast<std::uint64_t>(2)), wc), wc);
    double        prev = std::numeric_limits<double>::infinity();
    std::uint64_t j    = 1;
    const std::uint64_t cap = 64 * static_cast<std::uint64_t>(w) + 64;
    bool done = false;
    for (; j < J0 && j <= cap; ++j) {
        const BigFloat b = multiprecision::constants::bernoulli_float(2 * j, wc);
        const BigFloat T = BigFloat::mul(BigFloat::mul(b, U, wc), NS, wc);
        const double   lt = T.is_zero() ? -1.0e18 : gmdetail::gm_log2_fine(T.abs());
        if (lt < lS - wd - 4.0) { done = true; break; }
        if (j > 3 && lt > prev) return false;
        prev = lt;
        S = BigFloat::add(S, T, wc);
        U = BigFloat::mul(BigFloat::mul(U, qj(j, wc), wc), iN2, wc);
        U = BigFloat::div(U, BigFloat((2 * j + 1) * (2 * j + 2)), wc);
    }
    if (!done) {
        BigFloat f = BigFloat::one();
        for (std::uint64_t t = 2; t <= 2 * j; ++t) f = BigFloat::mul(f, BigFloat(t), wc);
        const BigFloat tp  = multiprecision::constants::two_pi(wc);
        BigFloat       tpp = BigFloat::one();
        {
            BigFloat b = tp;
            for (std::uint64_t e = 2 * j; e != 0; e >>= 1) {
                if (e & 1u) tpp = BigFloat::mul(tpp, b, wc);
                if (e > 1)  b = BigFloat::mul(b, b, wc);
            }
        }
        BigFloat R = BigFloat::div(BigFloat::mul(U, f, wc), tpp, wc);
        R = BigFloat::mul(R, NS, wc).scaled_pow2(1);
        const BigFloat i4 = BigFloat::mul(BigFloat::mul(tp, tp, wc), N2, wc).reciprocal(wc);
        std::vector<BigUInt> zk;
        const std::size_t    zw = w + 8;
        {
            const BigUInt top = unit(zw);
            for (std::uint64_t k = 2; ; ++k) {
                BigUInt d = BigUInt::one();
                BigUInt b(k);
                for (std::uint64_t e = 2 * j; e != 0; e >>= 1) {
                    if (e & 1u) d = d * b;
                    if (e > 1)  b = b * b;
                    if (d.bit_length() > zw + 2) break;
                }
                if (d.bit_length() > zw) break;
                zk.push_back(top / d);
            }
        }
        std::vector<SmallDivisor> zd;
        zd.reserve(zk.size());
        for (std::size_t i = 0; i < zk.size(); ++i) zd.emplace_back((i + 2) * (i + 2));
        for (; j <= cap; ++j) {
            const double lt = R.is_zero() ? -1.0e18 : gmdetail::gm_log2_fine(R.abs());
            if (lt < lS - wd - 4.0) { done = true; break; }
            if (lt > prev) return false;
            prev = lt;
            const double q = wd + lt - lS + 24.0;
            const std::size_t pr = (q < 64.0) ? 64 : (q < wd ? static_cast<std::size_t>(q) : w);
            const BigFloatContext tc(pr, RoundingMode::nearest_even);
            BigUInt zs = BigUInt::zero();
            for (const BigUInt& v : zk) zs.add_mutable(v);
            const BigFloat z = BigFloat::add(BigFloat::one(), BigFloat(zs, false, -static_cast<std::int64_t>(zw)), tc);
            BigFloat T = BigFloat::mul(R, z, tc);
            if (j % 2 == 0) T = -T;
            S = BigFloat::add(S, T, wc);
            R = BigFloat::mul(BigFloat::mul(R, qj(j, tc), tc), i4, tc);
            for (std::size_t i = 0; i < zk.size(); ++i) zk[i].div_small_mutable(zd[i]);
            while (!zk.empty() && zk.back().is_zero()) zk.pop_back();
        }
    }
    if (!done) return false;
    out   = S;
    terms = j;
    return true;
}

std::uint64_t zt_em_terms(std::size_t w, double sd) {
    return static_cast<std::uint64_t>(std::ceil(static_cast<double>(w) * 0.6931471805599453 / 6.283185307179586 * 1.06 + 0.5 * std::fabs(sd) + 8.0));
}

zt_val zt_em(const BigFloat& s, const BigFloat& om, std::size_t want) {
    const double sd = zt_to_double(s);
    if (!(sd >= 0.5) || sd > 1.0e6) return zt_val{BigFloat::undefined(), 0.0};
    const std::size_t     w = want + 32 + zt_bitlen(want);
    const BigFloatContext wc(w, RoundingMode::nearest_even);
    const std::uint64_t   N = zt_em_terms(w, sd);
    if (N >= (std::uint64_t(1) << 20)) return zt_val{BigFloat::undefined(), 0.0};
    const std::vector<BigFloat> pw = zt_powers(s, N, wc);
    BigFloat S = BigFloat::zero();
    for (std::uint64_t k = 1; k < N; ++k) S = BigFloat::add(S, pw[k], wc);
    BigFloat      tail;
    std::uint64_t jt = 0;
    if (!zt_em_tail(s, om, BigFloat(N), pw[N], w, tail, jt)) return zt_val{BigFloat::undefined(), 0.0};
    S = BigFloat::add(S, tail, wc);
    const double units = 4.0 * static_cast<double>(N + jt) + 16.0;
    return zt_val{S.rounded(BigFloatContext(want, RoundingMode::nearest_even)), std::log2(units) - 30.0 > 2.0 ? std::log2(units) - 30.0 : 2.0};
}

zt_val zt_core(const BigFloat& s, const BigFloat& om, std::size_t want) {
    const BigFloatContext wc(want, RoundingMode::nearest_even);
    if (BigFloat::compare(s, BigFloat(static_cast<std::uint64_t>(want + 2))) != BigFloat::ordering::less) return zt_val{BigFloat::one(), 1.0};
    const double        sd = zt_to_double(s);
    const double        as = std::fabs(sd);
    const std::uint64_t nb = static_cast<std::uint64_t>(std::ceil((static_cast<double>(want) + 3.0) / 2.5431)) + 1;
    std::uint64_t K = 0;

    if (sd >= 2.0) {                                                    
        for (std::uint64_t k = 2; k <= nb / 2; ++k) {
            const double kd = static_cast<double>(k);
            if (-sd * std::log2(kd) + std::log2(1.0 + kd / (sd - 1.0)) <= -static_cast<double>(want) - 3.0) { K = k; break; }
        }
    }

    if (K != 0) {
        const std::uint64_t         M  = K - 1;
        const std::vector<BigFloat> pw = zt_powers(s, M, wc);
        const std::int64_t          F  = static_cast<std::int64_t>(want + zt_bitlen(M)) + 2;
        BigInt A(static_cast<std::int64_t>(0));
        for (std::uint64_t k = 1; k <= M; ++k) A.add_mutable(pw[k].scaled_pow2(F).get_integer_part());
        const double ce = 3.0 * as * std::log(static_cast<double>(M) + 1.0) + 2.0 * std::log2(static_cast<double>(M) + 1.0) + 3.0;
        return zt_val{BigFloat(A).scaled_pow2(-F).rounded(wc), std::log2(ce + 2.0) + 1.0};
    }

    if (want >= zt_em_min_bits) {
        const zt_val e = zt_em(s, om, want);
        if (e.v.is_finite()) return e;
    }
    const std::uint64_t         n  = nb;
    const std::vector<BigFloat> pw = zt_powers(s, n, wc);
    BigUInt c  = BigUInt::one();
    BigUInt dn = BigUInt::one();

    for (std::uint64_t i = 1; i <= n; ++i) {
        zt_borwein_step(c, n, i);
        dn.add_mutable(c);
    }

    const std::int64_t F = static_cast<std::int64_t>(want + zt_bitlen(n)) + 2 - (static_cast<std::int64_t>(dn.bit_length()) - 1);
    BigInt  A(static_cast<std::int64_t>(0));
    BigUInt dk = BigUInt::one();
    c = BigUInt::one();

    for (std::uint64_t k = 0; k < n; ++k) {
        BigUInt e = dn;
        e.sub_mutable(dk);
        const BigInt t = BigFloat::mul(BigFloat(e), pw[k + 1], wc).scaled_pow2(F).get_integer_part();
        if (k & 1u) A.sub_mutable(t); else A.add_mutable(t);
        zt_borwein_step(c, n, k + 1);
        dk.add_mutable(c);
    }

    const BigFloat h   = BigFloat::mul(om, multiprecision::constants::ln2(wc), wc).scaled_pow2(-1);
    const BigFloat em1 = (sd >= 1.5) ? BigFloat::sub(pw[2].scaled_pow2(1), BigFloat::one(), wc) : BigFloat::mul(sinh(h, wc), exp(h, wc), wc).scaled_pow2(1);
    const BigFloat q   = BigFloat::div(BigFloat(A).scaled_pow2(-F), BigFloat::mul(BigFloat(dn), em1, wc), wc);
    const double ce  = 3.0 * as * std::log(static_cast<double>(n) + 1.0) + 2.0 * std::log2(static_cast<double>(n) + 1.0) + 4.0;
    const double ah  = std::fabs(zt_to_double(h));
    const double tot = (0.25 + 2.0 * std::sqrt(static_cast<double>(n)) * ce + 1.0) / 0.6 + (6.0 + 5.0 * ah) + 3.0;
    return zt_val{-q, std::log2(tot) + 1.0};                         
}

zt_shift::zt_shift(const BigFloat& s, std::size_t want) : s_(s), want_(want), wb_(0), n_(0), k_(0) {
    const double as = std::fabs(zt_to_double(s));
    n_  = static_cast<std::uint64_t>(std::ceil((0.7625 * static_cast<double>(want + 40) + as + 8.0) / 6.283185307179586 * 1.15 + 8.0));
    wb_ = want + 40 + zt_bitlen(n_);
}

bool zt_shift::bern_at(std::size_t j) {
    using multiprecision::constants::bfdetail::unit;
    if (bern_.size() > j) return true;
    const BigFloat        one = BigFloat::one();
    const BigFloatContext bc(wb_, RoundingMode::nearest_even);
    const BigFloatContext fc(wb_ + 16, RoundingMode::nearest_even);
    const std::size_t     J0 = wb_ / 16 + 8;
    if (bern_.empty()) bern_.push_back(BigFloat::zero());
    while (bern_.size() <= j) {
        const std::size_t i = bern_.size();
        if (i < J0) {
            if (fact_i_ == 0 || fact_i_ + 1 != i) {
                fact_ = one;
                for (std::uint64_t t = 2; t <= 2 * i; ++t) fact_ = BigFloat::mul(fact_, BigFloat(t), fc);
            } else {
                fact_ = BigFloat::mul(fact_, BigFloat(static_cast<std::uint64_t>((2 * i - 1) * (2 * i))), fc);
            }
            fact_i_ = i;
            bern_.push_back(BigFloat::div(multiprecision::constants::bernoulli_float(2 * i, BigFloatContext(wb_ + 8, RoundingMode::nearest_even)), fact_, bc));
            continue;
        }
        const std::size_t zw = wb_ + 16;
        if (zk_.empty() && !zinit_) {
            zinit_ = true;
            const BigUInt top = unit(zw);
            for (std::uint64_t k = 2; ; ++k) {
                BigUInt d = BigUInt::one();
                BigUInt b(k);
                for (std::uint64_t e = 2 * (i - 1); e != 0; e >>= 1) {
                    if (e & 1u) d = d * b;
                    if (e > 1)  b = b * b;
                    if (d.bit_length() > zw + 2) break;
                }
                if (d.bit_length() > zw) break;
                zk_.push_back(top / d);
            }
            BigUInt zs = BigUInt::zero();
            for (const BigUInt& v : zk_) zs.add_mutable(v);
            zprev_ = BigFloat::add(one, BigFloat(zs, false, -static_cast<std::int64_t>(zw)), fc);
            const BigFloat tp = multiprecision::constants::two_pi(fc);
            i4p2_ = BigFloat::mul(tp, tp, fc).reciprocal(fc);
        }
        if (zkd_.size() < zk_.size()) {
            zkd_.clear();
            for (std::size_t t = 0; t < zk_.size(); ++t) zkd_.emplace_back((t + 2) * (t + 2));
        }
        for (std::size_t t = 0; t < zk_.size(); ++t) zk_[t].div_small_mutable(zkd_[t]);
        while (!zk_.empty() && zk_.back().is_zero()) zk_.pop_back();
        BigUInt zs = BigUInt::zero();
        for (const BigUInt& v : zk_) zs.add_mutable(v);
        const BigFloat zc = BigFloat::add(one, BigFloat(zs, false, -static_cast<std::int64_t>(zw)), fc);
        BigFloat b = BigFloat::mul(bern_[i - 1], BigFloat::div(zc, zprev_, fc), fc);
        b = -BigFloat::mul(b, i4p2_, bc);
        zprev_ = zc;
        bern_.push_back(b);
    }
    return true;
}

zt_val zt_shift::at(std::uint64_t k) {
    return at(k, want_);
}

zt_val zt_shift::at(std::uint64_t k, std::size_t prec) {
    const BigFloat    one = BigFloat::one();
    const BigFloat    sig = hzdetail::hz_xadd(zt_one_minus(s_), BigFloat(k));
    const std::size_t pr  = std::min(prec, want_) + 24 + zt_bitlen(n_);
    if (!started_ || k < k_ || pr > F_) {
        const BigFloatContext ic(BigFloatContext::clamp_precision(pr + 16), RoundingMode::nearest_even);
        const std::vector<BigFloat> pw = zt_powers(sig, n_, ic);
        P_.assign(static_cast<std::size_t>(n_) + 1, BigUInt());
        for (std::uint64_t n = 1; n <= n_; ++n) {
            if (!::fizmo::math::detail::to_fixed_floor(pw[n], pr, P_[n])) return zt_val{BigFloat::undefined(), 0.0};
        }
        F_       = pr;
        nact_    = n_;
        started_ = true;
        k_       = k;
    } else {
        if (pr < F_) {
            for (std::uint64_t n = 1; n <= nact_; ++n) P_[n].shift_right_mutable(F_ - pr);
            F_ = pr;
        }
        if (Pd_.size() <= n_) {
            Pd_.clear();
            for (std::uint64_t n = 0; n <= n_; ++n) Pd_.emplace_back(n < 2 ? 2 : n);
        }
        for (std::uint64_t j = k_; j < k; ++j) {
            for (std::uint64_t n = 2; n <= nact_; ++n) P_[n].div_small_mutable(Pd_[n]);
            while (nact_ > 1 && P_[nact_].is_zero()) --nact_;
        }
        k_ = k;
    }
    const BigFloatContext wc(BigFloatContext::clamp_precision(F_ + 8), RoundingMode::nearest_even);
    const double          wd   = static_cast<double>(F_);
    const double          sd   = zt_to_double(sig);
    const std::uint64_t   lim  = std::min<std::uint64_t>(nact_, n_ - 1);
    BigUInt               S;
    bool                  done = nact_ < n_ || P_[n_].is_zero();
    for (std::uint64_t n = 1; n <= lim; ++n) {
        if (P_[n].is_zero()) { done = true; break; }
        S.add_mutable(P_[n]);
        if (!done && sd > 1.0) {
            const double m  = static_cast<double>(n + 1);
            const double tb = -sd * std::log2(m) + std::log2(1.0 + m / (sd - 1.0));
            if (tb < -wd) { done = true; break; }
        }
    }
    BigFloat sum(std::move(S), false, -static_cast<std::int64_t>(F_));
    if (!done) {
        const BigFloat Nb(n_);
        const BigFloat pN(P_[n_], false, -static_cast<std::int64_t>(F_));
        const BigFloat sm1 = hzdetail::hz_xadd(sig, one, true);
        if (sm1.is_zero()) return zt_val{BigFloat::undefined(), 0.0};
        sum = BigFloat::add(sum, BigFloat::div(BigFloat::mul(pN, Nb, wc), sm1, wc), wc);
        sum = BigFloat::add(sum, pN.scaled_pow2(-1), wc);
        BigFloat w    = BigFloat::div(BigFloat::mul(pN, sig, wc), Nb, wc);
        double   prev = std::numeric_limits<double>::infinity();
        for (std::size_t j = 1;; ++j) {
            if (!bern_at(j)) return zt_val{BigFloat::undefined(), 0.0};
            std::size_t p = F_;
            if (j > 1 && prev < 0.0 && std::isfinite(prev)) {
                const double q = wd + prev + 24.0;
                p = (q < 64.0) ? 64 : (q < wd ? static_cast<std::size_t>(q) : F_);
            }
            const BigFloatContext tc(p, RoundingMode::nearest_even);
            const BigFloat term = BigFloat::mul(w, bern_[j].rounded(tc), tc);
            const double   lt   = term.is_zero() ? -std::numeric_limits<double>::infinity() : hzdetail::hz_l2(term);
            if (lt < -wd - 2.0) break;
            if (j > 3 && lt > prev) return zt_val{BigFloat::undefined(), 0.0};
            prev = lt;
            sum  = BigFloat::add(sum, term, wc);
            const BigFloatContext xc(BigFloatContext::clamp_precision(p + 64), RoundingMode::nearest_even);
            const BigFloat        f = BigFloat::mul(hzdetail::hz_xadd(sig, BigFloat(static_cast<std::uint64_t>(2 * j - 1))), hzdetail::hz_xadd(sig, BigFloat(static_cast<std::uint64_t>(2 * j))), xc);
            w = BigFloat::mul(w, f, tc);
            if (n_ < (std::uint64_t(1) << 31)) w = BigFloat::div(w, BigFloat(n_ * n_), tc);
            else                               w = BigFloat::div(BigFloat::div(w, Nb, tc), Nb, tc);
            if (j > 100000) return zt_val{BigFloat::undefined(), 0.0};
        }
    }
    const std::size_t op = std::min(prec, want_);
    return zt_val{sum.rounded(BigFloatContext(BigFloatContext::clamp_precision(op), RoundingMode::nearest_even)), 2.0};
}

zt_val zt_chi_low(const BigFloat& s, const BigFloat& om, std::size_t want) {
    const BigFloatContext wc(want, RoundingMode::nearest_even);
    BigFloat f;
    bool     flip = false;
    zt_reduce_half(s.scaled_pow2(-1), f, flip);
    if (f.is_zero()) return zt_val{BigFloat::zero(), 0.0};
    const BigFloat sn = sin(BigFloat::mul(multiprecision::constants::pi(wc), f, wc), wc);
    const BigFloat pw = exp(BigFloat::mul(s, gmdetail::gm_half_ln_two_pi(wc), wc).scaled_pow2(1), wc);
    const BigFloat g  = gamma(om, wc);
    if (!pw.is_finite()) return zt_val{pw, 0.0};
    if (!g.is_finite())  return zt_val{g, 0.0};
    BigFloat v = BigFloat::mul(pw, multiprecision::constants::inv_pi(wc), wc);
    v = BigFloat::mul(v, sn, wc);
    v = BigFloat::mul(v, g, wc);
    const double a = std::fabs(zt_to_double(s)) * 1.8378770664093453;  
    return zt_val{flip ? -v : v, std::log2(10.0 + 3.0 * a) + 1.0};
}

zt_val zt_fe(const BigFloat& s, const BigFloat& om, std::size_t want) {          
    const zt_val c = zt_chi_low(s, om, want);
    if (!c.v.is_finite() || c.v.is_zero()) return c;
    const zt_val z = zt_core(om, s, want);
    if (!z.v.is_finite()) return z;
    const BigFloatContext wc(want, RoundingMode::nearest_even);
    return zt_val{BigFloat::mul(c.v, z.v, wc), std::log2(std::exp2(c.lost) + std::exp2(z.lost) + 1.0) + 1.0};
}

bool zt_neg_int(const BigFloat& s, const BigFloatContext& ctx, BigFloat& out) {
    if (!s.signbit() || !s.get_fractional_part().is_zero()) return false;
    const BigInt k = s.get_integer_part();

    if (k.bit_length() > 62) {
        if (!k.is_even()) return false;
        out = BigFloat::zero();
        return true;
    }

    const std::uint64_t m = k.get_lowest_bits();
    if (m % 2 == 0) { out = BigFloat::zero(); return true; }
    const std::uint64_t n = (m + 1) / 2;
    if (n > multiprecision::constants::detail::bn_index_cap) return false;
    const BigUInt T = multiprecision::constants::tangent_number(n);
    if (T.is_undefined()) return false;
    BigUInt den = multiprecision::constants::bfdetail::unit(2 * n);
    den.sub_small_mutable(1);
    out = BigFloat::div(BigFloat(T, n % 2 == 1, -2 * static_cast<std::int64_t>(n)), BigFloat(den), ctx);   // sign before rounding
    return true;
}

} // namespace ztdetail
} // namespace math
} // namespace fizmo

namespace fizmo {
namespace math {

BigFloat riemann_zeta(const BigFloat& s, const BigFloatContext& ctx) {
    if (s.is_nan())       return BigFloat::nan();
    if (s.is_undefined()) return BigFloat::undefined();
    if (s.is_indeterminate()) return BigFloat::indeterminate();
    if (s.is_infinite())  return s.signbit() ? BigFloat::undefined() : BigFloat::one();
    const BigFloat one  = BigFloat::one();
    const BigFloat half = one.scaled_pow2(-1);
    if (s.is_zero()) return -half;
    if (BigFloat::compare(s, one) == BigFloat::ordering::equal) return BigFloat::undefined();          // pole
    if (BigFloat::compare(s, BigFloat(static_cast<std::uint64_t>(2))) == BigFloat::ordering::equal) return multiprecision::constants::zeta2(ctx);
    if (BigFloat::compare(s, BigFloat(static_cast<std::uint64_t>(3))) == BigFloat::ordering::equal) return multiprecision::constants::apery(ctx);
    BigFloat out;
    if (ztdetail::zt_neg_int(s, ctx, out)) return out;

    std::int64_t ev = 0;
    if (hzdetail::hz_int64(s, ev) && ev >= 4 && ev % 2 == 0 && ev <= 4096 && static_cast<std::size_t>(ev) < ctx.precision + 2) {
        const std::size_t k = static_cast<std::size_t>(ev);
        const BigFloat    f(gmdetail::fact_range(1, k + 1));
        for (std::size_t guard = 32;; guard *= 2) {
            const std::size_t     want = BigFloatContext::clamp_precision(ctx.precision + guard);
            const BigFloatContext wc(want + 8, RoundingMode::nearest_even);
            const BigFloat b = multiprecision::constants::bernoulli(k, wc).abs();
            const BigFloat p = pow(multiprecision::constants::two_pi(wc), BigInt(static_cast<long long>(k)), wc);
            const BigFloat v = BigFloat::div(BigFloat::mul(b, p, wc), f, BigFloatContext(want, RoundingMode::nearest_even)).scaled_pow2(-1);
            const double lost = std::log2(static_cast<double>(k)) + 6.0;
            if (ztdetail::zt_safe(v, want, lost, ctx.precision) || ztdetail::zt_guard_exhausted(ctx.precision, guard)) return v.rounded(ctx);
        }
    }

    if (BigFloat::compare(s, BigFloat(static_cast<std::uint64_t>(ctx.precision + 2))) != BigFloat::ordering::less) {
        return ztdetail::zt_sticky(one, false, ctx.precision + 4, ctx);
    }

    if (s.get_exp_base2() < -static_cast<std::int64_t>(ctx.precision) - 10) {
        return ztdetail::zt_sticky(-half, !s.signbit(), ctx.precision + 8, ctx);
    }

    const BigFloat om    = ztdetail::zt_one_minus(s);
    const bool     fe    = BigFloat::compare(s, half) == BigFloat::ordering::less;
    std::size_t    guard = ztdetail::zt_guard0(s);

    for (;;) {
        const std::size_t      want = BigFloatContext::clamp_precision(ctx.precision + guard);
        const ztdetail::zt_val r    = fe ? ztdetail::zt_fe(s, om, want) : ztdetail::zt_core(s, om, want);
        if (!r.v.is_finite() || r.v.is_zero()) return r.v;
        if (ztdetail::zt_safe(r.v, want, r.lost, ctx.precision)) return r.v.rounded(ctx);
        if (ztdetail::zt_guard_exhausted(ctx.precision, guard)) return r.v.rounded(ctx);
        guard *= 2;
    }
}

BigFloat riemann_xi(const BigFloat& s, const BigFloatContext& ctx) {
    if (s.is_nan())       return BigFloat::nan();
    if (s.is_undefined()) return BigFloat::undefined();
    if (s.is_indeterminate()) return BigFloat::indeterminate();
    if (s.is_infinite())  return BigFloat::infinity();
    const BigFloat one  = BigFloat::one();
    const BigFloat half = one.scaled_pow2(-1);
    const BigFloat t    = (BigFloat::compare(s, half) == BigFloat::ordering::less) ? ztdetail::zt_one_minus(s) : s;
    if (BigFloat::compare(t, one) == BigFloat::ordering::equal) return half;                          // xi(0) = xi(1) = 1/2
    const BigFloat om    = ztdetail::zt_one_minus(t);
    std::size_t    guard = ztdetail::zt_guard0(t);

    for (;;) {
        const std::size_t      want = BigFloatContext::clamp_precision(ctx.precision + guard);
        const BigFloatContext  wc(want, RoundingMode::nearest_even);
        const ztdetail::zt_val z = ztdetail::zt_core(t, om, want);
        if (!z.v.is_finite()) return z.v;
        const BigFloat pis = exp(-BigFloat::mul(t, gmdetail::gm_ln_pi(wc), wc).scaled_pow2(-1), wc);
        const BigFloat g   = gamma(t.scaled_pow2(-1), wc);
        if (!g.is_finite()) return g;
        BigFloat v = BigFloat::mul(t, om, wc);                                                        // = -s (s - 1)
        v = BigFloat::mul(v, pis, wc);
        v = BigFloat::mul(v, g, wc);
        v = BigFloat::mul(v, z.v, wc);
        v = (-v).scaled_pow2(-1);
        if (!v.is_finite()) return v;
        const double a    = std::fabs(ztdetail::zt_to_double(t)) * 0.5723649429247001;               // |s| ln(pi) / 2
        const double lost = std::log2(9.0 + 3.0 * a + std::exp2(z.lost)) + 1.0;
        if (ztdetail::zt_safe(v, want, lost, ctx.precision)) return v.rounded(ctx);
        if (ztdetail::zt_guard_exhausted(ctx.precision, guard)) return v.rounded(ctx);
        guard *= 2;
    }
}

BigFloat riemann_chi(const BigFloat& s, const BigFloatContext& ctx) {
    if (s.is_nan())       return BigFloat::nan();
    if (s.is_undefined()) return BigFloat::undefined();
    if (s.is_indeterminate()) return BigFloat::indeterminate();
    if (s.is_infinite())  return BigFloat::undefined();                                               // oscillates
    const BigFloat           half = BigFloat::one().scaled_pow2(-1);
    const BigFloat::ordering ch   = BigFloat::compare(s, half);
    if (ch == BigFloat::ordering::equal) return BigFloat::one();                                      // chi(1/2)^2 = 1
    const bool     low = ch == BigFloat::ordering::less;
    const BigFloat om  = ztdetail::zt_one_minus(s);
    const BigFloat a   = low ? s : om;                                                                // chi(s) = 1 / chi(1 - s)
    const BigFloat b   = low ? om : s;
    BigFloat f;
    bool     flip = false;
    ztdetail::zt_reduce_half(a.scaled_pow2(-1), f, flip);
    if (f.is_zero()) return low ? BigFloat::zero() : BigFloat::undefined();
    std::size_t guard = ztdetail::zt_guard0(s);

    for (;;) {
        const std::size_t      want = BigFloatContext::clamp_precision(ctx.precision + guard);
        const BigFloatContext  wc(want, RoundingMode::nearest_even);
        const ztdetail::zt_val c = ztdetail::zt_chi_low(a, b, want);
        if (!c.v.is_finite()) return low ? c.v : BigFloat::zero(c.v.signbit());
        const BigFloat v    = low ? c.v : c.v.reciprocal(wc);
        const double   lost = low ? c.lost : c.lost + 1.0;
        if (ztdetail::zt_safe(v, want, lost, ctx.precision)) return v.rounded(ctx);
        if (ztdetail::zt_guard_exhausted(ctx.precision, guard)) return v.rounded(ctx);
        guard *= 2;
    }
}

} // namespace math
} // namespace fizmo
