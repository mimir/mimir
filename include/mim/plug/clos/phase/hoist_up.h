#pragma once

#include <queue>

#include <mim/def.h>
#include <mim/lam.h>
#include <mim/phase.h>

#include <mim/plug/mem/mem.h>

#include "mim/plug/clos/autogen.h"
#include "mim/plug/clos/fv.h"

namespace mim::plug::clos {

/// Results of memory operations are captured as a whole, as recomputing them would repeat their effect.
inline bool is_memop_res(const Def* def) {
    if (auto ex = def->isa<Extract>(); ex && !EXAnalysis::getVarOfExt(ex)) return mem::has_mem_ty(ex->tuple()->type());
    return false;
}

class HoistUp : public RWPhase {
public:
    HoistUp(World& world, flags_t annex)
        : RWPhase(world, annex) {}

private:
    const Def* hoistUp(const Lam* lam);

    // Rewrites the hoisted bodies once the scopes of their free vars are gone, so no mapping of a free var leaks in.
    void finalize() final;

    enum Pos : u8 { None = 0, Known = 1, Ret = 2, Fst = 4 };

    void analyze_visit(const Def* def, Pos p) {
        if (auto lam = def->isa<Lam>()) pos_[lam] = Pos(pos_[lam] | p);
        analyze(def);
    }

    void analyze(const Def* def) {
        if (auto [_, ins] = analyzed_.emplace(def); !ins) return;

        if (auto app = def->isa<App>()) {
            analyze_visit(app->type(), Fst);
            analyze_callee(app->callee());
            auto n         = app->num_args();
            auto returning = Pi::isa_returning(app->callee_type());
            for (size_t i = 0; i < n; i++)
                analyze_visit(app->arg(n, i), returning && i == n - 1 ? Ret : Fst);
        } else
            for (auto d : def->deps())
                analyze_visit(d, Fst);
    }

    // The elements of a branch `(a, b)#i x` are callees, too.
    // Tuple and extract stay out of analyzed_, as hash-consing may share them with a first-class use.
    void analyze_callee(const Def* callee) {
        if (auto extract = callee->isa<Extract>()) {
            analyze_visit(extract->index(), Fst);
            return analyze_callee(extract->tuple());
        }
        if (auto tuple = callee->isa<Tuple>()) {
            analyze_visit(tuple->type(), Fst);
            for (auto op : tuple->ops())
                analyze_callee(op);
            return;
        }
        analyze_visit(callee, Known);
    }

    bool analyze() final {
        for (auto r : old_world().externals().muts())
            analyze(r);

        for (auto [lam, pos] : pos_)
            log().d("lam {} has pos {}", lam, +pos);
        return false;
    }

    bool should_hoist(const Lam* lam) {
        if (lam->is_external()) return false;
        if (!pos_.contains(lam)) lam->blame("this lam was not analyzed {}", lam).bail();

        auto p = pos_[lam];

        if ((p & Ret) && (p & Fst))
            lam->blame("eta_conv should have made sure that every lam is either Fst OR Ret, not both").bail();

        if (p & Fst) return true;
        return false;
    }

    const Def* rewrite_mut_Lam(Lam* lam) final {
        if (should_hoist(lam)) return map(lam, hoistUp(lam));

        // nothing that depends on lam's var may reach the root scope, which a lam hoisted out of lam's body sees
        push();
        bind_old(lam->has_var());
        auto new_mut = RWPhase::rewrite_mut_Lam(lam);
        pop();
        return new_mut;
    }

    // A scope that binds a var hides the mappings further out for everything that depends on it.
    // Otherwise a copy of a Known lam inside a procedure finds the procedure's environment for its own var.
    const Def* lookup(const Def* old_def) final {
        for (const auto& scope : scopes_ | std::views::reverse) {
            if (auto new_def = fe::lookup(scope.old2new, old_def)) return new_def;
            if (old_def->has_free_vars_in(scope.old_vars)) return nullptr;
        }
        return RWPhase::lookup(old_def);
    }

    const Def* rewrite_imm_Lam(const Lam* lam) final {
        lam->blame("this should not be reachable").bail();
        return RWPhase::rewrite_imm_Lam(lam);
    }

private:
    struct Stub {
        const Lam* lam;
        const DefVec fvs;
        const DefVec mems;                     ///< captured memories, replaced by the procedure's own one
        const fe::Vector<const Var*> unpeeled; ///< captured vars that are passed as their components
    };
    std::queue<Stub> worklist_ = {};
    DefMap<Lam*> outerlams_    = {};
    FVAnalysis fvana_          = {is_memop_res};
    DefMap<Pos> pos_           = {};
    DefSet analyzed_           = {};
};

} // namespace mim::plug::clos
