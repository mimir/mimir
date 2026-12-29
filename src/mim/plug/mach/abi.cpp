#include "mim/plug/mach/abi.h"

#include <mim/plug/core/core.h>
#include <mim/plug/math/math.h>

#include "mim/plug/mach/aggregate.h"
#include "mim/plug/mach/liveness.h"
#include "mim/plug/mach/mach.h"

namespace mim::plug::mach {

namespace {

bool is_mem(const Def* type) { return Axm::isa<core::M>(type); }

/// The memory among the values @p defs.
auto& mem_of(auto& defs) {
    return *std::ranges::find_if(defs, [](const Def* def) { return is_mem(def->type()); });
}

bool has(fe::View<Abi::Pass> passes, Abi::Pass::Kind kind) {
    return std::ranges::contains(passes, kind, &Abi::Pass::kind);
}

/// Does a large result of the continuation among @p passes go through a hidden pointer?
bool has_sret(fe::View<Abi::Pass> passes) {
    return std::ranges::any_of(
        passes, [](const Abi::Pass& p) { return p.kind == Abi::Pass::Ret && has(p.ret, Abi::Pass::Sret); });
}

/// Does @p piece hold exactly @p scalar?
bool is_exactly(const Target::Piece& piece, const core::Leaf& scalar) {
    return piece.offset == scalar.offset
        && trait(core::trait::size, piece.type) == trait(core::trait::size, scalar.type);
}

/// The scalar @p val as a scalar @p type of the same size.
const Def* as_scalar(const Def* type, const Def* val) {
    auto& w = type->world();
    // A `Bool` is a byte in memory.
    if (auto s = Idx::isa(type); s && Idx::isa(val->type())) return w.call(core::conv::u, core::Mode::none, s, val);
    return w.call<core::bitcast>(type, val);
}

} // namespace

/*
 * Flatten
 */

bool Abi::is_c(const Def* def) const {
    if (auto [var, _] = Var::isa_tproj(def); var) def = var->binder();
    auto lam = def->isa_mut<Lam>();
    return lam && (Target::is_c(lam) || unknown_.contains(lam));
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
                core::leaves(t, 0, p.scalars);
            } else if (ret) {
                p.kind = Pass::Sret;
            } else {
                p.kind = target_.big_by_reference() ? Pass::Ref : Pass::Stack;
            }
        }
    }
    if (!ret) to_stack(res);
    if (!ret || fits(res)) return res;

    auto fields = DefVec();
    std::ranges::copy_if(types, std::back_inserter(fields), [](const Def* t) { return !is_mem(t); });
    auto l = core::layout(fields);
    if (!l) at->blame("{} backend: the returned values have no static layout", target_.name()).bail();
    for (size_t i = 0; auto& p : res) {
        if (is_mem(p.type)) continue;
        p.kind   = i == 0 ? Pass::Sret : Pass::Field;
        p.offset = l->offsets[i++];
    }
    return res;
}

void Abi::to_stack(std::vector<Pass>& passes) {
    auto left = std::array<size_t, Target::Num_Classes>{};
    for (size_t c = 0; c != left.size(); ++c)
        left[c] = target_.num_arg_regs(Target::Class(c));
    if (has_sret(passes) && !target_.sret_reg()) --left[Target::Gpr];

    for (auto& p : passes) {
        if (p.kind == Pass::Stack || p.kind == Pass::Ret) continue;
        auto rest = left;
        auto fits = std::ranges::all_of(lower({&p, 1}), [&](const Def* t) {
            if (is_mem(t)) return true;
            auto& n = rest[target_.type_cls(t)];
            if (n == 0) return false;
            --n;
            return true;
        });
        if (fits) {
            left = rest;
        } else if (p.kind == Pass::Split) {
            p.kind = Pass::Stack;
            if (target_.stack_takes_regs())
                p.num_taken = std::exchange(left[target_.type_cls(p.pieces.front().type)], 0);
        }
    }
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

const std::vector<Abi::Pass>* Abi::plan(const Def* callee) {
    if (Axm::isa<view>(callee) ? !Pi::isa_returning(callee->type()) : !is_c(callee) || Var::isa_tproj(callee).first)
        return nullptr;
    if (auto passes = fe::lookup(plans_, callee)) return passes->get();
    auto res = std::unique_ptr<std::vector<Pass>>();
    if (auto pi = Pi::isa_cn(rewrite(callee->type()))) {
        auto passes = plan(pi->tdoms(), false, callee);
        if (std::ranges::any_of(passes, [](const Pass& p) { return p.kind != Pass::Same; })) {
            if (std::ranges::none_of(pi->tdoms(), is_mem))
                callee->blame("{} backend: C function `{}` takes an aggregate but no memory", target_.name(), callee)
                    .bail();
            res = std::make_unique<std::vector<Pass>>(std::move(passes));
        }
    }
    // Planning rewrites types, which may plan other Lams and rehash plans_.
    return plans_.emplace(callee, std::move(res)).first->second.get();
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
            case Pass::Stack:
                for (size_t i = 0; i != p.num_taken; ++i)
                    res.emplace_back(p.pieces.front().type);
                res.emplace_back(stk(p.type));
                break;
            case Pass::Ret: res.emplace_back(w.cn(lower(p.ret))); break;
        }
    }
    if (has_sret(passes)) res.insert(res.begin() + first_value(res), sret_type());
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
    auto locs = arg_locs(target_, w.tuple(args), nullptr);
    for (auto [i, s] : slots) {
        const auto& loc = locs[i].second;
        for (size_t j = 0; j != loc.words; ++j) {
            auto word = load_leaves(m, at(s, 8 * j), w.type_i64());
            m         = w.call<mach::put>(w.lit_nat(*loc.stack + j), Defs{m, word});
        }
    }
    return m;
}

