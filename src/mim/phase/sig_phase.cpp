#include "mim/phase/sig_phase.h"

namespace mim {

/*
 * SigPhase
 */

Lam* SigPhase::version(Lam* old_lam) {
    if (auto new_lam = fe::lookup(old2new_.left(), old_lam)) return new_lam;
    return build_lam(old_lam);
}

Lam* SigPhase::stub(Lam* old_lam, Defs new_doms) {
    invalidate();
    auto new_lam = new_world().mut_lam(new_doms, rewrite(old_lam->codom()))->set(old_lam->dbg_key());
    old2new_.insert(old_lam, new_lam);
    log().d("new signature: {} → {}", old_lam, new_lam);
    return new_lam;
}

const Def* SigPhase::call(const App* old_app, Lam* old_lam, Defs old_targs) {
    auto new_lam  = version(old_lam);
    auto new_args = build_args(old_app, old_lam, old_targs);
    return new_world().app(new_lam, new_args);
}

const Def* SigPhase::rewrite_imm_App(const App* old_app) {
    auto old_lam = old_app->callee()->isa_mut<Lam>();
    // The callee may only fold to a version in the new World, e.g. a branch whose condition becomes constant.
    if (!old_lam)
        if (auto new_lam = rewrite(old_app->callee())->isa_mut<Lam>()) old_lam = fe::lookup(old2new_.right(), new_lam);

    if (old_lam && has_version(old_lam)) return call(old_app, old_lam, old_app->targs());
    return RWPhase::rewrite_imm_App(old_app);
}

const Def* SigPhase::rewrite_imm_Var(const Var* var) {
    if (auto old_lam = var->binder()->isa_mut<Lam>(); old_lam && has_version(old_lam)) return var_of(old_lam);
    return RWPhase::rewrite_imm_Var(var);
}

const Def* SigPhase::rewrite_mut_Lam(Lam* old_lam) {
    return has_version(old_lam) ? version(old_lam) : RWPhase::rewrite_mut_Lam(old_lam);
}

/*
 * DropParams
 */

const Sieve& DropParams::sieve(Lam* old_lam) {
    if (auto s = fe::lookup(lam2sieve_, old_lam)) return *s;
    return lam2sieve_.emplace(old_lam, keep(old_lam)).first->second;
}

Lam* DropParams::build_lam(Lam* old_lam) {
    const auto& s = sieve(old_lam);
    auto new_lam  = stub(old_lam, rewrite(s.gather(old_lam->tdoms())));
    profile_count("params.dropped", s.num_old() - s.num_new());

    // The value of a dropped param may mention the kept ones.
    for (size_t j = 0, m = s.num_new(); j != m; ++j) {
        auto old_var = old_lam->tvar(s.new2old()[j]);
        map(old_var, new_lam->var(m, j)->set(old_var->dbg_key()));
    }
    map(old_lam->var(), var_of(old_lam));

    auto _ = enter(old_lam);
    new_lam->set(rewrite_filter_body(old_lam, new_lam));
    return new_lam;
}

const Def* DropParams::var_of(Lam* old_lam) {
    const auto& s = sieve(old_lam);
    auto new_lam  = version(old_lam);
    return new_world().tuple(DefVec(s.num_old(), [&](size_t i) {
        auto j = s[i];
        return j == Sieve::Gone ? dropped(old_lam, i) : new_lam->var(s.num_new(), j);
    }));
}

DefVec DropParams::build_args(const App*, Lam* old_lam, Defs old_targs) {
    return rewrite(sieve(old_lam).gather(old_targs));
}

} // namespace mim
