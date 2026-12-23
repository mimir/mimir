#include "mim/plug/mach/abi.h"

#include <mim/plug/core/core.h>
#include <mim/plug/math/math.h>

#include "mim/plug/mach/aggregate.h"
#include "mim/plug/mach/liveness.h"
#include "mim/plug/mach/mach.h"

namespace mim::plug::mach {

namespace {

bool is_mem(const Def* type) { return Axm::isa<core::M>(type); }

bool has(fe::View<Abi::Pass> passes, Abi::Pass::Kind kind) {
    return std::ranges::any_of(passes, [kind](const Abi::Pass& p) { return p.kind == kind; });
}

/// Does a large result of the continuation among @p passes go through a pointer that the caller passes first?
bool has_sret(fe::View<Abi::Pass> passes) {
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
 * Flatten
 */

bool Abi::is_c(const Def* def) {
    if (auto ex = def->isa<Extract>()) def = ex->tuple();
    if (auto var = def->isa<Var>()) def = var->binder();
    auto lam = def->isa_mut<Lam>();
    return lam && Target::is_c(lam);
}

bool Abi::splits(const Def* type) const {
    if (target_.is_vec(type) || !(type->isa<Sigma>() || type->isa<Arr>()) || type->num_tprojs() < 2) return false;
    return std::ranges::all_of(type->tprojs(), [this](const Def* t) {
        return splits(t) || Idx::isa(t) || math::isa_f(t) || target_.is_vec(t) || isa_pred(t);
    });
}

void Abi::flatten(const Def* type, DefVec& res) {
    if (auto cn = Pi::isa_cn(type)) {
        auto dom = DefVec();
        for (auto t : cn->doms())
            flatten(t, dom);
        res.emplace_back(new_world().cn(dom));
    } else {
        Prod::flatten(res, type, [this](const Def* t) { return splits(t); });
    }
}

DefVec Abi::flatten_vals(Defs args) const {
    auto res = DefVec();
    for (auto a : args)
        Prod::flatten(res, a, [this](const Def* v) { return splits(v->type()); });
    return res;
}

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
        } else if (core::is_aggregate(t)) {
            if (auto pieces = target_.pieces(t)) {
                p.kind   = Pass::Split;
                p.pieces = std::move(*pieces);
            } else if (ret) {
                p.kind = Pass::Sret;
            } else {
                p.kind = target_.big_by_reference() ? Pass::Ref : Pass::Stack;
            }
        }
    }
    if (!ret || fits(res)) return res;

    auto fields = DefVec();
    std::ranges::copy_if(types, std::back_inserter(fields), [](const Def* t) { return !is_mem(t); });
    auto l = core::layout(fields);
    if (!l) at->blame("{} backend: the returned values have no static layout", target_.name()).bail();
    for (size_t i = 0; auto& p : res) {
        if (is_mem(p.type)) continue;
        p.kind   = i == 0 ? Pass::Sret : Pass::Field;
        p.offset = l->offsets[i++];
        p.pieces.clear();
    }
    return res;
}

bool Abi::fits(fe::View<Pass> ret) {
    if (has(ret, Pass::Sret)) return false;
    auto regs = std::array<size_t, Target::Num_Classes>{};
    return std::ranges::all_of(lower(ret), [&](const Def* t) {
        if (is_mem(t)) return true;
        auto cls = target_.type_cls(t);
        return ++regs[cls] <= target_.num_c_ret_regs(cls);
    });
}

