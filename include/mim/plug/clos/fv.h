#pragma once

#include <mim/def.h>

#include "mim/plug/clos/ex.h"

namespace mim::plug::clos {

class FVAnalysis {
public:
    /// @p is_atom names further defs that are captured as a whole instead of by the vars they are computed from.
    FVAnalysis(IsAtom is_atom = {})
        : is_atom_(std::move(is_atom)) {}

    /// The free Var%s, Var extractions, and atoms of @p def.
    DefSet free_vars(const Def* def) {
        EXAnalysis exs{def, is_atom_};

        // the Defs on the call stack: reaching one again breaks a cycle without fixed-point iteration
        DefSet active{};

        // at the root a result is complete, as a cycle only cuts off free vars that another set of the union contains
        auto [fvs, _] = free_vars(def, exs, active);
        fvs_[def]     = fvs;

        return fvs;
    }

private:
    bool is_atom(const Def* def) const { return EXAnalysis::is_atom(is_atom_, def); }

    // a tainted result was cut short by a cycle and must not enter fvs_
    std::pair<DefSet, bool> free_vars(const Def* def, EXAnalysis& exs, DefSet& active) {
        if (fvs_.contains(def)) return {fvs_.at(def), false};
        if (active.contains(def)) return {DefSet{}, true};

        if (def->is_closed()) return {{}, false};

        if (auto ext = def->isa<Extract>(); def->isa<Var>() || (ext && EXAnalysis::isa_root_var(ext)))
            return {DefSet{def}, false};

        auto fvs = DefSet{};
        active.insert(def);

        bool tainted = false;
        if (def->isa_imm())
            collect(def, fvs, exs, active, tainted);
        else
            for (auto op : def->deps())
                collect(op, fvs, exs, active, tainted);

        if (auto var = def->has_var()) {
            expand_bound_atoms(var, fvs, exs, active, tainted);
            include_all(exs, fvs);

            // including var reduces all its extractions to var itself, which is then dropped
            exs.include(var);
            fvs = exs.covering(fvs);
            fvs.erase(var);
        } else {
            include_all(exs, fvs);
            fvs = exs.covering(fvs);
        }

        active.erase(def);

        if (!tainted) fvs_[def] = fvs;
        return {fvs, tainted};
    }

    // a free var set can contain defs the traversal of exs never saw: from cached results or expanded atoms
    static void include_all(EXAnalysis& exs, const DefSet& fvs) {
        for (auto d : fvs)
            exs.include(d);
    }

    // add the local extractions of d and the free vars of the mutables reachable from d
    void collect(const Def* d, DefSet& fvs, EXAnalysis& exs, DefSet& active, bool& tainted) {
        if (d->isa_imm())
            for (auto e : local_extracts(d))
                fvs.insert(e);

        for (auto mut : local_muts(d)) {
            if (auto lam = mut->isa_mut<Lam>(); lam && (lam->is_external() || !lam->is_set())) continue;
            if (mut->is_closed()) continue;
            assert(mut->is_set() && "non external defs should always be set for this phase to run");

            // a tainted exs2 only misses extractions that the Def closing the cycle collects anyway
            EXAnalysis exs2{mut, is_atom_};
            auto [fvs2, t] = free_vars(mut, exs2, active);
            tainted |= t;
            exs.include(exs2);

            for (auto v : fvs2)
                fvs.insert(v);
        }
    }

    // an atom computed from var is not free, so it is replaced by what it is computed from
    void expand_bound_atoms(const Var* var, DefSet& fvs, EXAnalysis& exs, DefSet& active, bool& tainted) {
        auto is_bound = [&](const Def* d) { return is_atom(d) && d->has_free_var(var); };

        auto todo = DefVec{};
        for (auto d : fvs)
            if (is_bound(d)) todo.emplace_back(d);

        auto expanded = DefSet{};
        while (!todo.empty()) {
            auto atom = todo.back();
            todo.pop_back();
            if (!expanded.insert(atom).second) continue;

            fvs.erase(atom);

            auto ops = DefSet{};
            for (auto dep : atom->deps())
                collect(dep, ops, exs, active, tainted);

            for (auto d : ops)
                if (is_bound(d))
                    todo.emplace_back(d);
                else
                    fvs.insert(d);
        }
    }

    // local_extracts and local_muts hold references into exts_ and muts_ while inserting
    GIDNodeMap<const Def*, DefSet> fvs_, ///< complete free var sets only
        exts_,                           ///< caches local_extracts
        muts_                            ///< caches local_muts
        ;
    IsAtom is_atom_;

    // the Vars, Var extractions, and atoms reachable through immutable deps
    const DefSet& local_extracts(const Def* def) {
        assert(!def->isa_mut() && "local_extracts() does not take mutables, only immutables");

        if (exts_.contains(def)) return exts_.at(def);

        auto& exts = exts_[def];

        if (def->isa<Var>())
            exts.insert(def);
        else if (auto ext = def->isa<Extract>(); ext && EXAnalysis::isa_root_var(ext))
            exts.insert(def);
        else if (is_atom(def)) {
            // an atom hides its ops, but its type is still part of it
            exts.insert(def);
            if (def->type()->isa_imm())
                for (auto v : local_extracts(def->type()))
                    exts.insert(v);
        } else
            for (auto dep : def->deps()) {
                if (dep->isa_mut()) continue;
                for (auto v : local_extracts(dep))
                    exts.insert(v);
            }

        return exts;
    }

    // like Def::local_muts() but without looking into atoms
    const DefSet& local_muts(const Def* def) {
        if (muts_.contains(def)) return muts_.at(def);

        auto& muts = muts_[def];

        if (def->isa_mut())
            muts.insert(def);
        else if (is_atom(def))
            for (auto m : local_muts(def->type()))
                muts.insert(m);
        else
            for (auto dep : def->deps())
                for (auto m : local_muts(dep))
                    muts.insert(m);

        return muts;
    }

private:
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

public:
    /// fvs in post-order of a walk over @p root, so each comes after the members its type mentions.
    DefVec sorted_free_vars(const Def* root) {
        auto fvs = free_vars(root);
        DefSet done;
        DefVec res;
        topo_visit(root, fvs, done, res);
        assert(res.size() == fvs.size() && "every free var must be reachable from root");
        return res;
    }
};

} // namespace mim::plug::clos
