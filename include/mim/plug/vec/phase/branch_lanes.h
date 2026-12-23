#pragma once

#include <mim/phase/ds2cps.h>

#include "mim/plug/vec/vec.h"

namespace mim::plug::vec {

/// Lowers a `vec.pmzip` to one branch for each lane of which it is unknown whether it runs.
/// Such a lane needs a continuation of its own, so this is only possible while DS2CPS::liftable.
class BranchLanes : public DS2CPS {
public:
    using DS2CPS::DS2CPS;

protected:
    /// The result of the old_world() @p zip with a known number of lanes.
    const Def* branch(Axm::IsA<pmzip, App> zip) {
        auto& w   = new_world();
        auto z    = PMZip(zip);
        auto n    = size_t(*z.n);
        auto type = Axm::isa<core::M>(zip->type()) ? nullptr : zip->type()->proj(2, 1);
        auto mem  = rewrite(z.mem);
        auto res  = DefVec();
        for (size_t i = 0; i != n; ++i) {
            auto t = type ? type->proj(n, i) : nullptr;
            if (z.pred->proj(n, i) == old_world().lit_ff()) {
                if (t) res.emplace_back(w.bot(rewrite(t)));
                continue;
            }
            auto k = rewrite(branch(z, i, t));
            auto r = lift(k, {mem}, k->type()->as<Pi>()->ret_dom());
            mem    = t ? r->proj(2, 0) : r;
            if (t) res.emplace_back(r->proj(2, 1));
        }
        return type ? w.tuple({mem, w.tuple(res)}) : mem;
    }

private:
    /// `con lane (m, ret) = (ret (m, ⊥), ret (f m xs))#active` for the @p i-th lane of @p z with a value of type @p t.
    Lam* branch(const PMZip& z, size_t i, const Def* t) {
        auto& w     = old_world();
        auto M      = z.mem->type();
        auto res    = w.mut_con({M, w.cn(t ? w.sigma({M, t}) : M)})->set("lane")->set_filter(true);
        auto [m, k] = res->vars<2>();
        auto on     = w.mut_con(M)->set("on")->set_filter(false);
        auto off    = w.mut_con(M)->set("off")->set_filter(false);
        on->app(false, k, w.app(w.app(z.f, on->var()), z.lane(i)));
        off->app(false, k, t ? w.tuple({off->var(), w.bot(t)}) : off->var());
        return res->set_body(w.app(w.select(z.pred->proj(*z.n, i), on, off), m))->as_mut<Lam>();
    }
};

} // namespace mim::plug::vec
