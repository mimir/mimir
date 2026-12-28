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
            auto ex = d->isa<Extract>();
            return !ex || (Lit::isa(ex->index()) && !is_element(ex));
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

private:
    /// Is @p ex an element of an array that is too big to be captured by its elements?
    static bool is_element(const Extract* ex) { return ex->tuple()->num_tprojs() == 1; }

    static DefSet merge(const DefVec& defs) {
        auto fvs   = DefSet();
        auto projs = DefMap<size_t>(); // tuple ↦ number of its projections in fvs
        auto todo  = fe::BFSWorklist<DefSet&>(fvs);
        todo.push(defs);
        while (!todo.empty()) {
            auto ex = todo.pop()->isa<Extract>();
            if (!ex || !isa_root_var(ex)) continue;
            auto tuple = ex->tuple();
            if (++projs[tuple] != tuple->num_tprojs()) continue;
            for (auto e = tuple->isa<Extract>(); e && Lit::isa(e->index()) && is_element(e); e = tuple->isa<Extract>())
                tuple = e->tuple();
            todo.push(tuple);
        }

        auto res = DefSet();
        for (auto def : fvs)
            if (!is_covered(def, fvs)) res.emplace(def);
        return res;
    }

    /// Does @p fvs contain a tuple that @p def projects from?
    static bool is_covered(const Def* def, const DefSet& fvs) {
        // a dynamic index may be computed from something that is not in fvs
        for (auto ex = def->isa<Extract>(); ex && Lit::isa(ex->index()); ex = ex->tuple()->isa<Extract>())
            if (fvs.contains(ex->tuple())) return true;
        return false;
    }

    static void topo_visit(const Def* def, const DefSet& fvs, DefSet& done, DefVec& res) {
        if (def->is_closed() || !done.insert(def).second) return;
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
