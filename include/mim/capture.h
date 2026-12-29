#pragma once

#include <concepts>

#include <fe/worklist.h>

#include "mim/lam.h"

namespace mim {

/// What @p root uses but does not define: the largest Def%s that @p take accepts and that are free in @p root.
/// A Def is *free* in a mutable if it only depends on Var%s that are; an immutable binds nothing.
/// Any other Def is up to @p expand `(def, todo)`, which pushes what the walk goes on with, e.g. Def::deps.
/// What the type of a taken Def uses is used, too.
/// If @p known already tells what a Lam other than @p root uses, that stands for it.
DefVec captures(const Def* root, std::predicate<const Def*> auto take, auto expand, const LamMap<DefVec>& known = {}) {
    auto step = [&](const Def* def, auto& todo) {
        auto lam = def != root ? def->isa_mut<Lam>() : nullptr;
        if (auto uses = lam ? fe::lookup(known, lam) : nullptr)
            todo.push(*uses);
        else
            expand(def, todo);
    };

    auto res = DefVec();
    // What is free in several mutables uses the same in each, so they share one worklist.
    auto free = fe::BFSWorklist<DefSet>{root};
    while (!free.empty()) {
        auto def = free.pop();
        if (def->is_closed()) continue;

        if (take(def)) {
            res.emplace_back(def);
            free.push(def->type());
        } else if (def->isa_mut()) {
            auto vars  = def->free_vars();
            auto bound = fe::BFSWorklist<DefSet>();
            step(def, bound);
            while (!bound.empty()) {
                auto d = bound.pop();
                if (d->has_free_vars_only_in(vars))
                    free.push(d);
                else
                    step(d, bound);
            }
        } else {
            expand(def, free);
        }
    }
    return res;
}

} // namespace mim
