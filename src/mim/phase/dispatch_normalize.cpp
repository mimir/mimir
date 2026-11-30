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
    if (f->isa<Lam>()) return f;
    if (auto sw = Switch(f)) f = normalize(sw);
    return Lam::eta_expand(f);
}

} // namespace mim
