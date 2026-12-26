#include "mim/plug/mach/legalize.h"

#include <algorithm>
#include <bit>
#include <vector>

#include <mim/plug/core/core.h>
#include <mim/plug/math/math.h>
#include <mim/plug/mem/mem.h>
#include <mim/plug/vec/vec.h>

#include "mim/plug/mach/aggregate.h"
#include "mim/plug/mach/cont.h"
#include "mim/plug/mach/mach.h"

namespace mim::plug::mach {

namespace {

u64 total(fe::View<u64> cs) { return std::ranges::fold_left(cs, u64(0), std::plus<>()); }

/// The bit width of an integer or float @p t, else 0.
u64 scalar_bits(const Def* t) {
    if (auto s = Idx::isa(t)) return Idx::size2bitwidth(s);
    return math::isa_f(t).value_or(0);
}

/// No Target divides or converts to or from a float at fewer than 32 bits.
bool narrow(u64 bits) { return bits == 8 || bits == 16; }

bool is_signed(core::divnz id) { return id == core::divnz::sdiv || id == core::divnz::srem; }

/// An unsigned quotient or remainder of extended operands fits their size again.
core::Mode narrowed(bool sign) { return sign ? core::Mode::none : core::Mode::nuw; }

/// @p acc or'ed with @p x, zero-extended and shifted left by @p off.
const Def* pack(World& w, const Def* acc, const Def* x, u64 off) {
    x = core::zext(w, x);
    if (off != 0) x = core::op(core::wrap::shl, x, w.lit_i64(off));
    return acc ? w.call(core::bit2::or_, 0_n, Defs{acc, x}) : x;
}

/// `a / d == (a * m) >> (bits + s)` for every `a` below `2^k` (Granlund–Montgomery); `m` may need `bits + 1` bits.
struct UMagic {
    nat_t m;
    u64 s;
};

UMagic umagic(u64 bits, u64 d, u64 k) {
    for (u64 s = 0;; ++s) {
        auto p = nat_t(1) << (bits + s);
        auto m = (p + d - 1) / d;
        if ((m * d - p) * ((nat_t(1) << k) - 1) < p) return {m, s};
    }
}

/// The signed magic number `m`, as `bits` bits, and shift `s` of the divisor `±ad` (Hacker's Delight, 10–1).
struct SMagic {
    u64 m, s;
};

SMagic smagic(u64 bits, u64 mask, u64 ad, bool neg) {
    auto top = u64(1) << (bits - 1);
    auto t   = top + (neg ? 1 : 0);
    auto anc = t - 1 - t % ad;
    auto p   = bits - 1;
    auto q1 = top / anc, r1 = top - q1 * anc;
    auto q2 = top / ad, r2 = top - q2 * ad;
    auto twice = [&](u64& q, u64& r, u64 n) {
        q = 2 * q & mask, r = 2 * r & mask;
        if (r >= n) q = (q + 1) & mask, r = (r - n) & mask;
    };
    u64 delta;
    do {
        ++p;
        twice(q1, r1, anc);
        twice(q2, r2, ad);
        delta = ad - r2;
    } while (q1 < delta || (q1 == delta && r1 == 0));
    auto m = (q2 + 1) & mask;
    return {neg ? (0 - m) & mask : m, p - bits};
}

core::icmp unsigned_cmp(core::ncmp id) {
    switch (id) {
        case core::ncmp::e: return core::icmp::e;
        case core::ncmp::ne: return core::icmp::ne;
        case core::ncmp::l: return core::icmp::ul;
        case core::ncmp::le: return core::icmp::ule;
        case core::ncmp::g: return core::icmp::ug;
        case core::ncmp::ge: return core::icmp::uge;
        default: std::unreachable(); // `f` and `t` normalize to literals.
    }
}

/// The byte offset of field @p i of @p sigma.
u64 field_offset(const Def* sigma, size_t i) {
    auto fields = sigma->projs();
    if (auto l = core::layout(Defs(fields).first(i + 1))) return l->offsets[i];
    sigma->blame("type `{}` has no static size or alignment", sigma).bail();
}

/// Collects into @p mask the lanes `tuple#i` that the tree of @p id over @p def joins, if all are lanes of one @p
/// tuple.
bool join_lanes(core::bit2 id, const Def* def, const Def*& tuple, u64& mask) {
    if (auto b = Axm::isa(id, def)) {
        auto [x, y] = b->args<2>();
        return join_lanes(id, x, tuple, mask) && join_lanes(id, y, tuple, mask);
    }
    if (auto ex = def->isa<Extract>())
        if (auto i = Lit::isa(ex->index()); i && *i < 64 && (!tuple || tuple == ex->tuple())) {
            tuple = ex->tuple();
            mask |= u64(1) << u64(*i);
            return true;
        }
    return false;
}

} // namespace

const Def* Legalize::lane(const Def* vec, u64 n, fe::View<u64> cs, u64 j) {
    if (Lit::isa(vec->type()->arity()) == n) return vec->proj(n, j);
    size_t c = 0;
    while (j >= cs[c])
        j -= cs[c++];
    auto chunk = vec->proj(cs.size(), c);
    return chunk->proj(cs[c], j);
}

const Def* Legalize::group(World& w, Defs lanes, fe::View<u64> cs, const Def* like) {
    if (Lit::isa(like->type()->arity()) == lanes.size()) return w.tuple(lanes);
    auto first = size_t(0);
    return w.tuple(DefVec(cs.size(), [&](size_t c) {
        auto n     = size_t(cs[c]);
        auto chunk = lanes.subspan(first, n);
        first += n;
        return w.tuple(chunk);
    }));
}

bool Legalize::is_value(const Def* args) {
    for (auto arg : args->projs()) {
        auto res = rewrite(arg);
        if (res->type()->isa<Nat>() && !Lit::isa(res)) return false;
    }
    return true;
}

const Def* Legalize::val(const Def* def) {
    auto res = rewrite(def);
    if (auto l = Lit::isa<u64>(res); l && res->type()->isa<Nat>()) return new_world().lit_i64(*l);
    return res;
}

/// A `conv.u` into a dynamic `Idx n` only retypes its operand, as does one into an odd `n` whose operand fits.
const Def* Legalize::index(const Def* i) {
    if (auto conv = Axm::isa(core::conv::u, i)) {
        auto x = conv->arg();
        if (!Idx::isa_lit(i->type())) return rewrite(x);
        if (auto n = core::isa_odd_idx(i->type())) {
            if (core::conv_fits(conv, core::Mode::nuw, *n)) return rewrite(x);
            auto y = core::zext(new_world(), rewrite(x));
            return new_world().call(core::divnz::urem, Defs{y, new_world().lit_i64(u64(*n))});
        }
    }
    return rewrite(i);
}

const Def* Legalize::rewrite_imm_Bot(const Bot* bot) {
    auto type = rewrite(bot->type());
    // No register holds `⊥`, but it may be any value.
    if (isa_ilane(type) || type == new_world().type_bool() || math::isa_f(type)) return new_world().lit(type, 0);
    return new_world().bot(type);
}

const Def* Legalize::rewrite_imm_Lit(const Lit* lit) {
    if (lit->type()->isa<Nat>()) return new_world().lit_nat(lit->get());
    return RWPhase::rewrite_imm_Lit(lit);
}

const Def* Legalize::coerce_leaf(const Def* type, const Def* val) {
    auto& w = new_world();
    if (auto l = Lit::isa<u64>(val); l && type == w.type_i64() && val->type()->isa<Nat>()) return w.lit_i64(*l);
    if (type == w.type_i64() && Pi::isa_cn(val->type())) return address(val);
    auto from = pchunks(val->type());
    if (auto to = pchunks(type)) {
        if (from) return pred(type, bools(val), val);
        auto n = total(*to);
        if (val->type() == w.arr(u64(n), w.type_bool())) return pred(type, val->projs(n));
    }
    if (from && type == w.arr(total(*from), w.type_bool())) return w.tuple(bools(val));
    return nullptr;
}

const Def* Legalize::pred_type(const Def* vec) {
    auto arr  = vec->isa_imm<Arr>();
    auto n    = arr ? Lit::isa<u64>(arr->arity()) : std::nullopt;
    auto bits = arr ? math::isa_f(arr->elem()) : std::nullopt;
    if (is_ilanes(vec)) bits = isa_ilane(arr->elem());
    if (!n || *n < 2 || !bits) return nullptr;
    auto& w    = new_world();
    auto width = w.lit_nat(target_.mask_preds() ? 1 : *bits);
    auto chunk = [&](u64 k) { return k == 1 ? w.type_bool() : w.app(w.app(w.annex<Pred>(), width), w.lit_nat(k)); };
    if (target_.is_vec(vec)) return chunk(*n);
    if (auto cs = target_.chunks(vec)) return w.sigma(DefVec(cs->size(), [&](size_t c) { return chunk((*cs)[c]); }));
    return nullptr;
}

const Def* Legalize::mask(const Def* vec, const Def* old_pred) {
    auto& w   = new_world();
    auto type = pred_type(vec);
    auto pred = rewrite(old_pred);
    auto n    = Lit::as<u64>(old_pred->type()->arity());
    if (target_.mask_preds() || pred != w.pack(n, w.lit_tt())) return coerce(type, pred);
    auto cs   = *pchunks(type);
    auto ones = w.lit(rewrite(vec->as<Arr>()->elem()), u64(-1) >> (64 - lane_bits(vec)));
    return w.tuple(DefVec(cs.size(), [&](size_t c) {
        return w.call<view>(type->proj(cs.size(), c), w.pack(cs[c], ones)); //
    }));
}

const Def* Legalize::access(const Def* vec, const Def* mem, const Def* pred, auto emit) {
    auto& w   = new_world();
    auto ps   = mask(vec, pred);
    auto n    = Lit::as<u64>(vec->arity());
    auto cs   = target_.chunks(vec).value_or(fe::Vector<u64>{n});
    auto elem = rewrite(vec->as<Arr>()->elem());
    auto res  = DefVec();
    mem       = rewrite(mem);
    for (size_t c = 0, first = 0; c != cs.size(); first += cs[c++]) {
        // The lanes of the old vector `v` that this register covers.
        auto part = [&](const Def* v) -> const Def* {
            auto split = target_.chunks(v->type());
            auto nv    = rewrite(v);
            if (!split || *split == cs) return chunk(nv, n, cs, c, first);
            return w.tuple(DefVec(cs[c], [&](size_t j) { return lane(nv, n, *split, first + j); }));
        };
        auto app = emit(w.arr(cs[c], elem), mem, ps->proj(cs.size(), c), first, part);
        mem      = Target::next_mem(app);
        if (mem != app) res.emplace_back(app->proj(2, 1));
    }
    return res.empty() ? mem : w.tuple({mem, w.tuple(res)});
}

std::optional<fe::Vector<u64>> Legalize::pchunks(const Def* type) {
    if (auto p = isa_pred(type)) return fe::Vector<u64>{p->second};
    auto n = type->isa<Sigma>() || type->isa<Arr>() ? Lit::isa<u64>(type->arity()) : std::nullopt;
    if (!n || *n < 2) return {};
    auto res = fe::Vector<u64>();
    auto any = false;
    for (auto t : type->projs(*n))
        if (auto p = isa_pred(t))
            res.emplace_back(p->second), any = true;
        else if (t == type->world().type_bool())
            res.emplace_back(1);
        else
            return {};
    if (!any) return {};
    return res;
}

/// The bit @p j of the integer @p x as a `Bool`.
static const Def* bit(const Def* x, u64 j) {
    auto& w      = x->world();
    auto shifted = j == 0 ? x : w.call(core::shr::l, Defs{x, w.lit(x->type(), j)});
    return w.call(core::conv::u, core::Mode::none, w.lit_nat(2), shifted);
}

const Def* Legalize::chunk(const Def* v, u64 n, fe::View<u64> cs, size_t c, u64 first) {
    if (cs.size() == 1 || Lit::isa(v->type()->arity()) != n) return v->proj(cs.size(), c);
    if (cs[c] == 1) return v->proj(n, first);
    return v->world().tuple(DefVec(cs[c], [&](size_t j) { return v->proj(n, first + j); }));
}

const Def* Legalize::bool_of(const Def* chunk, u64 j) {
    if (!isa_pred(chunk->type())) return chunk;
    return bit(new_world().call<pbits>(chunk), j);
}

DefVec Legalize::bools(const Def* p) {
    auto cs  = *pchunks(p->type());
    auto res = DefVec();
    for (size_t c = 0; c != cs.size(); ++c)
        for (u64 j = 0; j != cs[c]; ++j)
            res.emplace_back(bool_of(p->proj(cs.size(), c), j));
    return res;
}

const Def* Legalize::bool_lane(const Def* p, u64 i) {
    auto cs = *pchunks(p->type());
    auto c  = size_t(0);
    for (; i >= cs[c]; i -= cs[c++]) {}
    return bool_of(p->proj(cs.size(), c), i);
}

const Def* Legalize::pred(const Def* type, Defs bs, const Def* like) {
    auto& w    = new_world();
    auto cs    = *pchunks(type);
    auto from  = like ? pchunks(like->type()) : std::nullopt;
    auto parts = DefVec();
    for (size_t c = 0, first = 0; c != cs.size(); first += cs[c++]) {
        auto t     = type->proj(cs.size(), c);
        auto lanes = bs.subspan(first, cs[c]);
        // The chunks of `like` that overlap these lanes, and the lane where the first one starts.
        auto srcs  = DefVec();
        auto start = u64(0);
        for (size_t d = 0, o = 0; from && d != from->size(); o += (*from)[d++]) {
            if (o + (*from)[d] <= first || o >= first + cs[c]) continue;
            if (srcs.empty()) start = o;
            srcs.emplace_back(like->proj(from->size(), d));
        }
        if (srcs.size() == 1 && start == first && srcs[0]->type() == t) {
            parts.emplace_back(srcs[0]);
        } else if (auto p = isa_pred(t)) {
            auto res  = repred(p->first, p->second, first, srcs, start);
            auto size = w.lit_nat(p->second > 32 ? 1_n << 64 : 1_n << 32);
            parts.emplace_back(
                res ? res : w.call<punbits>(w.lit_nat(p->first), w.lit_nat(p->second), bits(w.tuple(lanes), size)));
        } else {
            parts.emplace_back(lanes[0]);
        }
    }
    return w.tuple(parts);
}

const Def* Legalize::repred(u64 bits, u64 m, u64 first, Defs srcs, u64 start) {
    auto& w = new_world();
    auto ps = std::vector<std::pair<nat_t, nat_t>>();
    for (auto src : srcs)
        if (auto p = isa_pred(src->type()))
            ps.emplace_back(*p);
        else
            return nullptr;
    // A mask's lanes are its bits, and an instruction on a byte or more of them ignores the bits above.
    if (bits == 1) {
        if (ps.size() == 1 && ps[0].first == 1 && m >= 8 && (first - start) % m == 0)
            return w.call<pwiden>(w.lit_nat(1), w.lit_nat(m), w.lit_nat((first - start) / m), srcs[0]);
        auto same = std::ranges::all_of(ps, [&](auto p) { return p == ps[0]; });
        if (start != first || ps.size() < 2 || !std::has_single_bit(ps.size()) || !same || ps[0].first != 1
            || ps[0].second < 8 || ps.size() * ps[0].second != m)
            return nullptr;
        auto parts = DefVec(srcs.begin(), srcs.end());
        for (; parts.size() != 1; parts.resize(parts.size() / 2))
            for (size_t i = 0; i != parts.size() / 2; ++i)
                parts[i] = w.call<pnarrow>(w.lit_nat(1), w.lit_nat(2), w.tuple({parts[2 * i], parts[2 * i + 1]}));
        return parts[0];
    }
    if (ps.size() == 1 && ps[0].first == 32 && bits == 64 && (first - start) % m == 0) {
        auto n = u64(ps[0].second);
        auto k = (first - start) / m;
        if ((n == 4 && ((m == 4 && k == 0) || (m == 2 && k < 2)))
            || (n == 8 && ((m == 4 && k < 2) || (m == 8 && k == 0))) || (n == 16 && m == 8 && k < 2))
            return w.call<pwiden>(w.lit_nat(bits), w.lit_nat(m), w.lit_nat(k), srcs[0]);
    }
    if (start != first || bits != 32 || ps.empty() || ps.size() > 2 || ps[0].first != 64) return nullptr;
    if (ps.size() == 1 && ps[0].second == m && (m == 4 || m == 8))
        return w.call<pnarrow>(w.lit_nat(bits), w.lit_nat(1), srcs[0]);
    if (ps.size() == 2 && ps[1] == ps[0] && 2 * ps[0].second == m && m >= 4)
        return w.call<pnarrow>(w.lit_nat(bits), w.lit_nat(2), w.tuple(srcs));
    return nullptr;
}

const Def* Legalize::bits(const Def* v, const Def* s) {
    auto& w = new_world();
    auto to
        = [&](const Def* x) { return x->type() == w.type_idx(s) ? x : w.call(core::conv::u, core::Mode::none, s, x); };
    auto pcs = pchunks(v->type());
    if (pcs && pcs->size() == 1) return to(w.call<pbits>(v));
    auto cs        = pcs.value_or(fe::Vector<u64>(size_t(Lit::as(v->type()->arity())), 1));
    const Def* acc = nullptr;
    for (size_t c = 0, off = 0; c != cs.size(); off += cs[c++]) {
        auto chunk = v->proj(cs.size(), c);
        acc        = pack(w, acc, isa_pred(chunk->type()) ? w.call<pbits>(chunk) : chunk, off);
    }
    return to(acc);
}

const Def* Legalize::predicate(Axm::IsA<vec::pzip, App> zip) {
    auto& w = new_world();
    auto n  = Lit::isa<u64>(zip->type()->arity());
    if (!n || *n < 2 || vec::num_vecs(zip) != 2) return nullptr;
    auto f      = vec::fn(zip);
    auto [a, b] = zip->args<2>();
    if (Axm::isa<math::cmp, 1>(f) || Axm::isa<core::icmp, 1>(f)) {
        auto type = pred_type(a->type());
        if (!type) return nullptr;
        auto bits = w.lit_nat(target_.mask_preds() ? 1 : lane_bits(a->type()));
        auto fn   = rewrite(f);
        auto x = rewrite(a), y = rewrite(b);
        auto cs    = *pchunks(type);
        auto parts = DefVec();
        for (size_t c = 0, first = 0; c != cs.size(); first += cs[c++]) {
            auto args = w.tuple({chunk(x, *n, cs, c, first), chunk(y, *n, cs, c, first)});
            parts.emplace_back(cs[c] == 1 ? w.app(fn, args) : w.call<pcmp>(bits, fn, args));
        }
        return w.tuple(parts);
    }
    if (!Axm::isa<core::bit2, 1>(f) || zip->type() != old_world().arr(*n, old_world().type_bool())) return nullptr;
    auto x = rewrite(a), y = rewrite(b);
    auto type = pchunks(x->type()) ? x->type() : pchunks(y->type()) ? y->type() : nullptr;
    if (!type) return nullptr;
    x       = coerce(type, x);
    y       = coerce(type, y);
    auto fn = rewrite(f);
    auto cs = *pchunks(type);
    // The lanes outside the mask are undefined, so the mask goes.
    return w.tuple(DefVec(cs.size(), [&](size_t c) {
        auto xy = w.tuple({x->proj(cs.size(), c), y->proj(cs.size(), c)});
        return isa_pred(xy->type()->proj(2, 0)) ? w.call<pmap>(fn, xy) : w.app(fn, xy);
    }));
}

const Def* Legalize::select(const App* sel) {
    auto& w        = new_world();
    auto [c, x, y] = sel->args<3>();
    auto n         = Lit::isa<u64>(sel->type()->arity());
    if (!n) return nullptr;
    auto X = rewrite(x), Y = rewrite(y);
    if (auto type = pred_type(x->type())) {
        auto p     = coerce(type, rewrite(c));
        auto blend = [&](const Def* p, const Def* x, const Def* y) {
            // Vectors of integers only compare by `e` and greater, so the complement would take one more instruction.
            if (auto cmp = Axm::isa<pcmp>(p); cmp && !target_.mask_preds()) {
                auto [bits, lanes, T, fn, xy] = cmp->uncurry_args<5>();
                if (auto f = Axm::isa<core::icmp>(fn)) {
                    auto id = f.id() == core::icmp::ne  ? core::icmp::e
                            : f.id() == core::icmp::sle ? core::icmp::sg
                            : f.id() == core::icmp::sge ? core::icmp::sl
                                                        : f.id();
                    if (id != f.id())
                        return w.call<pselect>(Defs{w.call<pcmp>(bits, w.app(w.annex(id), f->arg()), xy), y, x});
                }
            }
            return w.call<pselect>(Defs{p, x, y});
        };
        auto cs    = *pchunks(type);
        auto parts = DefVec();
        for (size_t k = 0, first = 0; k != cs.size(); first += cs[k++]) {
            auto pc = p->proj(cs.size(), k);
            auto xc = chunk(X, *n, cs, k, first), yc = chunk(Y, *n, cs, k, first);
            parts.emplace_back(isa_pred(pc->type()) ? blend(pc, xc, yc) : w.select(pc, yc, xc));
        }
        return w.tuple(parts);
    }
    // `(c ∧ y) ∨ (¬c ∧ x)` works on whole predicates.
    if (pchunks(X->type()) || pchunks(Y->type())) {
        auto& o  = old_world();
        auto zip = [&](core::bit2 id, const Def* a, const Def* b) {
            auto f = o.app(o.app(o.annex(id), o.lit_nat_0()), o.lit_nat(2));
            return o.call<vec::pzip>(f, o.pack(*n, o.lit_tt()), Defs{a, b});
        };
        return rewrite(zip(core::bit2::or_, zip(core::bit2::and_, c, y), zip(core::bit2::nciff, c, x)));
    }
    auto cb    = coerce(w.arr(*n, w.type_bool()), rewrite(c));
    auto cs    = target_.chunks(x->type()).value_or(fe::Vector<u64>{*n});
    auto lanes = DefVec(*n, [&](size_t j) {
        auto xj = lane(X, *n, cs, j), yj = lane(Y, *n, cs, j);
        return w.select(cb->proj(*n, j), yj, xj);
    });
    return group(w, lanes, cs, X);
}

const Def* Legalize::rewrite_mut_Lam(Lam* old_lam) {
    auto& w  = new_world();
    auto cn  = Pi::isa_cn(old_lam->type());
    auto pi  = cn ? fun_type(cn, old_lam) : rewrite(old_lam->type())->as<Pi>();
    auto arg = fe::lookup(first_arg_, old_lam);
    if (!arg || pi->dom()->isa<Pi>()) return rewrite_stub(old_lam, w.mut_lam(pi));
    auto n       = pi->dom()->num_projs();
    auto changed = false;
    auto dom     = DefVec(n, [&](size_t i) {
        auto t  = pi->dom()->proj(n, i);
        auto a  = arg->proj(n, i)->type();
        auto cs = pchunks(a);
        if (!cs || t != w.arr(total(*cs), w.type_bool())) return t;
        changed = true;
        return a;
    });
    if (!changed) return rewrite_stub(old_lam, w.mut_lam(pi));
    return rewrite_stub(old_lam, w.mut_lam(w.pi(w.sigma(dom), pi->codom(), pi->is_implicit())));
}

const Def* Legalize::mulrem(const App* mr) {
    auto& w     = new_world();
    auto d      = Lit::isa<u64>(mr->decurry()->arg());
    auto [a, b] = mr->args<2>([this](const Def* x) { return core::zext(new_world(), rewrite(x)); });
    if (!d || *d == 0) mr->blame("native backend: `core.mulrem` needs a literal, non-zero modulus").bail();
    auto rem = [&](const Def* x) { return divide(core::divnz::urem, x, w.lit_i64(*d)); };
    auto res = [&](const Def* x) { return w.call(core::conv::u, core::Mode::nuw, rewrite(Idx::isa(mr->type())), x); };

    // Operands below 2^32 multiply without overflow.
    if (*d <= (u64(1) << 32)) return res(rem(w.call(core::wrap::mul, core::Mode::none, Defs{rem(a), rem(b)})));

    // Doubles and adds along the bits of `b`, modulo `d`, since no native backend divides 128 bits.
    auto add = [&](const Def* x, const Def* y) {
        auto gap = core::op(core::wrap::sub, w.lit_i64(*d), y);
        auto sum = core::op(core::wrap::add, x, y);
        auto off = core::op(core::wrap::sub, x, gap);
        return w.select(w.call(core::icmp::uge, Defs{x, gap}), off, sum);
    };
    a            = rem(a);
    const Def* r = w.lit_i64(0);
    for (int k = 63; k >= 0; --k) {
        r = add(r, r);
        r = w.select(bit(b, k), add(r, a), r);
    }
    return res(r);
}

const Def* Legalize::bitcast(const Def* type, const Def* x) {
    auto& w  = new_world();
    auto dst = scalar_bits(type);
    if (dst == 0 || dst > 64) return nullptr;
    auto to = [&](const Def* i) {
        auto res = resize(false, i, dst);
        return math::isa_f(type) ? w.call<core::bitcast>(type, res) : res;
    };
    if (auto src = scalar_bits(x->type())) {
        if (src == dst) return nullptr;
        return to(math::isa_f(x->type()) ? w.call<core::bitcast>(w.type_int(src), x) : x);
    }
    auto arr  = x->type()->isa_imm<Arr>();
    auto n    = arr ? Lit::isa<u64>(arr->arity()) : std::nullopt;
    auto lane = arr ? Idx::isa(arr->elem()) : nullptr;
    if (!n || !lane) return nullptr;
    auto bits      = Idx::size2bitwidth(lane);
    const Def* acc = nullptr;
    for (u64 k = 0; k != *n && k * bits < dst; ++k)
        acc = pack(w, acc, x->proj(*n, k), k * bits);
    return to(acc);
}

const Def* Legalize::resize(bool sign, const Def* x, u64 bits, core::Mode mode) {
    auto& w = new_world();
    return w.call(sign ? core::conv::s : core::conv::u, mode, w.lit_nat(Idx::bitwidth2size(bits)), x);
}

const Def* Legalize::divide(core::divnz id, const Def* a, const Def* b) {
    if (auto d = Lit::isa<u64>(b); d && *d != 0) return div_const(id, a, *d);
    if (auto bits = scalar_bits(a->type()); narrow(bits)) {
        auto sign = is_signed(id);
        return resize(false, divide(id, resize(sign, a, 32), resize(sign, b, 32)), bits, narrowed(sign));
    }
    if (target_.traps_div() && !Lit::isa(b)) return core::guard_div(new_world(), id, a, b);
    return new_world().call(id, Defs{a, b});
}

const Def* Legalize::div_const(core::divnz id, const Def* a, u64 d) {
    auto& w    = new_world();
    auto type  = a->type();
    auto b     = w.lit(type, d);
    auto plain = w.call(id, Defs{a, b});
    auto bits  = Idx::size2bitwidth(Idx::isa(type));
    if (!Axm::isa<core::divnz>(plain) || (bits != 8 && bits != 16 && bits != 32 && bits != 64)) return plain;

    auto sign = is_signed(id);
    // `core.shr.l` normalizes to this quotient, which the backends select as a shift.
    if (!sign && std::has_single_bit(d)) return plain;
    auto mask  = bits == 64 ? ~u64(0) : (u64(1) << bits) - 1;
    auto top   = u64(1) << (bits - 1);
    auto neg_d = sign && (d & top) != 0;
    auto sd    = neg_d ? (0 - d) & mask : d;
    auto shr = [&](core::shr op, const Def* x, u64 n) { return n == 0 ? x : w.call(op, Defs{x, w.lit(x->type(), n)}); };
    auto trunc = [&](const Def* x) { return bits == 64 ? x : resize(false, x, bits); };

    const Def* q = nullptr;
    if (!sign && d > top) {
        q = w.select(w.call(core::icmp::uge, Defs{a, b}), w.lit(type, 1), w.lit(type, 0));
    } else if (!sign) {
        // Below 64 bits, the product fits an `I64` but for a 32-bit `m` of 33 bits.
        auto x      = bits == 64 ? a : core::zext(w, a);
        auto [m, s] = umagic(bits, d, bits);
        auto big    = (m >> bits) != 0;
        if (big && bits >= 32 && d % 2 == 0) {
            auto z = u64(std::countr_zero(d));
            x      = shr(core::shr::l, x, z);
            auto r = umagic(bits, d >> z, bits - z);
            m = r.m, s = r.s, big = (m >> bits) != 0;
        }
        auto mulh = [&](const Def* x, u64 m) {
            if (bits == 64) return w.call(mulh::u, Defs{x, w.lit_i64(m)});
            return shr(core::shr::l, core::op(core::wrap::mul, x, w.lit_i64(m)), bits);
        };
        if (!big || bits <= 16)
            q = trunc(bits == 64 ? shr(core::shr::l, mulh(x, u64(m)), s)
                                 : shr(core::shr::l, core::op(core::wrap::mul, x, w.lit_i64(u64(m))), bits + s));
        else {
            // `t <= x`, so the fixup does not overflow at the width of `a`.
            auto t = trunc(mulh(x, u64(m - (nat_t(1) << bits))));
            x      = trunc(x);
            q = shr(core::shr::l, core::op(core::wrap::add, shr(core::shr::l, core::op(core::wrap::sub, x, t), 1), t),
                    s - 1);
        }
    } else if (std::has_single_bit(sd)) {
        auto k    = u64(std::countr_zero(sd));
        auto bias = shr(core::shr::l, shr(core::shr::a, a, bits - 1), bits - k);
        q         = shr(core::shr::a, core::op(core::wrap::add, a, bias), k);
        if (neg_d) q = core::op(core::wrap::sub, w.lit(type, 0), q);
    } else {
        auto [m, s] = smagic(bits, mask, sd, neg_d);
        auto neg_m  = (m & top) != 0;
        auto fix    = neg_d != neg_m;
        auto adjust
            = [&](const Def* h, const Def* x) { return core::op(neg_d ? core::wrap::sub : core::wrap::add, h, x); };
        if (bits == 64) {
            q = w.call(mulh::s, Defs{a, w.lit_i64(m)});
            if (fix) q = adjust(q, a);
            q = shr(core::shr::a, q, s);
        } else {
            auto x    = resize(true, a, 64);
            auto mx   = u64(int64_t(m << (64 - bits)) >> (64 - bits));
            auto prod = core::op(core::wrap::mul, x, w.lit_i64(mx));
            q         = fix ? shr(core::shr::a, adjust(shr(core::shr::a, prod, bits), x), s)
                            : shr(core::shr::a, prod, bits + s);
        }
        q = trunc(core::op(core::wrap::add, q, shr(core::shr::l, q, 63)));
    }
    if (id == core::divnz::udiv || id == core::divnz::sdiv) return q;
    return core::op(core::wrap::sub, a, core::op(core::wrap::mul, q, b));
}

const Def* Legalize::select_tree(DefVec level, const Def* i) {
    auto& w = new_world();
    auto j  = core::zext(w, index(i));
    for (u64 b = 0; level.size() > 1; ++b) {
        auto cond = bit(j, b);
        // An index beyond the array is undefined, so a missing partner is the leaf itself.
        level = DefVec((level.size() + 1) / 2, [&](size_t k) {
            auto x = level[2 * k];
            return 2 * k + 1 < level.size() ? w.select(cond, level[2 * k + 1], x) : x;
        });
    }
    return level[0];
}

const Def* Legalize::extract(const Def* type, const Def* t, const Def* i) {
    auto arr = type->isa_imm<Arr>();
    auto n   = arr ? Lit::isa<u64>(arr->arity()) : std::nullopt;
    auto cs  = target_.chunks(type);
    if (auto l = Lit::isa<u64>(i); l && cs) return lane(t, *n, *cs, *l);
    if (!Lit::isa(i) && n && *n > 2 && (Idx::isa(arr->elem()) || math::isa_f(arr->elem())))
        return select_tree(DefVec(*n, [&](size_t k) { return cs ? lane(t, *n, *cs, k) : t->proj(*n, k); }), i);
    return new_world().extract(t, rewrite(i));
}

const Def* Legalize::extract(Defs types, const Def* t, Defs is) {
    if (is.empty()) return t;
    auto n = Lit::isa<u64>(types.front()->arity());
    if (is.size() == 1 || Lit::isa(is.front()) || !n)
        return extract(types.subspan(1), extract(types.front(), t, is.front()), is.subspan(1));
    // A dynamic axis before others selects among their results, so no aggregate needs a register.
    auto& o = old_world();
    return select_tree(DefVec(*n,
                              [&](size_t k) {
                                  auto e = extract(types.front(), t, o.lit_idx(*n, k));
                                  return extract(types.subspan(1), e, is.subspan(1));
                              }),
                       is.front());
}

const Def* Legalize::rewrite_imm_Extract(const Extract* ex) {
    auto& w = new_world();
    // A fused index addresses the old shape, whose axes a split no longer lines up with, so it peels one at a time.
    if (auto idx = ex->index(); !Idx::isa(idx->type()))
        if (auto r = Lit::isa<u64>(idx->type()->arity()); r && *r > 1) {
            auto types = DefVec{ex->tuple()->type()};
            for (u64 k = 1; k != *r && types.back(); ++k)
                types.emplace_back(types.back()->isa_imm<Arr>() ? types.back()->as<Arr>()->elem() : nullptr);
            if (types.back() && types.back()->isa_imm<Arr>())
                return extract(types, rewrite(ex->tuple()), idx->projs(*r));
        }

    if (auto arr = ex->tuple()->type()->isa<Arr>(); arr && arr->elem() == old_world().type_bool())
        if (auto p = rewrite(ex->tuple()); pchunks(p->type())) {
            if (auto i = Lit::isa<u64>(ex->index())) return bool_lane(p, *i);
            auto i = core::zext(w, index(ex->index()));
            return w.call(core::conv::u, core::Mode::none, w.lit_nat(2),
                          w.call(core::shr::l, Defs{bits(p, w.lit_nat(1_n << 64)), i}));
        }
    // A choice between functions stays one between their Lams, unless an address is among them.
    // `compile.dispatch_normalize` gives each inner choice of a tree that is a callee a block of its own.
    if (auto sw = Switch(ex); sw && Pi::isa_cn(ex->type())) {
        auto ops     = DefVec(sw.num_targets(), [&](size_t i) { return rewrite(sw.target(i)); });
        auto is_addr = [&](const Def* op) { return op->type() == w.type_i64(); };
        if (std::ranges::any_of(ops, is_addr))
            for (auto& op : ops)
                op = coerce(w.type_i64(), op);
        return ops.size() > 2 ? select_tree(ops, ex->index()) : w.extract(w.tuple(ops), rewrite(ex->index()));
    }
    // A select of `Nat`s is a value, so its literals become `I64`.
    if (auto tuple = ex->tuple()->isa<Tuple>(); tuple && ex->type()->isa<Nat>() && !Lit::isa(ex->index())) {
        auto ops = DefVec(tuple->ops(), [this](const Def* op) { return val(op); });
        return w.extract(w.tuple(ops), rewrite(ex->index()));
    }

    auto type = ex->tuple()->type();
    auto arr  = type->isa_imm<Arr>();
    auto n    = arr ? Lit::isa<u64>(arr->arity()) : std::nullopt;
    if (Lit::isa(ex->index()) ? target_.chunks(type).has_value()
                              : n && *n > 2 && (Idx::isa(arr->elem()) || math::isa_f(arr->elem())))
        return extract(type, rewrite(ex->tuple()), ex->index());

    // A dynamic index into aggregates selects each of their components, so no aggregate needs a register.
    auto res = ex->type();
    if (auto k = Lit::isa<u64>(type->arity()), m = Lit::isa<u64>(res->arity());
        k && m && *m > 1 && !Lit::isa(ex->index()) && (res->isa<Sigma>() || res->isa_imm<Arr>()) && !target_.chunks(res)
        && !target_.is_vec(res)) {
        auto& o = old_world();
        return rewrite(o.tuple(DefVec(*m, [&](size_t c) {
            auto comps = DefVec(*k, [&](size_t j) { return ex->tuple()->proj(*k, j)->proj(*m, c); });
            return o.extract(o.tuple(comps), ex->index());
        })));
    }
    return RWPhase::rewrite_imm_Extract(ex);
}

const Def* Legalize::rewrite_imm_Arr(const Arr* arr) {
    auto cs = target_.chunks(arr);
    if (!cs) return RWPhase::rewrite_imm_Arr(arr);
    auto& w   = new_world();
    auto body = rewrite(arr->elem());
    return w.sigma(DefVec(cs->size(), [&](size_t c) { return w.arr((*cs)[c], body); }));
}

const Def* Legalize::rewrite_imm_Pi(const Pi* pi) { return Pi::isa_cn(pi) ? new_world().type_i64() : fun_type(pi, pi); }

const Def* Legalize::rewrite_mut_Pi(Pi* pi) {
    auto new_pi = new_world().mut_pi(rewrite(pi->type()), pi->is_implicit());
    map(pi, new_pi);
    auto _ = enter(pi);
    new_pi->set_dom(rewrite(pi->dom()));
    new_pi->set_codom(codom(pi));
    return seal(pi, new_pi);
}

const Pi* Legalize::fun_type(const Pi* pi, const Def* at, bool is_ret) {
    auto& w    = new_world();
    auto codom = this->codom(pi);
    // A domain of lanes is a list of parameters, each one value.
    if (auto arr = pi->dom()->isa_imm<Arr>(); arr && target_.chunks(arr))
        return w.pi(w.arr(rewrite(arr->arity()), rewrite(arr->elem())), codom, pi->is_implicit());
    auto dom = rewrite(pi->dom());
    auto ret = is_ret || !Pi::isa_cn(pi) ? nullptr : pi->ret_pi();
    if (!ret) return w.pi(dom, codom, pi->is_implicit());
    if (dom->isa_mut())
        at->blame("{} backend: a type in the domain of `{}` depends on an argument", target_.name(), at).bail();
    auto n      = pi->num_doms();
    auto doms   = DefVec(n, [&](size_t i) { return dom->proj(n, i); });
    doms.back() = fun_type(ret, at, true);
    return w.pi(w.sigma(doms), codom, pi->is_implicit());
}

const Def* Legalize::address(const Def* f) {
    auto& w = new_world();
    if (auto sw = Switch(f))
        return w.extract(w.tuple(DefVec(sw.num_targets(), [&](size_t i) { return address(sw.target(i)); })),
                         sw.index());
    // `compile.eta_conv` wrapped each occurrence of `g`, but one wrapper has the address for all of them.
    auto g = Lam::eta_reduce(f);
    if (auto res = fe::lookup(addrs_, g ? g : f)) return res;

    if (Pi::isa_returning(f->type())) return addrs_[g ? g : f] = w.call<code>(f);
    check_mem(f->type()->as<Pi>(), f);
    return addrs_[g ? g : f] = cont_to(f);
}

void Legalize::check_mem(const Pi* pi, const Def* at) const {
    if (first_value(pi->doms()) != 1)
        at->blame("{} backend: the continuation `{}` is a value but does not take a `mem.M` first", target_.name(), at)
            .bail();
}

const Def* Legalize::indirect(const App* app, const Def* addr, const Def* arg) {
    auto type = fun_type(app->callee_type(), app);
    arg       = coerce(type->dom(), arg);
    if (Pi::isa_returning(type)) return new_world().app(new_world().call<view>(type, addr), arg);
    check_mem(type, app);
    return throw_to(addr, arg->projs(type->num_doms()));
}

const Def* Legalize::rewrite_imm_Pack(const Pack* pack) {
    auto cs = target_.chunks(pack->type());
    if (!cs) return RWPhase::rewrite_imm_Pack(pack);
    auto& w   = new_world();
    auto body = rewrite(pack->elem());
    return w.tuple(DefVec(cs->size(), [&](size_t c) { return w.pack((*cs)[c], body); }));
}

const Def* Legalize::rewrite_imm_Tuple(const Tuple* tuple) {
    auto cs = target_.chunks(tuple->type());
    if (!cs) return RWPhase::rewrite_imm_Tuple(tuple);
    auto& w = new_world();
    return group(w, DefVec(tuple->ops(), [this](const Def* op) { return rewrite(op); }), *cs, w.lit_ff());
}

const Def* Legalize::rewrite_imm_Insert(const Insert* ins) {
    auto& w    = new_world();
    auto vec   = rewrite(ins->tuple());
    auto type  = ins->tuple()->type();
    auto split = target_.chunks(type);
    if (pchunks(vec->type()) && type->as<Arr>()->elem() == old_world().type_bool()) vec = w.tuple(bools(vec));
    // Isel builds a vector from its lanes but has no insert.
    // Nor into an array of scalars below the scalarize threshold at a dynamic index, whose lanes select.
    auto arr = type->isa_imm<Arr>();
    auto n   = Lit::isa<u64>(type->arity());
    if (!split && !(target_.is_vec(type) && num_lanes(type) > 1)
        && (!arr || !n || *n >= old_world().flags().scalarize_threshold || Lit::isa(ins->index())
            || !(Idx::isa(arr->elem()) || math::isa_f(arr->elem()))))
        return w.insert(vec, rewrite(ins->index()), rewrite(ins->value()));
    auto cs    = split.value_or(fe::Vector<u64>{*n});
    auto x     = rewrite(ins->value());
    auto l     = Lit::isa<u64>(ins->index());
    auto i     = l ? nullptr : core::zext(w, index(ins->index()));
    auto lanes = DefVec(*n, [&](size_t j) {
        auto lj = lane(vec, *n, cs, j);
        if (l) return j == *l ? x : lj;
        return w.select(w.call(core::icmp::e, Defs{i, w.lit_i64(j)}), x, lj);
    });
    return group(w, lanes, cs, vec);
}

const Def* Legalize::desat(const Def* blame, core::sat id, bool sign, const Def* x, const Def* y) {
    auto& w   = old_world();
    auto type = x->type();
    auto n    = type->isa<Arr>() ? std::optional<u64>(num_lanes(type)) : std::nullopt;
    auto lt   = mach::lane(type);
    auto s    = Idx::isa(lt);
    auto bw   = Idx::size2bitwidth(Lit::as(s));
    if (!isa_ilane(lt))
        blame->blame("native backend: saturating `{}` needs lanes of 8, 16, 32, or 64 bits", blame).bail();

    auto lit = [&](u64 v) -> const Def* { return n ? w.pack(*n, w.lit(lt, v)) : w.lit(lt, v); };
    auto zip = [&](const Def* f, const Def* a, const Def* b) -> const Def* {
        return n ? w.call<vec::pzip>(f, w.pack(*n, w.lit_tt()), w.tuple({a, b})) : w.app(f, w.tuple({a, b}));
    };
    auto moded = [&](auto op) { return w.app(w.app(w.annex(op), w.lit_nat_0()), s); };
    auto op    = [&](auto id, const Def* a, const Def* b) -> const Def* {
        if constexpr (std::is_same_v<decltype(id), core::wrap> || std::is_same_v<decltype(id), core::bit2>)
            return zip(moded(id), a, b);
        else
            return zip(w.app(w.annex(id), s), a, b);
    };
    auto umax = bw == 64 ? ~u64(0) : (u64(1) << bw) - 1;
    auto smax = umax >> 1;
    auto sel  = [&](const Def* c, const Def* t, const Def* f) -> const Def* {
        return n ? w.call<vec::select>(Defs{c, f, t}) : w.select(c, t, f);
    };
    auto lanes = [&] {
        return w.tuple(
            DefVec(*n, [&](size_t j) { return w.call(id, w.lit_bool(sign), Defs{x->proj(*n, j), y->proj(*n, j)}); }));
    };
    // `r ^ ((r ^ sat) & m)` with `m` all ones where `x op y` overflows signed, which `ovf` has in its sign bit.
    auto ssat = [&](const Def* r, const Def* ovf) -> const Def* {
        auto sat = op(core::bit2::xor_, op(core::shr::a, x, lit(bw - 1)), lit(smax));
        auto m   = op(core::shr::a, ovf, lit(bw - 1));
        return op(core::bit2::xor_, r, op(core::bit2::and_, op(core::bit2::xor_, r, sat), m));
    };

    switch (id) {
        case core::sat::add: {
            auto r = op(core::wrap::add, x, y);
            if (sign) return ssat(r, op(core::bit2::and_, op(core::bit2::xor_, x, r), op(core::bit2::xor_, y, r)));
            if (n) return op(core::wrap::add, x, op(core::extrema::umin, y, op(core::bit2::xor_, x, lit(umax))));
            return sel(w.call(core::icmp::ul, Defs{r, x}), lit(umax), r);
        }
        case core::sat::sub: {
            auto r = op(core::wrap::sub, x, y);
            if (sign) return ssat(r, op(core::bit2::and_, op(core::bit2::xor_, x, y), op(core::bit2::xor_, x, r)));
            if (n) return op(core::wrap::sub, op(core::extrema::umax, x, y), y);
            return sel(w.call(core::icmp::ul, Defs{x, y}), lit(0), r);
        }
        case core::sat::mul: {
            if (n) return lanes();
            if (bw == 64) blame->blame("native backend: no saturating `{}` on `{}`", blame, type).bail();
            auto D    = w.lit_nat(Idx::bitwidth2size(2 * bw));
            auto conv = sign ? core::conv::s : core::conv::u;
            auto ext  = [&](const Def* v) { return w.call(conv, core::Mode::none, D, v); };
            auto r    = w.call(core::wrap::mul, core::Mode::none, Defs{ext(x), ext(y)});
            auto t    = r->type();
            auto lo   = sign ? w.lit(t, Idx::bitwidth2size(2 * bw) - (smax + 1)) : nullptr;
            auto hi   = w.lit(t, sign ? smax : umax);
            auto cmp  = sign ? core::icmp::sg : core::icmp::ug;
            r         = w.select(w.call(cmp, Defs{r, hi}), hi, r);
            if (sign) r = w.select(w.call(core::icmp::sl, Defs{r, lo}), lo, r);
            return w.call(core::conv::u, core::Mode::nuw, s, r);
        }
        case core::sat::shl: {
            if (n) return lanes();
            auto r    = op(core::wrap::shl, x, y);
            auto back = op(sign ? core::shr::a : core::shr::l, r, y);
            auto sat  = sign ? op(core::bit2::xor_, op(core::shr::a, x, lit(bw - 1)), lit(smax)) : lit(umax);
            return sel(w.call(core::icmp::ne, Defs{back, x}), sat, r);
        }
    }
    std::unreachable();
}

bool Legalize::has_vop(Axm::IsA<vec::pzip, App> zip) const {
    auto type = zip->type();
    if (!target_.is_vec(type) && !target_.chunks(type)) return false;
    auto f = vec::fn(zip)->isa<App>();
    return f && f->axm() && !Axm::isa<core::conv, 1>(f) && target_.has_vop(f->axm()->flags(), lane_bits(type));
}

const Def* Legalize::widen(Axm::IsA<vec::pzip, App> zip) {
    auto conv = Axm::isa<core::conv, 1>(vec::fn(zip));
    auto src = zip->arg()->type(), dst = zip->type();
    if (!conv || !is_ilanes(src) || !is_ilanes(dst) || lane_bits(src) >= lane_bits(dst)) return nullptr;
    auto from = target_.chunks(src), to = target_.chunks(dst);
    if ((!from && !target_.is_vec(src)) || (!to && !target_.is_vec(dst))) return nullptr;

    auto v   = rewrite(zip->arg());
    auto d   = Idx::isa(rewrite(mach::lane(dst)));
    auto res = DefVec();
    for (size_t c = 0, num = from ? from->size() : 1; c != num; ++c)
        if (auto x = v->proj(num, c); !is_ilanes(x->type()) || !widen(x, conv.id() == core::conv::s, d, res))
            return nullptr;
    auto same = [](const Def* x, u64 k) { return num_lanes(x->type()) == k; };
    if (to && !std::ranges::equal(res, *to, same)) return nullptr;
    return new_world().tuple(res);
}

bool Legalize::widen(const Def* v, bool sign, const Def* d, DefVec& res) {
    auto& w   = new_world();
    auto n    = u64(num_lanes(v->type()));
    auto bits = lane_bits(v->type());
    auto to   = Idx::size2bitwidth(Lit::as(d));
    auto conv = sign ? core::conv::s : core::conv::u;
    if (target_.is_vec(w.arr(n, w.type_idx(d)))) {
        if (!target_.has_vop(Annex::flags(conv), to)) return false;
        auto s = Idx::isa(mach::lane(v->type()));
        auto f = w.app(w.app(w.app(w.annex(conv), w.lit_nat_0()), s), d);
        res.emplace_back(w.call<vec::pzip>(f, w.pack(n, w.lit_tt()), v));
        return true;
    }

    auto half = w.lit_nat(Idx::bitwidth2size(2 * bits));
    auto lo = sign ? vwiden::sl : vwiden::ul, hi = sign ? vwiden::sh : vwiden::uh;
    if (!target_.is_vec(w.arr(n / 2, w.type_idx(half))) || !target_.has_vop(Annex::flags(lo), 2 * bits)) return false;
    for (auto id : {lo, hi}) {
        auto x = w.call(id, Defs{w.lit_nat(n / 2), half}, v);
        if (2 * bits == to)
            res.emplace_back(x);
        else if (!widen(x, sign, d, res))
            return false;
    }
    return true;
}

const Def* Legalize::uniform_shift(Axm::IsA<vec::pzip, App> zip) {
    auto& w = new_world();
    auto f  = vec::fn(zip);
    auto n  = Lit::isa<u64>(zip->type()->arity());
    if (!n || !is_ilanes(zip->type()) || vec::num_vecs(zip) != 2) return nullptr;
    auto pack = zip->arg()->proj(2, 1)->isa<Pack>();
    if (!pack) return nullptr;
    auto shl = Axm::isa<core::wrap, 1>(f);
    auto shr = Axm::isa<core::shr, 1>(f);
    // The normalizer turns a shift by a literal into a product with a power of two.
    auto mul  = shl && shl.id() == core::wrap::mul;
    auto pow2 = Lit::isa(pack->body());
    if (mul ? !pow2 || !fe::has_single_bit(*pow2) : !shr && !(shl && shl.id() == core::wrap::shl)) return nullptr;
    auto x     = rewrite(zip->arg()->proj(2, 0));
    auto b     = rewrite(pack->body());
    auto c     = mul ? w.lit(b->type(), std::countr_zero(u64(*pow2))) : b;
    auto shift = [&](const Def* v) -> const Def* {
        if (!v->type()->isa<Arr>()) return w.app(rewrite(f), w.tuple({v, b}));
        if (shl) return w.call<vshl>(Defs{v, c});
        return shr.id() == core::shr::a ? w.call<vsar>(Defs{v, c}) : w.call<vshr>(Defs{v, c});
    };
    auto cs = target_.chunks(zip->type());
    if (!cs && !target_.is_vec(zip->type())) return nullptr;
    auto op = shl ? Annex::base<vshl>() : shr.id() == core::shr::a ? Annex::base<vsar>() : Annex::base<vshr>();
    if (!target_.has_vop(op, lane_bits(zip->type()))) return nullptr;
    auto num = cs ? cs->size() : 1;
    return w.tuple(DefVec(num, [&](size_t k) { return shift(x->proj(num, k)); }));
}

bool Legalize::lanes_only(const App* load) {
    if (!is_ilanes(load->type()->proj(2, 1))) return false;
    if (!uses_) uses_ = UseMap(old_world());
    auto lane = [](Use u) { return u->isa<Extract>() && u.index() == 0 && Lit::isa(u->op(1)); };
    for (auto u : uses_->uses(load))
        if (auto ex = u->isa<Extract>(); ex && Lit::isa(ex->index()) == 1)
            return std::ranges::all_of(uses_->uses(ex), lane);
    return true;
}

const Def* Legalize::rewrite_imm_App(const App* app) {
    auto& w = new_world();
    if (Axm::isa<core::Ptr>(app)) return w.type_i64();
    if (auto lam = app->callee()->isa_mut<Lam>(); lam && lam->is_set() && !lookup(lam))
        first_arg_.try_emplace(lam, rewrite(app->arg()));

    // A `Nat` that a type computes stays a `Nat`, which no C function takes.
    if (auto decl = app->callee()->isa_mut<Lam>(); decl && !decl->is_set())
        for (auto arg : app->args())
            if (auto a = rewrite(arg); a->type()->isa<Nat>() && !Lit::isa(a))
                arg->blame("native backend: argument `{}` of `{}` is no value", arg, decl).bail();

    if (auto lea = Axm::isa<mem::lea>(app)) {
        auto [p, i]    = lea->args<2>();
        auto pointee   = mem::pointee(p);
        auto l         = Lit::isa<u64>(i);
        const Def* off = nullptr;
        if (!pointee->isa<Arr>()) {
            if (!l) i->blame("index `{}` into `{}` must be a literal", i, pointee).bail();
            off = w.lit_i64(field_offset(pointee, *l));
        } else if (auto size = trait(core::trait::size, mem::pointee(lea)); l) {
            off = w.lit_i64(*l * size);
        } else {
            off = core::zext(w, index(i));
            if (size != 1) off = core::op(core::wrap::mul, off, w.lit_i64(size));
        }
        // A lea stays in bounds, so the product could be `nsuw` and the sum `nuw`.
        return w.call(core::wrap::add, core::Mode::none, Defs{rewrite(p), off});
    }

    if (auto load = Axm::isa<mem::load>(app)) {
        auto T = load->decurry()->decurry()->arg(2, 0);
        check_addr_space(app, core::op_addr_space(load));
        auto mem = rewrite(core::op_mem(load));
        auto val = load_leaves(mem, rewrite(load->arg()), rewrite(T), lanes_only(load) ? nullptr : &target_);
        return w.tuple({mem, val});
    }

    if (auto store = Axm::isa<mem::store>(app)) {
        auto [p, x] = store->args<2>();
        check_addr_space(app, core::op_addr_space(store));
        return store_leaves(target_, rewrite(core::op_mem(store)), rewrite(p), coerce(rewrite(x->type()), rewrite(x)));
    }

    if (auto sel = Axm::isa<vec::select>(app))
        if (auto res = select(sel)) return res;

    if (auto b = Axm::isa<vec::bits>(app))
        if (auto v = rewrite(b->arg()); Lit::isa(v->type()->arity()))
            return bits(v, rewrite(b->decurry()->decurry()->arg()));

    if (auto un = Axm::isa<vec::unbits>(app))
        if (auto n = Lit::isa<u64>(un->decurry()->decurry()->arg())) {
            auto x = rewrite(un->arg());
            return w.tuple(DefVec(*n, [&](size_t j) { return bit(x, j); }));
        }

    // An `or` or `and` of lanes of a predicate tests its bits, as `vec.scan` unrolls into.
    if (auto b2 = Axm::isa<core::bit2>(app);
        b2 && (b2.id() == core::bit2::or_ || b2.id() == core::bit2::and_) && app->type() == old_world().type_bool()) {
        const Def* tuple = nullptr;
        auto mask        = u64(0);
        if (join_lanes(b2.id(), app, tuple, mask) && std::popcount(mask) > 1)
            if (auto p = rewrite(tuple); pchunks(p->type())) {
                auto n    = total(*pchunks(p->type()));
                auto bs   = bits(p, w.lit_nat(1_n << 64));
                auto all  = n >= 64 ? ~u64(0) : (u64(1) << n) - 1;
                auto some = mask == all ? bs : w.call(core::bit2::and_, 0_n, Defs{bs, w.lit_i64(mask)});
                if (b2.id() == core::bit2::or_) return w.call(core::icmp::ne, Defs{some, w.lit_i64(0)});
                return w.call(core::icmp::e, Defs{some, w.lit_i64(mask)});
            }
    }

    // No backend has a scalar minimum or maximum of integers.
    if (auto ex = Axm::isa<core::extrema>(app); ex && Idx::isa(app->type())) {
        auto [x, y] = ex->args<2>([this](const Def* d) { return rewrite(d); });
        auto less = ex.id() == core::extrema::smin || ex.id() == core::extrema::smax ? core::icmp::sl : core::icmp::ul;
        auto min  = ex.id() == core::extrema::smin || ex.id() == core::extrema::umin;
        auto lt   = w.call(less, Defs{x, y});
        return min ? w.select(lt, x, y) : w.select(lt, y, x);
    }

    // Nor an absolute value.
    if (auto abs = Axm::isa<core::abs>(app); abs && Idx::isa(app->type())) {
        auto x = rewrite(abs->arg());
        auto t = x->type();
        return w.select(w.call(core::icmp::sl, Defs{x, w.lit(t, 0)}), core::op(core::wrap::sub, w.lit(t, 0), x), x);
    }

    // Nor a finiteness test: `|x| < ∞` is false on ±∞ and on NaN.
    if (auto fin = Axm::isa<math::is_finite>(app)) {
        auto x      = rewrite(fin->arg());
        auto [p, e] = Axm::as<math::F>(x->type())->args<2>([](const Def* d) { return Lit::as(d); });
        auto inf    = w.lit(x->type(), ((u64(1) << e) - 1) << p);
        auto abs    = w.call<math::abs>(math::Mode::none, x);
        return w.call(math::cmp::l, math::Mode::none, Defs{abs, inf});
    }

    if (auto sat = Axm::isa<core::sat>(app)) {
        auto [x, y] = sat->args<2>();
        auto sign   = Lit::expect<bool>(sat->decurry()->decurry()->arg(), "a `core.sat` signedness");
        return rewrite(desat(app, sat.id(), sign, x, y));
    }

    if (auto zip = Axm::isa<vec::pmzip>(app)) {
        if (auto res = vec::unroll(vec::PMZip(zip))) return rewrite(res);
        app->blame("native backend: cannot tell which lanes of `{}` run", app).bail();
    }

    if (auto g = Axm::isa<mach::gather>(app)) {
        auto [mem, base, index, pred] = g->args<4>();
        auto s_k                      = g->decurry()->decurry()->decurry();
        auto s = rewrite(s_k->decurry()->arg()), k = rewrite(s_k->arg());
        auto vec = app->type()->proj(2, 1);
        auto b   = rewrite(base);
        return access(vec, mem, pred, [&](auto, auto mem, auto p, u64, auto part) {
            return w.call<mach::gather>(s, k, Defs{mem, b, part(index), p});
        });
    }

    if (auto sc = Axm::isa<mach::scatter>(app)) {
        auto [mem, base, index, pred, x] = sc->args<5>();
        auto k                           = rewrite(sc->decurry()->decurry()->decurry()->arg());
        auto b                           = rewrite(base);
        return access(x->type(), mem, pred, [&](auto, auto mem, auto p, u64, auto part) {
            return w.call<mach::scatter>(k, Defs{mem, b, part(index), p, part(x)});
        });
    }

    if (auto load = Axm::isa<mach::mload>(app)) {
        auto [mem, p, pred] = load->args<3>();
        auto vec            = app->type()->proj(2, 1);
        auto np             = rewrite(p);
        return access(vec, mem, pred, [&](auto T, auto mem, auto p, u64 first, auto) {
            return w.call<mach::mload>(T, Defs{mem, at(np, first * lane_bits(vec) / 8), p});
        });
    }

    if (auto store = Axm::isa<mach::mstore>(app)) {
        auto [mem, p, pred, x] = store->args<4>();
        auto vec               = x->type();
        auto np                = rewrite(p);
        return access(vec, mem, pred, [&](auto, auto mem, auto p, u64 first, auto part) {
            return w.call<mach::mstore>(Defs{mem, at(np, first * lane_bits(vec) / 8), p, part(x)});
        });
    }

    if (auto v = Axm::isa<mach::view>(app))
        if (auto cs = target_.chunks(app->type())) {
            auto T = rewrite(app->type()), x = rewrite(v->arg());
            return w.tuple(DefVec(cs->size(), [&](size_t c) {
                return w.call<view>(T->proj(cs->size(), c), x->proj(cs->size(), c)); //
            }));
        }

    // No rule reads a mask yet, so zips that differ only in their masks become one.
    if (auto zip = Axm::isa<vec::pzip>(app)) {
        if (auto p = predicate(zip)) return p;
        if (auto sat = Axm::isa<core::sat, 1>(vec::fn(zip))) {
            auto sign = Lit::expect<bool>(sat->as<App>()->decurry()->arg(), "a `core.sat` signedness");
            if (auto lb = isa_ilane(mach::lane(app->type())); lb && !target_.has_vop(Annex::flags(sat.id()), *lb)) {
                auto [x, y] = zip->args<2>();
                return rewrite(desat(app, sat.id(), sign, x, y));
            }
        }
        if (auto res = uniform_shift(zip)) return res;
        if (auto res = widen(zip)) return res;
        if (auto n = Lit::isa<u64>(app->type()->arity()); n && !has_vop(zip)) return rewrite(vec::unroll(zip, *n));
        auto ni   = vec::num_vecs(zip);
        auto f    = rewrite(vec::fn(zip));
        auto vecs = rewrite(zip->arg());
        if (auto cs = target_.chunks(app->type())) {
            return w.tuple(DefVec(cs->size(), [&](size_t c) {
                auto args = w.tuple(DefVec(ni, [&](size_t i) { return vecs->proj(ni, i)->proj(cs->size(), c); }));
                auto k    = (*cs)[c];
                return k != 1 ? w.call<vec::pzip>(f, w.pack(k, w.lit_tt()), args) : w.app(f, args);
            }));
        }
        return w.call<vec::pzip>(f, w.pack(rewrite(app->type()->arity()), w.lit_tt()), vecs);
    }

    // A view of an array changes only the pointee.
    if (auto assume = Axm::isa<mem::assume>(app)) return rewrite(assume->arg(2, 0));

    if (auto mslot = Axm::isa<mem::mslot>(app)) {
        auto [msz, k]  = mslot->args<2>();
        auto [m, size] = msz->projs<2>();
        check_addr_space(app, mslot->decurry()->arg(2, 1));
        auto n = Lit::isa(size);
        if (!n) app->blame("native backend: `mem.mslot` needs a literal size").bail();
        return w.app(rewrite(k), w.call<slot>(w.lit_nat(*n), rewrite(m)));
    }

    if (auto nat = Axm::isa<core::nat>(app); nat && is_value(nat->arg())) {
        auto [a, b] = nat->args<2>([this](const Def* def) { return val(def); });
        // `Nat` divides by zero into `0` and its remainder into `a`, which a backend whose division yields that folds.
        auto div = [&](core::divnz op, const Def* by0) -> const Def* {
            if (auto lb = Lit::isa(b)) return *lb == 0 ? by0 : divide(op, a, b);
            return w.select(w.call(core::icmp::e, Defs{b, w.lit_i64(0)}), by0, divide(op, a, b));
        };
        switch (nat.id()) {
            case core::nat::add: return core::op(core::wrap::add, a, b);
            case core::nat::mul: return core::op(core::wrap::mul, a, b);
            case core::nat::sub: {
                auto diff = core::op(core::wrap::sub, a, b);
                return w.select(w.call(core::icmp::ul, Defs{a, b}), w.lit_i64(0), diff);
            }
            case core::nat::div: return div(core::divnz::udiv, w.lit_i64(0));
            case core::nat::rem: return div(core::divnz::urem, a);
        }
    }

    if (auto ncmp = Axm::isa<core::ncmp>(app); ncmp && is_value(ncmp->arg())) {
        auto [a, b] = ncmp->args<2>([this](const Def* def) { return val(def); });
        return w.call(unsigned_cmp(ncmp.id()), Defs{a, b});
    }

    if (auto idx = Axm::isa<core::idx>(app); idx && is_value(idx->arg()))
        return w.call(core::conv::u, core::Mode::none, rewrite(Idx::isa(idx->type())), val(idx->arg()));

    if (auto i2n = Axm::isa<core::idx2nat>(app)) return core::zext(w, rewrite(i2n->arg()));

    if (auto mr = Axm::isa<core::mulrem>(app)) return mulrem(mr);

    if (auto div = Axm::isa<core::divnz>(app); div && Idx::isa(app->type())) {
        auto [a, b] = div->args<2>([this](const Def* x) { return rewrite(x); });
        return divide(div.id(), a, b);
    }

    if (auto div = Axm::isa<core::div>(app)) {
        auto m      = div->decurry()->arg();
        auto [a, b] = div->args<2>([this](const Def* x) { return rewrite(x); });
        auto id     = core::nontrapping(div.id());
        // Without a trap, a division needs no place in the memory order.
        if (!target_.traps_div()) return w.tuple({rewrite(m), divide(id, a, b)});
        if (auto bits = scalar_bits(a->type()); narrow(bits)) {
            auto sign    = is_signed(id);
            auto ab32    = w.tuple({resize(sign, a, 32), resize(sign, b, 32)});
            auto [mm, q] = w.call(div.id(), rewrite(m), ab32)->projs<2>();
            return w.tuple({mm, resize(false, q, bits, narrowed(sign))});
        }
    }

    if (auto cv = Axm::isa<math::conv>(app); cv && cv.id() != math::conv::f2f) {
        auto x = rewrite(cv->arg());
        if (cv.id() == math::conv::s2f || cv.id() == math::conv::u2f) {
            // A narrow integer below 2^31 converts alike as signed.
            if (auto bits = scalar_bits(x->type()); narrow(bits))
                return w.call(math::conv::s2f, rewrite(cv->decurry()->arg()),
                              resize(cv.id() == math::conv::s2f, x, 32));
        } else if (auto bits = scalar_bits(rewrite(app->type())); narrow(bits)) {
            return resize(false, w.call(math::conv::f2s, w.lit_nat(Idx::bitwidth2size(32)), x), bits);
        }
    }

    if (auto cast = Axm::isa<core::bitcast>(app)) {
        auto type = rewrite(cast->type());
        auto x    = val(cast->arg());
        if (Pi::isa_cn(x->type())) x = coerce(w.type_i64(), x);
        if (x->type() == type) return x;
        if (auto res = bitcast(type, x)) return res;
        return w.call<core::bitcast>(type, x);
    }

    // A union of scalars is the widest of them as an integer, which a bitcast into it widens and out of it narrows.
    if (auto u = Axm::isa<core::Union>(app))
        if (auto n = Lit::isa(u->arg()->arity())) {
            auto bits = u64(8);
            for (auto t : u->arg()->projs(*n)) {
                auto b = scalar_bits(rewrite(t));
                if (b == 0 || b > 64) return RWPhase::rewrite_imm_App(app);
                bits = std::max(bits, reg_width_bits(b));
            }
            return w.type_int(bits);
        }

    // A continuation that is a value takes the results of a call by way of a block that jumps to it.
    if (Pi::isa_returning(app->callee_type())) {
        auto args = app->args(app->num_args());
        if (auto& k = args.back(); !k->isa<Lam>() && rewrite(k)->type() == w.type_i64()) {
            auto& w  = old_world();
            auto pi  = k->type()->as<Pi>();
            auto lam = w.mut_lam(pi)->set(k->dbg());
            // Control never gets to `⊥`, so the results need no registers.
            auto jump = k->isa<Bot>() ? core::with_mem(w.app<false>(k, w.bot(pi->dom()))->as<App>(), core::mem_var(lam))
                                      : w.app<false>(k, lam->var());
            k         = lam->set(false, jump);
            return rewrite(w.app<false>(app->callee(), args));
        }
    }

    if (Pi::isa_cn(app->callee_type()) && !app->callee()->isa<Lam>()) {
        auto arg = rewrite(app->arg());
        if (auto callee = rewrite(app->callee()); !callee->type()->isa<Pi>()) return indirect(app, callee, arg);
    }

    return RWPhase::rewrite_imm_App(app);
}

} // namespace mim::plug::mach
