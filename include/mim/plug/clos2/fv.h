#pragma once

#include "mim/def.h"

#include "mim/plug/clos2/ex.h"

namespace mim::plug::clos2 {

class FVAnalysis {
public:
    /// @p is_atom names further defs that are captured as a whole instead of by the vars they are computed from.
    FVAnalysis(IsAtom is_atom = {})
        : is_atom_(std::move(is_atom)) {}

    // calculate the set of free vars/var extractions and free atoms
    DefSet free_vars(const Def* def) {
        EXAnalysis exs{def, is_atom_};

        // this is used to break cycles without having to implement fixed point solving
        // this allowes free_vars to keep track of what defs are currently on the call stack.
        // NOTE: this is used as FIFO thus there might be a faster datastructure
        DefSet active{};

        // calculate solution and store it in the permanant cache
        // the calculated set is correct because it is the union of all reachable free vars.
        // where the free var set we take the union over can only be missing free vars that are allready included
        // somewhere in another set
        auto [fvs, _] = free_vars(def, exs, active);
        fvs_[def]     = fvs;

        return fvs;
    }

private:
    bool is_atom(const Def* def) const { return EXAnalysis::is_atom(is_atom_, def); }

    // calculate free_vars of def
    // note that this function must not write to fvs_, as fvs of a def here might be only a partial free var set
    // instead use the temporary cache, which we throw away after afterwards. this way I dont require fixed point
    // solving
    std::pair<DefSet, bool> free_vars(const Def* def, EXAnalysis& exs, DefSet& active) {
        // use cached result if it exists
        if (fvs_.contains(def)) return {fvs_.at(def), false};
        if (active.contains(def)) return {DefSet{}, true};

        // shortcut if we already know that def is closed
        if (def->is_closed()) return {{}, false};

        // if def is a Var or extract over a var I have to bail without walking the deps
        // here { def } is the correct free vars set of def, thus no getCovering required
        if (auto ext = def->isa<Extract>(); def->isa<Var>() || (ext && EXAnalysis::getVarOfExt(ext)))
            return {DefSet{def}, false};

        // create fvs set and enqueue def to te active list
        auto fvs = DefSet{};
        active.insert(def);

        // if def is immutable then we collect from def itself
        // if def is mutable then we collect from all deps
        bool tainted = false;
        if (def->isa_imm())
            collect(def, fvs, exs, active, tainted);
        else
            for (auto op : def->deps())
                collect(op, fvs, exs, active, tainted);

        // remove var if def has one and limit fvs to getCovering of it
        if (auto var = def->has_var()) {
            expand_bound_atoms(var, fvs, exs, active, tainted);
            include_all(exs, fvs);

            // by including var to exs the minimization in the next step will reduce all extractions of var to just var.
            // this way we can just drop var without another search for extractions of it
            exs.include(var);
            fvs = exs.getCovering(fvs);
            fvs.erase(var);
        } else {
            include_all(exs, fvs);
            fvs = exs.getCovering(fvs);
        }

        // dequeue def from active
        active.erase(def);

        // if the result is not tainted than it is correct for the same reason as in the public facing free_vars
        // and we can store the result in the fvs_ cache
        if (!tainted) fvs_[def] = fvs;

        // if the result was tainted we propagete that down the call stack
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
            // skip mutable lams that are either external or have no body (c functions/etc.)
            if (auto lam = mut->isa_mut<Lam>(); lam && (lam->is_external() || !lam->is_set())) continue;
            // if mut is closed we can skip it as well as it doesnt add anything
            if (mut->is_closed()) continue;
            assert(mut->is_set() && "non external defs should always be set for this phase to run");

            // I don't want to polute the extraction set of mut so I create a new one which I then include in
            // the current one
            // when free_vars returned early with tainted set then exs2 does not contain any new extractions
            // it should still be correct because the extractions that would have been added are allready somewhere down
            // the callstack and because tainted is set we throw away any results at least up to that def's free_vars
            // call
            EXAnalysis exs2{mut, is_atom_};
            auto [fvs2, t] = free_vars(mut, exs2, active);
            tainted |= t; // if at least one free_vars call was tainted then this one is tainted as well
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

    // TODO: I should check if the following comment still holds, I think for fvs_ it is wrong
    // I have to use NodeMap because I require pointer/reference stability
    GIDNodeMap<const Def*, DefSet> fvs_, ///< stores computed free var sets (only after finished computation)
        exts_,                           ///< caches local_extracts
        muts_                            ///< caches local_muts
        ;
    IsAtom is_atom_;

    // calculates a set of Vars and Var extractions that are found by following deps
    const DefSet& local_extracts(const Def* def) {
        assert(!def->isa_mut() && "local_extracts() does not take mutables, only immutables");

        if (exts_.contains(def)) return exts_.at(def);

        auto& exts = exts_[def];

        // collect Vars/Extracts of Vars that are reachable (by following immutable deps())
        if (def->isa<Var>())
            exts.insert(def);
        else if (auto ext = def->isa<Extract>(); ext && EXAnalysis::getVarOfExt(ext))
            exts.insert(def);
        else if (is_atom(def)) {
            // an atom hides its ops, but its type is still part of it
            exts.insert(def);
            if (def->type()->isa_imm())
                for (auto v : local_extracts(def->type()))
                    exts.insert(v);
        } else
            for (auto dep : def->deps()) {
                if (dep->isa_mut())
                    continue; // skip mutables, for those local_extracts is not callable and is per definition {}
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
};

} // namespace mim::plug::clos2
