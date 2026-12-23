#include "mim/plug/core/phase/legalize_idx.h"

#include "mim/plug/core/core.h"

namespace mim::plug::core::phase {

namespace {

/// @name I64 Arithmetic
///@{
const Def* op64(World& w, wrap id, const Def* a, const Def* b) { return w.call(id, Mode::none, Defs{a, b}); }

/// The signed representative of @p x in `Idx s` as `I64`.
const Def* sext(World& w, nat_t s, const Def* x) {
    auto z   = zext(w, x);
    auto neg = w.call(icmp::ug, Defs{z, w.lit_i64(u64((s - 1) / 2))});
    return w.select(neg, op64(w, wrap::sub, z, w.lit_i64(u64(s))), z);
}

/// The `I64` @p y, which is below @p s, as a widened `Idx s`.
const Def* narrow(World& w, nat_t s, const Def* y) { return w.call(conv::u, Mode::nuw, w.lit_nat(widen_idx(s)), y); }

const Def* mod_u(World& w, nat_t s, const Def* y) { return w.call(divnz::urem, Defs{y, w.lit(y->type(), s)}); }

/// The signed `I64` @p y, which lies in `[-s, s)`, as a widened `Idx s`.
const Def* from_signed(World& w, nat_t s, const Def* y) {
    auto neg = w.call(icmp::sl, Defs{y, w.lit_i64(0)});
    return narrow(w, s, w.select(neg, op64(w, wrap::add, y, w.lit_i64(u64(s))), y));
}

/// The signed `I64` @p y modulo @p s as a widened `Idx s`.
const Def* mod_s(World& w, nat_t s, const Def* y) {
    auto zero = w.lit_i64(0);
    auto neg  = w.call(icmp::sl, Defs{y, zero});
    auto m    = mod_u(w, s, w.select(neg, op64(w, wrap::sub, zero, y), y));
    auto flip = w.select(w.call(icmp::e, Defs{m, zero}), zero, op64(w, wrap::sub, w.lit_i64(u64(s)), m));
    return narrow(w, s, w.select(neg, flip, m));
}

const Def* add(World& w, nat_t s, const Def* a, const Def* b) {
    auto t    = op64(w, wrap::add, a, b);
    auto over = w.call(icmp::uge, Defs{t, w.lit_i64(u64(s))});
    // Two values below `s` only wrap around `I64` if `s` exceeds `2^63`; `t < a` catches that.
    if (s > 1_n << 63) over = w.call(bit2::or_, 0_n, Defs{w.call(icmp::ul, Defs{t, a}), over});
    return narrow(w, s, w.select(over, op64(w, wrap::sub, t, w.lit_i64(u64(s))), t));
}

/// The core.wrap @p id of the `I64` values @p a and @p b of `Idx s`, signed or zero-extended for @p sign, clamped to
/// the range of `Idx s` as a widened `Idx s`.
const Def* saturate(World& w, const App* op, wrap id, nat_t s, bool sign, const Def* a, const Def* b) {
    // Above `2^63`, an unsigned add or sub may wrap around `I64`, which the comparisons below catch.
    auto huge = s > 1_n << 63;
    if (((id == wrap::mul || id == wrap::shl) && s > 1_n << 32) || (sign && huge))
        op->blame("core.legalize_idx: saturating `{}` on `Idx {}` exceeds `I64`", op->axm()->sym(), s).bail();
    auto r = op64(w, id, a, b);
    if (sign) {
        r = w.call(extrema::smax, Defs{r, w.lit_i64(u64(0) - u64(s / 2))});
        return from_signed(w, s, w.call(extrema::smin, Defs{r, w.lit_i64(u64((s - 1) / 2))}));
    }
    if (id == wrap::sub)
        r = huge ? w.select(w.call(icmp::ul, Defs{a, b}), w.lit_i64(0), r)
                 : w.call(extrema::smax, Defs{r, w.lit_i64(0)});
    else if (id == wrap::add && huge)
        r = w.select(w.call(icmp::ul, Defs{r, a}), w.lit_i64(u64(-1)), r);
    return narrow(w, s, w.call(extrema::umin, Defs{r, w.lit_i64(u64(s - 1))}));
}

const Def* sub(World& w, nat_t s, const Def* a, const Def* b) {
    auto d = op64(w, wrap::sub, a, b);
    return narrow(w, s, w.select(w.call(icmp::ul, Defs{a, b}), op64(w, wrap::add, d, w.lit_i64(u64(s))), d));
}

/// The product of the widened `Idx s` values @p a and @p b.
const Def* mul(World& w, nat_t s, const Def* a, const Def* b) { return w.call<mulrem>(w.lit_nat(s), Defs{a, b}); }

flags_t base_of(const App* app) {
    auto axm = app->axm();
    return axm ? axm->base() : 0;
}

/// Does the op @p app keep values of `Idx s` in range, so that it computes the same on the widened `Idx s`?
bool in_range(const App* app) {
    auto base = base_of(app);
    return base == Annex::base<wrap>() || base == Annex::base<icmp>() || base == Annex::base<shr>()
        || base == Annex::base<extrema>() || base == Annex::base<div>() || base == Annex::base<divnz>()
        || base == Annex::base<conv>() || base == Annex::base<idx2nat>();
}

/// The size of the `Idx` @p type, unless it is a literal.
const Def* isa_dyn_idx(const Def* type) {
    if (auto s = Idx::isa(type); s && !Lit::isa(s)) return s;
    return nullptr;
}

/// Is a size among the implicit arguments @p implicit a dynamic one?
bool has_dyn_size(const Def* implicit) {
    for (auto a : implicit->projs())
        if (a->type()->isa<Nat>() && !Lit::isa(a)) return true;
    return false;
}

/// Is the core operation @p app generic in the size of its `Idx` operands and result, which its implicit arguments
/// state?
bool sized(const App* app) {
    if (in_range(app)) return true;
    auto base = base_of(app);
    return base == Annex::base<bit1>() || base == Annex::base<bit2>() || base == Annex::base<abs>();
}

/// `λx. … def x …` with as many Lams as @p def takes arguments.
const Def* eta_expand(const Def* def) {
    auto pi = def->type()->isa_imm<Pi>();
    if (!pi) return def;
    auto lam = def->world().mut_lam(pi);
    return lam->set(true, eta_expand(def->world().app(def, lam->var())));
}

/// Undoes eta_expand() if @p def still only applies one function to its Var%s.
const Def* eta_reduce(const Def* def) {
    auto lam = def->isa_mut<Lam>();
    if (!lam) return def;
    if (auto app = eta_reduce(lam->body())->isa<App>())
        if (app->arg() == lam->var() && !app->callee()->has_free_var(lam->var()->as<Var>())) return app->callee();
    return def;
}

/// The bits of @p x as `I64`, zero-extended if @p x is narrower.
const Def* bits(World& w, const Def* x) {
    auto type = x->type();
    if (!Idx::isa(type) && !type->isa<Nat>())
        if (auto size = Lit::isa<u64>(op(trait::size, type)); size && *size < 8)
            return zext(w, w.call<bitcast>(w.type_int(8 * *size), x));
    return w.call<bitcast>(w.type_i64(), x);
}
///@}

} // namespace

LegalizeIdx::LegalizeIdx(World& world, flags_t annex)
    : RWPhase(world, annex)
    , dyn_(annex == Annex::base<legalize_dyn_idx>()) {}

std::optional<nat_t> LegalizeIdx::odd(const Def* type) const { return dyn_ ? std::nullopt : isa_odd_idx(type); }
std::optional<nat_t> LegalizeIdx::odd_op(const Def* def) const { return dyn_ ? std::nullopt : isa_odd_idx_op(def); }
const Def* LegalizeIdx::dyn_idx(const Def* type) const { return dyn_ ? isa_dyn_idx(type) : nullptr; }

bool LegalizeIdx::mentions(const Def* type) const {
    if (auto sigma = type->isa_imm<Sigma>())
        return std::ranges::any_of(sigma->ops(), [this](const Def* op) { return mentions(op); });
    if (auto arr = type->isa_imm<Arr>()) return mentions(arr->body());
    if (auto pi = type->isa_imm<Pi>()) return mentions(pi->dom()) || mentions(pi->codom());
    return odd(type) || dyn_idx(type);
}

bool LegalizeIdx::is_unapplied(const Def* def) const {
    if (auto tuple = def->isa<Tuple>())
        return std::ranges::any_of(tuple->ops(), [this](const Def* op) { return is_unapplied(op); });
    auto app = def->isa<App>();
    return app && app->type()->isa_imm<Pi>() && app->axm() && app->axm()->plugin() == Plugin_Id
        && mentions(app->type());
}

const Def* LegalizeIdx::rewrite_arg(const Def* arg) {
    if (!is_unapplied(arg)) return rewrite(arg);
    if (auto tuple = arg->isa<Tuple>())
        return new_world().tuple(DefVec(tuple->ops(), [this](const Def* op) { return rewrite_arg(op); }));
    if (auto res = fe::lookup(etas_, arg)) return res;
    return etas_[arg] = eta_reduce(rewrite(eta_expand(arg)));
}

const Def* LegalizeIdx::rewrite_imm_App(const App* app) {
    auto& w = new_world();
    auto zx = [&](const Def* d) { return zext(w, rewrite(d)); };
    auto sx = [&](nat_t s, const Def* d) { return sext(w, s, rewrite(d)); };

    if (auto s = odd(app)) return w.type_idx(widen_idx(*s));
    // Like the backends, `I64` ignores a dynamic modulus.
    if (dyn_idx(app)) return w.type_i64();
    auto size = [&](const Def* type) { return dyn_idx(type) ? w.lit_i64() : rewrite(Idx::isa(type)); };
    if (auto op = Axm::isa<idx>(app); op && dyn_idx(app->type()))
        return w.app(w.app(rewrite(op->callee()->as<App>()->callee()), size(app->type())), rewrite(op->arg()));

    if (auto op = Axm::isa<conv>(app); op && op.id() == conv::u) {
        if (auto d = odd(app->type())) {
            auto x = op->arg();
            if (conv_fits(op, Mode::nuw, *d)) return narrow(w, *d, rewrite(x));
            return narrow(w, *d, mod_u(w, *d, zx(x)));
        }
    }

    auto s = odd_op(app);
    if (!s) {
        // An op that keeps values of `Idx s` in range works on the widened operands as they are.
        if (auto c = app->callee()->isa<App>(); c && c->callee_type()->is_implicit()) {
            auto n = Lit::isa(c->arg());
            if ((n && c->arg()->type()->isa<Nat>() && odd(w.type_idx(*n)) && in_range(app))
                || (dyn_ && has_dyn_size(c->arg()) && sized(app)))
                return w.implicit_app(rewrite(c->callee()), rewrite(app->arg()));
        }
        if (auto op = Axm::isa<div>(app); op && mentions(op->arg(2, 0)->type()))
            return w.call(op.id(), rewrite(op->decurry()->arg()), rewrite(op->arg()));
        if (auto op = Axm::isa<conv>(app); op && (dyn_idx(app->type()) || dyn_idx(op->arg()->type())))
            return w.call(op.id(), rewrite(conv_mode(op)), size(app->type()), rewrite(op->arg()));
        // An op that keeps `Idx s` yields its value in range but still has to widen it like everything else.
        if (is_unapplied(app->arg())) {
            auto arg    = rewrite_arg(app->arg());
            auto callee = rewrite(app->callee());
            return w.app(callee, coerce(callee->type()->as<Pi>()->dom(), arg));
        }
        auto res = RWPhase::rewrite_imm_App(app);
        if (auto type = rewrite(app->type()); type != res->type() && !type->isa<Pi>()) return coerce(type, res);
        return res;
    }

    if (auto op = Axm::isa<wrap>(app)) {
        auto [a, b] = op->args<2>([this](const Def* d) { return rewrite(d); });
        auto pow    = [&] { return narrow(w, *s, mod_u(w, *s, op64(w, wrap::shl, w.lit_i64(1), zext(w, b)))); };
        switch (op.id()) {
            case wrap::add: return add(w, *s, zext(w, a), zext(w, b));
            case wrap::sub: return sub(w, *s, zext(w, a), zext(w, b));
            case wrap::mul: return mul(w, *s, a, b);
            case wrap::shl: return mul(w, *s, a, pow());
        }
    } else if (auto op = Axm::isa<sat>(app)) {
        auto [x, y] = op->args<2>();
        auto id     = wrapping(op.id());
        if (Lit::expect<bool>(op->decurry()->decurry()->arg(), "a `core.sat` signedness"))
            return saturate(w, op, id, *s, true, sx(*s, x), id == wrap::shl ? zx(y) : sx(*s, y));
        return saturate(w, op, id, *s, false, zx(x), zx(y));
    } else if (Axm::isa<bitcast>(app)) {
        return narrow(w, *s, bits(w, rewrite(app->arg())));
    } else if (Axm::isa<idx>(app)) {
        return narrow(w, *s, mod_u(w, *s, bits(w, rewrite(app->arg()))));
    } else if (auto op = Axm::isa<conv>(app)) {
        auto x    = op->arg();
        auto mode = conv_mode(op);
        if (auto d = odd(app->type())) {
            auto src = odd(x->type());
            auto fit = conv_fits(op, Mode::nsw, *d);
            // A negative value of `Idx src` that fits moves by `d - src` at once.
            if (src && fit) {
                auto z   = zx(x);
                auto neg = w.call(icmp::ug, Defs{z, w.lit_i64(u64((*src - 1) / 2))});
                return narrow(w, *d, w.select(neg, op64(w, wrap::add, z, w.lit_i64(u64(*d) - u64(*src))), z));
            }
            auto y = src ? sx(*src, x) : w.call(conv::s, Mode::none, w.lit_i64(), rewrite(x));
            return fit ? from_signed(w, *d, y) : mod_s(w, *d, y);
        }
        return w.call(conv::s, rewrite(mode), size(app->type()), sx(*s, x));
    } else if (auto op = Axm::isa<icmp>(app)) {
        auto [a, b] = op->args<2>([&](const Def* x) { return sx(*s, x); });
        return w.call(op.id(), Defs{a, b});
    } else if (auto op = Axm::isa<shr>(app)) {
        auto [a, b] = op->args<2>();
        return from_signed(w, *s, w.call(shr::a, Defs{sx(*s, a), zx(b)}));
    } else if (auto op = Axm::isa<extrema>(app)) {
        auto [a, b] = op->args<2>();
        return from_signed(w, *s, w.call(op.id(), Defs{sx(*s, a), sx(*s, b)}));
    } else if (auto op = Axm::isa<abs>(app)) {
        return from_signed(w, *s, w.call<abs>(Mode::none, sx(*s, op->arg())));
    } else if (auto op = Axm::isa<div>(app)) {
        auto m       = op->decurry()->arg();
        auto [x, y]  = op->args<2>();
        auto [mm, v] = w.call(op.id(), rewrite(m), Defs{sx(*s, x), sx(*s, y)})->projs<2>();
        return w.tuple({mm, from_signed(w, *s, v)});
    } else if (auto op = Axm::isa<divnz>(app)) {
        auto [x, y] = op->args<2>();
        return from_signed(w, *s, w.call(op.id(), Defs{sx(*s, x), sx(*s, y)}));
    }
    std::unreachable();
}

const Def* LegalizeIdx::index_type(const Def* type) {
    auto& w = new_world();
    if (auto s = odd(type)) return w.type_idx(*s);
    if (auto s = isa_dyn_idx(type)) return w.type_idx(rewrite(s));
    if (auto sigma = type->isa_imm<Sigma>())
        return w.sigma(DefVec(sigma->ops(), [this](const Def* op) { return index_type(op); }));
    if (auto arr = type->isa_imm<Arr>()) return w.arr(rewrite(arr->arity()), index_type(arr->body()));
    return rewrite(type);
}

const Def* LegalizeIdx::index(const Def* index) { return coerce(index_type(index->type()), rewrite(index)); }

const Def* LegalizeIdx::rewrite_imm_Extract(const Extract* extract) {
    return new_world().extract(rewrite(extract->tuple()), index(extract->index()));
}

const Def* LegalizeIdx::rewrite_imm_Insert(const Insert* insert) {
    return new_world().insert(rewrite(insert->tuple()), index(insert->index()), rewrite(insert->value()));
}

const Def* LegalizeIdx::coerce_leaf(const Def* type, const Def* val) {
    if (auto size = Idx::isa(type); size && Idx::isa(val->type()) && (odd(type) || odd(val->type()) || dyn_idx(type)))
        return new_world().call(conv::u, Mode::nuw, size, val);
    return nullptr;
}

} // namespace mim::plug::core::phase
