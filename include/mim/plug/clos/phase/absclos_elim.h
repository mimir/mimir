#pragma once

#include <mim/def.h>
#include <mim/driver.h>
#include <mim/lam.h>
#include <mim/phase.h>

#include <mim/util/types.h>

#include "mim/plug/clos/clos.h"

namespace mim::plug::clos {

/// create closure type `rec alpha . [Cn [alpha, dom], Env]`
inline const Def* closure_type(const Def* dom) {
    auto& w = dom->world();

    auto alpha = w.mut_sigma(dom->type(), 2);
    alpha->set("clos_type");
    alpha->set(0, w.cn({alpha, dom}));
    alpha->set(1, w.annex<clos::Env>());
    return alpha;
}

inline const Sigma* isa_closure_type(const Def* def) {
    auto env = def->world().annex<Env>();

    // TODO: check op(0), too
    if (auto sigma = def->isa<Sigma>(); sigma && sigma->num_ops() == 2 && sigma->op(1) == env) return sigma;

    return nullptr;
}

/// The argument type of a procedure of type @p procedure_pi, with @p env substituted for its environment.
inline const Def* procedure_arg_type(const Pi* procedure_pi, const Def* env) {
    auto& w  = env->world();
    auto dom = procedure_pi->dom()->isa_mut<Sigma>();
    auto var = dom ? dom->has_var() : nullptr;
    if (!var) return procedure_pi->dom(2, 1);

    // only the environment is substituted, the closure's code and the argument stay as they are
    auto clos = var->proj(2, 0);
    return dom->reduce(w.tuple({w.tuple({clos->proj(2, 0), env}), var->proj(2, 1)}), 1);
}

inline const Def* closure_pack(const Def* procedure, const Def* environment, const Def* clos_t) {
    auto& w           = procedure->world();
    auto procedure_pi = procedure->type()->isa<Pi>();
    assert(procedure_pi && procedure_pi->num_doms() == 2 && "procedure domain should have arity 2");
    auto e   = procedure_pi->dom(2, 0)->proj(2, 1);
    auto env = Check::coerce(e, environment);
    if (!env)
        procedure
            ->blame("this procedure `{}` does not accept the passed environment `{}: {}` (coerce checked against `{}`)",
                    procedure, environment, environment->type(), e)
            .bail();

    assert(isa_closure_type(clos_t) && "closures must be packed into a closure type");
    auto [code_t, env_t] = clos_t->projs<2>();

    // apart from the first component, the procedure has to agree with the code of the closure type
    auto code_pi = Pi::isa_cn(code_t);
    assert(code_pi && code_pi->num_doms() == 2 && "code of a closure type should have arity 2");
    auto a_clos = code_pi->dom(2, 1);
    auto a_proc = procedure_arg_type(procedure_pi, env);
    if (!Check::alpha<Check::T>(a_proc, a_clos))
        procedure
            ->blame(
                "the argument type `{}` of procedure `{}` does not match the argument type `{}` of closure type `{}`",
                a_proc, procedure, a_clos, clos_t)
            .bail();

    w.log().d("casting {}:{} to code_t {}", procedure->type(), procedure->type()->unfold_type(), code_t);
    w.log().d("casting {}:{} to env_t {}", env->type(), env->type()->unfold_type(), env_t);
    return w.tuple({w.call<clos::unsafe_cast>(code_t, procedure), w.call<clos::unsafe_cast>(env_t, env)});
}

inline const Def* closure_apply(const Def* clos, const Def* arg) {
    auto& w = clos->world();
    assert(isa_closure_type(clos->type()) && "only closures can be applied as closures");
    auto [proc, env] = clos->projs<2>();

    auto code_pi = Pi::isa_cn(proc->type());
    assert(code_pi && code_pi->num_doms() == 2 && "code of a closure should have arity 2");
    auto [self_t, a_clos] = code_pi->doms<2>();
    if (!Check::alpha<Check::T>(self_t, clos->type()))
        clos->blame("the type `{}` of closure `{}` does not match the self type `{}` of its code", clos->type(), clos,
                    self_t)
            .bail();
    auto a = Check::coerce(a_clos, arg);
    if (!a)
        clos->blame("closure `{}` does not accept argument `{}: {}`, expected `{}`", clos, arg, arg->type(), a_clos)
            .bail();

    return w.app(proc, {clos, a});
}

inline const std::pair<const Def*, const Def*> isa_closure_packing(const Tuple* tuple) {
    if (tuple->num_ops() != 2) return {};
    auto [c, e] = tuple->projs<2>();
    auto code   = Axm::isa<clos::unsafe_cast>(c);
    auto env    = Axm::isa<clos::unsafe_cast>(e);
    if (code && env && env->type() == tuple->world().annex<clos::Env>()) return {code->arg(), env->arg()};
    return {};
}

inline std::pair<const Def*, const Def*> isa_closure_call(const App* app) {
    if (app->num_args() != 2) return {};
    auto [c, a] = app->args<2>();
    if (isa_closure_type(c->type())) return {c, a};
    return {};
}

class AbsClosElim : public RWPhase {
public:
    AbsClosElim(World& world, flags_t annex)
        : RWPhase(world, annex) {}

private:
    const Def* rewrite_env_type(Lam*);
    Lam* rewrite_procedure(Lam*);

