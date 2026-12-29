#pragma once

#include <functional>

#include <mim/capture.h>
#include <mim/tuple.h>
#include <mim/world.h>

namespace mim::plug::clos {

/// Names further Def%s that are captured as a whole instead of by the vars they are computed from.
/// It is never asked for a Var or an extraction of one.
using IsAtom = std::function<bool(const Def*)>;

/// The Var that @p def is or extracts from, if any.
inline const Var* isa_root_var(const Def* def) {
    while (auto ex = def->isa<Extract>())
        def = ex->tuple();
    return def->isa<Var>();
}

class FVAnalysis {
public:
    FVAnalysis(IsAtom is_atom = {})
        : is_atom_(std::move(is_atom)) {}

    /// The free Var%s, Var projections, and atoms of @p def.
    /// A tuple stands for its projections if all of them are free vars.
    DefSet free_vars(const Def* def) const {
        auto take = [this](const Def* d) {
            if (!isa_root_var(d)) return is_atom_ && is_atom_(d);
            auto tuple = isa_proj(d);
            return d->isa<Var>() || (tuple && !is_big(tuple));
        };
        return merge(captures(def, take, [](const Def* d, auto& todo) { todo.push(d->deps()); }));
    }

    /// free_vars() in post-order of a walk over @p root, so each comes after the members its type mentions.
    DefVec sorted_free_vars(const Def* root) const {
        auto fvs = free_vars(root);
        DefSet done;
        DefVec res;
        topo_visit(root, fvs, done, res);
        assert(res.size() == fvs.size() && "every free var must be reachable from root");
        return res;
    }

    /// Does @p fvs contain a tuple that @p def projects from?
    static bool is_covered(const Def* def, const DefSet& fvs) {
        for (auto tuple = isa_proj(def); tuple; tuple = isa_proj(tuple))
            if (fvs.contains(tuple)) return true;
        return false;
    }

private:
    /// The tuple that @p def projects from by a literal index, if any; a dynamic index is something used itself.
    static const Def* isa_proj(const Def* def) {
        auto ex = def->isa<Extract>();
        return ex && Lit::isa(ex->index()) ? ex->tuple() : nullptr;
    }

    /// Is @p tuple an array that is too big to be captured by its elements?
    static bool is_big(const Def* tuple) { return tuple->num_tprojs() == 1; }

    static DefSet merge(const DefVec& defs) {
        auto fvs   = DefSet();
        auto projs = DefMap<size_t>(); // tuple ↦ number of its projections in fvs
        auto todo  = fe::BFSWorklist<DefSet&>(fvs);
        todo.push(defs);
        while (!todo.empty()) {
            auto def   = todo.pop();
            auto tuple = isa_root_var(def) ? isa_proj(def) : nullptr;
            if (!tuple || ++projs[tuple] != tuple->num_tprojs()) continue;
            for (auto t = isa_proj(tuple); t && is_big(t); t = isa_proj(tuple))
                tuple = t;
            todo.push(tuple);
        }

        auto res = DefSet();
        for (auto def : fvs)
            if (!is_covered(def, fvs)) res.emplace(def);
        return res;
    }

    static void topo_visit(const Def* def, const DefSet& fvs, DefSet& done, DefVec& res) {
        if (res.size() == fvs.size() || def->is_closed() || !done.insert(def).second) return;
        if (fvs.contains(def)) {
            topo_visit(def->type(), fvs, done, res);
            res.emplace_back(def);
            return;
        }
        for (auto d : def->deps())
            topo_visit(d, fvs, done, res);
    }

    IsAtom is_atom_;
};

} // namespace mim::plug::clos