const std::vector<Abi::Pass>* Abi::plan(Lam* lam) {
    if (!Target::is_c(lam)) return nullptr;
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

DefVec Abi::lower(fe::View<Pass> passes) {
    auto& w  = new_world();
    auto res = DefVec();
    for (const auto& p : passes) {
        switch (p.kind) {
            case Pass::Same: res.emplace_back(p.type); break;
            case Pass::Split:
                for (const auto& piece : p.pieces)
                    res.emplace_back(piece.type);
                break;
            case Pass::Ref: res.emplace_back(w.type_i64()); break;
            case Pass::Sret:
                if (!target_.sret_reg()) res.emplace_back(w.type_i64());
                break;
            case Pass::Field: break;
            case Pass::Stack: res.emplace_back(stk(p.type)); break;
            case Pass::Ret: res.emplace_back(w.cn(lower(p.ret))); break;
        }
    }
    if (has_sret(passes)) res.insert(res.begin() + sret_pos(res), sret_type());
    return res;
}

/*
 * Memory
 */

const Def* Abi::slot(const Def*& m, u64 bytes) {
    auto& w = new_world();
    auto s  = w.call<mach::slot>(w.lit_nat(fe::pad(bytes, 8)), m);
    m       = s->proj(2, 0);
    return s->proj(2, 1);
}

const Def* Abi::sret_type() {
    auto& w = new_world();
    return target_.sret_reg() ? w.annex<Sret>() : w.type_i64();
}

const Def* Abi::stk(const Def* type) {
    auto& w = new_world();
    return w.app(w.annex<Stk>(),
                 {w.lit_nat(trait(core::trait::size, type)), w.lit_nat(trait(core::trait::align, type))});
}

const Def* Abi::put_stack(const Def* m, Defs args, fe::View<std::pair<size_t, const Def*>> slots) {
    auto& w   = new_world();
    auto num  = args.size() - (args.back()->type()->isa<Pi>() ? 1 : 0);
    auto locs = arg_locs(target_, w.tuple(args), args.size(), num, nullptr);
    auto i64  = w.type_i64();
    auto put  = w.app(w.annex<mach::put>(), i64);
    for (auto [i, s] : slots) {
        const auto& loc = locs[i];
        for (size_t j = 0; j != loc.words; ++j) {
            auto word = load_leaves(&target_, m, at(s, 8 * j), i64, false);
            m         = w.app(w.app(put, w.lit_nat(*loc.stack + j)), {m, word});
        }
    }
    return m;
}

DefVec Abi::split(const Def*& m, const Pass& pass, const Def* val) {
    auto s   = slot(m, trait(core::trait::size, pass.type));
    m        = store_leaves(&target_, m, s, val);
    auto res = DefVec();
    for (const auto& piece : pass.pieces)
        res.emplace_back(load_leaves(&target_, m, at(s, piece.offset), piece.type, false));
    return res;
}

const Def* Abi::join(const Def*& m, const Pass& pass, Defs pieces) {
    auto s = slot(m, trait(core::trait::size, pass.type));
    for (size_t i = 0; i != pieces.size(); ++i)
        m = store_leaves(&target_, m, at(s, pass.pieces[i].offset), pieces[i]);
    // Lane by lane, since `«2; F64»` is also a struct whose fields are used one by one.
    return load_leaves(&target_, m, s, pass.type, false);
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
            m = store_leaves(&target_, m, sret, vals[j]);
            if (!target_.sret_reg()) res.emplace_back(sret);
        } else if (r.kind == Pass::Field) {
            m = store_leaves(&target_, m, at(sret, r.offset), vals[j]);
        } else {
            res.emplace_back(vals[j]);
        }
    }
    res[mem] = m;
    return res;
}

Lam* Abi::unwrap(fe::View<Pass> passes, const Def* old_k, const Def* k, const Def* sret) {
    auto& w    = new_world();
    auto types = lower(passes);
    auto kw    = w.mut_con(types);
    auto n     = types.size();
    auto m     = core::mem_var(kw);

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
            case Pass::Sret:
                vals.emplace_back(load_leaves(&target_, m, sret, p.type, false));
                if (!target_.sret_reg()) ++v;
                break;
            case Pass::Field: vals.emplace_back(load_leaves(&target_, m, at(sret, p.offset), p.type, false)); break;
            default: std::unreachable();
        }
    }
    vals[mem] = m;
    return kw->set(false, w.app(k, w.tuple(is_c(old_k) ? vals : flatten_vals(vals))));
}

