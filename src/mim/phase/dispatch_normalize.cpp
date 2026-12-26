#include "mim/phase/dispatch_normalize.h"

#include "mim/lam.h"

namespace mim {

std::array<const Def*, 2> DispatchNormalize::rewrite_filter_body(Lam* old_lam, Lam* new_lam) {
    auto [filter, body] = RWPhase::rewrite_filter_body(old_lam, new_lam);
    auto& w             = new_world();
    if (auto dispatch = Dispatch(body)) {
        if (auto callee = normalize(dispatch); callee != dispatch.callee()) body = w.app(callee, dispatch.arg());
    } else if (auto app = body->isa<App>(); app && Pi::isa_returning(app->callee_type())) {
        auto args = app->args();
        if (Switch(args.back())) {
            args.back() = eta_expand(args.back());
            body        = w.app(app->callee(), args);
        }
    }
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
