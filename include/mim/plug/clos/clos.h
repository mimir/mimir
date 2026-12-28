#pragma once

#include <fe/bitset.h>

#include <mim/rewrite.h>
#include <mim/world.h>

#include "mim/plug/clos/autogen.h"

namespace mim::plug::clos {

/// Which environment slots of each procedure hold a captured return continuation, as its type cannot say so.
using RetSlots = LamMap<fe::Bitset>;

/// Records the slots marked anno::captured_ret if @p def creates an abstract closure.
inline void collect_ret_slots(const Def* def, RetSlots& slots) {
    auto ano  = Axm::isa(anno::absclos, def);
    auto clos = ano ? ano->arg()->isa<App>() : nullptr; // a self-recursive repack is no App
    if (!clos) return;

    // a single capture is the environment itself
    auto env = clos->arg();
    auto n   = std::max(env->num_projs(), 1uz);
    for (size_t i = 0; i < n; i++)
        if (Axm::isa(anno::captured_ret, env->proj(n, i))) slots[clos->callee()->as_mut<Lam>()].set(i);
}

/// Rebuilds the type @p old_t of @p n values, where @p f `(i, t)` yields the new type of the i-th one.
const Def* rewrite_slots(Rewriter& rw, const Def* old_t, size_t n, auto f) {
    if (n == 1) return f(0, old_t);

    auto& w  = rw.world();
    auto tel = old_t->isa_mut<Sigma>();
    if (!tel) return w.sigma(DefVec{n, [&](size_t i) { return f(i, old_t->proj(n, i)); }});

    auto new_sig = w.mut_sigma(rw.rewrite(tel->type()), n);
    auto _       = rw.scoped();
    rw.bind(tel->has_var(), new_sig->var()->isa<Var>());
    if (auto v = tel->has_var()) rw.map(v, new_sig->var());
    for (size_t i = 0; i < n; i++)
        new_sig->set(i, f(i, tel->op(i)));
    return new_sig;
}

} // namespace mim::plug::clos