const Def* Abi::rewrite_mut_Lam(Lam* old) {
    auto& w     = new_world();
    auto passes = plan(old);
    if (!passes) {
        auto cn = is_c(old) ? nullptr : Pi::isa_cn(rewrite(old->type()));
        if (!cn) return RWPhase::rewrite_mut_Lam(old);
        auto doms  = cn->doms();
        auto types = DefVec();
        for (auto t : doms)
            flatten(t, types);
        if (std::ranges::equal(types, doms)) return RWPhase::rewrite_mut_Lam(old);
        auto lam   = w.mut_lam(w.cn(types))->set(old->dbg_key());
        auto vars  = lam->vars(types.size());
        auto i     = size_t(0);
        auto split = [this](const Def* t) { return splits(t); };
        map(old, lam);
        map(old->var(),
            w.tuple(DefVec(doms.size(), [&](size_t j) { return Prod::unflatten(doms[j], vars, i, split); })));
        return rewrite_stub(old, lam);
    }

    auto types = lower(*passes);
    auto fun   = w.mut_lam(w.cn(types))->set(old->dbg_key());
    map(old, fun);
    if (!old->is_set()) return fun;

    auto n    = types.size();
    auto sret = has_sret(*passes) ? fun->var(n, sret_pos(types)) : nullptr;
    if (sret && target_.sret_reg()) sret = w.call<view>(w.type_i64(), sret);
    auto m = core::mem_var(fun);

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
            case Pass::Ref: vals.emplace_back(load_leaves(&target_, m, fun->var(n, v++), p.type, false)); break;
            case Pass::Stack: {
                auto a = w.call<argp>(w.lit_nat(v++), m);
                m      = a->proj(2, 0);
                vals.emplace_back(load_leaves(&target_, m, a->proj(2, 1), p.type, false));
                break;
            }
            case Pass::Ret: {
                // A call of the return continuation splits its values in place; any other use goes through a wrapper.
                auto ret                           = fun->var(n, v++);
                rets_[old->var(passes->size(), i)] = {ret, &p, sret};
                auto rw                            = w.mut_con(Pi::isa_cn(p.type)->dom());
                vals.emplace_back(rw->set(false, w.app(ret, w.tuple(ret_args(p, rw->vars(), sret)))));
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
        auto old = rewrite(app->args(n));
        return w.app(r->ret, w.tuple(ret_args(*r->pass, old, r->sret)));
    }

    auto& w     = new_world();
    auto lam    = app->callee()->isa_mut<Lam>();
    auto passes = lam ? plan(lam) : nullptr;
    if (!passes) {
        auto cn = Pi::isa_cn(app->callee_type());
        if (!cn || is_c(app->callee())) return RWPhase::rewrite_imm_App(app);
        auto n    = cn->num_doms();
        auto args = rewrite(app->args(n));
        auto flat = flatten_vals(args);
        if (std::ranges::equal(flat, args)) return RWPhase::rewrite_imm_App(app);
        return w.app(rewrite(app->callee()), w.tuple(flat));
    }

    auto callee = rewrite(lam);
    auto n      = passes->size();
    auto old    = rewrite(app->args(n));
    auto m      = static_cast<const Def*>(nullptr);
    for (auto a : old)
        if (is_mem(a->type())) m = a;

    auto sret = static_cast<const Def*>(nullptr);
    if (has_sret(*passes)) {
        auto size = u64(0);
        for (const auto& p : *passes)
            for (const auto& r : p.ret)
                if (!is_mem(r.type)) size = std::max(size, r.offset + trait(core::trait::size, r.type));
        sret = slot(m, size);
    }

    auto args  = DefVec();
    auto mem   = size_t(0);
    auto slots = fe::Vector<std::pair<size_t, const Def*>>();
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
                auto s = slot(m, trait(core::trait::size, p.type));
                m      = store_leaves(&target_, m, s, old[i]);
                args.emplace_back(s);
                break;
            }
            case Pass::Stack: {
                auto s = slot(m, trait(core::trait::size, p.type));
                m      = store_leaves(&target_, m, s, old[i]);
                slots.emplace_back(args.size(), s);
                args.emplace_back(w.bot(stk(p.type)));
                break;
            }
            case Pass::Ret: args.emplace_back(unwrap(p.ret, app->arg()->proj(n, i), old[i], sret)); break;
            default: std::unreachable();
        }
    }
    if (sret) {
        auto types = DefVec(args.size(), [&](size_t i) { return args[i]->type(); });
        auto pos   = sret_pos(types);
        args.insert(args.begin() + pos, target_.sret_reg() ? w.call<view>(sret_type(), sret) : sret);
        for (auto& [j, _] : slots)
            if (j >= pos) ++j;
        if (mem >= pos) ++mem;
    }
    // The puts come last, since a call reads the outgoing area that no other call may overwrite in between.
    args[mem] = slots.empty() ? m : put_stack(m, args, slots);
    return w.app(callee, w.tuple(args));
}

} // namespace mim::plug::mach