DefVec Abi::split(const Def*& m, const Pass& pass, const Def* val) {
    auto scalars = DefVec();
    Prod::flatten(scalars, val, [](const Def* v) { return core::is_aggregate(v->type()); });

    auto res  = DefVec(pass.pieces.size());
    auto skip = fe::Bitset();
    for (size_t i = 0; i != res.size(); ++i)
        for (size_t j = 0; j != scalars.size(); ++j)
            if (const auto& piece = pass.pieces[i]; is_exactly(piece, pass.scalars[j]))
                res[i] = as_scalar(piece.type, scalars[j]), skip.set(piece.offset);
    if (std::ranges::all_of(res, [](const Def* def) { return def != nullptr; })) return res;

    auto s = slot(m, trait(core::trait::size, pass.type));
    m      = store_leaves(target_, m, s, val, skip);
    for (size_t i = 0; i != res.size(); ++i)
        if (!res[i]) res[i] = load_leaves(m, at(s, pass.pieces[i].offset), pass.pieces[i].type);
    return res;
}

const Def* Abi::join(const Def*& m, const Pass& pass, Defs pieces) {
    auto scalars = DefVec(pass.scalars.size());
    auto s       = static_cast<const Def*>(nullptr);
    for (size_t i = 0; i != pieces.size(); ++i) {
        const auto& piece = pass.pieces[i];
        auto j            = std::ranges::find_if(pass.scalars, [&](const auto& x) { return is_exactly(piece, x); });
        if (j != pass.scalars.end()) {
            scalars[j - pass.scalars.begin()] = as_scalar(j->type, pieces[i]);
        } else {
            if (!s) s = slot(m, trait(core::trait::size, pass.type));
            m = store_leaves(target_, m, at(s, piece.offset), pieces[i]);
        }
    }
    // Lane by lane, since `«2; F64»` is also a struct whose fields are used one by one.
    for (size_t j = 0; j != scalars.size(); ++j)
        if (!scalars[j]) scalars[j] = load_leaves(m, at(s, pass.scalars[j].offset), pass.scalars[j].type);
    auto i = size_t(0);
    return Prod::unflatten(pass.type, scalars, i, core::is_aggregate);
}

/*
 * Rewrite
 */

DefVec Abi::ret_args(const Pass& ret, Defs vals, const Def* sret) {
    auto res = DefVec();
    auto m   = mem_of(vals);
    for (size_t j = 0; j != ret.ret.size(); ++j) {
        const auto& r = ret.ret[j];
        if (r.kind == Pass::Split) {
            for (auto piece : split(m, r, vals[j]))
                res.emplace_back(piece);
        } else if (r.kind == Pass::Sret) {
            m = store_leaves(target_, m, sret, vals[j]);
            if (!target_.sret_reg()) res.emplace_back(sret);
        } else if (r.kind == Pass::Field) {
            m = store_leaves(target_, m, at(sret, r.offset), vals[j]);
        } else {
            res.emplace_back(vals[j]);
        }
    }
    mem_of(res) = m;
    return res;
}

DefVec Abi::values(fe::View<Pass> passes, Lam* lam, const Def* sret, Lam* old) {
    auto& w   = new_world();
    auto n    = lam->num_vars();
    auto skip = has_sret(passes) ? first_value(lam->doms()) : n;
    auto m    = core::mem_var(lam);
    auto v    = size_t(0);
    auto var  = [&] { return lam->var(n, v++); };

    auto res = DefVec();
    for (size_t i = 0; i != passes.size(); ++i) {
        if (v == skip) ++v;
        const auto& p = passes[i];
        switch (p.kind) {
            case Pass::Same: res.emplace_back(var()); break;
            case Pass::Split: {
                auto pieces = DefVec(p.pieces.size(), [&](size_t) { return var(); });
                res.emplace_back(join(m, p, pieces));
                break;
            }
            case Pass::Ref: res.emplace_back(load_leaves(m, var(), p.type)); break;
            case Pass::Stack: {
                v += p.num_taken;
                auto a = w.call<argp>(w.lit_nat(v++), m);
                m      = a->proj(2, 0);
                res.emplace_back(load_leaves(m, a->proj(2, 1), p.type));
                break;
            }
            case Pass::Ret: {
                // A call of the return continuation splits its values in place; any other use goes through a wrapper.
                auto ret                          = var();
                rets_[old->var(passes.size(), i)] = {ret, &p, sret};
                auto rw                           = w.mut_con(Pi::isa_cn(p.type)->dom());
                res.emplace_back(rw->set(false, w.app(ret, w.tuple(ret_args(p, rw->vars(), sret)))));
                break;
            }
            case Pass::Sret:
                res.emplace_back(load_leaves(m, sret, p.type));
                if (!target_.sret_reg()) ++v;
                break;
            case Pass::Field: res.emplace_back(load_leaves(m, at(sret, p.offset), p.type)); break;
        }
    }
    mem_of(res) = m;
    return res;
}

