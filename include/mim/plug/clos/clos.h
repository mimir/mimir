#pragma once

#include <mim/driver.h>
#include <mim/rewrite.h>
#include <mim/world.h>

#include "mim/plug/clos/autogen.h"

namespace mim::plug::clos {

/// Does a first-class value of the `Cn` type @p pi become a closure?
/// A native backend represents one that never returns itself (`mach.cont`), and so every return continuation.
inline bool needs_closure(const Pi* pi) { return Pi::isa_returning(pi) || !pi->world().driver().isa_target(); }

/// The Lam whose return continuation @p def is, if any.
inline Lam* isa_ret_var(const Def* def) {
    if (auto var = Var::isa_tproj(def).first)
        if (auto lam = Lam::isa_mut_returning(var->binder()); lam && lam->ret_var() == def) return lam;
    return nullptr;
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
