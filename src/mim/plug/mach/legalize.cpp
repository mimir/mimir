#include "mim/plug/mach/legalize.h"

#include <mim/plug/core/core.h>
#include <mim/plug/math/math.h>
#include <mim/plug/mem/mem.h>
#include <mim/plug/vec/vec.h>

#include "mim/plug/mach/aggregate.h"
#include "mim/plug/mach/mach.h"

namespace mim::plug::mach {

namespace {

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

u64 trait(core::trait t, const Def* type) {
    if (auto n = Lit::isa<u64>(core::op(t, type))) return *n;
    type->blame("type `{}` has no static size or alignment", type).bail();
}

/// The byte offset of field @p i of @p sigma.
u64 field_offset(const Def* sigma, size_t i) {
    auto fields = sigma->projs();
    if (auto l = core::layout(Defs(fields).first(i + 1))) return l->offsets[i];
    sigma->blame("type `{}` has no static size or alignment", sigma).bail();
}

} // namespace

std::optional<fe::Vector<nat_t>> Legalize::chunks(const Def* type) const {
    auto arr = type->isa_imm<Arr>();
    if (!arr) return {};
    auto n    = Lit::isa(arr->arity());
    auto bits = math::isa_f(arr->elem());
    if (!n || !bits || !target_ || target_->is_vec(type)) return {};
    auto v   = target_->vec_bits();
    auto res = fe::Vector<nat_t>();
    auto& w  = type->world();
    for (nat_t m = std::bit_floor(std::max<nat_t>(v / *bits, 1)), rest = *n; rest != 0;)
        if (m == 1 || (m <= rest && target_->is_vec(w.arr(m, arr->elem()))))
            res.emplace_back(m), rest -= m;
        else
            m /= 2;
    if (std::ranges::all_of(res, [](nat_t m) { return m == 1; })) return {};
    return res;
}

const Def* Legalize::lane(const Def* vec, nat_t n, const fe::Vector<nat_t>& cs, nat_t j) {
    if (Lit::isa(vec->type()->arity()) == n) return vec->proj(n, j);
    size_t c = 0;
    while (j >= cs[c])
        j -= cs[c++];
    auto chunk = vec->proj(cs.size(), c);
    return cs[c] == 1 ? chunk : chunk->proj(cs[c], j);
}

const Def* Legalize::group(World& w, Defs lanes, const fe::Vector<nat_t>& cs, const Def* like) {
    if (Lit::isa(like->type()->arity()) == lanes.size()) return w.tuple(lanes);
    auto first = size_t(0);
    return w.tuple(DefVec(cs.size(), [&](size_t c) {
        auto chunk = lanes.subspan(first, cs[c]);
        first += cs[c];
        return chunk.size() == 1 ? chunk[0] : w.tuple(chunk);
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

/// A literal odd `n` of `conv.u n y` is a remainder, a dynamic one is ignored.
const Def* Legalize::index(const Def* i) {
    if (auto conv = Axm::isa(core::conv::u, i)) {
        if (!Idx::isa_lit(i->type())) return rewrite(conv->arg());
        if (auto n = core::isa_odd_idx(i->type()))
            return new_world().call<core::rem>(new_world().lit_nat(*n), rewrite(conv->arg()));
    }
    return rewrite(i);
}

std::array<const Def*, 2> Legalize::rewrite_filter_body(Lam* old_lam, Lam* new_lam) {
    auto body = RWPhase::rewrite_filter_body(old_lam, new_lam)[1];
    if (auto br = Branch(body)) body = split(br.cond(), br.ff(), br.tt(), br.arg());
    // A later rewrite must not inline a block into a wrapper of split(), which would duplicate its edges.
    return {new_world().lit_ff(), body};
}

const Def* Legalize::split(const Def* cond, const Def* ff, const Def* tt, const Def* arg) {
    auto& w = new_world();
    if (auto bit2 = Axm::isa<core::bit2>(cond);
        bit2 && (bit2.id() == core::bit2::or_ || bit2.id() == core::bit2::and_)) {
        auto [a, b] = bit2->args<2>();
        auto rest   = w.mut_con(arg->type());
        // Each edge gets its own wrapper, so no critical edge arises.
        auto wrap = [&](const Def* f) {
            auto eta = w.mut_lam(f->type()->as<Pi>());
            return eta->set(false, w.app<false>(f, eta->var()));
        };
        if (bit2.id() == core::bit2::or_) {
            rest->set(false, split(b, ff, wrap(tt), rest->var()));
            return split(a, rest, wrap(tt), arg);
        }
        rest->set(false, split(b, wrap(ff), tt, rest->var()));
        return split(a, wrap(ff), rest, arg);
    }
    return w.app(w.select(cond, tt, ff), arg);
}

const Def* Legalize::rewrite_imm_Lit(const Lit* lit) {
    if (lit->type()->isa<Nat>()) return new_world().lit_nat(lit->get());
    return RWPhase::rewrite_imm_Lit(lit);
}

const Def* Legalize::coerce_leaf(const Def* type, const Def* val) {
    auto& w = new_world();
    if (auto l = Lit::isa<u64>(val); l && type == w.type_i64() && val->type()->isa<Nat>()) return w.lit_i64(*l);
    return nullptr;
}

const Def* Legalize::rewrite_imm_Extract(const Extract* ex) {
    auto& w = new_world();
    // A select of `Nat`s is a value, so its literals become `I64`.
    if (auto tuple = ex->tuple()->isa<Tuple>(); tuple && ex->type()->isa<Nat>() && !Lit::isa(ex->index())) {
        auto ops = DefVec(tuple->ops(), [this](const Def* op) { return val(op); });
        return w.extract(w.tuple(ops), rewrite(ex->index()));
    }

    auto arr = ex->tuple()->type()->isa_imm<Arr>();
    auto n   = arr ? Lit::isa(arr->arity()) : std::nullopt;
    auto cs  = chunks(ex->tuple()->type());
    if (auto i = Lit::isa(ex->index()); i && cs) return lane(rewrite(ex->tuple()), *n, *cs, *i);

    if (!Lit::isa(ex->index()) && n && *n > 2 && (Idx::isa(arr->elem()) || math::isa_f(arr->elem()))) {
        auto vec   = rewrite(ex->tuple());
        auto i     = core::zext(w, index(ex->index()));
        auto level = DefVec(*n, [&](size_t j) { return cs ? lane(vec, *n, *cs, j) : vec->proj(*n, j); });
        for (u64 b = 0; level.size() > 1; ++b) {
            auto shifted = b == 0 ? i : w.call(core::shr::l, Defs{i, w.lit_i64(b)});
            auto bit     = w.call(core::conv::u, w.lit_nat(2), shifted);
            // An index beyond the array is undefined, so a missing partner is the leaf itself.
            level = DefVec((level.size() + 1) / 2, [&](size_t k) {
                auto x = level[2 * k];
                return 2 * k + 1 < level.size() ? w.extract(w.tuple({x, level[2 * k + 1]}), bit) : x;
            });
        }
        return level[0];
    }
    return RWPhase::rewrite_imm_Extract(ex);
}

const Def* Legalize::rewrite_imm_Arr(const Arr* arr) {
    auto cs = chunks(arr);
    if (!cs) return RWPhase::rewrite_imm_Arr(arr);
    auto& w   = new_world();
    auto body = rewrite(arr->elem());
    return w.sigma(DefVec(cs->size(), [&](size_t c) { return (*cs)[c] == 1 ? body : w.arr((*cs)[c], body); }));
}

const Def* Legalize::rewrite_imm_Pi(const Pi* pi) {
    // A domain of lanes is a list of parameters, each one value.
    if (auto arr = pi->dom()->isa_imm<Arr>(); arr && chunks(arr))
        return new_world().pi(new_world().arr(rewrite(arr->arity()), rewrite(arr->elem())), rewrite(pi->codom()),
                              pi->is_implicit());
    return RWPhase::rewrite_imm_Pi(pi);
}

const Def* Legalize::rewrite_imm_Pack(const Pack* pack) {
    auto cs = chunks(pack->type());
    if (!cs) return RWPhase::rewrite_imm_Pack(pack);
    auto& w   = new_world();
    auto body = rewrite(pack->elem());
    return w.tuple(DefVec(cs->size(), [&](size_t c) { return (*cs)[c] == 1 ? body : w.pack((*cs)[c], body); }));
}

const Def* Legalize::rewrite_imm_Tuple(const Tuple* tuple) {
    auto cs = chunks(tuple->type());
    if (!cs) return RWPhase::rewrite_imm_Tuple(tuple);
    auto& w = new_world();
    return group(w, DefVec(tuple->ops(), [this](const Def* op) { return rewrite(op); }), *cs, w.lit_ff());
}

const Def* Legalize::rewrite_imm_Insert(const Insert* ins) {
    auto type = ins->tuple()->type();
    auto cs   = chunks(type);
    // Isel builds a vector from its lanes but has no insert.
    if (!cs && target_ && target_->is_vec(type) && num_lanes(type) > 1) cs = fe::Vector<nat_t>{Lit::as(type->arity())};
    if (!cs) return RWPhase::rewrite_imm_Insert(ins);
    auto& w    = new_world();
    auto vec   = rewrite(ins->tuple());
    auto x     = rewrite(ins->value());
    auto l     = Lit::isa(ins->index());
    auto i     = l ? nullptr : core::zext(w, index(ins->index()));
    auto n     = Lit::as(ins->tuple()->type()->arity());
    auto lanes = DefVec(n, [&](size_t j) {
        if (l) return j == *l ? x : lane(vec, n, *cs, j);
        return w.extract(w.tuple({lane(vec, n, *cs, j), x}), w.call(core::icmp::e, Defs{i, w.lit_i64(j)}));
    });
    return group(w, lanes, *cs, vec);
}

const Def* Legalize::rewrite_imm_App(const App* app) {
    auto& w = new_world();
    if (Axm::isa<core::Ptr>(app)) return w.type_i64();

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
            if (size != 1) off = w.call(core::wrap::mul, core::Mode::none, Defs{off, w.lit_i64(size)});
        }
        return w.call(core::wrap::add, core::Mode::none, Defs{rewrite(p), off});
    }

    if (auto load = Axm::isa<mem::load>(app)) {
        auto [T, a] = load->decurry()->args<2>();
        auto [m, p] = load->args<2>();
        check_addr_space(app, a);
        auto mem = rewrite(m);
        auto val = load_leaves(target_, mem, rewrite(p), rewrite(T), true);
        return w.tuple({mem, val});
    }

    if (auto store = Axm::isa<mem::store>(app)) {
        auto [m, p, x] = store->args<3>();
        check_addr_space(app, store->decurry()->arg(2, 1));
        return store_leaves(target_, rewrite(m), rewrite(p), rewrite(x));
    }

    if (auto zip = Axm::isa<vec::mzip>(app)) {
        if (auto cs = chunks(app->type())) {
            auto f    = rewrite(zip->decurry()->decurry()->arg());
            auto mask = rewrite(zip->decurry()->arg());
            auto vecs = rewrite(zip->arg());
            auto ni   = Lit::as(zip->arg()->type()->arity());
            for (size_t i = 0; i != ni; ++i)
                if (chunks(zip->arg()->type()->proj(ni, i)) != cs)
                    app->blame("native backend: the vectors of `{}` split differently", app).bail();
            auto n     = Lit::as(app->type()->arity());
            auto first = nat_t(0);
            return w.tuple(DefVec(cs->size(), [&](size_t c) {
                auto args = w.tuple(DefVec(ni, [&](size_t i) { return vecs->proj(ni, i)->proj(cs->size(), c); }));
                auto k    = (*cs)[c];
                auto m    = w.tuple(DefVec(k, [&](size_t j) { return mask->proj(n, first + j); }));
                first += k;
                if (k != 1) return w.call<vec::mzip>(f, m, args);
                // A lane outside the mask is undefined, so it may compute anyway.
                return w.app(f, args);
            }));
        }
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
        auto div    = [&](core::div op) {
            auto m = w.bot(w.call<core::M>(w.lit_nat_0()));
            return w.call(op, Defs{m, w.tuple({a, b})})->proj(2, 1);
        };
        switch (nat.id()) {
            case core::nat::add: return w.call(core::wrap::add, core::Mode::none, Defs{a, b});
            case core::nat::mul: return w.call(core::wrap::mul, core::Mode::none, Defs{a, b});
            case core::nat::sub: {
                auto diff = w.call(core::wrap::sub, core::Mode::none, Defs{a, b});
                return w.extract(w.tuple({diff, w.lit_i64(0)}), w.call(core::icmp::ul, Defs{a, b}));
            }
            case core::nat::div: return div(core::div::udiv);
            case core::nat::rem: return div(core::div::urem);
        }
    }

    if (auto ncmp = Axm::isa<core::ncmp>(app); ncmp && is_value(ncmp->arg())) {
        auto [a, b] = ncmp->args<2>([this](const Def* def) { return val(def); });
        return w.call(unsigned_cmp(ncmp.id()), Defs{a, b});
    }

    if (auto idx = Axm::isa<core::idx>(app); idx && is_value(idx->arg()))
        return w.call(core::conv::u, rewrite(Idx::isa(idx->type())), val(idx->arg()));

    if (auto i2n = Axm::isa<core::idx2nat>(app)) return core::zext(w, rewrite(i2n->arg()));

    if (auto cast = Axm::isa<core::bitcast>(app)) {
        auto type = rewrite(cast->type());
        auto x    = val(cast->arg());
        return x->type() == type ? x : w.call<core::bitcast>(type, x);
    }

    return RWPhase::rewrite_imm_App(app);
}

} // namespace mim::plug::mach