    void analyze_visit(const Def* def, DefSet& done) {
        if (auto i = done.insert(def); !i.second) return;

        // a procedure's type cannot carry anno::captured_ret, so its environment slots are recorded here
        if (auto ano = Axm::isa(anno::absclos, def))
            if (auto clos = ano->arg()->isa<App>()) { // a self-recursive repack is no App
                auto old_proc = clos->callee()->as_mut<Lam>();
                auto old_env  = clos->arg();

                if (old_env->num_projs() <= 1) {
                    // for single element environment 0 means the entire environment, not the first projection
                    if (Axm::isa(anno::captured_ret, old_env)) retslots_[old_proc].set(0);
                } else {
                    auto n = old_env->num_projs();
                    for (size_t i = 0; i < n; i++)
                        if (Axm::isa(anno::captured_ret, old_env->proj(n, i))) retslots_[old_proc].set(i);
                }
            }

        for (auto d : def->deps())
            analyze_visit(d, done);
    }

    bool analyze(void) override {
        DefSet done{};
        for (auto root : old_world().externals().muts())
            analyze_visit(root, done);
        return false;
    }

    const Def* create_closure(Axm::IsA<anno, App> a) {
        auto clos_t = rewrite(a->type());

        if (auto it = selfclos_.find(a->arg()); it != selfclos_.end()) {
            auto [proc, env] = it->second->projs<2>();
            return closure_pack(proc, env, clos_t);
        }

        auto app = a->arg()->isa<App>();

        if (!app) a->blame("unexpected shape under `clos.anno.absclos`").bail();

        auto old_proc    = app->callee()->as_mut<Lam>();
        auto new_proc    = rewrite_procedure(old_proc);
        auto environment = rewrite(app->arg());
        assert(Pi::isa_cn(a->type()->as<Pi>()) && "the Pi type of a closure should be a Cn");
        return closure_pack(new_proc, environment, clos_t);
    }

    const Def* rewrite_imm_App(const App* app) override {
        if (auto a = Axm::isa<anno>(app)) {
            bool is_native = driver().is_loaded("x86") || driver().is_loaded("arm");
            if (is_native && Axm::isa(anno::captured_ret, app)) return rewrite(app->arg());
            if (!Axm::isa(anno::absclos, app))
                app->blame("only the `clos.anno.absclos` annotation should have survived").bail();
            return create_closure(a);
        }

        auto new_arg    = rewrite_arg(app);
        auto new_callee = rewrite_callee(app->callee());

        if (isa_closure_type(new_callee->type())) return closure_apply(new_callee, new_arg);

        return new_world().app(new_callee, new_arg);
    }

