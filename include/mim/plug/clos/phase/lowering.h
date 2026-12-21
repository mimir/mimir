#pragma once

#include <mim/phase.h>

#include <mim/plug/mem/mem.h>

#include "mim/plug/clos/fv.h"
#include "mim/plug/clos/phase/absclos_elim.h"

namespace mim::plug::clos {

/// Lowers what is left of clos for the ll backend; runs last.
class Lowering : public RWPhase {
public:
    Lowering(World& world, flags_t annex)
        : RWPhase(world, annex) {}

private:
    void analyze_visit(const Def* def, DefSet& done) {
        if (!done.insert(def).second) return;

        // detect procedures.
        // every unsafe_cast that is not to clos::Env is a procedure
        if (auto cast = Axm::isa<clos::unsafe_cast>(def))
            if (auto lam = cast->arg()->isa_mut<Lam>(); lam && cast->type() != old_world().annex<clos::Env>())
                procedures_.emplace(lam);

        for (auto d : def->deps())
            analyze_visit(d, done);
    }

    bool analyze() final {
        DefSet done;

        for (auto mut : old_world().externals().muts())
            analyze_visit(mut, done);

        return false;
    }

    /// HoistUp::lookup's shadowing, needed only while lifted_dom rebinds free vars.
    const Def* lookup(const Def* old_def) final {
        if (!lifting_) return RWPhase::lookup(old_def);
        for (const auto& scope : scopes_ | std::views::reverse) {
            if (auto new_def = fe::lookup(scope.old2new, old_def)) return new_def;
            if (old_def->has_free_vars_in(scope.old_vars)) return nullptr;
        }
        return RWPhase::lookup(old_def);
    }

    const Def* rewrite_procedure(Lam*);
    const Def* rewrite_mut_Lam(Lam* old_lam) final {
        if (procedures_.contains(old_lam)) return rewrite_procedure(old_lam);

        auto new_lam = new_world().mut_lam(rewrite(old_lam->type())->as<Pi>());
        map(old_lam, new_lam);
        if (!old_lam->is_set()) return new_lam;

        // a closure creation depends on the new lam's memory, so binding its var keeps it from leaking into other lams
        push();
        bind_old(old_lam->has_var());
        bind_new(new_lam->var()->isa<Var>());
        auto _  = fe::Restore(curr_mem_, {});
        auto __ = enter(old_lam); // TODO: replace with _ when switching to c++26
        new_lam->set(rewrite(old_lam->filter()), rewrite(old_lam->body()));
        pop();
        return new_lam;
    }

    const Def* rewrite_packing(const Def*, const Def*);

    std::pair<const Def*, const Def*> isa_packing(const Tuple* tuple) {
        if (tuple->num_ops() != 2) return {};
        auto code = Axm::isa<clos::unsafe_cast>(tuple->op(0));
        auto env  = Axm::isa<clos::unsafe_cast>(tuple->op(1));
        if (code && env && env->type() == old_world().annex<clos::Env>()) return {code->arg(), env->arg()};
        return {};
    }

    const Def* rewrite_mut_Sigma(Sigma* sigma) final {
        if (!isa_closure_type(sigma)) return RWPhase::rewrite_mut_Sigma(sigma);
        auto& w    = new_world();
        auto arg_t = Pi::isa_cn(sigma->op(0))->dom(2, 1);
        return map(sigma, w.sigma({w.cn(lifted_dom(fvana_.sorted_free_vars(arg_t), arg_t)), void_ptr()}));
    }

    const Def* rewrite_imm_Tuple(const Tuple* tuple) final {
        if (auto [proc, env] = isa_packing(tuple); proc) return rewrite_packing(proc, env);
        return RWPhase::rewrite_imm_Tuple(tuple);
    }

    const Def* rewrite_clos_call(const Def*, const Def*);

    // closures used by an app are created on the app's memory, which the app then receives after the creations
    const Def* rewrite_imm_App(const App* app) final {
        auto old_m = mem::mem_def(app->arg());
        if (!old_m) return rewrite_app(app);

        auto m0 = rewrite(old_m);
        auto _  = fe::Restore(curr_mem_, m0);

        auto done     = DefSet{};
        auto packings = DefVec{};
        collect_packings(app->callee(), done, packings);
        collect_packings(app->arg(), done, packings);
        for (auto p : packings)
            rewrite(p);

        auto new_def = rewrite_app(app);
        if (curr_mem_ == m0) return new_def;
        auto new_app = new_def->isa<App>();
        if (!new_app) app->blame("cannot pass the memory after creating its closures to `{}`", new_def).bail();
        return new_world().app(new_app->callee(), replace_mem(new_app->arg(), m0, curr_mem_));
    }

    const Def* rewrite_app(const App* app) {
        if (auto [c, a] = isa_clos_call(app); c) return rewrite_clos_call(c, a);
        return RWPhase::rewrite_imm_App(app);
    }

