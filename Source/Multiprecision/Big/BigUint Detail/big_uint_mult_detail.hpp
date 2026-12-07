#ifndef FIZMO_MULTIPRECISION_BIG_UNSIGNED_INTEGER_MUL_HPP
#define FIZMO_MULTIPRECISION_BIG_UNSIGNED_INTEGER_MUL_HPP

#include <cstdint>
#include <cstddef>
#include <new>
#include <utility>

#include "../big_uint.hpp"
#include "../../limb_kernels.hpp"
#include "big_uint_ntt.hpp"

namespace fizmo {
namespace multiprecision {
namespace mdetail {

class limb_arena {
public:
    static constexpr std::size_t max_blocks = 48;
    static constexpr std::size_t max_pooled = std::size_t(1) << 21;

private:
    std::uint64_t* m_blk[max_blocks] = {};
    std::size_t    m_cap[max_blocks] = {};
    std::size_t    m_nb  = 0;
    std::size_t    m_cur = 0;
    std::size_t    m_off = 0;

public:
    limb_arena() noexcept = default;
    limb_arena(const limb_arena&) = delete;
    limb_arena& operator=(const limb_arena&) = delete;

    ~limb_arena() {
        for (std::size_t i = 0; i < m_nb; ++i) ::operator delete(m_blk[i]);
    }

    std::size_t mark_block()  const noexcept { return m_cur; }
    std::size_t mark_offset() const noexcept { return m_off; }

    void release(std::size_t blk, std::size_t off) noexcept {
        m_cur = blk;
        m_off = off;
    }

    std::uint64_t* take(std::size_t n) noexcept {
        if (n == 0) n = 1;
        if (m_cur < m_nb && m_cap[m_cur] - m_off >= n) {
            std::uint64_t* p = m_blk[m_cur] + m_off;
            m_off += n;
            return p;
        }
        for (std::size_t i = (m_cur < m_nb ? m_cur + 1 : m_nb); i < m_nb; ++i) {
            if (m_cap[i] >= n) {
                m_cur = i;
                m_off = n;
                return m_blk[i];
            }
        }
        if (m_nb == max_blocks) return nullptr;
        std::size_t cap = (m_nb == 0) ? 4096 : 2 * m_cap[m_nb - 1];
        if (cap < n) cap = n;
        void* p = ::operator new(cap * sizeof(std::uint64_t), std::nothrow);
        if (p == nullptr) return nullptr;
        m_blk[m_nb] = static_cast<std::uint64_t*>(p);
        m_cap[m_nb] = cap;
        m_cur = m_nb;
        m_off = n;
        ++m_nb;
        return m_blk[m_cur];
    }

    static limb_arena& local() noexcept {
        static thread_local limb_arena a;
        return a;
    }
};

class scratch_frame {
private:
    limb_arena&        m_a;
    std::size_t        m_blk;
    std::size_t        m_off;
    budetail::limb_vec m_big;

public:
    scratch_frame() noexcept : m_a(limb_arena::local()), m_blk(m_a.mark_block()), m_off(m_a.mark_offset()) {}
    scratch_frame(const scratch_frame&) = delete;
    scratch_frame& operator=(const scratch_frame&) = delete;
    ~scratch_frame() { m_a.release(m_blk, m_off); }