    // The targets of a branch `(a, b)#i x` stay basic blocks: every closure among them is wrapped in a block that
    // applies it. The tuple is rebuilt here, as rewrite() may share it with a first-class use whose closures must stay.
    const Def* rewrite_callee(const Def* callee) {
        auto extract = callee->isa<Extract>();
        auto tuple   = extract ? extract->tuple()->isa<Tuple>() : nullptr;
        if (!tuple) return rewrite(callee);

        auto& w      = new_world();
        auto targets = DefVec{tuple->num_ops(), [&](size_t i) { return rewrite_target(tuple->op(i)); }};
        return w.extract(w.tuple(targets), rewrite(extract->index()));
    }

    const Def* rewrite_target(const Def* target) { return closure2block(rewrite_callee(target), target); }

    // The return continuation of a returning callee stays a raw Cn, so a closure passed there is wrapped in a block.
    const Def* rewrite_arg(const App* app) {
        if (!Pi::isa_returning(app->callee_type())) return rewrite(app->arg());

        auto n      = app->num_args();
        auto args   = DefVec{n, [&](size_t i) { return rewrite(app->arg(n, i)); }};
        args.back() = closure2block(args.back(), app->arg(n, n - 1));
        return new_world().tuple(args);
    }

    const Def* closure2block(const Def* clos, const Def* old_def) {
        auto clos_t = isa_closure_type(clos->type());
        if (!clos_t) return clos;

        auto block = new_world().mut_con(Pi::isa_cn(clos_t->op(0))->dom(2, 1));
        block->set(old_def->dbg_key());
        block->debug_prefix("eta_");
        return block->set(false, closure_apply(clos, block->var()));
    }

    // Every Cn becomes a closure type, except the type of a lam and the return continuation in its domain.
    const Def* conv_dom_pos(const Def* d, bool is_ret) {
        if (auto pi = Pi::isa_cn(d); pi && is_ret) return new_world().cn(conv_dom(pi));
        return rewrite(d);
    }
    const Def* conv_dom(const Pi* pi) {
        if (!Pi::isa_returning(pi)) return rewrite(pi->dom());

        auto& w  = new_world();
        auto dom = pi->dom();
        auto n   = pi->num_doms();

        if (n == 1) return conv_dom_pos(dom, true);

        assert(dom->isa<Sigma>() && "the domain of a returning Cn should be a Sigma"); // TODO: a Pack domain

        if (auto tel = dom->isa_mut<Sigma>()) {
            // FIXME: type_pending is dangerous here
            auto new_sig = w.mut_sigma(w.type_pending(), n);
            push();
            bind_old(tel->has_var());
            bind_new(new_sig->var()->isa<Var>());
            if (auto v = tel->has_var()) map(v, new_sig->var());
            for (size_t i = 0; i < n; i++)
                new_sig->set(i, conv_dom_pos(tel->op(i), i == n - 1));
            pop();
            return new_sig;
        }

        return w.sigma(DefVec{n, [&](auto i) { return conv_dom_pos(pi->dom(n, i), i == n - 1); }});
    }

    const Def* rewrite_mut_Pi(Pi* pi) final {
        if (Pi::isa_cn(pi)) return closure_type(conv_dom(pi));
        return RWPhase::rewrite_mut_Pi(pi);
    }

    const Def* rewrite_imm_Pi(const Pi* pi) final {
        if (Pi::isa_cn(pi)) return closure_type(conv_dom(pi));
        return RWPhase::rewrite_imm_Pi(pi);
    }

    const Def* rewrite_mut_Lam(Lam* d) final {
        if (!Pi::isa_cn(d->type())) d->blame("reachable mut lam should be continuations!").bail();

        auto old_pi = d->type();
        auto new_pi = new_world().cn(conv_dom(old_pi), old_pi->is_implicit());

        return rewrite_stub(d, new_world().mut_lam(new_pi));
    }

private:
    DefMap<Lam*> procedures_;
    Def2Def selfclos_;
    LamMap<fe::Bitset> retslots_;
};

} // namespace mim::plug::clos