Lam* Abi::unwrap(fe::View<Pass> passes, const Def* old_k, const Def* k, const Def* sret) {
    auto& w   = new_world();
    auto kw   = w.mut_con(lower(passes));
    auto vals = values(passes, kw, sret);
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

    auto sret = has_sret(*passes) ? w.call<view>(w.type_i64(), fun->var(types.size(), first_value(types))) : nullptr;
    map(old->var(), w.tuple(values(*passes, fun, sret, old)));
    return rewrite_stub(old, fun);
}

const Def* Abi::rewrite_imm_App(const App* app) {
    if (auto r = fe::lookup(rets_, app->callee())) {
        auto [ret, pass, sret] = *r; // rewriting the arguments may grow rets_
        return new_world().app(ret, new_world().tuple(ret_args(*pass, rewrite(app->args(pass->ret.size())), sret)));
    }

    auto& w = new_world();
    if (auto addr = Axm::isa<code>(app)) {
        if (auto lam = addr->arg()->isa_mut<Lam>()) {
            [[maybe_unused]] auto fresh = unknown_.emplace(lam).second;
            assert((!fresh || Target::is_c(lam) || !lookup(lam)) && "both called and used as a value");
        }
        return w.call<code>(rewrite(addr->arg()));
    }
    if (auto k = Axm::isa<cont>(app)) return w.call<cont>(0, rewrite(k->arg()));

    auto addr   = Axm::isa<view>(app->callee());
    auto passes = plan(app->callee());
    if (!passes) {
        auto cn = Pi::isa_cn(app->callee_type());
        if (!cn || is_c(app->callee()) || (addr && Pi::isa_returning(cn))) return RWPhase::rewrite_imm_App(app);
        auto n    = cn->num_doms();
        auto args = rewrite(app->args(n));
        auto flat = flatten_vals(args);
        if (addr) {
            auto type = DefVec();
            flatten(rewrite(cn), type);
            return w.app(w.call<view>(type.front(), rewrite(addr->arg())), w.tuple(flat));
        }
        if (std::ranges::equal(flat, args)) return RWPhase::rewrite_imm_App(app);
        return w.app(rewrite(app->callee()), w.tuple(flat));
    }

    auto callee = addr ? w.call<view>(w.cn(lower(*passes)), rewrite(addr->arg())) : rewrite(app->callee());
    auto n      = passes->size();
    auto old    = rewrite(app->args(n));
    auto m      = mem_of(old);

    auto sret = static_cast<const Def*>(nullptr);
    if (has_sret(*passes)) {
        auto size = u64(0);
        for (const auto& p : *passes)
            for (const auto& r : p.ret)
                if (!is_mem(r.type)) size = std::max(size, r.offset + trait(core::trait::size, r.type));
        sret = slot(m, size);
    }

    auto args  = DefVec();
    auto slots = fe::Vector<std::pair<size_t, const Def*>>();
    for (size_t i = 0; i != n; ++i) {
        const auto& p = (*passes)[i];
        switch (p.kind) {
            case Pass::Same: args.emplace_back(old[i]); break;
            case Pass::Split:
                for (auto piece : split(m, p, old[i]))
                    args.emplace_back(piece);
                break;
            case Pass::Ref:
            case Pass::Stack: {
                auto s = slot(m, trait(core::trait::size, p.type));
                m      = store_leaves(target_, m, s, old[i]);
                for (size_t j = 0; j != p.num_taken; ++j)
                    args.emplace_back(w.lit(p.pieces.front().type, 0));
                if (p.kind == Pass::Stack) slots.emplace_back(args.size(), s);
                args.emplace_back(p.kind == Pass::Stack ? w.bot(stk(p.type)) : s);
                break;
            }
            case Pass::Ret: args.emplace_back(unwrap(p.ret, app->arg()->proj(n, i), old[i], sret)); break;
            default: std::unreachable();
        }
    }
    if (sret) {
        auto types = DefVec(args.size(), [&](size_t i) { return args[i]->type(); });
        auto pos   = first_value(types);
        args.insert(args.begin() + pos, w.call<view>(sret_type(), sret));
        for (auto& [j, _] : slots)
            if (j >= pos) ++j;
    }
    // The puts come last, since a call reads the outgoing area that no other call may overwrite in between.
    mem_of(args) = slots.empty() ? m : put_stack(m, args, slots);
    return w.app(callee, w.tuple(args));
}

} // namespace mim::plug::mach
