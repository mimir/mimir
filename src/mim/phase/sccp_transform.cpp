#include "mim/phase/sccp.h"

namespace mim {

Sieve SCCP::keep(Lam* old_lam) {
    // Nothing is known about the Var of an unknown or a never called Lam.
    if (!abstracted(old_lam->var())) return Sieve(old_lam->num_tvars());
    return Sieve(old_lam->tvars(), [this](const Def* var) { return is_top(var); });
}

const Def* SCCP::dropped(Lam* old_lam, size_t i) { return rewrite(lattice(old_lam->tvar(i))); }

} // namespace mim
