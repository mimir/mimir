#include "mim/phase/dispatch_normalize.h"

#include "mim/lam.h"

namespace mim {

std::array<const Def*, 2> DispatchNormalize::rewrite_filter_body(Lam* old_lam, Lam* new_lam) {
    auto [filter, body] = RWPhase::rewrite_filter_body(old_lam, new_lam);
    if (auto dispatch = Dispatch(body))
        if (auto callee = normalize(dispatch); callee != dispatch.callee())
            body = new_world().app(callee, dispatch.arg());
    return {filter, body};
}

const Def* DispatchNormalize::normalize(Switch sw) {
    auto& w      = new_world();
    auto targets = DefVec(sw.num_targets(), [&](size_t i) { return eta_expand(sw.target(i)); });

    auto callee = w.extract(w.tuple(targets), sw.index());
    if (callee != sw.extract()) log().d("dispatch-normalize: {} → {}", sw.extract(), callee);
    return callee;
}

const Def* DispatchNormalize::eta_expand(const Def* f) {
    if (f->isa_mut<Lam>()) return f;
    if (auto sw = Switch(f)) f = normalize(sw);
    auto& w     = new_world();
    auto target = w.mut_lam(f->type()->as<Pi>());
    w.sealer().keep(target); // a var-free target would become immutable again, but a branch needs a block of its own
    if (auto lam = f->isa<Lam>()) return target->set(lam->filter(), lam->body());
    target->set(f->dbg_key())->debug_prefix(std::string("eta_"));
    return target->app(true, f, target->var());
}

} // namespace mim
