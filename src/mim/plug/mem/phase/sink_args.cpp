#include "mim/plug/mem/phase/sink_args.h"

#include <mim/lam.h>

#include "mim/plug/mem/mem.h"

namespace mim::plug::mem::phase {

std::array<const Def*, 2> SinkArgs::rewrite_filter_body(Lam* old_lam, Lam* new_lam) {
    if (auto dispatch = Dispatch(old_lam->body())) {
        auto n     = dispatch.num_args();
        auto sieve = Sieve(n, [&](size_t i) { return isa_mem(dispatch.arg(n, i)); });
        if (!sieve.all()) {
            auto filter = rewrite(old_lam->filter());
            auto body   = sink(dispatch, sieve, DefVec(n, [&](size_t i) { return rewrite(dispatch.arg(n, i)); }));
            return {filter, body};
        }
    } else if (auto app = old_lam->body()->isa<App>(); app && Pi::isa_returning(app->callee_type())) {
        auto n = app->num_args();
        if (auto sw = Switch(app->arg(n, n - 1))) {
            auto ret   = sw.extract()->type()->as<Pi>();
            auto sieve = Sieve(ret->doms(), [](const Def* dom) { return Axm::isa<core::M>(dom); });
            if (!sieve.all()) {
                auto filter = rewrite(old_lam->filter());
                auto callee = rewrite(app->callee());
                auto args   = DefVec(n - 1, [&](size_t i) { return rewrite(app->arg(n, i)); });
                auto k      = new_world().mut_con(rewrite(ret->dom()))->set(sw.extract()->dbg());
                args.emplace_back(k->set(false, sink(sw, sieve, k->vars(sieve.num_old()))));
                return {filter, new_world().app(callee, args)};
            }
        }
    }
    return RWPhase::rewrite_filter_body(old_lam, new_lam);
}

const Def* SinkArgs::sink(const Switch& sw, const Sieve& sieve, Defs args) {
    auto& w   = new_world();
    auto n    = sieve.num_old();
    auto m    = sieve.num_new();
    auto mems = sieve.gather(args);
    auto dom  = DefVec(m, [&](size_t j) { return mems[j]->type(); });
    auto ops  = [&](Lam* lam) {
        return DefVec(n, [&](size_t i) {
            auto j = sieve[i];
            return j == Sieve::Gone ? args[i] : lam->var(m, j);
        });
    };

    auto targets = DefVec(sw.num_targets(), [&](size_t t) -> const Def* {
        auto target = sw.target(t);
        if (auto lam = target->isa_mut<Lam>(); lam && lam->is_set()) {
            if (auto stub = lookup(lam)) return stub; // the same target again
            auto stub = w.mut_con(dom)->set(lam->dbg());
            map(lam, stub);
            auto vs = ops(stub);
            for (size_t i = 0; i != n; ++i)
                map(lam->var(n, i), vs[i]);
            if (n > 1) map(lam->var(), w.tuple(vs));
            return stub->set(rewrite_filter_body(lam, stub));
        }
        auto wrapper = w.mut_con(dom)->set(target->dbg());
        return wrapper->app(false, rewrite(target), ops(wrapper));
    });

    profile_count("sink-args");
    invalidate();
    return w.app(w.extract(w.tuple(targets), rewrite(sw.index())), mems);
}

} // namespace mim::plug::mem::phase
