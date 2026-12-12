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
            auto body   = sink(dispatch, sieve);
            return {filter, body};
        }
    }
    return RWPhase::rewrite_filter_body(old_lam, new_lam);
}

const Def* SinkArgs::sink(const Dispatch& dispatch, const Sieve& sieve) {
    auto& w   = new_world();
    auto n    = sieve.num_old();
    auto m    = sieve.num_new();
    auto args = DefVec(n, [&](size_t i) { return rewrite(dispatch.arg(n, i)); });
    auto mems = sieve.gather(args);
    auto dom  = DefVec(m, [&](size_t j) { return mems[j]->type(); });
    auto ops  = [&](Lam* lam) {
        return DefVec(n, [&](size_t i) {
            auto j = sieve[i];
            return j == Sieve::Gone ? args[i] : lam->var(m, j);
        });
    };

    auto targets = DefVec(dispatch.num_targets(), [&](size_t t) -> const Def* {
        auto target = dispatch.target(t);
        if (auto lam = target->isa_mut<Lam>(); lam && lam->is_set() && is_private(lam, dispatch)) {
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
    return w.app(w.extract(w.tuple(targets), rewrite(dispatch.index())), mems);
}

bool SinkArgs::is_private(const Lam* lam, const Dispatch& dispatch) const {
    auto only = [this](const Def* def, const Def* user) {
        return std::ranges::all_of(uses_[def], [user](Use use) { return use.def() == user; });
    };
    return only(lam, dispatch.tuple()) && only(dispatch.tuple(), dispatch.extract())
        && only(dispatch.extract(), dispatch.app());
}

} // namespace mim::plug::mem::phase
