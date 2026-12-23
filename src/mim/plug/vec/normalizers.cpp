#include <fe/bitset.h>

#include <mim/tuple.h>
#include <mim/world.h>

#include <mim/plug/core/core.h>

#include "mim/plug/vec/vec.h"

namespace mim::plug::vec {

namespace {

/// The elements of the `n`-vector @p vec, if they are known.
std::optional<DefVec> elems(const Def* n, const Def* vec) {
    auto l = Lit::isa(n);
    if (l == 0) return DefVec();
    if (l == 1) return DefVec{vec}; // `«1; E»` ≡ `E`, even if `E` is itself an aggregate
    if (auto tuple = vec->isa<Tuple>()) return DefVec(tuple->ops().begin(), tuple->ops().end());
    if (auto seq = vec->isa<Seq>(); seq && !seq->shape().is_fused())
        if (auto a = Lit::isa(seq->arity())) return seq->projs(*a);
    // A reduction over a short vector, like a parameter that Scalarize keeps whole, unrolls into its projections.
    if (l && *l < vec->world().flags().scalarize_threshold) return vec->projs(*l);
    return {};
}

} // namespace

template<fold id>
const Def* normalize_fold(const Def*, const Def* c, const Def* arg) {
    auto& w         = c->world();
    auto [_, n, f]  = App::uncurry_args<3>(c);
    auto [acc, vec] = arg->projs<2>();
    if constexpr (id == fold::r) std::swap(acc, vec);

    auto es = elems(n, vec);
    if (!es) return nullptr;

    if constexpr (id == fold::l)
        for (auto e : *es)
            acc = w.app(f, {acc, e});
    else // fold::r
        for (auto e : *es | std::views::reverse)
            acc = w.app(f, {e, acc});
    return acc;
}

const Def* normalize_zip(const Def* type, const Def* c, const Def* arg) {
    auto& w                 = type->world();
    auto [ni_n, _, f, pred] = App::uncurry_args<4>(c);
    auto [ni, n]            = ni_n->projs<2>([](const Def* def) { return Lit::isa(def); });

    if (auto pack = pred->isa_imm<Pack>(); pack && pack->body() == w.lit_ff()) return w.bot(type);
    if (!ni || !n) return {};
    if (ni >= w.flags().scalarize_threshold || n >= w.flags().scalarize_threshold) return {};

    auto res = fe::Vector<const Def*, 32>(size_t(*n));
    auto tup = fe::Vector<const Def*, 32>(size_t(*ni));

    for (size_t j = 0; j != n; ++j) {
        auto active = pred->proj(*n, j);
        if (active == w.lit_ff()) {
            res[j] = w.bot(type->proj(*n, j));
            continue;
        }
        if (active != w.lit_tt()) return nullptr;
        for (size_t i = 0; i != ni; ++i)
            tup[i] = arg->proj(*ni, i)->proj(*n, j);
        res[j] = w.app(f, tup);
        if (res[j]->is_open()) return nullptr;
    }

    return w.tuple(res);
}

const Def* normalize_Lift(const Def*, const Def* c, const Def* C) {
    if (Axm::isa<core::M>(C)) return C;
    if (C->isa_mut() || !(C->isa<Sigma>() || C->isa<Arr>()) || C->num_projs() != 2) return {};
    auto& w     = C->world();
    auto [m, r] = C->projs<2>();
    if (!Axm::isa<core::M>(m)) return {};
    return w.sigma({m, w.arr(c->as<App>()->arg(), r)});
}

const Def* normalize_pmzip(const Def* type, const Def* c, const Def* arg) {
    auto& w                      = type->world();
    auto [ni_n, _, f, pred, mem] = App::uncurry_args<5>(c);
    auto n                       = ni_n->proj(2, 1);
    if (Axm::isa<Lift>(type)) return {};

    auto pack = pred->isa_imm<Pack>();
    if (Lit::isa(n) == 1 && pred == w.lit_tt()) return w.app(w.app(f, mem), arg);
    if (Lit::isa(n) == 0 || pred == w.lit_ff() || (pack && pack->body() == w.lit_ff()))
        return Axm::isa<core::M>(type) ? mem : w.tuple({mem, w.bot(type->proj(2, 1))});

    // A literal divisor leaves nothing to trap on, as for a scalar core.div.
    if (auto div = Axm::isa<core::div, 2>(f)) {
        auto [a, b] = arg->projs<2>();
        auto pack   = b->isa_imm<Pack>();
        auto is_lit = [](const Def* d) { return Lit::isa(d).has_value(); };
        if ((pack && is_lit(pack->body())) || (b->isa<Tuple>() && std::ranges::all_of(b->ops(), is_lit))) {
            auto s     = f->as<App>()->arg(2, 0);
            auto divnz = w.app(w.annex(core::nontrapping(div.id())), s);
            return w.tuple({mem, w.call<pzip>(divnz, pred, Defs{a, b})});
        }
    }
    return {};
}

namespace {

/// `vec.zip (core.bit2.and 0) (a, b)`, or `vec.zip (core.bit1.neg 0) a` if @p neg.
const Def* lanes(const Def* n, const Def* a, bool neg, const Def* b = nullptr) {
    auto& w  = a->world();
    auto tt  = w.pack(n, w.lit_tt());
    auto bit = neg ? w.call(core::bit1::neg, 0_n) : w.call(core::bit2::and_, 0_n);
    // `¬¬a` is `a`.
    if (auto z = Axm::isa<pzip>(a); neg && z && fn(z) == w.app(bit, w.lit_nat(2))) return z->arg();
    return w.call<pzip>(w.app(bit, w.lit_nat(2)), tt, neg ? a : w.tuple({a, b}));
}

/// Is @p c the predicate @p m or one of the conjuncts that lanes() made it of?
bool implies(const Def* m, const Def* c) {
    if (m == c) return true;
    auto& w = m->world();
    if (auto z = Axm::isa<pzip>(m); z && fn(z) == w.app(w.call(core::bit2::and_, 0_n), w.lit_nat(2))) {
        auto [a, b] = z->arg()->projs<2>();
        return implies(a, c) || implies(b, c);
    }
    return false;
}

/// @p vec with the predicate of its `vec.pzip` narrowed to the lanes where @p c holds.
const Def* narrow(const Def* n, const Def* vec, const Def* c) {
    auto z = Axm::isa<pzip>(vec);
    if (!z) return vec;
    auto& w   = vec->world();
    auto pred = z->decurry()->arg();
    if (implies(pred, c)) return vec;
    auto pack = pred->isa_imm<Pack>();
    auto meet = pack && pack->body() == w.lit_tt() ? c : lanes(n, pred, false, c);
    return w.call<pzip>(fn(z), meet, z->arg());
}

} // namespace

const Def* normalize_select(const Def* type, const Def* c, const Def* arg) {
    auto& w        = type->world();
    auto [m, x, y] = arg->projs<3>();
    if (x == y) return x;
    if (auto pack = m->isa_imm<Pack>()) {
        if (pack->body() == w.lit_tt()) return y;
        if (pack->body() == w.lit_ff()) return x;
    }
    auto nn = c->as<App>()->decurry()->arg();
    // Only the lanes that the select takes from a `vec.pzip` need to be active.
    auto nx = Axm::isa<pzip>(x) ? narrow(nn, x, lanes(nn, m, true)) : x;
    if (auto ny = narrow(nn, y, m); nx != x || ny != y) return w.call<select>(Defs{m, nx, ny});
    auto n = Lit::isa(nn);
    if (!n || *n >= w.flags().scalarize_threshold) return nullptr;
    auto res = DefVec(size_t(*n));
    for (size_t j = 0; j != *n; ++j) {
        auto mj = m->proj(*n, j);
        if (mj != w.lit_tt() && mj != w.lit_ff()) return nullptr;
        res[j] = (mj == w.lit_tt() ? y : x)->proj(*n, j);
    }
    return w.tuple(res);
}

/// Does `Idx s` hold every `n` bits?
static bool holds(nat_t s, nat_t n) { return s == 0 ? n <= 64 : n < 64 && s >= nat_t(1) << n; }
/// Do `n` bits hold every `Idx s`?
static bool fits(nat_t s, nat_t n) { return s == 0 ? n >= 64 : n >= 64 || s <= nat_t(1) << n; }

const Def* normalize_bits(const Def* type, const Def* c, const Def* vec) {
    auto& w     = type->world();
    auto [s, n] = App::uncurry_args<2>(c);
    auto ls     = Lit::isa(s);
    auto ln     = Lit::isa(n);
    if (auto un = Axm::isa<unbits>(vec)) {
        auto x = un->arg();
        if (ls && ln && x->type() == type && fits(*ls, *ln)) return x;
    }
    if (!ls || !ln || *ln > 64) return nullptr;
    u64 res = 0;
    for (size_t i = 0; i != *ln; ++i) {
        auto b = Lit::isa(vec->proj(*ln, i));
        if (!b) return nullptr;
        res |= u64(*b) << i;
    }
    return w.lit(type, *ls == 0 ? res : res % *ls);
}

const Def* normalize_unbits(const Def* type, const Def* c, const Def* x) {
    auto& w = type->world();
    auto n  = Lit::isa(c->as<App>()->decurry()->arg());
    if (auto b = Axm::isa<bits>(x)) {
        auto v = b->arg();
        if (auto s = Lit::isa(b->decurry()->decurry()->arg()); s && n && v->type() == type && holds(*s, *n)) return v;
    }
    auto l = Lit::isa(x);
    if (!l || !n || *n > 64) return nullptr;
    return w.tuple(DefVec(size_t(*n), [&](size_t i) { return w.lit_bool(i < 64 && (*l >> i) & 1); }));
}

template<scan id>
const Def* normalize_scan(const Def*, const Def* c, const Def* vec) {
    auto& w        = c->world();
    auto [_, n, p] = App::uncurry_args<3>(c);
    if (Lit::isa(n) == 1) return w.app(p, vec);

    // All elements of `‹s; x›` are `x`, so besides `p x` only whether `s` is empty matters.
    if (auto pack = vec->isa_imm<Pack>()) {
        auto shape = pack->shape();
        auto r     = shape.rank();
        if (!r) return nullptr;

        auto res = w.app(p, pack->body());
        for (nat_t i = 0; i != *r; ++i) {
            // World::seq folds literal-`0` extents away.
            if (Lit::isa(shape[i])) continue;
            auto cmp = w.call(id == scan::exists ? core::ncmp::ne : core::ncmp::e, Defs{shape[i], w.lit_nat_0()});
            res      = w.call(id == scan::exists ? core::bit2::and_ : core::bit2::or_, 0_n, Defs{cmp, res});
        }
        return res;
    }

    auto es = elems(n, vec);
    if (!es) return nullptr;

    const Def* acc = w.lit_bool(id != scan::exists);
    for (auto e : *es)
        acc = w.call(id == scan::exists ? core::bit2::or_ : core::bit2::and_, 0_n, Defs{acc, w.app(p, e)});
    return acc;
}

const Def* normalize_is_unique(const Def*, const Def* callee, const Def* vec) {
    auto& w = vec->world();
    auto n  = Lit::isa(callee->as<App>()->arg());
    if (n && *n <= 1) return w.lit_tt();

    if (auto tuple = vec->isa<Tuple>(); tuple && n) {
        auto seen = DefSet();
        for (auto op : tuple->ops()) {
            auto [_, ins] = seen.emplace(op);
            if (!ins) return w.lit_ff();
        }
        return tuple->is_closed() ? w.lit_tt() : nullptr;
    }

    if (auto pack = vec->isa_imm<Pack>()) {
        if (Lit::isa(pack->arity())) return w.lit_ff();
    }

    return nullptr;
}

const Def* normalize_cat(const Def*, const Def* callee, const Def* arg) {
    auto [a, b] = arg->projs<2>();
    auto [n, m] = callee->as<App>()->decurry()->args<2>([](auto def) { return Lit::isa(def); });
    if (n && *n == 0) return b;
    if (m && *m == 0) return a;
    return n && m ? Tuple::cat(*n, *m, a, b) : nullptr;
}

const Def* normalize_diff(const Def* type, const Def* c, const Def* arg) {
    if (auto arr = type->isa<Arr>()) {
        if (arr->arity()->isa<Bot>()) return nullptr; // ack error
    }

    auto& w        = type->world();
    auto callee    = c->as<App>();
    auto [n, m]    = callee->args<2>([](auto def) { return Lit::isa(def); });
    auto [vec, is] = arg->projs<2>();

    if (!n || !m) return nullptr;
    if (n == 1 && m == 1) return w.tuple();

    if (auto tup_vec = vec->isa<Tuple>()) {
        if (auto tup_is = is->isa<Tuple>(); tup_is && tup_is->is_closed()) {
            auto defs = DefVec();
            auto drop = fe::Bitset();
            for (auto opi : tup_is->ops())
                drop.set(Lit::as<size_t>(opi));

            for (size_t i = 0, e = tup_vec->num_ops(); i != e; ++i)
                if (!drop.test(i)) defs.emplace_back(tup_vec->op(i));
            return w.tuple(defs);
        }
        if (auto lit_is = Lit::isa(is)) {
            auto defs = DefVec();

            for (size_t i = 0, e = tup_vec->num_ops(); i != e; ++i)
                if (i != lit_is) defs.emplace_back(tup_vec->op(i));
            return w.tuple(defs);
        }
    }

    if (auto tup_pack = vec->isa_imm<Pack>()) return w.pack(u64(*n - *m), tup_pack->body());

    return nullptr;
}

MIM_vec_NORMALIZER_IMPL

} // namespace mim::plug::vec