    // the packings an app uses, without those in nested mutables, which have their own memory
    void collect_packings(const Def* def, DefSet& done, DefVec& packings) {
        if (def->isa_mut() || !done.insert(def).second) return;
        if (auto tuple = def->isa<Tuple>(); tuple && isa_packing(tuple).first) {
            packings.emplace_back(tuple);
            return;
        }
        for (auto op : def->ops())
            collect_packings(op, done, packings);
    }

    // same traversal as mem::mem_def
    const Def* replace_mem(const Def* def, const Def* from, const Def* to) {
        if (def == from) return to;
        auto n = def->num_projs();
        if (n <= 1 || def->isa<Arr>() || def->type()->isa<Arr>()) return def;
        return new_world().tuple(DefVec{n, [&](size_t i) { return replace_mem(def->proj(n, i), from, to); }});
    }

    /// Is @p type a lowered closure type `[Cn [..., Ptr0 I8, ...], Ptr0 I8]`?
    bool isa_lowered_closure_type(const Def* type) {
        auto sigma = type->isa<Sigma>();
        return sigma && sigma->num_ops() == 2 && Pi::isa_cn(sigma->op(0)) && sigma->op(1) == void_ptr();
    }

    /// Blames a closure, or a pointer to one, whose type lifts other free vars than the expected @p type.
    const Def* coerce_leaf(const Def* type, const Def* val) final {
        auto dst = type, src = val->type();
        if (auto dst_ptr = Axm::isa<mem::Ptr>(dst))
            if (auto src_ptr = Axm::isa<mem::Ptr>(src)) dst = dst_ptr->arg(2, 0), src = src_ptr->arg(2, 0);
        if (!isa_lowered_closure_type(dst) || !isa_lowered_closure_type(src)) return nullptr;

        if (dst == type) {
            // code types that merely group their lifted vars differently are still convertible
            try {
                auto [code, env] = val->projs<2>();
                return new_world().tuple(type, {coerce(type->op(0), code), env});
            } catch (const std::exception&) {}
        }
        val->blame("closure types lift different free variables: expected `{}`, got `{}`", dst, src).bail();
    }

    std::pair<const Def*, const Def*> isa_clos_call(const App* app) {
        if (app->num_args() != 2) return {};
        auto [c, a] = app->args<2>();
        if (isa_closure_type(c->type())) return {c, a};
        return {};
    }

    const Def* void_ptr() { return new_world().call<mem::Ptr0>(new_world().type_i8()); }

    /// Does a closure with argument type @p arg_t never return, i.e. lack a return continuation?
    static bool is_noreturn(const Def* arg_t) {
        auto r = arg_t->num_projs();
        return !Pi::isa_cn(arg_t->proj(r, r - 1));
    }

    /// The return continuation `ll` expects of a function that never returns; callers pass ⊥.
    const Def* noreturn_ret() { return new_world().cn(new_world().call<mem::M>(0)); }

    /// [l₀, …, lₖ₋₁, env, a₀, …, aᵣ₋₁] with the fvs and arg_t's own var abstracted, plus noreturn_ret() if is_noreturn.
    Sigma* lifted_dom(const DefVec& fvs, const Def* arg_t) {
        auto& w  = new_world();
        auto k   = fvs.size();
        auto r   = arg_t->num_projs();
        auto n   = k + 1 + r + (is_noreturn(arg_t) ? 1 : 0);
        auto dom = w.mut_sigma(w.type_pending(), n);

        auto _ = fe::Restore(lifting_, true);
        push();
        bind_old(arg_t->has_var());
        bind_new(dom->var()->isa<Var>());
        for (auto fv : fvs)
            for (auto v : fv->free_vars())
                bind_old(v);
        for (size_t i = 0; i < k; ++i) {
            dom->set(i, rewrite(fvs[i]->type()));
            map(fvs[i], dom->var(n, i));
        }
        dom->set(k, void_ptr());
        for (size_t j = 0; j < r; ++j) {
            dom->set(k + 1 + j, rewrite(arg_t->proj(r, j)));
            if (auto v = arg_t->has_var()) map(v->proj(r, j), dom->var(n, k + 1 + j));
        }
        if (is_noreturn(arg_t)) dom->set(n - 1, noreturn_ret());
        pop();

        for (auto d : lifted_doms_)
            if (Check::alpha<Check::T>(d, dom)) return d;

        lifted_doms_.insert(dom);
        return dom;
    }

private:
    DefSet procedures_;
    GIDSet<Sigma*> lifted_doms_;
    const Def* curr_mem_ = nullptr;
    bool lifting_        = false;
    Def2Def self_clos_;
    FVAnalysis fvana_;
};

} // namespace mim::plug::clos
