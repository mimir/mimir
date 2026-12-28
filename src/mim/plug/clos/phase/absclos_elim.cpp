#include "mim/plug/clos/phase/absclos_elim.h"

#include <mim/def.h>
#include <mim/phase.h>

using namespace mim;
using namespace mim::plug;
using namespace mim::plug::clos;

const Def* AbsClosElim::rewrite_env_type(Lam* old_proc) {
    auto old_env_type = old_proc->dom();
    // fallback if not using the native backends
    if (!driver().is_loaded("x86") && !driver().is_loaded("arm")) return rewrite(old_env_type);

    auto it = retslots_.find(old_proc);
    // shortcut if no captured return continuation was found
    if (it == retslots_.end() || it->second.none()) return rewrite(old_env_type);
    const auto& retslot = it->second;

    // rebuild the environment type of the old_proc procedure, but keep raw Cn where retslot of old_proc is set

    if (auto sig = old_env_type->isa_mut<Sigma>()) {
        auto n       = sig->num_projs();
        auto new_sig = new_world().mut_sigma(sig->type(), n);
        push();
        bind_old(sig->var()->as<Var>());
        bind_new(new_sig->var()->as<Var>());
        map(sig->var()->as<Var>(), new_sig->var());
        for (size_t i = 0; i < n; i++) {
            auto v = sig->proj(n, i);
            const Def* n;
            if (retslot.test(i))
                if (auto pi = v->isa_mut<Pi>())
                    n = RWPhase::rewrite_mut_Pi(pi);
                else
                    n = RWPhase::rewrite_imm_Pi(v->as<Pi>());
            else
                n = rewrite(v);
            new_sig->set(i, n);
        }
        pop();
        return new_sig;
    } else if (auto sig = old_env_type->isa<Sigma>()) {
        auto n = sig->num_projs();
        return new_world().sigma(DefVec{n, [&](size_t i) {
                                            auto v = sig->proj(n, i);
                                            if (!retslot.test(i)) return rewrite(v);
                                            if (auto pi = v->isa_mut<Pi>())
                                                return RWPhase::rewrite_mut_Pi(pi);
                                            else
                                                return RWPhase::rewrite_imm_Pi(v->as<Pi>());
                                        }});
    } else if (auto arr = old_env_type->isa<Arr>()) {
        return new_world().sigma(DefVec{arr->num_projs(), [&](size_t i) {
                                            if (!retslot.test(i)) return rewrite(arr->body());
                                            if (auto pi = arr->body()->isa_mut<Pi>())
                                                return RWPhase::rewrite_mut_Pi(pi);
                                            else
                                                return RWPhase::rewrite_imm_Pi(arr->body()->as<Pi>());
                                        }});
    } else {
        auto pi = Pi::isa_cn(old_env_type);
        assert(pi && "should be a single slot capture of type Cn");
        assert(retslot.test(0));
        if (auto mpi = pi->isa_mut<Pi>())
            return RWPhase::rewrite_mut_Pi(mpi);
        else
            return RWPhase::rewrite_imm_Pi(pi);
    }
}

Lam* AbsClosElim::rewrite_procedure(Lam* old_proc) {
    auto& w      = new_world();
    auto old_lam = old_proc->body()->as<Lam>();

    if (auto it = procedures_.find(old_proc); it != procedures_.end()) return it->second;

    push();
    bind_old(old_proc->has_var());
    bind_old(old_lam->has_var());

    auto dom_type = rewrite(old_proc->type()->type()); // FIXME: find a nicer way to get the sort
    auto dom      = w.mut_sigma(dom_type, 2);
    bind_new(dom->var()->isa<Var>());
    // TODO: drop the name; the dumper handles unnamed recursive Sigmas
    dom->set("procedure_dom");
    auto env_type = rewrite_env_type(old_proc);
    dom->set(0, w.sigma({w.cn(dom), env_type}));
    dom->var(2, 0)->set("clos");
    if (auto v = old_proc->has_var()) map(v, dom->var(2, 0)->proj(2, 1));
    dom->set(1, conv_dom(old_lam->type()));
    dom->var(2, 1)->set("arg");
    pop();

    // a fresh scope drops the mapping of old_proc's var into dom
    push();
    bind_old(old_proc->has_var());
    bind_old(old_lam->has_var());

    auto proc = w.mut_con(dom);
    proc->set(old_proc->dbg_key());
    bind_new(proc->var()->isa<Var>());

    // TODO: use map(), as proc is closed and its mapping would fall through to the root scope
    procedures_[old_proc] = proc;
    selfclos_[old_lam]    = proc->var(2, 0);

    {
        auto [c, a] = proc->vars<2>();
        auto [p, e] = c->projs<2>();
        a->set("arg");
        p->set(old_proc->sym());
        e->set(old_proc->var()->sym());
        if (old_proc->num_vars() > 1) {
            auto num_vars = old_proc->num_vars();
            assert(e->num_projs() == num_vars
                   && "the size of the environment should be preserved in rewriting the procedure");
            for (size_t i = 0; i < old_proc->num_vars(); i++)
                e->proj(num_vars, i)->set(old_proc->var(num_vars, i)->sym());
        }
    }

    if (auto v = old_proc->has_var()) map(v, proc->var(2, 0)->proj(2, 1));
    if (auto v = old_lam->has_var()) map(v, proc->var(2, 1));
    proc->set(rewrite(old_lam->filter()), rewrite(old_lam->body()));
    pop();

    if (auto fvs = proc->type()->free_vars(); fvs.size() != 0)
        proc->blame("the type of this procedure is not closed, has free vars `{}`", fvs).bail();
    if (auto fvs = proc->free_vars(); fvs.size() != 0) {
        for (auto v : fvs)
            log().w("fv {} has binder {}", v, v->binder());
        proc->blame("the procedure is not closed, has free vars `{}`", fvs).bail();
    }

    return proc;
}
