#include "fizmo_library.hpp"

#include <atomic>
#include <cstring>
#include <mutex>
#include <vector>

namespace fizmo {
namespace multiprecision {
namespace constants {
namespace bfdetail {

BigUInt isqrt(const BigUInt& v) {                  
    return ::fizmo::math::detail::isqrt(v);
}

BigUInt atan_inv_fixed(std::uint64_t q, std::size_t N) {
    BigUInt term = unit(N);
    term.div_small_mutable(q);
    BigUInt pos = term;
    BigUInt neg = BigUInt::zero();
    const std::uint64_t qq = q * q;
    const SmallDivisor  dq(qq);
    bool sub = true;

    for (std::uint64_t k = 3; ; k += 2, sub = !sub) {
        term.div_small_mutable(dq);
        if (term.is_zero()) break;
        BigUInt t = term;
        t.div_small_mutable(k);
        if (t.is_zero()) break;
        if (sub) neg.add_mutable(t); else pos.add_mutable(t);
    }

    pos.sub_mutable(neg);
    return pos;
}

BigUInt atanh_inv_fixed(std::uint64_t q, std::size_t N) {
    BigUInt term = unit(N);
    term.div_small_mutable(q);
    BigUInt sum = term;
    const std::uint64_t qq = q * q;
    const SmallDivisor  dq(qq);

    for (std::uint64_t k = 3; ; k += 2) {
        term.div_small_mutable(dq);
        if (term.is_zero()) break;
        BigUInt t = term;
        t.div_small_mutable(k);
        if (t.is_zero()) break;
        sum.add_mutable(t);
    }

    return sum;
}

BigUInt pi_fixed(std::size_t N) {                   
    BigUInt a = atan_inv_fixed(5, N);
    a.mul_small_mutable(16);
    BigUInt b = atan_inv_fixed(239, N);
    b.mul_small_mutable(4);
    a.sub_mutable(b);
    return a;
}

BigUInt ln2_fixed(std::size_t N) {
    BigUInt a = atanh_inv_fixed(31, N);  a.mul_small_mutable(14);
    BigUInt b = atanh_inv_fixed(49, N);  b.mul_small_mutable(10);
    BigUInt c = atanh_inv_fixed(161, N); c.mul_small_mutable(6);
    a.add_mutable(b);
    a.add_mutable(c);
    return a;
}

BigUInt ln10_fixed(std::size_t N) {
    BigUInt a = atanh_inv_fixed(31, N);  a.mul_small_mutable(46);
    BigUInt b = atanh_inv_fixed(49, N);  b.mul_small_mutable(34);
    BigUInt c = atanh_inv_fixed(161, N); c.mul_small_mutable(20);
    a.add_mutable(b);
    a.add_mutable(c);
    return a;
}

BigUInt e_fixed(std::size_t N) {
    BigUInt term = unit(N);
    BigUInt sum  = term;

    for (std::uint64_t k = 1; ; ++k) {
        term.add_small_mutable(k / 2);                     
        term.div_small_mutable(k);
        if (term.is_zero()) break;
        sum.add_mutable(term);
    }

    return sum;
}

BigUInt apery_fixed(std::size_t N) {                
    BigUInt term = unit(N);
    term.div_small_mutable(2);
    BigUInt pos = term;
    BigUInt neg = BigUInt::zero();

    for (std::uint64_t k = 1; ; ++k) {
        term.mul_small_mutable(k * k * k);
        term.div_small_mutable(2);
        term.div_small_mutable(k + 1);
        term.div_small_mutable(k + 1);
        term.div_small_mutable(2 * k + 1);
        if (term.is_zero()) break;
        if (k & 1u) neg.add_mutable(term); else pos.add_mutable(term);
    }

    pos.sub_mutable(neg);
    pos.mul_small_mutable(5);
    pos.shift_right_mutable(1);
    return pos;
}

BigUInt catalan_fixed(std::size_t N) {
    BigUInt x = inv_sqrt_int_fixed(3, N);
    BigUInt term = x;
    BigUInt lnv = x;
    for (std::uint64_t k = 3; ; k += 2) {
        term.div_small_mutable(3);
        if (term.is_zero()) break;
        BigUInt t = term;
        t.div_small_mutable(k);
        if (t.is_zero()) break;
        lnv.add_mutable(t);
    }
    lnv.shift_left_mutable(1);
    BigUInt a = fx_mul(pi_fixed(N), lnv, N);
    a.shift_right_mutable(3);

    BigUInt inv = unit(N);
    BigUInt sum = inv;
    for (std::uint64_t k = 1; ; ++k) {
        inv.mul_small_mutable(k);
        inv.div_small_mutable(2 * (2 * k - 1));
        if (inv.is_zero()) break;
        BigUInt t = inv;
        const std::uint64_t d = 2 * k + 1;
        t.div_small_mutable(d * d);
        if (t.is_zero()) break;
        sum.add_mutable(t);
    }
    sum.mul_small_mutable(3);
    sum.shift_right_mutable(3);
    a.add_mutable(sum);
    return a;
}

bool round_is_safe(const BigUInt& mag, std::size_t prec, std::size_t err_bits) {
    const std::size_t L = mag.bit_length();
    if (L <= prec) return true;
    const std::size_t drop = L - prec;
    if (drop <= err_bits + 2) return false;
    BigUInt mask = unit(drop);
    mask.sub_small_mutable(1);
    BigUInt low = mag;
    low.and_mutable(mask);
    const BigUInt eps  = unit(err_bits);
    const BigUInt half = unit(drop - 1);
    if (low < eps) return false;                          
    BigUInt top = mask;
    top.sub_mutable(eps);
    if (top < low) return false;                          

    if (low < half) { BigUInt d = half; d.sub_mutable(low);  if (d < eps) return false; }
    else            { BigUInt d = low;  d.sub_mutable(half); if (d < eps) return false; }

    return true;
}

BigFloat materialize(fixed_fn gen, fixed_cache& cache, bool neg, const BigFloatContext& ctx) {
    for (const fixed_memo& m : cache.memo) {
        if (m.prec == ctx.precision && m.mode == ctx.rounding_mode) return neg ? -m.value : m.value;
    }
    const BigFloat pos = materialize_fresh(gen, cache, ctx);
    if (pos.is_finite()) {
        fixed_memo& slot = cache.memo[cache.memo_next];
        cache.memo_next = (cache.memo_next + 1) % 4;
        slot.value = pos;
        slot.prec  = ctx.precision;
        slot.mode  = ctx.rounding_mode;
    }
    return neg ? -pos : pos;
}

BigFloat materialize_fresh(fixed_fn gen, fixed_cache& cache, const BigFloatContext& ctx) {
    const bool        neg   = false;
    const std::size_t slack = 32;                          
    const std::size_t err   = 6;                           
    std::size_t work = ctx.precision + 32;

    for (;;) {
        if (cache.bits < work) {
            BigUInt v = BigUInt::zero();
            if (!seeded(gen, work, v)) {
                v = gen(work + slack);
                v.shift_right_mutable(slack);
            }
            if (v.is_undefined()) return BigFloat::undefined();
            if (v.is_indeterminate()) return BigFloat::indeterminate();
            cache.value = std::move(v);
            cache.bits  = work;
        }

        if (round_is_safe(cache.value, ctx.precision, err)) {
            const BigFloat x(cache.value, neg, -static_cast<std::int64_t>(cache.bits));
            return x.rounded(ctx);
        }

        if (work >= BigFloatContext::max_prec / 2) {       
            const BigFloat x(cache.value, neg, -static_cast<std::int64_t>(cache.bits));
            return x.rounded(ctx);
        }

        work *= 2;
    }
}

namespace {

struct seed_entry {
    fixed_fn    gen;
    BigUInt     value;
    std::size_t bits;
};

std::mutex& seed_lock() {
    static std::mutex m;
    return m;
}

std::vector<seed_entry>& seed_table() {
    static std::vector<seed_entry>* t = new std::vector<seed_entry>();
    return *t;
}

std::atomic<bool>& any_seed() {
    static std::atomic<bool> a(false);
    return a;
}

} // namespace

bool seed(fixed_fn gen, const BigUInt& mag, std::int64_t exponent) {
    if (gen == nullptr || exponent >= 0 || mag.is_zero() || mag.is_undefined() || mag.is_indeterminate()) return false;
    const std::size_t bits = static_cast<std::size_t>(-exponent);
    std::lock_guard<std::mutex> guard(seed_lock());
    for (seed_entry& s : seed_table()) {
        if (s.gen != gen) continue;
        if (s.bits >= bits) return true;
        s.value = mag;
        s.bits  = bits;
        return true;
    }
    seed_table().push_back(seed_entry{ gen, mag, bits });
    any_seed().store(true, std::memory_order_release);
    return true;
}

bool seeded(fixed_fn gen, std::size_t bits, BigUInt& out) {
    if (!any_seed().load(std::memory_order_acquire)) return false;
    std::lock_guard<std::mutex> guard(seed_lock());
    for (const seed_entry& s : seed_table()) {
        if (s.gen != gen) continue;
        if (s.bits < bits) return false;
        out = s.value;
        out.shift_right_mutable(s.bits - bits);
        return true;
    }
    return false;
}

std::size_t seeded_bits(fixed_fn gen) {
    if (!any_seed().load(std::memory_order_acquire)) return 0;
    std::lock_guard<std::mutex> guard(seed_lock());
    for (const seed_entry& s : seed_table()) if (s.gen == gen) return s.bits;
    return 0;
}

namespace {

struct named_gen {
    const char* name;
    fixed_fn    gen;
};

const named_gen named_gens[] = {
    { "pi",          &pi_fixed },
    { "inv_pi",      &inv_pi_fixed },
    { "third_pi",    &third_pi_fixed },
    { "sixth_pi",    &sixth_pi_fixed },
    { "pi_180",      &pi_180_fixed },
    { "inv_pi_180",  &inv_pi_180_fixed },
    { "ln2",         &ln2_fixed },
    { "ln10",        &ln10_fixed },
    { "inv_ln2",     &inv_ln2_fixed },
    { "inv_ln10",    &inv_ln10_fixed },
    { "e",           &e_fixed },
    { "inv_e",       &inv_e_fixed },
    { "phi",         &phi_fixed },
    { "inv_phi",     &inv_phi_fixed },
    { "psi",         &inv_phi_fixed },
    { "sqrt2",       &sqrt2_fixed },
    { "sqrt3",       &sqrt3_fixed },
    { "sqrt5",       &sqrt5_fixed },
    { "inv_sqrt2",   &inv_sqrt2_fixed },
    { "inv_sqrt3",   &inv_sqrt3_fixed },
    { "inv_sqrt5",   &inv_sqrt5_fixed },
    { "sqrt_pi",     &sqrt_pi_fixed },
    { "inv_sqrt_pi", &inv_sqrt_pi_fixed },
    { "zeta2",       &zeta2_fixed },
    { "apery",       &apery_fixed },
    { "catalan",     &catalan_fixed },
};

fixed_fn find_gen(const char* name) {
    if (name == nullptr) return nullptr;
    for (const named_gen& g : named_gens) if (std::strcmp(g.name, name) == 0) return g.gen;
    return nullptr;
}

} // namespace

} // namespace bfdetail

bool seed_constant(const char* name, const BigUInt& mag, std::int64_t exponent) {
    return bfdetail::seed(bfdetail::find_gen(name), mag, exponent);
}

bool seed_constant(const char* name, const BigFloat& value) {
    if (!value.is_finite() || value.is_zero()) return false;
    return seed_constant(name, value.significand(), value.exponent());
}

std::size_t seeded_bits(const char* name) {
    return bfdetail::seeded_bits(bfdetail::find_gen(name));
}

} // namespace constants
} // namespace multiprecision
} // namespace fizmo
