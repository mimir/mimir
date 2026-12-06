#include "mim/plug/mach/subst.h"

namespace mim::plug::mach {

const Def* Subst::rewrite(const Def* def) {
    if (target().is_mem(def)) return m_;
    if (auto new_def = fe::lookup(*map_, def)) return new_def;
    // The rebuilt Lam appends φs to its Var, so a use of the whole old Var - e.g. after η-reduction - takes its prefix.
    if (auto var = def->isa<Var>())
        if (auto lam = var->binder()->isa_mut<Lam>(); lam && live().block(lam)) {
            auto new_lam = fresh(lam);
            auto n = lam->num_vars(), new_n = new_lam->num_vars();
            return world().tuple(DefVec(n, [&](size_t i) -> const Def* {
                auto p = lam->var(n, i);
                if (target().is_mem(p)) return m_;
                if (auto new_p = fe::lookup(*map_, p); new_p && p != var) return new_p;
                return new_lam->var(new_n, i);
            }));
        }
    if (auto app = def->isa<App>(); app && target().prev_mem(app)) unavailable(def);
    return BlockRewriter::rewrite(def);
}

} // namespace mim::plug::mach
