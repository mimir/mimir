#include <bit>
#include <type_traits>

#include <mim/driver.h>
#include <mim/target.h>

#include <mim/plug/math/math.h>

#include "mim/plug/core/core.h"

namespace mim::plug::core {

namespace {

// A signed value of `Idx size` is its sign and magnitude, since `I64` has values beyond `s64`.
struct SInt {
    bool neg;
    u128 mag;
};

constexpr u64 idx_shift_width(u128 size) { return std::max<u64>(1, Idx::size2bitwidth(size)); }

constexpr std::optional<int> idx_shift_amount(u128 size, u128 b) {
    if (b >= idx_shift_width(size)) return {};
    return int(b);
}

constexpr u128 idx_unsigned_max(u128 size) { return size - 1; }
constexpr u128 idx_signed_max(u128 size) { return (size - 1) / 2; }
constexpr u128 idx_signed_min_abs(u128 size) { return size / 2; }

constexpr u128 idx_pow2(int k) { return u128(1) << k; }

// Pre: x is already in range; signed representatives are in [-floor(size/2), ceil(size/2)-1].
constexpr bool idx_sign(u128 size, u128 x) { return x > idx_signed_max(size); }

constexpr SInt idx_sext(u128 size, u128 x) {
    if (!idx_sign(size, x)) return {false, x};
    return {true, size - x};
}

constexpr u128 idx_from_signed(u128 size, SInt x) { return x.neg && x.mag != 0 ? size - x.mag : x.mag; }

constexpr u128 idx_from_signed_mod(u128 size, SInt x) {
    auto rem = x.mag % size;
    return !x.neg || rem == 0 ? rem : size - rem;
}

constexpr bool idx_add_nuw(u128 size, u128 a, u128 b) { return a > idx_unsigned_max(size) - b; }
constexpr bool idx_sub_nuw(u128, u128 a, u128 b) { return a < b; }
constexpr bool idx_mul_nuw(u128 size, u128 a, u128 b) { return a != 0 && b > idx_unsigned_max(size) / a; }

constexpr u128 idx_add(u128 size, u128 a, u128 b) { return a >= size - b ? a - (size - b) : a + b; }

constexpr u128 idx_sub(u128 size, u128 a, u128 b) { return (a >= b) ? (a - b) : (size - (b - a)); }

constexpr u128 idx_signed_min(u128 size) { return idx_add(size, idx_signed_max(size), 1); }

constexpr u128 idx_mul(u128 size, u128 a, u128 b) {
    if (fe::has_single_bit(size)) return a * b & (size - 1);
    if ((a | b) >> 64 == 0) return a * b % size;

    // Safe double-and-add modulo size, avoids overflow.
    u128 r = 0;
    while (b != 0) {
        if ((b & 1) != 0) r = idx_add(size, r, a);
        b >>= 1;
        if (b != 0) a = idx_add(size, a, a);
    }
    return r;
}

constexpr bool idx_add_nsw(u128 size, u128 a, u128 b) {
    const bool sa = idx_sign(size, a);
    const bool sb = idx_sign(size, b);
    const bool sr = idx_sign(size, idx_add(size, a, b));
    return (sa == sb) && (sr != sa);
}

constexpr bool idx_sub_nsw(u128 size, u128 a, u128 b) {
    const bool sa = idx_sign(size, a);
    const bool sb = idx_sign(size, b);
    const bool sr = idx_sign(size, idx_sub(size, a, b));
    return (sa != sb) && (sr != sa);
}

constexpr bool idx_mul_nsw(u128 size, u128 a, u128 b) {
    auto x = idx_sext(size, a), y = idx_sext(size, b);
    if (x.mag == 0 || y.mag == 0) return false;
    auto bound = x.neg == y.neg ? idx_signed_max(size) : idx_signed_min_abs(size);
    return x.mag > bound / y.mag;
}

constexpr std::optional<u128> idx_udiv(u128, u128 a, u128 b) {
    if (b == 0) return {};
    return a / b;
}

constexpr std::optional<u128> idx_urem(u128, u128 a, u128 b) {
    if (b == 0) return {};
    return a % b;
}

constexpr bool idx_slt(u128 size, u128 a, u128 b) {
    const bool sa = idx_sign(size, a);
    const bool sb = idx_sign(size, b);

    if (a == b) return false;
    if (!sa && sb) return false;
    if (sa && !sb) return true;
    return a < b;
}

constexpr bool idx_sgt(u128 size, u128 a, u128 b) { return idx_slt(size, b, a); }

constexpr bool idx_sdivrem_ub(u128 size, u128 a, u128 b) {
    if (b == 0) return true;
    return size % 2 == 0 && a == idx_signed_min(size) && b == idx_unsigned_max(size);
}

// Both round toward zero like C++, so the remainder takes the sign of the dividend.
constexpr u128 idx_sdiv(u128 size, u128 a, u128 b) {
    auto x = idx_sext(size, a), y = idx_sext(size, b);
    return idx_from_signed(size, {x.neg != y.neg, x.mag / y.mag});
}

constexpr u128 idx_srem(u128 size, u128 a, u128 b) {
    auto x = idx_sext(size, a), y = idx_sext(size, b);
    return idx_from_signed(size, {x.neg, x.mag % y.mag});
}

constexpr bool idx_shl_nuw(u128 size, u128 a, int k) {
    u128 x   = a;
    u128 max = idx_unsigned_max(size);

    while (k--) {
        if (x > max / 2) return true;
        x *= 2;
    }

    return false;
}

constexpr bool idx_shl_nsw(u128 size, u128 a, int k) {
    auto x   = idx_sext(size, a);
    auto y   = x.mag;
    auto max = x.neg ? idx_signed_min_abs(size) : idx_signed_max(size);
    while (k--) {
        if (y > max / 2) return true;
        y *= 2;
    }

    return false;
}

constexpr std::optional<u128> idx_shl(u128 size, u128 a, u128 b, bool nsw, bool nuw) {
    auto k = idx_shift_amount(size, b);
    if (!k) return {};

    if (nuw && idx_shl_nuw(size, a, *k)) return {};
    if (nsw && idx_shl_nsw(size, a, *k)) return {};

    return idx_mul(size, a, idx_pow2(*k));
}

constexpr std::optional<u128> idx_lshr(u128 size, u128 a, u128 b) {
    auto k = idx_shift_amount(size, b);
    if (!k) return {};
    return a >> *k;
}

constexpr std::optional<u128> idx_ashr(u128 size, u128 a, u128 b) {
    auto k = idx_shift_amount(size, b);
    if (!k) return {};

    auto x = idx_sext(size, a);
    if (!x.neg) return idx_from_signed(size, {false, x.mag >> *k});
    return idx_from_signed(size, {true, (x.mag + idx_pow2(*k) - 1) >> *k});
}

template<icmp id>
constexpr bool fold_icmp_idx(u128 size, u128 a, u128 b) {
    const bool su = idx_sign(size, a);
    const bool sv = idx_sign(size, b);

    u32 rel = 0;
    // clang-format off
    if      (a == b)     rel = icmp_mask & std::to_underlying(icmp::xyglE); // equal
    else if (!su &&  sv) rel = icmp_mask & std::to_underlying(icmp::Xygle); // plus, minus
    else if ( su && !sv) rel = icmp_mask & std::to_underlying(icmp::xYgle); // minus, plus
    else if (a > b)      rel = icmp_mask & std::to_underlying(icmp::xyGle); // greater (same sign)
    else rel = icmp_mask & std::to_underlying(icmp::xygLe);                 // less (same sign)
    // clang-format on

    return (std::to_underlying(id) & rel) != 0;
}

/// The bound that core.sat @p id clamps `a op b` to if it overflows, or none if it does not.
template<sat id>
std::optional<u128> idx_sat(u128 size, u128 a, u128 b, bool ssat) {
    auto sa = idx_sign(size, a), sb = idx_sign(size, b);
    auto clamp_s = [&](bool neg) { return neg ? idx_signed_min(size) : idx_signed_max(size); };
    if constexpr (id == sat::add) {
        if (ssat) return idx_add_nsw(size, a, b) ? std::optional(clamp_s(sa)) : std::nullopt;
        return idx_add_nuw(size, a, b) ? std::optional(idx_unsigned_max(size)) : std::nullopt;
    } else if constexpr (id == sat::sub) {
        if (ssat) return idx_sub_nsw(size, a, b) ? std::optional(clamp_s(sa)) : std::nullopt;
        return idx_sub_nuw(size, a, b) ? std::optional(u128(0)) : std::nullopt;
    } else if constexpr (id == sat::mul) {
        if (ssat) return idx_mul_nsw(size, a, b) ? std::optional(clamp_s(sa != sb)) : std::nullopt;
        return idx_mul_nuw(size, a, b) ? std::optional(idx_unsigned_max(size)) : std::nullopt;
    } else {
        auto k = idx_shift_amount(size, b);
        if (!k) return {};
        if (ssat) return a != 0 && idx_shl_nsw(size, a, *k) ? std::optional(clamp_s(sa)) : std::nullopt;
        return idx_shl_nuw(size, a, *k) ? std::optional(idx_unsigned_max(size)) : std::nullopt;
    }
}

template<class Id, Id id>
std::optional<u128> fold_idx(u128 size, u128 a, u128 b, [[maybe_unused]] bool nsw, [[maybe_unused]] bool nuw) {
    // Pre: a, b already in range for Idx size.

    if constexpr (std::is_same_v<Id, wrap>) {
        if constexpr (id == wrap::add) {
            if (nuw && idx_add_nuw(size, a, b)) return {};
            if (nsw && idx_add_nsw(size, a, b)) return {};
            return idx_add(size, a, b);

        } else if constexpr (id == wrap::sub) {
            if (nuw && idx_sub_nuw(size, a, b)) return {};
            if (nsw && idx_sub_nsw(size, a, b)) return {};
            return idx_sub(size, a, b);

        } else if constexpr (id == wrap::mul) {
            if (nuw && idx_mul_nuw(size, a, b)) return {};
            if (nsw && idx_mul_nsw(size, a, b)) return {};
            return idx_mul(size, a, b);

        } else if constexpr (id == wrap::shl) {
            return idx_shl(size, a, b, nsw, nuw);

        } else {
            static_assert(false, "missing wrap subtag");
        }

    } else if constexpr (std::is_same_v<Id, shr>) {
        if constexpr (id == shr::a)
            return idx_ashr(size, a, b);
        else if constexpr (id == shr::l)
            return idx_lshr(size, a, b);
        else
            static_assert(false, "missing shr subtag");

    } else if constexpr (std::is_same_v<Id, div>) {
        if constexpr (id == div::udiv) {
            return idx_udiv(size, a, b);

        } else if constexpr (id == div::urem) {
            return idx_urem(size, a, b);

        } else if constexpr (id == div::sdiv) {
            if (idx_sdivrem_ub(size, a, b)) return {};
            return idx_sdiv(size, a, b);

        } else if constexpr (id == div::srem) {
            if (idx_sdivrem_ub(size, a, b)) return {};
            return idx_srem(size, a, b);

        } else {
            static_assert(false, "missing div subtag");
        }

    } else if constexpr (std::is_same_v<Id, icmp>) {
        return u128(fold_icmp_idx<id>(size, a, b));

    } else if constexpr (std::is_same_v<Id, extrema>) {
        if constexpr (id == extrema::sm)
            return std::min(a, b);

        else if constexpr (id == extrema::sM)
            return std::max(a, b);

        else if constexpr (id == extrema::Sm)
            return idx_slt(size, a, b) ? a : b;

        else if constexpr (id == extrema::SM)
            return idx_sgt(size, a, b) ? a : b;

        else
            static_assert(false, "missing extrema subtag");

    } else {
        static_assert(false, "missing tag");
    }
}

template<class Id, Id id>
const Def* fold(World& world, const Def* type, const Def*& a, const Def*& b, const Def* mode = {}) {
    if (a->isa<Bot>() || b->isa<Bot>()) return world.bot(type);

    if (auto la = Lit::isa(a)) {
        if (auto lb = Lit::isa(b)) {
            assert(a->type() == b->type());

            auto size = Lit::as(Idx::isa(a->type()));

            bool nsw = false, nuw = false;
            if constexpr (std::is_same_v<Id, wrap>) {
                auto lm = Lit::isa<Mode>(mode);
                if (!lm) return nullptr;
                nsw = fe::has_flag(*lm, Mode::nsw);
                nuw = fe::has_flag(*lm, Mode::nuw);
            }

            if (size == 1) {
                if constexpr (std::is_same_v<Id, div>) {
                    if (*lb == 0) return world.bot(type);
                }
                if constexpr (std::is_same_v<Id, icmp>)
                    return world.lit(type, u128(fold_icmp_idx<id>(1, 0, 0)));
                else
                    return world.lit(type, 0);
            }

            auto res = fold_idx<Id, id>(size, *la, *lb, nsw, nuw);
            return res ? world.lit(type, *res) : world.bot(type);
        }
    }

    if (::mim::is_commutative(id) && Def::commute(a, b)) std::swap(a, b);
    return nullptr;
}

template<class Id>
const Def* fold(World& world, const Def* type, const Def*& a) {
    if (a->isa<Bot>()) return world.bot(type);

    if (auto la = Lit::isa(a)) {
        auto size = Lit::as(Idx::isa(a->type()));

        if constexpr (std::is_same_v<Id, abs>)
            return world.lit(type, idx_sext(size, *la).mag); // the minimum of an even size is its own magnitude
        else
            static_assert(false, "missing tag");
    }

    return nullptr;
}

/// Reassociates @p a and @p b according to following rules.
/// We use the following naming convention while literals are prefixed with an `l`:
/// ```
///     a    op     b
/// (x op y) op (z op w)
///
/// (1) (x op ly) op     lb    -> x op (ly op lb)
/// (2) (x op ly) op (z op lw) -> (x op z) op (ly op lw)
/// (3) (x op ly) op      b    -> (x op b) op ly
/// (4)      a    op (z op lw) -> (a op z) op lw
/// ```
template<class Id>
const Def* reassociate(Id id, World& world, const Def* a, const Def* b) {
    if (!is_associative(id)) return nullptr;

    auto xy     = Axm::isa<Id>(id, a);
    auto zw     = Axm::isa<Id>(id, b);
    auto lb     = b->isa<Lit>();
    auto [x, y] = xy ? xy->template args<2>() : std::array<const Def*, 2>{nullptr, nullptr};
    auto [z, w] = zw ? zw->template args<2>() : std::array<const Def*, 2>{nullptr, nullptr};
    auto ly     = Lit::isa(y);
    auto lw     = Lit::isa(w);

    // if we reassociate, we have to forget about nsw/nuw
    auto make_op = [&world, id](const Def* a, const Def* b) {
        if constexpr (std::is_same_v<Id, nat>)
            return world.call(id, Defs{a, b});
        else
            return world.call(id, Mode::none, Defs{a, b});
    };

    if (ly && lb) return make_op(x, make_op(y, b));             // (1)
    if (ly && lw) return make_op(make_op(x, z), make_op(y, w)); // (2)
    if (ly) return make_op(make_op(x, b), y);                   // (3)
    if (lw) return make_op(make_op(a, z), w);                   // (4)
    return nullptr;
}

constexpr u32 swap_bits(u32 f, unsigned i, unsigned j) {
    auto bi = (f >> i) & 1, bj = (f >> j) & 1;
    return (f & ~((u32(1) << i) | (u32(1) << j))) | (bi << j) | (bj << i);
}

/// The predicate that holds for the swapped operands.
constexpr icmp converse(icmp id) { return icmp(swap_bits(swap_bits(std::to_underlying(id), 4, 3), 2, 1)); }
constexpr ncmp converse(ncmp id) { return ncmp(swap_bits(std::to_underlying(id), 2, 1)); }
static_assert(converse(icmp::ul) == icmp::ug && converse(icmp::sle) == icmp::sge && converse(icmp::ne) == icmp::ne);
static_assert(converse(ncmp::l) == ncmp::g && converse(ncmp::ge) == ncmp::le);

/// The predicate that holds iff @p id does not.
constexpr icmp negate(icmp id) { return icmp(std::to_underlying(id) ^ icmp_mask); }
static_assert(negate(icmp::ul) == icmp::uge && negate(icmp::sg) == icmp::sle && negate(icmp::e) == icmp::ne);

/// The comparison `x id lit` of an `Idx size`.
struct LitCmp {
    const Def* x;
    u128 lit, size;
    icmp id;
};

std::optional<LitCmp> isa_lit_cmp(const Def* def) {
    if (auto cmp = Axm::isa<icmp>(def)) {
        auto [x, l] = cmp->args<2>();
        if (auto lit = Lit::isa(l))
            if (auto size = Idx::isa_lit(x->type())) return LitCmp{x, *lit, *size, cmp.id()};
    }
    return {};
}

/// The inclusive bound `x ≥ lit` (`lower`) or `x ≤ lit`, signed or not.
struct Bound {
    const Def* x;
    u128 lit;
    bool lower, sign;
};

/// The Bound that @p c states, or its negation for @p neg.
std::optional<Bound> isa_bound(const LitCmp& c, bool neg) {
    auto [x, lit, size, id] = c;
    // clang-format off
    switch (neg ? negate(id) : id) {
        case icmp::uge: return Bound{x, lit, true, false};
        case icmp::ule: return Bound{x, lit, false, false};
        case icmp::sge: return Bound{x, lit, true, true};
        case icmp::sle: return Bound{x, lit, false, true};
        case icmp::ug: if (lit != idx_unsigned_max(size)) return Bound{x, lit + 1, true, false}; break;
        case icmp::ul: if (lit != 0) return Bound{x, lit - 1, false, false}; break;
        case icmp::sg: if (lit != idx_signed_max(size)) return Bound{x, idx_add(size, lit, 1), true, true}; break;
        case icmp::sl: if (lit != idx_signed_min(size)) return Bound{x, idx_sub(size, lit, 1), false, true}; break;
        default: break;
    }
    // clang-format on
    return {};
}

/// `x` in `[lo, lo + w]`, which does not wrap around.
struct Range {
    const Def* x;
    u128 lo, w;
};

/// The Range that @p c tests, or its complement for @p neg: `x == lo` or `x - lo ≤ᵤ w`.
std::optional<Range> isa_range(const LitCmp& c, bool neg) {
    auto [y, lit, size, id] = c;
    if (neg) id = negate(id);
    if (id == icmp::e) return Range{y, lit, 0};
    if (id != icmp::ule && !(id == icmp::ul && lit != 0)) return {};
    auto w  = id == icmp::ule ? lit : lit - 1;
    auto lo = u128(0);
    // `x - lo` normalizes to `x + (0 - lo)`.
    if (auto add = Axm::isa(wrap::add, y))
        if (auto [x, k] = add->args<2>(); auto lk = Lit::isa(k)) y = x, lo = idx_sub(size, 0, *lk);
    if (lo > idx_unsigned_max(size) - w) return {};
    return Range{y, lo, w};
}

/// `x` in `[lo, lo + w]`, or not in it for @p neg.
const Def* in_range(const Def* x, u128 lo, u128 w, bool neg) {
    auto& world = x->world();
    auto type   = x->type();
    if (w == idx_unsigned_max(*Idx::isa_lit(type))) return world.lit_bool(!neg);
    if (w == 0) return world.call(neg ? icmp::ne : icmp::e, Defs{x, world.lit(type, lo)});
    auto off = world.call(wrap::sub, Mode::none, Defs{x, world.lit(type, lo)});
    return world.call(neg ? icmp::ug : icmp::ule, Defs{off, world.lit(type, w)});
}

/// Folds the conjunction (or, for @p disj, disjunction) of the comparisons @p a and @p b on the same value into one.
/// A lower and an upper bound become a range check; two ranges that touch merge, and two of the same width whose starts
/// differ in a bit that no member sets become a range check of the value without that bit, like `(c & 0xdf) - 'A' ≤ᵤ
/// 25` for `[A-Za-z]`. A disjunction folds the complements via De Morgan.
const Def* fold_ranges(const Def* a, const Def* b, bool disj) {
    auto ca = isa_lit_cmp(a), cb = isa_lit_cmp(b);
    if (!ca || !cb) return nullptr;
    if (auto ba = isa_bound(*ca, disj), bb = isa_bound(*cb, disj);
        ba && bb && ba->x == bb->x && ba->sign == bb->sign && ba->lower != bb->lower) {
        auto [lo, hi] = ba->lower ? std::pair{ba->lit, bb->lit} : std::pair{bb->lit, ba->lit};
        auto size     = *Idx::isa_lit(ba->x->type());
        auto empty    = ba->sign ? idx_slt(size, hi, lo) : lo > hi;
        if (empty) return a->world().lit_bool(disj);
        return in_range(ba->x, lo, idx_sub(size, hi, lo), disj);
    }

    auto ra = isa_range(*ca, !disj), rb = isa_range(*cb, !disj);
    if (!ra || !rb || ra->x != rb->x) return nullptr;
    if (ra->lo > rb->lo) std::swap(ra, rb);
    auto size = *Idx::isa_lit(ra->x->type());
    if (rb->lo - ra->lo <= ra->w + 1) {
        auto hi = std::max(ra->lo + ra->w, rb->lo + rb->w);
        return in_range(ra->x, ra->lo, hi - ra->lo, !disj);
    }
    if (auto bit = ra->lo ^ rb->lo; ra->w == rb->w && fe::has_single_bit(bit) && (ra->lo & bit) == 0
                                    && ra->lo % bit + ra->w < bit && fe::has_single_bit(size)) {
        auto& world = a->world();
        auto type   = ra->x->type();
        auto x      = world.call(bit2::and_, Mode::none, Defs{ra->x, world.lit(type, idx_unsigned_max(size) ^ bit)});
        return in_range(x, ra->lo, ra->w, !disj);
    }
    return nullptr;
}

template<class Id>
const Def* merge_cmps(std::array<std::array<bool, 2>, 2> tab, const Def* a, const Def* b) {
    static constexpr size_t num_bits = std::bit_width(Annex::num<Id>() - 1_u64);

    auto& world = a->world();
    auto a_cmp  = Axm::isa<Id>(a);
    auto b_cmp  = Axm::isa<Id>(b);

    if (a_cmp && b_cmp && a_cmp->arg() == b_cmp->arg()) {
        // push sub bits of a_cmp and b_cmp through truth table
        auto res = Annex::base<Id>();
        for (size_t i = 0; i != num_bits; ++i)
            res |= flags_t(tab[(a_cmp.sub() >> i) & 1][(b_cmp.sub() >> i) & 1]) << int(i);

        if constexpr (std::is_same_v<Id, math::cmp>)
            return world.call(Annex::id<Id>(res), /*mode*/ a_cmp->decurry()->decurry()->arg(), a_cmp->arg());
        else
            return world.call(Annex::id<Id>(res), a_cmp->arg());
    }

    return nullptr;
}

/// `c` where @p b is `(x / c) * c`, i.e. where `x - b` is `x % c`; null otherwise.
template<class MulId, MulId mul_id, class DivId, DivId div_id>
static const Def* isa_rem_div(const Def* x, const Def* b) {
    auto mul = Axm::isa(mul_id, b);
    if (!mul) return nullptr;
    auto [p, q] = mul->template args<2>();
    for (bool swap : {false, true}) {
        auto d = Axm::isa(div_id, swap ? q : p);
        if (d && d->template args<2>()[0] == x && d->template args<2>()[1] == (swap ? p : q)) return swap ? p : q;
    }
    return nullptr;
}

} // namespace

template<nat id>
const Def* normalize_nat(const Def* type, const Def* callee, const Def* arg) {
    auto& world = type->world();
    auto [a, b] = arg->projs<2>();
    if (is_commutative(id) && Def::commute(a, b)) std::swap(a, b);
    auto la = Lit::isa(a);
    auto lb = Lit::isa(b);

    if (la) {
        if (lb) {
            switch (id) {
                case nat::add: return world.lit_nat(*la + *lb);
                case nat::sub: return *la < *lb ? world.lit_nat_0() : world.lit_nat(*la - *lb);
                case nat::mul: return world.lit_nat(*la * *lb);
                case nat::div: return *lb == 0 ? world.lit_nat_0() : world.lit_nat(*la / *lb);
                case nat::rem: return *lb == 0 ? a : world.lit_nat(*la % *lb);
            }
        }

        if (*la == 0) {
            switch (id) {
                case nat::add: return b;
                case nat::sub: return a;                 // 0 - b = 0
                case nat::mul: return a;                 // 0 * b = 0
                case nat::div: return world.lit_nat_0(); // 0 / b = 0
                case nat::rem: return world.lit_nat_0(); // 0 % b = 0
            }
        }

        if (*la == 1 && id == nat::mul) return b; // 1 * b = b
    }

    if (lb) {
        if (*lb == 0) {
            switch (id) {
                case nat::add: return a;                 // a + 0 = a
                case nat::sub: return a;                 // a - 0 = a
                case nat::mul: return b;                 // a * 0 = 0
                case nat::div: return world.lit_nat_0(); // a / 0 = 0
                case nat::rem: return a;                 // a % 0 = a
            }
        }
        if (*lb == 1) {
            switch (id) {
                case nat::mul: return a;                 // a * 1 = a
                case nat::div: return a;                 // a / 1 = a
                case nat::rem: return world.lit_nat_0(); // a % 1 = 0
                default: break;
            }
        }
    }

    // (x * c) / b = x * (c / b) and (x * c) % b = 0 if c % b == 0
    if (lb && *lb != 0 && (id == nat::div || id == nat::rem)) {
        if (auto m = Axm::isa(nat::mul, a)) {
            auto [x, c] = m->args<2>();
            if (auto lc = Lit::isa(c); lc && *lc != 0 && *lc % *lb == 0) {
                if (id == nat::rem) return world.lit_nat_0();
                return world.call(nat::mul, Defs{x, world.lit_nat(*lc / *lb)});
            }
        }
    }

    // (x * b) % b = 0 (even for b = 0, since 0 % 0 = 0)
    if (id == nat::rem)
        if (auto m = Axm::isa(nat::mul, a))
            if (auto [x, y] = m->args<2>(); x == b || y == b) return world.lit_nat_0();

    // `x - (x / c) * c` is `x % c`.
    if (id == nat::sub)
        if (auto c = isa_rem_div<nat, nat::mul, nat, nat::div>(a, b)) return world.call(nat::rem, Defs{a, c});

    if (a == b) {
        switch (id) {
            case nat::add: return world.call(nat::mul, Defs{a, world.lit_nat(2)}); // a + a = a * 2
            case nat::sub: return world.lit_nat(0);                                // a - a = 0
            case nat::mul: break;
            case nat::div: break;                    // 0 / 0 = 0, so we cannot fold a / a = 1 symbolically
            case nat::rem: return world.lit_nat_0(); // a % a = 0 (even for a = 0, since 0 % 0 = 0)
        }
    }

    if (auto res = reassociate<nat>(id, world, a, b)) return res;

    return world.raw_app(type, callee, {a, b});
}

template<ncmp id>
const Def* normalize_ncmp(const Def* type, const Def* callee, const Def* arg) {
    auto& world = type->world();

    if (id == ncmp::t) return world.lit_tt();
    if (id == ncmp::f) return world.lit_ff();

    auto [a, b] = arg->projs<2>();
    if (is_commutative(id) && Def::commute(a, b)) std::swap(a, b);
    if (Lit::isa(a) && !Lit::isa(b)) return world.call(converse(id), Defs{b, a});

    if (a == b) {
        constexpr auto eq_mask = fe::to_underlying(ncmp::e) & 0xff;
        if ((fe::to_underlying(id) & eq_mask) != 0) return world.lit_tt();
        if (id == ncmp::ne) return world.lit_ff();
    }

    if (auto la = Lit::isa(a)) {
        if (auto lb = Lit::isa(b)) {
            // clang-format off
            switch (id) {
                case ncmp:: e: return world.lit_bool(*la == *lb);
                case ncmp::ne: return world.lit_bool(*la != *lb);
                case ncmp::l : return world.lit_bool(*la <  *lb);
                case ncmp::le: return world.lit_bool(*la <= *lb);
                case ncmp::g : return world.lit_bool(*la >  *lb);
                case ncmp::ge: return world.lit_bool(*la >= *lb);
                default: std::unreachable();
            }
            // clang-format on
        }
    }

    return world.raw_app(type, callee, {a, b});
}

template<icmp id>
const Def* normalize_icmp(const Def* type, const Def* c, const Def* arg) {
    auto& world = type->world();
    auto callee = c->as<App>();
    auto [a, b] = arg->projs<2>();

    if (auto result = fold<icmp, id>(world, type, a, b)) return result;
    if (id == icmp::f) return world.lit_ff();
    if (id == icmp::t) return world.lit_tt();
    if (Lit::isa(a) && !Lit::isa(b)) return world.call(converse(id), Defs{b, a});
    if (auto lb = Lit::isa(b))
        if (auto size = Idx::isa_lit(a->type())) {
            auto umax = idx_unsigned_max(*size), smax = idx_signed_max(*size), smin = idx_signed_min(*size);
            // clang-format off
            if (id == icmp::uge && *lb == 0   ) return world.lit_tt();
            if (id == icmp::ul  && *lb == 0   ) return world.lit_ff();
            if (id == icmp::ule && *lb == umax) return world.lit_tt();
            if (id == icmp::ug  && *lb == umax) return world.lit_ff();
            if (id == icmp::sge && *lb == smin) return world.lit_tt();
            if (id == icmp::sl  && *lb == smin) return world.lit_ff();
            if (id == icmp::sle && *lb == smax) return world.lit_tt();
            if (id == icmp::sg  && *lb == smax) return world.lit_ff();
            // clang-format on
        }
    if (a == b) {
        constexpr auto eq_mask = fe::to_underlying(icmp::e) & 0xff;
        if ((fe::to_underlying(id) & eq_mask) != 0) return world.lit_tt();
        if (id == icmp::ne) return world.lit_ff();
    }

    return world.raw_app(type, callee, {a, b});
}

template<extrema id>
const Def* normalize_extrema(const Def* type, const Def* c, const Def* arg) {
    auto& world = type->world();
    auto callee = c->as<App>();
    auto [a, b] = arg->projs<2>();
    if (auto result = fold<extrema, id>(world, type, a, b)) return result;
    return world.raw_app(type, callee, {a, b});
}

const Def* normalize_abs(const Def* type, const Def* c, const Def* a) {
    auto& world = type->world();
    auto mode   = c->as<App>()->decurry()->arg();

    if (auto ls = Lit::isa(Idx::isa(type)), la = Lit::isa(a); ls && la && *ls % 2 == 0 && *la == idx_signed_min(*ls)) {
        if (!Lit::isa(mode)) return {};
        if (has_flag(mode, Mode::nsw)) return world.bot(type);
    }
    if (auto result = fold<abs>(world, type, a)) return result;
    return {};
}

template<bit1 id>
const Def* normalize_bit1(const Def* type, const Def* c, const Def* a) {
    auto& world = type->world();
    auto callee = c->as<App>();
    auto s      = callee->arg();
    // TODO cope with wrap around

    if constexpr (id == bit1::id) return a;

    if (auto ls = Lit::isa(s)) {
        switch (id) {
            case bit1::f: return world.lit_idx(*ls, 0);
            case bit1::t: return world.lit_idx(*ls, *ls - 1);
            case bit1::id: std::unreachable();
            default: break;
        }

        assert(id == bit1::neg);
        if (auto la = Lit::isa(a)) return world.lit_idx_mod(*ls, ~*la);
    }

    if constexpr (id == bit1::neg) {
        if (auto n = Axm::isa(bit1::neg, a)) return n->arg();
        if (auto cmp = Axm::isa<icmp>(a)) return world.call(negate(cmp.id()), cmp->arg());
        if (auto cmp = Axm::isa<math::cmp>(a)) {
            auto neg = Annex::id<math::cmp>(Annex::base<math::cmp>() | (cmp.sub() ^ 0b1111));
            return world.call(neg, cmp->decurry()->decurry()->arg(), cmp->arg());
        }
    }

    return {};
}

template<bit2 id>
const Def* normalize_bit2(const Def* type, const Def* c, const Def* arg) {
    auto& world = type->world();
    auto callee = c->as<App>();
    auto [a, b] = arg->projs<2>();
    auto mode   = callee->decurry()->arg();
    auto s      = callee->arg();
    auto ls     = Lit::isa(s);
    // TODO cope with wrap around

    if (is_commutative(id) && Def::commute(a, b)) std::swap(a, b);

    auto tab = make_truth_table(id);
    if (auto res = merge_cmps<icmp>(tab, a, b)) return res;
    if (auto res = merge_cmps<math::cmp>(tab, a, b)) return res;

    auto la = Lit::isa(a);
    auto lb = Lit::isa(b);

    // clang-format off
    switch (id) {
        case bit2::    f: return world.lit(type, 0);
        case bit2::    t: if (ls) return world.lit(type, *ls-1_u64); break;
        case bit2::  fst: return a;
        case bit2::  snd: return b;
        case bit2:: nfst: return world.call(bit1::neg,  mode, a);
        case bit2:: nsnd: return world.call(bit1::neg,  mode, b);
        case bit2:: ciff: return world.call(bit2:: iff, mode, Defs{b, a});
        case bit2::nciff: return world.call(bit2::niff, mode, Defs{b, a});
        default:         break;
    }

    if (la && lb && ls) {
        switch (id) {
            case bit2::and_: return world.lit_idx    (*ls,   *la &  *lb);
            case bit2:: or_: return world.lit_idx    (*ls,   *la |  *lb);
            case bit2::xor_: return world.lit_idx    (*ls,   *la ^  *lb);
            case bit2::nand: return world.lit_idx_mod(*ls, ~(*la &  *lb));
            case bit2:: nor: return world.lit_idx_mod(*ls, ~(*la |  *lb));
            case bit2::nxor: return world.lit_idx_mod(*ls, ~(*la ^  *lb));
            case bit2:: iff: return world.lit_idx_mod(*ls, ~ *la |  *lb);
            case bit2::niff: return world.lit_idx    (*ls,   *la & ~*lb);
            default: std::unreachable();
        }
    }

    // A complement is a `bit1.neg` around `and`, `or`, or `xor`, which takes it out of its operands.
    auto neg = [&](const Def* x) { return world.call(bit1::neg, mode, x); };
    auto op  = [&](bit2 o, const Def* x, const Def* y) { return world.call(o, mode, Defs{x, y}); };
    switch (id) {
        case bit2::nand: return neg(op(bit2::and_, a, b));
        case bit2:: nor: return neg(op(bit2:: or_, a, b));
        case bit2::nxor: return neg(op(bit2::xor_, a, b));
        case bit2:: iff: return op(bit2::or_,  neg(a), b);
        case bit2::niff: return op(bit2::and_, a, neg(b));
        case bit2::xor_:
            if (auto n = Axm::isa(bit1::neg, a)) return neg(op(bit2::xor_, n->arg(), b));
            if (auto n = Axm::isa(bit1::neg, b)) return neg(op(bit2::xor_, a, n->arg()));
            break;
        default: break;
    }

    auto unary = [&](bool x, bool y, const Def* a) -> const Def* {
        if (!x && !y) return world.lit(type, 0);
        if ( x &&  y) return ls ? world.lit(type, *ls-1_u64) : nullptr;
        if (!x &&  y) return a;
        if ( x && !y) return neg(a);
        return nullptr;
    };
    // clang-format on

    if (is_commutative(id) && a == b) {
        if (auto res = unary(tab[0][0], tab[1][1], a)) return res;
    }

    if (la) {
        if (*la == 0) {
            if (auto res = unary(tab[0][0], tab[0][1], b)) return res;
        } else if (ls && *la == *ls - 1_u64) {
            if (auto res = unary(tab[1][0], tab[1][1], b)) return res;
        }
    }

    if (lb) {
        if (*lb == 0) {
            if (auto res = unary(tab[0][0], tab[1][0], a)) return res;
        } else if (ls && *lb == *ls - 1_u64) {
            if (auto res = unary(tab[0][1], tab[1][1], a)) return res;
        }
    }

    if (ls == 2 && (id == bit2::and_ || id == bit2::or_))
        if (auto res = fold_ranges(a, b, id == bit2::or_)) return res;

    if (auto res = reassociate<bit2>(id, world, a, b)) return res;

    return world.raw_app(type, callee, {a, b});
}

const Def* normalize_idx(const Def* type, const Def* c, const Def* arg) {
    auto& world = type->world();
    auto callee = c->as<App>();
    if (auto i = Lit::isa(arg)) {
        if (*i == 0) return world.lit(type, 0); // inhabits every `Idx s`, even a symbolic one
        if (auto s = Lit::isa(Idx::isa(type))) {
            if (*i < *s) return world.lit_idx(*s, *i);
            if (auto m = Lit::isa(callee->decurry()->arg()))
                return *m || *s == 0 ? world.bot(type) : world.lit_idx_mod(*s, *i);
        }
    }

    return {};
}

template<shr id>
const Def* normalize_shr(const Def* type, const Def* c, const Def* arg) {
    auto& world = type->world();
    auto callee = c->as<App>();
    auto [a, b] = arg->projs<2>();
    auto s      = Idx::isa(a->type());
    auto ls     = Lit::isa(s);
    auto width  = ls.transform(idx_shift_width);

    if (auto result = fold<shr, id>(world, type, a, b)) return result;

    if (auto la = Lit::isa(a); la && *la == 0) return a;

    if (auto lb = Lit::isa(b)) {
        if (width && *lb >= *width) return world.bot(type);

        if (*lb == 0) return a;
        // `a >> k` is `a / 2^k`; a backend picks the shift.
        if (id == shr::l && ls) return world.call(divnz::udiv, Defs{a, world.lit(type, idx_pow2(int(*lb)))});
    }

    return world.raw_app(type, callee, {a, b});
}

/// @name Saturation
/// Idioms that clamp an operation to a range, which become core.sat.
///@{
/// Is @p n `s - 1 - y`, i.e. `~y` for a power of two `s`, in the `Idx s` of @p y?
bool is_max_minus(const Def* n, const Def* y) {
    auto s = Idx::isa_lit(y->type());
    if (!s || *s < 2) return false;
    if (auto ln = Lit::isa(n), ly = Lit::isa(y); ln && ly) return *ln == *s - 1 - *ly;
    if (!fe::has_single_bit(*s)) return false;
    if (auto neg = Axm::isa(bit1::neg, n)) return neg->arg() == y;
    if (auto x = Axm::isa(bit2::xor_, n)) {
        auto [p, q] = x->args<2>();
        return p == y && Lit::isa(q) == *s - 1;
    }
    return false;
}

/// `umin(x, ~y) + y`, as LLVM canonicalizes `uadd.sat`, or `umax(x, l) + (0 - l)`, what `umax(x, l) - l` normalizes to.
const Def* fuse_sat_add(const Def* a, const Def* b) {
    auto& w = a->world();
    for (auto [u, y] : {std::pair{a, b}, std::pair{b, a}}) {
        if (auto mn = Axm::isa(extrema::umin, u)) {
            auto [p, q] = mn->args<2>();
            if (is_max_minus(q, y)) return w.call(sat::add, w.lit_ff(), Defs{p, y});
            if (is_max_minus(p, y)) return w.call(sat::add, w.lit_ff(), Defs{q, y});
        }
        if (auto mx = Axm::isa(extrema::umax, u)) {
            auto [p, q] = mx->args<2>();
            auto s      = Idx::isa_lit(y->type());
            if (auto lq = Lit::isa(q), ly = Lit::isa(y); s && lq && ly && *ly == idx_sub(*s, 0, *lq))
                return w.call(sat::sub, w.lit_ff(), Defs{p, q});
        }
    }
    return nullptr;
}

/// `umax(x, y) - y`.
const Def* fuse_sat_sub(const Def* a, const Def* b) {
    if (auto mx = Axm::isa(extrema::umax, a)) {
        auto [p, q] = mx->args<2>();
        auto& w     = a->world();
        if (q == b) return w.call(sat::sub, w.lit_ff(), Defs{p, b});
        if (p == b) return w.call(sat::sub, w.lit_ff(), Defs{q, b});
    }
    return nullptr;
}

/// The `x: Idx d` of `conv.s D x` (@p sign) or `conv.u D x`, or a literal @p e of `Idx D` that `Idx d` holds as well.
const Def* narrow_operand(const Def* e, nat_t d, bool sign) {
    auto& w = e->world();
    if (auto c = Axm::isa<conv>(e); c && (c.id() == conv::s) == sign && Idx::isa_lit(c->arg()->type()) == d)
        return c->arg();
    auto l = Lit::isa(e);
    auto D = Idx::isa_lit(e->type());
    if (!l || !D) return nullptr;
    if (!sign) return *l < d ? w.lit_idx(d, *l) : nullptr;
    auto v = idx_sext(*D, *l);
    if (v.mag <= (v.neg ? idx_signed_min_abs(d) : idx_signed_max(d))) return w.lit_idx(d, idx_from_signed(d, v));
    return nullptr;
}

/// The signed literal @p def of `Idx D`, if it is one.
std::optional<SInt> slit(const Def* def) {
    auto l = Lit::isa(def);
    auto D = Idx::isa_lit(def->type());
    if (l && D) return idx_sext(*D, *l);
    return {};
}

/// Is @p a the signed value @p b?
constexpr bool is(std::optional<SInt> a, SInt b) { return a && a->mag == b.mag && (a->neg == b.neg || b.mag == 0); }

/// `x` clamped to the range of `Idx d` and converted to it, where `x = a op b` is computed exactly in a wider `Idx D`
/// on the extended `a` and `b`, becomes core.sat `a op b` in `Idx d`: e.g. `conv.u d (umin(conv.u D a + conv.u D
/// b, d - 1))` and `conv.s d (smin(smax(conv.s D a + conv.s D b, -d/2), d/2 - 1))`.
const Def* fuse_sat_conv(nat_t d, const Def* x) {
    auto& w  = x->world();
    auto D   = Idx::isa_lit(x->type());
    auto bwd = Idx::size2bitwidth(d);
    if (!D || d < 2 || *D <= d) return nullptr;

    // The clamped value `e` and its signed bounds; `umin(e, h)` has the bound 0 below since `e` is no negative sum.
    const Def* e = nullptr;
    std::optional<SInt> lo, hi;
    bool umin  = false;
    auto bound = [&](const Def* def, bool smin) -> const Def* {
        auto op = Axm::isa<extrema>(def);
        if (!op || (op.id() != extrema::smin && op.id() != extrema::smax)) return nullptr;
        auto [y, l] = op->args<2>();
        auto v      = slit(l);
        if (!v || (op.id() == extrema::smin) != smin) return nullptr;
        (smin ? hi : lo) = v;
        return y;
    };
    if (auto mn = Axm::isa(extrema::umin, x)) {
        auto [y, l] = mn->args<2>();
        if (auto lh = Lit::isa(l)) e = y, hi = SInt{false, *lh}, umin = true;
    } else if (auto y = bound(x, true)) {
        e = bound(y, false);
    } else if (auto y = bound(x, false)) {
        e = bound(y, true);
        if (!e) e = y;
    }
    if (!e) return nullptr;

    auto op = Axm::isa<wrap>(e);
    if (!op || op.id() == wrap::shl) return nullptr;
    auto bwD = Idx::size2bitwidth(*D);
    if (op.id() == wrap::mul ? bwD < 2 * bwd : bwD <= bwd) return nullptr;

    auto umax = SInt{false, idx_unsigned_max(d)};
    for (bool sign : {true, false}) {
        auto [p, q] = op->args<2>();
        auto a      = narrow_operand(p, d, sign);
        auto b      = narrow_operand(q, d, sign);
        if (!a || !b) continue;
        if (sign) {
            if (umin || !is(lo, {true, idx_signed_min_abs(d)}) || !is(hi, {false, idx_signed_max(d)})) continue;
            return w.call(saturating(op.id()), w.lit_tt(), Defs{a, b});
        }
        // `umin` sees a difference below zero as a large value.
        if (umin ? op.id() == wrap::sub || !is(hi, umax) : !is(lo, {false, 0}) || (hi && !is(hi, umax))) continue;
        return w.call(saturating(op.id()), w.lit_ff(), Defs{a, b});
    }
    return nullptr;
}
///@}

/// `a op b` of core.wrap or core.sat @p id where a literal operand or `a == b` alone determines it.
template<wrap id>
const Def* trivial(World& world, const Def* type, const Def* a, const Def* b) {
    auto width = Lit::isa(Idx::isa(type)).transform(idx_shift_width);

    // clang-format off
    if (auto la = Lit::isa(a)) {
        if (*la == 0) {
            switch (id) {
                case wrap::add: return b;    // 0  + b -> b
                case wrap::sub: break;
                case wrap::mul: return a;    // 0  * b -> 0
                case wrap::shl: return a;    // 0 << b -> 0
            }
        } else if (*la == 1) {
            switch (id) {
                case wrap::add: break;
                case wrap::sub: break;
                case wrap::mul: return b;    // 1  * b -> b
                case wrap::shl: break;
            }
        }
    }

    if (auto lb = Lit::isa(b)) {
        if (*lb == 0) {
            switch (id) {
                case wrap::add: return a;    // a  + 0 -> a
                case wrap::sub: return a;    // a  - 0 -> a
                case wrap::mul: return b;    // a  * 0 -> 0
                case wrap::shl: return a;    // a << 0 -> a
            }
        }

        if (*lb == 1 && id == wrap::mul) return a; // a * 1 -> a
        if (id == wrap::shl && width && *lb >= *width) return world.bot(type);
    }

    if (a == b && id == wrap::sub) return world.lit(type, 0); // a - a -> 0
    // clang-format on

    return nullptr;
}

template<wrap id>
const Def* normalize_wrap(const Def* type, const Def* c, const Def* arg) {
    auto& world = type->world();
    auto callee = c->as<App>();
    auto [a, b] = arg->projs<2>();
    auto mode   = callee->decurry()->arg();
    auto ls     = Lit::isa(Idx::isa(a->type()));
    auto width  = ls.transform(idx_shift_width);

    if (auto result = fold<wrap, id>(world, type, a, b, mode)) return result;
    if (auto res = trivial<id>(world, type, a, b)) return res;

    if (auto lb = Lit::isa(b)) {
        if (auto lm = Lit::isa(mode); lm && ls && *lm == 0 && id == wrap::sub)
            return world.call(wrap::add, mode,
                              Defs{a, world.lit_idx(*ls, idx_sub(*ls, 0, *lb))}); // a - lb -> a + (0 - lb)

        // `a << k` is `a * 2^k` unless `2^k` is negative under `nsw`; a backend picks the shift.
        if (auto lm = Lit::isa<Mode>(mode); id == wrap::shl && lm && width && *lb < *width)
            if (auto k = idx_pow2(int(*lb)); !fe::has_flag(*lm, Mode::nsw) || k <= idx_signed_max(*ls))
                return world.call(wrap::mul, mode, Defs{a, world.lit(type, k)});
    }

    if (a == b && id == wrap::add && ls && (*ls == 0 || *ls > 2))
        return world.call(wrap::mul, mode, Defs{a, world.lit(type, 2)}); // a + a -> a * 2

    // `x - (x / c) * c` is `x % c`.
    if (id == wrap::sub) {
        if (auto k = isa_rem_div<wrap, wrap::mul, divnz, divnz::udiv>(a, b)) return world.call(divnz::urem, Defs{a, k});
        if (auto k = isa_rem_div<wrap, wrap::mul, divnz, divnz::sdiv>(a, b)) return world.call(divnz::srem, Defs{a, k});
    }

    if (id == wrap::add)
        if (auto res = fuse_sat_add(a, b)) return res;
    if (id == wrap::sub)
        if (auto res = fuse_sat_sub(a, b)) return res;
    if (auto res = reassociate<wrap>(id, world, a, b)) return res;

    return world.raw_app(type, callee, {a, b});
}

template<sat id>
const Def* normalize_sat(const Def* type, const Def* c, const Def* arg) {
    constexpr auto wid = wrapping(id);
    auto& world        = type->world();
    auto callee        = c->as<App>();
    auto [a, b]        = arg->projs<2>();
    auto sign          = callee->decurry()->arg();
    auto ls            = Lit::isa(Idx::isa(type));

    if (a->isa<Bot>() || b->isa<Bot>()) return world.bot(type);
    auto la = Lit::isa(a), lb = Lit::isa(b);
    if (auto lsign = Lit::isa<bool>(sign); la && lb && lsign && ls) {
        if (*ls == 1) return world.lit(type, 0);
        auto res = idx_sat<id>(*ls, *la, *lb, *lsign).or_else([&] {
            return fold_idx<wrap, wid>(*ls, *la, *lb, false, false);
        });
        return res ? world.lit(type, *res) : world.bot(type);
    }

    if (is_commutative(id) && Def::commute(a, b)) std::swap(a, b);
    if (auto res = trivial<wid>(world, type, a, b)) return res;
    if (a == b && id == sat::add && ls && (*ls == 0 || *ls > 2))
        return world.call(sat::mul, sign, Defs{a, world.lit(type, 2)}); // a + a -> a * 2

    return world.raw_app(type, callee, {a, b});
}

template<div id>
const Def* normalize_div(const Def* full_type, const Def*, const Def* arg) {
    auto& world    = full_type->world();
    auto [mem, ab] = arg->projs<2>();
    auto [a, b]    = ab->projs<2>();
    auto [_, type] = full_type->projs<2>(); // peel off actual type
    auto make_res  = [&, mem = mem](const Def* res) { return world.tuple({mem, res}); };

    if (auto result = fold<div, id>(world, type, a, b)) return make_res(result);
    if (Lit::isa(a) == 0) return make_res(a); // 0 / b -> 0 and 0 % b -> 0
    if (auto lb = Lit::isa(b)) {
        if (*lb == 0) return make_res(world.bot(type)); // a / 0 -> ⊥ and a % 0 -> ⊥
        // A literal divisor that is not `0` leaves nothing to trap on, since core.divnz folds `-1`.
        return make_res(world.call(nontrapping(id), Defs{a, b}));
    }

    if (a == b) {
        if (id == div::srem || id == div::urem) return make_res(world.lit(type, 0));                 // a % a -> 0
        if (auto ls = Lit::isa(Idx::isa(type)); ls && *ls != 1) return make_res(world.lit(type, 1)); // a / a -> 1
    }

    return {};
}

template<divnz id>
const Def* normalize_divnz(const Def* type, const Def* c, const Def* arg) {
    auto& world = type->world();
    auto [a, b] = arg->projs<2>();

    if (auto result = fold<div, trapping(id)>(world, type, a, b)) return result;
    if (Lit::isa(a) == 0) return a; // 0 / b -> 0 and 0 % b -> 0
    if (auto lb = Lit::isa(b)) {
        if (*lb == 0) return world.bot(type); // a / 0 -> ⊥ and a % 0 -> ⊥
        if (*lb == 1) return id == divnz::udiv || id == divnz::sdiv ? a : world.lit(type, 0);
        // A backend's division may trap on `-1`, so no literal divisor needs a guard.
        if (auto ls = Lit::isa(Idx::isa(type)); ls && *lb == *ls - 1) {
            if (id == divnz::sdiv)
                return world.call(wrap::sub, Mode::none, Defs{world.lit(type, 0), a}); // a / -1 -> 0 - a
            if (id == divnz::srem) return world.lit(type, 0);                          // a % -1 -> 0
        }
        if (id == divnz::urem && fe::has_single_bit(*lb))
            return world.call(bit2::and_, Mode::none, Defs{a, world.lit(type, *lb - 1)}); // a % 2^k -> a & (2^k - 1)
    }

    if (a == b) {
        if (id == divnz::srem || id == divnz::urem) return world.lit(type, 0);             // a % a -> 0
        if (auto ls = Lit::isa(Idx::isa(type)); ls && *ls != 1) return world.lit(type, 1); // a / a -> 1
    }

    return world.raw_app(type, c, {a, b});
}

template<conv id>
const Def* normalize_conv(const Def* dst_t, const Def* c, const Def* x) {
    auto& world = dst_t->world();
    auto callee = c->as<App>();
    auto mode   = callee->decurry()->decurry()->arg();
    auto s_t    = x->type()->as<App>();
    auto d_t    = dst_t->as<App>();
    auto s      = s_t->arg();
    auto d      = d_t->arg();
    auto ls     = Lit::isa(s);
    auto ld     = Lit::isa(d);
    auto lm     = Lit::isa<Mode>(mode);

    if (s_t == d_t) return x;
    if (x->isa<Bot>()) return world.bot(d_t);

    // `Idx 1` has exactly one inhabitant: any conversion into it is the literal 0₁. This also keeps
    // its zero-width arithmetic out of the backend (a 1-extent loop dim would otherwise emit i0).
    if (ld && *ld == 1) return world.lit(d_t, 0);
    if (ls && *ls == 1) return world.lit(d_t, 0);
    if (ld)
        if (auto res = fuse_sat_conv(*ld, x)) return res;

    // Every value fits into a wider `Idx`, so the mode does not matter.
    if (ls && ld && *ls <= *ld && lm != Mode::none) return world.call(id, Mode::none, d, x);
    // A truncation into a divisor of the source size keeps the same residue, signed or not.
    if constexpr (id == conv::s)
        if (lm == Mode::none && ls && ld && *ld != 0 && *ld < *ls && *ls % *ld == 0)
            return world.call(conv::u, Mode::none, d, x);

    if (auto l = Lit::isa(x); l && ls && ld && lm) {
        if (*ld == 0) return world.bot(d_t); // `Idx 0` has no values
        auto v = idx_sext(*ls, *l);
        if (fe::has_flag(*lm, Mode::nuw) && *l >= *ld) return world.bot(d_t);
        if (fe::has_flag(*lm, Mode::nsw) && v.mag > (v.neg ? idx_signed_min_abs(*ld) : idx_signed_max(*ld)))
            return world.bot(d_t);
        if constexpr (id == conv::u) return world.lit(d_t, *l % *ld);
        return world.lit(d_t, idx_from_signed_mod(*ld, v));
    }

    if (ls && ld)
        if (auto c1 = Axm::isa<conv>(x)) {
            auto x1 = c1->arg();
            if (auto ls1 = Lit::isa(x1->type()->as<App>()->arg()))
                if (*ls > *ls1 && (c1.id() == id || *ls % *ls1 == 0)) // the intermediate conv is widening
                    if (*ld == *ls1) return x1;                       // conv(conv(x)) -> x
        }

    // A `nuw` conversion is the identity on its values, so a following conversion subsumes it.
    if (id == conv::u)
        if (auto c1 = Axm::isa<conv>(x); c1 && c1.id() == conv::u && has_flag(conv_mode(c1), Mode::nuw))
            return world.call(id, mode, d, c1->arg());

    return {};
}

const Def* normalize_mulrem(const Def* type, const Def* callee, const Def* arg) {
    auto& world = type->world();
    auto d      = Lit::isa(callee->as<App>()->arg());
    if (!d || *d == 0) return {};

    auto [a, b] = arg->projs<2>();
    if (a->isa<Bot>() || b->isa<Bot>()) return world.bot(type);
    if (Lit::isa(a) == 0 || Lit::isa(b) == 0 || *d == 1) return world.lit(type, 0);
    if (auto la = Lit::isa(a), lb = Lit::isa(b); la && lb) return world.lit(type, idx_mul(*d, *la % *d, *lb % *d));
    return {};
}

const Def* normalize_idx2nat(const Def* type, const Def*, const Def* x) {
    auto& world = type->world();

    if (x->isa<Bot>()) return world.bot(type);
    if (auto l = Lit::isa(x)) return world.lit_nat(*l);
    if (Idx::isa_lit(x->type()) == 1) return world.lit_nat_0();

    return {};
}

const Def* normalize_bitcast(const Def* dst_t, const Def*, const Def* src) {
    auto& world = dst_t->world();
    auto src_t  = src->type();

    if (src->isa<Bot>()) return world.bot(dst_t);
    if (src_t == dst_t) return src;
    if (auto d = Idx::isa(dst_t); d && Idx::isa(src_t)) return world.call(conv::u, Mode::nuw, d, src);

    if (auto other = Axm::isa<bitcast>(src))
        return other->arg()->type() == dst_t ? other->arg() : world.call<bitcast>(dst_t, other->arg());

    if (auto i2n = Axm::isa<idx2nat>(src); i2n && Idx::isa(dst_t))
        return i2n->arg()->type() == dst_t ? i2n->arg() : world.call<bitcast>(dst_t, i2n->arg());

    if (auto l = Lit::isa(src)) {
        if (dst_t->isa<Nat>()) return world.lit(dst_t, *l);
        if (auto size = Idx::isa(dst_t)) {
            if (auto s = Lit::isa(size); s && *l >= *s) return world.bot(dst_t);
            return world.lit(dst_t, *l);
        }
    }

    return {};
}

/// The pointer size of the one loaded native backend; a 64-bit host otherwise, which is what `ll` compiles for.
static nat_t ptr_size(World& world) {
    auto target = world.driver().isa_target();
    return target ? target->ptr_size() : 8;
}

// TODO in contrast to C, we might want to give singleton types like 'Idx 1' a size of 0 and simply nuke each
// and every occurance of these types in a later phase
// TODO Pi and others
template<trait id>
const Def* normalize_trait(const Def*, const Def*, const Def* type) {
    auto& world = type->world();
    if (Axm::isa<M>(type)) {
        return world.lit_nat(id == trait::size ? 0 : 1); // the ll backend drops it
    } else if (Axm::isa<Ptr>(type) || type->isa<Pi>()) {
        return world.lit_nat(ptr_size(world)); // a Pi gets lowered to a function pointer
    } else if (type->isa<Nat>()) {
        return world.lit_nat(8); // every backend lowers a Nat value to an I64
    } else if (auto size = Idx::isa_lit(type)) {
        return world.lit_nat(std::max<u64>(1, std::bit_ceil(Idx::size2bitwidth(*size)) / 8));
    } else if (auto w = math::isa_f(type)) {
        switch (u64(*w)) {
            case 16: return world.lit_nat(2);
            case 32: return world.lit_nat(4);
            case 64: return world.lit_nat(8);
            default: return {};
        }
    } else if (auto u = Axm::isa<Union>(type); u || type->isa<Sigma>()) {
        auto n = u ? Lit::isa(u->arg()->arity()) : std::optional<nat_t>(type->num_ops());
        if (!n) return {};
        auto projs = u ? u->arg()->projs(*n) : DefVec();

        // A Sigma places its members one after another, a Union all at the same offset.
        auto l = layout(u ? Defs(projs) : type->ops(), u);
        if (!l) return {};
        return world.lit_nat(id == trait::align ? l->align : fe::pad(l->size, l->align));
    } else if (auto arr = type->isa_imm<Arr>()) {
        // One axis at a time, so a fused Arr multiplies in every extent: `«a, b; T»` is `a * size «b; T»`.
        auto elem = arr->elem();
        if (!elem) return {};
        auto align = op(trait::align, elem);
        if constexpr (id == trait::align) return align;
        auto b = op(trait::size, elem);
        if (!Axm::isa(trait::size, b)) return world.call(nat::mul, Defs{arr->arity(), b});
    }

    return {};
}

template<pe id>
const Def* normalize_pe(const Def* type, const Def*, const Def* arg) {
    auto& world = type->world();

    if constexpr (id == pe::is_closed) {
        if (Axm::isa(pe::hlt, arg)) return world.lit_ff();
        if (arg->is_closed()) return world.lit_tt();
    }

    if constexpr (id == pe::is_rec) {
        if (arg->isa_imm<Lam>()) return world.lit_ff();
        if (auto var = arg->isa<Var>()) arg = var->binder();
        if (auto mut = arg->isa_mut())
            if (auto rec = world.is_recursive(mut)) return world.lit_bool(*rec);
    }

    return {};
}

MIM_core_NORMALIZER_IMPL

} // namespace mim::plug::core
