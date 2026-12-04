#include "mim/plug/mach/abi.h"

#include <mim/plug/core/core.h>
#include <mim/plug/math/math.h>

#include "mim/plug/mach/mach.h"

namespace mim::plug::mach {

namespace {

bool is_mem(const Def* type) { return Axm::isa<core::M>(type); }

/// Is @p type a struct or array of scalars?
bool is_aggregate(const Def* type) {
    auto n = Lit::isa(type->arity());
    if (!n || *n < 2 || !(type->isa<Sigma>() || type->isa<Arr>())) return false;
    return std::ranges::all_of(type->projs(),
                               [](const Def* t) { return Idx::isa(t) || math::isa_f(t) || is_aggregate(t); });
}

u64 size_of(const Def* type) {
    if (auto size = Lit::isa<u64>(core::op(core::trait::size, type))) return *size;
    type->blame("native backend: aggregate `{}` has no static size", type).bail();
}

bool has(const std::vector<Abi::Pass>& passes, Abi::Pass::Kind kind) {
    return std::ranges::any_of(passes, [kind](const Abi::Pass& p) { return p.kind == kind; });
}

/// Does a large result of the continuation among @p passes go through a pointer that the caller passes first?
bool has_sret(const std::vector<Abi::Pass>& passes) {
    return std::ranges::any_of(
        passes, [](const Abi::Pass& p) { return p.kind == Abi::Pass::Ret && has(p.ret, Abi::Pass::Sret); });
}

/// The position of the first parameter other than the memory among @p types, which takes the pointer of a large result.
size_t sret_pos(Defs types) {
    for (size_t i = 0; i != types.size(); ++i)
        if (!is_mem(types[i])) return i;
    return types.size();
}

} // namespace

/*
 * Plan
 */

std::vector<Abi::Pass> Abi::plan(Defs types, bool ret, const Def* at) {
    auto res = std::vector<Abi::Pass>();
    for (auto t : types) {
        auto& p = res.emplace_back();
        p.type  = t;
        if (auto cn = Pi::isa_cn(t); cn && !ret) {
            p.ret = plan(cn->tdoms(), true, at);
            if (std::ranges::any_of(p.ret, [](const Pass& r) { return r.kind != Pass::Same; })) p.kind = Pass::Ret;
        } else if (is_aggregate(t)) {
            if (auto pieces = target_.pieces(t)) {
                p.kind   = Pass::Split;
                p.pieces = std::move(*pieces);
            } else if (ret && target_.sret_first_arg()) {
                p.kind = Pass::Sret;
            } else if (!ret && target_.big_by_reference()) {
                p.kind = Pass::Ref;
            } else {
                at->blame("{} backend: {} the aggregate `{}` of {} bytes in memory is not supported yet",
                          target_.name(), ret ? "returning" : "passing", t, size_of(t))
                    .bail();
            }
        }
    }
    if (ret && has(res, Pass::Sret) && std::ranges::count_if(res, [](const Pass& p) { return !is_mem(p.type); }) != 1)
        at->blame("{} backend: a large aggregate result must be the only value returned", target_.name()).bail();
    return res;
}

const std::vector<Abi::Pass>* Abi::plan(Lam* lam) {
    if (!lam->is_external() && lam->is_set()) return nullptr;
    if (auto i = plans_.find(lam); i != plans_.end()) return i->second.get();
    auto res = std::unique_ptr<std::vector<Pass>>();
    if (auto pi = Pi::isa_cn(rewrite(lam->type()))) {
        auto passes = plan(pi->tdoms(), false, lam);
        if (std::ranges::any_of(passes, [](const Pass& p) { return p.kind != Pass::Same; })) {
            if (std::ranges::none_of(pi->tdoms(), is_mem))
                lam->blame("{} backend: C function `{}` takes an aggregate but no memory", target_.name(), lam).bail();
            res = std::make_unique<std::vector<Pass>>(std::move(passes));
        }
    }
    // Planning rewrites types, which may plan other Lams and rehash plans_.
    return plans_.emplace(lam, std::move(res)).first->second.get();
}

DefVec Abi::lower(const std::vector<Pass>& passes) {
    auto& w  = new_world();
    auto res = DefVec();
    for (const auto& p : passes) {
        switch (p.kind) {
            case Pass::Same: res.emplace_back(p.type); break;
            case Pass::Split:
                for (const auto& piece : p.pieces)
                    res.emplace_back(piece.type);
                break;
            case Pass::Ref:
            case Pass::Sret: res.emplace_back(w.type_i64()); break;
            case Pass::Ret: res.emplace_back(w.cn(lower(p.ret))); break;
        }
    }
    if (has_sret(passes)) res.insert(res.begin() + sret_pos(res), w.type_i64());
    return res;
}

/*
 * Memory
 */

std::pair<const Def*, const Def*> Abi::slot(const Def*& m, u64 bytes) {
    auto& w = new_world();
    auto s  = w.call<mach::slot>(w.lit_nat(fe::pad(bytes, 8)), m);
    m       = s->proj(2, 0);
    return {m, s->proj(2, 1)};
}

namespace {

const Def* at(const Def* p, u64 off) {
    auto& w = p->world();
    return off == 0 ? p : w.call(core::wrap::add, core::Mode::none, Defs{p, w.lit_i64(off)});
}

} // namespace

const Def* Abi::store(const Def* m, const Def* p, const Def* val) {
    auto& w   = new_world();
    auto type = val->type();
    // A vector is stored whole, unless it is still a tuple of its lanes.
    if (!is_aggregate(type) || (target_.is_vec(type) && !val->isa<Tuple>() && !val->isa<Pack>()))
        return w.call<mach::store>(Defs{m, p, val});
    auto n = Lit::as(type->arity());
    auto l = core::layout(type->projs());
    for (size_t i = 0; i != n; ++i)
        m = store(m, at(p, l->offsets[i]), val->proj(n, i));
    return m;
}

const Def* Abi::load(const Def*& m, const Def* p, const Def* type) {
    auto& w = new_world();
    // Lane by lane, since `«2; F64»` is also a struct whose fields are used one by one.
    if (!is_aggregate(type)) {
        auto res = w.call<mach::load>(type, Defs{m, p});
        m        = res->proj(2, 0);
        return res->proj(2, 1);
    }
    auto n   = Lit::as(type->arity());
    auto l   = core::layout(type->projs());
    auto ops = DefVec(n, [&](size_t i) { return load(m, at(p, l->offsets[i]), type->proj(n, i)); });
    return w.tuple(type, ops);
}

DefVec Abi::split(const Def*& m, const Pass& pass, const Def* val) {
    auto [_, s] = slot(m, size_of(pass.type));
    m           = store(m, s, val);
    auto res    = DefVec();
    for (const auto& piece : pass.pieces)
        res.emplace_back(load(m, at(s, piece.offset), piece.type));
    return res;
}

const Def* Abi::join(const Def*& m, const Pass& pass, Defs pieces) {
    auto [_, s] = slot(m, size_of(pass.type));
    for (size_t i = 0; i != pieces.size(); ++i)
        m = store(m, at(s, pass.pieces[i].offset), pieces[i]);
    return load(m, s, pass.type);
}

/*
 * Rewrite
 */

DefVec Abi::ret_args(const Pass& ret, Defs vals, const Def* sret) {
    auto res = DefVec();
    auto m   = static_cast<const Def*>(nullptr);
    auto mem = size_t(0);
    for (size_t j = 0; j != ret.ret.size(); ++j)
        if (is_mem(ret.ret[j].type)) m = vals[j];
    for (size_t j = 0; j != ret.ret.size(); ++j) {
        const auto& r = ret.ret[j];
        if (is_mem(r.type)) mem = res.size();
        if (r.kind == Pass::Split) {
            for (auto piece : split(m, r, vals[j]))
                res.emplace_back(piece);
        } else if (r.kind == Pass::Sret) {
            m = store(m, sret, vals[j]);
            res.emplace_back(sret);
        } else {
            res.emplace_back(vals[j]);
        }
    }
    res[mem] = m;
    return res;
}

Lam* Abi::unwrap(const std::vector<Pass>& passes, const Def* k, const Def* sret) {
    auto& w    = new_world();
    auto types = lower(passes);
    auto kw    = w.mut_con(types);
    auto n     = types.size();
    auto m     = static_cast<const Def*>(nullptr);
    for (size_t i = 0; i != n; ++i)
        if (is_mem(types[i])) m = kw->var(n, i);

    auto vals = DefVec();
    auto mem  = size_t(0);
    for (size_t i = 0, v = 0; i != passes.size(); ++i) {
        const auto& p = passes[i];
        if (is_mem(p.type)) mem = vals.size();
        switch (p.kind) {
            case Pass::Same: vals.emplace_back(kw->var(n, v++)); break;
            case Pass::Split: {
                auto pieces = DefVec(p.pieces.size(), [&](size_t) { return kw->var(n, v++); });
                vals.emplace_back(join(m, p, pieces));
                break;
            }
            case Pass::Sret: vals.emplace_back(load(m, sret, p.type)), ++v; break;
            default: std::unreachable();
        }
    }
    vals[mem] = m;
    return kw->set(false, w.app(k, w.tuple(vals)));
}

const Def* Abi::rewrite_mut_Lam(Lam* old) {
    auto passes = plan(old);
    if (!passes) return RWPhase::rewrite_mut_Lam(old);

    auto& w    = new_world();
    auto types = lower(*passes);
    auto fun   = w.mut_lam(w.cn(types))->set(old->dbg_key());
    map(old, fun);
    if (!old->is_set()) return fun;

    auto n    = types.size();
    auto sret = has_sret(*passes) ? fun->var(n, sret_pos(types)) : nullptr;
    auto m    = static_cast<const Def*>(nullptr);
    for (size_t i = 0; i != n; ++i)
        if (is_mem(types[i])) m = fun->var(n, i);

    auto vals = DefVec();
    auto mem  = size_t(0);
    for (size_t i = 0, v = 0; i != passes->size(); ++i) {
        if (sret && v == sret_pos(types)) ++v;
        const auto& p = (*passes)[i];
        if (is_mem(p.type)) mem = vals.size();
        switch (p.kind) {
            case Pass::Same: vals.emplace_back(fun->var(n, v++)); break;
            case Pass::Split: {
                auto pieces = DefVec(p.pieces.size(), [&](size_t) { return fun->var(n, v++); });
                vals.emplace_back(join(m, p, pieces));
                break;
            }
            case Pass::Ref: vals.emplace_back(load(m, fun->var(n, v++), p.type)); break;
            case Pass::Ret: {
                // A call of the return continuation splits its values in place; any other use goes through a wrapper.
                auto ret                           = fun->var(n, v++);
                rets_[old->var(passes->size(), i)] = {ret, &p, sret};
                auto rw                            = w.mut_con(Pi::isa_cn(p.type)->dom());
                auto k                             = rw->num_vars();
                auto xs                            = DefVec(k, [&](size_t j) { return rw->var(k, j); });
                vals.emplace_back(rw->set(false, w.app(ret, w.tuple(ret_args(p, xs, sret)))));
                break;
            }
            default: std::unreachable();
        }
    }
    vals[mem] = m;
    map(old->var(), w.tuple(vals));
    return rewrite_stub(old, fun);
}

const Def* Abi::rewrite_imm_App(const App* app) {
    if (auto r = fe::lookup(rets_, app->callee())) {
        auto& w  = new_world();
        auto n   = r->pass->ret.size();
        auto old = DefVec(n, [&](size_t i) { return rewrite(app->arg()->proj(n, i)); });
        return w.app(r->ret, w.tuple(ret_args(*r->pass, old, r->sret)));
    }

    auto lam    = app->callee()->isa_mut<Lam>();
    auto passes = lam ? plan(lam) : nullptr;
    if (!passes) return RWPhase::rewrite_imm_App(app);

    auto& w     = new_world();
    auto callee = rewrite(lam);
    auto n      = passes->size();
    auto old    = DefVec(n, [&](size_t i) { return rewrite(app->arg()->proj(n, i)); });
    auto m      = static_cast<const Def*>(nullptr);
    for (auto a : old)
        if (is_mem(a->type())) m = a;

    auto sret = static_cast<const Def*>(nullptr);
    if (has_sret(*passes))
        for (const auto& p : *passes)
            if (p.kind == Pass::Ret)
                for (const auto& r : p.ret)
                    if (r.kind == Pass::Sret) sret = slot(m, size_of(r.type)).second;

    auto args = DefVec();
    auto mem  = size_t(0);
    for (size_t i = 0; i != n; ++i) {
        const auto& p = (*passes)[i];
        if (is_mem(p.type)) mem = args.size();
        switch (p.kind) {
            case Pass::Same: args.emplace_back(old[i]); break;
            case Pass::Split:
                for (auto piece : split(m, p, old[i]))
                    args.emplace_back(piece);
                break;
            case Pass::Ref: {
                auto [_, s] = slot(m, size_of(p.type));
                m           = store(m, s, old[i]);
                args.emplace_back(s);
                break;
            }
            case Pass::Ret: args.emplace_back(unwrap(p.ret, old[i], sret)); break;
            default: std::unreachable();
        }
    }
    args[mem] = m;
    if (sret) {
        auto types = DefVec(args.size(), [&](size_t i) { return args[i]->type(); });
        args.insert(args.begin() + sret_pos(types), sret);
    }
    return w.app(callee, w.tuple(args));
}

} // namespace mim::plug::mach