    std::uint64_t* take(std::size_t n) {
        if (n > limb_arena::max_pooled) {
            if (!m_big.empty()) return nullptr;
            if (!m_big.resize_uninit(n)) return nullptr;
            return m_big.data();
        }
        return m_a.take(n);
    }
};

inline std::size_t mul_n_top_scratch(std::size_t n) {
    return (n >= mul_threshold::ntt) ? 0 : mul_n_scratch(n);
}

inline void mul_n_top(std::uint64_t* rp, const std::uint64_t* ap, const std::uint64_t* bp, std::size_t n, std::uint64_t* ws) {
    if (n < mul_threshold::karatsuba) {
        if (n == 1)  { rp[1] = mul_1(rp, ap, 1, bp[0]); return; }
        if (n == 2)  { mul_2x2(rp, ap, bp);             return; }
        mul_basecase(rp, ap, n, bp, n);
        return;
    }

    if (n < mul_threshold::toom3) { mul_karatsuba(rp, ap, bp, n, ws); return; }
    if (n < mul_threshold::toom4) { mul_toom3(rp, ap, bp, n, ws);     return; }
    if (n < mul_threshold::ntt)   { mul_toom4(rp, ap, bp, n, ws);     return; }
    if (ntt_mul(rp, ap, n, bp, n)) return;
    budetail::limb_vec big;
    if (!big.resize_uninit(toom4_scratch(n))) { zero_limbs(rp, 2 * n); return; }
    mul_toom4(rp, ap, bp, n, big.data());
}

inline void mul_limbs(std::uint64_t* rp, const std::uint64_t* ap, std::size_t an, const std::uint64_t* bp, std::size_t bn) {
    if (an < bn) {
        const std::uint64_t* tp = ap; ap = bp; bp = tp;
        const std::size_t    tn = an; an = bn; bn = tn;
    }

    if (bn == 1) { rp[an] = mul_1(rp, ap, an, bp[0]); return; }

    if (ap == bp && an == bn && an >= 6 && an < mul_threshold::ntt) {
        if (an < mul_threshold::sqr_karatsuba) { sqr_basecase(rp, ap, an); return; }
        scratch_frame     fr;
        std::uint64_t*    scr = fr.take(sqr_n_scratch(an));
        if (scr == nullptr) { zero_limbs(rp, 2 * an); return; }
        sqr_n(rp, ap, an, scr);
        return;
    }

    if (bn < mul_threshold::karatsuba) {
        if (an == 2 && bn == 2) { mul_2x2(rp, ap, bp); return; }
        mul_basecase(rp, ap, an, bp, bn);
        return;
    }

    if (an == bn) {
        scratch_frame  fr;
        std::uint64_t* scr = fr.take(mul_n_top_scratch(an));
        if (scr == nullptr) { zero_limbs(rp, 2 * an); return; }
        mul_n_top(rp, ap, bp, an, scr);
        return;
    }

    if (bn >= mul_threshold::ntt && ntt_mul(rp, ap, an, bp, bn)) return;
    scratch_frame  fr;
    std::uint64_t* scr = fr.take(mul_n_top_scratch(bn));
    std::uint64_t* t   = fr.take(2 * bn);
    if (scr == nullptr || t == nullptr) { zero_limbs(rp, an + bn); return; }
    mul_n_top(rp, ap, bp, bn, scr);
    std::size_t off = bn;

    while (an - off >= bn) {
        mul_n_top(t, ap + off, bp, bn, scr);
        const std::uint64_t c = add_n(rp + off, rp + off, t, bn);
        copy_limbs(rp + off + bn, t + bn, bn);
        add_1(rp + off + bn, rp + off + bn, bn, c);
        off += bn;
    }

    const std::size_t m = an - off;

    if (m != 0) {
        std::uint64_t* tail = fr.take(m + bn);
        if (tail == nullptr) return;
        mul_limbs(tail, bp, bn, ap + off, m);
        const std::uint64_t c = add_n(rp + off, rp + off, tail, bn);
        copy_limbs(rp + off + bn, tail + bn, m);
        add_1(rp + off + bn, rp + off + bn, m, c);
    }
}

inline BigUInt mul(const BigUInt& a, const BigUInt& b) {
    if (a.is_undefined() || b.is_undefined()) return BigUInt::undefined();
    if (a.is_zero() || b.is_zero())           return BigUInt::zero();
    const std::size_t an = a.limb_count();
    const std::size_t bn = b.limb_count();
    if (an > BigUInt::max_limbs - bn) return BigUInt::undefined();
    budetail::limb_vec r;
    if (!r.resize_uninit(an + bn)) return BigUInt::undefined();
    mul_limbs(r.data(), a.limbs(), an, b.limbs(), bn);
    return BigUInt(std::move(r));
}

inline BigUInt sqr(const BigUInt& a) { return mul(a, a); }

} // namespace mdetail
} // namespace multiprecision
} // namespace fizmo

#endif // FIZMO_MULTIPRECISION_BIG_UNSIGNED_INTEGER_MUL_HPP