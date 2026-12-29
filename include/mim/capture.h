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
    auto res = DefVec();
    if (root->is_closed()) return res;

    auto taken = DefSet();
    // A free mutable has a scope of its own, as it may bind a Var that is free in the scope that reaches it.
    auto scopes = fe::BFSWorklist<DefSet>{root};
    while (!scopes.empty()) {
        auto scope = scopes.pop();
        auto free  = scope->free_vars();
        auto todo  = fe::BFSWorklist<DefSet>();
        if (scope->isa_mut())
            expand(scope, todo);
        else
            todo.push(scope);

        while (!todo.empty()) {
            auto def = todo.pop();
            if (def->is_closed()) continue;
            auto lam = def != root ? def->isa_mut<Lam>() : nullptr;
            if (auto uses = lam ? fe::lookup(known, lam) : nullptr) {
                todo.push(*uses);
                continue;
            }

            auto is_free = def->has_free_vars_only_in(free);
            if (is_free && take(def)) {
                if (taken.emplace(def).second) res.emplace_back(def);
                todo.push(def->type());
            } else if (is_free && def->isa_mut()) {
                scopes.push(def);
            } else {
                expand(def, todo);
            }
        }
    }
    return res;
}

} // namespace mim
