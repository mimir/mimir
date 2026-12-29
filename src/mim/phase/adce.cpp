#include "mim/phase/adce.h"

namespace mim {

enum {
    Proxy_Dead, // proxy(var) <- var is optimistically assumed dead
};

/*
 * Analysis
 */

bool ADCE::Analysis::is_dead(const Def* var) const {
    auto l = lattice(var);
    return l && Proxy::isa<Proxy_Dead>(l);
}

DefVec ADCE::Analysis::join_args(const App*, Lam* lam, DefVec&) {
    return lam->tvars([&](const Def* var) -> const Def* {
        if (auto l = lattice(var)) return l;
        auto dead = proxy(var->type(), {var}, Proxy_Dead)->set(var->dbg_key());
        return lattice(var, dead), dead;
    });
}

void ADCE::Analysis::reach(const Proxy* proxy) {
    if (proxy->tag() == Proxy_Dead && pin(proxy->op(0))) log().d("live: {}", proxy->op(0));
}

/*
 * Transformation
 */

Sieve ADCE::keep(Lam* old_lam) {
    if (!old_lam->is_rewritable() || !old_lam->has_var()) return Sieve(old_lam->num_tvars());
    return Sieve(old_lam->tvars(), [this](const Def* var) { return !analysis_.is_dead(var); });
}

const Def* ADCE::dropped(Lam* old_lam, size_t i) { return new_world().bot(rewrite(old_lam->tdom(i))); }

} // namespace mim
