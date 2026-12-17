#include "mim/plug/clos2/phase/hoist_up.h"

#include <fe/vector.h>

#include <mim/def.h>
#include <mim/phase.h>

using namespace mim;
using namespace mim::plug;
using namespace mim::plug::clos2;

// annotate a 'abstract' closure for later phases
static const Def* annotate(const Def* def, anno a) {
    auto& w = def->world();
    return w.call(a, def);
}

// post processing of the free vars / environment
static DefVec annotate_environment(const DefVec& fvs, DefVec environment) {
    if (fvs.size() == 0) return environment;

    for (size_t i = 0; i < fvs.size(); i++) {
        auto f  = fvs[i];
        auto nf = environment[i];
        if (is_memop_res(f)) continue; // a memop result is never a return continuation
        auto v = f->isa<Extract>() ? EXAnalysis::getVarOfExt(f->isa<Extract>()) : f->as<Var>();
        assert(v && "The used free var analysis should only collect vars, extracts of vars and memop results");
        auto n = v->num_projs();

        // detect return continuations and annotate them as captured return continuation.
        // note that the only captured return continuations that can be captured are already
        // in their own slot in the environment. hoistup unpeel Var if needed to achive this.
        if (Pi::isa_returning(v->binder()->type()) && f == v->proj(n, n - 1))
            environment[i] = annotate(nf, anno::captured_ret);
    }

    return environment;
}

const Def* HoistUp::hoistUp(const Lam* lam) {
    auto& w = new_world();

    auto fvset = fvana_.free_vars(lam);
    auto fvs   = DefVec{fvset.begin(), fvset.end()};
    // this ensures that we rewrite/set ops in the correct order in the procedure type (for dependent types) TODO: this
    // is a bad idea, it should not depend on the gid's
    std::ranges::sort(fvs, GIDLt<const Def*>());

    auto unpeeled = fe::Vector<const Var*>{};
    auto mems     = DefVec{};
    { // unpeel vars with a return continuation or a memory, and drop captured memories.
        auto expanded_fvs = DefVec{};
        auto add          = [&](const Def* f) {
            if (Axm::isa<mem::M>(f->type()))
                mems.emplace_back(f);
            else
                expanded_fvs.emplace_back(f);
        };
        for (auto f : fvs) {
            if (auto v = f->isa<Var>();
                v && v->num_projs() > 1 && (Lam::isa_mut_returning(v->binder()) || mem::has_mem_ty(v->type()))) {
                auto n = v->num_projs();
                unpeeled.emplace_back(v);
                for (size_t i = 0; i < n; i++)
                    add(v->proj(n, i));
            } else
                add(f);
        }
        fvs = std::move(expanded_fvs);
    }

    for (auto f : fvs)
        if (mem::has_mem_ty(f->type())) lam->blame("`{}` captures the memory `{}` of its creator", lam, f).bail();

    auto environment = DefVec{fvs.size(), [&](auto i) { return rewrite(fvs[i]); }};

    if (auto env_t = w.tuple(environment)->type(); env_t->type() != w.type())
        lam->blame("{} captures a type, which closures must not (assumption 7 in clos2.mim)", lam).bail();

    log().d("hoistUp {}, free vars {} vs {}", lam, fvs, lam->free_vars());

    // we want to reuse the procedure (outerlam) if it was already created.
    // we cannot use the map/lookup machinery for this because we might have to use anoter environment in different
    // places.
    if (auto it = outerlams_.find(lam); it != outerlams_.end()) {
        if (w.tuple(environment) != it->second->var())
            environment = annotate_environment(fvs, environment); // annotate only for non self recursive calls
        return annotate(w.app(it->second, environment), anno::absclos);
    }

    // create pi for outer lambda
    auto outer_pi = w.mut_pi(w.type_pending(), false);

    // first set domain
    // if sig is closed or the environment has only one element we can skip the rewrite in else and just use the type of
    // that
    if (auto sig = w.tuple(environment)->type(); environment.size() == 1 || sig->is_closed()) {
        if (environment.size() == 1)
            assert(sig->is_closed()); // all free vars are in the environment, thus size 1 implies closed
        outer_pi->set_dom(sig);       // sig is environment->type() or a closed sigma type
    } else {
        // we have to create a type for environment where the dependency of entries on each other is correctly set.
        // this is also why we sorted the fvs at the start
        auto outer_sig = w.mut_sigma(w.type_pending(), fvs.size());
        auto subst     = Rewriter(w);
        for (size_t i = 0; i < fvs.size(); i++) {
            outer_sig->set(i, subst.rewrite(environment[i]->type()));
            subst.map(environment[i], outer_sig->var(fvs.size(), i));
        }

        // note: this assert should always be the case as any var that can be referenced inside sig should be also in
        // fvs and thus also in the environment. which means thatthe above subst should always have rewritten something
        // resulting in outer_sig being mutable and not immutabilizable.
        assert(!outer_sig->is_immutabilizable());

        outer_pi->set_dom(outer_sig);
    }

    // rewrite codom then substitue free vars
    auto wrong_inner_pi = rewrite(lam->type())->as<Pi>();
    const Pi* codom;
    { // scope this to throw away the Rewriter directly afterwards
        auto subst = Rewriter(w);
        auto n     = outer_pi->var();

        if (environment.size() == 1)
            subst.map(environment[0], n);
        else {
            assert(n->num_projs() == environment.size()
                   && "the environment and the outer_pi->var() should have the same arity");

            for (size_t i = 0; i < environment.size(); i++)
                subst.map(environment[i], n->proj(n->num_projs(), i));
        }

        codom = subst.rewrite(wrong_inner_pi)->as<Pi>();
    }
    outer_pi->set_codom(codom);

    // create outer lam
    auto outer_lam = w.mut_lam(outer_pi);

    // now we can create the inner_lam
    auto inner_pi  = outer_pi->reduce_codom(outer_lam->var())->as<Pi>();
    auto inner_lam = w.mut_lam(inner_pi);

    // set dbg keys
    inner_lam->set(lam->sym());
    outer_lam->set(lam->sym());
    outer_lam->set(false, inner_lam); // false filter because we dont want to just insert the environment back in

    // set argument dbg keys
    if (auto mut = lam->isa_mut<Lam>()) {
        if (mut->num_doms() == 1)
            inner_lam->var()->set(mut->var()->dbg_key());
        else {
            assert(mut->num_doms() == inner_lam->num_doms() && "inner_lam and lam should have the same num_doms()");

            for (size_t i = 0; i < inner_lam->num_doms(); i++)
                inner_lam->var(inner_lam->num_doms(), i)->set(mut->var(mut->num_doms(), i)->dbg_key());
        }
    }

    // we perform the rewrite of the body after the map/lookup scope of the free vars was destroyed.
    // the rewrite is being done in finalize. thus we have to add {lam, fvs} to the worklist.
    // the actual new lam can be obtained there by the outerlams_ map.
    worklist_.emplace(lam, fvs, std::move(mems), std::move(unpeeled));
    outerlams_[lam] = outer_lam;

    log().d("hoistup {} ~> {}:{} with free vars {}", lam, outer_lam, outer_lam->type(), outer_lam->free_vars());

    // this checks that the type is now closed
    if (!outer_lam->type()->is_closed())
        outer_lam->blame("outer_lam's type is not closed, has free vars {}", outer_lam->type()->free_vars()).bail();

    return annotate(w.app(outer_lam, annotate_environment(fvs, environment)), anno::absclos);
}

void HoistUp::finalize() {
    while (!worklist_.empty()) {
        auto stub = worklist_.front();
        worklist_.pop();

        auto& w         = new_world();
        const auto& lam = stub.lam;
        const auto& fvs = stub.fvs;

        const auto outer_lam = outerlams_.at(lam);
        const auto inner_lam = outer_lam->body()->as_mut<Lam>();

        log().d("finalize {}", lam);

        // create a scope that binds anything that contains the passed environment, the var of the inner lambda or the
        // free vars thus pop will drop anything that contains any of those making sure that they will not be leaked to
        // the next finalize loop.
        push(lam->free_vars());
        bind_old(lam->has_var());
        bind_new(outer_lam->var()->isa<Var>());
        bind_new(inner_lam->var()->isa<Var>());

        auto env = outer_lam->var();
        env->set("env");
        assert((fvs.size() == 1 || env->num_projs() == fvs.size()) && "env and fvs should agree on their arity");

        for (size_t i = 0; i < fvs.size(); i++) {
            auto f = fvs[i];
            auto e = fvs.size() == 1 ? env : env->proj(fvs.size(), i);
            e->set(f->sym());
            map(f, e);
            log().d("mapping {} to {}", f, e);
        }

        if (!stub.mems.empty()) {
            auto m = mem::mem_var(inner_lam);
            if (!m) lam->blame("{} captures a memory but has none of its own", lam).bail();
            for (auto f : stub.mems) {
                map(f, m);
                log().d("mapping captured memory {} to {}", f, m);
            }
        }

        // every component of an unpeeled var is mapped by now
        for (auto v : stub.unpeeled) {
            auto n = v->num_projs();
            auto e = w.tuple(DefVec{n, [&](size_t j) { return rewrite(v->proj(n, j)); }});
            map(v, e);
            log().d("mapping {} to {}", v, e);
        }

        if (auto v = lam->has_var()) {
            auto n = inner_lam->var();
            map(v, n);
            log().d("mapping mut var {} to {}", v, n);
        }

        auto body = rewrite(lam->body());
        log().d("rewrote body of {}", lam);
        inner_lam->set(rewrite(lam->filter()), body);

        pop();

        // this checks that the body doesnt contain free vars
        if (!outer_lam->is_closed())
            outer_lam->blame("outer_lam is not closed, has free vars {}", outer_lam->free_vars()).bail();
    }
}
